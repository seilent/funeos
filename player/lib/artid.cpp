#include "artid.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

#include "md5.h"

namespace fd {

namespace {

constexpr size_t kIdBlock = 64u << 10;

ArtSource source(const std::string& root, const std::string& area, const std::string& rel, uint32_t off, uint32_t len,
                 ArtKind kind, int64_t mtime, int64_t size)
{
    ArtSource a;
    a.path = media_path(root, area, rel);
    a.off = off;
    a.len = len;
    a.kind = kind;
    a.mtime = mtime;
    a.size = size;
    a.key = art_key(art_rel(rel), off, len, mtime, size);
    return a;
}

bool own_source(const Snapshot& s, uint32_t track, const std::string& root, const std::string& area, ArtSource& out)
{
    const LibTrack& t = s.track(track);
    PathRec pr;
    if (!t.art_kind || !s.path(track, pr))
        return false;
    out = source(root, area, pr.path, t.art_off, t.art_len, (ArtKind)t.art_kind, pr.mtime, pr.size);
    return true;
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

bool album_source(const Snapshot& s, uint32_t album, const std::string& root, ArtSource& out, const std::string& area)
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
    out = source(root, area, rel, al.art_off, al.art_len, (ArtKind)al.art_kind, al.art_mtime, al.art_size);
    out.cid = cid_art(al) == Cid::Computed ? al.art_cid : 0;
    return true;
}

std::vector<ArtSource> art_sources(const Snapshot& s, uint32_t track, const std::string& root, const std::string& area)
{
    std::vector<ArtSource> v;
    if (track >= s.tracks())
        return v;
    const LibTrack& t = s.track(track);
    ArtSource o, b;
    bool has_b = album_source(s, t.album, root, b, area);
    if (own_source(s, track, root, area, o)) {
        if (has_b && o.key == b.key) {
            o.cid = b.cid;
        } else if (t.album < s.albums()) {
            const LibAlbum& al = s.album(t.album);
            if (al.count && s.album_track(al.first) == track && cid_first(al) == Cid::Computed)
                o.cid = al.first_cid;
        }
        v.push_back(std::move(o));
    }
    if (has_b && (v.empty() || b.path != v[0].path || b.off != v[0].off))
        v.push_back(std::move(b));
    return v;
}

AlbumKeys album_keys(const Snapshot& s, uint32_t album)
{
    AlbumKeys k;
    const LibAlbum& al = s.album(album);
    uint32_t f = al.count ? s.album_track(al.first) : kNone;
    ArtSource b, o;
    bool has_b = album_source(s, album, "", b);
    bool has_o = f != kNone && own_source(s, f, "", "", o);
    if (has_b)
        k.art = b.key;
    if (has_o && has_b && o.key == b.key) {
        k.first_none = true;
        return k;
    }
    if (has_o)
        k.first = o.key;
    k.first_none = f == kNone || !s.track(f).art_kind;
    k.art_none = f == kNone || al.art_track == kNone || !al.art_kind ||
                 (has_o && has_b && b.path == o.path && b.off == o.off);
    return k;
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

bool album_art_id(const LibAlbum& a, uint64_t& id)
{
    Cid f = cid_first(a);
    if (f == Cid::Computed)
        id = a.first_cid;
    else if (f != Cid::Pending && cid_art(a) == Cid::Computed)
        id = a.art_cid;
    else
        return false;
    return true;
}

bool ids_due(const LibAlbum& a)
{
    Cid f = cid_first(a);
    return a.count && (f == Cid::Pending || (f != Cid::Computed && cid_art(a) == Cid::Pending));
}

bool ids_due(const Snapshot& s)
{
    for (uint32_t a = 0; a < s.albums(); a++)
        if (ids_due(s.album(a)))
            return true;
    return false;
}

IdsPass ids_pass(const Snapshot& s, const std::string& root, const std::atomic<bool>& cancel,
                 const std::function<bool()>& wish)
{
    IdsPass r;
    auto t0 = std::chrono::steady_clock::now();
    std::unordered_map<std::string, std::pair<Cid, uint64_t>> seen;
    std::vector<uint8_t> buf;
    struct stat rs;
    bool dev_ok = stat(root.c_str(), &rs) == 0;
    dev_t dev0 = dev_ok ? rs.st_dev : 0;
    auto answers = [&] { return dev_ok && stat(root.c_str(), &rs) == 0 && S_ISDIR(rs.st_mode) && rs.st_dev == dev0; };
    bool cut = false;
    for (uint32_t a = 0; a < s.albums() && !r.stopped && !cut; a++) {
        const LibAlbum& al = s.album(a);
        if (!ids_due(al))
            continue;
        if (cancel.load()) {
            r.stopped = true;
            break;
        }
        if (wish && wish())
            break;
        r.albums++;
        ArtSource b;
        bool has_b = album_source(s, a, root, b);
        Cid st[2] = {cid_art(al), cid_first(al)};
        uint64_t id[2] = {al.art_cid, al.first_cid};
        bool moved = false;
        for (const ArtSource& src : art_sources(s, s.album_track(al.first), root)) {
            int k = has_b && src.key == b.key ? 0 : 1;
            if (st[k] == Cid::Computed)
                break;
            if (st[k] != Cid::Pending)
                continue;
            auto it = seen.find(src.key);
            if (it != seen.end()) {
                st[k] = it->second.first;
                id[k] = it->second.second;
                r.carried++;
            } else {
                int err = 0;
                Cid c = art_cid(src, buf, &cancel, id[k], r.bytes, err);
                if (cancel.load()) {
                    r.stopped = true;
                    break;
                }
                if (c == Cid::Pending) {
                    r.pending++;
                    if (err) {
                        if (!r.io++)
                            fprintf(stderr, "funeos: scan art id %s: %s\n", src.path.c_str(), strerror(err));
                        cut = !answers();
                    }
                    break;
                }
                st[k] = c;
                seen.emplace(src.key, std::make_pair(c, id[k]));
                if (c == Cid::Computed)
                    r.read++;
                else
                    r.failed++;
            }
            moved = true;
            if (st[k] == Cid::Computed) {
                r.ids++;
                break;
            }
        }
        if (moved)
            r.cids.push_back({a, cid_states(st[0], st[1]), id[0], id[1]});
    }
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
    r.ms = (long long)ms.count();
    return r;
}

}
