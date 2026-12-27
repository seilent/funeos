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

#include "../lib/hex.h"
#include "../lib/rkboot.h"
#include "../lib/rksha1.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105upt.h"

namespace fd {

namespace {

constexpr uint64_t kRkMisc = 0x400000;
constexpr size_t kRkBlock = 1u << 20, kRkLead = 512;
constexpr char kLogoSum[] = "/etc/funeos/logo";
constexpr useconds_t kHoldPollUs = 100000;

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

bool read_boot(const std::string& dev, std::vector<uint8_t>& img, uint64_t cap = kBootMax)
{
    img.clear();
    int fd = dev.empty() ? -1 : ::open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    uint8_t head[kBootPage] = {};
    bool ok = fd >= 0 && pread_full(fd, head, sizeof head, 0) && memcmp(head, "ANDROID!", 8) == 0;
    uint64_t n = kBootPage + rk_paged(rk_le32(head + 8)) + rk_paged(rk_le32(head + 16)) + rk_paged(rk_le32(head + 24));
    ok = ok && n <= cap;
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

std::string rk_image(const std::string& path, const UptEntry& boots, const DX160Head& row, std::vector<uint8_t>& img,
                     uint8_t* sha)
{
    img.assign((size_t)row.len, 0);
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool read = fd >= 0 && pread_full(fd, img.data(), img.size(), boots.off + row.off);
    if (fd >= 0)
        close(fd);
    if (!read)
        return "the boot row of " + row.fw + " not read";
    sig::sha256(img.data(), img.size(), sha);
    if (hex_str(sha, sig::kShaLen) != row.sha)
        return "the boot row of " + row.fw + " differs from its sum";
    std::string why = boot_rule(img.data(), img.size(), rk_sha1);
    return why.empty() ? "" : "the boot row of " + row.fw + ": " + why;
}

std::string rk_slice(const std::string& path, UptHeader& h, const UptEntry& boots, const DX160Head& row)
{
    std::vector<uint8_t> img;
    uint8_t sha[sig::kShaLen];
    std::string why = rk_image(path, boots, row, img, sha);
    if (!why.empty())
        return why;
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
                     const std::function<void()>& feed, const std::vector<std::pair<std::string, std::string>>& seen,
                     const std::atomic<bool>* cancel)
{
    const UptEntry* boots = nullptr;
    std::vector<DX160Head> rows;
    std::string why = heads_of(h, text, boots, rows);
    if (!why.empty())
        return why;
    std::vector<std::pair<std::string, std::string>> known = seen;
    const DX160Head* fu = nullptr;
    for (const DX160Head& r : rows)
        if (!fu && r.kind == "funeos" && part_prefix(env, "boot", r.len, feed, known, cancel) == r.sha &&
            part_prefix(env, "backup", r.system_len, feed, known, cancel) == r.system_sha)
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
    std::string want = hex_str(sha, 32);
    for (const DX160Head& r : rows)
        if (r.kind == "boot" && r.sha == want)
            return rk_slice(path, h, *boots, r);
    return "no boot row is the record's boot";
}

std::string rk_back(const std::string& path, UptHeader& h, const std::string& text, const std::string& fw)
{
    const UptEntry* boots = nullptr;
    std::vector<DX160Head> rows;
    std::string why = heads_of(h, text, boots, rows);
    if (!why.empty())
        return why;
    for (const DX160Head& r : rows)
        if (r.kind == "boot" && r.fw == fw)
            return rk_slice(path, h, *boots, r);
    return "firmware " + fw + " has no boot row";
}

std::string rk_own(const std::string& path, UptHeader& h, const std::string& text, const UpdWriter& own)
{
    const UptEntry* boots = nullptr;
    std::vector<DX160Head> rows;
    std::string why = heads_of(h, text, boots, rows);
    if (!why.empty())
        return why;
    std::vector<uint8_t> img((size_t)own.size);
    if (!pread_full(own.fd, img.data(), img.size(), own.at))
        return "the running writer not read";
    std::string fw = rk_kernel_fw(img.data(), img.size(), rows, [&](const DX160Head& r, std::vector<uint8_t>& b) {
        uint8_t sha[sig::kShaLen];
        return rk_image(path, *boots, r, b, sha);
    });
    return fw.empty() ? "the running writer's kernel has no boot row" : rk_back(path, h, text, fw);
}

std::string rk_running(const UpdEnv& env, const std::string& path, const UptHeader& head,
                       const std::atomic<bool>* cancel)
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
    return rk_heads(env, path, h, text, seq, {}, {}, cancel);
}

std::string rk_logo(const UptHeader& h)
{
    const UptEntry* logo = entry_named(h, "logo");
    return logo && hex_str(logo->sha, sizeof logo->sha) == trim(read_text(kLogoSum))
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

namespace {

bool writer_compose(const std::string& root, std::vector<uint8_t>& out, uint8_t* sha, std::string* fw = nullptr)
{
    std::string sum = root + kWriterSum, ramdisk = root + kRkWriterRamdisk, why;
    struct stat st;
    if (lstat(sum.c_str(), &st) != 0 && errno == ENOENT)
        return false;
    std::vector<uint8_t> rows, rd, boot;
    if (!root_file(sum, rows, 4096))
        why = sum + " is no root file of at most 4096 bytes";
    else if (!root_file(ramdisk, rd, kRecoveryMax))
        why = ramdisk + " is no root file of at most " + std::to_string(kRecoveryMax) + " bytes";
    else if (!read_boot(emmc_part("boot"), boot))
        why = "boot does not read as a boot image";
    else if (!rk_writer_listed(boot.data(), boot.size(), rd.data(), rd.size(), std::string(rows.begin(), rows.end()),
                               rk_sha1, out, sha, why, fw) &&
             why.empty())
        why = "the composed writer is no row of " + sum;
    if (why.empty())
        return true;
    fprintf(stderr, "funeos: %s, no image installs on this player\n", why.c_str());
    return false;
}

}

int rk_writer(const std::string& root, uint64_t& size, uint8_t* sha, std::string* fw)
{
    std::vector<uint8_t> out;
    if (!writer_compose(root, out, sha, fw))
        return -1;
    int fd = (int)syscall(SYS_memfd_create, "funeos-writer", MFD_CLOEXEC);
    if (fd < 0 || !pwrite_full(fd, out.data(), out.size(), 0)) {
        fprintf(stderr, "funeos: the composed writer not held in memory, no image installs on this player\n");
        if (fd >= 0)
            close(fd);
        return -1;
    }
    size = out.size();
    return fd;
}

int rk_own_writer(const UpdEnv& env, uint64_t& size, uint8_t* sha)
{
    std::string dev = slot_part(env, "recovery", 0), why = "it does not read as a boot image";
    std::vector<uint8_t> img;
    if (read_boot(dev, img, kRecoveryMax))
        why = boot_rule(img.data(), img.size(), rk_sha1, kRecoveryMax);
    if (why.empty() && !rk_menu(img.data(), img.size()))
        why = "it is not the recovery menu";
    int fd = why.empty() ? ::open(dev.c_str(), O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) {
        fprintf(stderr, "funeos-update: recovery: %s\n", why.empty() ? strerror(errno) : why.c_str());
        return -1;
    }
    sig::sha256(img.data(), img.size(), sha);
    size = img.size();
    return fd;
}

bool rk_writer_ok(const std::string& root)
{
    std::vector<uint8_t> out;
    uint8_t sha[sig::kShaLen];
    return writer_compose(root, out, sha);
}

int rk_hold(const UpdEnv& env, const std::atomic<bool>* cancel)
{
    std::string dev = slot_part(env, "recovery", 0);
    int fd = dev.empty() ? -1 : ::open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if ((errno != EWOULDBLOCK && errno != EINTR) || (cancel && cancel->load())) {
            close(fd);
            return -1;
        }
        usleep(kHoldPollUs);
    }
    return fd;
}

namespace {

std::string head_sum(const std::string& dev)
{
    uint8_t head[kBootPage], sha[sig::kShaLen];
    int fd = dev.empty() ? -1 : ::open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && pread_full(fd, head, sizeof head, 0) && memcmp(head, "ANDROID!", 8) == 0;
    if (fd >= 0)
        close(fd);
    if (!ok)
        return "";
    sig::sha256(head, sizeof head, sha);
    return hex_str(sha, sizeof sha);
}

std::string keep_line(const UpdEnv& env, const std::string& dev)
{
    std::vector<uint8_t> rows;
    uint8_t sha[sig::kShaLen];
    std::string boot = head_sum(slot_part(env, "boot", 0)), recovery = head_sum(dev);
    if (boot.empty() || recovery.empty() || !root_file(kWriterSum, rows, 4096))
        return "";
    sig::sha256(rows.data(), rows.size(), sha);
    return hex_str(sha, sizeof sha) + " " + boot + " " + recovery;
}

std::string keep_put(const UpdEnv& env, const UpdWriter& own, const std::string& dev,
                     const std::function<bool()>& power, std::string& done)
{
    uint8_t got[sig::kShaLen];
    if (own.size > part_bytes(env, dev))
        return "writer above its partition";
    if (part_sha(dev, own.size, got, {}, env.io) && memcmp(got, own.sha, sizeof got) == 0) {
        done = "recovery holds this image's menu";
        return "";
    }
    if (!power())
        return "battery low, recovery not written";
    if (!upd_writer_put(env, own, dev))
        return "recovery not written";
    done = "recovery written, " + std::to_string(own.size) + " bytes, firmware " + own.fw;
    return "";
}

std::string keep_held(const UpdEnv& env, const std::string& seen, const std::function<bool()>& power, std::string& done)
{
    std::string why = rk_layout(env);
    if (!why.empty())
        return why;
    uint8_t s[kMiscSector];
    AbError e = sector_read(env.misc, s, env.io);
    if (e != AbError::Ok)
        return std::string("misc: ") + ab_error_name(e);
    if (rec_magic(s))
        return "an update record is there, recovery left as it is";
    std::string dev = slot_part(env, "recovery", 0), line = keep_line(env, dev);
    std::string menu = env.run_dir + kMenuMark;
    if (!line.empty() && line == trim(read_text(seen)) && access(menu.c_str(), F_OK) == 0)
        return "";
    UpdWriter own;
    own.fd = rk_writer("", own.size, own.sha, &own.fw);
    if (own.fd < 0)
        return "no writer composed, recovery left as it is";
    why = keep_put(env, own, dev, power, done);
    close(own.fd);
    if (!why.empty())
        return why;
    if (!write_atomic(menu, "\n", 1))
        return done + ", " + menu + " not written";
    line = keep_line(env, dev) + "\n";
    if (line.size() == 1 || !write_atomic(seen, line.data(), line.size(), "", 0600))
        return done + ", " + seen + " not written";
    return "";
}

}

std::string rk_keep(const UpdEnv& env, const std::string& seen, const std::function<bool()>& power, std::string& done)
{
    done.clear();
    int hold = rk_hold(env);
    if (hold < 0)
        return "recovery not opened";
    std::string why = keep_held(env, seen, power, done);
    close(hold);
    return why;
}

const char* rk_loader_line() { return board::kLoaderLine; }

}
