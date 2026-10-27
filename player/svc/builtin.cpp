#include "builtin.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr int kTreeDepth = 16;
constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr int kFileFlags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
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

bool remove_at(int at, const char* name, int depth)
{
    struct stat st;
    if (fstatat(at, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return unlinkat(at, name, 0) == 0 || errno == ENOENT;
    if (depth >= kTreeDepth)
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
        ok = remove_at(dirfd(dp), n.c_str(), depth + 1) && ok;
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

bool svc_remove_tree(int at, const char* name) { return remove_at(at, name, 0); }

int SvcBuiltin::root(const std::string& path, mode_t deny) const
{
    if (path.empty())
        return -1;
    int fd = ::open(path.c_str(), kDirFlags);
    if (fd >= 0 && !dir_ok(fd, d_.owner, deny)) {
        ::close(fd);
        errno = EPERM;
        return -1;
    }
    return fd;
}

bool SvcBuiltin::check(const std::string& id, int* out_fd, SvcListed& out) const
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
    if (d_.test_image && !d_.dev.empty()) {
        int r = root(d_.dev, 077);
        if (r >= 0) {
            dfd = openat(r, id.c_str(), kDirFlags);
            int err = errno;
            ::close(r);
            if (dfd < 0 && err != ENOENT)
                return fail("file");
            out.dev = dfd >= 0;
            deny = 077;
        }
    }
    if (dfd < 0) {
        deny = 022;
        int r = root(d_.image, deny);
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
        why = e == SvcManifestError::Proto  ? "proto"
              : e == SvcManifestError::Board ? "board"
              : e == SvcManifestError::Band  ? "band"
                                             : nullptr;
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
    auto scan = [&](const std::string& path, mode_t deny) {
        int r = root(path, deny);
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
    scan(d_.image, 022);
    if (d_.test_image)
        scan(d_.dev, 077);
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
    int d = root(d_.data, 022);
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
