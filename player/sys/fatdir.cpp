#include "fatdir.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <unordered_set>
#include <vector>

#include "fat.h"

namespace fd {

namespace {

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void put_utf8(std::string& out, uint32_t c)
{
    if (c < 0x80) {
        out += (char)c;
    } else if (c < 0x800) {
        out += (char)(0xC0 | c >> 6);
        out += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += (char)(0xE0 | c >> 12);
        out += (char)(0x80 | (c >> 6 & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    } else {
        out += (char)(0xF0 | c >> 18);
        out += (char)(0x80 | (c >> 12 & 0x3F));
        out += (char)(0x80 | (c >> 6 & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    }
}

bool fold_eq(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++) {
        char x = a[i], y = b[i];
        if ((x >= 'A' && x <= 'Z' ? x + 32 : x) != (y >= 'A' && y <= 'Z' ? y + 32 : y))
            return false;
    }
    return true;
}

bool sub_part(const std::string& c)
{
    if (c.empty() || c == "." || c == ".." || c.back() == '.')
        return false;
    for (char x : c)
        if (!(x >= 'a' && x <= 'z') && !(x >= 'A' && x <= 'Z') && !(x >= '0' && x <= '9') && x != '.' && x != '_' &&
            x != '-')
            return false;
    return true;
}

bool sub_list(const std::vector<std::string>& subs)
{
    for (const std::string& s : subs) {
        for (size_t a = 0; a <= s.size();) {
            size_t b = std::min(s.find('/', a), s.size());
            if (!sub_part(s.substr(a, b - a)))
                return false;
            a = b + 1;
        }
        for (const std::string& t : subs)
            if (&t != &s && (t == s || t.compare(0, s.size() + 1, s + "/") == 0))
                return false;
    }
    return true;
}

struct Way {
    std::string part;
    std::vector<std::string> rest;
};

std::vector<Way> ways_of(const std::vector<std::string>& want)
{
    std::vector<Way> out;
    for (const std::string& w : want) {
        size_t s = w.find('/');
        std::string part = w.substr(0, s);
        auto it = std::find_if(out.begin(), out.end(), [&](const Way& x) { return x.part == part; });
        if (it == out.end())
            it = out.insert(out.end(), Way{part, {}});
        if (s != std::string::npos)
            it->rest.push_back(w.substr(s + 1));
    }
    return out;
}

struct PassReader : FatReader {
    int fd;
    bool drop;
    const FatTreeOpts& o;
    uint64_t bytes = 0;
    long page;

    PassReader(int fd, bool drop, const FatTreeOpts& o) : fd(fd), drop(drop), o(o), page(sysconf(_SC_PAGESIZE)) {}

    int resident(uint64_t a, size_t len, std::vector<unsigned char>& res) const
    {
        if (o.resident)
            return o.resident(fd, a, len, res);
        void* m = mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, (off_t)a);
        if (m == MAP_FAILED)
            return errno;
        res.resize(len / (size_t)page);
        int e = mincore(m, len, res.data()) == 0 ? 0 : errno;
        munmap(m, len);
        return e;
    }

    int read(uint64_t off, void* buf, size_t n) override
    {
        uint64_t ps = (uint64_t)page, a = off / ps * ps, b = (off + n + ps - 1) / ps * ps;
        std::vector<unsigned char> res;
        if (drop) {
            int e = resident(a, (size_t)(b - a), res);
            if (e)
                return e;
        }
        size_t got = 0;
        while (got < n) {
            ssize_t r = pread(fd, (uint8_t*)buf + got, n - got, (off_t)(off + got));
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0)
                return errno ? errno : EIO;
            if (r == 0)
                return EIO;
            got += (size_t)r;
        }
        bytes += n;
        if (!drop)
            return 0;
        for (size_t i = 0; i < res.size();) {
            if (res[i] & 1) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < res.size() && !(res[j] & 1))
                j++;
            posix_fadvise(fd, (off_t)(a + i * (uint64_t)page), (off_t)((j - i) * (uint64_t)page), POSIX_FADV_DONTNEED);
            i = j;
        }
        return 0;
    }
};

struct Pending {
    uint32_t cluster, parent;
    int depth;
    std::string rel, name;
    bool root = false;
    std::vector<std::string> want;
};

class Walker {
public:
    Walker(PassReader& r, const FatGeom& g, const std::atomic<bool>* cancel, const FatTreeOpts& o, TreePass& out)
        : r_(r), g_(g), cancel_(cancel), o_(o), out_(out)
    {
    }

    bool run()
    {
        if (!sub_list(o_.subs))
            return fail("sub");
        std::vector<Pending> stack;
        stack.push_back({g_.bits == 32 ? g_.root_cluster : 0, ~0u, 0, "", "", true, o_.subs});
        while (!stack.empty()) {
            if (cancel_ && cancel_->load())
                return stop("cancelled");
            if (o_.on_dir)
                o_.on_dir();
            Pending p = std::move(stack.back());
            stack.pop_back();
            if (p.depth > kTreeDepth)
                return stop("depth");
            bool way = !p.want.empty();
            TreeDir d;
            d.key = tree_path_key(p.rel);
            if (!way && !keys_.insert(d.key).second)
                return fail("duplicate");
            if (!read_dir(p.cluster, p.root && g_.bits != 32))
                return false;
            std::vector<Pending> subs;
            d.parent = p.parent;
            d.name = p.name;
            uint32_t self = (uint32_t)out_.dirs.size();
            if (!parse(p, self, d, subs))
                return false;
            if (!way)
                out_.dirs.push_back(std::move(d));
            for (auto it = subs.rbegin(); it != subs.rend(); ++it)
                stack.push_back(std::move(*it));
        }
        return true;
    }

private:
    bool stop(const char* why)
    {
        out_.why = why;
        return false;
    }

    bool fail(const char* why)
    {
        out_.failed = true;
        return stop(why);
    }

    bool fail_io(int e)
    {
        out_.failed = true;
        out_.why = std::string("read: ") + strerror(e);
        return false;
    }

    bool end(uint32_t c) const { return c >= (g_.bits == 32 ? 0x0FFFFFF8u : 0xFFF8u); }

    bool next(uint32_t c, uint32_t& n)
    {
        uint64_t off = g_.fat_off(0) + (uint64_t)c * (uint64_t)(g_.bits / 8);
        uint64_t block = off & ~4095ull;
        if (block != fat_at_) {
            uint64_t end_fat = g_.fat_off(1);
            size_t len = (size_t)std::min<uint64_t>(4096, end_fat - block);
            fat_.resize(len);
            int e = r_.read(block, fat_.data(), len);
            if (e)
                return fail_io(e);
            fat_at_ = block;
        }
        const uint8_t* p = fat_.data() + (off - block);
        n = g_.bits == 32 ? le32(p) & 0x0FFFFFFFu : le16(p);
        return true;
    }

    bool read_dir(uint32_t start, bool fixed_root)
    {
        buf_.clear();
        if (fixed_root) {
            buf_.resize((size_t)g_.root_entries * 32);
            int e = buf_.empty() ? 0 : r_.read(g_.root_off(), buf_.data(), buf_.size());
            return e ? fail_io(e) : cap();
        }
        uint32_t c = start;
        if (end(c))
            return fail("cluster");
        while (!end(c)) {
            if (c < 2 || c >= g_.max_cluster)
                return fail("cluster");
            if (!seen_.insert(c).second)
                return fail("loop");
            if (buf_.size() + g_.csize() > kTreeDirBytes)
                return fail("chain");
            size_t at = buf_.size();
            buf_.resize(at + g_.csize());
            int e = r_.read(g_.cluster_off(c), buf_.data() + at, g_.csize());
            if (e)
                return fail_io(e);
            out_.clusters++;
            if (!cap())
                return false;
            uint32_t n = 0;
            if (!next(c, n))
                return false;
            c = n;
        }
        return true;
    }

    bool cap()
    {
        if (r_.bytes > o_.read_cap)
            return stop("read cap");
        return true;
    }

    std::string short_name(const uint8_t* e) const
    {
        std::string name;
        size_t keep = 0;
        for (int i = 0; i < 8 && e[i]; i++) {
            uint8_t c = i == 0 && e[0] == 0x05 ? 0xE5 : e[i];
            name += (char)((e[12] & 0x08) && c >= 'A' && c <= 'Z' ? c + 32 : c);
            if (c != ' ')
                keep = name.size();
        }
        name.resize(keep);
        name += '.';
        for (int i = 8; i < 11 && e[i]; i++) {
            name += (char)((e[12] & 0x10) && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]);
            if (e[i] != ' ')
                keep = name.size();
        }
        name.resize(keep);
        return name;
    }

    uint32_t first(const uint8_t* e) const
    {
        return (uint32_t)le16(e + 26) | (g_.bits == 32 ? (uint32_t)le16(e + 20) << 16 : 0);
    }

    struct Cand {
        std::string name, alias;
        bool dir;
        uint32_t cluster;
    };

    bool find(const Pending& p, const std::vector<Cand>& cands, std::vector<Pending>& subs)
    {
        for (Way& w : ways_of(p.want)) {
            const Cand* hit = nullptr;
            int n = 0;
            for (const Cand& c : cands)
                if (fold_eq(c.name, w.part) || fold_eq(c.alias, w.part)) {
                    hit = &c;
                    n++;
                }
            if (!n)
                continue;
            if (n > 1 || (hit->name != w.part && hit->alias != w.part) || !hit->dir)
                return fail("sub");
            subs.push_back({hit->cluster, ~0u, 0, w.part, w.part, false, std::move(w.rest)});
        }
        return true;
    }

    bool parse(const Pending& p, uint32_t self, TreeDir& d, std::vector<Pending>& subs)
    {
        std::string sum;
        std::vector<std::string> names;
        std::vector<Cand> cands;
        bool way = !p.want.empty();
        std::vector<const uint8_t*> slots;
        uint16_t name16[260];
        int expect = 0, total = 0;
        uint8_t csum = 0;
        bool zero = false;
        auto reset = [&] {
            slots.clear();
            expect = total = 0;
        };
        for (size_t at = 0; at + 32 <= buf_.size(); at += 32) {
            const uint8_t* e = buf_.data() + at;
            if (e[0] == 0 || e[0] == 0xE5) {
                zero = zero || e[0] == 0;
                reset();
                continue;
            }
            uint8_t attr = e[11];
            if (attr == 0x0F) {
                int ord = e[0] & ~0x40;
                if (e[0] & 0x40) {
                    reset();
                    if (ord < 1 || ord > 20)
                        continue;
                    total = expect = ord;
                    csum = e[13];
                    for (uint16_t& c : name16)
                        c = 0xFFFF;
                }
                if (!expect || ord != expect || e[13] != csum) {
                    reset();
                    continue;
                }
                static const int offs[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                for (int i = 0; i < 13; i++)
                    name16[(ord - 1) * 13 + i] = le16(e + offs[i]);
                slots.push_back(e);
                expect--;
                continue;
            }
            if (attr & 0x08) {
                reset();
                continue;
            }
            uint8_t cs = 0;
            for (int i = 0; i < 11; i++)
                cs = (uint8_t)(((cs & 1) << 7) + (cs >> 1) + e[i]);
            bool lfn = total && !expect && cs == csum;
            std::string name;
            if (lfn) {
                int n = total * 13;
                for (int i = 0; i < n && name16[i] != 0 && name16[i] != 0xFFFF; i++) {
                    uint32_t c = name16[i];
                    if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && name16[i + 1] >= 0xDC00 && name16[i + 1] < 0xE000) {
                        c = 0x10000 + ((c - 0xD800) << 10) + (uint32_t)(name16[i + 1] - 0xDC00);
                        i++;
                    }
                    put_utf8(name, c);
                }
            } else {
                name = short_name(e);
            }
            bool dir = attr & 0x10;
            if (way) {
                cands.push_back({lfn ? name : std::string(), short_name(e), dir, first(e)});
                reset();
                continue;
            }
            if (name.empty() || name[0] == '.') {
                reset();
                continue;
            }
            bool enter = dir, untimed = false;
            if (o_.rule) {
                enter = false;
                if (!o_.rule(name, dir, p.depth, enter, untimed)) {
                    reset();
                    continue;
                }
                enter = enter && dir;
            }
            uint8_t ent[32];
            memcpy(ent, e, 32);
            ent[18] = ent[19] = 0;
            if (dir) {
                memset(ent + 22, 0, 4);
                memset(ent + 28, 0, 4);
            }
            if (untimed) {
                memset(ent + 13, 0, 5);
                memset(ent + 22, 0, 4);
            }
            sum += dir ? 'd' : 'f';
            if (lfn)
                for (const uint8_t* s : slots)
                    sum.append((const char*)s, 32);
            sum.append((const char*)ent, 32);
            std::string rel = p.rel.empty() ? name : p.rel + "/" + name;
            out_.entries++;
            out_.files += !dir;
            out_.after_zero += zero;
            if (o_.on_entry)
                o_.on_entry(rel, dir, le32(e + 28), (uint32_t)le16(e + 24) << 16 | le16(e + 22));
            names.push_back(name);
            if (enter)
                subs.push_back({first(e), self, p.depth + 1, rel, name});
            reset();
        }
        if (way)
            return find(p, cands, subs);
        d.digest = hash64(sum);
        d.names = tree_names_hash(std::move(names));
        return true;
    }

    PassReader& r_;
    const FatGeom& g_;
    const std::atomic<bool>* cancel_;
    const FatTreeOpts& o_;
    TreePass& out_;
    std::vector<uint8_t> buf_, fat_;
    uint64_t fat_at_ = ~0ull;
    std::unordered_set<uint32_t> seen_;
    std::unordered_set<uint64_t> keys_;
};

constexpr uint32_t kExfatEnd = 0xFFFFFFFFu;

bool exfat_name(const uint16_t* u, int n, bool utf8, std::string& out)
{
    out.clear();
    for (int i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xE000) {
            if (c >= 0xDC00 || i + 1 >= n || u[i + 1] < 0xDC00 || u[i + 1] >= 0xE000)
                return false;
            i++;
            if (!utf8) {
                out += "__";
                continue;
            }
            c = 0x10000 + ((c - 0xD800) << 10) + (uint32_t)(u[i] - 0xDC00);
        }
        put_utf8(out, c);
    }
    return true;
}

struct ExPending {
    uint32_t cluster, parent;
    int depth;
    uint8_t flags;
    uint64_t size, alloc;
    std::string rel, name;
    bool root = false;
    std::vector<std::string> want;
    std::string base;
};

class ExfatWalker {
public:
    ExfatWalker(PassReader& r, const ExfatGeom& g, const std::atomic<bool>* cancel, const FatTreeOpts& o,
                TreePass& out)
        : r_(r), g_(g), cancel_(cancel), o_(o), out_(out)
    {
    }

    bool run()
    {
        if (!sub_list(o_.subs))
            return fail("sub");
        std::vector<ExPending> stack;
        stack.push_back({g_.root_cluster, ~0u, 0, 0, 0, 0, "", "", true, o_.subs});
        while (!stack.empty()) {
            ExPending p = std::move(stack.back());
            stack.pop_back();
            at_ = p.base.empty() ? p.rel : p.base + "/" + p.rel;
            if (cancel_ && cancel_->load())
                return stop("cancelled");
            if (o_.on_dir)
                o_.on_dir();
            if (p.depth > kTreeDepth)
                return stop("depth");
            bool way = !p.want.empty();
            TreeDir d;
            d.key = tree_path_key(p.rel);
            if (!way && !keys_.insert(d.key).second)
                return fail("duplicate");
            if (!extent(p) || (p.root && !tables()) || !marked())
                return false;
            std::vector<ExPending> subs;
            d.parent = p.parent;
            d.name = p.name;
            uint32_t self = (uint32_t)out_.dirs.size();
            if (!parse(p, self, d, subs))
                return false;
            if (!way)
                out_.dirs.push_back(std::move(d));
            for (auto it = subs.rbegin(); it != subs.rend(); ++it)
                stack.push_back(std::move(*it));
        }
        return true;
    }

private:
    bool stop(const char* why)
    {
        out_.why = why;
        if (o_.why_at)
            *o_.why_at = at_;
        return false;
    }

    bool fail(const char* why)
    {
        out_.failed = true;
        return stop(why);
    }

    bool fail_io(int e)
    {
        out_.failed = true;
        out_.why = std::string("read: ") + strerror(e);
        if (o_.why_at)
            *o_.why_at = at_;
        return false;
    }

    bool cap()
    {
        if (r_.bytes > o_.read_cap)
            return stop("read cap");
        return true;
    }

    bool next(uint32_t c, uint32_t& n)
    {
        uint64_t off = ((uint64_t)g_.fat_off << 9) + (uint64_t)c * 4;
        uint64_t block = off & ~4095ull;
        if (block != fat_at_) {
            uint64_t end_fat = ((uint64_t)g_.fat_off + g_.fat_len) << 9;
            size_t len = (size_t)std::min<uint64_t>(4096, end_fat - block);
            fat_.resize(len);
            int e = r_.read(block, fat_.data(), len);
            if (e)
                return fail_io(e);
            fat_at_ = block;
            if (!cap())
                return false;
        }
        n = le32(fat_.data() + (off - block));
        return true;
    }

    uint32_t cluster(uint64_t i) const { return contig_ ? (uint32_t)(first_ + i) : run_[(size_t)i]; }

    bool extent(const ExPending& p)
    {
        buf_.clear();
        run_.clear();
        contig_ = false;
        uint64_t cs = g_.csize();
        if (p.root) {
            for (uint32_t c = p.cluster;;) {
                if (!g_.in_heap(c))
                    return fail("cluster");
                if ((uint64_t)run_.size() * cs > kTreeDirBytes)
                    return fail("chain");
                if (!seen_.insert(c).second)
                    return fail("loop");
                run_.push_back(c);
                uint32_t n = 0;
                if (!next(c, n))
                    return false;
                if (n == kExfatEnd)
                    break;
                c = n;
            }
            count_ = run_.size();
            return true;
        }
        if ((p.flags != 0x01 && p.flags != 0x03) || p.size != p.alloc || !p.size || p.size % cs)
            return fail("dir size");
        count_ = p.size / cs;
        if (!g_.in_heap(p.cluster))
            return fail("cluster");
        if ((count_ - 1) * cs > kTreeDirBytes)
            return fail("chain");
        if (p.flags == 0x03) {
            if (!g_.in_heap(p.cluster + count_ - 1))
                return fail("cluster");
            contig_ = true;
            first_ = p.cluster;
            for (uint64_t i = 0; i < count_; i++)
                if (!seen_.insert((uint32_t)(first_ + i)).second)
                    return fail("loop");
            return true;
        }
        for (uint32_t c = p.cluster;;) {
            if (!seen_.insert(c).second)
                return fail("loop");
            run_.push_back(c);
            uint32_t n = 0;
            if (!next(c, n))
                return false;
            if (n == kExfatEnd)
                return run_.size() == count_ || fail("dir size");
            if (!g_.in_heap(n))
                return fail("cluster");
            if (run_.size() == count_)
                return fail("dir size");
            c = n;
        }
    }

    int have(uint64_t want)
    {
        uint64_t cs = g_.csize(), step = std::min<uint64_t>(cs, 4096);
        while (buf_.size() < want) {
            uint64_t at = buf_.size();
            if (at >= count_ * cs)
                return 0;
            if (at + step > kTreeDirBytes) {
                fail("chain");
                return -1;
            }
            buf_.resize((size_t)(at + step));
            int e = r_.read(g_.cluster_off(cluster(at / cs)) + at % cs, buf_.data() + at, (size_t)step);
            if (e) {
                fail_io(e);
                return -1;
            }
            out_.clusters += at % cs == 0;
            if (!cap())
                return -1;
        }
        return 1;
    }

    bool span(uint32_t c, uint64_t bytes) const { return g_.in_heap(c) && g_.in_heap(c + (bytes - 1) / g_.csize()); }

    bool tables()
    {
        uint64_t bmp = ~0ull, up = ~0ull;
        for (uint64_t at = 0;; at += 32) {
            int h = have(at + 32);
            if (h < 0)
                return false;
            if (!h || !buf_[(size_t)at])
                break;
            uint8_t type = buf_[(size_t)at];
            if (type == 0x81 && !buf_[(size_t)at + 1] && bmp == ~0ull)
                bmp = at;
            if (type == 0x82 && up == ~0ull)
                up = at;
        }
        if (bmp == ~0ull)
            return fail("bitmap");
        if (up == ~0ull)
            return fail("upcase");
        uint8_t e[32];
        memcpy(e, buf_.data() + bmp, 32);
        uint32_t c = le32(e + 20);
        uint64_t need = ((uint64_t)g_.clusters + 7) / 8;
        bmp_len_ = (need + 511) / 512 * 512;
        if (!span(c, bmp_len_) || le64(e + 24) < need)
            return fail("bitmap");
        bmp_off_ = g_.cluster_off(c);
        int64_t t0 = now_ms();
        used_ = 0;
        std::vector<uint8_t> b;
        for (uint64_t o = 0; o < need; o += 4096) {
            size_t n = (size_t)std::min<uint64_t>(4096, bmp_len_ - o);
            b.resize(n);
            int err = r_.read(bmp_off_ + o, b.data(), n);
            if (err)
                return fail_io(err);
            if (!cap())
                return false;
            for (size_t i = 0; i < n && o + i < need; i++) {
                uint32_t v = b[i];
                if (o + i == need - 1 && g_.clusters % 8)
                    v &= (1u << (g_.clusters % 8)) - 1;
                used_ += (uint64_t)__builtin_popcount(v);
            }
        }
        if (o_.on_bitmap)
            o_.on_bitmap(bmp_len_, now_ms() - t0, used_);
        memcpy(e, buf_.data() + up, 32);
        c = le32(e + 20);
        uint64_t len = le64(e + 24);
        if (!len || len > 128 * 1024)
            return fail("upcase");
        len = ((len - 1) / 512 + 1) * 512;
        if (!span(c, len))
            return fail("upcase");
        std::vector<uint8_t> t((size_t)len);
        for (uint64_t o = 0; o < len; o += 4096) {
            int err = r_.read(g_.cluster_off(c) + o, t.data() + o, (size_t)std::min<uint64_t>(4096, len - o));
            if (err)
                return fail_io(err);
            if (!cap())
                return false;
        }
        table_ = "U";
        table_.append((const char*)e, 32);
        table_.append((const char*)t.data(), t.size());
        if (o_.subs.empty())
            return true;
        if (!upcase(t, le32(e + 4)))
            return fail("upcase");
        char hex[17];
        snprintf(hex, sizeof hex, "%016llx",
                 (unsigned long long)hash64(std::string_view((const char*)t.data(), t.size())));
        out_.env += std::string("\nupcase ") + hex;
        return true;
    }

    bool upcase(const std::vector<uint8_t>& t, uint32_t want)
    {
        up_.resize(0x10000);
        for (uint32_t i = 0; i < 0x10000; i++)
            up_[i] = (uint16_t)i;
        uint32_t index = 0, sum = 0;
        bool skip = false;
        for (size_t i = 0; i + 1 < t.size() && index <= 0xFFFF; i += 2) {
            sum = (sum & 1 ? 0x80000000u : 0) + (sum >> 1) + t[i];
            sum = (sum & 1 ? 0x80000000u : 0) + (sum >> 1) + t[i + 1];
            uint16_t uni = le16(&t[i]);
            if (skip) {
                index += uni;
                skip = false;
            } else if (uni == index) {
                index++;
            } else if (uni == 0xFFFF) {
                skip = true;
            } else {
                up_[index++] = uni;
            }
        }
        return index >= 0xFFFF && sum == want;
    }

    bool marked()
    {
        for (uint64_t i = 0; i < count_; i++) {
            uint32_t c = cluster(i);
            uint64_t off = bmp_off_ + (c - 2) / 8;
            uint64_t block = off & ~4095ull;
            if (block != bmp_at_) {
                size_t len = (size_t)std::min<uint64_t>(4096, bmp_off_ + bmp_len_ - block);
                bmpb_.resize(len);
                int e = r_.read(block, bmpb_.data(), len);
                if (e)
                    return fail_io(e);
                bmp_at_ = block;
                if (!cap())
                    return false;
            }
            if (!(bmpb_[(size_t)(off - block)] >> ((c - 2) % 8) & 1))
                return fail("bitmap");
        }
        return true;
    }

    struct Cand {
        std::vector<uint16_t> units;
        std::string name;
        bool dir;
        uint32_t cluster;
        uint8_t flags;
        uint64_t size, alloc;
        uint16_t hash;
    };

    bool find(const ExPending& p, const std::vector<Cand>& cands, std::vector<ExPending>& subs)
    {
        for (Way& w : ways_of(p.want)) {
            std::vector<uint16_t> up;
            uint16_t hash = 0;
            for (char c : w.part) {
                uint16_t x = up_[(uint8_t)c];
                up.push_back(x);
                for (uint8_t b : {(uint8_t)x, (uint8_t)(x >> 8)})
                    hash = (uint16_t)((hash & 1 ? 0x8000 : 0) + (hash >> 1) + b);
            }
            const Cand* hit = nullptr;
            int n = 0;
            for (const Cand& c : cands) {
                bool same = c.units.size() == up.size();
                for (size_t i = 0; same && i < up.size(); i++)
                    same = up_[c.units[i]] == up[i];
                if (same) {
                    hit = &c;
                    n++;
                }
            }
            if (!n)
                continue;
            if (n > 1 || hit->name != w.part || !hit->dir || hit->hash != hash)
                return fail("sub");
            bool leaf = w.rest.empty();
            std::string rel = leaf || p.rel.empty() ? w.part : p.rel + "/" + w.part;
            subs.push_back({hit->cluster, ~0u, 0, hit->flags, hit->size, hit->alloc, rel, w.part, false,
                            std::move(w.rest), leaf ? p.rel : ""});
        }
        return true;
    }

    bool parse(const ExPending& p, uint32_t self, TreeDir& d, std::vector<ExPending>& subs)
    {
        std::string sum, name;
        std::vector<std::string> names;
        std::vector<Cand> cands;
        bool way = !p.want.empty();
        uint16_t u[255];
        uint64_t cs = g_.csize();
        if (p.root && !way)
            sum = table_;
        for (uint64_t at = 0;; at += 32) {
            int h = have(at + 32);
            if (h < 0)
                return false;
            if (!h)
                break;
            uint8_t type = buf_[(size_t)at];
            if (!type) {
                if (at / cs + 1 < count_)
                    return fail("zero");
                break;
            }
            if (type != 0x85)
                continue;
            int k = buf_[(size_t)at + 1];
            if (k < 2 || k > 18)
                return fail("entry set");
            h = have(at + 32 * (uint64_t)(k + 1));
            if (h < 0)
                return false;
            if (!h)
                return fail("entry set");
            const uint8_t* e = buf_.data() + at;
            const uint8_t* s = e + 32;
            if (s[0] != 0xC0)
                return fail("entry set");
            for (int j = 2; j <= k; j++)
                if (e[32 * j] != 0xC1)
                    return fail("entry set");
            int len = s[3];
            if (!len || (len + 14) / 15 != k - 1)
                return fail("entry set");
            for (int j = 0; j < len; j++) {
                u[j] = le16(e + 64 + 32 * (j / 15) + 2 + 2 * (j % 15));
                if (!u[j])
                    return fail("entry set");
            }
            if (len % 15 && le16(e + 64 + 32 * (len / 15) + 2 + 2 * (len % 15)))
                return fail("entry set");
            uint16_t sc = 0;
            for (int j = 0; j < 32 * (k + 1); j++)
                if (j != 2 && j != 3)
                    sc = (uint16_t)((sc & 1 ? 0x8000 : 0) + (sc >> 1) + e[j]);
            uint16_t attr = le16(e + 4);
            if (sc != le16(e + 2) || (attr & 0x40) || !exfat_name(u, len, o_.utf8, name))
                return fail("entry set");
            bool dir = attr & 0x10;
            uint64_t valid = le64(s + 8);
            if (!dir && valid && !g_.in_heap(le32(s + 20)))
                return fail("cluster");
            if (valid >> 63 || (valid + cs - 1) / cs > used_)
                return fail("size");
            if (way) {
                cands.push_back({std::vector<uint16_t>(u, u + len), name, dir, le32(s + 20), s[1], valid, le64(s + 24),
                                 le16(s + 4)});
                continue;
            }
            if (name[0] == '.')
                continue;
            bool enter = dir, untimed = false;
            if (o_.rule) {
                enter = false;
                if (!o_.rule(name, dir, p.depth, enter, untimed))
                    continue;
                enter = enter && dir;
            }
            std::string set((const char*)e, 32 * (size_t)(k + 1));
            set[2] = set[3] = set[24] = 0;
            memset(&set[16], 0, 4);
            if (dir) {
                memset(&set[12], 0, 4);
                set[21] = set[23] = 0;
            }
            if (untimed) {
                memset(&set[8], 0, 8);
                memset(&set[20], 0, 4);
            }
            sum += dir ? 'D' : 'F';
            sum += set;
            std::string rel = p.rel.empty() ? name : p.rel + "/" + name;
            out_.entries++;
            out_.files += !dir;
            if (o_.on_entry)
                o_.on_entry(rel, dir, valid, le32(e + 12));
            names.push_back(name);
            if (enter)
                subs.push_back(
                    {le32(s + 20), self, p.depth + 1, s[1], valid, le64(s + 24), rel, name, false, {}, p.base});
        }
        if (way)
            return find(p, cands, subs);
        d.digest = hash64(sum);
        d.names = tree_names_hash(std::move(names));
        return true;
    }

    PassReader& r_;
    const ExfatGeom& g_;
    const std::atomic<bool>* cancel_;
    const FatTreeOpts& o_;
    TreePass& out_;
    std::vector<uint8_t> buf_, fat_, bmpb_;
    std::vector<uint32_t> run_;
    std::string table_;
    std::vector<uint16_t> up_;
    uint64_t fat_at_ = ~0ull, count_ = 0, bmp_off_ = 0, bmp_len_ = 0, bmp_at_ = ~0ull, used_ = 0;
    uint32_t first_ = 0;
    bool contig_ = false;
    std::string at_;
    std::unordered_set<uint32_t> seen_;
    std::unordered_set<uint64_t> keys_;
};

}

bool exfat_geom(const uint8_t* s, uint64_t size, ExfatGeom* g, std::string* why)
{
    *g = ExfatGeom{};
    auto bad = [&](const char* w) {
        *why = w;
        return false;
    };
    uint16_t flags = le16(s + 106);
    if (s[510] != 0x55 || s[511] != 0xAA)
        return bad("signature");
    if (s[108] != 9)
        return bad("sector");
    if (s[109] > 16)
        return bad("cluster");
    if (s[110] != 1 || (flags & 1))
        return bad("fats");
    if (s[105] != 1)
        return bad("revision");
    if (flags & 4)
        return bad("media");
    g->shift = s[109];
    g->volume = le64(s + 72);
    g->fat_off = le32(s + 80);
    g->fat_len = le32(s + 84);
    g->heap_off = le32(s + 88);
    g->clusters = le32(s + 92);
    g->root_cluster = le32(s + 96);
    if (g->clusters > kFatClusterCap)
        return bad("cap");
    if (!g->in_heap(g->root_cluster))
        return bad("rootcluster");
    if (g->fat_off < 24 || ((uint64_t)g->fat_len << 9) < ((uint64_t)g->clusters + 2) * 4 ||
        (uint64_t)g->fat_off + g->fat_len > g->heap_off ||
        (uint64_t)g->heap_off + ((uint64_t)g->clusters << g->shift) > g->volume)
        return bad("geometry");
    if (g->volume > size / 512)
        return bad("short");
    return true;
}

bool fat_tree_fd(int fd, uint64_t size, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o)
{
    int64_t t0 = now_ms();
    out.dirs.clear();
    out.why.clear();
    out.failed = false;
    out.entries = out.files = out.after_zero = out.clusters = 0;
    posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
    PassReader r(fd, o.drop_new, o);
    uint8_t s[512];
    FatGeom g;
    ExfatGeom x;
    std::string why;
    int e = r.read(0, s, sizeof s);
    if (e) {
        out.why = std::string("read: ") + strerror(e);
        out.failed = true;
        return false;
    }
    bool exfat = !memcmp(s + 3, "EXFAT   ", 8);
    if (!o.fs.empty() && o.fs != (exfat ? "exfat" : "vfat")) {
        out.why = "type";
        return false;
    }
    if (exfat ? !exfat_geom(s, size, &x, &why) : fat_geom(s, size, &g, &why) != kFatClean) {
        out.why = why;
        return false;
    }
    bool ok;
    if (exfat) {
        out.env = "exfat\n" + out.env;
        ExfatWalker w(r, x, cancel, o, out);
        ok = w.run();
    } else {
        Walker w(r, g, cancel, o, out);
        ok = w.run();
    }
    out.read_bytes = r.bytes;
    out.ms = now_ms() - t0;
    if (!ok)
        out.dirs.clear();
    return ok;
}

bool fat_tree_image(const std::string& path, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        out.why = std::string("open: ") + strerror(errno);
        out.failed = true;
        return false;
    }
    struct stat st;
    uint64_t size = fstat(fd, &st) == 0 ? (uint64_t)st.st_size : 0;
    out.env = "image";
    bool ok = fat_tree_fd(fd, size, cancel, out, o);
    close(fd);
    return ok;
}

bool fat_tree_mounted(const std::string& root, const std::string& src, const std::string& opts,
                      const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o)
{
    out.dirs.clear();
    out.failed = false;
    std::string kept;
    bool rw = false;
    for (size_t a = 0; a <= opts.size();) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string t = opts.substr(a, b - a);
        a = b + 1;
        if (t == "rw")
            rw = true;
        else if (t != "ro" && !t.empty())
            kept += (kept.empty() ? "" : ",") + t;
    }
    struct utsname u;
    struct timeval tv;
    struct timezone tz {};
    if (uname(&u) != 0 || gettimeofday(&tv, &tz) != 0) {
        out.why = "uname";
        out.failed = true;
        return false;
    }
    out.env = kept + "\n" + u.release + " " + u.version + "\n" + std::to_string(tz.tz_minuteswest);
    struct stat rs, ds;
    if (stat(root.c_str(), &rs) != 0 || stat(src.c_str(), &ds) != 0 || !S_ISBLK(ds.st_mode) ||
        ds.st_rdev != rs.st_dev) {
        out.why = "device";
        return false;
    }
    out.sync_ms = 0;
    if (rw) {
        int64_t s0 = now_ms();
        int dfd = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        bool synced = dfd >= 0 && syncfs(dfd) == 0;
        if (dfd >= 0)
            close(dfd);
        out.sync_ms = now_ms() - s0;
        if (!synced) {
            out.why = "syncfs";
            out.failed = true;
            return false;
        }
    }
    int fd = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        out.why = std::string("open: ") + strerror(errno);
        out.failed = true;
        return false;
    }
    uint64_t size = 0;
    if (ioctl(fd, BLKGETSIZE64, &size) != 0)
        size = 0;
    bool ok = fat_tree_fd(fd, size, cancel, out, o);
    close(fd);
    return ok;
}

}
