#include "update.h"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "../ui/tokens.h"

namespace fd {

namespace {

constexpr uint32_t kSector = 2048;

struct Md5 {
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    uint64_t len = 0;
    uint8_t buf[64];
    size_t n = 0;

    static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

    void block(const uint8_t* p)
    {
        static const uint32_t k[64] = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
        static const int r[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9,  14, 20, 5, 9,
                                  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                  4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
        uint32_t w[16];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 |
                   (uint32_t)p[i * 4 + 3] << 24;
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            } else {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }
            uint32_t t = d;
            d = c;
            c = b;
            b = b + rol(a + f + k[i] + w[g], r[i]);
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
    }

    void update(const void* data, size_t len_in)
    {
        const uint8_t* p = (const uint8_t*)data;
        len += len_in;
        while (len_in > 0) {
            size_t take = std::min(len_in, 64 - n);
            memcpy(buf + n, p, take);
            n += take;
            p += take;
            len_in -= take;
            if (n == 64) {
                block(buf);
                n = 0;
            }
        }
    }

    std::string hex()
    {
        uint64_t bits = len * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0;
        while (n != 56)
            update(&zero, 1);
        uint8_t l[8];
        for (int i = 0; i < 8; i++)
            l[i] = (uint8_t)(bits >> (8 * i));
        update(l, 8);
        static const char* x = "0123456789abcdef";
        std::string out;
        for (uint32_t v : h)
            for (int i = 0; i < 4; i++) {
                uint8_t b = (uint8_t)(v >> (8 * i));
                out += x[b >> 4];
                out += x[b & 15];
            }
        return out;
    }
};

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

struct Extent {
    uint32_t lba = 0, size = 0;
};

bool extent_md5(int fd, const Extent& e, std::string& out, const std::atomic<bool>* cancel)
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
        off += n;
        left -= (uint32_t)n;
    }
    out = m.hex();
    return true;
}

UptCheck check_fd(int fd, const std::atomic<bool>* cancel)
{
    if (board::kUpdateKind != board::UpdateKind::Ap80Iso)
        return UptCheck::Bad;
    uint8_t pvd[kSector];
    if (!read_at(fd, 16ull * kSector, pvd, kSector) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5) != 0)
        return UptCheck::Bad;
    Extent root{le32(pvd + 156 + 2), le32(pvd + 156 + 10)};
    if (root.size == 0 || root.size > (1u << 16))
        return UptCheck::Bad;
    std::vector<uint8_t> dir(root.size);
    if (!read_at(fd, (uint64_t)root.lba * kSector, dir.data(), dir.size()))
        return UptCheck::Bad;
    std::map<std::string, Extent> files;
    for (size_t i = 0; i < dir.size();) {
        uint8_t len = dir[i];
        if (len == 0) {
            i = (i / kSector + 1) * kSector;
            continue;
        }
        if (len < 34 || i + len > dir.size())
            return UptCheck::Bad;
        uint8_t nl = dir[i + 32];
        std::string name((const char*)&dir[i + 33], std::min<size_t>(nl, len - 33));
        size_t semi = name.find(';');
        if (semi != std::string::npos)
            name.resize(semi);
        files[name] = {le32(&dir[i + 2]), le32(&dir[i + 10])};
        i += len;
    }
    auto read_text = [&](const char* name, std::string& out) {
        auto f = files.find(name);
        if (f == files.end() || f->second.size > 4096)
            return false;
        out.assign(f->second.size, '\0');
        return read_at(fd, (uint64_t)f->second.lba * kSector, &out[0], out.size());
    };
    std::string text, version;
    if (!read_text("UPDATE.TXT", text) || !read_text("VERSION.TXT", version))
        return UptCheck::Bad;
    auto lines = [](const std::string& t) {
        std::vector<std::string> out;
        size_t a = 0;
        while (a < t.size()) {
            size_t b = t.find('\n', a);
            out.push_back(trim(std::string_view(t).substr(a, b == std::string::npos ? std::string::npos : b - a)));
            a = b == std::string::npos ? t.size() : b + 1;
        }
        return out;
    };
    bool ours = false;
    for (const std::string& l : lines(version))
        ours = ours || l == board::kUpdateProduct;
    if (!ours)
        return UptCheck::Bad;
    struct Block {
        std::string path, md5;
    };
    std::vector<Block> blocks;
    bool open = false;
    for (const std::string& l : lines(text)) {
        if (l.empty())
            continue;
        if (l.size() > 2 && l.compare(l.size() - 2, 2, "={") == 0) {
            if (open)
                return UptCheck::Bad;
            open = true;
            blocks.push_back({});
        } else if (l == "}") {
            if (!open)
                return UptCheck::Bad;
            open = false;
        } else if (!open) {
            return UptCheck::Bad;
        } else if (l.compare(0, 10, "file_path=") == 0) {
            blocks.back().path = l.substr(10);
        } else if (l.compare(0, 4, "md5=") == 0) {
            blocks.back().md5 = l.substr(4);
        }
    }
    if (open || blocks.empty())
        return UptCheck::Bad;
    for (const Block& b : blocks) {
        std::string name = base_of(b.path);
        for (char& c : name)
            if (c >= 'a' && c <= 'z')
                c = (char)(c - 'a' + 'A');
        auto f = files.find(name);
        std::string got;
        if (b.md5.size() != 32 || f == files.end())
            return UptCheck::Bad;
        if (!extent_md5(fd, f->second, got, cancel))
            return cancel && cancel->load() ? UptCheck::Cancelled : UptCheck::Bad;
        if (got != b.md5)
            return UptCheck::Bad;
    }
    return UptCheck::Ok;
}

}

std::string md5_hex(const void* data, size_t n)
{
    Md5 m;
    m.update(data, n);
    return m.hex();
}

int update_battery_min() { return tok::update_batteryMin >> 16; }

bool upt_stamp(const std::string& path, UptStamp& out)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return false;
    out = {(int64_t)st.st_size, (int64_t)st.st_mtime};
    return true;
}

UptCheck check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return UptCheck::Missing;
    struct stat st;
    if (stamp && fstat(fd, &st) == 0)
        *stamp = {(int64_t)st.st_size, (int64_t)st.st_mtime};
    UptCheck r = check_fd(fd, cancel);
    close(fd);
    return r;
}

UptChecker::~UptChecker() { stop(); }

void UptChecker::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool UptChecker::start(const std::string& path)
{
    if (th_.joinable())
        return false;
    done_ = false;
    cancel_ = false;
    th_ = std::thread([this, path] {
        lower_priority(10, true);
        stamp_ = UptStamp{};
        result_ = check_upt(path, &cancel_, &stamp_);
        done_ = true;
    });
    return true;
}

bool UptChecker::take(UptCheck& out, UptStamp& stamp)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    out = result_;
    stamp = stamp_;
    return true;
}

}
