#include "a105update.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

#include "../lib/rkboot.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105upt.h"
#include "mbedtls/sha1.h"

namespace fd {

namespace {

constexpr uint64_t kRkMisc = 0x400000;
constexpr size_t kRkBlock = 1u << 20, kRkLead = 512;
constexpr char kWriterRamdisk[] = "/usr/libexec/funeos-writer/ramdisk.img";
constexpr char kLogoSum[] = "/etc/funeos/logo";

bool sha1_spans(const RkSpan* spans, size_t n, uint8_t* id)
{
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    bool ok = mbedtls_sha1_starts(&c) == 0;
    for (size_t i = 0; ok && i < n; i++)
        ok = mbedtls_sha1_update(&c, spans[i].data, spans[i].size) == 0;
    ok = ok && mbedtls_sha1_finish(&c, id) == 0;
    mbedtls_sha1_free(&c);
    return ok;
}

bool pread_full(int fd, uint8_t* p, size_t n, uint64_t at)
{
    while (n > 0) {
        ssize_t r = pread(fd, p, n, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        at += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

bool pwrite_full(int fd, const uint8_t* p, size_t n, uint64_t at)
{
    while (n > 0) {
        ssize_t w = pwrite_at(fd, p, n, (off_t)at);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        p += w;
        at += (uint64_t)w;
        n -= (size_t)w;
    }
    return true;
}

bool root_file(const std::string& path, std::vector<uint8_t>& out, uint64_t cap)
{
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 022) &&
              (uint64_t)st.st_size <= cap;
    if (ok) {
        out.resize((size_t)st.st_size);
        ok = pread_full(fd, out.data(), out.size(), 0);
    }
    if (fd >= 0)
        close(fd);
    if (!ok)
        out.clear();
    return ok;
}

bool read_boot(const std::string& dev, std::vector<uint8_t>& img)
{
    img.clear();
    int fd = dev.empty() ? -1 : ::open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    uint8_t head[kBootPage] = {};
    bool ok = fd >= 0 && pread_full(fd, head, sizeof head, 0) && memcmp(head, "ANDROID!", 8) == 0;
    uint64_t n = kBootPage + rk_paged(rk_le32(head + 8)) + rk_paged(rk_le32(head + 16)) + rk_paged(rk_le32(head + 24));
    ok = ok && n <= kBootMax;
    if (ok) {
        img.resize((size_t)n);
        ok = pread_full(fd, img.data(), img.size(), 0);
    }
    if (fd >= 0)
        close(fd);
    if (!ok)
        img.clear();
    return ok;
}

const UptEntry* entry_named(const UptHeader& h, const char* name)
{
    for (const UptEntry& e : h.e)
        if (e.name == name)
            return &e;
    return nullptr;
}

std::string heads_of(const UptHeader& h, const std::string& text, const UptEntry*& boots, std::vector<DX160Head>& rows)
{
    boots = entry_named(h, "boots");
    return boots ? dx160_heads(text, boots->size, rows) : "no boots entry";
}

std::string rk_slice(const std::string& path, UptHeader& h, const UptEntry& boots, const DX160Head& row)
{
    std::vector<uint8_t> img((size_t)row.len);
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool read = fd >= 0 && pread_full(fd, img.data(), img.size(), boots.off + row.off);
    if (fd >= 0)
        close(fd);
    if (!read)
        return "the boot row of " + row.fw + " not read";
    uint8_t sha[32];
    sig::sha256(img.data(), img.size(), sha);
    if (rk_hex(sha, sizeof sha) != row.sha)
        return "the boot row of " + row.fw + " differs from its sum";
    std::string why = boot_rule(img.data(), img.size(), sha1_spans);
    if (!why.empty())
        return "the boot row of " + row.fw + ": " + why;
    UptEntry boot;
    boot.name = "boot " + row.fw;
    boot.off = boots.off + row.off;
    boot.size = row.len;
    memcpy(boot.sha, sha, sizeof sha);
    h.e.push_back(boot);
    return "";
}

}

std::string rk_layout(const UpdEnv& env)
{
    if (part_bytes(env, env.misc) != kRkMisc)
        return "layout: misc is not the size the layout names";
    for (const char* p : {"recovery", "boot", "backup"})
        if (slot_part(env, p, 0).empty())
            return std::string("layout: no ") + p + " partition";
    return "";
}

std::string rk_heads(const UpdEnv& env, const std::string& path, UptHeader& h, const std::string& text, uint64_t& seq,
                     const std::function<void()>& feed, const std::vector<std::pair<std::string, std::string>>& seen)
{
    const UptEntry* boots = nullptr;
    std::vector<DX160Head> rows;
    std::string why = heads_of(h, text, boots, rows);
    if (!why.empty())
        return why;
    std::vector<std::pair<std::string, std::string>> known = seen;
    auto prefix = [&](const char* part, uint64_t n) {
        std::string key = std::string(part) + " " + std::to_string(n);
        for (const auto& x : known)
            if (x.first == key)
                return x.second;
        std::string dev = slot_part(env, part, 0), got;
        uint8_t sha[32];
        if (!dev.empty() && part_sha(dev, n, sha, feed, env.io))
            got = rk_hex(sha, sizeof sha);
        known.push_back({key, got});
        return got;
    };
    const DX160Head* fu = nullptr;
    for (const DX160Head& r : rows)
        if (!fu && r.kind == "funeos" && prefix("boot", r.len) == r.sha &&
            prefix("backup", r.system_len) == r.system_sha)
            fu = &r;
    if (!fu)
        return "the unit's parts match no funeos row";
    seq = fu->seq;
    for (const DX160Head& r : rows)
        if (r.kind == "boot" && r.fw == fu->fw)
            return rk_slice(path, h, *boots, r);
    return "firmware " + fu->fw + " has no boot row";
}

std::string rk_boot(const std::string& path, UptHeader& h, const std::string& text, const uint8_t* sha)
{
    const UptEntry* boots = nullptr;
    std::vector<DX160Head> rows;
    std::string why = heads_of(h, text, boots, rows);
    if (!why.empty())
        return why;
    std::string want = rk_hex(sha, 32);
    for (const DX160Head& r : rows)
        if (r.kind == "boot" && r.sha == want)
            return rk_slice(path, h, *boots, r);
    return "no boot row is the record's boot";
}

std::string rk_running(const UpdEnv& env, const std::string& path, const UptHeader& head)
{
    const UptEntry* e = entry_named(head, "heads");
    if (!e)
        return "no heads entry";
    std::string text(e->size, '\0');
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool read = fd >= 0 && pread_full(fd, (uint8_t*)&text[0], text.size(), e->off);
    if (fd >= 0)
        close(fd);
    uint8_t sha[32];
    sig::sha256(text.data(), text.size(), sha);
    if (!read || memcmp(sha, e->sha, sizeof sha) != 0)
        return "heads entry not read";
    UptHeader h = head;
    uint64_t seq = 0;
    return rk_heads(env, path, h, text, seq, {});
}

std::string rk_logo(const UptHeader& h)
{
    const UptEntry* logo = entry_named(h, "logo");
    return logo && rk_hex(logo->sha, sizeof logo->sha) == trim(read_text(kLogoSum))
               ? ""
               : "logo entry differs from the running image's";
}

std::string rk_misc_rest(const UpdEnv& env, uint8_t* sector)
{
    const MiscIo& io = env.io;
    int fd = env.misc.empty() || part_bytes(env, env.misc) != kRkMisc
                 ? -1
                 : io.open(env.misc.c_str(), O_RDWR | O_CLOEXEC | io.direct);
    uint8_t* b = (uint8_t*)aligned_alloc(4096, kRkBlock);
    bool ok = fd >= 0 && b && flock(fd, LOCK_EX) == 0, dirty = false;
    for (uint64_t at = 0; ok && !dirty && at < kRkMisc; at += kRkBlock) {
        ok = io.read(fd, b, kRkBlock, (off_t)at) == (ssize_t)kRkBlock;
        for (size_t i = at ? 0 : kMiscSector; ok && !dirty && i < kRkBlock; i++)
            dirty = b[i] != 0;
    }
    if (ok && dirty) {
        memset(b, 0, kRkBlock);
        for (uint64_t at = 0; ok && at < kRkMisc; at += kRkBlock) {
            size_t skip = at ? 0 : kMiscSector;
            ok = io.write(fd, b + skip, kRkBlock - skip, (off_t)(at + skip)) == (ssize_t)(kRkBlock - skip);
        }
        ok = ok && io.sync(fd) == 0;
        for (uint64_t at = 0; ok && at < kRkMisc; at += kRkBlock) {
            ok = io.read(fd, b, kRkBlock, (off_t)at) == (ssize_t)kRkBlock;
            for (size_t i = at ? 0 : kMiscSector; ok && i < kRkBlock; i++)
                ok = b[i] == 0;
        }
    }
    if (fd >= 0)
        close(fd);
    free(b);
    if (!ok)
        return "misc past its first sector not zeroed";
    bool set = false;
    for (size_t i = 0; sector && i < kRecordAt; i++)
        set = set || sector[i] != 0;
    if (!set)
        return "";
    bcb_compose(sector, BcbCommand::Clear);
    AbError e = sector_write(env.misc, sector, env.io);
    return e == AbError::Ok ? "" : std::string("misc clear: ") + ab_error_name(e);
}

std::string rk_zero_head(const UpdEnv& env)
{
    const MiscIo& io = env.io;
    std::string dev = slot_part(env, "boot", 0);
    int fd = dev.empty() ? -1 : io.open(dev.c_str(), O_RDWR | O_CLOEXEC | O_EXCL | io.direct);
    uint8_t* z = (uint8_t*)aligned_alloc(4096, kBootPage);
    uint8_t* back = (uint8_t*)aligned_alloc(4096, kBootPage);
    bool ok = fd >= 0 && z && back;
    if (ok)
        memset(z, 0, kBootPage);
    for (size_t at : {(size_t)0, kRkLead}) {
        size_t n = at ? kBootPage - kRkLead : kRkLead;
        ok = ok && io.write(fd, z + at, n, (off_t)at) == (ssize_t)n && io.sync(fd) == 0 &&
             io.read(fd, back, n, (off_t)at) == (ssize_t)n && memcmp(back, z, n) == 0;
    }
    if (fd >= 0)
        close(fd);
    free(z);
    free(back);
    return ok ? "" : "boot header not zeroed";
}

std::string rk_boot_rule(const UpdEnv& env)
{
    std::vector<uint8_t> img;
    if (!read_boot(slot_part(env, "boot", 0), img))
        return "boot does not read as a boot image";
    return boot_rule(img.data(), img.size(), sha1_spans);
}

int rk_writer(const std::string& root, uint64_t& size, uint8_t* sha)
{
    std::string sum = root + kWriterSum, ramdisk = root + kWriterRamdisk, why;
    struct stat st;
    if (lstat(sum.c_str(), &st) != 0 && errno == ENOENT)
        return -1;
    std::vector<uint8_t> rows, rd, boot, out;
    if (!root_file(sum, rows, 4096))
        why = sum + " is no root file of at most 4096 bytes";
    else if (!root_file(ramdisk, rd, kBootMax))
        why = ramdisk + " is no root file of at most 33554432 bytes";
    else if (!read_boot(emmc_part("boot"), boot))
        why = "boot does not read as a boot image";
    else
        why = rk_compose(boot.data(), boot.size(), rd.data(), rd.size(), sha1_spans, out);
    if (why.empty()) {
        sig::sha256(out.data(), out.size(), sha);
        std::string text(rows.begin(), rows.end()), bytes = std::to_string(out.size()), hex = rk_hex(sha, 32);
        why = "the composed writer is no row of " + sum;
        for (size_t at = 0; at < text.size() && !why.empty();) {
            size_t nl = text.find('\n', at);
            std::vector<std::string> w = spaced(text.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
            at = nl == std::string::npos ? text.size() : nl + 1;
            if (w.size() == 3 && w[1] == bytes && w[2] == hex)
                why.clear();
        }
    }
    int fd = why.empty() ? (int)syscall(SYS_memfd_create, "funeos-writer", MFD_CLOEXEC) : -1;
    if (why.empty() && (fd < 0 || !pwrite_full(fd, out.data(), out.size(), 0))) {
        why = "the composed writer not held in memory";
        if (fd >= 0)
            close(fd);
        fd = -1;
    }
    if (!why.empty()) {
        fprintf(stderr, "funeos: %s, no image installs on this player\n", why.c_str());
        return -1;
    }
    size = out.size();
    return fd;
}

const char* rk_loader_line() { return board::kLoaderLine; }

}
