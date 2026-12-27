#include "isoread.h"

#include <algorithm>
#include <cstring>
#include <unistd.h>

#include "../lib/util.h"

namespace fd::iso {

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool read_at(int fd, uint64_t off, void* dst, size_t n)
{
    uint8_t* d = (uint8_t*)dst;
    while (n > 0) {
        ssize_t r = pread(fd, d, n, (off_t)off);
        if (r <= 0)
            return false;
        d += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

bool extent_md5(int fd, const Extent& e, std::string& out, const std::atomic<bool>* cancel, Md5* whole)
{
    std::vector<uint8_t> buf(1 << 16);
    Md5 m;
    uint64_t off = (uint64_t)e.lba * kSector;
    uint32_t left = e.size;
    while (left > 0) {
        if (cancel && cancel->load())
            return false;
        size_t n = std::min<size_t>(left, buf.size());
        if (!read_at(fd, off, buf.data(), n))
            return false;
        m.update(buf.data(), n);
        if (whole)
            whole->update(buf.data(), n);
        off += n;
        left -= (uint32_t)n;
    }
    out = m.hex();
    return true;
}

bool read_dir(int fd, const Extent& at, bool joliet, Dir& out)
{
    if (at.size == 0 || at.size > (1u << 16))
        return false;
    std::vector<uint8_t> dir(at.size);
    if (!read_at(fd, (uint64_t)at.lba * kSector, dir.data(), dir.size()))
        return false;
    for (size_t i = 0; i < dir.size();) {
        uint8_t len = dir[i];
        if (len == 0) {
            i = (i / kSector + 1) * kSector;
            continue;
        }
        if (len < 34 || i + len > dir.size() || i % kSector + len > kSector)
            return false;
        size_t nl = std::min<size_t>(dir[i + 32], len - 33);
        const uint8_t* n = &dir[i + 33];
        std::string name;
        if (!joliet)
            name.assign((const char*)n, nl);
        for (size_t k = 0; joliet && nl > 1 && k + 1 < nl; k += 2) {
            if (n[k] != 0 || n[k + 1] >= 0x80)
                return false;
            name += (char)n[k + 1];
        }
        size_t semi = name.find(';');
        if (semi != std::string::npos)
            name.resize(semi);
        out[name] = {le32(&dir[i + 2]), le32(&dir[i + 10]), (dir[i + 25] & 2) != 0};
        i += len;
    }
    return true;
}

bool read_text(int fd, const Dir& files, const std::string& name, std::string& out, uint32_t cap)
{
    auto f = files.find(name);
    if (f == files.end() || f->second.dir || f->second.size > cap)
        return false;
    out.assign(f->second.size, '\0');
    return read_at(fd, (uint64_t)f->second.lba * kSector, &out[0], out.size());
}

bool joliet_root(int fd, Extent& root)
{
    for (uint32_t s = 16; s < 32; s++) {
        uint8_t vd[kSector];
        if (!read_at(fd, (uint64_t)s * kSector, vd, kSector) || memcmp(vd + 1, "CD001", 5) != 0 || vd[0] == 255)
            return false;
        if (vd[0] == 2 && vd[88] == 0x25 && vd[89] == 0x2f && (vd[90] == 0x40 || vd[90] == 0x43 || vd[90] == 0x45)) {
            root = {le32(vd + 156 + 2), le32(vd + 156 + 10), true};
            return true;
        }
    }
    return false;
}

bool plain_root(int fd, Extent& root)
{
    uint8_t vd[kSector];
    if (!read_at(fd, (uint64_t)16 * kSector, vd, kSector) || memcmp(vd + 1, "CD001", 5) != 0 || vd[0] != 1)
        return false;
    root = {le32(vd + 156 + 2), le32(vd + 156 + 10), true};
    return true;
}

std::vector<std::string> lines(const std::string& t)
{
    std::vector<std::string> out;
    size_t a = 0;
    while (a < t.size()) {
        size_t b = t.find('\n', a);
        out.push_back(trim(std::string_view(t).substr(a, b == std::string::npos ? std::string::npos : b - a)));
        a = b == std::string::npos ? t.size() : b + 1;
    }
    return out;
}

}
