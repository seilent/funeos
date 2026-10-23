#include "fatdir.h"

#include <cerrno>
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

struct PassReader : FatReader {
    int fd;
    bool drop;
    uint64_t bytes = 0;
    long page;

    PassReader(int fd, bool drop) : fd(fd), drop(drop), page(sysconf(_SC_PAGESIZE)) {}

    int read(uint64_t off, void* buf, size_t n) override
    {
        uint64_t ps = (uint64_t)page, a = off / ps * ps, b = (off + n + ps - 1) / ps * ps;
        std::vector<unsigned char> res;
        bool known = false;
        if (drop) {
            void* m = mmap(nullptr, (size_t)(b - a), PROT_READ, MAP_SHARED, fd, (off_t)a);
            if (m != MAP_FAILED) {
                res.resize((size_t)((b - a) / (uint64_t)page));
                known = mincore(m, (size_t)(b - a), res.data()) == 0;
                munmap(m, (size_t)(b - a));
            }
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
        if (!known) {
            posix_fadvise(fd, (off_t)a, (off_t)(b - a), POSIX_FADV_DONTNEED);
            return 0;
        }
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
};

class Walker {
public:
    Walker(PassReader& r, const FatGeom& g, const std::atomic<bool>* cancel, const FatTreeOpts& o, TreePass& out)
        : r_(r), g_(g), cancel_(cancel), o_(o), out_(out)
    {
    }

    bool run()
    {
        std::vector<Pending> stack;
        stack.push_back({g_.bits == 32 ? g_.root_cluster : 0, ~0u, 0, "", ""});
        while (!stack.empty()) {
            if (cancel_ && cancel_->load())
                return fail("cancelled");
            if (o_.on_dir)
                o_.on_dir();
            Pending p = std::move(stack.back());
            stack.pop_back();
            if (p.depth > kTreeDepth)
                return fail("depth");
            TreeDir d;
            d.key = tree_path_key(p.rel);
            if (!keys_.insert(d.key).second)
                return fail("duplicate");
            if (!read_dir(p.cluster, p.parent == ~0u && g_.bits != 32))
                return false;
            std::vector<Pending> subs;
            d.parent = p.parent;
            d.name = p.name;
            uint32_t self = (uint32_t)out_.dirs.size();
            if (!parse(p, self, d, subs))
                return false;
            out_.dirs.push_back(std::move(d));
            for (auto it = subs.rbegin(); it != subs.rend(); ++it)
                stack.push_back(std::move(*it));
        }
        return true;
    }

private:
    bool fail(const char* why)
    {
        out_.why = why;
        return false;
    }

    bool fail_io(int e)
    {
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
            return fail("read cap");
        return true;
    }

    bool parse(const Pending& p, uint32_t self, TreeDir& d, std::vector<Pending>& subs)
    {
        std::string sum;
        std::vector<std::string> names;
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
            }
            bool dir = attr & 0x10;
            if (name.empty() || name[0] == '.') {
                reset();
                continue;
            }
            uint8_t ent[32];
            memcpy(ent, e, 32);
            ent[18] = ent[19] = 0;
            if (dir) {
                memset(ent + 22, 0, 4);
                memset(ent + 28, 0, 4);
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
                o_.on_entry(rel, dir, e);
            names.push_back(name);
            if (dir) {
                uint32_t cl = (uint32_t)le16(e + 26) | (g_.bits == 32 ? (uint32_t)le16(e + 20) << 16 : 0);
                subs.push_back({cl, self, p.depth + 1, rel, name});
            }
            reset();
        }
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

}

bool fat_tree_fd(int fd, uint64_t size, const std::atomic<bool>* cancel, TreePass& out, const FatTreeOpts& o)
{
    int64_t t0 = now_ms();
    out.dirs.clear();
    out.why.clear();
    out.entries = out.files = out.after_zero = 0;
    posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
    PassReader r(fd, o.drop_new);
    uint8_t s[512];
    FatGeom g;
    std::string why;
    int e = r.read(0, s, sizeof s);
    if (e) {
        out.why = std::string("read: ") + strerror(e);
        return false;
    }
    if (fat_geom(s, size, &g, &why) != kFatClean) {
        out.why = why;
        return false;
    }
    Walker w(r, g, cancel, o, out);
    bool ok = w.run();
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
            return false;
        }
    }
    int fd = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        out.why = std::string("open: ") + strerror(errno);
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
