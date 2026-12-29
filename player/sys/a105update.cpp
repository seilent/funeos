#include "a105update.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <linux/fs.h>
#include <mutex>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../lib/hex.h"
#include "../lib/md5.h"
#include "../lib/nwa.h"
#include "../lib/nwaset.h"
#include "../lib/instwords.h"
#include "../lib/uptdata.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105upt.h"
#include "cardlayout.h"
#include "setup.h"
#include "upttext.h"

namespace fd {

namespace {

constexpr size_t kChunk = 1u << 20;
static_assert(kChunk == kUptPiece);
constexpr off_t kExtSuper = 1024;
constexpr uint16_t kExtValid = 1, kExtError = 2;
constexpr int64_t kRemoveMs = 30000, kOffMs = 30000;
constexpr char kPlslotBin[] = "/usr/bin/funeos-plslot";
constexpr uint64_t kNwaMiscBytes = 0x80000, kNwaRecoveryBytes = 0x1000000;
constexpr bool kAb = board::kUpdateKind == board::UpdateKind::A105Ab;
constexpr bool kNw = board::kUpdateKind == board::UpdateKind::NwRec;
constexpr bool kRk = board::kUpdateKind == board::UpdateKind::RkRec;
static_assert(kAb || kNw || kRk, "the engine runs on an a/b, a nw-a or a rockchip recovery board");
constexpr int kToldMs = 6000;
static_assert(*board::kCardDisk, "a board with the engine names its card disk");

constexpr bool same(const char* a, const char* b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

constexpr size_t rec_index(const char* name)
{
    size_t i = 0;
    while (i < kRecEntries && !same(board::kRecNames[i], name))
        i++;
    return i;
}

constexpr size_t upt_index(const char* name)
{
    size_t i = 0;
    while (i < kUptBoard.entries && !same(kUptBoard.names[i], name))
        i++;
    return i;
}

constexpr size_t kRecBoot = rec_index(kNw ? "bootimg" : "boot"),
                 kRecSystem = rec_index(kAb ? "system" : kNw ? "android" : "backup");
static_assert(kRecBoot < kRecEntries && kRecSystem < kRecEntries, "the record names the boot and system parts");

constexpr bool installer_names()
{
    for (size_t i = 0; i < kRecEntries; i++)
        if (i >= kA105RecNames.size() || !same(board::kRecNames[i], kA105RecNames[i]))
            return false;
    return kRecEntries == kA105RecNames.size();
}

static_assert(!kAb || installer_names(), "the installer writes a record with the parts the player reads");
static_assert(!kNw || (upt_index(board::kRecNames[kRecBoot]) < kUptBoard.entries &&
                       upt_index(board::kRecNames[kRecSystem]) < kUptBoard.entries &&
                       upt_index("tee") < kUptBoard.entries && upt_index("heads") < kUptBoard.entries),
              "the container holds every record entry, the tee and the heads");
static_assert(!kNw || kUptJoint, "a player that installs images reads the joint file");
static_assert(!kRk || (kRecEntries == 2 && kRecBoot == kRecEntries - 1 && upt_index("heads") < kUptBoard.entries &&
                       upt_index("boots") < kUptBoard.entries && upt_index("system") < kUptBoard.entries &&
                       upt_index("logo") < kUptBoard.entries),
              "the record names backup then boot, the container its heads, boots, system and logo");

constexpr size_t rk_entry(size_t i) { return i == kRecBoot ? kUptBoard.entries : upt_index("system"); }

bool size_of(const std::string& path, uint64_t& out)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    out = (uint64_t)st.st_size;
    return true;
}

bool body_of(const std::string& path, uint64_t& out, std::string& inside)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    if (ok)
        out = sig::fw_body(fd, (uint64_t)st.st_size, inside);
    if (fd >= 0)
        close(fd);
    return ok;
}

bool range_sha(const std::string& dev, uint64_t from, uint64_t n, uint8_t* sha, const std::function<void()>& tick,
               const MiscIo& io, const std::atomic<bool>* cancel = nullptr)
{
    int fd = io.open(dev.c_str(), O_RDONLY | O_CLOEXEC | io.direct);
    if (fd < 0)
        return false;
    uint8_t* buf = (uint8_t*)aligned_alloc(4096, kChunk);
    sig::Sha256 h;
    bool ok = buf != nullptr;
    for (uint64_t at = 0; ok && at < n;) {
        if (cancel && cancel->load()) {
            ok = false;
            break;
        }
        if (tick)
            tick();
        size_t left = (size_t)std::min<uint64_t>(kChunk, n - at), want = (left + 511) / 512 * 512;
        ssize_t r = io.read(fd, buf, want, (off_t)(from + at));
        if (r < 0 && errno == EINTR)
            continue;
        ok = r > 0;
        if (ok) {
            size_t got = std::min((size_t)r, left);
            h.add(buf, got);
            at += got;
        }
    }
    close(fd);
    free(buf);
    if (ok)
        h.end(sha);
    return ok;
}

std::string failed(const std::string& detail, const char* why)
{
    fprintf(stderr, "funeos-update: %s\n", detail.c_str());
    return why;
}

enum class Have { Yes, No, Io };

Have install_record(const UpdEnv& env, uint8_t* s, UpdRecord& r, int& fs, std::string& why)
{
    AbError e = env.misc.empty() ? AbError::Io : sector_read(env.misc, s, env.io);
    if (e != AbError::Ok) {
        why = failed(env.misc.empty() ? "no misc partition" : std::string("misc: ") + ab_error_name(e),
                     "boot setting unreadable");
        return Have::Io;
    }
    AbConfig cfg;
    fs = ab_config(env.ab_conf, env.cmdline, cfg) ? funeos_slot(cfg) : -1;
    if (rec_decode(s, r) != RecRead::Mine || r.kind != RecKind::Install || fs < 0 || cfg.self != SlotRole::Funeos ||
        r.target != fs) {
        why = "no install in progress";
        return Have::No;
    }
    why.clear();
    return Have::Yes;
}

}

UpdEnv upd_env()
{
    UpdEnv env;
    env.misc = kAb || kRk ? misc_device() : dumchar_part("misc");
    env.ab_conf = read_text(kAbConfig);
    env.cmdline = read_text("/proc/cmdline");
    env.card_root = board::kMount;
    env.own_seq = sig::running_seq();
    env.test_ok = env.own_seq == 0;
    return env;
}

std::string slot_part(const UpdEnv& env, const char* name, int slot)
{
    if constexpr (kNw)
        return dumchar_part(name);
    if constexpr (kRk)
        return emmc_part(name, env.sys_block, env.dev_dir);
    return emmc_part(std::string(name) + (slot ? "_b" : "_a"), env.sys_block, env.dev_dir);
}

uint64_t part_bytes(const UpdEnv& env, const std::string& dev)
{
    std::string t = read_text(env.sys_block + "/" + base_of(dev) + "/size");
    char* end = nullptr;
    unsigned long long n = strtoull(t.c_str(), &end, 10);
    return end && end != t.c_str() && (*end == '\n' || *end == 0) ? (uint64_t)n * 512 : 0;
}

bool part_sha(const std::string& dev, uint64_t n, uint8_t* sha, const std::function<void()>& tick, const MiscIo& io,
              const std::atomic<bool>* cancel)
{
    return range_sha(dev, 0, n, sha, tick, io, cancel);
}

std::string part_prefix(const UpdEnv& env, const std::string& part, uint64_t n, const std::function<void()>& feed,
                        std::vector<std::pair<std::string, std::string>>& seen, const std::atomic<bool>* cancel)
{
    std::string key = part + " " + std::to_string(n);
    for (const auto& x : seen)
        if (x.first == key)
            return x.second;
    std::string dev = slot_part(env, part.c_str(), 0), got;
    uint8_t sha[32];
    if (!dev.empty() && part_sha(dev, n, sha, feed, env.io, cancel))
        got = hex_str(sha, sizeof sha);
    seen.push_back({key, got});
    return got;
}

bool rec_stale(const UpdRecord& r, const uint8_t* boot_sha)
{
    if (memcmp(boot_sha, r.boot_before, 32) == 0 || memcmp(boot_sha, r.e[kRecEntries - 1].sha, 32) == 0)
        return false;
    return r.state == RecState::Armed || r.stage < rec_stage(kRecEntries - 1);
}

bool charger_boot(const std::string& cmdline)
{
    std::string c = " " + cmdline + " ";
    std::replace(c.begin(), c.end(), '\n', ' ');
    return c.find(" androidboot.mode=charger ") != std::string::npos;
}

std::string upd_player_off(const char* tag)
{
    struct stat st;
    bool slot = false;
    for (const char* n : {"player", "player.new", "player.gone", "player.prev", "player.prev.next", "player.allow",
                          "player.back"})
        slot = slot || lstat((std::string("/data/funeos/") + n).c_str(), &st) == 0;
    if (!slot)
        return "";
    std::string out;
    bool cut = false;
    int rc = spawn_for({"/usr/bin/funeos-plslot", "remove", "flash"}, kOffMs, nullptr, out, cut);
    out = trim(out);
    printf("%s: funeos-plslot remove flash %s%s%s\n", tag,
           cut ? "cut at 30 s" : ("exit " + std::to_string(rc)).c_str(), out.empty() ? "" : ", ", out.c_str());
    fflush(stdout);
    return rc == 0 ? "" : "the player update was not removed";
}

namespace {

const char* kind_name(RecKind k)
{
    return k == RecKind::Update ? "update" : k == RecKind::Reflash ? "reflash" : "install";
}

bool part_put(int in, uint64_t off, const std::string& dev, uint64_t size, const uint8_t* sha,
              const std::function<void()>& feed, const MiscIo& io, size_t lead = 0)
{
    int out = in >= 0 ? io.open(dev.c_str(), O_WRONLY | O_CLOEXEC | (kAb ? 0 : O_EXCL)) : -1;
    std::vector<uint8_t> buf(kChunk), zero(lead, 0);
    auto put = [&](const uint8_t* p, size_t n, uint64_t at) {
        return io.write(out, p, n, (off_t)at) == (ssize_t)n && io.sync(out) == 0;
    };
    sig::Sha256 body;
    uint8_t want[32], got[32];
    bool ok = in >= 0 && out >= 0 && (!lead || put(zero.data(), lead, 0));
    for (uint64_t at = lead; ok && at < size;) {
        if (feed)
            feed();
        size_t n = (size_t)std::min<uint64_t>(kChunk - at % kChunk, size - at);
        ok = pread(in, buf.data(), n, (off_t)(off + at)) == (ssize_t)n && put(buf.data(), n, at);
        if (lead)
            body.add(buf.data(), n);
        at += n;
    }
    if (ok && lead) {
        body.end(want);
        ok = range_sha(dev, lead, size - lead, got, feed, io) && memcmp(got, want, 32) == 0 &&
             pread(in, buf.data(), lead, (off_t)off) == (ssize_t)lead && put(buf.data(), lead, 0);
    }
    if (!lead && out >= 0) {
        close(out);
        out = -1;
    }
    ok = ok && part_sha(dev, size, got, feed, io) && memcmp(got, sha, 32) == 0;
    if (!ok && out >= 0)
        put(zero.data(), lead, 0);
    if (out >= 0)
        close(out);
    return ok;
}

bool entry_text(int fd, const UptEntry& e, std::string& out)
{
    out.assign(e.size, '\0');
    if (e.size && pread(fd, &out[0], out.size(), (off_t)e.off) != (ssize_t)out.size())
        return false;
    uint8_t sha[32];
    sig::sha256(out.data(), out.size(), sha);
    return memcmp(sha, e.sha, 32) == 0;
}

bool nvp_node(const UpdEnv& env, const NvpNode& n, std::vector<uint8_t>& out, NvpAt& at)
{
    std::string dev = slot_part(env, "nvp", 0);
    uint64_t size = dev.empty() ? 0 : part_bytes(env, dev), off = 0;
    int fd = size >= 2 * kNvpTable ? ::open(dev.c_str(), O_RDONLY | O_CLOEXEC) : -1;
    std::vector<uint8_t> tab(kNvpTable);
    uint8_t v[4] = {};
    bool ok = fd >= 0 && pread(fd, v, sizeof v, 0) == (ssize_t)sizeof v &&
              pread(fd, tab.data(), tab.size(), (off_t)kNvpTable) == (ssize_t)tab.size();
    bool store = ((uint32_t)v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24) == kNvpStore;
    at = ok && store ? nvp_at(tab.data(), size, n, off) : NvpAt::Bad;
    out.assign(kNvpSector, 0xff);
    if (ok && at == NvpAt::At)
        ok = pread(fd, out.data(), out.size(), (off_t)off) == (ssize_t)out.size();
    if (fd >= 0)
        close(fd);
    out.resize(n.size);
    return ok;
}

std::string conf_file(const std::string& at, uint64_t size, std::vector<uint8_t>& out)
{
    int d = ::open((at + "/stock").c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0)
        return "no stock";
    struct stat st;
    int fd = -1;
    std::string why;
    if (fstatat(d, "conf_bk", &st, AT_SYMLINK_NOFOLLOW) != 0)
        why = "no conf_bk";
    else if (!S_ISREG(st.st_mode) || (fd = openat(d, "conf_bk", O_RDONLY | O_NOFOLLOW | O_CLOEXEC)) < 0)
        why = "not a file";
    close(d);
    if (!why.empty())
        return why;
    std::string f;
    if (fstat(fd, &st) == 0 && (uint64_t)st.st_size == size) {
        f.assign(size, '\0');
        if (pread(fd, &f[0], f.size(), 0) != (ssize_t)f.size())
            why = "not read";
    }
    close(fd);
    if (why.empty())
        why = a30_conf_bytes(f, size);
    if (why.empty())
        out.assign(f.begin(), f.end());
    return why;
}

std::string nwa_conf(const UpdEnv& env, std::vector<uint8_t>& out)
{
    out.clear();
    std::string dev = slot_part(env, "option2", 0), nvp = slot_part(env, "nvp", 0);
    if (dev.empty())
        return "no option2 partition";
    std::string at = env.run_dir + "/option2.XXXXXX";
    if (!mkdirs(env.run_dir) || !mkdtemp(&at[0]))
        return "no mount dir";
    std::string why = "no ext4";
    if (env.mount(dev.c_str(), at.c_str(), "ext4", MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, "noload") == 0) {
        why = conf_file(at, nvp.empty() ? 0 : part_bytes(env, nvp), out);
        umount(at.c_str());
    }
    rmdir(at.c_str());
    return why;
}

std::string nwa_model(const UpdEnv& env)
{
    if constexpr (!kNw)
        return "";
    std::vector<uint8_t> mid, kas, conf;
    NvpAt am = NvpAt::Bad, ak = NvpAt::Bad;
    if (!nvp_node(env, kNvpMid, mid, am) || !nvp_node(env, kNvpKas, kas, ak))
        return "nvp not read";
    std::vector<A30SetKey> keys;
    for (const board::NvpSet& s : board::kNvpSets)
        if (*s.name)
            keys.push_back({s.name, s.kas, s.mid});
    std::string conf_why;
    A30Series r = a30_series(keys, -1, mid, kas, conf_why, conf);
    if (r.need) {
        conf_why = nwa_conf(env, conf);
        r = a30_series(keys, -1, mid, kas, conf_why, conf);
    }
    if (r.set == board::kNvpSet)
        return "";
    return "nvp series " + (r.set.empty() ? std::string("none") : r.set) + " from " + r.from + ": " +
           (r.why.empty() ? std::string("not the ") + board::kNvpSet + " set" : r.why);
}

bool nwa_fup(const UpdEnv& env)
{
    std::vector<uint8_t> fup;
    NvpAt at = NvpAt::Bad;
    return !nvp_node(env, kNvpFup, fup, at) || at == NvpAt::Bad || nvp_fup_set(fup);
}

std::string nwa_heads(const UpdEnv& env, const std::string& text, uint64_t& seq, const std::function<void()>& feed,
                      std::vector<std::pair<std::string, std::string>> seen, const std::atomic<bool>* cancel)
{
    std::vector<HeadRow> rows;
    std::string why = heads_rows(text, rows);
    if (why.empty())
        why = heads_check(rows, [&](const std::string& p) {
            std::string dev = slot_part(env, p.c_str(), 0);
            return dev.empty() ? (uint64_t)0 : part_bytes(env, dev);
        });
    if (!why.empty())
        return why;
    const HeadRow* row = heads_match(rows, "funeos", [&](const HeadRow& h) {
        return part_prefix(env, h.part, h.length, feed, seen, cancel);
    });
    if (!row)
        return "the unit's parts match no funeos row";
    seq = row->seq;
    return "";
}

std::string board_heads(const UpdEnv& env, const std::string& path, UptHeader& h, const std::string& text,
                        uint64_t& seq, const std::function<void()>& feed,
                        const std::vector<std::pair<std::string, std::string>>& seen)
{
    if constexpr (kRk)
        return rk_heads(env, path, h, text, seq, feed, seen);
    else
        return nwa_heads(env, text, seq, feed, seen, nullptr);
}

std::string arm_heads(const UpdEnv& env, const std::string& file, UptHeader& h, const std::string& text, bool texted,
                      const std::function<void()>& feed)
{
    uint64_t at = 0;
    std::string w = texted ? board_heads(env, file, h, text, at, feed, {}) : "heads entry not read";
    if (w.empty() && at != env.image_seq)
        w = "the unit's parts are seq " + std::to_string(at) + ", the running image " + std::to_string(env.image_seq);
    return w.empty() ? "" : "heads: " + w;
}

std::string nwa_tee(const UpdEnv& env, const UptHeader& h, const std::function<void()>& feed)
{
    const UptEntry& t = h.e[upt_index("tee")];
    for (const char* p : {"tee1", "tee2"}) {
        std::string dev = slot_part(env, p, 0);
        uint8_t got[32];
        if (dev.empty() || !part_sha(dev, t.size, got, feed, env.io) || memcmp(got, t.sha, 32) != 0)
            return std::string("tee entry differs from ") + p;
    }
    return "";
}

bool nwa_command(const std::vector<uint8_t>& b)
{
    static constexpr uint16_t kCompare[] = {
        0xb510, 0xf5ad, 0x6d88, 0xf44f, 0x50c0, 0, 0, 0xf44f, 0x51c0, 0x4604, 0, 0,
        0x2800, 0xdb1a, 0x4621, 0xf44f, 0x6288, 0x4668, 0, 0, 0x4620, 0, 0, 0,
        0, 0x4668, 0, 0, 0, 0, 0xb948, 0, 0, 0, 0, 0x2202,
        0x2001, 0x701a, 0xf50d, 0x6d88, 0xbd10, 0x2000, 0xf50d, 0x6d88, 0xbd10};
    static constexpr uint16_t kTaken[] = {0x3000, 0xbf18, 0x2001, 0xbd08};
    static constexpr char kWord[] = "boot-recovery";
    constexpr size_t kLow = 23, kHigh = 26, kHeader = 512, kLen = sizeof kCompare;
    auto half = [&b](size_t at) { return (uint32_t)b[at] | (uint32_t)b[at + 1] << 8; };
    auto part = [&half](size_t at) {
        uint32_t h = half(at), l = half(at + 2);
        return (h & 0xf) << 12 | (h & 0x400) << 1 | (l & 0x7000) >> 4 | (l & 0xff);
    };
    auto calls = [&half](size_t at, size_t to) {
        uint32_t h = half(at), l = half(at + 2);
        if ((h & 0xf800) != 0xf000 || (l & 0xd000) != 0xd000)
            return false;
        uint32_t s = h >> 10 & 1, i1 = ~(l >> 13 ^ s) & 1, i2 = ~(l >> 11 ^ s) & 1;
        int64_t v = s << 24 | i1 << 23 | i2 << 22 | (h & 0x3ff) << 12 | (l & 0x7ff) << 1;
        return (int64_t)at + 4 + (s ? v - (1 << 25) : v) == (int64_t)to;
    };
    for (size_t at = kHeader; at + kLen <= b.size(); at += 2) {
        size_t i = 0;
        while (i < std::size(kCompare) && (!kCompare[i] || half(at + 2 * i) == kCompare[i]))
            i++;
        if (i < std::size(kCompare))
            continue;
        size_t word = ((part(at + 2 * kHigh) << 16 | part(at + 2 * kLow)) & 0xfffff) + kHeader;
        if (word + sizeof kWord > b.size() || memcmp(b.data() + word, kWord, sizeof kWord) != 0)
            continue;
        for (size_t c = kHeader; c + 4 + sizeof kTaken <= b.size(); c += 2) {
            for (i = 0; calls(c, at) && i < std::size(kTaken) && half(c + 4 + 2 * i) == kTaken[i];)
                i++;
            if (i == std::size(kTaken))
                return true;
        }
    }
    return false;
}

std::string nwa_own(const UptHeader& h, const std::string& text, bool texted)
{
    std::vector<HeadRow> rows;
    std::string w = texted ? heads_rows(text, rows) : "heads entry not read";
    size_t seen = 0;
    for (const HeadRow& r : rows) {
        if (!w.empty() || r.kind != "funeos" || r.seq != h.seq)
            continue;
        const UptEntry& e = h.e[r.part == kHeadParts[0]   ? upt_index("bootimg")
                                : r.part == kHeadParts[3] ? upt_index("android")
                                                          : upt_index("tee")];
        if (r.length != e.full || r.sha != hex_str(e.full_sha, sizeof e.full_sha))
            w = "the file's " + r.part + " is not the one its heads name";
        seen++;
    }
    if (w.empty() && seen != std::size(kHeadParts))
        w = "the file's heads do not name its own parts";
    return w.empty() ? "" : "heads: " + w;
}

std::string nwa_loader(const UpdEnv& env)
{
    static constexpr uint8_t kClears[] = {0x06, 0xf0, 0x30, 0x03, 0x10, 0x2b, 0x08, 0xbf, 0x4f, 0xf6,
                                          0xef, 0x71, 0x08, 0xd0, 0x06, 0xf0, 0x40, 0x00, 0x80, 0xb2,
                                          0x10, 0xb9, 0x0d, 0xb0, 0xbd, 0xe8, 0xf0, 0x8f, 0x4f, 0xf6,
                                          0xbf, 0x71, 0x31, 0x40, 0x48, 0xf2, 0x2c, 0x00};
    std::string dev = slot_part(env, "uboot", 0);
    uint64_t n = dev.empty() ? 0 : part_bytes(env, dev);
    int fd = n && n <= 4194304 ? ::open(dev.c_str(), O_RDONLY | O_CLOEXEC) : -1;
    std::vector<uint8_t> b(fd >= 0 ? (size_t)n : 0);
    size_t got = 0;
    for (ssize_t r = 1; r > 0 && got < b.size(); got += r > 0 ? (size_t)r : 0)
        r = pread(fd, b.data() + got, b.size() - got, (off_t)got);
    if (fd >= 0)
        close(fd);
    if (b.empty() || got != b.size())
        return "loader not read";
    if (std::search(b.begin(), b.end(), std::begin(kClears), std::end(kClears)) == b.end())
        return "layout: the loader does not clear the start bit";
    return nwa_command(b) ? "" : "layout: the loader does not take the boot command";
}

bool nwa_kept(const UpdEnv& env)
{
    uint8_t sha[32];
    std::string why;
    int fd = nwa_sony_open(env, sha, why);
    if (fd >= 0) {
        close(fd);
        return true;
    }
    struct stat st;
    return lstat((dir_of(nwa_sony_file(env)) + "/installer").c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
           st.st_uid == geteuid() && !(st.st_mode & 077);
}

std::string nwa_layout(const UpdEnv& env)
{
    if constexpr (kRk)
        return rk_layout(env);
    std::string p9 = slot_part(env, "recovery", 0);
    if (part_bytes(env, env.misc) != kNwaMiscBytes || p9.empty() || part_bytes(env, p9) != kNwaRecoveryBytes)
        return "layout: misc or recovery is not the size the layout names";
    uint8_t m[8];
    int fd = ::open(p9.c_str(), O_RDONLY | O_CLOEXEC);
    bool boot = fd >= 0 && pread(fd, m, sizeof m, 0) == (ssize_t)sizeof m && memcmp(m, "ANDROID!", 8) == 0;
    if (fd >= 0)
        close(fd);
    if (!boot && !(kNw && nwa_kept(env)))
        return "layout: recovery does not read as a boot image";
    if constexpr (kNw)
        return nwa_loader(env);
    return "";
}

bool staged(const UpdEnv& env, const struct stat& st)
{
    int d = ::open(env.data_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat ds, fs;
    bool in = d >= 0 && fstat(d, &ds) == 0 && stage_dir_ok(ds) &&
              fstatat(d, board::kUpdateFile, &fs, AT_SYMLINK_NOFOLLOW) == 0 && fs.st_dev == st.st_dev &&
              fs.st_ino == st.st_ino && fs.st_nlink == 1 && fs.st_uid == ds.st_uid;
    if (d >= 0)
        close(d);
    return in;
}

struct StartLock {
    explicit StartLock(const UpdEnv& env) : fd(::open(env.start_reg.c_str(), O_RDONLY | O_CLOEXEC))
    {
        for (int i = 0; fd >= 0 && !held && i < 100; i++) {
            held = flock(fd, LOCK_EX | LOCK_NB) == 0;
            if (!held)
                usleep(20000);
        }
    }
    ~StartLock()
    {
        if (fd >= 0)
            close(fd);
    }
    StartLock(const StartLock&) = delete;
    StartLock& operator=(const StartLock&) = delete;
    int fd;
    bool held = false;
};

}

bool pmic_put(const UpdEnv& env, const std::string& s)
{
    int fd = ::open(env.start_reg.c_str(), O_WRONLY | O_CLOEXEC);
    bool ok = fd >= 0 && write(fd, s.data(), s.size()) == (ssize_t)s.size();
    if (fd >= 0)
        close(fd);
    return ok;
}

bool pmic_get(const UpdEnv& env, const char* at, uint32_t& v, std::string& raw)
{
    raw = pmic_put(env, std::string(at) + "\n") ? read_text(env.start_reg) : "";
    if (raw.size() != 5 || raw.back() != '\n' || raw.find_first_not_of("0123456789ABCDEF") != 4)
        return false;
    raw.pop_back();
    v = (uint32_t)strtoul(raw.c_str(), nullptr, 16);
    return true;
}

bool start_get(const UpdEnv& env, uint32_t& v)
{
    std::string raw;
    uint32_t key = 0;
    return pmic_get(env, "8028", key, raw) && key == 0xa357 && pmic_get(env, "802c", v, raw) && v != key;
}

std::string nwa_form(const UpdEnv& env)
{
    struct Known {
        const char* at;
        uint32_t value;
    };
    StartLock lock(env);
    if (!lock.held)
        return "start bits busy";
    std::string seen;
    bool ok = false;
    for (int i = 0; i < 3 && !ok; i++) {
        if (i)
            usleep(20000);
        ok = true;
        seen.clear();
        for (const Known& k : {Known{"8028", 0xa357}, Known{"8036", 0x9136}, Known{"802c", UINT32_MAX}}) {
            uint32_t v = 0;
            std::string raw;
            char back[12];
            bool read = pmic_get(env, k.at, v, raw);
            snprintf(back, sizeof back, "%04X", v);
            ok = ok && read && raw == back && (k.value == UINT32_MAX || v == k.value);
            seen += seen.empty() ? "" : ", ";
            seen += std::string(k.at) + " '" + raw + "' as " + std::to_string(v) + " decimal";
        }
    }
    fprintf(stderr, "funeos-update: start bits: %s%s\n", seen.c_str(), ok ? "" : ", not the known form");
    return ok ? "" : "layout: start bits not in the known form";
}

std::string nwa_once(const UpdEnv& env, bool set)
{
    constexpr uint32_t kOnce = 0x10, kStarts = 0x2030;
    if constexpr (!kNw)
        return "";
    StartLock lock(env);
    if (!lock.held)
        return "start bits busy";
    uint32_t v = 0;
    if (!start_get(env, v))
        return "start bits not read";
    const uint32_t want = set ? kOnce : 0;
    for (int i = 0; (v & kStarts) != want && i < 3; i++) {
        char s[16];
        snprintf(s, sizeof s, "802c %x\n", (v & ~kStarts) | want);
        if (!pmic_put(env, s) || !pmic_put(env, "803c 1\n"))
            return "start bits not written";
        usleep(100000);
        if (!start_get(env, v))
            return "start bits not read back";
    }
    if ((v & kStarts) == want)
        return "";
    char s[64];
    snprintf(s, sizeof s, "start bits read 0x%04X, want 0x%04X", v & kStarts, want);
    return s;
}

const char kSonyDiffers[] = "differs from its sum";

std::string nwa_sony_file(const UpdEnv& env) { return dir_of(env.data_dir) + "/sony/recovery.img"; }

int nwa_sony_open(const UpdEnv& env, uint8_t* sha, std::string& why)
{
    const std::string path = nwa_sony_file(env);
    struct stat st;
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        why = errno == ENOENT ? "not saved" : std::string("not read: ") + strerror(errno);
        return -1;
    }
    std::vector<uint8_t> buf(kChunk);
    Md5 m;
    sig::Sha256 h;
    bool read = fstat(fd, &st) == 0, ok = read && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
                                          !(st.st_mode & 077) && (uint64_t)st.st_size == kNwaRecoveryBytes;
    for (uint64_t at = 0; ok && read && at < kNwaRecoveryBytes; at += kChunk) {
        read = pread(fd, buf.data(), kChunk, (off_t)at) == (ssize_t)kChunk;
        if (read) {
            m.update(buf.data(), kChunk);
            h.add(buf.data(), kChunk);
            upt_worked();
        }
    }
    if (ok && read && read_text(path + ".md5").substr(0, 32) == m.hex()) {
        h.end(sha);
        return fd;
    }
    why = read ? kSonyDiffers : "not read";
    close(fd);
    return -1;
}

std::string nwa_sony_back(const UpdEnv& env)
{
    if constexpr (!kNw)
        return "not on this board";
    uint8_t sha[32];
    auto busy = [&env]() -> std::string {
        uint8_t s[kMiscSector];
        UpdRecord r;
        if (env.misc.empty() || sector_read(env.misc, s, env.io) != AbError::Ok)
            return "misc not read";
        bool set = std::any_of(s, s + kBcbCommandSize, [](uint8_t b) { return b != 0; });
        return set || rec_decode(s, r) != RecRead::None ? "an install is in progress" : "";
    };
    std::string why = busy();
    if (why.empty())
        why = nwa_form(env);
    if (why.empty())
        why = nwa_once(env, false);
    if (!why.empty())
        return why;
    std::string p9 = slot_part(env, "recovery", 0);
    if (p9.empty() || part_bytes(env, p9) != kNwaRecoveryBytes)
        return "recovery is not the size the layout names";
    int fd = nwa_sony_open(env, sha, why);
    if (fd < 0)
        return "sony's recovery " + why;
    why = busy();
    if (why.empty() && !part_put(fd, 0, p9, kNwaRecoveryBytes, sha, {}, env.io))
        why = "recovery not written";
    close(fd);
    return why;
}

bool nwa_text(const std::string& path, const UptHeader& head, std::string& text)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool read = fd >= 0 && entry_text(fd, head.e[upt_index("heads")], text);
    if (fd >= 0)
        close(fd);
    return read;
}

std::string nwa_running(const UpdEnv& env, const std::string& path, const UptHeader& head, uint64_t& seq,
                        const std::atomic<bool>* cancel)
{
    std::string text;
    return nwa_text(path, head, text) ? nwa_heads(env, text, seq, {}, {}, cancel) : "heads entry not read";
}

std::string nwa_fit(const UpdEnv& env, const std::string& path, const UptHeader& head)
{
    std::string text;
    bool texted = nwa_text(path, head, text);
    std::string w = nwa_own(head, text, texted);
    if (w.empty())
        w = nwa_layout(env);
    if (kNw && w.empty())
        w = nwa_form(env);
    if (w.empty()) {
        std::string m = nwa_model(env);
        w = m.empty() ? nwa_tee(env, head, {}) : "model: " + m;
    }
    return w;
}

bool upd_writer_put(const UpdEnv& env, const UpdWriter& writer, const std::string& dev,
                    const std::function<void()>& feed)
{
    const std::string menu = env.run_dir + kMenuMark;
    if (kRk && unlink(menu.c_str()) != 0 && errno != ENOENT)
        return false;
    if (!part_put(writer.fd, writer.at, dev, writer.size, writer.sha, feed, env.io, kRk ? kMiscSector : 0))
        return false;
    if (kRk && !write_atomic(menu, "\n", 1))
        fprintf(stderr, "funeos-update: %s not written\n", menu.c_str());
    return true;
}

std::string upd_arm(const UpdEnv& env, RecKind kind, const std::string& file,
                    const std::function<std::string(uint32_t)>& before, const UpdWriter* writer, bool older)
{
    int fs = 0;
    if constexpr (kAb) {
        AbConfig cfg;
        if (!ab_config(env.ab_conf, env.cmdline, cfg))
            return "no slot roles";
        fs = funeos_slot(cfg);
        if (fs < 0 || fs != cfg.own)
            return "not on the funeos slot";
    }
    if (env.misc.empty())
        return "no misc partition";
    AbError e = AbError::Ok;
    if constexpr (kAb) {
        uint8_t ab[kAbSize];
        e = ab_read(env.misc, ab, env.io);
        if (e != AbError::Ok)
            return std::string("a/b data: ") + ab_error_name(e);
        AbSlot own = ab_slot(ab, fs);
        if (!env.recovery && own.tries < kArmTriesMin)
            return std::to_string(own.tries) + " boot tries left, want " + std::to_string(kArmTriesMin);
    } else if (!writer || writer->fd < 0) {
        return "no writer";
    } else if (file != env.data_dir + "/" + board::kUpdateFile) {
        return "file not in " + env.data_dir;
    } else {
        std::string w = nwa_layout(env);
        if (kNw && w.empty())
            w = nwa_form(env);
        if (kNw && w.empty())
            w = nwa_once(env, false);
        if (!w.empty()) {
            uint8_t s[kMiscSector];
            UpdRecord left;
            if (kNw && sector_read(env.misc, s, env.io) == AbError::Ok && rec_decode(s, left) == RecRead::Mine &&
                left.state == RecState::Armed) {
                bcb_compose(s, BcbCommand::Clear);
                AbError c = sector_write(env.misc, s, env.io);
                if (c != AbError::Ok)
                    w += std::string(", misc: ") + ab_error_name(c);
            }
            return w;
        }
    }
    std::string name = base_of(file);
    if (name.empty() || name.size() >= kRecFile)
        return "bad file name";
    int fd = ::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0)
            close(fd);
        return "no file";
    }
    UpdRecord r;
    UptHeader h;
    const std::function<void()> step = [] { upt_worked(); };
    std::string inside;
    uint64_t body = kAb ? sig::fw_body(fd, (uint64_t)st.st_size, inside) : (uint64_t)st.st_size;
    UptError u = upt_scan(fd, body, h, r.file_sha, nullptr, [] { upt_worked(kUptScanCost); });
    std::string heads;
    bool texted = !kAb && u == UptError::Ok && entry_text(fd, h.e[upt_index("heads")], heads);
    close(fd);
    if (u != UptError::Ok)
        return std::string("container: ") + upt_error_name(u);
    uint32_t floor = env.own_seq;
    if constexpr (!kAb) {
        struct stat ss;
        if (lstat((file + ".sig").c_str(), &ss) != 0)
            return "no file";
        uint32_t top = std::max(env.own_seq, env.image_seq);
        bool again = kRk && env.recovery;
        if (!again && top == UINT32_MAX)
            return instwords::kOlder;
        floor = again ? top : top + 1;
    }
    UptSig sg;
    if (upt_sig(file + ".sig", inside, r.file_sha, body, h.seq, older ? 0 : floor, sg) != UptError::Ok)
        return "statement seq differs from the container";
    if (sg.sign == UptSign::Unsigned)
        return "unsigned, " + sg.why;
    if (sg.sign == UptSign::Older)
        return instwords::kOlder;
    if (!env.version.empty() && sg.version != env.version)
        return "another version";
    if (upt_computer_only(sg.seq))
        return "older";
    bool back = (kRk && env.recovery) || (older && sg.seq < floor);
    if (back)
        floor = sg.seq;
    if (env.recovery && sg.sign == UptSign::TestSigned && !env.test_ok)
        return "unsigned, test key on a release unit";
    int pick = 0;
    if constexpr (kAb) {
        std::string dtbo = slot_part(env, "dtbo", fs);
        if (dtbo.empty())
            return "no dtbo partition";
        pick = upt_pick(h, [&](uint64_t n, uint8_t* sha) { return part_sha(dtbo, n, sha, {}, env.io); },
                        read_text(env.model));
        if (pick < 0)
            return "model: dtbo" + slot_suffix(fs) + " equals no dtbo entry and " + env.model +
                   " names no known model";
    } else {
        if (sg.sign == UptSign::TestSigned && !env.test_ok)
            return "unsigned, test key on a release unit";
        std::string m = nwa_model(env);
        if (!m.empty())
            return "model: " + m;
        if constexpr (kRk) {
            std::string w = !back          ? arm_heads(env, file, h, heads, texted, step)
                            : !texted      ? "heads entry not read"
                            : env.recovery ? rk_own(file, h, heads, *writer)
                                           : rk_back(file, h, heads, writer->fw);
            if (back && !w.empty())
                w = "heads: " + w;
            if (w.empty())
                w = rk_logo(h);
            if (!w.empty())
                return w;
        }
    }
    for (size_t i = 0; i < kRecEntries; i++) {
        const UptEntry& c = h.e[kRk ? rk_entry(i) : kAb ? upt_entry(i, (size_t)pick) : upt_index(board::kRecNames[i])];
        std::string dev = slot_part(env, board::kRecNames[i], fs);
        if (dev.empty())
            return std::string("no ") + board::kRecNames[i] + " partition";
        if (c.full > part_bytes(env, dev))
            return std::string(board::kRecNames[i]) + " above its partition";
        r.e[i].name = board::kRecNames[i];
        r.e[i].size = c.full;
        memcpy(r.e[i].sha, c.full_sha, 32);
    }
    if (kAb && !part_sha(slot_part(env, "boot", fs), r.e[kRecEntries - 1].size, r.boot_before, {}, env.io))
        return "boot not read";
    if constexpr (kRk) {
        if (!part_sha(slot_part(env, "boot", fs), r.e[kRecBoot].size, r.boot_before, step, env.io))
            return "boot not read";
    }
    uint64_t n = 0;
    if (kAb && body_of(env.data_dir + "/" + name, n, inside) && n == body)
        r.source |= kRecData;
    if (!kAb && staged(env, st))
        r.source |= kRecData;
    if (kAb && !env.card_root.empty() && body_of(env.card_root + "/" + name, n, inside) && n == body)
        r.source |= kRecCard;
    if (!r.source)
        return kAb ? "file not in " + env.data_dir + " or on the card" : "file not in " + env.data_dir;
    if constexpr (kNw) {
        std::string w = nwa_own(h, heads, texted);
        if (w.empty() && !back)
            w = arm_heads(env, file, h, heads, texted, step);
        if (w.empty())
            w = nwa_tee(env, h, step);
        if (!w.empty())
            return w;
    }
    if (back)
        r.source |= kRecOlder;
    r.kind = kind;
    r.target = (uint8_t)fs;
    r.file_size = body;
    r.seq = h.seq;
    r.floor = floor;
    r.file = name;
    if (before) {
        std::string w = before(h.seq);
        if (!w.empty())
            return w;
    }
    uint8_t s[kMiscSector];
    if constexpr (!kAb) {
        e = sector_read(env.misc, s, env.io);
        if (e != AbError::Ok)
            return std::string("misc: ") + ab_error_name(e);
        if constexpr (kRk) {
            std::string w = rk_misc_rest(env, s);
            if (!w.empty())
                return w;
        }
        if (std::any_of(s, s + kBcbCommandSize, [](uint8_t b) { return b != 0; })) {
            bcb_compose(s, BcbCommand::Clear);
            e = sector_write(env.misc, s, env.io);
            if (e != AbError::Ok)
                return std::string("misc clear: ") + ab_error_name(e);
        }
        std::string p9 = slot_part(env, "recovery", fs);
        if (p9.empty())
            return "no recovery partition";
        if (writer->size > part_bytes(env, p9))
            return "writer above its partition";
        uint8_t got[32];
        bool kept = part_sha(p9, writer->size, got, step, env.io) && memcmp(got, writer->sha, 32) == 0;
        if (!kept && env.recovery)
            return "recovery read twice, not the same";
        if (!kept && !upd_writer_put(env, *writer, p9, step))
            return "recovery not written";
    }
    if constexpr (kRk || kNw) {
        bcb_compose(s, BcbCommand::Clear, "", &r);
        e = sector_write(env.misc, s, env.io);
        if (e != AbError::Ok)
            return std::string("misc: ") + ab_error_name(e);
        std::string w = kNw ? nwa_once(env, true) : "";
        if (!w.empty()) {
            std::string left = upd_disarm(env);
            if (!left.empty())
                w += ", undo: " + left;
        }
        return w;
    }
    UpdRecord was;
    if (kAb && env.recovery && sector_read(env.misc, s, env.io) == AbError::Ok &&
        rec_decode(s, was) == RecRead::Mine && was.kind == RecKind::Update && was.state == RecState::Writing &&
        was.target == r.target) {
        r.state = RecState::Writing;
        r.stage = rec_stage(0);
    }
    bcb_compose(s, BcbCommand::Recovery, "", &r);
    e = sector_write(env.misc, s, env.io);
    return e == AbError::Ok ? "" : std::string("misc: ") + ab_error_name(e);
}

std::string upd_disarm(const UpdEnv& env)
{
    if (env.misc.empty())
        return "no misc partition";
    uint8_t s[kMiscSector];
    AbError e = sector_read(env.misc, s, env.io);
    if (e != AbError::Ok) {
        std::string w = nwa_once(env, false);
        return std::string("misc: ") + ab_error_name(e) + (w.empty() ? "" : ", " + w);
    }
    UpdRecord r;
    RecRead got = rec_decode(s, r);
    if (got == RecRead::None)
        return nwa_once(env, false);
    if (got != RecRead::Mine || r.kind != RecKind::Update)
        return "";
    if (r.state != RecState::Armed)
        return "the install has begun";
    std::string w = nwa_once(env, false);
    bcb_compose(s, BcbCommand::Clear);
    e = sector_write(env.misc, s, env.io);
    if (e != AbError::Ok)
        w += std::string(w.empty() ? "misc: " : ", misc: ") + ab_error_name(e);
    return w;
}

namespace {

inline bool early_late(const UpdEnv& env, std::string& word, std::string& why)
{
    std::string m;
    for (const char* f : {"/funeos-writer.late", "/funeos.booted"})
        if (m.empty() && access((env.run_dir + f).c_str(), F_OK) == 0)
            m = env.run_dir + f;
    if (m.empty())
        return false;
    word.clear();
    why += ", " + m + " is there, the boot went on without this step: no misc or result written";
    return true;
}

}

Early upd_early(const UpdEnv& env, std::string& word, std::string& why,
                const std::function<std::string(const std::string&)>& before)
{
    word.clear();
    why.clear();
    if (env.misc.empty()) {
        why = "no misc partition";
        return Early::Nothing;
    }
    uint8_t s[kMiscSector];
    AbError e = sector_read(env.misc, s, env.io);
    if (e != AbError::Ok) {
        why = std::string("misc: ") + ab_error_name(e);
        return Early::Nothing;
    }
    UpdRecord r;
    RecRead rd = rec_decode(s, r);
    AbConfig cfg;
    int fs = !kAb ? 0 : ab_config(env.ab_conf, env.cmdline, cfg) ? funeos_slot(cfg) : -1;
    uint8_t clear[kMiscSector];
    bcb_compose(clear, BcbCommand::Clear);
    auto cleared = [&](const std::string& w, const std::string& what) {
        word = w;
        why = what;
        if constexpr (kRk) {
            if (early_late(env, word, why))
                return Early::Nothing;
        }
        AbError c = sector_write(env.misc, clear, env.io);
        if (c != AbError::Ok) {
            why += std::string(", misc: ") + ab_error_name(c);
            return Early::Nothing;
        }
        return Early::Cleared;
    };
    auto taken = [&](const std::string& w, const std::string& what) {
        if constexpr (kRk) {
            why = what;
            if (early_late(env, word, why))
                return Early::Nothing;
        }
        std::string left = before ? before(w) : std::string();
        if (left.empty())
            return cleared(w, what);
        why = what + ", " + left + ", kept";
        return Early::Nothing;
    };
    if (rd == RecRead::None) {
        if (bcb_crash(s) != BcbCrash::None)
            return cleared("", "crash entry cleared");
        if constexpr (kRk) {
            if (rec_magic(s))
                return cleared("", "a record of ours whose crc differs, cleared");
        }
        std::string w = bcb_result(s);
        if (w.empty())
            return Early::Nothing;
        return taken(w, "result " + w);
    }
    if (fs < 0) {
        why = "no funeos slot from ab.conf and the cmdline, record kept";
        return Early::Nothing;
    }
    if (rd == RecRead::Unknown || r.target != fs)
        return cleared("", rd == RecRead::Unknown ? "record version " + std::to_string(r.version) + " not known"
                                                  : "record for slot " + std::string(1, (char)('a' + r.target)));
    if (!kAb && r.kind != RecKind::Update)
        return cleared("", std::string(kind_name(r.kind)) + " record on a board with no a/b slots");
    auto rearm = [&](Early done) {
        memset(s, 0, kBcbCommandSize);
        memcpy(s, bcb_text(BcbCommand::Recovery), strlen(bcb_text(BcbCommand::Recovery)));
        AbError w = sector_write(env.misc, s, env.io);
        if (w != AbError::Ok) {
            why += std::string(", misc: ") + ab_error_name(w);
            return Early::Nothing;
        }
        return done;
    };
    if (r.kind == RecKind::Install) {
        if (cfg.self != SlotRole::Funeos) {
            why = "install record of the funeos slot, kept";
            return Early::Nothing;
        }
        uint8_t ab[kAbSize];
        bool have = ab_read(env.misc, ab, env.io) == AbError::Ok;
        AbSlot a = have ? ab_slot(ab, fs) : AbSlot{};
        why = "install record";
        if (have && !a.successful && a.tries <= kInstallTries) {
            std::string w;
            why += ", " + std::to_string(a.tries) + " boot tries left";
            if (upd_install_exit(env, w) == UpdExit::Done) {
                why += ", record cleared, funeos slot unbootable";
                return Early::Exited;
            }
            why += ", " + w;
            UpdRecord left;
            if (sector_read(env.misc, s, env.io) != AbError::Ok || rec_decode(s, left) != RecRead::Mine ||
                left.kind != RecKind::Install) {
                why += ", no record left, not re-armed";
                return Early::Nothing;
            }
        }
        bool chg = charger_boot(env.cmdline);
        why += chg ? ", charger mode, re-armed" : ", re-armed";
        return rearm(chg ? Early::Charge : Early::Rearm);
    }
    if (r.state == RecState::Armed) {
        bool set = kNw && std::any_of(s, s + kBcbCommandSize, [](uint8_t b) { return b != 0; });
        return cleared("interrupted", set ? "armed record, interrupted, its boot command set: LK did not take it"
                                          : "armed record, interrupted");
    }
    if constexpr (kNw || kRk) {
        bool all = true;
        for (size_t i = 0; all && i < kRecEntries; i++) {
            uint8_t sha[32];
            std::string dev = slot_part(env, board::kRecNames[i], fs);
            all = !dev.empty() && part_sha(dev, r.e[i].size, sha, {}, env.io) && memcmp(sha, r.e[i].sha, 32) == 0;
        }
        if (all)
            return taken("ok", "writing record, every part already the record's");
        if constexpr (kRk) {
            uint8_t boot[32];
            std::string dev = slot_part(env, "boot", fs);
            if (!dev.empty() && part_sha(dev, r.e[kRecBoot].size, boot, {}, env.io) &&
                memcmp(boot, r.boot_before, 32) == 0)
                return cleared("interrupted", "writing record, boot untouched, interrupted");
            if ((r.reserved[0] & kRecWriterHeld) || r.count <= r.reserved[1]) {
                word = "held";
                why = r.reserved[0] & kRecWriterHeld ? "writing record, held, kept"
                                                     : "writing record, no writer boot since the last re-arm, kept";
                early_late(env, word, why);
                return Early::Nothing;
            }
            why = "writing record, not re-armed";
            if (early_late(env, word, why))
                return Early::Nothing;
            r.reserved[1] = r.count;
            bcb_compose(s, BcbCommand::Clear, "", &r);
            e = sector_write(env.misc, s, env.io);
            if (e != AbError::Ok) {
                why = std::string("writing record, misc: ") + ab_error_name(e);
                return Early::Nothing;
            }
            why = "writing record, re-armed";
            return Early::Rearm;
        }
        why = "writing record, re-armed";
        word = "held";
        return rearm(Early::Rearm);
    }
    uint8_t boot[32];
    std::string dev = slot_part(env, "boot", fs);
    bool read = !dev.empty() && part_sha(dev, r.e[kRecEntries - 1].size, boot, {}, env.io);
    if (kAb && read && rec_stale(r, boot))
        return cleared("stale", "writing record, boot is neither image");
    why = read ? "writing record, re-armed" : "writing record, boot not read, re-armed";
    return rearm(Early::Rearm);
}

const char* rec_entry(const uint8_t* sector)
{
    UpdRecord r;
    RecRead rd = rec_decode(sector, r);
    if (rd == RecRead::Unknown)
        return "unknown";
    if (rd == RecRead::None && bcb_crash(sector) != BcbCrash::None)
        return bcb_crash_word(bcb_crash(sector));
    return rd == RecRead::Mine && r.kind == RecKind::Reflash ? "reflash" : "owner";
}

namespace {

const char* sign_word(UptSign s)
{
    return s == UptSign::Signed ? "signed" : s == UptSign::TestSigned ? "test signed" : s == UptSign::Older ? "older" : "unsigned";
}

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

bool touch(const std::string& p)
{
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    close(fd);
    return true;
}

class Engine {
public:
    Engine(const UpdEnv& env, const UpdHooks& h, std::string* why) : env_(env), h_(h), why_(why) {}
    UpdEnd run();
    UpdEnd pick();

private:
    void log(const std::string& s) const
    {
        if (h_.log)
            h_.log("funeos-update: " + s);
    }
    void feed() const
    {
        if (h_.feed)
            h_.feed();
    }
    void show(const std::string& status, bool writes = false, UpdKey key = UpdKey::Nothing, int cap = -1) const
    {
        if (h_.show)
            h_.show({status, key, writes, cap, env_.battery_min});
    }
    bool stop(const char* stage) const
    {
        if (!h_.stop || !h_.stop(stage))
            return false;
        log(std::string("debug stop at ") + stage);
        return true;
    }
    void say(const std::string& line) const { upd_install_say(env_, line); }
    UpdEnd refuse(const std::string& why) const
    {
        if (why_)
            *why_ = why;
        return UpdEnd::Install;
    }
    bool put(BcbCommand c, const std::string& word = "", bool rec = true);
    UpdEnd install_boot();
    UpdEnd install_exit(const std::string& why);
    UpdEnd clear(const std::string& word);
    UpdEnd keep(const std::string& word);
    UpdEnd hold(const std::string& why);
    UpdEnd told(const std::string& line);
    UpdEnd exit(const std::string& why);
    UpdEnd menu(const std::string& why);
    UpdEnd no_image(const std::string& why);
    UpdEnd finish();
    bool hash_slot(bool* equal, uint8_t* boot);
    bool battery(UpdEnd& end);
    bool source(std::string& why);
    bool fetch(uint8_t src);
    bool in_place();
    size_t entry(size_t i) const
    {
        if constexpr (kRk)
            return rk_entry(i);
        return kAb ? upt_entry(i, dtbo_) : upt_index(board::kRecNames[i]);
    }
    bool write_image(size_t i);
    bool write_system(size_t i);

    const UpdEnv& env_;
    const UpdHooks& h_;
    std::string* why_;
    UpdRecord r_;
    AbConfig cfg_;
    uint8_t ab_[kAbSize] = {};
    uint8_t boot_[32] = {}, parts_[kRecSlots][32] = {};
    bool have_ab_ = false, have_boot_ = false, have_parts_ = false, paged_ = false;
    int fs_ = -1;
    size_t dtbo_ = kUptDtbo;
    std::string copy_;
    UptHeader head_;
};

bool Engine::put(BcbCommand c, const std::string& word, bool rec)
{
    uint8_t s[kMiscSector];
    if (kRk || (kNw && r_.state == RecState::Armed))
        c = BcbCommand::Clear;
    bcb_compose(s, c, word, rec ? &r_ : nullptr);
    AbError e = sector_write(env_.misc, s, env_.io);
    if (e != AbError::Ok)
        log(std::string("misc not written: ") + ab_error_name(e));
    return e == AbError::Ok;
}

UpdEnd Engine::install_boot()
{
    AbSlot a = ab_slot(ab_, fs_);
    if (r_.state == RecState::Writing && r_.count > kUpdBoots)
        return install_exit("tries");
    if (r_.state == RecState::Writing) {
        say(std::string(instwords::kWriting) + " 1 of " + std::to_string(kRecEntries));
        return UpdEnd::Install;
    }
    if (!a.successful && a.tries <= kInstallTries)
        return install_exit(std::to_string(a.tries) + " boot tries left");
    say(r_.reserved[0] & kRecHoldDone ? "card checking" : instwords::kHold);
    return UpdEnd::Install;
}

UpdEnd Engine::install_exit(const std::string& why)
{
    std::string w;
    UpdExit x = upd_install_exit(env_, w);
    if (x != UpdExit::Done) {
        log("exit, " + why + ", " + w + ", record kept");
        return x == UpdExit::Failed ? UpdEnd::Stop : refuse(why + ", " + w);
    }
    log("exit, " + why + ", record cleared, funeos slot unbootable");
    say(std::string(instwords::kExit) + " " + why);
    show("restarting");
    stop("exit");
    return UpdEnd::Reboot;
}

UpdEnd Engine::clear(const std::string& word)
{
    if constexpr (kRk) {
        log("record cleared, res=" + word);
        std::string told = upt_result_text(word);
        if (!told.empty()) {
            show(told);
            if (h_.sleep_ms)
                h_.sleep_ms(kToldMs);
        }
        show("restarting");
        std::string w = rk_misc_rest(env_);
        if (!w.empty()) {
            log(w);
            return UpdEnd::Stop;
        }
        if (!put(BcbCommand::Clear, word, false))
            return UpdEnd::Stop;
        stop("clear");
        return UpdEnd::Reboot;
    }
    log("record cleared, res=" + word);
    show(kAb ? "restarting" : word == "ok" ? kUpdDone : "powering off");
    if (!put(BcbCommand::Clear, word, false))
        return UpdEnd::Stop;
    stop("clear");
    return kAb ? UpdEnd::Reboot : UpdEnd::PowerOff;
}

UpdEnd Engine::keep(const std::string& word)
{
    AbSlot a = ab_slot(ab_, fs_);
    if (kAb && r_.kind == RecKind::Update && have_ab_ && have_boot_ && memcmp(boot_, r_.boot_before, 32) == 0 &&
        (a.priority == 0 || (a.tries == 0 && !a.successful))) {
        AbError e = ab_write(env_.misc, fs_, AbEdit::Reset, env_.io);
        log(std::string("armed record, funeos slot untouched and not bootable, reset: ") + ab_error_name(e));
        if (e != AbError::Ok)
            return UpdEnd::Stop;
    }
    return clear(word);
}

UpdEnd Engine::told(const std::string& line)
{
    show(line);
    if (h_.sleep_ms)
        h_.sleep_ms(kToldMs);
    return UpdEnd::Menu;
}

UpdEnd Engine::hold(const std::string& why)
{
    log("held, " + why + ", command and record kept");
    if constexpr (kRk) {
        if (r_.count >= kUpdBoots) {
            r_.reserved[0] |= kRecWriterHeld;
            if (!put(BcbCommand::Clear))
                return UpdEnd::Stop;
        }
        return told(why == "nofile" || why == "size" || why == "write" ? upt_result_text(why) : kUpdCut);
    }
    show("powering off");
    return UpdEnd::PowerOff;
}

UpdEnd Engine::exit(const std::string& why)
{
    if constexpr (!kAb)
        return r_.state == RecState::Armed ? clear(why) : hold(why);
    if (r_.kind == RecKind::Update && r_.state == RecState::Writing && r_.stage == rec_stage(0) && have_boot_ &&
        memcmp(boot_, r_.boot_before, 32) == 0)
        return menu(why);
    if (have_ab_ && stock_bootable(ab_, 1 - fs_)) {
        AbError e = ab_write(env_.misc, fs_, AbEdit::Unbootable, env_.io);
        log("exit, " + why + ", funeos slot unbootable: " + ab_error_name(e));
        if (e != AbError::Ok)
            return UpdEnd::Stop;
    } else {
        log("exit, " + why + ", the stock slot is not bootable, slots left as they are");
    }
    return clear(why);
}

UpdEnd Engine::menu(const std::string& why)
{
    r_.count = 0;
    if (!put(BcbCommand::Recovery))
        return UpdEnd::Stop;
    AbError e = ab_write(env_.misc, fs_, AbEdit::Refill, env_.io);
    log("exit, " + why + ", boot not written yet, record kept for the menu, tries refilled: " + ab_error_name(e));
    std::string mark = env_.run_dir + kUpdKept;
    if (!write_atomic(mark, why.data(), why.size()))
        log(mark + " not written");
    return paged_ ? UpdEnd::Stop : UpdEnd::Menu;
}

UpdEnd Engine::no_image(const std::string& why)
{
    log("no image: " + why);
    if (r_.state == RecState::Armed && r_.kind == RecKind::Update)
        return keep(why);
    return exit(why);
}

UpdEnd Engine::finish()
{
    if constexpr (kRk) {
        bool equal[kRecSlots] = {};
        uint8_t boot[32];
        if (!hash_slot(equal, boot))
            return hold("a part not read after the write");
        bool all = true;
        for (size_t i = 0; all && i < kRecEntries; i++)
            all = equal[i];
        return all ? clear("ok") : hold("a part differs from the record after the write");
    }
    if constexpr (!kAb)
        return clear("ok");
    r_.stage = kRecReset;
    show("finishing", true);
    if (!put(BcbCommand::Recovery))
        return UpdEnd::Stop;
    AbError e = ab_write(env_.misc, fs_, AbEdit::Reset, env_.io);
    if (e != AbError::Ok) {
        log(std::string("reset not written: ") + ab_error_name(e));
        return UpdEnd::Stop;
    }
    if (stop("reset"))
        return UpdEnd::Reboot;
    log("finished, funeos slot reset");
    UpdEnd end = clear("ok");
    if (r_.kind != RecKind::Install || end != UpdEnd::Reboot || !h_.start_screen)
        return end;
    std::string mark = env_.run_dir + "/funeos.writing";
    if (!write_atomic(mark, "", 0))
        log(mark + " not written");
    show("finishing", true);
    h_.start_screen();
    unlink(mark.c_str());
    return end;
}

bool Engine::hash_slot(bool* equal, uint8_t* boot)
{
    for (size_t i = 0; i < kRecEntries; i++) {
        std::string dev = slot_part(env_, board::kRecNames[i], fs_);
        uint8_t sha[32];
        if (dev.empty() || !part_sha(dev, r_.e[i].size, sha, h_.feed, env_.io)) {
            log(std::string(board::kRecNames[i]) + " partition not read");
            return false;
        }
        equal[i] = memcmp(sha, r_.e[i].sha, 32) == 0;
        memcpy(parts_[i], sha, 32);
        if (i == kRecBoot)
            memcpy(boot, sha, 32);
    }
    have_parts_ = true;
    return true;
}

bool Engine::battery(UpdEnd& end)
{
    int64_t t0 = h_.now_ms ? h_.now_ms() : 0;
    bool dark = false, inst = r_.kind == RecKind::Install;
    int shown = -2;
    for (;;) {
        feed();
        int cap = h_.capacity ? h_.capacity() : 100;
        bool chg = h_.charger && h_.charger();
        if (inst && !chg && cap >= 0 && cap < kInstallLowBattery) {
            log("battery " + std::to_string(cap) + "%, under " + std::to_string(kInstallLowBattery) +
                "% with no charger, back to the menu");
            end = refuse("battery under " + std::to_string(kInstallLowBattery) + "%");
            return false;
        }
        if (cap >= env_.battery_min || chg) {
            if (shown != -2)
                show(inst ? "checking the card" : "checking the update", r_.state == RecState::Writing && inst);
            return true;
        }
        if (shown == -2) {
            log("battery " + std::to_string(cap) + "%, waiting for " + std::to_string(env_.battery_min) +
                "% or a charger");
            if (!kAb && h_.power)
                h_.power();
        }
        if (cap != shown) {
            show("waiting for charge", r_.state == RecState::Writing,
                 inst                                  ? UpdKey::Back
                 : !kRk && r_.state == RecState::Armed ? UpdKey::Cancels
                                                       : UpdKey::PowersOff,
                 cap);
            if (inst)
                say("battery " + std::to_string(cap));
            shown = cap;
        }
        int64_t waited = (h_.now_ms ? h_.now_ms() : 0) - t0;
        bool key = h_.power && h_.power();
        if (key || waited >= env_.battery_wait_ms) {
            log(key ? "battery wait cancelled" : "battery wait timed out");
            if (inst) {
                end = refuse("battery under " + std::to_string(env_.battery_min) + "%");
                return false;
            }
            if (r_.state == RecState::Armed) {
                end = keep("battery");
                return false;
            }
            if constexpr (kRk) {
                if (r_.count >= kUpdBoots)
                    r_.reserved[0] |= kRecWriterHeld;
            } else if (kNw && r_.count > kUpdBoots) {
                show(kUpdPlug);
                end = UpdEnd::PowerOff;
                return false;
            } else if (r_.count > 0) {
                r_.count--;
            }
            if (kAb)
                log(std::string("tries refilled: ") + ab_error_name(ab_write(env_.misc, fs_, AbEdit::Refill, env_.io)));
            show(kUpdPlug);
            end = put(BcbCommand::Recovery) ? UpdEnd::PowerOff : UpdEnd::Stop;
            return false;
        }
        if (!dark && waited >= env_.screen_off_ms) {
            if (h_.screen_off)
                h_.screen_off();
            dark = true;
        }
        if (h_.sleep_ms)
            h_.sleep_ms(1000);
    }
}

enum class Copy { Ok, Unread, Unwritten };

Copy copy_file(const std::string& from, const std::string& to, sig::Sha256* h, uint64_t& total,
               const std::function<void()>& feed, uint64_t left = UINT64_MAX)
{
    int in = ::open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        return Copy::Unread;
    int out = ::unlink(to.c_str()) == 0 || errno == ENOENT
                  ? ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)
                  : -1;
    if (out < 0) {
        close(in);
        return Copy::Unwritten;
    }
    std::vector<uint8_t> buf(kChunk);
    Copy c = Copy::Ok;
    for (;;) {
        if (feed)
            feed();
        ssize_t n = read(in, buf.data(), (size_t)std::min<uint64_t>(buf.size(), left));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            if (n < 0)
                c = Copy::Unread;
            break;
        }
        if (write(out, buf.data(), (size_t)n) != n) {
            c = Copy::Unwritten;
            break;
        }
        if (h)
            h->add(buf.data(), (size_t)n);
        total += (uint64_t)n;
        left -= (uint64_t)n;
    }
    close(in);
    close(out);
    return c;
}

bool Engine::fetch(uint8_t src)
{
    const char* name = src == kRecData ? "data" : "card";
    std::string root;
    if (!h_.mount || !h_.mount(src, root)) {
        log(std::string(name) + " not mounted");
        return false;
    }
    std::string from = (src == kRecData ? root + kUpdDataRel : root) + "/" + r_.file;
    mkdirs(env_.tmp_dir);
    copy_ = env_.tmp_dir + "/" + r_.file;
    sig::Sha256 h;
    uint64_t total = 0, sig_bytes = 0, body = UINT64_MAX;
    std::string inside;
    body_of(from, body, inside);
    Copy c = copy_file(from, copy_, &h, total, h_.feed, body);
    bool gone = c == Copy::Unread && !exists(from);
    if (inside.empty() ? copy_file(from + ".sig", copy_ + ".sig", nullptr, sig_bytes, h_.feed) != Copy::Ok
                       : !write_atomic(copy_ + ".sig", inside.data(), inside.size(), "", 0600))
        unlink((copy_ + ".sig").c_str());
    if (h_.umount)
        h_.umount(src);
    uint8_t sha[32];
    h.end(sha);
    if (c == Copy::Unwritten)
        log(copy_ + " not written");
    else if (c == Copy::Unread)
        log(std::string(name) + (gone ? " copy missing, " : " copy not read, ") + from);
    else if (total != r_.file_size || memcmp(sha, r_.file_sha, 32) != 0)
        log(std::string(name) + " copy differs from the record");
    else if (src == kRecData && (r_.source & kRecCard) && !exists(copy_ + ".sig"))
        log("data copy has no signature");
    else
        return true;
    unlink(copy_.c_str());
    return false;
}

bool Engine::in_place()
{
    std::string root;
    if (!h_.mount || !h_.mount(kRecData, root)) {
        log("data not mounted");
        return false;
    }
    copy_ = root + kUpdDataRel + "/" + r_.file;
    uint64_t n = 0;
    if (size_of(copy_, n) && n == r_.file_size)
        return true;
    log(exists(copy_) ? copy_ + " differs in size from the record" : copy_ + " missing");
    return false;
}

bool Engine::source(std::string& why)
{
    uint64_t avail = h_.mem_available ? h_.mem_available() : UINT64_MAX;
    if (r_.file_size > kUptBoard.total || (kAb && r_.file_size > avail)) {
        why = "size";
        return false;
    }
    bool got = false;
    for (uint8_t src : {kRecData, kRecCard})
        if ((r_.source & src) && !got)
            got = kAb ? fetch(src) : src == kRecData && in_place();
    if (!got) {
        why = !kAb && exists(copy_) ? "size" : "nofile";
        return false;
    }
    int fd = ::open(copy_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    uint8_t sha[32];
    UptError e = fd >= 0 ? upt_scan(fd, r_.file_size, head_, sha, nullptr, h_.feed) : UptError::Io;
    std::string heads;
    bool texted = !kAb && e == UptError::Ok && entry_text(fd, head_.e[upt_index("heads")], heads);
    if (fd >= 0)
        close(fd);
    if (e != UptError::Ok) {
        log(std::string("container: ") + upt_error_name(e));
        why = "size";
        return false;
    }
    if (!kAb && memcmp(sha, r_.file_sha, 32) != 0) {
        log(copy_ + " differs from the record");
        why = "size";
        return false;
    }
    if (head_.seq != r_.seq) {
        why = "seq";
        return false;
    }
    if (r_.floor > UINT32_MAX) {
        log("record floor " + std::to_string(r_.floor) + " above any statement seq");
        why = "seq";
        return false;
    }
    uint32_t floor = (uint32_t)r_.floor;
    bool back = r_.source & kRecOlder, begun = kNw && r_.state == RecState::Writing;
    if constexpr (kNw || kRk) {
        if constexpr (kNw) {
            std::string m = begun ? "" : nwa_model(env_);
            if (!m.empty()) {
                log("model: " + m);
                why = "model";
                return false;
            }
            m = nwa_own(head_, heads, texted);
            if (!m.empty()) {
                log(m);
                why = "size";
                return false;
            }
        }
        std::string w;
        if (r_.state == RecState::Writing || back) {
            log(std::string(back ? "older, the record's boot and floor" : "writing, the staged file is the record's") +
                ", heads not checked, floor " + std::to_string(floor));
            if constexpr (kRk)
                w = texted ? rk_boot(copy_, head_, heads, r_.e[kRecBoot].sha) : "heads entry not read";
        } else {
            uint64_t at = 0;
            std::vector<std::pair<std::string, std::string>> seen;
            for (size_t i = 0; have_parts_ && i < kRecEntries; i++)
                seen.push_back({std::string(board::kRecNames[i]) + " " + std::to_string(r_.e[i].size),
                                hex_str(parts_[i], 32)});
            w = texted ? board_heads(env_, copy_, head_, heads, at, h_.feed, seen) : "heads entry not read";
            if (w.empty() && at >= UINT32_MAX)
                w = "heads row seq " + std::to_string(at) + " above any statement seq";
            if (w.empty())
                floor = std::max(floor, (uint32_t)at + 1);
        }
        if (!w.empty()) {
            log("heads: " + w);
            why = "heads";
            return false;
        }
        if (!back)
            floor = std::max(floor, env_.own_seq == UINT32_MAX ? UINT32_MAX : env_.own_seq + 1);
    }
    if (!back && cfg_.self == SlotRole::Funeos && cfg_.own == fs_)
        floor = std::max(floor, env_.own_seq);
    UptSig sg;
    UptError se = begun ? UptError::Ok : upt_sig(copy_ + ".sig", {}, sha, r_.file_size, head_.seq, floor, sg);
    if (se != UptError::Ok || (!begun && sg.sign == UptSign::Older)) {
        log("statement seq " + std::to_string(sg.seq) + ", floor " + std::to_string(floor));
        why = "seq";
        return false;
    }
    if (!begun && (sg.sign == UptSign::Unsigned || (sg.sign == UptSign::TestSigned && !env_.test_ok))) {
        log(std::string("statement ") + sign_word(sg.sign) + ", own seq " + std::to_string(env_.own_seq));
        why = "badsig";
        return false;
    }
    const UptEntry& d4 = head_.e[kUptDtbo004];
    dtbo_ = kAb && d4.size == r_.e[1].size && memcmp(d4.sha, r_.e[1].sha, 32) == 0 ? kUptDtbo004 : kUptDtbo;
    for (size_t i = 0; i < kRecEntries; i++) {
        const UptEntry& c = head_.e[entry(i)];
        if (c.full != r_.e[i].size || memcmp(c.full_sha, r_.e[i].sha, 32) != 0 ||
            c.full > part_bytes(env_, slot_part(env_, board::kRecNames[i], fs_))) {
            log("entry " + c.name + " differs from the record or its partition");
            why = "size";
            return false;
        }
    }
    if constexpr (kNw) {
        std::string w = begun ? "" : nwa_tee(env_, head_, h_.feed);
        if (!w.empty()) {
            log(w);
            why = "tee";
            return false;
        }
    }
    log("container checked, seq " + std::to_string(head_.seq) + ", " +
        (begun ? "the record's, statement, model and tee as before the first write" : sign_word(sg.sign)) +
        (kAb ? ", dtbo from entry " + head_.e[dtbo_].name : std::string()));
    return true;
}

bool Engine::write_image(size_t i)
{
    if constexpr (kRk)
        return write_system(i);
    std::string dev = slot_part(env_, board::kRecNames[i], fs_), mark = env_.run_dir + "/funeos.writing";
    const UptEntry& e = head_.e[entry(i)];
    if (!touch(mark))
        log("funeos.writing not written");
    for (int attempt = 0; attempt < 2; attempt++) {
        int in = ::open(copy_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        bool ok = part_put(in, e.off, dev, e.size, e.sha, h_.feed, env_.io);
        if (in >= 0)
            close(in);
        if (ok) {
            log(std::string(board::kRecNames[i]) + " written and read back");
            unlink(mark.c_str());
            return true;
        }
        log(std::string(board::kRecNames[i]) + (attempt ? " differs again" : " differs after the write, rewriting"));
    }
    unlink(mark.c_str());
    return false;
}

bool Engine::write_system(size_t i)
{
    std::string dev = slot_part(env_, board::kRecNames[i], fs_), mark = env_.run_dir + "/funeos.writing";
    const UptEntry& e = head_.e[entry(i)];
    size_t head = (size_t)std::min<uint64_t>(kChunk, e.full), lead = std::min<size_t>(kAb ? kMiscSector : 4096, head);
    if constexpr (kRk) {
        if (i == kRecBoot)
            lead = std::min<size_t>(kMiscSector, head);
    }
    std::vector<uint8_t> buf(kChunk), zero(kChunk, 0);
    if (!touch(mark))
        log("funeos.writing not written");
    for (int attempt = 0; attempt < 2; attempt++) {
        int in = ::open(copy_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        int out = in >= 0 ? env_.io.open(dev.c_str(), O_WRONLY | O_CLOEXEC | (kAb ? 0 : O_EXCL)) : -1;
        auto put_at = [&](const uint8_t* p, size_t n, uint64_t at) {
            feed();
            return n == 0 || (env_.io.write(out, p, n, (off_t)at) == (ssize_t)n && env_.io.sync(out) == 0);
        };
        auto from = [&](uint64_t at, uint8_t* p, size_t n) { return pread(in, p, n, (off_t)at) == (ssize_t)n; };
        UptData data;
        auto get = [&](uint64_t at, size_t n) {
            if constexpr (kNw)
                return data.get(at, buf.data(), n);
            else
                return from(e.off + at, buf.data(), n);
        };
        sig::Sha256 body;
        bool ok = in >= 0 && out >= 0;
        if constexpr (kNw)
            ok = ok && data.open(e, from);
        ok = ok && put_at(zero.data(), lead, 0) && put_at(zero.data(), head - lead, lead);
        for (uint64_t at = head; ok && at < e.full;) {
            size_t n = (size_t)std::min<uint64_t>(kChunk, e.full - at);
            ok = get(at, n) && put_at(buf.data(), n, at);
            body.add(buf.data(), n);
            at += n;
        }
        uint8_t want[32], got[32];
        body.end(want);
        ok = ok && (e.full == head ||
                    (range_sha(dev, head, e.full - head, got, h_.feed, env_.io) && memcmp(want, got, 32) == 0));
        bool headed = ok;
        if constexpr (kRk) {
            ok = ok && get(0, head) && put_at(buf.data() + lead, head - lead, lead);
            if (ok)
                sig::sha256(buf.data() + lead, head - lead, want);
            ok = ok && range_sha(dev, lead, head - lead, got, h_.feed, env_.io) && memcmp(want, got, 32) == 0 &&
                 put_at(buf.data(), lead, 0) && part_sha(dev, e.full, got, h_.feed, env_.io) &&
                 memcmp(got, e.full_sha, 32) == 0;
        } else {
            ok = ok && get(0, head) && put_at(buf.data() + lead, head - lead, lead) && put_at(buf.data(), lead, 0) &&
                 part_sha(dev, e.full, got, h_.feed, env_.io) && memcmp(got, e.full_sha, 32) == 0;
        }
        if (!ok && headed && !put_at(zero.data(), lead, 0))
            log("system head not zeroed again");
        if (in >= 0)
            close(in);
        if (out >= 0)
            close(out);
        if (ok) {
            log("system written and read back, its head last");
            unlink(mark.c_str());
            return true;
        }
        log(attempt ? "system differs again" : "system differs after the write, rewriting");
    }
    unlink(mark.c_str());
    return false;
}

UpdEnd Engine::pick()
{
    uint8_t s[kMiscSector];
    std::string w;
    if (install_record(env_, s, r_, fs_, w) != Have::Yes)
        return refuse(w);
    ab_config(env_.ab_conf, env_.cmdline, cfg_);
    if (r_.state == RecState::Armed) {
        AbError e = ab_write(env_.misc, fs_, AbEdit::Refill, env_.io);
        if (e != AbError::Ok) {
            log(std::string("install pick, a/b data not written: ") + ab_error_name(e));
            return refuse("boot setting not saved");
        }
        r_.count = 0;
        if (!put(BcbCommand::Recovery))
            return refuse("boot setting not saved");
        log("install picked, funeos slot refilled, count 0");
    } else {
        log("install writing, resumed");
    }
    have_ab_ = ab_read(env_.misc, ab_, env_.io) == AbError::Ok;
    show("checking the card", r_.state == RecState::Writing);
    UpdEnd end = UpdEnd::Stop;
    if (!battery(end))
        return end;
    if (!source(w)) {
        log("card copy refused: " + w);
        return refuse(w == "nofile" ? "no a105.upt" : w == "seq" ? "file changed" : w == "badsig" ? "not signed"
                                                                                                   : "unreadable");
    }
    say("card ok");
    if (stop("copied"))
        return UpdEnd::Reboot;
    bool equal[kRecSlots] = {};
    if (!hash_slot(equal, boot_))
        return install_exit("write");
    have_boot_ = true;
    if (!equal[1] || !equal[2])
        return install_exit("computer writes differ");
    if (!equal[3])
        return install_exit("stale");
    if (equal[kRecSystem]) {
        log("system already the new image");
    } else {
        r_.state = RecState::Writing;
        r_.stage = rec_stage(kRecSystem);
        if (!put(BcbCommand::Recovery))
            return UpdEnd::Stop;
        show("writing 1 of " + std::to_string(kRecEntries), true);
        say(std::string(instwords::kWriting) + " 1 of " + std::to_string(kRecEntries));
        if (!write_system(kRecSystem))
            return install_exit("write");
        if (stop(board::kRecNames[kRecSystem]))
            return UpdEnd::Reboot;
    }
    r_.state = RecState::Writing;
    say(instwords::kFinishing);
    return finish();
}

UpdEnd Engine::run()
{
    if (env_.misc.empty())
        return UpdEnd::Menu;
    uint8_t s[kMiscSector];
    if (sector_read(env_.misc, s, env_.io) != AbError::Ok) {
        log("misc not read");
        return UpdEnd::Menu;
    }
    RecRead rd = rec_decode(s, r_);
    if (kAb && (rd == RecRead::None || !ab_config(env_.ab_conf, env_.cmdline, cfg_)))
        return UpdEnd::Menu;
    fs_ = kAb ? funeos_slot(cfg_) : 0;
    if (fs_ < 0)
        return UpdEnd::Menu;
    if (!kAb && rd == RecRead::None && rec_magic(s)) {
        log("held, a record of ours whose crc differs, command and record kept");
        if (kRk)
            return told(kUpdCut);
        show(kUpdComputer);
        return UpdEnd::PowerOff;
    }
    if (rd != RecRead::Mine || r_.target != fs_ || (!kAb && r_.kind != RecKind::Update)) {
        if (rd == RecRead::None)
            log("no record, command cleared");
        else if (rd == RecRead::Unknown)
            log("record version " + std::to_string(r_.version) + " not known, command cleared");
        else if (r_.target != fs_)
            log(std::string("record for slot ") + (char)('a' + r_.target) + ", funeos is slot " + (char)('a' + fs_) +
                ", command cleared");
        else
            log(std::string(kind_name(r_.kind)) + " record on a board with no a/b slots, command cleared");
        if constexpr (kRk) {
            std::string w = rk_misc_rest(env_);
            if (!w.empty())
                log(w);
            if (std::any_of(s, s + kBcbCommandSize, [](uint8_t b) { return b != 0; })) {
                memset(s, 0, kBcbCommandSize);
                AbError e = sector_write(env_.misc, s, env_.io);
                if (e != AbError::Ok)
                    log(std::string("misc not written: ") + ab_error_name(e));
            }
            return UpdEnd::Menu;
        }
        if (!kAb && nwa_fup(env_)) {
            log("nvp fup set or its table not read, no record of ours: a computer restores this unit");
            show(kUpdComputer);
        }
        memset(s, 0, kBcbCommandSize);
        return sector_write(env_.misc, s, env_.io) == AbError::Ok ? kAb ? UpdEnd::Reboot : UpdEnd::PowerOff
                                                                  : UpdEnd::Stop;
    }
    if (r_.kind == RecKind::Install && cfg_.self != SlotRole::Funeos) {
        log("install record of the funeos slot, command cleared");
        memset(s, 0, kBcbCommandSize);
        return sector_write(env_.misc, s, env_.io) == AbError::Ok ? UpdEnd::Reboot : UpdEnd::Stop;
    }
    if (h_.watchdog && h_.watchdog() && !touch(env_.run_dir + "/funeos.wdt"))
        log("watchdog marker not written");
    if (kAb && exists(env_.run_dir + kUpdKept)) {
        log("record kept, the menu");
        return UpdEnd::Menu;
    }
    std::string counted = env_.run_dir + "/funeos.counted";
    if (!exists(counted)) {
        touch(counted);
        bool counts = !kNw || r_.state != RecState::Writing || r_.count <= kUpdBoots;
        if (kAb || (counts && r_.count < UINT8_MAX))
            r_.count++;
        if constexpr (kRk) {
            uint8_t held = r_.reserved[0] & kRecWriterHeld ? kRecWriterTry : 0;
            r_.reserved[0] = (uint8_t)((r_.reserved[0] & ~(kRecWriterHeld | kRecWriterTry)) | held);
        }
        if (counts && !put(BcbCommand::Recovery))
            return UpdEnd::Stop;
        log(std::string(kind_name(r_.kind)) + " " + (r_.state == RecState::Armed ? "armed" : "writing") + " stage " +
            rec_stage_name(r_.stage) + ", boot " + std::to_string(r_.count) + " of " + std::to_string(kUpdBoots));
    }
    if (stop("count"))
        return UpdEnd::Reboot;
    AbError ae = ab_read(env_.misc, ab_, env_.io);
    have_ab_ = ae == AbError::Ok;
    if (r_.kind == RecKind::Install && r_.state == RecState::Armed && !have_ab_) {
        log(std::string("install armed, a/b data not read: ") + ab_error_name(ae));
        return refuse("boot setting unreadable");
    }
    if (r_.kind == RecKind::Install)
        return install_boot();
    bool equal[kRecSlots] = {};
    uint8_t boot[32] = {};
    if constexpr (kNw)
        show("checking the update", r_.state == RecState::Writing);
    if (!hash_slot(equal, boot)) {
        if (r_.state == RecState::Armed)
            return clear("write");
        if constexpr (!kNw)
            return exit("write");
        log("writing, a part that does not read is written again");
    }
    memcpy(boot_, boot, 32);
    have_boot_ = true;
    if constexpr (kRk) {
        bool all = true;
        for (size_t i = 0; i < kRecEntries; i++)
            all = all && equal[i];
        if (all)
            return clear("ok");
    }
    if (r_.state == RecState::Writing && std::all_of(equal, equal + kRecEntries, [](bool e) { return e; }))
        return finish();
    if (kAb && rec_stale(r_, boot))
        return clear("stale");
    if (kAb && r_.count > kUpdBoots)
        return r_.state == RecState::Armed ? keep("tries") : exit("tries");
    if constexpr (kRk) {
        if (r_.count > kUpdBoots && !(r_.reserved[0] & kRecWriterTry)) {
            log("boot " + std::to_string(r_.count) + " past " + std::to_string(kUpdBoots) + " with no held mark");
            return hold("no try after a cut");
        }
    }
    if (h_.page) {
        h_.page();
        paged_ = true;
    }
    show("checking the update", r_.state == RecState::Writing);
    UpdEnd end = UpdEnd::Stop;
    if (!battery(end))
        return end;
    std::string why;
    if (!source(why))
        return no_image(why);
    if (stop("copied"))
        return UpdEnd::Reboot;
    if constexpr (kRk) {
        r_.state = RecState::Writing;
        if (!put(BcbCommand::Clear))
            return UpdEnd::Stop;
        std::string w = rk_zero_head(env_);
        if (!w.empty())
            return hold(w);
        equal[kRecBoot] = false;
        log("writing set, boot header zeroed");
    }
    for (size_t i = 0; i < kRecEntries; i++) {
        if (kAb && i == 1 && !(equal[1] && equal[2] && equal[3]) && have_ab_ && stock_bootable(ab_, 1 - fs_)) {
            r_.state = RecState::Writing;
            r_.stage = rec_stage(equal[1] ? equal[2] ? 3 : 2 : 1);
            if (!put(BcbCommand::Recovery))
                return UpdEnd::Stop;
            AbError e = ab_write(env_.misc, fs_, AbEdit::Unbootable, env_.io);
            if (e != AbError::Ok) {
                log(std::string("funeos slot not set unbootable: ") + ab_error_name(e));
                return exit("write");
            }
            log("window: funeos slot unbootable while dtbo, vbmeta and boot are written");
            if (stop("window"))
                return UpdEnd::Reboot;
        }
        if (equal[i]) {
            log(std::string(board::kRecNames[i]) + " already the new image");
            continue;
        }
        r_.state = RecState::Writing;
        r_.stage = rec_stage(i);
        if (!put(BcbCommand::Recovery))
            return UpdEnd::Stop;
        show("writing " + std::to_string(i + 1) + " of " + std::to_string(kRecEntries), true);
        if (!(kAb || i != kRecSystem ? write_image(i) : write_system(i)))
            return exit("write");
        if (stop(board::kRecNames[i]))
            return UpdEnd::Reboot;
    }
    r_.state = RecState::Writing;
    return finish();
}

bool mount_part(const UpdEnv& env, const std::string& dev, const std::string& at, const char* type, const char* data,
                bool ro)
{
    mkdirs(at);
    return env.mount(dev.c_str(), at.c_str(), type, (ro ? MS_RDONLY : 0) | MS_NODEV | MS_NOSUID | MS_NOEXEC,
                     data) == 0;
}

bool card_in(const UpdEnv& env)
{
    const std::string disk = std::string("/") + board::kCardDisk;
    return read_text(env.sys_block + disk + "/device/type") == "SD\n" && exists(env.dev_dir + disk);
}

void card_say(const std::string& line)
{
    static std::mutex m;
    static std::string last;
    std::lock_guard<std::mutex> g(m);
    if (line == last)
        return;
    last = line;
    if (!line.empty())
        fprintf(stderr, "funeos-update: card layout: %s\n", line.c_str());
}

int card_volume(const std::string& node, FatVolume& v, uint8_t* first = nullptr, int* first_rc = nullptr)
{
    int f = ::open(node.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return -1;
    FatFdReader r(f);
    uint64_t size = 0;
    int rc = ioctl(f, BLKGETSIZE64, &size) == 0 ? fat_volume(r, size, &v) : kFatIo;
    if (first)
        *first_rc = r.read(0, first, 512);
    ::close(f);
    return rc;
}

bool card_note(const std::string& data, const FatVolume& v, bool closed)
{
    std::string path = data + "/fatcheck.vol", old = read_text(path);
    FatRecord r = fat_record(fat_line(old, v));
    if (r.cls.empty() || r.closed == (closed ? v.fp : ""))
        return true;
    r.closed = closed ? v.fp : "";
    std::string text = fat_put(old, v, fat_record_text(r));
    if (write_atomic(path, text.data(), text.size(), "", board::kDataMode))
        return true;
    fprintf(stderr, "funeos-update: %s not written: %s\n", path.c_str(), strerror(errno));
    return false;
}

std::string card_key(const std::string& node, FatVolume& v)
{
    int rc = card_volume(node, v);
    return rc == kFatClean ? node + " " + fat_vol(v.serial, v.total) : rc < 0 ? "-" : "";
}

std::string card_rw_why(const UpdEnv& env, const CardLayout& l, const std::string& data, bool sound, FatVolume& v,
                        int& rc)
{
    if (trim(read_text(env.sys_block + "/" + board::kCardDisk + "/ro")) == "1")
        return "card read only: write protected";
    if (board::kExfatReadOnly && l.fs == "exfat")
        return "card is exfat, read only";
    std::string node = env.dev_dir + "/" + l.node;
    uint8_t s[512];
    int e = 0;
    rc = card_volume(node, v, s, &e);
    if (rc < 0)
        return "card not read";
    std::string pend;
    FatFileStore store;
    int pe = store.get(data + "/fatfix.pend", &pend);
    std::vector<uint8_t> rec;
    read_file(data + "/fatcheck.vol", rec, 64 << 10);
    if (!sound && rc != kFatIo && rc != kFatNotChecked &&
        (rc != kFatClean || (pe && pe != ENOENT) ||
         fat_probe(v, std::string(rec.begin(), rec.end()), pe ? "" : pend) == kFatProbeCheck))
        return kCardCheckLine;
    if (rc == kFatIo)
        return "card not read";
    std::string fmt = data + "/format.pend",
                cid = trim(read_text(env.sys_block + "/" + board::kCardDisk + "/device/cid"));
    if (!exists(fmt) || cid.empty())
        return "";
    if (e)
        return "card not read";
    FatFmtLine line;
    int err = 0;
    switch (fat_fmt_gate(fmt, cid, fat_fmt_hash(s), &line, &err)) {
    case FatFmtGate::None:
    case FatFmtGate::Dropped:
        return "";
    case FatFmtGate::DropFailed:
        fprintf(stderr, "funeos-update: %s: the line of %s not dropped: %s\n", fmt.c_str(), cid.c_str(), strerror(err));
        return "";
    case FatFmtGate::Held:
        return "card format not finished";
    case FatFmtGate::Unread:
        break;
    }
    return "card format record not read";
}

bool card_mount(const UpdEnv& env, const std::string& at, std::string* again = nullptr, bool ro = true,
                const std::string& data = "", std::string* refused = nullptr, CardProof* proof = nullptr,
                const std::string& key = "")
{
    std::string disk = env.dev_dir + "/" + board::kCardDisk, why;
    int f = ::open(disk.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0) {
        card_say("open " + disk + ": " + strerror(errno));
        return false;
    }
    FatFdReader r(f);
    CardLayout l;
    int e = card_layout(r, env.sys_block, board::kCardDisk, &l, &why);
    ::close(f);
    if (e == EAGAIN && again) {
        *again = disk + " " + why;
        return false;
    }
    if (e) {
        card_say(disk + " " + why + ": " + strerror(e));
        return false;
    }
    card_say("");
    FatVolume v;
    int rc = kFatIo;
    std::string node = env.dev_dir + "/" + l.node, vol;
    std::string no = ro ? "" : card_rw_why(env, l, data, !key.empty(), v, rc);
    if (no.empty() && !ro && rc == kFatClean)
        vol = fat_vol(v.serial, v.total);
    if (no.empty() && !key.empty() && key != node + " " + vol)
        no = kLogsCardChanged;
    if (!no.empty()) {
        if (refused)
            *refused = no;
        return false;
    }
    const char* type = card_mount_type(l.fs);
    const char* names = strcmp(type, "vfat") == 0 ? "utf8" : "";
    if (!*type)
        return false;
    bool closed = !vol.empty() && fat_record(fat_line(read_text(data + "/fatcheck.vol"), v)).closed == v.fp;
    if (!ro && !card_note(data, v, false)) {
        if (refused)
            *refused = "data not read";
        return false;
    }
    if (!mount_part(env, node, at, type, names, ro)) {
        if (closed)
            card_note(data, v, true);
        return false;
    }
    if (vol.empty())
        return true;
    struct stat on, dev;
    FatVolume now;
    if (!card_in(env) || card_key(node, now) != node + " " + vol || stat(at.c_str(), &on) != 0 ||
        stat(node.c_str(), &dev) != 0 || on.st_dev != dev.st_rdev) {
        if (umount(at.c_str()) != 0)
            fprintf(stderr, "funeos-update: card not unmounted, %s\n", strerror(errno));
        if (refused)
            *refused = kLogsCardChanged;
        return false;
    }
    if (proof)
        *proof = {node, vol};
    return true;
}

std::string file_stamp(const std::string& path)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return "-";
    return std::to_string((long long)st.st_size) + "." + std::to_string((long long)st.st_mtime);
}

UpdCard card_file(const UpdEnv& env, const UpdRecord& r, const std::string& f, const std::function<bool()>& go)
{
    uint64_t n = 0;
    std::string inside;
    if (!body_of(f, n, inside))
        return access(f.c_str(), F_OK) == 0 ? UpdCard::Unreadable : UpdCard::NoFile;
    if (n != r.file_size || r.floor > UINT32_MAX)
        return UpdCard::Other;
    int fd = ::open(f.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return UpdCard::Unreadable;
    std::vector<uint8_t> buf(kChunk);
    sig::Sha256 h;
    bool ok = true;
    for (uint64_t left = n;;) {
        if (go && !go()) {
            ok = false;
            break;
        }
        ssize_t k = read(fd, buf.data(), (size_t)std::min<uint64_t>(buf.size(), left));
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0) {
            ok = k == 0;
            break;
        }
        h.add(buf.data(), (size_t)k);
        left -= (uint64_t)k;
    }
    close(fd);
    uint8_t sha[32];
    h.end(sha);
    if (!ok)
        return UpdCard::Unreadable;
    if (memcmp(sha, r.file_sha, 32) != 0)
        return UpdCard::Other;
    UptSig sg;
    uint32_t floor = r.source & kRecOlder ? (uint32_t)r.floor : std::max((uint32_t)r.floor, env.own_seq);
    if (upt_sig(f + ".sig", inside, sha, n, r.seq, floor, sg) != UptError::Ok ||
        sg.sign == UptSign::Older)
        return UpdCard::Other;
    return sg.sign == UptSign::Unsigned || (sg.sign == UptSign::TestSigned && !env.test_ok) ? UpdCard::NotSigned
                                                                                           : UpdCard::Ready;
}

std::string guid_text(const uint8_t* g)
{
    static const int order[] = {3, 2, 1, 0, -1, 5, 4, -1, 7, 6, -1, 8, 9, -1, 10, 11, 12, 13, 14, 15};
    std::string out;
    char hex[3];
    for (int i : order) {
        if (i < 0) {
            out += '-';
            continue;
        }
        snprintf(hex, sizeof hex, "%02x", g[i]);
        out += hex;
    }
    return out;
}

bool part_guid(const UpdEnv& env, const std::string& dev, std::string& out)
{
    std::string u = read_text(env.sys_block + "/" + base_of(dev) + "/uevent");
    size_t at = u.find("PARTN=");
    unsigned n = at == std::string::npos ? 0 : (unsigned)strtoul(u.c_str() + at + 6, nullptr, 10);
    int fd = n ? ::open((env.dev_dir + "/mmcblk2").c_str(), O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0)
        return false;
    uint8_t hdr[512], ent[128];
    bool ok = pread(fd, hdr, sizeof hdr, 512) == (ssize_t)sizeof hdr && !memcmp(hdr, "EFI PART", 8);
    uint64_t lba = 0;
    uint32_t size = 0;
    if (ok) {
        memcpy(&lba, hdr + 72, 8);
        memcpy(&size, hdr + 84, 4);
        ok = size >= 128 && size <= 4096 &&
             pread(fd, ent, sizeof ent, (off_t)(lba * 512 + (uint64_t)(n - 1) * size)) == (ssize_t)sizeof ent;
    }
    close(fd);
    if (ok)
        out = guid_text(ent + 16);
    return ok;
}

}

UpdEnd upd_run(const UpdEnv& env, const UpdHooks& h, std::string* why)
{
    Engine e(env, h, why);
    return e.run();
}

UpdEnd upd_pick(const UpdEnv& env, const UpdHooks& h, std::string& why)
{
    why.clear();
    Engine e(env, h, &why);
    return e.pick();
}

bool upd_install_read(const UpdEnv& env, UpdRecord& r)
{
    uint8_t s[kMiscSector];
    int fs = -1;
    std::string why;
    return install_record(env, s, r, fs, why) == Have::Yes;
}

UpdExit upd_install_exit(const UpdEnv& env, std::string& why)
{
    uint8_t s[kMiscSector], ab[kAbSize];
    UpdRecord r;
    int fs = -1;
    Have h = install_record(env, s, r, fs, why);
    if (h != Have::Yes)
        return h == Have::Io ? UpdExit::Failed : UpdExit::NoRecord;
    AbError e = ab_read(env.misc, ab, env.io);
    if (e != AbError::Ok) {
        why = failed(std::string("a/b data: ") + ab_error_name(e), "boot setting unreadable");
        return UpdExit::Failed;
    }
    if (!stock_bootable(ab, 1 - fs)) {
        why = "android cannot start";
        return UpdExit::NoAndroid;
    }
    uint8_t zero[kMiscSector] = {};
    e = sector_write(env.misc, zero, env.io);
    if (e == AbError::Ok)
        e = ab_write(env.misc, fs, AbEdit::Unbootable, env.io);
    if (e != AbError::Ok) {
        why = failed(std::string("misc: ") + ab_error_name(e), "boot setting not saved");
        return UpdExit::Failed;
    }
    return UpdExit::Done;
}

void upd_kept_off(const UpdEnv& env)
{
    uint8_t ab[kAbSize];
    AbConfig cfg;
    int fs = ab_config(env.ab_conf, env.cmdline, cfg) ? funeos_slot(cfg) : -1;
    if (fs < 0 || ab_read(env.misc, ab, env.io) != AbError::Ok || !stock_bootable(ab, 1 - fs))
        return;
    AbError e = ab_write(env.misc, fs, AbEdit::Unbootable, env.io);
    fprintf(stderr, "funeos-update: cut off update left, funeos slot unbootable: %s\n", ab_error_name(e));
}

int upd_early_rc(Early e) { return e == Early::Rearm || e == Early::Exited ? 10 : e == Early::Charge ? 11 : 0; }

int upd_exit_rc(UpdExit x)
{
    return x == UpdExit::Done ? 0 : x == UpdExit::NoRecord ? 2 : x == UpdExit::NoAndroid ? 3 : 1;
}

UpdCrash upd_crash(const UpdEnv& env, BcbCrash c, std::string& why)
{
    AbConfig cfg;
    if (!ab_config(env.ab_conf, env.cmdline, cfg)) {
        why = "no slot roles";
        return UpdCrash::Refused;
    }
    int fs = funeos_slot(cfg);
    if (fs < 0 || fs != cfg.own) {
        why = "not on the funeos slot";
        return UpdCrash::Refused;
    }
    if (env.misc.empty()) {
        why = "no misc partition";
        return UpdCrash::Failed;
    }
    uint8_t s[kMiscSector], ab[kAbSize];
    AbError e = sector_read(env.misc, s, env.io);
    if (e != AbError::Ok) {
        why = std::string("misc: ") + ab_error_name(e);
        return UpdCrash::Failed;
    }
    UpdRecord r;
    if (rec_decode(s, r) != RecRead::None) {
        why = "a record in misc, kept";
        return UpdCrash::Refused;
    }
    e = ab_read(env.misc, ab, env.io);
    if (e != AbError::Ok) {
        why = std::string("a/b data: ") + ab_error_name(e);
        return UpdCrash::Failed;
    }
    AbSlot own = ab_slot(ab, fs);
    if (!own.successful && own.tries == 0) {
        why = "0 boot tries left";
        return UpdCrash::NoTries;
    }
    bcb_crash_compose(s, c);
    e = sector_write(env.misc, s, env.io);
    if (e != AbError::Ok) {
        why = std::string("misc: ") + ab_error_name(e);
        return UpdCrash::Failed;
    }
    return UpdCrash::Done;
}

int upd_crash_rc(UpdCrash x) { return x == UpdCrash::Done ? 0 : x == UpdCrash::NoTries ? 3 : 1; }

std::string upd_install_off(const UpdEnv& env, UpdOff how, const std::function<void()>& feed)
{
    uint8_t s[kMiscSector], sha[32];
    UpdRecord r;
    int fs = -1;
    std::string why;
    if (install_record(env, s, r, fs, why) != Have::Yes)
        return why;
    std::string dev = slot_part(env, board::kRecNames[kRecSystem], fs);
    bool whole = r.state != RecState::Writing ||
                 (!dev.empty() && part_sha(dev, r.e[kRecSystem].size, sha, feed, env.io) &&
                  memcmp(sha, r.e[kRecSystem].sha, 32) == 0);
    if (how == UpdOff::Fastboot && !whole)
        return "the install is not finished";
    AbError e = ab_write(env.misc, fs, AbEdit::Refill, env.io);
    if (e != AbError::Ok)
        return failed(std::string("a/b data: ") + ab_error_name(e), "boot setting not saved");
    if (r.count > 0)
        r.count--;
    BcbCommand c = how == UpdOff::Fastboot ? BcbCommand::Bootloader : whole ? BcbCommand::Clear : BcbCommand::Recovery;
    bcb_compose(s, c, "", &r);
    e = sector_write(env.misc, s, env.io);
    return e == AbError::Ok ? "" : failed(std::string("misc: ") + ab_error_name(e), "boot setting not saved");
}

std::string upd_hold_end(const UpdEnv& env)
{
    uint8_t s[kMiscSector];
    UpdRecord r;
    int fs = -1;
    std::string why;
    if (install_record(env, s, r, fs, why) != Have::Yes)
        return why;
    if (r.reserved[0] & kRecHoldDone)
        return "";
    r.reserved[0] |= kRecHoldDone;
    rec_encode(r, s);
    AbError e = sector_write(env.misc, s, env.io);
    return e == AbError::Ok ? "" : std::string("misc: ") + ab_error_name(e);
}

void upd_install_say(const UpdEnv& env, const std::string& line)
{
    std::string l = line + "\n";
    write_atomic(env.run_dir + "/" + kInstallState, l.data(), l.size());
}

const char* upd_card_word(UpdCard c)
{
    switch (c) {
    case UpdCard::Ready:
        return "ready";
    case UpdCard::NoCard:
        return "no card";
    case UpdCard::NoFile:
        return "no a105.upt";
    case UpdCard::Other:
        return "file changed";
    case UpdCard::NotSigned:
        return "not signed";
    case UpdCard::Unreadable:
        break;
    }
    return "unreadable";
}

std::string upd_card_seen(const UpdEnv& env, const UpdRecord& r, const std::string& at)
{
    if (!card_in(env))
        return "";
    if (!card_mount(env, at))
        return "unmounted";
    std::string f = at + "/" + r.file, seen = file_stamp(f) + " " + file_stamp(f + ".sig");
    umount(at.c_str());
    return seen;
}

UpdCard upd_card_check(const UpdEnv& env, const UpdRecord& r, const std::string& at, const std::function<bool()>& go)
{
    if (!card_in(env) || !card_mount(env, at))
        return UpdCard::NoCard;
    UpdCard c = card_file(env, r, at + "/" + r.file, go);
    umount(at.c_str());
    return c;
}

AbError upd_setup_gpt(const UpdEnv& env, const std::string& name, const std::string& at, int out,
                      const std::string& sums)
{
    if ((name != kSetupFiles[0] && name != kSetupFiles[1]) || !upd_mount_data(env, at, {}, true))
        return AbError::Io;
    std::string f = at + "/funeos/setup/" + name;
    uint64_t n = 0;
    MiscIo io;
    io.direct = 0;
    AbError r = size_of(f, n) ? block_dump(f, 0, n, out, sums, io) : AbError::Io;
    umount(at.c_str());
    return r;
}

bool upd_mount_data(const UpdEnv& env, const std::string& at, const std::function<void()>& feed, bool noload)
{
    std::string dev = emmc_part("funeos", env.sys_block, env.dev_dir), guid;
    if (feed)
        feed();
    if (dev.empty() || !part_guid(env, dev, guid) || !mount_part(env, dev, at, "ext4", noload ? "noload" : "", true))
        return false;
    std::string mark = read_text(at + "/.funeos-data");
    if (mark.substr(0, mark.find('\n')) == guid)
        return true;
    umount(at.c_str());
    return false;
}

UpdData upd_mount_data_rw(const UpdEnv& env, const std::string& at, const std::function<void()>& feed)
{
    if (!upd_mount_data(env, at, feed))
        return UpdData::NotMounted;
    std::string dev = emmc_part("funeos", env.sys_block, env.dev_dir);
    uint8_t sb[64];
    int fd = ::open(dev.c_str(), O_RDONLY | O_CLOEXEC);
    bool read =
        fd >= 0 && pread(fd, sb, sizeof sb, kExtSuper) == (ssize_t)sizeof sb && sb[56] == 0x53 && sb[57] == 0xef;
    if (fd >= 0)
        close(fd);
    uint16_t state = read ? (uint16_t)(sb[58] | sb[59] << 8) : 0;
    UpdData r = !read                                         ? UpdData::NotMounted
                : (state & kExtError) || !(state & kExtValid) ? UpdData::Check
                                                              : UpdData::Ok;
    if (r == UpdData::Ok && env.mount(dev.c_str(), at.c_str(), "ext4",
                                      MS_REMOUNT | MS_NODEV | MS_NOSUID | MS_NOEXEC | MS_NOATIME, nullptr) != 0)
        r = UpdData::NotMounted;
    if (r != UpdData::Ok)
        umount(at.c_str());
    return r;
}

bool upd_data_slot(const UpdEnv& env, const std::string& at, const std::function<void()>& feed)
{
    if (!upd_mount_data(env, at, feed))
        return false;
    struct stat st;
    bool slot = false;
    for (const char* n : {"player", "player.new", "player.gone"})
        slot = slot || lstat((at + "/funeos/" + n).c_str(), &st) == 0;
    umount(at.c_str());
    return slot;
}

UpdData upd_builtin(const UpdEnv& env, const std::string& at, const UpdHooks& h, std::string& line)
{
    std::string mark = env.run_dir + "/funeos.writing";
    line.clear();
    if (!touch(mark)) {
        line = failed("funeos.writing not written", "try again");
        return UpdData::Failed;
    }
    umount(at.c_str());
    UpdData r = upd_mount_data_rw(env, at, h.feed);
    if (r != UpdData::Ok) {
        unlink(mark.c_str());
        return r;
    }
    auto add = [&line](const char* w) { line += (line.empty() ? "" : ", ") + std::string(w); };
    auto synced = [&at] {
        int d = ::open(at.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        bool ok = d >= 0 && syncfs(d) == 0;
        if (d >= 0)
            close(d);
        return ok;
    };
    std::string out;
    bool cut = false;
    int sig = 0;
    int rc = h.run ? h.run({kPlslotBin, "--data", at + "/funeos", "remove", "rescue"}, kRemoveMs, out, cut, sig) : -1;
    line = trim(out);
    if (rc != 0) {
        r = UpdData::Failed;
        if (line.empty())
            line = !h.run   ? "no runner for funeos-plslot"
                   : cut    ? failed("funeos-plslot cut at 30 s", "it took too long, try again")
                   : sig    ? failed("funeos-plslot stopped", "it stopped, try again")
                   : rc < 0 ? failed("funeos-plslot did not run", "it did not start, try again")
                            : failed("funeos-plslot exit " + std::to_string(rc), "it failed, try again");
    }
    if (!synced()) {
        r = UpdData::Failed;
        add("changes not saved");
    }
    if (umount(at.c_str()) != 0 && !(synced() && umount(at.c_str()) == 0)) {
        add("storage still in use");
        return UpdData::Failed;
    }
    unlink(mark.c_str());
    return r;
}

bool upd_mount_card(const UpdEnv& env, const std::string& at, const std::function<void()>& feed,
                    const std::function<void(int)>& sleep_ms)
{
    std::string again;
    for (int i = 0; i <= 10; i++) {
        if (feed)
            feed();
        again.clear();
        if (card_in(env)) {
            bool ok = card_mount(env, at, &again);
            if (ok || again.empty())
                return ok;
        }
        if (i < 10 && sleep_ms)
            sleep_ms(1000);
    }
    if (!again.empty())
        fprintf(stderr, "funeos-update: card layout: %s\n", again.c_str());
    return false;
}

std::string upd_mount_card_rw(const UpdEnv& env, const std::string& at, const std::string& data, CardProof& proof,
                              const std::string& key)
{
    std::string why;
    proof = {};
    if (card_in(env) && card_mount(env, at, nullptr, false, data, &why, &proof, key))
        return "";
    return why.empty() ? "no card" : why;
}

bool upd_umount_card(const std::string& at, const std::string& data, CardProof& proof)
{
    struct stat on, node;
    struct statvfs fs;
    int d = proof.node.empty() ? -1 : ::open(at.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool own = d >= 0 && syncfs(d) == 0 && fstat(d, &on) == 0 && stat(proof.node.c_str(), &node) == 0 &&
               on.st_dev == node.st_rdev && fstatvfs(d, &fs) == 0 && !(fs.f_flag & ST_RDONLY);
    if (d >= 0)
        ::close(d);
    if (umount(at.c_str()) != 0) {
        if (errno != EINVAL && errno != ENOENT)
            return false;
        own = false;
    }
    FatVolume v;
    if (own && card_volume(proof.node, v) == kFatClean && fat_vol(v.serial, v.total) == proof.vol)
        card_note(data, v, true);
    proof = {};
    return true;
}

bool upd_data_ro(const UpdEnv& env, const std::string& at, bool ro)
{
    return env.mount("none", at.c_str(), "ext4",
                     MS_REMOUNT | MS_NODEV | MS_NOSUID | MS_NOEXEC | MS_NOATIME | (ro ? MS_RDONLY : 0), nullptr) == 0;
}

static std::string card_find(const UpdEnv& env, CardLayout& l)
{
    int f = card_in(env) ? ::open((env.dev_dir + "/" + board::kCardDisk).c_str(), O_RDONLY | O_CLOEXEC) : -1;
    if (f < 0)
        return card_in(env) ? "card not read" : "no card";
    FatFdReader r(f);
    std::string why;
    int e = card_layout(r, env.sys_block, board::kCardDisk, &l, &why);
    ::close(f);
    return e ? "card not read" : "";
}

std::string upd_card_probe(const UpdEnv& env, const std::string& data, std::string& key)
{
    key.clear();
    CardLayout l;
    std::string why = card_find(env, l);
    if (!why.empty())
        return why;
    FatVolume v;
    int rc = kFatIo;
    why = card_rw_why(env, l, data, false, v, rc);
    if (why.empty() && rc == kFatClean)
        key = env.dev_dir + "/" + l.node + " " + fat_vol(v.serial, v.total);
    return why;
}

bool upd_card_android(const UpdEnv& env, const std::string& at)
{
    AbConfig cfg;
    uint8_t ab[kAbSize];
    if (ab_config(env.ab_conf, env.cmdline, cfg) && !env.misc.empty() &&
        ab_read(env.misc, ab, env.io) == AbError::Ok && !ab_stock_next(cfg, ab))
        return true;
    const std::string file = at + "/funeos/fatcheck.vol", mark = " closed ";
    if (!upd_mount_data(env, at, {}))
        return false;
    bool closed = read_text(file).find(mark) != std::string::npos;
    if (umount(at.c_str()) != 0)
        return false;
    if (!closed)
        return true;
    if (upd_mount_data_rw(env, at, {}) != UpdData::Ok)
        return false;
    std::string text = fat_reopen(read_text(file));
    bool ok = write_atomic(file, text.data(), text.size(), "", board::kDataMode);
    sync();
    return umount(at.c_str()) == 0 && ok;
}

std::string upd_card_sound(const UpdEnv& env, const std::string& data, std::string& key)
{
    key.clear();
    CardLayout l;
    std::string why = card_find(env, l);
    if (!why.empty())
        return why;
    std::string node = env.dev_dir + "/" + l.node, text, out = env.run_dir + "/card.fatck";
    FatVolume v;
    std::string was = card_key(node, v);
    bool cut = false;
    unlink(out.c_str());
    int rc = spawn_for({"/usr/bin/funeos-fatck", "--claim", node, "--out", out, "--bound", "300000"}, 310000, nullptr,
                       text, cut);
    std::string res = read_text(out);
    unlink(out.c_str());
    int cls = cut || res.empty() || res[0] < '0' || res[0] > '9' ? -1 : atoi(res.c_str());
    fprintf(stderr, "funeos-update: card check class %d, exit %d%s\n", cls, rc, cut ? ", stopped" : "");
    if (!card_in(env) || card_key(node, v) != was)
        return kLogsCardChanged;
    if (cls == kFatBlocking || cls == kFatMismatch)
        return kLogsCardErrors;
    bool part = cls == kFatNotChecked && res.find("\nwhy budget\n") != std::string::npos;
    if (was.empty() || (cls != kFatClean && cls != kFatReport && !part))
        return kLogsNotChecked;
    std::string pend;
    FatFileStore store;
    int pe = store.get(data + "/fatfix.pend", &pend);
    if ((pe && pe != ENOENT) || (!pe && fat_pend_has(pend, v)))
        return kLogsCardErrors;
    key = was;
    return "";
}

std::string upd_recovery_install(const UpdEnv& env, const std::string& at, RecInstall& i)
{
    if (!card_in(env))
        return "no card";
    if (!card_mount(env, at))
        return "card not readable";
    UpdEnv e = env;
    e.card_root = at;
    e.recovery = true;
    std::string file = at + "/" + board::kUpdateFile, why;
    AbConfig cfg;
    int fs = ab_config(env.ab_conf, env.cmdline, cfg) ? funeos_slot(cfg) : -1;
    sig::FwStatement s;
    std::string named = sig::fw_statement(file, s) && fw_name_ok(s.version) ? s.version : "";
    why = upd_arm(
        e, RecKind::Update, file,
        [&](uint32_t) {
            if (!i.go || named != i.version)
                return std::string(i.go ? "card changed" : "asks");
            AbError r = fs < 0 ? AbError::Slot : ab_write(env.misc, fs, AbEdit::Reset, env.io);
            return r == AbError::Ok ? std::string() : std::string("boot setting not saved");
        },
        nullptr, i.go && i.older);
    if (!i.go && (why == "older" || why == "asks")) {
        i.older = why == "older";
        i.version = named;
    }
    if (umount(at.c_str()) != 0)
        fprintf(stderr, "funeos-update: card not unmounted, %s\n", strerror(errno));
    if (why.empty())
        return why;
    if (why == "no file")
        return "no a105.upt";
    if (why == "older")
        return "older release";
    if (why.compare(0, 8, "unsigned") == 0 || why == "statement seq differs from the container")
        return failed("recovery install refused: " + why, "not signed");
    if (why.compare(0, 10, "container:") == 0)
        return failed("recovery install refused: " + why, "not readable");
    if (why == "boot setting not saved" || why == "card changed")
        return why;
    if (why == "asks")
        return named.empty() ? failed("recovery install refused: no version in the statement", "not signed") : why;
    return failed("recovery install refused: " + why, "not installed");
}

}
