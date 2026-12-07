#include "artid.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "md5.h"

namespace fd {

namespace {

constexpr size_t kIdBlock = 64u << 10;

ArtSource source(const std::string& root, const std::string& rel, uint32_t off, uint32_t len, ArtKind kind,
                 int64_t mtime, int64_t size)
{
    ArtSource a;
    a.path = root + "/" + rel;
    a.off = off;
    a.len = len;
    a.kind = kind;
    a.mtime = mtime;
    a.size = size;
    a.key = art_key(art_rel(rel), off, len, mtime, size);
    return a;
}

}

std::string art_rel(const std::string& rel)
{
    std::vector<std::string> parts;
    for (size_t at = 0; at <= rel.size();) {
        size_t cut = rel.find('/', at);
        if (cut == std::string::npos)
            cut = rel.size();
        std::string p = rel.substr(at, cut - at);
        if (p == "..") {
            if (!parts.empty())
                parts.pop_back();
        } else if (!p.empty() && p != ".") {
            parts.push_back(std::move(p));
        }
        at = cut + 1;
    }
    std::string out;
    for (const std::string& p : parts)
        out += (out.empty() ? "" : "/") + p;
    return out;
}

std::string art_key(const std::string& rel, uint32_t off, uint32_t len, int64_t mtime, int64_t size)
{
    return rel + '\n' + std::to_string(off) + ' ' + std::to_string(len) + ' ' + std::to_string(mtime) + ' ' +
           std::to_string(size);
}

bool album_source(const Snapshot& s, uint32_t album, const std::string& root, ArtSource& out)
{
    if (album >= s.albums())
        return false;
    const LibAlbum& al = s.album(album);
    PathRec pr;
    if (al.art_track == kNone || !al.art_kind || !s.path(al.art_track, pr))
        return false;
    std::string rel = pr.path;
    if (al.art_name != kNone) {
        size_t k = rel.rfind('/');
        rel = (k == std::string::npos ? "" : rel.substr(0, k + 1)) + s.str(al.art_name);
    }
    out = source(root, rel, al.art_off, al.art_len, (ArtKind)al.art_kind, al.art_mtime, al.art_size);
    return true;
}

std::vector<ArtSource> art_sources(const Snapshot& s, uint32_t track, const std::string& root)
{
    std::vector<ArtSource> v;
    if (track >= s.tracks())
        return v;
    const LibTrack& t = s.track(track);
    PathRec pr;
    if (t.art_kind && s.path(track, pr))
        v.push_back(source(root, pr.path, t.art_off, t.art_len, (ArtKind)t.art_kind, pr.mtime, pr.size));
    ArtSource b;
    if (album_source(s, t.album, root, b) && (v.empty() || b.path != v[0].path || b.off != v[0].off))
        v.push_back(std::move(b));
    return v;
}

Cid art_cid(const ArtSource& a, std::vector<uint8_t>& buf, const std::atomic<bool>* stop, uint64_t& id,
            uint64_t& bytes, int& err)
{
    id = 0;
    err = 0;
    int fd = ::open(a.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT && errno != ENOTDIR)
            err = errno;
        return Cid::Pending;
    }
    struct stat st;
    if (fstat(fd, &st) != 0)
        err = errno;
    if (err || (int64_t)st.st_mtime != a.mtime || (int64_t)st.st_size != a.size) {
        ::close(fd);
        return Cid::Pending;
    }
    Md5 sum;
    Cid r = Cid::Computed;
    off_t from = 0, n = 0;
    if (a.kind == ArtKind::Ogg) {
        std::vector<uint8_t> img;
        bool cut = false;
        if (ogg_picture(fd, (uint64_t)st.st_size, img, &err, stop, &cut)) {
            sum.update(img.data(), img.size());
            bytes += img.size();
        } else {
            r = err || cut ? Cid::Pending : Cid::Failed;
        }
    } else {
        uint64_t end = a.len ? (uint64_t)a.off + a.len : (uint64_t)st.st_size;
        if (end <= a.off || end > (uint64_t)st.st_size || end - a.off > kArtIdCap)
            r = Cid::Failed;
        from = (off_t)a.off;
        buf.resize(kIdBlock);
        for (uint64_t at = a.off; r == Cid::Computed && at < end;) {
            if (stop && stop->load()) {
                r = Cid::Pending;
                break;
            }
            ssize_t got = pread(fd, buf.data(), (size_t)std::min<uint64_t>(buf.size(), end - at), (off_t)at);
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0) {
                err = got < 0 ? errno : EIO;
                r = Cid::Pending;
                break;
            }
            sum.update(buf.data(), (size_t)got);
            at += (uint64_t)got;
            bytes += (uint64_t)got;
            n = (off_t)(at - a.off);
        }
    }
    if (a.kind == ArtKind::Ogg || n)
        posix_fadvise(fd, from, n, POSIX_FADV_DONTNEED);
    ::close(fd);
    if (r != Cid::Computed)
        return r;
    uint8_t d[16];
    sum.digest(d);
    for (int i = 7; i >= 0; i--)
        id = id << 8 | d[i];
    if (!id)
        id = 1;
    return r;
}

}
