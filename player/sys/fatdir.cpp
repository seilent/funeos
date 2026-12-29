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
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../lib/tags.h"
#include "../lib/util.h"
#include "exfatup.h"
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

bool on_way(const std::vector<std::string>& only, const std::string& rel)
{
    return only.empty() || std::any_of(only.begin(), only.end(), [&rel](const std::string& d) {
               return d.compare(0, rel.size(), rel) == 0 && (d.size() == rel.size() || d[rel.size()] == '/');
           });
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

constexpr size_t kDirPart = 8192, kDirEndRoom = 1024;

bool dir_done(const std::vector<uint8_t>& b)
{
    return b.size() >= kDirEndRoom && std::all_of(b.end() - kDirEndRoom, b.end(), [](uint8_t c) { return c == 0; });
}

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
            std::vector<Pending> subs;
            d.parent = p.parent;
            d.name = p.name;
            uint32_t self = (uint32_t)out_.dirs.size();
            if (!read_dir(p.cluster, p.root && g_.bits != 32) || !parse(p, self, d, subs)) {
                if (o_.only.empty() || !out_.failed)
                    return false;
                std::vector<TreeEnt> none;
                out_.failed = false;
                out_.why.clear();
                out_.faults++;
                if (o_.on_list)
                    o_.on_list(p.rel, EIO, none);
                continue;
            }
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

    bool end(uint32_t c) const { return c >= (g_.bits == 32 ? 0x0FFFFFF8u : g_.bits == 16 ? 0xFFF8u : 0xFF8u); }

    bool next(uint32_t c, uint32_t& n)
    {
        uint64_t off = g_.fat_off(0) + (uint64_t)c * (uint64_t)g_.bits / 8;
        uint64_t block = g_.bits == 12 ? g_.fat_off(0) : off & ~4095ull;
        if (block != fat_at_) {
            uint64_t end_fat = g_.fat_off(1);
            size_t len = (size_t)std::min<uint64_t>(g_.bits == 12 ? g_.fat_bytes() : 4096, end_fat - block);
            fat_.resize(len);
            fat_at_ = ~0ull;
            int e = r_.read(block, fat_.data(), len);
            if (e)
                return fail_io(e);
            fat_at_ = block;
        }
        const uint8_t* p = fat_.data() + (off - block);
        n = fat_entry(p, c, g_.bits) & 0x0FFFFFFFu;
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
            size_t at = buf_.size(), part = std::min<size_t>(g_.csize(), kDirPart);
            buf_.resize(at + part);
            int e = r_.read(g_.cluster_off(c), buf_.data() + at, part);
            if (e)
                return fail_io(e);
            out_.clusters++;
            if (part < g_.csize()) {
                if (o_.only.empty() && dir_done(buf_))
                    return cap();
                buf_.resize(at + g_.csize());
                e = r_.read(g_.cluster_off(c) + part, buf_.data() + at + part, g_.csize() - part);
                if (e)
                    return fail_io(e);
            }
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
        std::vector<TreeEnt> ents;
        bool way = !p.want.empty();
        std::vector<const uint8_t*> slots;
        uint16_t name16[260];
        int expect = 0, total = 0;
        uint8_t csum = 0;
        bool zero = false, look = !o_.only.empty();
        if (look && !p.root && (buf_[0] != '.' || buf_[1] != ' '))
            return fail("head");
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
            if (look && zero)
                return fail("zeros");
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
            auto wide = [](uint8_t c) { return c >= 0x80; };
            auto half = [](uint16_t c) { return c >= 0xD800 && c < 0xE000; };
            if (look && (lfn ? !o_.utf8 && std::any_of(name16, name16 + total * 13, half)
                             : e[0] == 0x05 || std::any_of(e, e + 11, wide)))
                return fail("name");
            bool dir = attr & 0x10;
            if (way) {
                cands.push_back({lfn ? name : std::string(), short_name(e), dir, first(e)});
                reset();
                continue;
            }
            if (name.empty() || (name[0] == '.' && (o_.only.empty() || name == "." || name == ".."))) {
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
            if (o_.on_list)
                ents.push_back({name, dir ? kEntDir : kEntFile, 0, (int64_t)le32(e + 28), {TreeErr::Ok, 0}});
            if (enter && on_way(o_.only, rel))
                subs.push_back({first(e), self, p.depth + 1, rel, name});
            reset();
        }
        if (way)
            return find(p, cands, subs);
        d.digest = hash64(sum);
        d.names = tree_names_hash(std::move(names));
        if (o_.on_list)
            o_.on_list(p.rel, 0, ents);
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

constexpr uint32_t kExfatEnd = 0xFFFFFFF8u;
constexpr size_t kExfatNameMax = 255;

void exfat_name(const std::vector<uint16_t>& u, bool utf8, std::string& out, std::vector<uint16_t>& back)
{
    out.clear();
    back.clear();
    for (size_t i = 0; i < u.size(); i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xE000) {
            if (!utf8) {
                out += '_';
                back.push_back(0x5F);
                continue;
            }
            if (c >= 0xDC00 || i + 1 >= u.size() || u[i + 1] < 0xDC00 || u[i + 1] >= 0xE000)
                continue;
            back.push_back(u[i++]);
            c = 0x10000 + ((c - 0xD800) << 10) + (uint32_t)(u[i] - 0xDC00);
        }
        back.push_back(u[i]);
        put_utf8(out, c);
    }
}

int64_t exfat_mtime(uint32_t stamp, int tz)
{
    static const int32_t accum[16] = {0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 0, 0, 0};
    int32_t time = (int32_t)(stamp & 0xFFFF), date = (int32_t)(stamp >> 16);
    int32_t sec = (time & 0x1F) * 2, min = time >> 5 & 0x3F, hour = time >> 11;
    int32_t day = date & 0x1F, month = date >> 5 & 0xF, year = date >> 9;
    int32_t leap = (year + 3) / 4;
    if (year > 120)
        leap--;
    if (year % 4 == 0 && year != 120 && month > 2)
        leap++;
    int32_t days = year * 365 + leap + accum[month] + day - 1 + 3652;
    uint32_t s =
        (uint32_t)sec + (uint32_t)min * 60 + (uint32_t)hour * 3600 + (uint32_t)days * 86400 + (uint32_t)tz * 60;
    return (int32_t)s;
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
    ExfatWalker(PassReader& r, const ExfatGeom& g, uint64_t dev, int tz, const std::atomic<bool>* cancel,
                const FatTreeOpts& o, TreePass& out)
        : r_(r), g_(g), dev_(dev), tz_(tz), cancel_(cancel), o_(o), out_(out), strict_(!o.subs.empty())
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
            if (strict_ && p.depth > kTreeDepth)
                return stop("depth");
            bool way = !p.want.empty();
            TreeDir d;
            d.key = tree_path_key(p.rel);
            if (!way && !keys_.insert(d.key).second)
                return strict_ ? fail("duplicate") : bound("key");
            d.parent = p.parent;
            d.name = p.name;
            uint32_t self = (uint32_t)out_.dirs.size();
            std::vector<ExPending> subs;
            int x = strict_ ? strict_extent(p) ? 0 : -1 : extent(p);
            int t = x < 0 || !p.root ? 0 : tables();
            if (x < 0 || t < 0)
                return false;
            if (!x && t)
                x = fault();
            if (!x && !o_.subs.empty() && !marked())
                return false;
            if (!x) {
                x = parse(p, self, d, subs);
                if (x < 0)
                    return false;
            }
            if (x) {
                mark(d, p.rel, way);
                subs.clear();
            }
            if (!way) {
                run_.resize((size_t)std::min<uint64_t>(run_.size(), ceil_));
                std::sort(run_.begin(), run_.end());
                chains_.push_back(run_);
                out_.dirs.push_back(std::move(d));
            }
            for (auto it = subs.rbegin(); it != subs.rend(); ++it)
                stack.push_back(std::move(*it));
        }
        for (const ReadOn& r : reads_) {
            TreeDir& d = out_.dirs[r.dir];
            for (size_t j = 0; j < chains_.size() && !d.fault; j++)
                if (j != r.dir && std::binary_search(chains_[j].begin(), chains_[j].end(), r.cluster))
                    mark(d, r.rel, false);
        }
        return true;
    }

    int roots()
    {
        ExPending p{g_.root_cluster, ~0u, 0, 0, 0, 0, "", "", true, {}};
        if (extent(p)) {
            fail("root");
            return 1;
        }
        uint64_t bmp = ~0ull;
        for (uint64_t at = 0;; at += 32) {
            int h = have(at + 32);
            if (h == -2) {
                fail_io(rerr_);
                return -1;
            }
            if (h < 0)
                return 1;
            if (!h || !buf_[(size_t)at])
                break;
            if (buf_[(size_t)at] == 0x81 && !buf_[(size_t)at + 1] && bmp == ~0ull)
                bmp = at;
        }
        if (!bitmap(bmp))
            return out_.why.compare(0, 5, "read:") == 0 ? -1 : 1;
        for (uint64_t at = 0; at + 32 <= buf_.size() && buf_[(size_t)at]; at += 32) {
            uint8_t t = buf_[(size_t)at];
            uint32_t c = le32(buf_.data() + at + 20);
            if ((t != 0x81 && t != 0x82 && t != 0xC0) || c < 2)
                continue;
            if (!g_.in_heap(c)) {
                fail("cluster");
                return 1;
            }
            if (!bit(c))
                return out_.why.compare(0, 5, "read:") == 0 ? -1 : 1;
        }
        return 0;
    }

private:
    void mark(TreeDir& d, const std::string& rel, bool way)
    {
        d.fault = EIO;
        d.digest = hash64("fault");
        d.names = 0;
        out_.faults++;
        if (o_.on_list && !way) {
            std::vector<TreeEnt> none;
            o_.on_list(rel, EIO, none);
        }
    }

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

    bool bound(const char* why)
    {
        out_.bound = true;
        return stop(why);
    }

    bool cap() { return r_.bytes <= o_.read_cap || bound("read cap"); }

    int dir_cap()
    {
        if (!o_.only.empty())
            return fault();
        bound("dir cap");
        return -1;
    }

    int next(uint32_t c, uint32_t& n)
    {
        uint64_t off = ((uint64_t)g_.fat_off << 9) + (uint64_t)c * 4;
        uint64_t block = off & ~4095ull;
        if (block != fat_at_) {
            uint64_t end_fat = ((uint64_t)g_.fat_off + g_.fat_len) << 9;
            size_t len = (size_t)std::min<uint64_t>(4096, end_fat - block);
            fat_.resize(len);
            fat_at_ = ~0ull;
            if (int e = r_.read(block, fat_.data(), len))
                return e;
            fat_at_ = block;
            if (!cap())
                return -1;
        }
        n = le32(fat_.data() + (off - block));
        return 0;
    }

    uint32_t cluster(uint64_t i) const { return run_[(size_t)i]; }

    int fault() { return 1; }

    bool cycle(const ExPending& p) const
    {
        size_t own = (size_t)std::min<uint64_t>(run_.size(), ceil_);
        for (uint32_t a = p.parent; a < chains_.size(); a = out_.dirs[a].parent)
            for (size_t i = 0; i < own; i++)
                if (std::binary_search(chains_[a].begin(), chains_[a].end(), run_[i]))
                    return true;
        return false;
    }

    int extent(const ExPending& p)
    {
        buf_.clear();
        run_.clear();
        count_ = 0;
        ceil_ = ~0ull;
        tail_bad_ = false;
        uint64_t cs = g_.csize(), most = (o_.only.empty() ? kTreeDirBytes : kTreeLookBytes) / cs + 1;
        if (!p.root && p.flags == 0x03) {
            uint64_t floor = p.size / cs, n = floor + (p.size % cs != 0);
            if (!g_.in_heap(p.cluster) || (floor && !g_.in_heap(p.cluster + floor - 1)))
                return fault();
            if (n > most)
                return dir_cap();
            if (floor && n > floor && !g_.in_heap(p.cluster + floor))
                n = floor;
            for (uint64_t i = 0; i < n; i++)
                run_.push_back((uint32_t)(p.cluster + i));
        } else {
            if (!p.root)
                ceil_ = (p.size + cs - 1) / cs;
            std::unordered_set<uint32_t> seen;
            for (uint32_t c = p.cluster;;) {
                if (!g_.in_heap(c))
                    return fault();
                if (!seen.insert(c).second)
                    return fault();
                if (run_.size() >= most)
                    return dir_cap();
                run_.push_back(c);
                uint32_t n = 0;
                int e = next(c, n);
                if (e)
                    return e < 0 ? -1 : fault();
                if (n >= kExfatEnd)
                    break;
                if (n == 0xFFFFFFF7u || !g_.in_heap(n)) {
                    if (run_.size() < ceil_)
                        return fault();
                    tail_bad_ = true;
                    break;
                }
                c = n;
            }
        }
        if (cycle(p))
            return fault();
        count_ = run_.size();
        return 0;
    }

    bool strict_extent(const ExPending& p)
    {
        buf_.clear();
        run_.clear();
        count_ = 0;
        uint64_t cs = g_.csize();
        auto chain = [&](uint32_t c, bool root) {
            for (;;) {
                if (root && !g_.in_heap(c))
                    return fail("cluster");
                if (root && (uint64_t)run_.size() * cs > kTreeDirBytes)
                    return fail("chain");
                if (!seen_.insert(c).second)
                    return fail("loop");
                run_.push_back(c);
                uint32_t n = 0;
                if (int e = next(c, n))
                    return e < 0 ? false : fail_io(e);
                if (n == 0xFFFFFFFFu)
                    return root || run_.size() == count_ || fail("dir size");
                if (!root && !g_.in_heap(n))
                    return fail("cluster");
                if (!root && run_.size() == count_)
                    return fail("dir size");
                c = n;
            }
        };
        if (p.root) {
            bool ok = chain(p.cluster, true);
            count_ = run_.size();
            return ok;
        }
        if ((p.flags != 0x01 && p.flags != 0x03) || p.size != p.alloc || !p.size || p.size % cs)
            return fail("dir size");
        uint64_t n = p.size / cs;
        if (!g_.in_heap(p.cluster))
            return fail("cluster");
        if ((n - 1) * cs > kTreeDirBytes)
            return fail("chain");
        if (p.flags == 0x03) {
            if (!g_.in_heap(p.cluster + n - 1))
                return fail("cluster");
            for (uint64_t i = 0; i < n; i++) {
                if (!seen_.insert((uint32_t)(p.cluster + i)).second)
                    return fail("loop");
                run_.push_back((uint32_t)(p.cluster + i));
            }
            count_ = n;
            return true;
        }
        count_ = n;
        return chain(p.cluster, false);
    }

    const char* strict_set(uint64_t at, uint64_t end) const
    {
        const uint8_t* e = buf_.data() + at;
        const uint8_t* s = e + 32;
        int k = e[1];
        if (k < 2 || k > 18 || at + 32 * (uint64_t)(k + 1) > end || s[0] != 0xC0)
            return "entry set";
        for (int j = 2; j <= k; j++)
            if (e[32 * j] != 0xC1)
                return "entry set";
        int len = s[3];
        if (!len || (len + 14) / 15 != k - 1)
            return "entry set";
        for (int j = 0; j < len; j++) {
            uint16_t c = le16(e + 64 + 32 * (j / 15) + 2 + 2 * (j % 15));
            uint16_t n = j + 1 < len ? le16(e + 64 + 32 * ((j + 1) / 15) + 2 + 2 * ((j + 1) % 15)) : 0;
            uint16_t b = j ? le16(e + 64 + 32 * ((j - 1) / 15) + 2 + 2 * ((j - 1) % 15)) : 0;
            if (!c || (c >= 0xD800 && c < 0xDC00 && !(n >= 0xDC00 && n < 0xE000)) ||
                (c >= 0xDC00 && c < 0xE000 && !(b >= 0xD800 && b < 0xDC00)))
                return "entry set";
        }
        if (len % 15 && le16(e + 64 + 32 * (len / 15) + 2 + 2 * (len % 15)))
            return "entry set";
        uint16_t sc = 0;
        for (int j = 0; j < 32 * (k + 1); j++)
            if (j != 2 && j != 3)
                sc = (uint16_t)((sc & 1 ? 0x8000 : 0) + (sc >> 1) + e[j]);
        uint16_t attr = le16(e + 4);
        if (sc != le16(e + 2) || (attr & 0x40))
            return "entry set";
        uint64_t valid = le64(s + 8), cs = g_.csize();
        if (!(attr & 0x10) && valid && !g_.in_heap(le32(s + 20)))
            return "cluster";
        if (valid >> 63 || (valid + cs - 1) / cs > used_)
            return "size";
        return nullptr;
    }

    int have(uint64_t want)
    {
        uint64_t cs = g_.csize(), step = std::min<uint64_t>(cs, 4096);
        while (buf_.size() < want) {
            uint64_t at = buf_.size();
            if (at >= count_ * cs)
                return 0;
            if (at + step > (o_.only.empty() ? kTreeDirBytes : kTreeLookBytes))
                return dir_cap() < 0 ? -1 : -2;
            buf_.resize((size_t)(at + step));
            if ((rerr_ = r_.read(g_.cluster_off(cluster(at / cs)) + at % cs, buf_.data() + at, (size_t)step))) {
                buf_.resize((size_t)at);
                if (strict_)
                    fail_io(rerr_);
                return strict_ ? -1 : -2;
            }
            out_.clusters += at % cs == 0;
            if (!cap())
                return -1;
        }
        return 1;
    }

    bool span(uint32_t c, uint64_t bytes) const { return g_.in_heap(c) && g_.in_heap(c + (bytes - 1) / g_.csize()); }

    void decode(const uint8_t* t, size_t n)
    {
        up_.resize(0x10000);
        for (uint32_t i = 0; i < 0x10000; i++)
            up_[i] = (uint16_t)i;
        uint32_t index = 0;
        bool skip = false;
        for (size_t i = 0; i + 1 < n && index <= 0xFFFF; i += 2) {
            uint16_t uni = le16(t + i);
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
    }

    bool card_table(const std::vector<uint8_t>& t, uint32_t want)
    {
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
                index++;
            }
        }
        if (index < 0xFFFF || sum != want)
            return false;
        decode(t.data(), t.size());
        return true;
    }

    int tables()
    {
        uint64_t cs = g_.csize(), bmp = ~0ull, up = ~0ull;
        bool ended = false, subs = !o_.subs.empty();
        for (uint64_t ci = 0; ci < count_ && (up == ~0ull || (subs && bmp == ~0ull && !ended)); ci++) {
            int h = 1;
            for (uint64_t at = ci * cs; at < (ci + 1) * cs; at += 32) {
                h = have(at + 32);
                if (h == -1)
                    return -1;
                if (h == -2)
                    return 1;
                if (!h)
                    break;
                uint8_t type = buf_[(size_t)at];
                if (!type) {
                    ended = true;
                    break;
                }
                if (type == 0x81 && !buf_[(size_t)at + 1] && bmp == ~0ull && !ended)
                    bmp = at;
                if (type == 0x82 && up == ~0ull)
                    up = at;
            }
            if (!h)
                break;
        }
        if (!o_.subs.empty() && !bitmap(bmp))
            return -1;
        bool card = false;
        std::vector<uint8_t> t;
        if (up != ~0ull) {
            uint8_t e[32];
            memcpy(e, buf_.data() + up, 32);
            uint32_t c = le32(e + 20);
            uint64_t len = le64(e + 24), whole = (len + 511) / 512 * 512;
            uint64_t off = c >= 2 ? g_.cluster_off(c) : ~0ull;
            if (!len || off >= dev_ || whole > dev_ - off) {
                fail("upcase");
                return -1;
            }
            t.resize((size_t)whole);
            for (uint64_t o = 0; o < whole; o += 4096) {
                int err = r_.read(off + o, t.data() + o, (size_t)std::min<uint64_t>(4096, whole - o));
                if (err) {
                    if (err == EIO)
                        out_.unread = "upcase table, sector " + std::to_string((off + o) / 512);
                    fail_io(err);
                    return -1;
                }
                if (!cap())
                    return -1;
            }
            table_ = "U";
            table_.append((const char*)e, 32);
            table_.append((const char*)t.data(), t.size());
            card = card_table(t, le32(e + 4));
        }
        if (!card) {
            decode(kExfatUpcase, sizeof kExfatUpcase);
            t.assign(kExfatUpcase, kExfatUpcase + sizeof kExfatUpcase);
        }
        if (o_.subs.empty())
            return 0;
        char hex[17];
        snprintf(hex, sizeof hex, "%016llx",
                 (unsigned long long)hash64(std::string_view((const char*)t.data(), t.size())));
        out_.env += std::string("\nupcase ") + hex;
        return 0;
    }

    bool bitmap(uint64_t bmp)
    {
        if (bmp == ~0ull)
            return fail("bitmap");
        uint8_t e[32];
        memcpy(e, buf_.data() + bmp, 32);
        uint32_t c = le32(e + 20);
        uint64_t need = ((uint64_t)g_.clusters + 7) / 8;
        bmp_len_ = (need + 511) / 512 * 512;
        if (!span(c, bmp_len_) || le64(e + 24) < need)
            return fail("bitmap");
        bmp_off_ = g_.cluster_off(c);
        int64_t t0 = now_ms();
        uint64_t used = 0;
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
                used += (uint64_t)__builtin_popcount(v);
            }
        }
        if (o_.on_bitmap)
            o_.on_bitmap(bmp_len_, now_ms() - t0, used);
        used_ = used;
        return true;
    }

    bool bit(uint32_t c)
    {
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
        return true;
    }

    bool marked()
    {
        for (uint64_t i = 0; i < count_; i++)
            if (!bit(cluster(i)))
                return false;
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
            if (n > 1 || hit->name != w.part || !hit->dir || (hit->hash != hash && !o_.any_hash))
                return fail("sub");
            bool leaf = w.rest.empty();
            std::string rel = leaf || p.rel.empty() ? w.part : p.rel + "/" + w.part;
            subs.push_back({hit->cluster, ~0u, 0, hit->flags, hit->size, hit->alloc, rel, w.part, false,
                            std::move(w.rest), leaf ? p.rel : ""});
        }
        return true;
    }

    int set_read(uint64_t at, uint64_t end) const
    {
        int n = (uint8_t)(buf_[(size_t)at + 1] + 1), mode = 0;
        if (at + 32 * (uint64_t)n > end)
            return -1;
        for (int j = 0; j < n; j++) {
            uint8_t t = buf_[(size_t)(at + 32 * (uint64_t)j)];
            bool sec = t >= 0xC2 && t <= 0xDF;
            if (t < 0x80)
                return -1;
            if (mode == 0 && t == 0x85)
                mode = 1;
            else if (mode == 1 && t == 0xC0)
                mode = 2;
            else if ((mode == 2 || mode == 3) && t == 0xC1)
                mode = 3;
            else if ((mode == 3 || mode == 4) && sec)
                mode = 4;
            else
                return -1;
        }
        return n;
    }

    bool name_units(uint64_t at, int n, std::vector<uint16_t>& u) const
    {
        u.clear();
        for (int j = 2; j < n && u.size() < kExfatNameMax; j++) {
            const uint8_t* e = buf_.data() + at + 32 * (uint64_t)j;
            if (e[0] != 0xC1)
                break;
            int k = 0;
            while (k < 15 && le16(e + 2 + 2 * k))
                u.push_back(le16(e + 2 + 2 * k++));
            if (k < 15)
                break;
        }
        if (u.size() > kExfatNameMax)
            u.resize(kExfatNameMax);
        return !u.empty();
    }

    int lookup(uint64_t from, uint64_t end, const std::vector<uint16_t>& want, uint16_t hash, uint64_t& found) const
    {
        auto it = want.size() > 0xFF ? sets_.end() : sets_.find((uint32_t)hash << 8 | (uint32_t)want.size());
        if (it == sets_.end())
            return 0;
        const std::vector<uint64_t>& starts = it->second;
        auto mid = std::lower_bound(starts.begin(), starts.end(), from);
        for (int pass = 0; pass < 2; pass++) {
            uint64_t b = pass ? from : end;
            for (auto c = pass ? starts.begin() : mid; c != (pass ? mid : starts.end()); ++c) {
                int step = 0, order = 0, ext = 0;
                size_t len = 0;
                uint64_t open = 0;
                for (uint64_t at = *c; at < b; at += 32) {
                    const uint8_t* e = buf_.data() + at;
                    uint8_t t = e[0];
                    if (at > *c && (t == 0x85 || !step))
                        break;
                    if (t < 0x80) {
                        step = 0;
                    } else if (t == 0x85) {
                        step = 1;
                        ext = e[1];
                        open = at;
                    } else if (t == 0xC0) {
                        if (step == 1 && le16(e + 4) == hash && e[3] == want.size()) {
                            step = 2;
                            order = 1;
                            len = 0;
                        } else {
                            step = 0;
                        }
                    } else if (t == 0xC1) {
                        if (step != 2) {
                            step = 0;
                            continue;
                        }
                        size_t base = 15 * (size_t)(++order - 2), k = 0;
                        while (k < 15 && le16(e + 2 + 2 * k))
                            k++;
                        bool same = true;
                        for (size_t i = 0; same && i < k; i++)
                            same = base + i < want.size() && up_[want[base + i]] == up_[le16(e + 2 + 2 * i)];
                        len += k;
                        if (!same) {
                            step = 0;
                        } else if (len == want.size()) {
                            if (order == ext) {
                                found = open;
                                return 1;
                            }
                            step = 3;
                        }
                    } else if (t >= 0xC0 && step == 3) {
                        if (++order == ext) {
                            found = open;
                            return 1;
                        }
                    } else {
                        step = 0;
                    }
                }
            }
        }
        return 0;
    }

    TreeEnt entry_of(const std::string& name, uint64_t at) const
    {
        const uint8_t* e = buf_.data() + at;
        const uint8_t* s = e + 32;
        uint16_t attr = le16(e + 4);
        TreeEnt t;
        t.name = name;
        t.kind = attr & 0x10 ? kEntDir : attr & 0x40 ? kEntOther : kEntFile;
        t.size = (int64_t)le64(s + 8);
        t.mtime = exfat_mtime(le32(e + 12), tz_);
        if (!le32(s + 20) && (t.kind == kEntDir || le64(s + 8)))
            t.res = {TreeErr::Fail, EIO};
        return t;
    }

    int parse(const ExPending& p, uint32_t self, TreeDir& d, std::vector<ExPending>& subs)
    {
        uint64_t end = 0;
        for (;;) {
            int h = have(end + 32);
            if (h == -1)
                return -1;
            if (h == -2)
                return fault();
            if (!h || !buf_[(size_t)end])
                break;
            end += 32;
        }
        if (tail_bad_ && end == buf_.size())
            return fault();
        for (uint64_t at = end; !o_.only.empty() && (p.root || at < p.size); at += 32) {
            int h = have(at + 32);
            if (h == -1)
                return -1;
            if (h == -2 || (h && buf_[(size_t)at] & 0x80))
                return fault();
            if (!h)
                break;
        }
        uint64_t cs = g_.csize(), size = p.root ? count_ * cs : p.size, own = std::min<uint64_t>(run_.size(), ceil_);
        uint64_t cur = 0, stop = end;
        for (uint64_t at = 0; at < end; at += 32) {
            if (buf_[(size_t)at] != 0x85)
                continue;
            if (cur >= size) {
                stop = at;
                break;
            }
            cur = at + 32;
        }
        if (!p.root && p.flags == 0x03 && p.size % cs && cur < size && end >= p.size / cs * cs)
            return fault();
        if (tail_bad_ && ((cur + 512) & ~511ull) < size)
            return fault();
        for (uint64_t k = own; k < run_.size() && k * cs < cur; k++)
            reads_.push_back({self, cluster(k), p.rel});
        sets_.clear();
        for (uint64_t at = 0; at + 64 <= end; at += 32)
            if (buf_[(size_t)at] == 0x85 && buf_[(size_t)at + 32] == 0xC0)
                sets_[(uint32_t)le16(buf_.data() + at + 36) << 8 | buf_[(size_t)at + 35]].push_back(at);
        if (strict_ && end < buf_.size() && end / g_.csize() + 1 < count_) {
            fail("zero");
            return -1;
        }
        std::string sum, name;
        std::vector<std::string> names;
        std::unordered_set<std::string> seen;
        std::vector<Cand> cands;
        std::vector<TreeEnt> ents;
        std::vector<uint16_t> u, want;
        bool way = !p.want.empty();
        if (p.root && !way)
            sum = table_;
        for (uint64_t at = 0; at < stop; at += 32) {
            const uint8_t* e = buf_.data() + at;
            if (e[0] != 0x85)
                continue;
            if (const char* w = strict_ ? strict_set(at, end) : nullptr) {
                fail(w);
                return -1;
            }
            int n = set_read(at, end);
            bool dir = le16(e + 4) & 0x10;
            bool named = n >= 3 && name_units(at, n, u);
            if (named)
                exfat_name(u, o_.utf8, name, want);
            if (way) {
                if (named)
                    cands.push_back({u, name, dir, le32(e + 52), e[33], le64(e + 40), le64(e + 56), le16(e + 36)});
                continue;
            }
            if (!o_.only.empty()) {
                if (!named)
                    return fault();
                for (bool utf8 : {true, false}) {
                    exfat_name(u, utf8, name, want);
                    if (!utf8 && !ents.empty() && name == ents.back().name)
                        break;
                    std::string rel = p.rel.empty() ? name : p.rel + "/" + name;
                    ents.push_back({name, dir ? kEntDir : kEntFile, 0, 0, {TreeErr::Ok, 0}});
                    if (dir && p.depth < kTreeDepth && on_way(o_.only, rel))
                        subs.push_back({le32(e + 52), self, p.depth + 1, e[33], le64(e + 40), le64(e + 56), rel, name,
                                        false, {}, p.base});
                }
                continue;
            }
            if (named && name[0] == '.')
                continue;
            bool enter = true, untimed = false;
            if (named && o_.rule) {
                enter = false;
                if (!o_.rule(name, dir, p.depth, enter, untimed))
                    continue;
                enter = enter && dir;
            }
            size_t have_n = (size_t)std::min<uint64_t>((uint64_t)e[1] + 1, (end - at) / 32);
            std::string set((const char*)e, 32 * have_n);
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
            if (!named) {
                names.push_back(std::string((const char*)e, 32));
                out_.dropped[kDropSet]++;
                continue;
            }
            names.push_back(name);
            if (strict_) {
                std::string rel = p.rel.empty() ? name : p.rel + "/" + name;
                out_.entries++;
                out_.files += !dir;
                if (o_.on_entry)
                    o_.on_entry(rel, dir, le64(e + 40), le32(e + 12));
                if (enter && dir)
                    subs.push_back({le32(e + 52), self, p.depth + 1, e[33], le64(e + 40), le64(e + 56), rel, name,
                                    false, {}, p.base});
                continue;
            }
            if (name.find('/') != std::string::npos) {
                out_.dropped[kDropSlash]++;
                continue;
            }
            if (!seen.insert(name).second) {
                out_.dropped[kDropTwin]++;
                continue;
            }
            bool sur = want != u;
            size_t full = want.size();
            while (!want.empty() && want.back() == 0x2E)
                want.pop_back();
            uint16_t hash = 0;
            for (uint16_t x : want)
                for (uint8_t b : {(uint8_t)up_[x], (uint8_t)(up_[x] >> 8)})
                    hash = (uint16_t)((hash & 1 ? 0x8000 : 0) + (hash >> 1) + b);
            uint64_t hit = 0;
            if (want.empty() || (!lookup(at, end, want, hash, hit) &&
                                 !(o_.any_hash && lookup(at, end, want, le16(e + 36), hit)))) {
                out_.dropped[sur                              ? kDropSurrogate
                             : want.size() != full            ? kDropDots
                             : le16(e + 36) != hash           ? kDropHash
                                                              : kDropLength]++;
                continue;
            }
            TreeEnt t = entry_of(name, hit);
            std::string rel = p.rel.empty() ? name : p.rel + "/" + name;
            out_.entries++;
            out_.files += t.kind != kEntDir;
            if (o_.on_entry)
                o_.on_entry(rel, t.kind == kEntDir, (uint64_t)t.size, le32(buf_.data() + hit + 12));
            const uint8_t* s = buf_.data() + hit + 32;
            if (enter && t.kind == kEntDir && t.res.cls == TreeErr::Ok && p.depth < kTreeDepth)
                subs.push_back({le32(s + 20), self, p.depth + 1, s[1], le64(s + 8), le64(s + 24), rel, name, false, {},
                                p.base});
            ents.push_back(std::move(t));
        }
        if (way)
            return find(p, cands, subs) ? 0 : -1;
        d.digest = hash64(sum);
        d.names = tree_names_hash(std::move(names));
        if (o_.on_list) {
            std::sort(ents.begin(), ents.end(), [](const TreeEnt& a, const TreeEnt& b) { return a.name < b.name; });
            o_.on_list(p.rel, 0, ents);
        }
        return 0;
    }

    PassReader& r_;
    const ExfatGeom& g_;
    uint64_t dev_;
    int tz_;
    const std::atomic<bool>* cancel_;
    const FatTreeOpts& o_;
    TreePass& out_;
    std::vector<uint8_t> buf_, fat_, bmpb_;
    std::vector<uint32_t> run_;
    std::vector<std::vector<uint32_t>> chains_;
    std::string table_;
    std::vector<uint16_t> up_;
    std::unordered_map<uint32_t, std::vector<uint64_t>> sets_;
    struct ReadOn {
        uint32_t dir, cluster;
        std::string rel;
    };
    std::vector<ReadOn> reads_;
    uint64_t fat_at_ = ~0ull, count_ = 0, ceil_ = ~0ull, bmp_off_ = 0, bmp_len_ = 0, bmp_at_ = ~0ull, used_ = 0;
    int rerr_ = 0;
    bool strict_, tail_bad_ = false;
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
    if (s[510] != 0x55 || s[511] != 0xAA)
        return bad("signature");
    if (s[108] != 9)
        return bad("sector");
    if (s[109] > 16)
        return bad("cluster");
    g->shift = s[109];
    g->volume = le64(s + 72);
    g->fat_off = le32(s + 80);
    g->fat_len = le32(s + 84);
    g->heap_off = le32(s + 88);
    g->clusters = le32(s + 92);
    g->root_cluster = le32(s + 96);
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
        if (e == EIO)
            out.unread = "boot sector, sector 0";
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
        struct timeval tv;
        struct timezone tz {};
        int west = gettimeofday(&tv, &tz) == 0 ? tz.tz_minuteswest : 0;
        ExfatWalker w(r, x, size, west, cancel, o, out);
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

bool fat_tree_music(int fd, uint64_t* left_bytes, int64_t* left_ms)
{
    if (*left_ms <= 0 || !*left_bytes)
        return true;
    struct stat st;
    uint64_t size = 0;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
        size = (uint64_t)st.st_size;
    else if (ioctl(fd, BLKGETSIZE64, &size) != 0)
        size = 0;
    int64_t until = now_ms() + *left_ms;
    std::atomic<bool> stop{false};
    bool hit = false;
    FatTreeOpts o;
    o.read_cap = *left_bytes;
    o.on_dir = [&] {
        if (now_ms() >= until)
            stop = true;
    };
    o.on_entry = [&](const std::string& path, bool dir, uint64_t, uint32_t) {
        if (!dir && format_ext(path.c_str(), true) != Format::None) {
            hit = true;
            stop = true;
        }
    };
    TreePass out;
    bool ok = fat_tree_fd(fd, size, &stop, out, o);
    *left_ms = std::max<int64_t>(0, until - now_ms());
    *left_bytes -= std::min(out.read_bytes, *left_bytes);
    return hit || !ok;
}

int exfat_roots_set(int fd, uint64_t size, std::string* why)
{
    FatTreeOpts o;
    TreePass out;
    PassReader r(fd, o.drop_new, o);
    uint8_t s[512];
    ExfatGeom x;
    int e = r.read(0, s, sizeof s);
    if (e) {
        *why = std::string("read: ") + strerror(e);
        return -1;
    }
    if (!exfat_geom(s, size, &x, why))
        return 1;
    ExfatWalker w(r, x, size, 0, nullptr, o, out);
    int rc = w.roots();
    *why = out.why;
    return rc;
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

namespace {

int device_miss(const std::string& root, const std::string& src)
{
    struct stat rs, ds;
    if (stat(root.c_str(), &rs) != 0 || stat(src.c_str(), &ds) != 0)
        return errno;
    return S_ISBLK(ds.st_mode) && ds.st_rdev == rs.st_dev ? 0 : -1;
}

bool card_sync(const std::string& root)
{
    int fd = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = fd >= 0 && syncfs(fd) == 0;
    if (fd >= 0)
        close(fd);
    return ok;
}

bool sectors_written(const std::string& root, unsigned long long& n)
{
    struct stat st;
    std::vector<uint8_t> b;
    if (stat(root.c_str(), &st) != 0)
        return false;
    std::string path = "/sys/dev/block/" + std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev));
    return read_file(path + "/stat", b, 512) &&
           sscanf(std::string(b.begin(), b.end()).c_str(), "%*u %*u %*u %*u %*u %*u %llu", &n) == 1;
}

}

bool fat_tree_mounted(const std::string& root, const std::string& src, const std::string& opts,
                      const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o)
{
    out.dirs.clear();
    out.failed = false;
    out.src = src;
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
    if (device_miss(root, src)) {
        out.why = "device";
        return false;
    }
    out.sync_ms = 0;
    if (rw) {
        int64_t s0 = now_ms();
        bool synced = card_sync(root);
        out.sync_ms = now_ms() - s0;
        if (!synced) {
            out.why = "syncfs";
            out.failed = true;
            return false;
        }
    }
    unsigned long long before = 0, after = 0;
    bool counted = rw && out.list_only && sectors_written(root, before);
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
    if (rw && out.list_only && !(cancel && cancel->load()))
        out.moved = !counted || !card_sync(root) || !sectors_written(root, after) ? "no write count"
                    : after != before                                             ? "card write"
                                                                                  : "";
    return ok;
}

bool fat_flush_mounted(const std::string& root, const std::string& src, int64_t* dev_ms, int64_t* sync_ms,
                       std::string* why)
{
    if (int e = device_miss(root, src)) {
        *why = e < 0 ? std::string("device: the root is on another device") : std::string("device: ") + strerror(e);
        return false;
    }
    int64_t t0 = now_ms();
    int fd = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && fsync(fd) == 0;
    int e = ok ? 0 : errno;
    if (fd >= 0)
        close(fd);
    *dev_ms = now_ms() - t0;
    if (!ok) {
        *why = std::string("device: ") + strerror(e);
        return false;
    }
    t0 = now_ms();
    int dfd = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    ok = dfd >= 0 && syncfs(dfd) == 0;
    e = ok ? 0 : errno;
    if (dfd >= 0)
        close(dfd);
    *sync_ms = now_ms() - t0;
    if (!ok) {
        *why = std::string("syncfs: ") + strerror(e);
        return false;
    }
    return true;
}

}
