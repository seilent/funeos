#include "index.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

#include "artid.h"
#include "section.h"
#include "util.h"

namespace fd {

static_assert(sizeof(LibTrack) == 88, "LibTrack layout");
static_assert(offsetof(LibTrack, channels) == 80, "LibTrack v7 prefix");
static_assert(offsetof(LibTrack, kind) == 81 && offsetof(LibTrack, sub_hi) == 82, "LibTrack v9 fields");
static_assert(sizeof(LibAlbum) == 80, "LibAlbum layout");
static_assert(offsetof(LibAlbum, art_cid) == 56, "LibAlbum v10 prefix");
static_assert(sizeof(LibArtist) == 20, "LibArtist layout");
static_assert(sizeof(LibHeader) == 96, "LibHeader layout");
static_assert(std::char_traits<char>::length(kAreaPrefix) == kAreaPrefixLen, "area prefix length");

bool area_rel(std::string_view rel) { return rel.compare(0, kAreaPrefixLen, kAreaPrefix) == 0; }

bool in_dir(const std::string& dir, std::string_view path)
{
    return path.size() > dir.size() + 1 && !path.compare(0, dir.size(), dir) && path[dir.size()] == '/';
}

std::string media_path(const std::string& root, const std::string& area, std::string_view rel)
{
    std::string out;
    if (!area.empty() && area_rel(rel))
        out.append(area).append(1, '/').append(rel.substr(kAreaPrefixLen));
    else
        out.append(root).append(1, '/').append(rel);
    return out;
}

bool media_rel(const std::string& root, const std::string& area, std::string_view path, std::string& rel)
{
    if (!area.empty() && in_dir(area, path)) {
        rel.assign(kAreaPrefix).append(path.substr(area.size() + 1));
        return true;
    }
    if (!in_dir(root, path))
        return false;
    rel.assign(path.substr(root.size() + 1));
    return true;
}

namespace {

constexpr size_t kPathHead = 24, kPathTail = 16, kRecHead = 42;
constexpr size_t kTrackV7 = 80, kAlbumV10 = 56;
constexpr uint32_t kIdsVersion = 1;
constexpr size_t kIdsCap = 4u << 20;

struct IdsHead {
    char magic[8];
    uint32_t version, albums, rows, lib_crc;
    uint64_t paths_stamp;
    uint32_t crc, pad;
};

struct IdsRow {
    uint32_t album;
    uint8_t state, pad[3];
    uint64_t art_key, first_key, art_cid, first_cid;
};

static_assert(sizeof(IdsHead) == 40 && sizeof(IdsRow) == 40, "albumids.bin layout");

bool kept_cid(Cid c) { return c == Cid::Computed || c == Cid::Failed; }

const char* head_error(const LibHeader& h, uint64_t size)
{
    if (memcmp(h.magic, kLibMagic, 8) != 0)
        return "magic";
    if ((h.version < 7 || h.version > kLibReadVersion) || h.header_bytes != sizeof(LibHeader))
        return "version";
    if (size > kLibCap || h.body_bytes != size - sizeof h)
        return "crc";
    return nullptr;
}

bool range(uint32_t off, uint64_t count, size_t elem, size_t total)
{
    return off <= total && count * elem <= total - off;
}

bool pread_all(int fd, void* buf, size_t n, uint64_t off)
{
    uint8_t* p = (uint8_t*)buf;
    while (n > 0) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

int open_paths(const std::string& dir, uint64_t stamp, std::string* err)
{
    int fd = ::open((dir + "/" + kPathsFile).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (err)
            *err = "paths missing";
        return -1;
    }
    uint8_t ph[kPathHead];
    uint64_t have = 0;
    bool head_ok = pread_all(fd, ph, sizeof ph, 0) && memcmp(ph, kPathMagic, 8) == 0;
    if (head_ok)
        memcpy(&have, ph + 16, 8);
    if (!head_ok || have != stamp) {
        ::close(fd);
        if (err)
            *err = "paths stamp";
        return -1;
    }
    return fd;
}

int lib_head(const std::string& path, uint64_t& stamp, const char*& why)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        why = "missing";
        return errno == ENOENT ? 0 : -1;
    }
    struct stat st;
    LibHeader h;
    bool got = fstat(fd, &st) == 0 && (uint64_t)st.st_size >= sizeof h && pread_all(fd, &h, sizeof h, 0);
    ::close(fd);
    why = got ? head_error(h, (uint64_t)st.st_size) : "short";
    if (why)
        return 1;
    stamp = h.paths_stamp;
    return 2;
}

std::atomic<bool> books{kBooksDefault};

void put_rec(std::vector<uint8_t>& b, const PathRec& r)
{
    uint16_t len = (uint16_t)r.path.size();
    size_t at = b.size();
    b.resize(at + kRecHead + len);
    uint8_t* p = b.data() + at;
    memcpy(p, &r.id, 8);
    memcpy(p + 8, &r.mtime, 8);
    memcpy(p + 16, &r.size, 8);
    memcpy(p + 24, &r.cue_mtime, 8);
    memcpy(p + 32, &r.cue_size, 8);
    memcpy(p + 40, &len, 2);
    memcpy(p + kRecHead, r.path.data(), len);
}

}

bool books_on() { return books.load(std::memory_order_relaxed); }

void set_books_on(bool on) { books.store(on, std::memory_order_relaxed); }

Snapshot::Snapshot()
{
    static std::atomic<uint32_t> next{0};
    gen_ = ++next;
}

Snapshot::~Snapshot()
{
    if (paths_fd_ >= 0)
        ::close(paths_fd_);
}

std::shared_ptr<const Snapshot> Snapshot::from(std::vector<uint8_t> bytes, int paths_fd, std::string* err)
{
    std::shared_ptr<Snapshot> s(new Snapshot);
    s->bytes_ = std::move(bytes);
    s->base_ = s->bytes_.data();
    s->size_ = s->bytes_.size();
    s = make(std::move(s), paths_fd, err);
    if (s && !s->wide_albums_.empty())
        s->states(s->wide_albums_.data(), nullptr);
    return s;
}

const char* Snapshot::map(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "missing";
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > kLibCap) {
        ::close(fd);
        return "missing";
    }
    if ((size_t)st.st_size < sizeof(LibHeader)) {
        ::close(fd);
        return "short";
    }
    size_t n = (size_t)st.st_size;
    void* p = mmap(nullptr, n, PROT_READ, MAP_PRIVATE, fd, 0);
    int e = errno;
    ::close(fd);
    if (p == MAP_FAILED) {
        fprintf(stderr, "funeos: %s not mapped: %s\n", path.c_str(), strerror(e));
        return "map";
    }
    map_ = std::shared_ptr<void>(p, [n](void* q) { munmap(q, n); });
    base_ = (const uint8_t*)p;
    size_ = n;
    return nullptr;
}

std::shared_ptr<Snapshot> Snapshot::make(std::shared_ptr<Snapshot> s, int paths_fd, std::string* err)
{
    auto fail = [&](const char* why) -> std::shared_ptr<Snapshot> {
        if (err)
            *err = why;
        if (paths_fd >= 0)
            ::close(paths_fd);
        return nullptr;
    };
    const uint8_t* b = s->base_;
    size_t total = s->size_;
    if (total < sizeof(LibHeader))
        return fail("short");
    LibHeader h;
    memcpy(&h, b, sizeof h);
    if (const char* why = head_error(h, total))
        return fail(why);
    if (h.version < 10)
        h.n_artist_links = h.n_links;
    size_t stride = h.version < 8 ? kTrackV7 : sizeof(LibTrack);
    size_t astride = h.version < 11 ? kAlbumV10 : sizeof(LibAlbum);
    if (crc32(b + sizeof h, h.body_bytes) != h.crc)
        return fail("crc");
    if (!range(h.off_pool, h.n_pool, 1, total) || !range(h.off_tracks, h.n_tracks, stride, total) ||
        !range(h.off_albums, h.n_albums, astride, total) ||
        !range(h.off_artists, h.n_artists, sizeof(LibArtist), total) ||
        !range(h.off_album_tracks, h.n_tracks, 4, total) || !range(h.off_artist_tracks, h.n_artist_links, 4, total) ||
        !range(h.off_song_order, h.n_tracks, 4, total) || !range(h.off_album_order, h.n_albums, 4, total) ||
        !range(h.off_artist_order, h.n_artists, 4, total) || h.off_track_artists < sizeof h ||
        !range(h.off_track_artists, h.n_links, 4, total) ||
        (h.off_tracks | h.off_albums) % 8 != 0 ||
        (h.off_artists | h.off_album_tracks | h.off_artist_tracks | h.off_song_order | h.off_album_order |
         h.off_artist_order | h.off_track_artists) % 4 != 0)
        return fail("layout");
    if (h.n_pool == 0 || b[h.off_pool + h.n_pool - 1] != 0)
        return fail("pool");
    s->paths_fd_ = paths_fd;
    paths_fd = -1;
    s->head_ = h;
    s->point();
    if (stride != sizeof(LibTrack)) {
        s->wide_.assign(h.n_tracks, LibTrack{});
        for (uint32_t i = 0; i < h.n_tracks; i++)
            memcpy(&s->wide_[i], b + h.off_tracks + (size_t)i * stride, stride);
        s->tracks_ = s->wide_.data();
    }
    if (astride != sizeof(LibAlbum)) {
        s->wide_albums_.assign(h.n_albums, LibAlbum{});
        for (uint32_t i = 0; i < h.n_albums; i++)
            memcpy(&s->wide_albums_[i], b + h.off_albums + (size_t)i * astride, astride);
        s->albums_ = s->wide_albums_.data();
    }
    for (uint32_t i = 0; i < h.n_tracks; i++) {
        const LibTrack& t = s->tracks_[i];
        if (t.album >= h.n_albums || t.title >= h.n_pool || t.artist >= h.n_pool || t.genre >= h.n_pool ||
            t.section >= kSectionCount || t.artist_first > h.n_links ||
            (i && t.artist_first < s->tracks_[i - 1].artist_first) ||
            s->songs_[i] >= h.n_tracks || s->album_tracks_[i] >= h.n_tracks)
            return fail("track");
    }
    for (uint32_t i = 0; i < h.n_albums; i++) {
        const LibAlbum& a = s->albums_[i];
        if (a.title >= h.n_pool || a.artist >= h.n_pool || a.scope >= h.n_pool ||
            (uint64_t)a.first + a.count > h.n_tracks || a.section >= kSectionCount ||
            (a.art_track != kNone && a.art_track >= h.n_tracks) || (a.art_name != kNone && a.art_name >= h.n_pool) ||
            s->album_ord_[i] >= h.n_albums)
            return fail("album");
    }
    for (uint32_t i = 0; i < h.n_artists; i++) {
        const LibArtist& a = s->artists_[i];
        if (a.name >= h.n_pool || (uint64_t)a.first + a.count > h.n_artist_links || a.section >= kSectionCount ||
            s->artist_ord_[i] >= h.n_artists)
            return fail("artist");
    }
    for (uint32_t i = 0; i < h.n_artist_links; i++)
        if (s->artist_tracks_[i] >= h.n_tracks)
            return fail("link");
    for (uint32_t i = 0; i < h.n_links; i++)
        if (s->track_artists_[i] >= h.n_artists)
            return fail("link");
    s->music();
    return s;
}

void Snapshot::point()
{
    const LibHeader& h = head_;
    if (parts_) {
        pool_ = parts_->pool.data();
        tracks_ = parts_->tracks.data();
        albums_ = parts_->albums.data();
        artists_ = parts_->artists.data();
        album_tracks_ = parts_->album_tracks.data();
        artist_tracks_ = parts_->artist_tracks.data();
        songs_ = parts_->songs.data();
        album_ord_ = parts_->album_order.data();
        artist_ord_ = parts_->artist_order.data();
        track_artists_ = parts_->track_artists.data();
        return;
    }
    const uint8_t* b = base_;
    pool_ = (const char*)b + h.off_pool;
    tracks_ = (const LibTrack*)(b + h.off_tracks);
    albums_ = (const LibAlbum*)(b + h.off_albums);
    artists_ = (const LibArtist*)(b + h.off_artists);
    album_tracks_ = (const uint32_t*)(b + h.off_album_tracks);
    artist_tracks_ = (const uint32_t*)(b + h.off_artist_tracks);
    songs_ = (const uint32_t*)(b + h.off_song_order);
    album_ord_ = (const uint32_t*)(b + h.off_album_order);
    artist_ord_ = (const uint32_t*)(b + h.off_artist_order);
    track_artists_ = (const uint32_t*)(b + h.off_track_artists);
}

void Snapshot::music()
{
    auto cut = [](uint32_t n, const auto& music) {
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (music(mid))
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    };
    music_[0] = cut(tracks(), [this](uint32_t i) { return !tracks_[songs_[i]].kind; });
    music_[1] = cut(albums(), [this](uint32_t i) { return !book_album(album_ord_[i]); });
    music_[2] = cut(artists(), [this](uint32_t i) {
        return !artists_[artist_ord_[i]].count || artist_music(artist_ord_[i]) > 0;
    });
}

uint32_t Snapshot::artist_music(uint32_t artist) const
{
    const LibArtist& a = artists_[artist];
    const uint32_t* from = artist_tracks_ + a.first;
    auto music = [this](uint32_t t) { return !tracks_[t].kind; };
    return (uint32_t)(std::partition_point(from, from + a.count, music) - from);
}

bool Snapshot::book_album(uint32_t album) const
{
    const LibAlbum& a = albums_[album];
    return a.count && tracks_[album_tracks_[a.first]].kind;
}

std::vector<Segment> Snapshot::segments() const
{
    static const uint8_t zeros[8] = {};
    std::vector<Segment> v;
    v.push_back({&head_, sizeof head_});
    if (!parts_) {
        v.push_back({base_ + sizeof head_, size_ - sizeof head_});
        return v;
    }
    size_t at = sizeof head_;
    auto add = [&](const void* p, size_t n) {
        if (n)
            v.push_back({p, n});
        at += n;
    };
    auto pad = [&]() { add(zeros, ((at + 7) & ~(size_t)7) - at); };
    const LibParts& q = *parts_;
    add(q.pool.data(), q.pool.size());
    pad();
    add(q.tracks.data(), q.tracks.size() * sizeof(LibTrack));
    add(packed_albums_.data(), packed_albums_.size());
    add(q.artists.data(), q.artists.size() * sizeof(LibArtist));
    pad();
    add(q.album_tracks.data(), q.album_tracks.size() * 4);
    add(q.artist_tracks.data(), q.artist_tracks.size() * 4);
    add(q.songs.data(), q.songs.size() * 4);
    add(q.album_order.data(), q.album_order.size() * 4);
    add(q.artist_order.data(), q.artist_order.size() * 4);
    add(q.track_artists.data(), q.track_artists.size() * 4);
    pad();
    return v;
}

std::vector<uint8_t> Snapshot::serialize() const
{
    std::vector<uint8_t> out;
    for (const Segment& g : segments())
        out.insert(out.end(), (const uint8_t*)g.p, (const uint8_t*)g.p + g.n);
    return out;
}

std::shared_ptr<const Snapshot> Snapshot::build(LibParts parts, uint64_t stamp, int paths_fd, const Snapshot* carry,
                                                const std::string& prefix)
{
    if (parts.artist_tracks.size() < parts.track_artists.size()) {
        if (paths_fd >= 0)
            ::close(paths_fd);
        return nullptr;
    }
    std::shared_ptr<Snapshot> s(new Snapshot);
    s->parts_ = std::make_unique<LibParts>(std::move(parts));
    s->paths_fd_ = paths_fd;
    s->prefix_ = prefix;
    const LibParts& q = *s->parts_;
    LibHeader& h = s->head_;
    memcpy(h.magic, kLibMagic, 8);
    h.version = kLibVersion;
    h.header_bytes = sizeof h;
    h.paths_stamp = stamp;
    h.n_tracks = (uint32_t)q.tracks.size();
    h.n_albums = (uint32_t)q.albums.size();
    h.n_artists = (uint32_t)q.artists.size();
    h.n_links = (uint32_t)q.track_artists.size();
    h.n_artist_links = (uint32_t)q.artist_tracks.size();
    h.n_pool = (uint32_t)q.pool.size();
    uint32_t at = sizeof h;
    auto pad = [&]() { at = (at + 7) & ~7u; };
    h.off_pool = at;
    at += h.n_pool;
    pad();
    h.off_tracks = at;
    at += h.n_tracks * (uint32_t)sizeof(LibTrack);
    h.off_albums = at;
    at += h.n_albums * (uint32_t)kAlbumV10;
    h.off_artists = at;
    at += h.n_artists * (uint32_t)sizeof(LibArtist);
    pad();
    h.off_album_tracks = at;
    at += h.n_tracks * 4;
    h.off_artist_tracks = at;
    at += h.n_artist_links * 4;
    h.off_song_order = at;
    at += h.n_tracks * 4;
    h.off_album_order = at;
    at += h.n_albums * 4;
    h.off_artist_order = at;
    at += h.n_artists * 4;
    h.off_track_artists = at;
    at += h.n_links * 4;
    pad();
    h.body_bytes = at - (uint32_t)sizeof h;
    s->point();
    s->states(s->parts_->albums.data(), carry);
    s->packed_albums_.resize((size_t)h.n_albums * kAlbumV10);
    for (uint32_t i = 0; i < h.n_albums; i++)
        memcpy(s->packed_albums_.data() + (size_t)i * kAlbumV10, &q.albums[i], kAlbumV10);
    uint32_t crc = 0;
    std::vector<Segment> segs = s->segments();
    for (size_t i = 1; i < segs.size(); i++)
        crc = crc32(segs[i].p, segs[i].n, crc);
    h.crc = crc;
    s->music();
    return s;
}

std::shared_ptr<const Snapshot> Snapshot::with_album_cids(const Snapshot& s, std::vector<AlbumCids> cids)
{
    int fd = s.paths_fd_ >= 0 ? fcntl(s.paths_fd_, F_DUPFD_CLOEXEC, 0) : -1;
    if (fd < 0)
        return nullptr;
    const LibHeader& h = s.head();
    if (s.map_ && h.version == kLibVersion) {
        std::shared_ptr<Snapshot> n(new Snapshot);
        n->map_ = s.map_;
        n->base_ = s.base_;
        n->size_ = s.size_;
        n->paths_fd_ = fd;
        n->prefix_ = s.prefix_;
        n->head_ = h;
        n->point();
        n->wide_albums_.assign(s.albums_, s.albums_ + h.n_albums);
        for (const AlbumCids& c : cids) {
            if (c.album >= n->wide_albums_.size())
                continue;
            LibAlbum& a = n->wide_albums_[c.album];
            a.cid_state = c.state;
            a.art_cid = c.art;
            a.first_cid = c.first;
        }
        n->albums_ = n->wide_albums_.data();
        n->states(n->wide_albums_.data(), nullptr);
        n->music();
        return n;
    }
    LibParts p;
    p.pool.assign(s.pool_, s.pool_ + h.n_pool);
    p.tracks.assign(s.tracks_, s.tracks_ + h.n_tracks);
    p.albums.assign(s.albums_, s.albums_ + h.n_albums);
    p.artists.assign(s.artists_, s.artists_ + h.n_artists);
    p.album_tracks.assign(s.album_tracks_, s.album_tracks_ + h.n_tracks);
    p.artist_tracks.assign(s.artist_tracks_, s.artist_tracks_ + h.n_artist_links);
    p.songs.assign(s.songs_, s.songs_ + h.n_tracks);
    p.album_order.assign(s.album_ord_, s.album_ord_ + h.n_albums);
    p.artist_order.assign(s.artist_ord_, s.artist_ord_ + h.n_artists);
    p.track_artists.assign(s.track_artists_, s.track_artists_ + h.n_links);
    for (const AlbumCids& c : cids) {
        if (c.album >= p.albums.size())
            continue;
        LibAlbum& a = p.albums[c.album];
        a.cid_state = c.state;
        a.art_cid = c.art;
        a.first_cid = c.first;
    }
    return build(std::move(p), h.paths_stamp, fd, nullptr, s.prefix_);
}

void Snapshot::states(LibAlbum* rows, const Snapshot* carry)
{
    auto kept = [](Cid c) { return c == Cid::Computed || c == Cid::Failed; };
    std::unordered_map<std::string, std::pair<Cid, uint64_t>> was;
    for (uint32_t a = 0; carry && a < carry->albums(); a++) {
        const LibAlbum& o = carry->album(a);
        Cid art = cid_art(o), first = cid_first(o);
        if (!kept(art) && !kept(first))
            continue;
        AlbumKeys k = album_keys(*carry, a);
        if (kept(art) && !k.art.empty())
            was.emplace(k.art, std::make_pair(art, o.art_cid));
        if (kept(first) && !k.first.empty())
            was.emplace(k.first, std::make_pair(first, o.first_cid));
    }
    for (uint32_t a = 0; a < albums(); a++) {
        LibAlbum& al = rows[a];
        AlbumKeys k = album_keys(*this, a);
        Cid art = cid_art(al), first = cid_first(al);
        uint64_t aid = al.art_cid, fid = al.first_cid;
        auto take = [&](bool none, const std::string& key, Cid& c, uint64_t& id) {
            if (none)
                c = Cid::None;
            else if (c == Cid::None)
                c = Cid::Pending;
            auto it = c == Cid::Pending && !key.empty() ? was.find(key) : was.end();
            if (it != was.end()) {
                c = it->second.first;
                id = it->second.second;
            }
            if (c != Cid::Computed)
                id = 0;
        };
        take(k.art_none, k.art, art, aid);
        take(k.first_none, k.first, first, fid);
        al.cid_state = cid_states(art, first);
        al.art_cid = aid;
        al.first_cid = fid;
    }
}

std::shared_ptr<const Snapshot> Snapshot::empty()
{
    std::vector<uint8_t> b(sizeof(LibHeader) + 8, 0);
    LibHeader h{};
    memcpy(h.magic, kLibMagic, 8);
    h.version = kLibVersion;
    h.header_bytes = sizeof h;
    h.n_pool = 1;
    h.off_pool = sizeof h;
    h.off_tracks = h.off_albums = sizeof h + 8;
    h.off_artists = h.off_album_tracks = h.off_artist_tracks = sizeof h + 8;
    h.off_song_order = h.off_album_order = h.off_artist_order = h.off_track_artists = sizeof h + 8;
    h.body_bytes = 8;
    h.crc = crc32(b.data() + sizeof h, 8);
    memcpy(b.data(), &h, sizeof h);
    return from(std::move(b), -1, nullptr);
}

std::shared_ptr<const Snapshot> Snapshot::load(const std::string& dir, std::string* err, const std::string& prefix)
{
    std::shared_ptr<Snapshot> s(new Snapshot);
    if (const char* why = s->map(dir + "/" + kLibFile)) {
        if (err)
            *err = why;
        return nullptr;
    }
    LibHeader h;
    memcpy(&h, s->base_, sizeof h);
    int fd = open_paths(dir, h.paths_stamp, err);
    if (fd < 0)
        return nullptr;
    PathsReader r;
    PathRec rec;
    uint32_t off;
    if (r.open(dir + "/" + kPathsFile, h.paths_stamp))
        while (r.next(rec, off)) {
        }
    if (!r.verified()) {
        ::close(fd);
        fprintf(stderr, "funeos: %s/%s fails its count or crc, not loaded\n", dir.c_str(), kPathsFile);
        if (err)
            *err = "paths bad";
        return nullptr;
    }
    s = make(std::move(s), fd, err);
    if (s)
        s->prefix_ = prefix;
    if (s && !s->wide_albums_.empty())
        s->read_ids(dir);
    return s;
}

std::shared_ptr<const Snapshot> Snapshot::mapped(const Snapshot& built, const std::string& dir, std::string* err)
{
    std::shared_ptr<Snapshot> s(new Snapshot);
    const char* why = s->map(dir + "/" + kLibFile);
    if (!why && memcmp(s->base_, &built.head_, sizeof(LibHeader)) != 0)
        why = "header differs";
    int fd = why || built.paths_fd_ < 0 ? -1 : fcntl(built.paths_fd_, F_DUPFD_CLOEXEC, 0);
    if (!why && fd < 0)
        why = "paths not open";
    if (why) {
        if (err)
            *err = why;
        return nullptr;
    }
    s = make(std::move(s), fd, err);
    if (s)
        s->prefix_ = built.prefix_;
    if (s && !s->wide_albums_.empty()) {
        s->wide_albums_.assign(built.albums_, built.albums_ + built.albums());
        s->albums_ = s->wide_albums_.data();
    }
    return s;
}

void Snapshot::read_ids(const std::string& dir)
{
    std::string path = dir + "/" + kAlbumIdsFile;
    std::vector<uint8_t> b;
    std::vector<IdsRow> rows;
    IdsHead h{};
    if (read_file(path, b, kIdsCap)) {
        if (b.size() >= sizeof h)
            memcpy(&h, b.data(), sizeof h);
        size_t n = b.size() >= sizeof h ? (b.size() - sizeof h) / sizeof(IdsRow) : 0;
        if (b.size() < sizeof h || memcmp(h.magic, kAlbumIdsMagic, 8) != 0 || h.version != kIdsVersion ||
            h.rows != n || b.size() != sizeof h + n * sizeof(IdsRow) ||
            crc32(b.data() + sizeof h, n * sizeof(IdsRow)) != h.crc) {
            fprintf(stderr, "funeos: %s not read, its art ids computed again\n", path.c_str());
        } else {
            rows.resize(n);
            memcpy(rows.data(), b.data() + sizeof h, n * sizeof(IdsRow));
        }
    }
    bool same = !rows.empty() && h.lib_crc == head_.crc && h.albums == albums() && rows.size() == albums() &&
                h.paths_stamp == head_.paths_stamp;
    for (uint32_t a = 0; same && a < albums(); a++)
        same = rows[a].album == a;
    if (same) {
        for (const IdsRow& r : rows) {
            LibAlbum& al = wide_albums_[r.album];
            al.cid_state = r.state;
            al.art_cid = r.art_cid;
            al.first_cid = r.first_cid;
        }
        return;
    }
    states(wide_albums_.data(), nullptr);
    std::unordered_map<uint64_t, std::pair<Cid, uint64_t>> was;
    for (const IdsRow& r : rows) {
        LibAlbum o{};
        o.cid_state = r.state;
        if (kept_cid(cid_art(o)) && r.art_key)
            was.emplace(r.art_key, std::make_pair(cid_art(o), r.art_cid));
        if (kept_cid(cid_first(o)) && r.first_key)
            was.emplace(r.first_key, std::make_pair(cid_first(o), r.first_cid));
    }
    for (uint32_t a = 0; a < albums() && !was.empty(); a++) {
        LibAlbum& al = wide_albums_[a];
        Cid art = cid_art(al), first = cid_first(al);
        if (art != Cid::Pending && first != Cid::Pending)
            continue;
        AlbumKeys k = album_keys(*this, a);
        auto take = [&](const std::string& key, Cid& c, uint64_t& id) {
            auto it = c == Cid::Pending && !key.empty() ? was.find(hash64(key)) : was.end();
            if (it == was.end())
                return;
            c = it->second.first;
            id = c == Cid::Computed ? it->second.second : 0;
        };
        take(k.art, art, al.art_cid);
        take(k.first, first, al.first_cid);
        al.cid_state = cid_states(art, first);
    }
}

bool Snapshot::write_ids(const std::string& dir, mode_t mode) const
{
    std::vector<IdsRow> rows(albums());
    for (uint32_t a = 0; a < albums(); a++) {
        const LibAlbum& al = album(a);
        Cid art = cid_art(al), first = cid_first(al);
        IdsRow& r = rows[a];
        r.album = a;
        r.state = al.cid_state;
        r.art_cid = al.art_cid;
        r.first_cid = al.first_cid;
        if (!kept_cid(art) && !kept_cid(first))
            continue;
        AlbumKeys k = album_keys(*this, a);
        r.art_key = kept_cid(art) && !k.art.empty() ? hash64(k.art) : 0;
        r.first_key = kept_cid(first) && !k.first.empty() ? hash64(k.first) : 0;
    }
    IdsHead h{};
    memcpy(h.magic, kAlbumIdsMagic, 8);
    h.version = kIdsVersion;
    h.albums = albums();
    h.rows = (uint32_t)rows.size();
    h.lib_crc = head_.crc;
    h.paths_stamp = head_.paths_stamp;
    h.crc = crc32(rows.data(), rows.size() * sizeof(IdsRow));
    std::vector<Segment> segs = {{&h, sizeof h}};
    if (!rows.empty())
        segs.push_back({rows.data(), rows.size() * sizeof(IdsRow)});
    std::string path = dir + "/" + kAlbumIdsFile;
    if (write_atomic(path, segs, "", mode))
        return true;
    fprintf(stderr, "funeos: %s: write failed: %s\n", path.c_str(), strerror(errno));
    return false;
}

bool Snapshot::probe(const std::string& dir, std::string* err)
{
    uint64_t stamp = 0;
    const char* why = nullptr;
    if (lib_head(dir + "/" + kLibFile, stamp, why) != 2) {
        if (err)
            *err = why;
        return false;
    }
    int pf = open_paths(dir, stamp, err);
    if (pf < 0)
        return false;
    ::close(pf);
    return true;
}

std::string track_key(const std::string& rel, uint16_t sub)
{
    return sub ? rel + "#" + std::to_string(sub) : rel;
}

bool read_path_rec(int fd, uint32_t off, PathRec& out)
{
    uint8_t h[kRecHead];
    if (fd < 0 || !pread_all(fd, h, sizeof h, off))
        return false;
    uint16_t len;
    memcpy(&out.id, h, 8);
    memcpy(&out.mtime, h + 8, 8);
    memcpy(&out.size, h + 16, 8);
    memcpy(&out.cue_mtime, h + 24, 8);
    memcpy(&out.cue_size, h + 32, 8);
    memcpy(&len, h + 40, 2);
    out.path.resize(len);
    return len == 0 || pread_all(fd, &out.path[0], len, (uint64_t)off + kRecHead);
}

bool Snapshot::path(uint32_t i, PathRec& out) const
{
    if (!rel(i, out))
        return false;
    if (!prefix_.empty())
        out.path.insert(0, prefix_);
    return true;
}

bool Snapshot::rel(uint32_t i, PathRec& out) const
{
    if (i >= tracks() || !read_path_rec(paths_fd_, tracks_[i].path, out))
        return false;
    uint32_t first = i;
    while (first && track_sub(tracks_[first]) && tracks_[first - 1].path == tracks_[i].path)
        first--;
    return out.id == tracks_[first].id;
}

namespace {

std::atomic<uint32_t> paths_calls{0};

}

uint32_t Snapshot::paths_reads() { return paths_calls.load(); }

bool Snapshot::paths(const std::vector<uint32_t>& tracks, std::vector<std::string>& out, std::vector<uint8_t>& ok,
                     const std::atomic<bool>* cancel, const std::string& prefix, const std::string& area) const
{
    auto room = [&out](const std::vector<uint32_t>& lens) {
        out.assign(lens.size(), std::string());
        for (size_t i = 0; i < lens.size(); i++)
            out[i].resize(lens[i]);
    };
    auto at = [&out](uint32_t i, size_t len) {
        out[i].resize(len);
        return out[i].data();
    };
    if (!paths(tracks, room, at, ok, cancel, prefix, area))
        return false;
    for (size_t i = 0; i < out.size(); i++)
        if (!ok[i])
            out[i].clear();
    return true;
}

bool Snapshot::paths(const std::vector<uint32_t>& tracks,
                     const std::function<void(const std::vector<uint32_t>& lens)>& room,
                     const std::function<char*(uint32_t i, size_t len)>& place, std::vector<uint8_t>& ok,
                     const std::atomic<bool>* cancel, const std::string& prefix, const std::string& area) const
{
    paths_calls++;
    bool all_area = !area.empty() && area_rel(prefix_), some_area = !area.empty() && prefix_.empty();
    constexpr uint64_t kWindow = 64 * 1024, kSlack = 1024;
    ok.assign(tracks.size(), 0);
    std::vector<uint64_t> keys;
    keys.reserve(tracks.size());
    for (uint32_t i = 0; i < (uint32_t)tracks.size(); i++)
        if (tracks[i] < this->tracks())
            keys.push_back((uint64_t)tracks_[tracks[i]].path << 32 | i);
    auto at = [&](uint32_t k) -> uint64_t { return keys[k] >> 32; };
    std::sort(keys.begin(), keys.end());
    std::vector<uint8_t> buf;
    uint64_t base = 0;
    auto load = [&](uint64_t off, uint64_t n) {
        buf.resize(n);
        size_t got = 0;
        while (got < n) {
            ssize_t r = pread(paths_fd_, buf.data() + got, n - got, (off_t)(off + got));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            got += (size_t)r;
        }
        buf.resize(got);
        base = off;
    };
    auto has = [&](uint64_t off, uint64_t n) { return off >= base && off + n <= base + buf.size(); };
    std::vector<uint32_t> lens(tracks.size(), 0);
    const std::string head = all_area ? area + "/" + prefix_.substr(kAreaPrefixLen) : prefix + prefix_;
    const std::string area_head = area + "/";
    auto walk = [&](bool fill) {
        buf.clear();
        base = 0;
        for (uint32_t k = 0; k < (uint32_t)keys.size(); k++) {
            if (cancel && !(k & 255) && cancel->load(std::memory_order_relaxed))
                return false;
            uint64_t off = at(k);
            if (!has(off, kRecHead)) {
                uint32_t j = k;
                while (j + 1 < keys.size() && at(j + 1) < off + kWindow)
                    j++;
                load(off, at(j) - off + kRecHead + kSlack);
            }
            if (!has(off, kRecHead))
                continue;
            uint16_t len;
            memcpy(&len, buf.data() + (off - base) + 40, 2);
            if (!has(off, kRecHead + len))
                load(off, kRecHead + len);
            if (!has(off, kRecHead + len))
                continue;
            uint32_t i = (uint32_t)keys[k], t = tracks[i], first = t;
            while (first && track_sub(tracks_[first]) && tracks_[first - 1].path == tracks_[t].path)
                first--;
            uint64_t id;
            memcpy(&id, buf.data() + (off - base), 8);
            if (id != tracks_[first].id)
                continue;
            std::string_view rest((const char*)buf.data() + (off - base) + kRecHead, len);
            const std::string* first_part = &head;
            if (!all_area && some_area && area_rel(rest)) {
                first_part = &area_head;
                rest.remove_prefix(kAreaPrefixLen);
            }
            size_t size = first_part->size() + rest.size();
            if (!fill) {
                lens[i] = (uint32_t)size;
                ok[i] = 1;
                continue;
            }
            char* w = place(i, size);
            if (!w)
                continue;
            memcpy(w, first_part->data(), first_part->size());
            memcpy(w + first_part->size(), rest.data(), rest.size());
            ok[i] = 1;
        }
        return true;
    };
    if (!walk(false))
        return false;
    room(lens);
    std::fill(ok.begin(), ok.end(), 0);
    return walk(true);
}

PathsWriter::~PathsWriter() { abort(); }

bool PathsWriter::open(const std::string& path, uint64_t stamp, mode_t mode)
{
    abort();
    path_ = path;
    fd_ = open_staged(path + ".tmp", mode);
    full_ = fd_ < 0 && errno == ENOSPC;
    if (fd_ < 0)
        return false;
    buf_.assign(kPathHead, 0);
    memcpy(buf_.data(), kPathMagic, 8);
    uint32_t v = kLibVersion;
    memcpy(buf_.data() + 8, &v, 4);
    memcpy(buf_.data() + 16, &stamp, 8);
    pos_ = kPathHead;
    crc_ = 0;
    count_ = 0;
    ok_ = true;
    return true;
}

bool PathsWriter::flush()
{
    size_t done = 0;
    while (ok_ && done < buf_.size()) {
        ssize_t w = write(fd_, buf_.data() + done, buf_.size() - done);
        if (w < 0 && errno == EINTR)
            continue;
        full_ = full_ || (w < 0 && errno == ENOSPC);
        if (w <= 0)
            ok_ = false;
        else
            done += (size_t)w;
    }
    buf_.clear();
    return ok_;
}

bool PathsWriter::add(const PathRec& r, uint32_t& off)
{
    if (fd_ < 0 || !ok_ || r.path.size() > 0xFFFF || pos_ > 0xFFFF0000u)
        return false;
    off = (uint32_t)pos_;
    size_t at = buf_.size();
    put_rec(buf_, r);
    crc_ = crc32(buf_.data() + at, buf_.size() - at, crc_);
    pos_ += buf_.size() - at;
    count_++;
    if (buf_.size() >= 64 * 1024)
        flush();
    return ok_;
}

bool PathsWriter::seal()
{
    if (fd_ < 0)
        return false;
    uint8_t t[kPathTail];
    memcpy(t, &crc_, 4);
    memcpy(t + 4, &count_, 4);
    memcpy(t + 8, kPathEnd, 8);
    buf_.insert(buf_.end(), t, t + sizeof t);
    bool ok = flush();
    if (ok && fsync(fd_) != 0) {
        ok = false;
        full_ = errno == ENOSPC;
    }
    ok = ::close(fd_) == 0 && ok;
    fd_ = -1;
    sealed_ = ok;
    if (!ok)
        unlink((path_ + ".tmp").c_str());
    return ok;
}

void PathsWriter::abort()
{
    if (fd_ < 0 && !sealed_)
        return;
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
    sealed_ = false;
    unlink((path_ + ".tmp").c_str());
}

PathsReader::~PathsReader()
{
    if (fd_ >= 0)
        ::close(fd_);
}

bool PathsReader::open(const std::string& path, uint64_t stamp)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    return fd >= 0 && open(fd, stamp);
}

bool PathsReader::open(int fd, uint64_t stamp)
{
    fd_ = fd;
    off_t end = lseek(fd_, 0, SEEK_END);
    uint8_t h[kPathHead], t[kPathTail];
    uint64_t s = 0;
    if (end < (off_t)(kPathHead + kPathTail) || !pread_all(fd_, h, sizeof h, 0) ||
        !pread_all(fd_, t, sizeof t, (uint64_t)end - kPathTail) || memcmp(h, kPathMagic, 8) != 0 ||
        memcmp(t + 8, kPathEnd, 8) != 0)
        return false;
    memcpy(&s, h + 16, 8);
    if (s != stamp)
        return false;
    memcpy(&want_crc_, t, 4);
    memcpy(&want_, t + 4, 4);
    size_ = (uint64_t)end - kPathTail;
    file_pos_ = kPathHead;
    crc_ = 0;
    return true;
}

bool PathsReader::fill(size_t n)
{
    if (buf_.size() - head_ >= n)
        return true;
    buf_.erase(buf_.begin(), buf_.begin() + (long)head_);
    head_ = 0;
    size_t want = std::max<size_t>(n, 64 * 1024);
    uint64_t left = size_ - file_pos_;
    if (left == 0)
        return false;
    size_t take = (size_t)std::min<uint64_t>(want, left);
    size_t at = buf_.size();
    buf_.resize(at + take);
    if (!pread_all(fd_, buf_.data() + at, take, file_pos_)) {
        ok_ = false;
        return false;
    }
    file_pos_ += take;
    return buf_.size() - head_ >= n || fill(n);
}

bool PathsReader::next(PathRec& r, uint32_t& off)
{
    if (fd_ < 0 || !ok_ || done_)
        return false;
    uint64_t at = file_pos_ - (buf_.size() - head_);
    if (at >= size_) {
        done_ = true;
        ok_ = ok_ && count_ == want_ && crc_ == want_crc_;
        return false;
    }
    if (!fill(kRecHead)) {
        ok_ = false;
        return false;
    }
    uint16_t len;
    memcpy(&len, buf_.data() + head_ + 40, 2);
    if (!fill(kRecHead + len)) {
        ok_ = false;
        return false;
    }
    const uint8_t* p = buf_.data() + head_;
    memcpy(&r.id, p, 8);
    memcpy(&r.mtime, p + 8, 8);
    memcpy(&r.size, p + 16, 8);
    memcpy(&r.cue_mtime, p + 24, 8);
    memcpy(&r.cue_size, p + 32, 8);
    r.path.assign((const char*)p + kRecHead, len);
    crc_ = crc32(p, kRecHead + len, crc_);
    off = (uint32_t)at;
    head_ += kRecHead + len;
    count_++;
    return true;
}

namespace {

int paths_head(const std::string& path, uint64_t& stamp)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    uint8_t h[kPathHead];
    bool got = pread_all(fd, h, sizeof h, 0);
    ::close(fd);
    if (!got || memcmp(h, kPathMagic, 8) != 0)
        return 1;
    memcpy(&stamp, h + 16, 8);
    return 2;
}

int open_own(const std::string& path, uint64_t& size)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        if (errno != ENOENT && errno != ELOOP)
            fprintf(stderr, "funeos: %s not read: %s\n", path.c_str(), strerror(errno));
        if (fd >= 0)
            ::close(fd);
        return -1;
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1) {
        ::close(fd);
        return -1;
    }
    size = (uint64_t)st.st_size;
    return fd;
}

bool lib_binds(const std::string& path, uint64_t stamp)
{
    uint64_t size = 0;
    int fd = open_own(path, size);
    if (fd < 0)
        return false;
    std::vector<uint8_t> b;
    bool ok = size <= kLibCap;
    if (ok) {
        b.resize((size_t)size);
        errno = 0;
        ok = pread_all(fd, b.data(), b.size(), 0);
        if (!ok && errno)
            fprintf(stderr, "funeos: %s not read: %s\n", path.c_str(), strerror(errno));
    }
    ::close(fd);
    std::shared_ptr<const Snapshot> s = ok ? Snapshot::from(std::move(b), -1, nullptr) : nullptr;
    return s && s->head().paths_stamp == stamp;
}

bool paths_bind(const std::string& path, uint64_t stamp)
{
    uint64_t size = 0;
    int fd = open_own(path, size);
    if (fd < 0)
        return false;
    PathsReader r;
    PathRec rec;
    uint32_t off;
    if (r.open(fd, stamp))
        while (r.next(rec, off)) {
        }
    return r.verified();
}

}

std::string finish_pair(const std::string& dir, bool* unread)
{
    std::string lib_tmp = std::string(kLibFile) + ".tmp", paths_tmp = std::string(kPathsFile) + ".tmp";
    uint64_t ps = 0, ls = 0;
    const char* why = nullptr;
    int p = paths_head(dir + "/" + kPathsFile, ps), l = p < 0 ? 0 : lib_head(dir + "/" + kLibFile, ls, why);
    if (unread)
        *unread = p < 0 || l < 0;
    if (p < 0 || l < 0) {
        fprintf(stderr, "funeos: %s/%s not read: %s\n", dir.c_str(), p < 0 ? kPathsFile : kLibFile, strerror(errno));
        for (const std::string& t : {lib_tmp, paths_tmp})
            if (access((dir + "/" + t).c_str(), F_OK) == 0)
                return t;
        return "";
    }
    bool lib_side = p == 2 && (l < 2 || ls != ps) && lib_binds(dir + "/" + lib_tmp, ps);
    bool paths_side = l == 2 && (p < 2 || ps != ls) && paths_bind(dir + "/" + paths_tmp, ls);
    if (lib_side && paths_side) {
        fprintf(stderr, "funeos: %s: %s and %s both match, left as found\n", dir.c_str(), lib_tmp.c_str(),
                paths_tmp.c_str());
        return "";
    }
    if (!lib_side && !paths_side)
        return "";
    const std::string& tmp = lib_side ? lib_tmp : paths_tmp;
    std::string to = lib_side ? kLibFile : kPathsFile;
    bool synced = true;
    if (!rename_in(dir, {{tmp, to}}, synced)) {
        fprintf(stderr, "funeos: %s/%s not finished: %s\n", dir.c_str(), tmp.c_str(), strerror(errno));
        return tmp;
    }
    fprintf(stderr, "funeos: %s/%s finished from %s%s\n", dir.c_str(), to.c_str(), tmp.c_str(),
            synced ? "" : ", dir not synced");
    return "";
}

}
