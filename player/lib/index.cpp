#include "index.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "util.h"

namespace fd {

static_assert(sizeof(LibTrack) == 56, "LibTrack layout");
static_assert(sizeof(LibAlbum) == 56, "LibAlbum layout");
static_assert(sizeof(LibArtist) == 20, "LibArtist layout");
static_assert(sizeof(LibHeader) == 96, "LibHeader layout");

namespace {

constexpr char kLibMagic[8] = {'F', 'D', 'L', 'I', 'B', 'R', 'A', 'Y'};
constexpr char kPathMagic[8] = {'F', 'D', 'P', 'A', 'T', 'H', 'S', '1'};
constexpr char kPathEnd[8] = {'F', 'D', 'P', 'A', 'T', 'H', 'E', 'N'};
constexpr size_t kPathHead = 24, kPathTail = 16, kRecHead = 26;
constexpr size_t kLibCap = 64u << 20;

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

void put_rec(std::vector<uint8_t>& b, const PathRec& r)
{
    uint16_t len = (uint16_t)r.path.size();
    size_t at = b.size();
    b.resize(at + kRecHead + len);
    uint8_t* p = b.data() + at;
    memcpy(p, &r.id, 8);
    memcpy(p + 8, &r.mtime, 8);
    memcpy(p + 16, &r.size, 8);
    memcpy(p + 24, &len, 2);
    memcpy(p + 26, r.path.data(), len);
}

}

Snapshot::~Snapshot()
{
    if (paths_fd_ >= 0)
        ::close(paths_fd_);
}

std::shared_ptr<const Snapshot> Snapshot::from(std::vector<uint8_t> bytes, int paths_fd, std::string* err)
{
    auto fail = [&](const char* why) -> std::shared_ptr<const Snapshot> {
        if (err)
            *err = why;
        if (paths_fd >= 0)
            ::close(paths_fd);
        return nullptr;
    };
    if (bytes.size() < sizeof(LibHeader))
        return fail("short");
    LibHeader h;
    memcpy(&h, bytes.data(), sizeof h);
    if (memcmp(h.magic, kLibMagic, 8) != 0)
        return fail("magic");
    if (h.version != kLibVersion || h.header_bytes != sizeof(LibHeader))
        return fail("version");
    size_t total = bytes.size();
    if (h.body_bytes != total - sizeof h || crc32(bytes.data() + sizeof h, h.body_bytes) != h.crc)
        return fail("crc");
    if (!range(h.off_pool, h.n_pool, 1, total) || !range(h.off_tracks, h.n_tracks, sizeof(LibTrack), total) ||
        !range(h.off_albums, h.n_albums, sizeof(LibAlbum), total) ||
        !range(h.off_artists, h.n_artists, sizeof(LibArtist), total) ||
        !range(h.off_album_tracks, h.n_tracks, 4, total) || !range(h.off_artist_tracks, h.n_links, 4, total) ||
        !range(h.off_song_order, h.n_tracks, 4, total) || !range(h.off_album_order, h.n_albums, 4, total) ||
        !range(h.off_artist_order, h.n_artists, 4, total) || (h.off_tracks | h.off_albums) % 8 != 0)
        return fail("layout");
    if (h.n_pool == 0 || bytes[h.off_pool + h.n_pool - 1] != 0)
        return fail("pool");
    std::shared_ptr<Snapshot> s(new Snapshot);
    s->bytes_ = std::move(bytes);
    s->paths_fd_ = paths_fd;
    const uint8_t* b = s->bytes_.data();
    s->pool_ = (const char*)b + h.off_pool;
    s->tracks_ = (const LibTrack*)(b + h.off_tracks);
    s->albums_ = (const LibAlbum*)(b + h.off_albums);
    s->artists_ = (const LibArtist*)(b + h.off_artists);
    s->album_tracks_ = (const uint32_t*)(b + h.off_album_tracks);
    s->artist_tracks_ = (const uint32_t*)(b + h.off_artist_tracks);
    s->songs_ = (const uint32_t*)(b + h.off_song_order);
    s->album_ord_ = (const uint32_t*)(b + h.off_album_order);
    s->artist_ord_ = (const uint32_t*)(b + h.off_artist_order);
    for (uint32_t i = 0; i < h.n_tracks; i++) {
        const LibTrack& t = s->tracks_[i];
        if (t.album >= h.n_albums || t.title >= h.n_pool || t.artist >= h.n_pool || t.genre >= h.n_pool ||
            s->songs_[i] >= h.n_tracks || s->album_tracks_[i] >= h.n_tracks)
            return fail("track");
    }
    for (uint32_t i = 0; i < h.n_albums; i++) {
        const LibAlbum& a = s->albums_[i];
        if (a.title >= h.n_pool || a.artist >= h.n_pool || (uint64_t)a.first + a.count > h.n_tracks ||
            (a.art_track != kNone && a.art_track >= h.n_tracks) || (a.art_name != kNone && a.art_name >= h.n_pool) ||
            s->album_ord_[i] >= h.n_albums)
            return fail("album");
    }
    for (uint32_t i = 0; i < h.n_artists; i++) {
        const LibArtist& a = s->artists_[i];
        if (a.name >= h.n_pool || (uint64_t)a.first + a.count > h.n_links || s->artist_ord_[i] >= h.n_artists)
            return fail("artist");
    }
    for (uint32_t i = 0; i < h.n_links; i++)
        if (s->artist_tracks_[i] >= h.n_tracks)
            return fail("link");
    return s;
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
    h.off_song_order = h.off_album_order = h.off_artist_order = sizeof h + 8;
    h.body_bytes = 8;
    h.crc = crc32(b.data() + sizeof h, 8);
    memcpy(b.data(), &h, sizeof h);
    return from(std::move(b), -1, nullptr);
}

std::shared_ptr<const Snapshot> Snapshot::load(const std::string& dir, std::string* err)
{
    std::vector<uint8_t> bytes;
    if (!read_file(dir + "/" + kLibFile, bytes, kLibCap)) {
        if (err)
            *err = "missing";
        return nullptr;
    }
    if (bytes.size() < sizeof(LibHeader)) {
        if (err)
            *err = "short";
        return nullptr;
    }
    LibHeader h;
    memcpy(&h, bytes.data(), sizeof h);
    int fd = ::open((dir + "/" + kPathsFile).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (err)
            *err = "paths missing";
        return nullptr;
    }
    uint8_t ph[kPathHead];
    uint64_t stamp = 0;
    bool head_ok = pread_all(fd, ph, sizeof ph, 0) && memcmp(ph, kPathMagic, 8) == 0;
    if (head_ok)
        memcpy(&stamp, ph + 16, 8);
    if (!head_ok || stamp != h.paths_stamp) {
        ::close(fd);
        if (err)
            *err = "paths stamp";
        return nullptr;
    }
    return from(std::move(bytes), fd, err);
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
    memcpy(&len, h + 24, 2);
    out.path.resize(len);
    return len == 0 || pread_all(fd, &out.path[0], len, (uint64_t)off + kRecHead);
}

bool Snapshot::path(uint32_t i, PathRec& out) const
{
    return i < tracks() && read_path_rec(paths_fd_, tracks_[i].path, out) && out.id == tracks_[i].id;
}

PathsWriter::~PathsWriter() { abort(); }

bool PathsWriter::open(const std::string& path, uint64_t stamp)
{
    abort();
    path_ = path;
    fd_ = ::open((path + ".tmp").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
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

bool PathsWriter::finish()
{
    if (fd_ < 0)
        return false;
    uint8_t t[kPathTail];
    memcpy(t, &crc_, 4);
    memcpy(t + 4, &count_, 4);
    memcpy(t + 8, kPathEnd, 8);
    buf_.insert(buf_.end(), t, t + sizeof t);
    bool ok = flush() && fsync(fd_) == 0;
    ok = ::close(fd_) == 0 && ok;
    fd_ = -1;
    std::string tmp = path_ + ".tmp";
    if (!ok || rename(tmp.c_str(), path_.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return fsync_dir(dir_of(path_));
}

void PathsWriter::abort()
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
        unlink((path_ + ".tmp").c_str());
    }
}

PathsReader::~PathsReader()
{
    if (fd_ >= 0)
        ::close(fd_);
}

bool PathsReader::open(const std::string& path, uint64_t stamp)
{
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0)
        return false;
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
    memcpy(&len, buf_.data() + head_ + 24, 2);
    if (!fill(kRecHead + len)) {
        ok_ = false;
        return false;
    }
    const uint8_t* p = buf_.data() + head_;
    memcpy(&r.id, p, 8);
    memcpy(&r.mtime, p + 8, 8);
    memcpy(&r.size, p + 16, 8);
    r.path.assign((const char*)p + kRecHead, len);
    crc_ = crc32(p, kRecHead + len, crc_);
    off = (uint32_t)at;
    head_ += kRecHead + len;
    count_++;
    return true;
}

}
