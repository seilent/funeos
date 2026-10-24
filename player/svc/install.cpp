#include "install.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace fd {

namespace {

constexpr const char* kCurrent = "current";
constexpr const char* kCurrentTmp = "current.tmp";
constexpr size_t kNameMax = 24;

bool name_ok(const std::string& s)
{
    size_t dash = s.find('-');
    if (dash == std::string::npos || dash == 0 || dash > 10 || s.size() != dash + 9 || s[0] == '0')
        return false;
    for (size_t i = 0; i < dash; i++)
        if (s[i] < '0' || s[i] > '9')
            return false;
    for (size_t i = dash + 1; i < s.size(); i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return false;
    return true;
}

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

bool write_all(int fd, const void* src, size_t n)
{
    const uint8_t* p = (const uint8_t*)src;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

bool dir_safe(int dfd, uid_t owner)
{
    struct stat st;
    return fstat(dfd, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == owner && (st.st_mode & 022) == 0;
}

int sub_dir(int at, const char* name, uid_t owner, bool make)
{
    if (make && mkdirat(at, name, 0711) != 0 && errno != EEXIST)
        return -1;
    int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (make)
        fchmod(fd, 0711);
    if (!dir_safe(fd, owner)) {
        close(fd);
        return -1;
    }
    return fd;
}

bool put_file(int dfd, const std::string& name, const void* p, size_t n)
{
    std::string part = name + ".part";
    unlinkat(dfd, part.c_str(), 0);
    int fd = openat(dfd, part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    bool ok = fchmod(fd, 0600) == 0 && write_all(fd, p, n) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (!ok || renameat(dfd, part.c_str(), dfd, name.c_str()) != 0) {
        unlinkat(dfd, part.c_str(), 0);
        return false;
    }
    return true;
}

bool read_small(int dfd, const char* name, uid_t owner, mode_t mode, size_t cap, std::string& out,
                bool* missing = nullptr)
{
    out.clear();
    int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (missing)
        *missing = fd < 0 && errno == ENOENT;
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == owner && (st.st_mode & 07777) == mode &&
              st.st_nlink == 1 && st.st_size > 0 && (uint64_t)st.st_size <= cap;
    if (ok) {
        out.resize((size_t)st.st_size);
        ok = read_all(fd, &out[0], out.size(), 0);
    }
    close(fd);
    if (!ok)
        out.clear();
    return ok;
}

std::string read_current(int dfd, uid_t owner)
{
    std::string s;
    if (!read_small(dfd, kCurrent, owner, 0600, kNameMax, s) || s.empty() || s.back() != '\n')
        return "";
    s.pop_back();
    return name_ok(s) ? s : "";
}

bool sync_dir(int dfd) { return fsync(dfd) == 0 || errno == EINVAL; }

template <class Ehdr, class Phdr>
bool elf_static(int fd, uint64_t size, uint64_t base, bool swap)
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
    if (size < sizeof eh || !read_all(fd, &eh, sizeof eh, base))
        return false;
    uint16_t type = u16(eh.e_type), num = u16(eh.e_phnum), ent = u16(eh.e_phentsize);
    uint64_t off = (uint64_t)un(eh.e_phoff);
    if ((type != ET_EXEC && type != ET_DYN) || num == 0 || num > 64 || ent != sizeof(Phdr) || off > size ||
        (uint64_t)num * ent > size - off)
        return false;
    bool load = false;
    for (uint16_t i = 0; i < num; i++) {
        Phdr ph;
        if (!read_all(fd, &ph, sizeof ph, base + off + (uint64_t)i * ent))
            return false;
        uint32_t t = u32(ph.p_type);
        if (t == PT_INTERP)
            return false;
        load = load || t == PT_LOAD;
    }
    return load;
}

}

bool svc_elf_static(int fd, uint64_t size, uint64_t base)
{
    unsigned char id[EI_NIDENT];
    if (size < EI_NIDENT || !read_all(fd, id, sizeof id, base) || memcmp(id, ELFMAG, SELFMAG) != 0)
        return false;
    if (id[EI_DATA] != ELFDATA2LSB && id[EI_DATA] != ELFDATA2MSB)
        return false;
    bool swap = (id[EI_DATA] == ELFDATA2MSB) != (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__);
    if (id[EI_CLASS] == ELFCLASS32)
        return elf_static<Elf32_Ehdr, Elf32_Phdr>(fd, size, base, swap);
    if (id[EI_CLASS] == ELFCLASS64)
        return elf_static<Elf64_Ehdr, Elf64_Phdr>(fd, size, base, swap);
    return false;
}

int SvcInstalls::id_dir(const std::string& id, bool make) const
{
    if (!svc_id_ok(id))
        return -1;
    if (make && mkdir(dir_.c_str(), 0711) != 0 && errno != EEXIST)
        return -1;
    int root = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0)
        return -1;
    int bin = dir_safe(root, img_.owner) ? sub_dir(root, "bin", img_.owner, make) : -1;
    close(root);
    if (bin < 0)
        return -1;
    int fd = sub_dir(bin, id.c_str(), img_.owner, make);
    close(bin);
    return fd;
}

SvcSig SvcInstalls::check_pair(int dfd, const std::string& name, int* out_fd, SvcHeader& out)
{
    out = SvcHeader();
    std::string head;
    bool missing = false;
    if (!read_small(dfd, (name + ".sig").c_str(), img_.owner, 0600, kSvcHeaderMax, head, &missing))
        return missing ? SvcSig::Missing : SvcSig::File;
    SvcHeader h;
    SvcSig c = svc_header_check((const uint8_t*)head.data(), head.size(), h);
    if (c != SvcSig::Ok)
        return c;
    if (svc_pair_name(h) != name)
        return SvcSig::File;
    if ((c = svc_fits(h, img_.board, img_.seq, img_.dev)) != SvcSig::Ok)
        return c;
    SvcFloor floor;
    this->floor(floor);
    if ((c = floor.check(h.st.id, h.st.major, h.st.version)) != SvcSig::Ok)
        return c;
    int fd = openat(dfd, (name + ".bin").c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? SvcSig::Missing : SvcSig::File;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != img_.owner || (st.st_mode & 07777) != 0555 ||
        st.st_nlink != 1 || (uint64_t)st.st_size != h.st.binary_len) {
        close(fd);
        return SvcSig::File;
    }
    if (!svc_elf_static(fd, (uint64_t)st.st_size)) {
        close(fd);
        return SvcSig::Elf;
    }
    sig::Sha256 sh;
    std::vector<uint8_t> buf(1 << 16);
    for (uint64_t at = 0; at < h.st.binary_len;) {
        size_t k = (size_t)std::min<uint64_t>(buf.size(), h.st.binary_len - at);
        if (!read_all(fd, buf.data(), k, at)) {
            close(fd);
            return SvcSig::Io;
        }
        sh.add(buf.data(), k);
        at += k;
    }
    uint8_t sum[sig::kShaLen];
    sh.end(sum);
    if (memcmp(sum, h.st.binary_sha, sig::kShaLen) != 0) {
        close(fd);
        return SvcSig::Binary;
    }
    if (out_fd)
        *out_fd = fd;
    else
        close(fd);
    out = std::move(h);
    return SvcSig::Ok;
}

SvcSig SvcInstalls::open(const std::string& id, int& fd, SvcHeader& out)
{
    fd = -1;
    out = SvcHeader();
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return SvcSig::Missing;
    std::string name = read_current(dfd, img_.owner);
    SvcSig c = name.empty() ? SvcSig::Missing : check_pair(dfd, name, &fd, out);
    close(dfd);
    if (c == SvcSig::Ok && out.st.id != id) {
        ::close(fd);
        fd = -1;
        out = SvcHeader();
        return SvcSig::Statement;
    }
    return c;
}

bool SvcInstalls::open(const std::string& id, int& fd, SvcManifest& m, std::string& why)
{
    SvcHeader h;
    SvcSig c = open(id, fd, h);
    if (c != SvcSig::Ok) {
        why = svc_sig_name(c);
        return false;
    }
    m = std::move(h.manifest);
    return true;
}

std::string SvcInstalls::current(const std::string& id) const
{
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return "";
    std::string name = read_current(dfd, img_.owner);
    close(dfd);
    return name;
}

bool SvcInstalls::floor(SvcFloor& f) const
{
    f.minimum_ = minimum_;
    return f.load(dir_ + "/floor.bin", img_.owner);
}

SvcSig SvcInstalls::apply(int staged, const SvcClaim& claim, SvcHeader& out)
{
    out = SvcHeader();
    if ((claim.dev_card && !img_.dev) || (!claim.dev_card && (claim.id.empty() || !claim.version)))
        return SvcSig::Transport;
    struct stat sst;
    if (fstat(staged, &sst) != 0 || !S_ISREG(sst.st_mode))
        return SvcSig::File;
    if (claim.size && (uint64_t)sst.st_size != claim.size)
        return SvcSig::Transport;
    if (claim.has_sha) {
        sig::Sha256 all;
        std::vector<uint8_t> buf(1 << 16);
        for (uint64_t at = 0; at < (uint64_t)sst.st_size;) {
            size_t k = (size_t)std::min<uint64_t>(buf.size(), (uint64_t)sst.st_size - at);
            if (!read_all(staged, buf.data(), k, at))
                return SvcSig::Io;
            all.add(buf.data(), k);
            at += k;
        }
        uint8_t sum[sig::kShaLen];
        all.end(sum);
        if (memcmp(sum, claim.sha, sig::kShaLen) != 0)
            return SvcSig::Transport;
    }
    SvcHeader h;
    SvcSig c = svc_bundle_check(staged, h);
    if (c != SvcSig::Ok)
        return c;
    if (!claim.id.empty() && (claim.id != h.st.id || claim.version != h.st.version))
        return SvcSig::Transport;
    if ((c = svc_fits(h, img_.board, img_.seq, img_.dev)) != SvcSig::Ok)
        return c;
    if (!svc_elf_static(staged, h.st.binary_len, h.bytes.size()))
        return SvcSig::Elf;
    SvcFloor floor;
    this->floor(floor);
    if ((c = floor.check(h.st.id, h.st.major, h.st.version)) != SvcSig::Ok)
        return c;
    int dfd = id_dir(h.st.id, true);
    if (dfd < 0)
        return SvcSig::Io;
    std::string name = svc_pair_name(h), old = read_current(dfd, img_.owner);
    std::string bin = name + ".bin", part = bin + ".part";
    unlinkat(dfd, part.c_str(), 0);
    int wfd = openat(dfd, part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (wfd < 0) {
        close(dfd);
        return SvcSig::Io;
    }
    sig::Sha256 sh;
    std::vector<uint8_t> buf(1 << 16);
    bool ok = true;
    uint64_t base = h.bytes.size();
    for (uint64_t at = 0; ok && at < h.st.binary_len;) {
        size_t k = (size_t)std::min<uint64_t>(buf.size(), h.st.binary_len - at);
        ok = read_all(staged, buf.data(), k, base + at) && write_all(wfd, buf.data(), k);
        sh.add(buf.data(), k);
        at += k;
    }
    uint8_t sum[sig::kShaLen];
    sh.end(sum);
    bool same = ok && memcmp(sum, h.st.binary_sha, sig::kShaLen) == 0;
    ok = same && fchmod(wfd, 0555) == 0 && fsync(wfd) == 0;
    ok = close(wfd) == 0 && ok;
    if (!ok || renameat(dfd, part.c_str(), dfd, bin.c_str()) != 0) {
        unlinkat(dfd, part.c_str(), 0);
        close(dfd);
        return same ? SvcSig::Io : SvcSig::Binary;
    }
    auto fail = [&](SvcSig why) {
        if (name != old) {
            unlinkat(dfd, bin.c_str(), 0);
            unlinkat(dfd, (name + ".sig").c_str(), 0);
        }
        close(dfd);
        return why;
    };
    if (stop(SvcStep::Bin)) {
        close(dfd);
        return SvcSig::Io;
    }
    if (!put_file(dfd, name + ".sig", h.bytes.data(), h.bytes.size()))
        return fail(SvcSig::Io);
    if (stop(SvcStep::Sig)) {
        close(dfd);
        return SvcSig::Io;
    }
    if (!sync_dir(dfd))
        return fail(SvcSig::Io);
    if (stop(SvcStep::Dir)) {
        close(dfd);
        return SvcSig::Io;
    }
    if (!floor.raise(h.st))
        return fail(SvcSig::Io);
    if (stop(SvcStep::Floor)) {
        close(dfd);
        return SvcSig::Io;
    }
    std::string line = name + "\n";
    unlinkat(dfd, kCurrentTmp, 0);
    int cfd = openat(dfd, kCurrentTmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    ok = cfd >= 0 && fchmod(cfd, 0600) == 0 && write_all(cfd, line.data(), line.size()) && fsync(cfd) == 0;
    if (cfd >= 0)
        ok = close(cfd) == 0 && ok;
    if (!ok || renameat(dfd, kCurrentTmp, dfd, kCurrent) != 0 || !sync_dir(dfd)) {
        unlinkat(dfd, kCurrentTmp, 0);
        close(dfd);
        return SvcSig::Io;
    }
    if (stop(SvcStep::Current)) {
        close(dfd);
        return SvcSig::Io;
    }
    if (!old.empty() && old != name) {
        unlinkat(dfd, (old + ".bin").c_str(), 0);
        unlinkat(dfd, (old + ".sig").c_str(), 0);
        sync_dir(dfd);
    }
    stop(SvcStep::Old);
    close(dfd);
    out = std::move(h);
    return SvcSig::Ok;
}

void SvcInstalls::clean()
{
    int root = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0)
        return;
    int bin = dir_safe(root, img_.owner) ? sub_dir(root, "bin", img_.owner, false) : -1;
    close(root);
    if (bin < 0)
        return;
    std::vector<std::string> ids;
    if (DIR* d = fdopendir(dup(bin))) {
        while (dirent* e = readdir(d))
            if (svc_id_ok(e->d_name))
                ids.push_back(e->d_name);
        closedir(d);
    }
    close(bin);
    for (const std::string& id : ids) {
        int dfd = id_dir(id, false);
        if (dfd < 0)
            continue;
        std::vector<std::string> names;
        if (DIR* d = fdopendir(dup(dfd))) {
            while (dirent* e = readdir(d))
                if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
                    names.push_back(e->d_name);
            closedir(d);
        }
        std::string cur = read_current(dfd, img_.owner);
        SvcHeader h;
        SvcSig c = cur.empty() ? SvcSig::Missing : check_pair(dfd, cur, nullptr, h);
        std::string retry;
        if (c == SvcSig::Floor || c == SvcSig::Missing) {
            std::string best;
            uint32_t version = 0;
            SvcStatement promote;
            for (const std::string& n : names) {
                if (n.size() < 5 || n.compare(n.size() - 4, 4, ".sig") != 0)
                    continue;
                std::string pair = n.substr(0, n.size() - 4);
                SvcHeader ph;
                if (name_ok(pair) && pair != cur && check_pair(dfd, pair, nullptr, ph) == SvcSig::Ok &&
                    ph.st.id == id && ph.st.version >= version) {
                    best = pair;
                    version = ph.st.version;
                    promote = ph.st;
                }
            }
            SvcFloor fl;
            if (!best.empty() && floor(fl) && fl.raise(promote)) {
                std::string line = best + "\n";
                if (put_file(dfd, kCurrent, line.data(), line.size()) && sync_dir(dfd))
                    cur = best;
            }
            if (cur != best)
                retry = best;
        }
        for (const std::string& n : names) {
            bool keep = n == kCurrent || (!cur.empty() && (n == cur + ".bin" || n == cur + ".sig")) ||
                        (!retry.empty() && (n == retry + ".bin" || n == retry + ".sig"));
            if (!keep) {
                struct stat st;
                bool dir = fstatat(dfd, n.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
                unlinkat(dfd, n.c_str(), dir ? AT_REMOVEDIR : 0);
            }
        }
        sync_dir(dfd);
        close(dfd);
    }
}

}
