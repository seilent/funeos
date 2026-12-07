#include "upload.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/util.h"
#include "cardfs.h"

namespace fd {

std::string web_part_name(const std::string& path, uint64_t size, int64_t mtime)
{
    std::string key = path;
    key.push_back('\0');
    key += std::to_string(size);
    key.push_back('\0');
    key += std::to_string(mtime);
    char b[17];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)hash64(key));
    return b;
}

bool web_part_file(const std::string& name, std::string& part)
{
    for (const char* ext : {kWebPartExt, kWebInfGood, kWebInfNewest, kWebPartCopy}) {
        size_t n = strlen(ext);
        if (name.size() != 16 + n || name.compare(16, n, ext) != 0)
            continue;
        part = name.substr(0, 16);
        return part.find_first_not_of("0123456789abcdef") == std::string::npos;
    }
    return false;
}

size_t web_inf_size(size_t path_bytes) { return (kWebInfHead + kWebHashBytes + 2 + path_bytes + 4 + 511) & ~(size_t)511; }

std::vector<uint8_t> web_inf_bytes(const WebInf& r)
{
    std::vector<uint8_t> out(kWebInfMagic, kWebInfMagic + 8);
    for (uint64_t v : {r.seq, r.offset, r.size, (uint64_t)r.mtime, r.card, r.build})
        web_put_le(out, v, 8);
    out.insert(out.end(), r.mid.begin(), r.mid.end());
    web_put_le(out, r.path.size(), 2);
    out.insert(out.end(), r.path.begin(), r.path.end());
    web_put_le(out, crc32(out.data(), out.size()), 4);
    return out;
}

bool web_inf_parse(const uint8_t* p, size_t n, WebInf& out)
{
    size_t fixed = kWebInfHead + kWebHashBytes;
    if (n < fixed + 6 || memcmp(p, kWebInfMagic, 8) != 0)
        return false;
    size_t len = (size_t)web_get_le(p + fixed, 2);
    if (n < fixed + 2 + len + 4 || crc32(p, fixed + 2 + len) != (uint32_t)web_get_le(p + fixed + 2 + len, 4))
        return false;
    out.seq = web_get_le(p + 8, 8);
    out.offset = web_get_le(p + 16, 8);
    out.size = web_get_le(p + 24, 8);
    out.mtime = (int64_t)web_get_le(p + 32, 8);
    out.card = web_get_le(p + 40, 8);
    out.build = web_get_le(p + 48, 8);
    memcpy(out.mid.data(), p + kWebInfHead, kWebHashBytes);
    out.path.assign((const char*)p + fixed + 2, len);
    return out.offset <= out.size;
}

int web_inf_read(WebCardOps& o, int dir, const std::string& name, WebInf& out, bool& valid)
{
    valid = false;
    int fd = o.openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC, 0);
    if (fd < 0)
        return errno == ENOENT ? 0 : errno;
    struct stat st;
    if (o.fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        o.close(fd);
        return e;
    }
    std::vector<uint8_t> b((size_t)std::min<off_t>(st.st_size, (off_t)web_inf_size(1 << 16)));
    ssize_t got = b.empty() ? 0 : o.pread(fd, b.data(), b.size(), 0);
    int e = got < 0 ? errno : 0;
    o.close(fd);
    if (e)
        return e;
    valid = web_inf_parse(b.data(), (size_t)got, out);
    return 0;
}

int web_inf_write(WebCardOps& o, int dir, const std::string& name, const WebInf& r)
{
    std::vector<uint8_t> b = web_inf_bytes(r);
    int fd = o.openat(dir, name.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0);
    if (fd < 0)
        return errno;
    ssize_t w = o.pwrite(fd, b.data(), b.size(), 0);
    int e = w == (ssize_t)b.size() ? 0 : w < 0 ? errno : EIO;
    if (!e && o.fsync(fd) != 0)
        e = errno;
    o.close(fd);
    return e;
}

int web_inf_make(WebCardOps& o, int dir, int fat, const std::string& name, const WebInf& r)
{
    std::vector<uint8_t> b = web_inf_bytes(r);
    b.resize(web_inf_size(r.path.size()), 0);
    int fd = o.openat(dir, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0644);
    if (fd < 0)
        return errno;
    ssize_t w = o.pwrite(fd, b.data(), b.size(), 0);
    int e = w == (ssize_t)b.size() ? 0 : w < 0 ? errno : EIO;
    if (!e && fat >= 0 && o.fsync(fat) != 0)
        e = errno;
    if (!e && o.fsync(fd) != 0)
        e = errno;
    o.close(fd);
    if (!e && o.fsync(dir) != 0)
        e = errno;
    return e;
}

int web_part_write(WebCardOps& o, WebPart& p, int dir, int fat, const uint8_t* data, size_t n, uint64_t& durable)
{
    durable = 0;
    for (size_t done = 0; done < n;) {
        ssize_t w = o.pwrite(p.fd, data + done, n - done, (off_t)(p.at + done));
        if (w <= 0)
            return w < 0 ? errno : EIO;
        done += (size_t)w;
    }
    p.hash.add(data, n);
    p.at += n;
    while (p.at >= p.synced + kWebSyncBytes) {
        if (o.sync_range(p.fd, (off_t)p.synced, (off_t)kWebSyncBytes) != 0)
            return errno;
        p.synced += kWebSyncBytes;
    }
    if (p.at % (uint64_t)proto::fileMarkBytes)
        return 0;
    if (fat >= 0 && o.fsync(fat) != 0)
        return errno;
    if (o.fsync(p.fd) != 0)
        return errno;
    WebInf r = p.newest;
    r.seq = std::max(p.good.seq, p.newest.seq) + 1;
    r.offset = p.at;
    p.hash.save(r.mid.data());
    if (int e = web_inf_write(o, dir, p.name + kWebInfNewest, r))
        return e;
    p.newest = r;
    p.due = p.at;
    durable = p.at;
    return 0;
}

bool web_part_mark(WebCardOps& o, WebPart& p, int dir, const uint8_t* sha, int& err)
{
    err = 0;
    uint8_t h[32];
    if (!p.hash.end(h)) {
        err = EIO;
        return false;
    }
    if (web_same(h, sha, sizeof h)) {
        WebInf r = p.newest;
        if ((err = web_inf_write(o, dir, p.name + kWebInfGood, r)) != 0)
            return false;
        p.good = r;
        p.due = 0;
        return true;
    }
    uint64_t seq = std::max(p.good.seq, p.newest.seq);
    p.newest = p.good;
    p.newest.seq = seq;
    p.at = p.good.offset;
    p.hash.load(p.good.mid.data());
    p.synced = p.at - p.at % kWebSyncBytes;
    p.due = 0;
    return false;
}

}
