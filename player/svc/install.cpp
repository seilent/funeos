#include "install.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"
#include "proto.h"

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

std::string read_current(int dfd, uid_t owner, bool* missing = nullptr)
{
    std::string s;
    if (!read_small(dfd, kCurrent, owner, 0600, kNameMax, s, missing) || s.empty() || s.back() != '\n')
        return "";
    s.pop_back();
    return name_ok(s) ? s : "";
}

bool sync_dir(int dfd) { return fsync(dfd) == 0 || errno == EINVAL; }

constexpr const char* kTomb = ".rm-";
constexpr const char* kPrev = "prev";
constexpr const char* kOrder = "order";
constexpr const char* kSeq = ".seq";

std::string read_name(int dfd, const char* file, uid_t owner)
{
    std::string s;
    if (!read_small(dfd, file, owner, 0600, kNameMax, s) || s.empty() || s.back() != '\n')
        return "";
    s.pop_back();
    return name_ok(s) ? s : "";
}

std::vector<std::string> entries(int dfd)
{
    std::vector<std::string> v;
    int d2 = fcntl(dfd, F_DUPFD_CLOEXEC, 0);
    if (d2 < 0)
        return v;
    DIR* d = fdopendir(d2);
    if (!d) {
        close(d2);
        return v;
    }
    while (dirent* e = readdir(d))
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            v.push_back(e->d_name);
    closedir(d);
    return v;
}

uint64_t store_bytes(const std::string& dir)
{
    int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0)
        return 0;
    uint64_t n = 0;
    if (DIR* d = fdopendir(dfd)) {
        while (dirent* e = readdir(d)) {
            struct stat st;
            if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode))
                n += (uint64_t)st.st_size;
        }
        closedir(d);
    } else {
        close(dfd);
    }
    return n;
}

const char* stage_name(SvcStage) { return "link.part"; }
const char* stage_claim_name(SvcStage) { return "link.claim"; }

std::string claim_text(const SvcClaim& c)
{
    static const char hex[] = "0123456789abcdef";
    std::string t = c.id + " " + std::to_string(c.version) + " " + std::to_string(c.size) + " ";
    for (uint8_t b : c.sha) {
        t += hex[b >> 4];
        t += hex[b & 15];
    }
    return t + "\n";
}

int stage_dir(const std::string& card_dir, bool make)
{
    std::string svc = card_dir + "/svc", stage = svc + "/.stage";
    for (const std::string* d : {&svc, &stage})
        if (make && mkdir(d->c_str(), 0700) != 0 && errno != EEXIST)
            return -1;
    return ::open(stage.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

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

int SvcInstalls::apps(bool make) const
{
    int root = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0)
        return -1;
    int fd = dir_safe(root, img_.owner) ? sub_dir(root, "apps", img_.owner, make) : -1;
    int e = errno;
    close(root);
    errno = e;
    return fd;
}

int SvcInstalls::id_dir(const std::string& id, bool make) const
{
    if (!svc_id_ok(id))
        return -1;
    int a = apps(make);
    if (a < 0)
        return -1;
    int fd = sub_dir(a, id.c_str(), img_.owner, make);
    int e = errno;
    close(a);
    errno = e;
    return fd;
}

bool SvcInstalls::purge(int at, const std::string& name)
{
    int dfd = openat(at, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0)
        return errno == ENOENT;
    for (const std::string& n : entries(dfd)) {
        svc_remove_tree(dfd, n.c_str());
        if (stop(SvcStep::Purge)) {
            close(dfd);
            return false;
        }
    }
    close(dfd);
    bool ok = unlinkat(at, name.c_str(), AT_REMOVEDIR) == 0 || errno == ENOENT;
    return sync_dir(at) && ok;
}

bool SvcInstalls::floor_load(SvcFloor& f) const
{
    f.minimum_ = minimum_;
    return f.load(dir_ + "/apps/floor.bin", img_.owner);
}

std::map<std::pair<std::string, uint8_t>, uint32_t>
SvcInstalls::floor_versions(const std::vector<std::pair<std::string, uint8_t>>& keys) const
{
    std::map<std::pair<std::string, uint8_t>, uint32_t> out;
    SvcFloor f;
    bool ok = floor_load(f);
    for (const auto& k : keys) {
        uint32_t v = 0;
        if (ok) {
            for (const SvcMinimum& m : minimum_)
                if (m.id == k.first)
                    v = std::max(v, m.version);
            if (const SvcFloorEntry* e = f.find(k.first, k.second))
                v = std::max(v, e->version);
        }
        out[k] = v;
    }
    return out;
}

SvcSig SvcInstalls::floor_check(const std::string& id, uint8_t major, uint32_t version, bool present) const
{
    SvcFloor f;
    if (!floor_load(f) || (present && cleaned_.load() && f.missing()))
        return SvcSig::Io;
    return f.check(id, major, version);
}

bool SvcInstalls::raise(const sig::SvcStatement& st)
{
    SvcFloor f;
    bool ok = floor_load(f) && f.raise(st);
    epoch_++;
    return ok;
}

bool SvcInstalls::set_current(int dfd, const std::string& name)
{
    std::string line = name + "\n";
    unlinkat(dfd, kCurrentTmp, 0);
    int cfd = openat(dfd, kCurrentTmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = cfd >= 0 && fchmod(cfd, 0600) == 0 && write_all(cfd, line.data(), line.size()) && fsync(cfd) == 0;
    if (cfd >= 0)
        ok = close(cfd) == 0 && ok;
    if (!ok || renameat(dfd, kCurrentTmp, dfd, kCurrent) != 0) {
        unlinkat(dfd, kCurrentTmp, 0);
        return false;
    }
    epoch_++;
    if (!sync_dir(dfd))
        fprintf(stderr, "funeos: svc: %s fsync after the current swap failed\n", name.c_str());
    return true;
}

uint32_t SvcInstalls::next_order()
{
    int a = apps(true);
    if (a < 0)
        return 0;
    std::string s;
    uint32_t n = 0;
    if (read_small(a, kSeq, img_.owner, 0600, 16, s))
        n = (uint32_t)strtoul(s.c_str(), nullptr, 10);
    n++;
    std::string line = std::to_string(n) + "\n";
    bool ok = put_file(a, kSeq, line.data(), line.size()) && sync_dir(a);
    close(a);
    return ok ? n : 0;
}

uint32_t SvcInstalls::order(const std::string& id) const
{
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return 0;
    std::string s;
    uint32_t n = read_small(dfd, kOrder, img_.owner, 0600, 16, s) ? (uint32_t)strtoul(s.c_str(), nullptr, 10) : 0;
    close(dfd);
    return n;
}

bool SvcInstalls::unset(const std::string& id) const
{
    std::lock_guard<std::mutex> g(unset_mu_);
    return unset_.count(id) != 0;
}

std::string SvcInstalls::current(const std::string& id, bool* bad) const
{
    if (bad)
        *bad = false;
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return "";
    bool none = false;
    std::string name = read_current(dfd, img_.owner, &none);
    close(dfd);
    if (bad)
        *bad = name.empty() && (!none || unset(id));
    return name;
}

std::string SvcInstalls::previous(const std::string& id) const
{
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return "";
    std::string name = read_name(dfd, kPrev, img_.owner);
    close(dfd);
    return name;
}

bool SvcInstalls::icon(const std::string& id, std::string& png) const
{
    png.clear();
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return false;
    std::string name = read_current(dfd, img_.owner);
    bool ok = !name.empty() && read_small(dfd, (name + ".icon").c_str(), img_.owner, 0600, kSvcIconsMax, png);
    close(dfd);
    return ok;
}

SvcSig SvcInstalls::check_pair(int dfd, const std::string& name, int* out_fd, SvcHeader& out,
                               const std::function<bool()>* cancel, bool floor)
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
    if (floor && (c = floor_check(h.st.app, h.st.major, h.st.version, true)) != SvcSig::Ok)
        return c;
    bool canvas = h.st.kind == svcproto::val::KIND::canvas;
    int fd = openat(dfd, (name + svc_pair_ext(h)).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? SvcSig::Missing : SvcSig::File;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != img_.owner ||
        (st.st_mode & 07777) != (canvas ? 0444 : 0555) || st.st_nlink != 1 ||
        (uint64_t)st.st_size != h.st.payload_len) {
        close(fd);
        return SvcSig::File;
    }
    if (!canvas && !svc_elf_static(fd, (uint64_t)st.st_size)) {
        close(fd);
        return SvcSig::Elf;
    }
    sig::Sha256 sh;
    std::vector<uint8_t> buf(canvas ? h.st.payload_len : 1 << 16);
    for (uint64_t at = 0; at < h.st.payload_len;) {
        size_t k = (size_t)std::min<uint64_t>(buf.size(), h.st.payload_len - at);
        uint8_t* dst = canvas ? buf.data() + at : buf.data();
        if ((cancel && *cancel && (*cancel)()) || !read_all(fd, dst, k, at)) {
            close(fd);
            return SvcSig::Io;
        }
        sh.add(dst, k);
        at += k;
    }
    uint8_t sum[sig::kShaLen];
    sh.end(sum);
    if (memcmp(sum, h.st.payload_sha, sig::kShaLen) != 0) {
        close(fd);
        return SvcSig::Binary;
    }
    if (canvas && !svc_archive_ok(buf.data(), h.st.payload_len)) {
        close(fd);
        return SvcSig::Archive;
    }
    if (out_fd)
        *out_fd = fd;
    else
        close(fd);
    out = std::move(h);
    return SvcSig::Ok;
}

SvcSig SvcInstalls::peek(int src, SvcHeader& out, SvcManifestError* why)
{
    out = SvcHeader();
    struct stat sst;
    if (fstat(src, &sst) != 0 || !S_ISREG(sst.st_mode) || (uint64_t)sst.st_size > kSvcBundleMax)
        return SvcSig::File;
    SvcHeader h;
    std::vector<uint8_t> raw;
    SvcSig c = head(src, (uint64_t)sst.st_size, h, raw);
    if (c != SvcSig::Ok)
        return c;
    out = h;
    if ((c = svc_fits(h, img_.board, img_.seq, img_.dev, why)) != SvcSig::Ok)
        return c;
    if ((c = floor_check(h.st.app, h.st.major, h.st.version, false)) != SvcSig::Ok)
        return c;
    if (image_version_ && h.st.version < image_version_(h.st.app))
        return SvcSig::Floor;
    return SvcSig::Ok;
}

SvcSig SvcInstalls::header(const std::string& id, SvcHeader& out, SvcManifestError* why)
{
    out = SvcHeader();
    if (unset(id))
        return SvcSig::Io;
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return SvcSig::Missing;
    bool none = false, missing = false;
    std::string name = read_current(dfd, img_.owner, &none), head;
    bool ok = !name.empty() &&
              read_small(dfd, (name + ".sig").c_str(), img_.owner, 0600, kSvcHeaderMax, head, &missing);
    close(dfd);
    if (!ok)
        return (name.empty() ? none : missing) ? SvcSig::Missing : SvcSig::File;
    SvcSig c = svc_header_check((const uint8_t*)head.data(), head.size(), out);
    if (c != SvcSig::Ok)
        return c;
    if (out.st.app != id || svc_pair_name(out) != name)
        return SvcSig::Statement;
    if ((c = svc_fits(out, img_.board, img_.seq, img_.dev, why)) != SvcSig::Ok)
        return c;
    return floor_check(out.st.app, out.st.major, out.st.version, true);
}

SvcSig SvcInstalls::open(const std::string& id, int& fd, SvcHeader& out)
{
    fd = -1;
    out = SvcHeader();
    if (unset(id))
        return SvcSig::Io;
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return SvcSig::Missing;
    bool none = false;
    std::string name = read_current(dfd, img_.owner, &none);
    SvcSig c = name.empty() ? (none ? SvcSig::Missing : SvcSig::File) : check_pair(dfd, name, &fd, out);
    close(dfd);
    if (c == SvcSig::Ok && out.st.app != id) {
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

SvcSig SvcInstalls::head(int src, uint64_t size, SvcHeader& h, std::vector<uint8_t>& raw) const
{
    raw.assign((size_t)std::min<uint64_t>(size, kSvcHeaderMax), 0);
    if (!read_all(src, raw.data(), raw.size(), 0))
        return SvcSig::Io;
    sig::SvcStatement st;
    size_t used = 0;
    if (!sig::parse_svc(raw.data(), raw.size(), st, used))
        return SvcSig::Layout;
    uint64_t hlen = used + (uint64_t)st.manifest_len;
    if (hlen > raw.size() || size != hlen + st.icons_len + st.payload_len)
        return SvcSig::Layout;
    raw.resize((size_t)hlen);
    return svc_header_check(raw.data(), raw.size(), h);
}

SvcSig SvcInstalls::check(int src, const SvcClaim& claim, SvcHeader& out, SvcRoom* room, SvcManifestError* why)
{
    out = SvcHeader();
    if ((claim.dev_card && !img_.dev) || (!claim.dev_card && (claim.id.empty() || !claim.version)))
        return SvcSig::Transport;
    struct stat sst;
    if (fstat(src, &sst) != 0 || !S_ISREG(sst.st_mode))
        return SvcSig::File;
    uint64_t size = (uint64_t)sst.st_size;
    if ((claim.size && size != claim.size) || size > kSvcBundleMax)
        return SvcSig::Transport;
    SvcHeader h;
    std::vector<uint8_t> raw;
    SvcSig c = head(src, size, h, raw);
    if (c != SvcSig::Ok)
        return c;
    if (!claim.id.empty() && (claim.id != h.st.app || claim.version != h.st.version))
        return SvcSig::Transport;
    if ((c = svc_fits(h, img_.board, img_.seq, img_.dev, why)) != SvcSig::Ok)
        return c;
    if ((c = floor_check(h.st.app, h.st.major, h.st.version, false)) != SvcSig::Ok)
        return c;
    if (image_version_ && h.st.version < image_version_(h.st.app))
        return SvcSig::Floor;
    std::string cur = current(h.st.app);
    if (!cur.empty() && h.st.version < (uint32_t)strtoul(cur.c_str(), nullptr, 10))
        return SvcSig::Floor;
    if (room) {
        uint64_t cap = (uint64_t)h.manifest.store_kb * 1024, used = store_bytes(dir_ + "/" + h.st.app + ".store");
        room->need = size + (cap > used ? cap - used : 0);
        if (room->free < room->floor || room->free - room->floor < room->need)
            return SvcSig::Room;
    }
    out = std::move(h);
    return SvcSig::Ok;
}

SvcSig SvcInstalls::apply(int src, const SvcClaim& claim, SvcHeader& out, SvcRoom* room, bool hold,
                          SvcManifestError* why, const SvcProgress& progress)
{
    std::lock_guard<std::recursive_mutex> lock(mu_);
    epoch_++;
    SvcHeader h;
    SvcSig c = check(src, claim, h, room, why);
    if (c != SvcSig::Ok)
        return c;
    out = SvcHeader();
    uint64_t hlen = h.bytes.size(), size = h.size();
    std::vector<uint8_t> icons(h.st.icons_len);
    if (!icons.empty() && !read_all(src, icons.data(), icons.size(), hlen))
        return SvcSig::Io;
    uint8_t sum[sig::kShaLen];
    sig::sha256(icons.data(), icons.size(), sum);
    if (memcmp(sum, h.st.icons_sha, sig::kShaLen) != 0 || !svc_icons_ok(h.manifest, icons.data(), icons.size()))
        return SvcSig::Icons;
    bool canvas = h.st.kind == svcproto::val::KIND::canvas;
    int dfd = id_dir(h.st.app, true);
    if (dfd < 0)
        return SvcSig::Io;
    bool none = false;
    std::string name = svc_pair_name(h), old = read_current(dfd, img_.owner, &none);
    std::string pay = name + svc_pair_ext(h), part = pay + ".part";
    unlinkat(dfd, part.c_str(), 0);
    int wfd = openat(dfd, part.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (wfd < 0) {
        close(dfd);
        return SvcSig::Io;
    }
    sig::Sha256 sh, all;
    all.add(h.bytes.data(), hlen);
    all.add(icons.data(), icons.size());
    std::vector<uint8_t> buf(canvas ? h.st.payload_len : 1 << 16);
    bool ok = true;
    uint64_t base = hlen + h.st.icons_len;
    for (uint64_t at = 0; ok && at < h.st.payload_len;) {
        size_t k = (size_t)std::min<uint64_t>(canvas ? h.st.payload_len - at : buf.size(), h.st.payload_len - at);
        uint8_t* dst = canvas ? buf.data() + at : buf.data();
        ok = read_all(src, dst, k, base + at) && write_all(wfd, dst, k);
        sh.add(dst, k);
        all.add(dst, k);
        at += k;
        if (progress)
            progress(base + at, size);
    }
    uint8_t extra = 0;
    ok = ok && pread(src, &extra, 1, (off_t)size) == 0;
    uint8_t whole[sig::kShaLen];
    sh.end(sum);
    all.end(whole);
    SvcSig bad = SvcSig::Ok;
    if (!ok)
        bad = SvcSig::Io;
    else if (memcmp(sum, h.st.payload_sha, sig::kShaLen) != 0)
        bad = SvcSig::Binary;
    else if (claim.has_sha && memcmp(whole, claim.sha, sig::kShaLen) != 0)
        bad = SvcSig::Transport;
    else if (!canvas && !svc_elf_static(wfd, h.st.payload_len))
        bad = SvcSig::Elf;
    else if (canvas && !svc_archive_ok(buf.data(), h.st.payload_len))
        bad = SvcSig::Archive;
    else if (fchmod(wfd, canvas ? 0444 : 0555) != 0 || fsync(wfd) != 0)
        bad = SvcSig::Io;
    if (close(wfd) != 0 && bad == SvcSig::Ok)
        bad = SvcSig::Io;
    if (bad == SvcSig::Ok && renameat(dfd, part.c_str(), dfd, pay.c_str()) != 0)
        bad = SvcSig::Io;
    if (bad != SvcSig::Ok) {
        unlinkat(dfd, part.c_str(), 0);
        close(dfd);
        return bad;
    }
    auto fail = [&](SvcSig w) {
        if (name != old)
            for (const char* e : {".bin", ".lua", ".sig", ".icon"})
                unlinkat(dfd, (name + e).c_str(), 0);
        close(dfd);
        return w;
    };
    auto cut = [&](SvcStep s) {
        if (!stop(s))
            return false;
        close(dfd);
        return true;
    };
    if (cut(SvcStep::Payload))
        return SvcSig::Io;
    if (!put_file(dfd, name + ".sig", h.bytes.data(), h.bytes.size()))
        return fail(SvcSig::Io);
    if (cut(SvcStep::Sig))
        return SvcSig::Io;
    unlinkat(dfd, (name + ".icon").c_str(), 0);
    size_t at = 0;
    for (const SvcIcon& i : h.manifest.icons) {
        if (i.board == img_.board && !put_file(dfd, name + ".icon", icons.data() + at, i.bytes))
            return fail(SvcSig::Io);
        at += i.bytes;
    }
    if (cut(SvcStep::Icon))
        return SvcSig::Io;
    std::string seq;
    if (!read_small(dfd, kOrder, img_.owner, 0600, 16, seq)) {
        uint32_t n = next_order();
        std::string line = std::to_string(n) + "\n";
        if (!n || !put_file(dfd, kOrder, line.data(), line.size()))
            return fail(SvcSig::Io);
    }
    if (!sync_dir(dfd))
        return fail(SvcSig::Io);
    if (cut(SvcStep::Order))
        return SvcSig::Io;
    bool keep = hold && !old.empty() && old != name;
    if (keep) {
        std::string line = old + "\n";
        if (!put_file(dfd, kPrev, line.data(), line.size()) || !sync_dir(dfd))
            return fail(SvcSig::Io);
        if (cut(SvcStep::Prev))
            return SvcSig::Io;
    }
    std::string was = keep ? std::string() : read_name(dfd, kPrev, img_.owner);
    if (!set_current(dfd, name))
        return fail(SvcSig::Io);
    {
        std::lock_guard<std::mutex> g(unset_mu_);
        unset_.erase(h.st.app);
    }
    if (!keep)
        unlinkat(dfd, kPrev, 0);
    if (cut(SvcStep::Current))
        return SvcSig::Io;
    if (!keep && !raise(h.st)) {
        std::string line = was + "\n";
        bool back = !old.empty() ? set_current(dfd, old) : none && unlinkat(dfd, kCurrent, 0) == 0 && sync_dir(dfd);
        bool held = !back || was.empty() || (put_file(dfd, kPrev, line.data(), line.size()) && sync_dir(dfd));
        fprintf(stderr, "funeos: svc: %s floor not raised, the install %s\n", h.st.app.c_str(),
                !back ? "kept, current not put back" : held ? "undone" : "undone, prev not put back");
        if (back)
            return fail(SvcSig::Io);
        close(dfd);
        return SvcSig::Io;
    }
    if (cut(SvcStep::Floor))
        return SvcSig::Io;
    if (!keep && !old.empty() && old != name) {
        for (const char* e : {".bin", ".lua", ".sig", ".icon"})
            unlinkat(dfd, (old + e).c_str(), 0);
        sync_dir(dfd);
    }
    stop(SvcStep::Old);
    close(dfd);
    out = std::move(h);
    return SvcSig::Ok;
}

bool SvcInstalls::release(const std::string& id)
{
    std::lock_guard<std::recursive_mutex> lock(mu_);
    epoch_++;
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return false;
    std::string cur = read_current(dfd, img_.owner), prev = read_name(dfd, kPrev, img_.owner);
    SvcHeader h;
    if (cur.empty() || check_pair(dfd, cur, nullptr, h, nullptr, false) != SvcSig::Ok) {
        close(dfd);
        return false;
    }
    if (!raise(h.st) || (!prev.empty() && (unlinkat(dfd, kPrev, 0) != 0 || !sync_dir(dfd)))) {
        close(dfd);
        return false;
    }
    if (!prev.empty() && prev != cur) {
        for (const char* e : {".bin", ".lua", ".sig", ".icon"})
            unlinkat(dfd, (prev + e).c_str(), 0);
        sync_dir(dfd);
    }
    close(dfd);
    return true;
}

bool SvcInstalls::previous_ok(const std::string& id)
{
    std::lock_guard<std::recursive_mutex> lock(mu_);
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return false;
    std::string cur = read_current(dfd, img_.owner), prev = read_name(dfd, kPrev, img_.owner);
    SvcHeader h;
    bool ok = !prev.empty() && prev != cur && check_pair(dfd, prev, nullptr, h) == SvcSig::Ok;
    close(dfd);
    return ok;
}

bool SvcInstalls::promote_previous(const std::string& id)
{
    std::lock_guard<std::recursive_mutex> lock(mu_);
    epoch_++;
    int dfd = id_dir(id, false);
    if (dfd < 0)
        return false;
    std::string cur = read_current(dfd, img_.owner), prev = read_name(dfd, kPrev, img_.owner);
    SvcHeader ph;
    if (prev.empty() || prev == cur || check_pair(dfd, prev, nullptr, ph) != SvcSig::Ok) {
        close(dfd);
        return false;
    }
    std::string tomb = std::string(kTomb) + cur + ".sig";
    if (!cur.empty() && renameat(dfd, (cur + ".sig").c_str(), dfd, tomb.c_str()) != 0 && errno != ENOENT) {
        close(dfd);
        return false;
    }
    sync_dir(dfd);
    bool ok = set_current(dfd, prev);
    if (ok) {
        for (const char* e : {".bin", ".lua", ".icon"})
            unlinkat(dfd, (cur + e).c_str(), 0);
        unlinkat(dfd, tomb.c_str(), 0);
        unlinkat(dfd, kPrev, 0);
        sync_dir(dfd);
    }
    close(dfd);
    return ok;
}

SvcSig SvcInstalls::remove(const std::string& id)
{
    std::lock_guard<std::recursive_mutex> lock(mu_);
    epoch_++;
    if (!svc_id_ok(id))
        return SvcSig::Transport;
    {
        std::lock_guard<std::mutex> g(unset_mu_);
        unset_.erase(id);
    }
    int a = apps(false);
    if (a < 0)
        return errno == ENOENT ? SvcSig::Missing : SvcSig::Io;
    std::string tomb = kTomb + id;
    if (!purge(a, tomb)) {
        close(a);
        return SvcSig::Io;
    }
    if (renameat(a, id.c_str(), a, tomb.c_str()) != 0) {
        int e = errno;
        close(a);
        return e == ENOENT ? SvcSig::Missing : SvcSig::Io;
    }
    bool ok = sync_dir(a);
    epoch_++;
    if (!ok || stop(SvcStep::Tomb)) {
        close(a);
        return SvcSig::Io;
    }
    ok = purge(a, tomb);
    close(a);
    return ok ? SvcSig::Ok : SvcSig::Io;
}

std::vector<std::string> SvcInstalls::installed() const
{
    std::vector<std::string> v;
    int a = apps(false);
    if (a < 0)
        return v;
    for (const std::string& n : entries(a)) {
        bool bad = false;
        if (svc_id_ok(n) && (!current(n, &bad).empty() || bad))
            v.push_back(n);
    }
    close(a);
    std::sort(v.begin(), v.end());
    return v;
}

void SvcInstalls::clean(const std::function<bool()>& cancel)
{
    std::lock_guard<std::recursive_mutex> lock(mu_);
    auto cut = [&] { return cancel && cancel(); };
    int a = apps(false);
    if (a < 0) {
        cleaned_ = true;
        return;
    }
    std::vector<std::string> ids;
    size_t tl = strlen(kTomb);
    for (const std::string& n : entries(a)) {
        if (n.compare(0, tl, kTomb) == 0 && svc_id_ok(n.substr(tl)))
            purge(a, n);
        else if (svc_id_ok(n))
            ids.push_back(n);
        else if (n != kSeq && n != "floor.bin")
            unlinkat(a, n.c_str(), 0);
    }
    SvcFloor f;
    if (!floor_load(f)) {
        fprintf(stderr, "funeos: svc: %s/apps/floor.bin not read, %s refused\n", dir_.c_str(),
                ids.empty() ? "installs" : "installs and the installed apps");
        ids.clear();
    }
    for (const std::string& id : ids) {
        if (cut())
            break;
        int dfd = id_dir(id, false);
        if (dfd < 0)
            continue;
        std::vector<std::string> names = entries(dfd);
        bool none = false;
        std::string cur = read_current(dfd, img_.owner, &none), prev = read_name(dfd, kPrev, img_.owner);
        if (cur.empty() && !none) {
            fprintf(stderr, "funeos: svc: %s current not read, the app refused\n", id.c_str());
            close(dfd);
            continue;
        }
        if (!prev.empty() && prev == cur) {
            unlinkat(dfd, kPrev, 0);
            sync_dir(dfd);
            prev.clear();
        }
        SvcHeader h;
        auto fits = [&](const std::string& pair, SvcHeader& ph) {
            SvcSig c = check_pair(dfd, pair, nullptr, ph, &cancel, false);
            return c != SvcSig::Ok ? c : floor_check(ph.st.app, ph.st.major, ph.st.version, false);
        };
        SvcSig c = cur.empty() ? SvcSig::Missing : fits(cur, h);
        if (cut()) {
            close(dfd);
            break;
        }
        SvcHeader held;
        bool bare = c == SvcSig::Ok && !prev.empty() && f.missing();
        if (bare && fits(prev, held) != SvcSig::Ok) {
            fprintf(stderr, "funeos: svc: %s previous pair does not check, its window dropped\n", id.c_str());
            unlinkat(dfd, kPrev, 0);
            sync_dir(dfd);
            prev.clear();
        }
        if (c == SvcSig::Ok && prev.empty() && !raise(h.st))
            fprintf(stderr, "funeos: svc: %s floor not raised\n", id.c_str());
        else if (bare && !prev.empty() && !raise(held.st))
            fprintf(stderr, "funeos: svc: %s floor not raised for its previous pair\n", id.c_str());
        std::string retry, best;
        if (cur.empty()) {
            uint32_t version = 0;
            for (const std::string& n : names) {
                if (n.size() < 5 || n.compare(n.size() - 4, 4, ".sig") != 0)
                    continue;
                std::string pair = n.substr(0, n.size() - 4);
                SvcHeader ph;
                if (name_ok(pair) && fits(pair, ph) == SvcSig::Ok && ph.st.app == id && ph.st.version >= version) {
                    best = pair;
                    version = ph.st.version;
                    h = std::move(ph);
                }
            }
            if (cut()) {
                close(dfd);
                break;
            }
            if (!best.empty() && set_current(dfd, best)) {
                cur = best;
                prev.clear();
                if (!raise(h.st))
                    fprintf(stderr, "funeos: svc: %s floor not raised\n", id.c_str());
            } else if (!best.empty()) {
                retry = best;
                fprintf(stderr, "funeos: svc: %s current not set, the app refused until the next start\n", id.c_str());
                std::lock_guard<std::mutex> g(unset_mu_);
                unset_.insert(id);
            }
        }
        bool cur_ok = !cur.empty();
        size_t kept = 0;
        auto of = [](const std::string& n, const std::string& pair) {
            if (pair.empty())
                return false;
            for (const char* e : {".bin", ".lua", ".sig", ".icon"})
                if (n == pair + e)
                    return true;
            return false;
        };
        for (const std::string& n : names) {
            bool keep = (cur_ok && (n == kCurrent || n == kOrder || of(n, cur))) || of(n, retry) ||
                        (cur_ok && !prev.empty() && (n == kPrev || of(n, prev)));
            kept += keep;
            if (!keep) {
                struct stat st;
                bool dir = fstatat(dfd, n.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode);
                if (dir)
                    svc_remove_tree(dfd, n.c_str());
                else
                    unlinkat(dfd, n.c_str(), 0);
            }
        }
        sync_dir(dfd);
        close(dfd);
        if (!kept && unlinkat(a, id.c_str(), AT_REMOVEDIR) == 0)
            sync_dir(a);
    }
    close(a);
    cleaned_ = true;
}

const char* svc_stage_error_name(SvcStageErr e)
{
    switch (e) {
    case SvcStageErr::Ok:
        return "staged";
    case SvcStageErr::NoCard:
        return "no card";
    case SvcStageErr::Size:
        return "size";
    case SvcStageErr::CardFull:
        return "card full";
    case SvcStageErr::Claim:
        return "claim";
    case SvcStageErr::Offset:
        return "offset";
    case SvcStageErr::Io:
        return "io";
    case SvcStageErr::Busy:
        return "busy";
    case SvcStageErr::Queue:
        return "queue";
    case SvcStageErr::Off:
        return kSvcAppsOff;
    }
    return "io";
}

std::string SvcStager::path(const std::string& card_dir, SvcStage s)
{
    return card_dir + "/svc/.stage/" + stage_name(s);
}

void SvcStager::drop(const std::string& card_dir, SvcStage s)
{
    if (card_dir.empty())
        return;
    int dfd = stage_dir(card_dir, false);
    if (dfd < 0)
        return;
    unlinkat(dfd, stage_name(s), 0);
    unlinkat(dfd, stage_claim_name(s), 0);
    sync_dir(dfd);
    ::close(dfd);
}

SvcStageErr SvcStager::begin(const std::string& card_dir, SvcStage s, const SvcClaim& c, uint64_t card_free,
                             uint64_t card_floor, uint64_t& have)
{
    close();
    have = 0;
    if (card_dir.empty())
        return SvcStageErr::NoCard;
    if (!svc_id_ok(c.id) || !c.version || !c.size || !c.has_sha || c.dev_card)
        return SvcStageErr::Claim;
    if (c.size > kSvcBundleMax)
        return SvcStageErr::Size;
    int dfd = stage_dir(card_dir, true);
    if (dfd < 0)
        return SvcStageErr::Io;
    std::string want = claim_text(c), got;
    int cfd = openat(dfd, stage_claim_name(s), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (cfd >= 0) {
        char buf[128];
        ssize_t n = pread(cfd, buf, sizeof buf, 0);
        if (n > 0)
            got.assign(buf, (size_t)n);
        ::close(cfd);
    }
    int fd = openat(dfd, stage_name(s), O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0)
            ::close(fd);
        ::close(dfd);
        return SvcStageErr::Io;
    }
    uint64_t at = (uint64_t)st.st_size;
    if (got != want || at > c.size) {
        unlinkat(dfd, stage_claim_name(s), 0);
        bool ok = ftruncate(fd, 0) == 0 && fsync(fd) == 0;
        cfd = ok ? openat(dfd, stage_claim_name(s), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
        ok = cfd >= 0 && write_all(cfd, want.data(), want.size()) && fsync(cfd) == 0;
        if (cfd >= 0)
            ok = ::close(cfd) == 0 && ok;
        if (!ok || !sync_dir(dfd)) {
            ::close(fd);
            ::close(dfd);
            return SvcStageErr::Io;
        }
        at = 0;
    }
    uint64_t need = c.size - at;
    if (card_free < card_floor || card_free - card_floor < need) {
        ::close(fd);
        ::close(dfd);
        return SvcStageErr::CardFull;
    }
    fd_ = fd;
    dir_ = dfd;
    have_ = have = at;
    claim_ = c;
    return SvcStageErr::Ok;
}

SvcStageErr SvcStager::write(uint64_t off, const uint8_t* p, size_t n)
{
    if (fd_ < 0)
        return SvcStageErr::Io;
    if (off > have_ || n > claim_.size || off > claim_.size - n)
        return SvcStageErr::Offset;
    size_t done = 0;
    while (done < n) {
        ssize_t w = pwrite_at(fd_, p + done, n - done, (off_t)(off + done));
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return SvcStageErr::Io;
        done += (size_t)w;
    }
    have_ = std::max(have_, off + n);
    return SvcStageErr::Ok;
}

SvcStageErr SvcStager::end()
{
    if (fd_ < 0)
        return SvcStageErr::Io;
    if (have_ != claim_.size)
        return SvcStageErr::Offset;
    bool ok = fsync(fd_) == 0;
    ok = ::close(fd_) == 0 && ok;
    fd_ = -1;
    ok = sync_dir(dir_) && ok;
    close();
    return ok ? SvcStageErr::Ok : SvcStageErr::Io;
}

void SvcStager::close()
{
    if (fd_ >= 0)
        ::close(fd_);
    if (dir_ >= 0)
        ::close(dir_);
    fd_ = dir_ = -1;
}

}

namespace fd {

namespace {

std::string listed_why(SvcSig c, SvcManifestError e)
{
    switch (c) {
    case SvcSig::Proto:
        return "proto";
    case SvcSig::Band:
        return "band";
    case SvcSig::Fit:
        return svc_manifest_error_name(e);
    default:
        return svc_sig_name(c);
    }
}

}

void SvcAppVerifier::clean()
{
    b_.clean();
    i_.clean();
}

std::vector<SvcListed> SvcAppVerifier::list()
{
    std::vector<SvcListed> out = b_.list();
    std::string dw = b_.dev_why();
    for (const std::string& id : i_.installed()) {
        SvcHeader h;
        SvcManifestError e = SvcManifestError::None;
        SvcSig c = i_.header(id, h, &e);
        auto it = std::find_if(out.begin(), out.end(), [&](const SvcListed& l) { return l.id == id; });
        if (it != out.end() && (it->dev || (it->why.empty() && c == SvcSig::Ok &&
                                            it->manifest.version > h.manifest.version)))
            continue;
        SvcListed l;
        l.id = id;
        l.fit = e;
        if (c != SvcSig::Ok)
            l.why = listed_why(c, e);
        if (!dw.empty()) {
            l.why = dw;
            l.dev = true;
        }
        l.manifest = std::move(h.manifest);
        if (it != out.end())
            *it = std::move(l);
        else
            out.push_back(std::move(l));
    }
    std::sort(out.begin(), out.end(), [](const SvcListed& a, const SvcListed& b) { return a.id < b.id; });
    return out;
}

bool SvcAppVerifier::open(const std::string& id, SvcVerified& out, std::string& why)
{
    out = SvcVerified();
    why = b_.dev_why();
    if (!why.empty())
        return false;
    SvcVerified img;
    std::string iwhy;
    bool image = b_.open(id, img, iwhy);
    std::vector<SvcListed> listed = b_.list();
    auto it = std::find_if(listed.begin(), listed.end(), [&](const SvcListed& l) { return l.id == id; });
    bool dev = it != listed.end() && it->dev, bad = false;
    std::string cur = i_.current(id, &bad);
    if (dev && !image) {
        why = iwhy;
        return false;
    }
    if (image && dev) {
        if (!cur.empty())
            fprintf(stderr, "funeos: svc: %s dev dir shadows the installed %s\n", id.c_str(), cur.c_str());
        out = std::move(img);
        return true;
    }
    if (!cur.empty() || bad) {
        SvcHeader h;
        int fd = -1;
        SvcSig c = i_.open(id, fd, h);
        if (c == SvcSig::Ok && (!image || h.manifest.version >= img.manifest.version)) {
            if (image)
                ::close(img.fd);
            out.fd = fd;
            out.package = h.st.kind == svcproto::val::KIND::canvas;
            out.manifest = std::move(h.manifest);
            return true;
        }
        if (fd >= 0)
            ::close(fd);
        if (c != SvcSig::Ok) {
            if (image)
                ::close(img.fd);
            why = svc_sig_name(c);
            return false;
        }
    }
    if (!image) {
        why = iwhy;
        return false;
    }
    out = std::move(img);
    return true;
}

}
