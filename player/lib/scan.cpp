#include "scan.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "cue.h"
#include "persist.h"
#include "playlists.h"
#include "section.h"
#include "tags.h"
#include "util.h"

namespace fd {

namespace {

std::string lone_tmp(const std::string& n)
{
    if (n.size() <= 9 || strcasecmp(n.c_str() + n.size() - 9, ".m3u8.tmp") != 0)
        return "";
    return n.substr(0, n.size() - 4);
}

constexpr uint64_t kKey2Salt = 0x5bd1e995;
constexpr uint32_t kReparsed = 0x80000000u;

struct Pool {
    std::vector<char> data{'\0'};
    std::vector<uint64_t> slots;
    uint32_t used = 0;

    void grow()
    {
        std::vector<uint64_t> old;
        old.swap(slots);
        slots.assign(std::max<size_t>(1024, old.size() * 2), 0);
        size_t mask = slots.size() - 1;
        for (uint64_t v : old)
            if (v)
                for (size_t i = (v >> 32) & mask;; i = (i + 1) & mask)
                    if (!slots[i]) {
                        slots[i] = v;
                        break;
                    }
    }

    uint32_t add(std::string_view s)
    {
        if (s.empty())
            return 0;
        if ((used + 1) * 2 > slots.size())
            grow();
        uint32_t h = (uint32_t)hash64(s);
        size_t mask = slots.size() - 1;
        for (size_t i = h & mask;; i = (i + 1) & mask) {
            uint64_t v = slots[i];
            if (!v) {
                uint32_t off = (uint32_t)data.size();
                data.insert(data.end(), s.begin(), s.end());
                data.push_back(0);
                slots[i] = (uint64_t)h << 32 | (off + 1);
                used++;
                return off;
            }
            if ((uint32_t)(v >> 32) != h)
                continue;
            const char* e = data.data() + (uint32_t)v - 1;
            if (strncmp(e, s.data(), s.size()) == 0 && e[s.size()] == 0)
                return (uint32_t)v - 1;
        }
    }

    uint32_t append(std::string_view s)
    {
        if (s.empty())
            return 0;
        uint32_t off = (uint32_t)data.size();
        data.insert(data.end(), s.begin(), s.end());
        data.push_back(0);
        return off;
    }

    const char* at(uint32_t off) const { return data.data() + off; }
};

struct OldRec {
    uint64_t key;
    uint32_t key2, stamp, size, track;
};

static_assert(sizeof(OldRec) == 24, "OldRec layout");

struct OldTable {
    std::vector<OldRec> recs;
    std::vector<uint32_t> slots;
    std::vector<uint32_t> new_of;

    void build()
    {
        size_t n = 16;
        while (n * 3 < recs.size() * 4)
            n *= 2;
        slots.assign(n, kNone);
        size_t mask = slots.size() - 1;
        for (uint32_t r = 0; r < recs.size(); r++)
            for (size_t i = recs[r].key & mask;; i = (i + 1) & mask)
                if (slots[i] == kNone) {
                    slots[i] = r;
                    break;
                }
        new_of.assign(recs.size(), kNone);
    }

    const OldRec* find(uint64_t key, uint32_t key2, int sub) const
    {
        if (slots.empty())
            return nullptr;
        const OldRec* first = nullptr;
        size_t mask = slots.size() - 1;
        for (size_t i = key & mask; slots[i] != kNone; i = (i + 1) & mask) {
            const OldRec& r = recs[slots[i]];
            if (r.key != key || (r.key2 & ~0xFFu) != key2)
                continue;
            if (sub >= 0 && (int)(r.key2 & 0xFF) == sub)
                return &r;
            if (sub < 0 && (!first || r.track < first->track))
                first = &r;
        }
        return first;
    }
};

struct IdSet {
    std::vector<uint64_t> slots;
    size_t used = 0;

    void grow()
    {
        std::vector<uint64_t> old;
        old.swap(slots);
        slots.assign(std::max<size_t>(1024, old.size() * 2), 0);
        used = 0;
        for (uint64_t v : old)
            if (v)
                insert(v);
    }

    bool insert(uint64_t id)
    {
        if (id == 0)
            id = 1;
        if ((used + 1) * 4 > slots.size() * 3)
            grow();
        size_t mask = slots.size() - 1;
        for (size_t i = id & mask;; i = (i + 1) & mask) {
            if (slots[i] == id)
                return false;
            if (!slots[i]) {
                slots[i] = id;
                used++;
                return true;
            }
        }
    }
};

struct AlbumBuild {
    uint32_t title, artist;
    uint16_t year = 0;
    bool embedded = false;
    LibAlbum rec{};
};

struct DirArt {
    std::string name;
    int rank = 0;
    int64_t mtime = 0, size = 0;
};

struct Sheet {
    std::string name;
    int64_t mtime = 0, size = 0;
    CueSheet cue;
};

uint32_t cue_stamp(int64_t mtime, int64_t size)
{
    if (!mtime && !size)
        return 0;
    int64_t v[2] = {mtime, size};
    return (uint32_t)hash64(std::string_view((const char*)v, sizeof v)) | 1;
}

int art_rank(const char* n)
{
    if (strcasecmp(n, "cover.jpg") == 0)
        return 3;
    if (strcasecmp(n, "folder.jpg") == 0)
        return 2;
    if (strncasecmp(n, "front.", 6) == 0 &&
        (strcasecmp(n + 6, "jpg") == 0 || strcasecmp(n + 6, "jpeg") == 0 || strcasecmp(n + 6, "png") == 0))
        return 1;
    return 0;
}

std::string stem(const std::string& name)
{
    size_t dot = name.rfind('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

int sheet_target(const std::vector<std::pair<std::string, struct stat>>& files, const Sheet& sh)
{
    std::string want = sh.cue.file;
    size_t cut = want.find_last_of("/\\");
    if (cut != std::string::npos)
        want = want.substr(cut + 1);
    auto pick = [&](auto match) {
        for (size_t i = 0; i < files.size(); i++)
            if (match(files[i].first))
                return (int)i;
        return -1;
    };
    int i = -1;
    if (!want.empty()) {
        i = pick([&](const std::string& n) { return n == want; });
        if (i < 0)
            i = pick([&](const std::string& n) { return strcasecmp(n.c_str(), want.c_str()) == 0; });
        if (i < 0)
            i = pick([&](const std::string& n) { return strcasecmp(stem(n).c_str(), stem(want).c_str()) == 0; });
    }
    if (i < 0)
        i = pick([&](const std::string& n) { return strcasecmp(stem(n).c_str(), stem(sh.name).c_str()) == 0; });
    return i;
}

bool is_mount(const std::string& root)
{
    struct stat a, b;
    if (stat(root.c_str(), &a) != 0 || stat(dir_of(root).c_str(), &b) != 0)
        return false;
    return a.st_dev != b.st_dev;
}

uint64_t new_stamp()
{
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    timespec m;
    clock_gettime(CLOCK_MONOTONIC, &m);
    std::string s = std::to_string(t.tv_sec) + ":" + std::to_string(t.tv_nsec) + ":" + std::to_string(m.tv_nsec) +
                    ":" + std::to_string(getpid());
    return hash64(s) | 1;
}

void read_lines(const std::string& path, std::vector<std::string>& out)
{
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return;
    char line[4200];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = 0;
        if (n)
            out.push_back(line);
    }
    fclose(f);
}

class Marker {
public:
    explicit Marker(const std::string& dir) : path_(dir + "/scan.inflight"), skip_(dir + "/scan.skip") {}
    ~Marker() { done(); }

    void recover(std::vector<std::string>& skip)
    {
        std::vector<std::string> left;
        read_lines(path_, left);
        if (!left.empty()) {
            if (FILE* f = fopen(skip_.c_str(), "a")) {
                fprintf(f, "%s\n", left[0].c_str());
                fclose(f);
            }
            fprintf(stderr, "funeos: scan skips %s for this boot\n", left[0].c_str());
        }
        unlink(path_.c_str());
        read_lines(skip_, skip);
    }

    void name(const std::string& rel)
    {
        if (fd_ < 0)
            fd_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd_ < 0)
            return;
        std::string line = rel + "\n";
        if (pwrite(fd_, line.data(), line.size(), 0) == (ssize_t)line.size())
            ftruncate(fd_, (off_t)line.size());
    }

    void done()
    {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
            unlink(path_.c_str());
        }
    }

private:
    std::string path_, skip_;
    int fd_ = -1;
};

class Scan {
public:
    Scan(const ScanOptions& o, const std::shared_ptr<const Snapshot>& old, ScanStats& st)
        : o_(o), old_(old), st_(st), marker_(o.run_dir)
    {
    }

    std::shared_ptr<const Snapshot> run(Persist* persist, std::atomic<int>* found);

private:
    bool load_old();
    bool walk();
    bool file(const std::string& rel, const char* name, const struct stat& st, const DirArt& art, const Sheet* sheet);
    uint32_t album_of(uint32_t title, uint32_t artist);
    uint32_t artist_of(uint32_t name);
    LibParts serialize();
    void sample();
    bool unchanged() const;
    bool start_paths(uint32_t upto);
    bool io_failed(int err) { return err == EIO || err == ENODEV || err == ENXIO || err == ESTALE; }
    bool cancelled()
    {
        if (!o_.cancel || !o_.cancel->load())
            return false;
        st_.error = "cancelled";
        return true;
    }

    const ScanOptions& o_;
    std::shared_ptr<const Snapshot> old_;
    ScanStats& st_;
    Marker marker_;
    std::atomic<int>* found_ = nullptr;
    Pool pool_;
    OldTable oldt_;
    IdSet ids_;
    bool ids_ready_ = false, write_failed_ = false, writing_ = false;
    std::string paths_path_;
    std::vector<std::string> skip_;
    PathsWriter paths_;
    uint64_t stamp_ = 0;
    std::vector<LibTrack> tracks_;
    std::vector<uint32_t> track_link_first_, links_;
    std::vector<AlbumBuild> albums_;
    std::vector<uint64_t> album_slots_;
    std::vector<uint32_t> artist_names_;
    std::vector<uint32_t> artist_slots_;
    std::vector<uint32_t> artist_ord_input_;
};

bool Scan::load_old()
{
    if (!old_ || old_->tracks() == 0)
        return true;
    PathsReader r;
    if (!r.open(o_.data_dir + "/" + kPathsFile, old_->head().paths_stamp))
        return false;
    PathRec rec;
    uint32_t off;
    uint32_t i = 0;
    oldt_.recs.reserve(old_->tracks());
    while (r.next(rec, off)) {
        if (i >= old_->tracks() || old_->track(i).path != off || old_->track(i).id != rec.id) {
            oldt_.recs.clear();
            return false;
        }
        uint64_t key = hash64(rec.path);
        uint32_t key2 = (uint32_t)hash64(rec.path, kKey2Salt) & ~0xFFu;
        uint32_t stamp = (uint32_t)rec.mtime ^ cue_stamp(rec.cue_mtime, rec.cue_size);
        for (; i < old_->tracks() && old_->track(i).path == off; i++)
            oldt_.recs.push_back({key, key2 | old_->track(i).sub, stamp, (uint32_t)rec.size, i});
    }
    if (!r.verified() || i != old_->tracks()) {
        oldt_.recs.clear();
        return false;
    }
    oldt_.build();
    return true;
}

uint32_t Scan::album_of(uint32_t title, uint32_t artist)
{
    if ((albums_.size() + 1) * 2 > album_slots_.size()) {
        album_slots_.assign(std::max<size_t>(256, album_slots_.size() * 2), 0);
        size_t mask = album_slots_.size() - 1;
        for (uint32_t a = 0; a < albums_.size(); a++) {
            uint64_t key = (uint64_t)albums_[a].title << 32 | albums_[a].artist;
            for (size_t i = hash64(std::string_view((const char*)&key, 8)) & mask;; i = (i + 1) & mask)
                if (!album_slots_[i]) {
                    album_slots_[i] = a + 1;
                    break;
                }
        }
    }
    uint64_t key = (uint64_t)title << 32 | artist;
    size_t mask = album_slots_.size() - 1;
    for (size_t i = hash64(std::string_view((const char*)&key, 8)) & mask;; i = (i + 1) & mask) {
        uint64_t v = album_slots_[i];
        if (!v) {
            AlbumBuild b;
            b.title = title;
            b.artist = artist;
            b.rec.art_track = kNone;
            b.rec.art_name = kNone;
            albums_.push_back(b);
            album_slots_[i] = albums_.size();
            return (uint32_t)albums_.size() - 1;
        }
        const AlbumBuild& a = albums_[v - 1];
        if (a.title == title && a.artist == artist)
            return (uint32_t)v - 1;
    }
}

uint32_t Scan::artist_of(uint32_t name)
{
    if ((artist_names_.size() + 1) * 2 > artist_slots_.size()) {
        artist_slots_.assign(std::max<size_t>(256, artist_slots_.size() * 2), kNone);
        size_t mask = artist_slots_.size() - 1;
        for (uint32_t a = 0; a < artist_names_.size(); a++)
            for (size_t i = (artist_names_[a] * 2654435761u) & mask;; i = (i + 1) & mask)
                if (artist_slots_[i] == kNone) {
                    artist_slots_[i] = a;
                    break;
                }
    }
    size_t mask = artist_slots_.size() - 1;
    for (size_t i = (name * 2654435761u) & mask;; i = (i + 1) & mask) {
        uint32_t v = artist_slots_[i];
        if (v == kNone) {
            artist_names_.push_back(name);
            artist_slots_[i] = (uint32_t)artist_names_.size() - 1;
            return artist_slots_[i];
        }
        if (artist_names_[v] == name)
            return v;
    }
}

bool Scan::file(const std::string& rel, const char* name, const struct stat& sb, const DirArt& dart, const Sheet* sheet)
{
    Format fmt = format_of(name);
    uint64_t key = hash64(rel);
    uint32_t key2 = (uint32_t)hash64(rel, kKey2Salt) & ~0xFFu;
    int64_t cue_mtime = sheet ? sheet->mtime : 0, cue_size = sheet ? sheet->size : 0;
    bool first = true;
    auto add = [&](LibTrack& t, uint32_t old_track, bool reuse, uint32_t album_title, uint32_t album_artist_off,
                   const std::vector<std::string>& artist_names) {
        if (old_track != kNone) {
            t.id = old_->track(old_track).id;
        } else {
            if (!ids_ready_) {
                ids_ready_ = true;
                for (uint32_t i = 0; old_ && i < old_->tracks(); i++)
                    ids_.insert(old_->track(i).id & o_.id_mask);
            }
            std::string name_key = t.sub ? rel + "#" + std::to_string(t.sub) : rel;
            for (uint64_t salt = 0;; salt++) {
                t.id = hash64(name_key, salt) & o_.id_mask;
                if (t.id == 0)
                    t.id = 1;
                if (ids_.insert(t.id))
                    break;
            }
        }
        uint32_t idx = (uint32_t)tracks_.size();
        if (old_track != kNone)
            oldt_.new_of[old_track] = reuse ? idx : (idx | kReparsed);
        t.album = album_of(album_title, album_artist_off);
        AlbumBuild& ab = albums_[t.album];
        if (!ab.year && t.year)
            ab.year = t.year;
        if (t.art_kind && !ab.embedded) {
            ab.embedded = true;
            ab.rec.art_track = idx;
            ab.rec.art_name = kNone;
            ab.rec.art_kind = t.art_kind;
            ab.rec.art_off = t.art_off;
            ab.rec.art_len = t.art_len;
            ab.rec.art_mtime = (int64_t)sb.st_mtime;
            ab.rec.art_size = (int64_t)sb.st_size;
        } else if (!ab.embedded && ab.rec.art_track == kNone && dart.rank) {
            ab.rec.art_track = idx;
            ab.rec.art_name = pool_.add(dart.name);
            ab.rec.art_kind = (uint8_t)(strcasecmp(dart.name.c_str() + dart.name.size() - 4, ".png") == 0 ? ArtKind::Png
                                                                                                          : ArtKind::Jpeg);
            ab.rec.art_off = 0;
            ab.rec.art_len = (uint32_t)std::min<int64_t>(dart.size, 0xFFFFFFFF);
            ab.rec.art_mtime = dart.mtime;
            ab.rec.art_size = dart.size;
        }
        track_link_first_.push_back((uint32_t)links_.size());
        for (const std::string& n : artist_names) {
            uint32_t a = artist_of(pool_.add(n));
            if (std::find(links_.begin() + track_link_first_.back(), links_.end(), a) == links_.end())
                links_.push_back(a);
        }
        bool same_slot = reuse && old_track == idx;
        if (!writing_ && !same_slot && !start_paths(idx))
            return false;
        if (writing_ && !first) {
            t.path = tracks_.back().path;
        } else if (writing_) {
            PathRec pr{t.id, (int64_t)sb.st_mtime, (int64_t)sb.st_size, rel, cue_mtime, cue_size};
            if (!paths_.add(pr, t.path)) {
                write_failed_ = true;
                return false;
            }
        }
        first = false;
        tracks_.push_back(t);
        if (found_)
            found_->store((int)tracks_.size(), std::memory_order_relaxed);
        return true;
    };

    const OldRec* old = oldt_.find(key, key2, -1);
    if (old && old->stamp == ((uint32_t)sb.st_mtime ^ cue_stamp(cue_mtime, cue_size)) &&
        old->size == (uint32_t)sb.st_size) {
        uint32_t off = old_->track(old->track).path;
        for (uint32_t j = old->track; j < old_->tracks() && old_->track(j).path == off; j++) {
            const LibTrack& ot = old_->track(j);
            const LibAlbum& oa = old_->album(ot.album);
            LibTrack t = ot;
            t.title = pool_.append(old_->str(ot.title));
            t.artist = pool_.add(old_->str(ot.artist));
            t.genre = pool_.add(old_->str(ot.genre));
            t.mbid = pool_.add(old_->str(ot.mbid));
            uint32_t album_title = pool_.add(old_->str(oa.title));
            std::vector<std::string> names;
            for (uint32_t k = ot.artist_first; k < old_->track_artists_end(j); k++)
                names.push_back(old_->str(old_->artist(old_->track_artist(k)).name));
            st_.reused++;
            if (!add(t, j, true, album_title, pool_.add(old_->str(oa.artist)), names))
                return false;
        }
        return true;
    }

    Tags tags;
    bool ok = false;
    bool skip = std::find(skip_.begin(), skip_.end(), rel) != skip_.end();
    if (skip) {
        st_.skipped++;
    } else {
        marker_.name(rel);
        int fd = ::open((o_.root + "/" + rel).c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            if (io_failed(errno))
                return false;
        } else {
            errno = 0;
            ok = read_tags(fd, (uint64_t)sb.st_size, fmt, tags);
            int err = errno;
            posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
            ::close(fd);
            if (io_failed(err))
                return false;
        }
        if (fmt == Format::Ogg && !ok)
            return true;
        st_.parsed++;
    }
    CueSheet cs;
    bool cued = false;
    if (sheet) {
        cs = sheet->cue;
        cued = true;
    } else if (!tags.cue_text.empty()) {
        cued = parse_cue((const uint8_t*)tags.cue_text.data(), tags.cue_text.size(), cs) && cs.files <= 1;
    }
    if (!cued && !tags.cue_block.empty())
        cued = parse_cue_block(tags.cue_block.data(), tags.cue_block.size(), tags.rate, cs);
    if (cued && !sheet && cs.tracks.size() == 1 && cs.tracks[0].begin_ms == 0 && cs.tracks[0].end_ms == 0)
        cued = false;
    if (cued && tags.dur_ms) {
        cs.tracks.erase(std::remove_if(cs.tracks.begin(), cs.tracks.end(),
                                       [&](const CueTrack& k) { return k.begin_ms >= tags.dur_ms; }),
                        cs.tracks.end());
        if (!cs.tracks.empty() && cs.tracks.back().end_ms > tags.dur_ms)
            cs.tracks.back().end_ms = 0;
        cued = !cs.tracks.empty();
    }
    std::vector<std::string> artist_names = tags.artists;
    if (artist_names.empty())
        artist_names.push_back("unknown artist");
    auto join = [](const std::vector<std::string>& v) {
        std::string joined;
        for (size_t i = 0; i < v.size(); i++)
            joined += (i ? ", " : "") + v[i];
        return joined;
    };
    std::string mbids;
    for (size_t i = 0; i < tags.mbids.size(); i++)
        mbids += (i ? ";" : "") + tags.mbids[i];
    std::string album = tags.album.empty() ? kUnknownAlbum : tags.album;
    std::string album_artist = tags.album_artist.empty() ? join(artist_names) : tags.album_artist;
    LibTrack t{};
    t.genre = pool_.add(tags.genre);
    t.mbid = pool_.add(mbids);
    t.track_no = (uint16_t)std::min(tags.track, 65535);
    t.disc_no = (uint16_t)std::min(tags.disc, 65535);
    t.year = (uint16_t)std::min(tags.year, 65535);
    t.dur_ms = tags.dur_ms;
    t.rate = tags.rate;
    t.depth = tags.depth;
    t.codec = (uint8_t)tags.codec;
    t.track_gain = tags.track_gain;
    t.album_gain = tags.album_gain;
    t.track_peak = tags.track_peak;
    t.album_peak = tags.album_peak;
    if (tags.art.kind != ArtKind::None && tags.art.off <= 0xFFFFFFFFu) {
        t.art_kind = (uint8_t)tags.art.kind;
        t.art_off = (uint32_t)tags.art.off;
        t.art_len = tags.art.len;
    }
    if (!cued) {
        t.title = pool_.append(tags.title.empty() ? stem(name) : tags.title);
        t.artist = pool_.add(join(artist_names));
        uint32_t album_title = pool_.add(album);
        const OldRec* o = oldt_.find(key, key2, 0);
        return add(t, o ? o->track : kNone, false, album_title, pool_.add(album_artist), artist_names);
    }
    std::string album_tag = !cs.performer.empty() ? cs.performer : tags.album_artist;
    if (!cs.performer.empty())
        album_artist = cs.performer;
    uint32_t album_title = pool_.add(cs.title.empty() ? album : cs.title);
    uint32_t album_artist_off = pool_.add(album_artist);
    if (!cs.genre.empty())
        t.genre = pool_.add(cs.genre);
    if (cs.disc)
        t.disc_no = (uint16_t)cs.disc;
    if (cs.year)
        t.year = (uint16_t)cs.year;
    if (cs.album_gain != kNoGain) {
        t.album_gain = cs.album_gain;
        t.album_peak = cs.album_peak;
    }
    for (const CueTrack& k : cs.tracks) {
        LibTrack c = t;
        char num[16];
        snprintf(num, sizeof num, "track %02d", k.number);
        std::vector<std::string> names = !k.performer.empty()        ? split_artists({k.performer}, album_tag)
                                         : !cs.performer.empty()      ? split_artists({cs.performer}, album_tag)
                                         : !tags.album_artist.empty() ? std::vector<std::string>{tags.album_artist}
                                                                      : artist_names;
        c.title = pool_.append(k.title.empty() ? std::string(num) : k.title);
        c.artist = pool_.add(join(names));
        c.mbid = names == artist_names ? t.mbid : 0;
        c.track_no = (uint16_t)k.number;
        c.sub = (uint8_t)k.number;
        c.begin_ms = k.begin_ms;
        c.end_ms = k.end_ms;
        c.dur_ms = k.end_ms ? k.end_ms - k.begin_ms : tags.dur_ms > k.begin_ms ? tags.dur_ms - k.begin_ms : 0;
        c.track_gain = k.gain;
        c.track_peak = k.peak;
        const OldRec* o = oldt_.find(key, key2, k.number);
        if (!add(c, o ? o->track : kNone, false, album_title, album_artist_off, names))
            return false;
    }
    return true;
}

bool Scan::walk()
{
    std::vector<std::string> stack{""};
    std::vector<std::pair<std::string, struct stat>> files, cues;
    std::vector<std::string> names, subdirs;
    std::vector<Sheet> sheets;
    std::vector<const Sheet*> sheet_of;
    std::vector<uint8_t> raw;
    while (!stack.empty()) {
        if (cancelled())
            return false;
        std::string rel = stack.back();
        stack.pop_back();
        std::string abs = rel.empty() ? o_.root : o_.root + "/" + rel;
        DIR* d = opendir(abs.c_str());
        if (!d) {
            if (rel.empty() || io_failed(errno)) {
                st_.error = abs + ": " + strerror(errno);
                return false;
            }
            continue;
        }
        st_.dirs++;
        names.clear();
        errno = 0;
        while (dirent* e = readdir(d)) {
            if (e->d_name[0] == '.')
                continue;
            names.push_back(e->d_name);
        }
        int rerr = errno;
        int dfd = dirfd(d);
        if (io_failed(rerr)) {
            closedir(d);
            st_.error = abs + ": " + strerror(rerr);
            return false;
        }
        std::sort(names.begin(), names.end());
        files.clear();
        cues.clear();
        subdirs.clear();
        DirArt art;
        for (const std::string& n : names) {
            struct stat sb;
            if (fstatat(dfd, n.c_str(), &sb, AT_SYMLINK_NOFOLLOW) != 0) {
                int err = errno;
                if (io_failed(err)) {
                    closedir(d);
                    st_.error = abs + "/" + n + ": " + strerror(err);
                    return false;
                }
                continue;
            }
            if (S_ISDIR(sb.st_mode)) {
                subdirs.push_back(rel.empty() ? n : rel + "/" + n);
            } else if (S_ISREG(sb.st_mode)) {
                int r = art_rank(n.c_str());
                if (r > art.rank) {
                    art.rank = r;
                    art.name = n;
                    art.mtime = (int64_t)sb.st_mtime;
                    art.size = (int64_t)sb.st_size;
                }
                if (format_of(n.c_str()) != Format::None)
                    files.push_back({n, sb});
                else if (n.size() > 4 && strcasecmp(n.c_str() + n.size() - 4, ".cue") == 0)
                    cues.push_back({n, sb});
                else if (is_playlist(n.c_str()))
                    st_.playlists.push_back(rel.empty() ? n : rel + "/" + n);
                else if (!lone_tmp(n).empty() && !std::binary_search(names.begin(), names.end(), lone_tmp(n)))
                    st_.playlists.push_back((rel.empty() ? "" : rel + "/") + lone_tmp(n));
            }
        }
        closedir(d);
        for (auto it = subdirs.rbegin(); it != subdirs.rend(); ++it)
            stack.push_back(*it);
        sheets.clear();
        for (auto& c : cues) {
            Sheet sh;
            sh.name = c.first;
            sh.mtime = (int64_t)c.second.st_mtime;
            sh.size = (int64_t)c.second.st_size;
            errno = 0;
            if (files.empty() || !read_file(abs + "/" + c.first, raw, kCueCap + 3)) {
                if (io_failed(errno)) {
                    st_.error = abs + "/" + c.first + ": " + strerror(errno);
                    return false;
                }
                continue;
            }
            if (!parse_cue(raw.data(), raw.size(), sh.cue))
                continue;
            if (sh.cue.files > 1)
                fprintf(stderr, "funeos: scan: %s/%s names %d files, not used\n", rel.c_str(), c.first.c_str(),
                        sh.cue.files);
            else
                sheets.push_back(std::move(sh));
        }
        sheet_of.assign(files.size(), nullptr);
        for (const Sheet& sh : sheets) {
            int i = sheet_target(files, sh);
            if (i >= 0 && !sheet_of[i])
                sheet_of[i] = &sh;
        }
        for (size_t k = 0; k < files.size(); k++) {
            auto& f = files[k];
            if (o_.on_file && o_.cancel)
                o_.on_file(*o_.cancel);
            if (cancelled())
                return false;
            if (!file(rel.empty() ? f.first : rel + "/" + f.first, f.first.c_str(), f.second, art, sheet_of[k])) {
                if (st_.error.empty())
                    st_.error = rel + "/" + f.first + ": read failed";
                return false;
            }
        }
    }
    return true;
}

struct Keys {
    std::vector<char> data;
    std::vector<uint32_t> off;

    uint8_t add(std::string_view s, bool the)
    {
        SectionKey k = section_key(s, the);
        off.push_back((uint32_t)data.size());
        data.insert(data.end(), k.sort.begin(), k.sort.end());
        data.push_back(0);
        return (uint8_t)k.letter;
    }

    std::vector<uint32_t> order() const
    {
        std::vector<uint32_t> o(off.size());
        for (uint32_t i = 0; i < o.size(); i++)
            o[i] = i;
        std::sort(o.begin(), o.end(), [&](uint32_t a, uint32_t b) {
            int c = strcmp(data.data() + off[a], data.data() + off[b]);
            return c != 0 ? c < 0 : a < b;
        });
        return o;
    }
};

LibParts Scan::serialize()
{
    uint32_t nt = (uint32_t)tracks_.size(), na = (uint32_t)albums_.size(), nr = (uint32_t)artist_names_.size();
    track_link_first_.push_back((uint32_t)links_.size());

    std::vector<uint32_t> album_tracks(nt);
    for (uint32_t i = 0; i < nt; i++)
        album_tracks[i] = i;
    std::sort(album_tracks.begin(), album_tracks.end(), [&](uint32_t a, uint32_t b) {
        const LibTrack& x = tracks_[a];
        const LibTrack& y = tracks_[b];
        if (x.album != y.album)
            return x.album < y.album;
        if (x.disc_no != y.disc_no)
            return x.disc_no < y.disc_no;
        if (x.track_no != y.track_no)
            return x.track_no < y.track_no;
        return a < b;
    });
    std::vector<LibAlbum> albums(na);
    for (uint32_t i = 0; i < nt; i++) {
        LibAlbum& a = albums[tracks_[album_tracks[i]].album];
        if (a.count == 0)
            a.first = i;
        a.count++;
    }

    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    pairs.reserve(links_.size());
    for (uint32_t t = 0; t < nt; t++) {
        tracks_[t].artist_first = track_link_first_[t];
        for (uint32_t k = track_link_first_[t]; k < track_link_first_[t + 1]; k++)
            pairs.push_back({links_[k], t});
    }
    std::vector<uint32_t> track_artists;
    track_artists.swap(links_);
    std::vector<uint32_t>().swap(track_link_first_);
    std::sort(pairs.begin(), pairs.end(), [&](const auto& p, const auto& q) {
        if (p.first != q.first)
            return p.first < q.first;
        const LibTrack& x = tracks_[p.second];
        const LibTrack& y = tracks_[q.second];
        uint16_t xy = albums_[x.album].year, yy = albums_[y.album].year;
        if (xy != yy)
            return xy < yy;
        if (x.album != y.album)
            return x.album < y.album;
        if (x.disc_no != y.disc_no)
            return x.disc_no < y.disc_no;
        if (x.track_no != y.track_no)
            return x.track_no < y.track_no;
        return p.second < q.second;
    });
    std::vector<LibArtist> artists(nr);
    std::vector<uint32_t> artist_tracks(pairs.size());
    for (uint32_t i = 0; i < pairs.size(); i++) {
        LibArtist& a = artists[pairs[i].first];
        if (a.count == 0)
            a.first = i;
        else if (tracks_[pairs[i].second].album != tracks_[pairs[i - 1].second].album)
            a.albums++;
        if (a.count == 0)
            a.albums = 1;
        a.count++;
        artist_tracks[i] = pairs[i].second;
    }
    std::vector<std::pair<uint32_t, uint32_t>>().swap(pairs);

    std::vector<uint32_t> songs, album_ord, artist_ord;
    {
        Keys k;
        k.off.reserve(nt);
        for (LibTrack& t : tracks_)
            t.section = k.add(pool_.at(t.title), false);
        songs = k.order();
        sample();
    }
    {
        Keys k;
        for (uint32_t i = 0; i < na; i++)
            albums[i].section = k.add(pool_.at(albums_[i].title), false);
        album_ord = k.order();
    }
    {
        Keys k;
        for (uint32_t i = 0; i < nr; i++) {
            artists[i].name = artist_names_[i];
            artists[i].section = k.add(pool_.at(artist_names_[i]), true);
        }
        artist_ord = k.order();
    }
    for (uint32_t i = 0; i < na; i++) {
        LibAlbum& a = albums[i];
        const AlbumBuild& b = albums_[i];
        uint32_t first = a.first, count = a.count;
        uint8_t section = a.section;
        a = b.rec;
        a.title = b.title;
        a.artist = b.artist;
        a.first = first;
        a.count = count;
        a.section = section;
        a.year = b.year;
    }

    sample();
    LibParts q;
    q.pool.swap(pool_.data);
    std::vector<uint64_t>().swap(pool_.slots);
    q.tracks.swap(tracks_);
    q.albums.swap(albums);
    q.artists.swap(artists);
    q.album_tracks.swap(album_tracks);
    q.artist_tracks.swap(artist_tracks);
    q.songs.swap(songs);
    q.album_order.swap(album_ord);
    q.artist_order.swap(artist_ord);
    q.track_artists.swap(track_artists);
    return q;
}

bool Scan::start_paths(uint32_t upto)
{
    writing_ = true;
    if (!paths_.open(paths_path_, stamp_)) {
        write_failed_ = true;
        st_.error = paths_path_ + ": cannot write";
        return false;
    }
    PathRec r;
    for (uint32_t i = 0; i < upto; i++) {
        if (i && old_->track(i).path == old_->track(i - 1).path) {
            tracks_[i].path = tracks_[i - 1].path;
            continue;
        }
        if (!read_path_rec(old_->paths_fd(), old_->track(i).path, r) || !paths_.add(r, tracks_[i].path)) {
            write_failed_ = true;
            st_.error = paths_path_ + ": copy failed";
            return false;
        }
    }
    return true;
}

bool Scan::unchanged() const
{
    if (!old_ || st_.parsed || st_.skipped || st_.removed || tracks_.size() != old_->tracks() ||
        albums_.size() != old_->albums() || oldt_.new_of.size() != tracks_.size())
        return false;
    for (uint32_t i = 0; i < oldt_.new_of.size(); i++)
        if (oldt_.new_of[i] != i)
            return false;
    for (uint32_t i = 0; i < albums_.size(); i++) {
        const LibAlbum& o = old_->album(i);
        const AlbumBuild& n = albums_[i];
        const LibAlbum& r = n.rec;
        bool name = (r.art_name == kNone) == (o.art_name == kNone) &&
                    (r.art_name == kNone || strcmp(pool_.at(r.art_name), old_->str(o.art_name)) == 0);
        if (!name || n.year != o.year || r.art_kind != o.art_kind || r.art_off != o.art_off || r.art_len != o.art_len ||
            r.art_mtime != o.art_mtime || r.art_size != o.art_size || r.art_track != o.art_track ||
            strcmp(pool_.at(n.title), old_->str(o.title)) != 0 || strcmp(pool_.at(n.artist), old_->str(o.artist)) != 0)
            return false;
    }
    return true;
}

void Scan::sample()
{
    long a = anon_kb();
    if (a > st_.peak_anon_kb)
        st_.peak_anon_kb = a;
}

std::shared_ptr<const Snapshot> Scan::run(Persist* persist, std::atomic<int>* found)
{
    found_ = found;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    auto done = [&](ScanStatus s) {
        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        st_.status = s;
        st_.ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        sample();
    };
    struct stat rs;
    if (stat(o_.root.c_str(), &rs) != 0 || !S_ISDIR(rs.st_mode) || access(o_.root.c_str(), R_OK | X_OK) != 0 ||
        (o_.require_mount && !is_mount(o_.root))) {
        st_.error = o_.root + " not mounted";
        done(ScanStatus::CardOut);
        return nullptr;
    }
    if (!mkdirs(o_.data_dir)) {
        st_.error = o_.data_dir + ": cannot create";
        done(ScanStatus::Failed);
        return nullptr;
    }
    marker_.recover(skip_);
    if (!load_old())
        fprintf(stderr, "funeos: scan: old paths.bin unusable, parsing every file\n");
    stamp_ = new_stamp();
    paths_path_ = o_.data_dir + "/" + kPathsFile;
    if (old_) {
        tracks_.reserve(old_->tracks() + 256);
        pool_.data.reserve(old_->head().n_pool + 4096);
    }
    bool ok = walk();
    marker_.done();
    sample();
    if (!ok) {
        paths_.abort();
        done(write_failed_ ? ScanStatus::Failed : ScanStatus::CardOut);
        return nullptr;
    }
    st_.tracks = (uint32_t)tracks_.size();
    for (uint32_t v : oldt_.new_of)
        if (v == kNone)
            st_.removed++;
    if (old_ && oldt_.recs.empty())
        st_.removed = old_->tracks() > st_.reused ? old_->tracks() - st_.reused : 0;
    if (!writing_ && unchanged()) {
        st_.unchanged = true;
        done(ScanStatus::Done);
        return old_;
    }
    if (!writing_ && !start_paths((uint32_t)tracks_.size())) {
        paths_.abort();
        done(ScanStatus::Failed);
        return nullptr;
    }
    std::vector<OldRec>().swap(oldt_.recs);
    std::vector<uint32_t>().swap(oldt_.slots);
    oldt_ = OldTable{};
    ids_ = IdSet{};
    LibParts parts = serialize();
    std::vector<AlbumBuild>().swap(albums_);
    sample();
    if (!paths_.finish()) {
        st_.error = paths_path_ + ": write failed";
        done(ScanStatus::Failed);
        return nullptr;
    }
    std::string lib_path = o_.data_dir + "/" + kLibFile;
    int fd = ::open(paths_path_.c_str(), O_RDONLY | O_CLOEXEC);
    std::shared_ptr<const Snapshot> snap = Snapshot::build(std::move(parts), stamp_, fd);
    if (!snap) {
        st_.error = lib_path + ": inconsistent artist lists";
        done(ScanStatus::Failed);
        return nullptr;
    }
    if (persist)
        persist->write(lib_path, snap, snap->segments());
    else if (!write_atomic(lib_path, snap->segments()))
        st_.error = lib_path + ": write failed";
    done(ScanStatus::Done);
    return snap;
}

}

std::shared_ptr<const Snapshot> scan_library(const ScanOptions& o, const std::shared_ptr<const Snapshot>& old,
                                             Persist* persist, std::atomic<int>* found, ScanStats& st)
{
    st = ScanStats{};
    Scan s(o, old, st);
    return s.run(persist, found);
}

}
