#include "builtin.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr int kTreeDepth = 16;
constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr int kFileFlags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
constexpr int kHeldFlags = O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;
constexpr long kMsdosMagic = 0x4d44;
constexpr const char* kRetired[] = {"bin",           "floor.bin",     "index.seq",       "index.cache",
                                    "index.host",    "floor.bin.tmp", "index.seq.tmp",   "index.cache.tmp",
                                    "index.host.tmp"};

bool read_all(int fd, void* dst, size_t n, uint64_t off)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t*)dst + got, n - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        got += (size_t)r;
    }
    return true;
}

template <class Ehdr, class Phdr>
bool elf_static(int fd, uint64_t size, bool swap)
{
    auto u16 = [swap](uint16_t v) { return swap ? (uint16_t)__builtin_bswap16(v) : v; };
    auto u32 = [swap](uint32_t v) { return swap ? __builtin_bswap32(v) : v; };
    auto un = [swap](auto v) {
        if constexpr (sizeof v == 8)
            return swap ? __builtin_bswap64(v) : v;
        else
            return swap ? __builtin_bswap32(v) : v;
    };
    Ehdr eh;
    if (size < sizeof eh || !read_all(fd, &eh, sizeof eh, 0))
        return false;
    uint16_t type = u16(eh.e_type), num = u16(eh.e_phnum), ent = u16(eh.e_phentsize);
    uint64_t off = (uint64_t)un(eh.e_phoff);
    if ((type != ET_EXEC && type != ET_DYN) || num == 0 || num > 64 || ent != sizeof(Phdr) || off > size ||
        (uint64_t)num * ent > size - off)
        return false;
    bool load = false;
    for (uint16_t i = 0; i < num; i++) {
        Phdr ph;
        if (!read_all(fd, &ph, sizeof ph, off + (uint64_t)i * ent))
            return false;
        uint32_t t = u32(ph.p_type);
        if (t == PT_INTERP)
            return false;
        load = load || t == PT_LOAD;
    }
    return load;
}

bool remove_at(int at, const char* name, int depth, dev_t dev,
               const std::function<dev_t(const struct stat&, const char*)>& device)
{
    struct stat st;
    if (fstatat(at, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return unlinkat(at, name, 0) == 0 || errno == ENOENT;
    if (depth >= kTreeDepth || (device ? device(st, name) : st.st_dev) != dev)
        return false;
    int d = openat(at, name, kDirFlags);
    if (d < 0)
        return false;
    DIR* dp = fdopendir(d);
    if (!dp) {
        ::close(d);
        return false;
    }
    std::vector<std::string> names;
    while (dirent* e = readdir(dp))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            names.push_back(e->d_name);
    bool ok = true;
    for (const std::string& n : names)
        ok = remove_at(dirfd(dp), n.c_str(), depth + 1, dev, device) && ok;
    closedir(dp);
    return unlinkat(at, name, AT_REMOVEDIR) == 0 || (ok && errno == ENOENT);
}

bool dir_ok(int fd, uid_t owner, mode_t deny)
{
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == owner && (st.st_mode & deny) == 0;
}

bool svc_elf_static(int fd, uint64_t size)
{
    unsigned char id[EI_NIDENT];
    if (size < EI_NIDENT || !read_all(fd, id, sizeof id, 0) || memcmp(id, ELFMAG, SELFMAG) != 0)
        return false;
    if (id[EI_DATA] != ELFDATA2LSB && id[EI_DATA] != ELFDATA2MSB)
        return false;
    bool swap = (id[EI_DATA] == ELFDATA2MSB) != (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__);
    if (id[EI_CLASS] == ELFCLASS32)
        return elf_static<Elf32_Ehdr, Elf32_Phdr>(fd, size, swap);
    if (id[EI_CLASS] == ELFCLASS64)
        return elf_static<Elf64_Ehdr, Elf64_Phdr>(fd, size, swap);
    return false;
}

const char* file_why(int fd, uid_t owner, mode_t mode, struct stat& st)
{
    if (fstat(fd, &st) != 0)
        return "io";
    if (!S_ISREG(st.st_mode) || st.st_uid != owner || (st.st_mode & 07777) != mode || st.st_nlink != 1)
        return "file";
    return nullptr;
}

}

bool svc_remove_tree(int at, const char* name,
                     const std::function<dev_t(const struct stat&, const char*)>& device)
{
    struct stat top;
    return fstat(at, &top) == 0 && remove_at(at, name, 0, device ? device(top, ".") : top.st_dev, device);
}

int SvcBrokerOps::openat(int at, const char* name, int flags, mode_t mode) { return ::openat(at, name, flags, mode); }

int SvcBrokerOps::mkdirat(int at, const char* name, mode_t mode) { return ::mkdirat(at, name, mode); }

int SvcBrokerOps::unlinkat(int at, const char* name, int flags) { return ::unlinkat(at, name, flags); }

int SvcBrokerOps::fstatat(int at, const char* name, struct stat* st, int flags) { return ::fstatat(at, name, st, flags); }

int SvcBrokerOps::fstatfs(int fd, struct statfs* st) { return ::fstatfs(fd, st); }

int SvcBrokerOps::ftruncate(int fd, off_t size) { return ::ftruncate(fd, size); }

int SvcBrokerOps::fsync(int fd) { return ::fsync(fd); }

int SvcBrokerOps::close(int fd) { return ::close(fd); }

int64_t SvcBrokerOps::now_ms()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

SvcBrokerOps& svc_broker_ops()
{
    static SvcBrokerOps ops;
    return ops;
}

namespace {

struct Held {
    std::string name;
    int fd = -1;
    bool dir = false;
};

struct Walk {
    SvcBrokerOps& o;
    SvcTreeStep& st;
    bool cut = false, out = false;
    uint64_t cluster = 512;
    int left = 0, err = 0;
    int64_t until = INT64_MAX;
    std::vector<Held> batch;
    uint64_t sum = 0;

    void fail(int e)
    {
        st.ok = false;
        if (!err)
            err = e;
    }
};

int fs_of(Walk& w, int at, const std::string& name, bool cut)
{
    struct statfs f;
    if (w.o.fstatfs(at, &f) != 0) {
        int e = errno;
        fprintf(stderr, "funeos: svc: %s not removed, fstatfs: %s\n", name.c_str(), strerror(e));
        return e;
    }
    if (f.f_bsize <= 0) {
        fprintf(stderr, "funeos: svc: %s not removed, fstatfs block size %ld\n", name.c_str(), (long)f.f_bsize);
        return EINVAL;
    }
    w.cut = cut && (long)f.f_type == kMsdosMagic;
    w.cluster = (uint64_t)f.f_bsize;
    return 0;
}

uint64_t clusters(uint64_t size, uint64_t cluster) { return (size + cluster - 1) / cluster; }

void flush(Walk& w, int d)
{
    if (w.batch.empty())
        return;
    for (const Held& h : w.batch) {
        if (w.o.unlinkat(d, h.name.c_str(), h.dir ? AT_REMOVEDIR : 0) == 0)
            w.st.removed++;
        else
            w.fail(errno);
    }
    w.o.fsync(d);
    for (const Held& h : w.batch)
        if (h.fd >= 0)
            w.o.close(h.fd);
    w.o.fsync(d);
    w.left -= (int)w.batch.size();
    w.batch.clear();
    w.sum = 0;
}

bool take(Walk& w, int d, const std::string& name)
{
    bool any = w.st.removed > 0 || !w.batch.empty();
    if ((int)w.batch.size() >= w.left || (any && w.o.now_ms() >= w.until)) {
        flush(w, d);
        w.out = true;
        return false;
    }
    struct stat st;
    if (w.o.fstatat(d, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno != ENOENT)
            w.fail(errno);
        return true;
    }
    bool dir = S_ISDIR(st.st_mode), reg = S_ISREG(st.st_mode);
    uint64_t c = reg || dir ? clusters((uint64_t)st.st_size, w.cluster) : 0;
    bool big = reg && w.cut && c > kSvcHeldClusters;
    uint64_t left = big ? c - (c - 1) / kSvcHeldClusters * kSvcHeldClusters : c;
    if (!w.batch.empty() && ((int)w.batch.size() >= kSvcHeldEntries || w.sum + left > kSvcHeldClusters))
        flush(w, d);
    Held h{name, -1, dir};
    if (reg || dir) {
        h.fd = w.o.openat(d, name.c_str(), (dir ? O_RDONLY | O_DIRECTORY : big ? O_RDWR : O_RDONLY) | kHeldFlags, 0);
        if (h.fd < 0) {
            if (errno != ENOENT)
                w.fail(errno);
            return true;
        }
    }
    off_t size = st.st_size;
    while (big && clusters((uint64_t)size, w.cluster) > kSvcHeldClusters) {
        size -= (off_t)(kSvcHeldClusters * w.cluster);
        if (w.o.ftruncate(h.fd, size) != 0 || w.o.fsync(h.fd) != 0) {
            w.fail(errno);
            w.o.close(h.fd);
            return true;
        }
        w.st.cuts++;
    }
    w.batch.push_back(std::move(h));
    w.sum += left;
    return true;
}

std::vector<std::string> names_in(int d)
{
    std::vector<std::string> out;
    int f = ::openat(d, ".", kDirFlags);
    DIR* dp = f < 0 ? nullptr : fdopendir(f);
    if (!dp) {
        if (f >= 0)
            ::close(f);
        return out;
    }
    while (dirent* e = readdir(dp))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            out.push_back(e->d_name);
    closedir(dp);
    std::sort(out.begin(), out.end());
    return out;
}

void empty_dir(Walk& w, int d, int depth)
{
    std::vector<std::string> names = names_in(d);
    for (const std::string& n : names) {
        struct stat st;
        if (w.o.fstatat(d, n.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode))
            continue;
        if (depth >= kTreeDepth) {
            w.fail(ELOOP);
            continue;
        }
        int s = w.o.openat(d, n.c_str(), kDirFlags, 0);
        if (s < 0) {
            w.fail(errno);
            continue;
        }
        empty_dir(w, s, depth + 1);
        w.o.close(s);
        if (w.out)
            return;
    }
    for (const std::string& n : names)
        if (!take(w, d, n))
            return;
    flush(w, d);
}

}

int svc_unlink_held(SvcBrokerOps& o, int at, const std::string& name, bool cut)
{
    SvcTreeStep st;
    Walk w{o, st};
    w.left = 1;
    if (int e = fs_of(w, at, name, cut))
        return e;
    struct stat s;
    if (o.fstatat(at, name.c_str(), &s, AT_SYMLINK_NOFOLLOW) != 0)
        return errno;
    take(w, at, name);
    flush(w, at);
    return w.err;
}

SvcTreeStep svc_remove_step(SvcBrokerOps& o, int at, const std::string& name, bool cut, int entries, int64_t ms)
{
    SvcTreeStep st;
    Walk w{o, st};
    w.left = entries;
    w.until = o.now_ms() + ms;
    if (fs_of(w, at, name, cut)) {
        st.done = true;
        st.ok = false;
        return st;
    }
    struct stat s;
    if (o.fstatat(at, name.c_str(), &s, AT_SYMLINK_NOFOLLOW) != 0) {
        st.done = true;
        st.ok = errno == ENOENT;
        return st;
    }
    if (S_ISDIR(s.st_mode)) {
        int d = o.openat(at, name.c_str(), kDirFlags, 0);
        if (d < 0) {
            st.done = true;
            st.ok = false;
            return st;
        }
        empty_dir(w, d, 1);
        o.close(d);
    }
    if (!w.out && take(w, at, name))
        flush(w, at);
    st.done = !w.out || (!st.removed && !st.ok);
    return st;
}

int SvcBuiltin::root(const std::string& path, mode_t deny, bool writable) const
{
    if (path.empty())
        return -1;
    if (!writable) {
        int fd = ::open(path.c_str(), kDirFlags);
        if (fd >= 0 && !dir_ok(fd, d_.owner, deny)) {
            ::close(fd);
            errno = EPERM;
            return -1;
        }
        return fd;
    }
    size_t s = path.rfind('/');
    std::string parent = s == std::string::npos ? "." : path.substr(0, s);
    while (parent.size() > 1 && parent.back() == '/')
        parent.pop_back();
    if (parent.empty())
        parent = "/";
    const char* leaf = s == std::string::npos ? path.c_str() : path.c_str() + s + 1;
    int up = ::open(parent.c_str(), kDirFlags);
    if (up < 0)
        return -1;
    int fd = openat(up, leaf, kDirFlags);
    int err = errno;
    bool ok = fd >= 0 && dir_ok(up, d_.owner, 022) && dir_ok(fd, d_.owner, deny);
    ::close(up);
    if (fd < 0) {
        errno = err;
        return -1;
    }
    if (!ok) {
        ::close(fd);
        errno = EPERM;
        return -1;
    }
    return fd;
}

void SvcBuiltin::said(const std::string& path, int err) const
{
    std::lock_guard<std::mutex> g(said_mu_);
    auto it = said_.find(path);
    if (err == (it == said_.end() ? 0 : it->second))
        return;
    gen_++;
    if (!err) {
        said_.erase(it);
        return;
    }
    said_[path] = err;
    fprintf(stderr, "funeos: svc: %s not usable: %s\n", path.c_str(), strerror(err));
}

std::string SvcBuiltin::dev_why() const
{
    if (!d_.test_image || d_.dev.empty())
        return "";
    int r = root(d_.dev, 077, true);
    int err = r < 0 ? errno : 0;
    if (r >= 0)
        ::close(r);
    said(d_.dev, err == ENOENT ? 0 : err);
    return err && err != ENOENT ? "file" : "";
}

uint32_t SvcBuiltin::image_version(const std::string& id) const
{
    SvcListed l;
    return check(id, nullptr, l, true) ? l.manifest.version : 0;
}

bool SvcBuiltin::check(const std::string& id, int* out_fd, SvcListed& out, bool image_only) const
{
    out = SvcListed();
    out.id = id;
    auto fail = [&](const char* w) {
        out.why = w;
        return false;
    };
    if (!svc_id_ok(id))
        return fail("missing");
    mode_t deny = 022;
    int dfd = -1;
    if (d_.test_image && !d_.dev.empty() && !image_only) {
        int r = root(d_.dev, 077, true);
        int err = r < 0 ? errno : 0;
        said(d_.dev, err == ENOENT ? 0 : err);
        if (r < 0 && err != ENOENT) {
            out.dev = true;
            return fail("file");
        }
        if (r >= 0) {
            dfd = openat(r, id.c_str(), kDirFlags);
            err = dfd < 0 ? errno : 0;
            ::close(r);
            said(d_.dev + "/" + id, err == ENOENT ? 0 : err);
            if (dfd < 0 && err != ENOENT) {
                out.dev = true;
                return fail("file");
            }
            out.dev = dfd >= 0;
            deny = 077;
        }
    }
    if (dfd < 0) {
        deny = 022;
        int r = root(d_.image, deny, false);
        if (r < 0)
            return fail(errno == ENOENT ? "missing" : "file");
        dfd = openat(r, id.c_str(), kDirFlags);
        int err = errno;
        ::close(r);
        if (dfd < 0)
            return fail(err == ENOENT ? "missing" : "file");
    }
    if (!dir_ok(dfd, d_.owner, deny)) {
        ::close(dfd);
        return fail("file");
    }
    struct stat st;
    int mf = openat(dfd, "manifest", kFileFlags);
    if (mf < 0) {
        int err = errno;
        ::close(dfd);
        return fail(err == ENOENT ? "missing" : "file");
    }
    const char* why = file_why(mf, d_.owner, 0644, st);
    std::vector<uint8_t> man;
    if (!why && (st.st_size <= 0 || st.st_size > sp::manifestMax))
        why = "manifest";
    if (!why) {
        man.resize((size_t)st.st_size);
        if (!read_all(mf, man.data(), man.size(), 0))
            why = "io";
    }
    ::close(mf);
    if (!why && svc_manifest_parse(man.data(), man.size(), out.manifest) != SvcManifestError::None)
        why = "manifest";
    if (!why && out.manifest.id != id)
        why = "manifest";
    if (!why) {
        SvcManifestError e = svc_manifest_fits(out.manifest, d_.board, d_.image_seq, d_.test_image);
        out.fit = e;
        if (e == SvcManifestError::Board && out.manifest.kind == sp::val::KIND::canvas && svc_canvas_barred(d_.board))
            fprintf(stderr, "funeos: svc: %s not for this player, canvas needs memfd_create, which this kernel lacks\n",
                    id.c_str());
        if (e == SvcManifestError::ProtoOld || e == SvcManifestError::ProtoNew)
            why = "proto";
        else if (e == SvcManifestError::BandLow || e == SvcManifestError::BandHigh)
            why = "band";
        else if (e != SvcManifestError::None)
            why = svc_manifest_error_name(e);
    }
    if (!why && out.manifest.dev && !d_.test_image)
        why = "dev";
    if (why) {
        ::close(dfd);
        return fail(why);
    }
    std::string exe = "funeos-" + id;
    int fd = openat(dfd, exe.c_str(), kFileFlags);
    int err = errno;
    ::close(dfd);
    if (fd < 0)
        return fail(err == ENOENT ? "missing" : "file");
    why = file_why(fd, d_.owner, 0755, st);
    if (!why && !svc_elf_static(fd, (uint64_t)st.st_size))
        why = "elf";
    if (why) {
        ::close(fd);
        return fail(why);
    }
    if (out_fd)
        *out_fd = fd;
    else
        ::close(fd);
    return true;
}

bool SvcBuiltin::open(const std::string& id, SvcVerified& out, std::string& why)
{
    out = SvcVerified();
    SvcListed l;
    if (!check(id, &out.fd, l)) {
        why = l.why;
        return false;
    }
    out.manifest = std::move(l.manifest);
    return true;
}

std::vector<SvcListed> SvcBuiltin::list()
{
    std::vector<std::string> ids;
    auto scan = [&](const std::string& path, mode_t deny, bool writable) {
        int r = root(path, deny, writable);
        DIR* d = r < 0 ? nullptr : fdopendir(r);
        if (!d) {
            if (r >= 0)
                ::close(r);
            return;
        }
        while (dirent* e = readdir(d))
            if (svc_id_ok(e->d_name))
                ids.push_back(e->d_name);
        closedir(d);
    };
    scan(d_.image, 022, false);
    if (d_.test_image)
        scan(d_.dev, 077, true);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::vector<SvcListed> out;
    for (const std::string& id : ids) {
        SvcListed l;
        check(id, nullptr, l);
        out.push_back(std::move(l));
    }
    return out;
}

void SvcBuiltin::clean()
{
    int d = root(d_.data, 022, true);
    if (d < 0)
        return;
    bool gone = false;
    for (const char* n : kRetired) {
        struct stat st;
        if (fstatat(d, n, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            svc_remove_tree(d, n);
            gone = true;
        }
    }
    if (gone)
        fsync(d);
    ::close(d);
}

}
