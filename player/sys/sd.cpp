#include "sd.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/plat.h"
#include "../lib/cards.h"
#include "../lib/crc.h"
#include "../lib/util.h"
#include "../svc/sweep.h"
#include "fatdir.h"

namespace fd {

namespace {

constexpr const auto& kMkfs = board::kMkfs;
constexpr const auto& kMkfsExfat = board::kMkfsExfat;
constexpr char kFatck[] = "/usr/bin/funeos-fatck";
constexpr int64_t kCheckMs = 120000, kCheckSlackMs = 10000, kRepairMs = 120000, kRunStallMs = 60000, kProgMs = 250;

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

std::string link_of(const std::string& p)
{
    char buf[4096];
    ssize_t n = readlink(p.c_str(), buf, sizeof buf - 1);
    if (n <= 0)
        return "";
    return std::string(buf, (size_t)n);
}

std::string real_of(const char* bin)
{
    char* real = realpath(bin, nullptr);
    std::string out = real ? real : "";
    free(real);
    return out;
}

std::string proc_cmdline(const std::string& proc, pid_t pid, const std::string& want)
{
    if (pid <= 0 || want.empty())
        return "";
    int dir = ::open((proc + "/" + std::to_string(pid)).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
        return "";
    std::string out;
    char exe[4096];
    ssize_t n = ::readlinkat(dir, "exe", exe, sizeof exe - 1);
    if (n > 0 && std::string(exe, (size_t)n) == want)
        out = proc_root_cmdline(dir, 65536);
    ::close(dir);
    return out;
}

std::string dev_path(const std::string& name) { return std::string(board::kBlockDir) + "/" + name; }

bool on_card_host(const std::string& block, const std::string& name)
{
    if constexpr (!*board::kCardHost)
        return true;
    return link_of(block + "/" + name).find(std::string("/") + board::kCardHost + "/") != std::string::npos;
}

char proc_state(const std::string& dir)
{
    std::string st = read_small(dir + "/stat");
    size_t at = st.rfind(')');
    return at != std::string::npos && at + 2 < st.size() ? st[at + 2] : '?';
}

std::string rw_opts(const std::string& opts)
{
    std::string out;
    size_t a = 0;
    while (a <= opts.size()) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string w = opts.substr(a, b - a);
        a = b + 1;
        out += (out.empty() ? "" : ",") + (w == "ro" ? std::string("rw") : w);
    }
    return out;
}

std::string masked_opts(const std::string& opts)
{
    if (!*board::kCardMask)
        return opts;
    std::string out;
    size_t a = 0;
    while (a <= opts.size()) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string w = opts.substr(a, b - a);
        a = b + 1;
        if (w.empty() || w.compare(0, 4, "gid=") == 0 || w.compare(0, 6, "fmask=") == 0 ||
            w.compare(0, 6, "dmask=") == 0 || w.compare(0, 6, "umask=") == 0)
            continue;
        out += (out.empty() ? "" : ",") + w;
    }
    return out + (out.empty() ? "" : ",") + board::kCardMask;
}

bool exfat_ro(const std::string& type) { return board::kExfatReadOnly && type == "exfat"; }

bool exfat_ro(const MountLine& m)
{
    constexpr bool kOneCase = std::string_view(board::kCardGroup).find("namecase=0") != std::string_view::npos;
    return exfat_ro(m.type) ||
           (kOneCase && m.type == "exfat" && ("," + m.opts + ",").find(",namecase=0,") == std::string::npos);
}

int64_t repair_ms(const FatVolume& v) { return v.fs == "exfat" ? kRepairMs + kCheckSlackMs : v.fix_scale * kRepairMs; }

constexpr int kBackMs[] = {0, 5000, 20000, 60000};
constexpr int64_t kBackSpanMs = 600000;
constexpr int64_t kReleaseMs = 10000, kMountWaitMs = 30000, kIoLateMs = 10000, kSeqWaitMs = 5000;

bool numeric(const char* s)
{
    if (!*s)
        return false;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return false;
    return true;
}

std::string node_sys(const std::string& block, const std::string& d, const std::string& n)
{
    return n == d ? block + "/" + d : block + "/" + d + "/" + n;
}

bool read_node(const std::string& block, const std::string& d, const std::string& n, uint64_t* size,
               std::string* start)
{
    if (n.empty())
        return false;
    std::string sys = node_sys(block, d, n), s = trim(read_small(sys + "/size"));
    *start = n == d ? "0" : trim(read_small(sys + "/start"));
    if (!exists(block + "/" + d + "/device") || !numeric(s.c_str()) || !numeric(start->c_str()))
        return false;
    *size = strtoull(s.c_str(), nullptr, 10);
    return true;
}

std::string node_of(const std::string& block, const std::string& d, const std::string& src)
{
    std::string pre = dev_path(d);
    if (d.empty() || src.compare(0, pre.size(), pre) != 0)
        return "";
    std::string rest = src.substr(pre.size());
    if (rest.empty())
        return d;
    return rest[0] == 'p' && numeric(rest.c_str() + 1) && exists(block + "/" + d + "/" + d + rest) ? d + rest : "";
}

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> 8 * i);
}

bool made_exfat(FatReader& r, const uint8_t* s, uint64_t size, const std::string& old)
{
    ExfatGeom x;
    std::string why, label = board::kMkfsLabel;
    char serial[12];
    snprintf(serial, sizeof serial, "%08x", le32(s + 100));
    if (!exfat_geom(s, size, &x, &why) || old == serial)
        return false;
    std::vector<uint8_t> c(std::min<size_t>(x.csize(), 4096));
    if (r.read(x.cluster_off(x.root_cluster), c.data(), c.size()) || c[0] != 0x83 || (size_t)c[1] != label.size())
        return false;
    for (size_t i = 0; i < label.size(); i++)
        if (c[2 + 2 * i] != (uint8_t)label[i] || c[3 + 2 * i])
            return false;
    bool bitmap = false, upcase = false;
    for (size_t at = 0; at + 32 <= c.size() && c[at]; at += 32) {
        if (c[at] == 0x85)
            return false;
        bitmap = bitmap || c[at] == 0x81;
        upcase = upcase || c[at] == 0x82;
    }
    return bitmap && upcase;
}

bool made_here(const std::string& part, const std::string& old)
{
    int fd = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    std::string want = board::kMkfsLabel, why;
    want.resize(11, ' ');
    uint64_t size = 0;
    uint8_t s[512], e[12];
    FatGeom g;
    FatFdReader r(fd);
    bool ok = ioctl(fd, BLKGETSIZE64, &size) == 0 && !r.read(0, s, sizeof s);
    if (ok && !memcmp(s + 3, "EXFAT   ", 8)) {
        ok = made_exfat(r, s, size, old);
    } else {
        ok = ok && !memcmp(s + 71, want.data(), 11) && fat_geom(s, size, &g, &why) == kFatClean && g.bits == 32 &&
             g.root_cluster == 2 && !r.read(g.fat_off(0), e, sizeof e) &&
             (le32(e) & 0x0FFFFFFFu) == (0x0FFFFF00u | g.media) && (le32(e + 4) & 0x0FFFFFFFu) == 0x0FFFFFFFu &&
             (le32(e + 8) & 0x0FFFFFFFu) >= 0x0FFFFFF8u;
        if (ok) {
            std::vector<uint8_t> c(g.csize());
            ok = !r.read(g.cluster_off(2), c.data(), c.size()) && !memcmp(c.data(), want.data(), 11) &&
                 c[11] == 0x08 && std::all_of(c.begin() + 32, c.end(), [](uint8_t b) { return b == 0; });
        }
    }
    ::close(fd);
    return ok;
}

struct OpsReader : FatReader {
    OpsReader(SysOps& ops, int fd, uint64_t base) : ops(ops), fd(fd), base(base) {}
    int read(uint64_t off, void* buf, size_t n) override { return ops.read_at(fd, base + off, buf, n); }
    SysOps& ops;
    int fd;
    uint64_t base;
};

int read_layout(SysOps& ops, const std::string& disk, const std::string& block, const std::string& d, SdJob& j,
                int64_t prefer = -1)
{
    int fd = -1;
    int e = ops.open_ro(disk, &fd);
    if (e) {
        j.text = "open";
        return e;
    }
    OpsReader r(ops, fd, 0);
    std::string dir = disk.substr(0, disk.rfind('/') + 1);
    int64_t left = kMusicPassMs;
    uint64_t bytes = kMusicPassBytes;
    std::function<bool(const std::string&)> music;
    if (board::kRecoveryCard)
        music = [&](const std::string& n) {
            int v = -1;
            bool m = ops.open_ro(dir + n, &v) != 0 || fat_tree_music(v, &bytes, &left);
            if (v >= 0)
                ops.drop(v);
            return m;
        };
    e = card_layout(r, block, d, &j.lay, &j.text, prefer, music);
    if (!e && j.lay.fs == "none" && !j.lay.node.empty()) {
        std::vector<CardPart> parts;
        if (j.lay.part)
            parts = card_parts(block, d);
        j.lay.foreign = card_foreign(r, j.lay.start);
        for (size_t i = 0; i < parts.size() && j.lay.foreign.empty(); i++)
            j.lay.foreign = card_foreign(r, parts[i].start);
    }
    j.rec = !e && board::kRecoveryCard && card_recovery_reads(r, block, d, j.lay, &j.cover);
    ops.drop(fd);
    return e;
}

struct ErrnoReader : FatFdReader {
    using FatFdReader::FatFdReader;
    int read(uint64_t off, void* buf, size_t n) override
    {
        int e = FatFdReader::read(off, buf, n);
        if (e && !err) {
            err = e;
            at = off;
        }
        return e;
    }
    int err = 0;
    uint64_t at = 0;
};

bool gpt_mbr(const uint8_t* s)
{
    for (int i = 0; s[510] == 0x55 && s[511] == 0xAA && i < 4; i++)
        if (s[446 + 16 * i + 4] == 0xEE)
            return true;
    return false;
}

unsigned part_num(const std::string& d, const std::string& n)
{
    std::string pre = d + "p", rest = n.compare(0, pre.size(), pre) == 0 ? n.substr(pre.size()) : "";
    return !d.empty() && rest.size() < 4 && numeric(rest.c_str()) ? (unsigned)atoi(rest.c_str()) : 0;
}

constexpr uint8_t kBasicData[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                    0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
constexpr uint8_t kLinuxData[16] = {0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
                                    0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4};

void gpt_type(SysOps& ops, int fd, const std::string& block, const std::string& d, uint64_t start, uint64_t size,
              unsigned num, const FatVolume& v, bool wide, SdJob& j)
{
    if (v.fs != "fat32" && v.fs != "exfat")
        return;
    std::string sys = block + "/" + d;
    uint64_t total = strtoull(read_small(sys + "/size").c_str(), nullptr, 10);
    uint64_t lbs = strtoull(read_small(sys + "/queue/logical_block_size").c_str(), nullptr, 10);
    j.gpt_step = 0;
    if (lbs != 512 || total < 3) {
        j.part_why = "not 512 byte sectors";
        return;
    }
    uint64_t last = total - 1;
    OpsReader r(ops, fd, 0);
    std::vector<uint8_t> pe, be;
    uint32_t pc = 0, bc = 0;
    uint8_t ph[512], bh[512], nph[512], nbh[512], got[512];
    if (card_gpt_read(r, 1, 512, last, &pe, &pc) || !pc || r.read(512, ph, sizeof ph)) {
        j.part_why = "primary gpt not read";
        return;
    }
    if (le64(ph + 32) != last || card_gpt_read(r, last, 512, last, &be, &bc) || bc != pc || be != pe ||
        r.read(last * 512, bh, sizeof bh)) {
        j.part_why = "backup gpt not read or not equal";
        return;
    }
    uint32_t esz = le32(ph + 84);
    if (!esz || 512 % esz || le32(bh + 84) != esz) {
        j.part_why = "entry size";
        return;
    }
    uint64_t off = (uint64_t)(num - 1) * esz, sec = off / 512;
    const uint8_t* ent = num >= 1 && num <= pc && (sec + 1) * 512 <= pe.size() ? &pe[off] : nullptr;
    uint8_t none[16] = {};
    if (!ent || !memcmp(ent, none, 16) || le64(ent + 32) != start || le64(ent + 40) < start ||
        le64(ent + 40) - start + 1 != size) {
        j.part_why = "entry does not match the partition";
        return;
    }
    j.gpt_step = -1;
    if (!memcmp(ent, kBasicData, 16) || (!wide && memcmp(ent, kLinuxData, 16)) || !v.sectors || !v.bps ||
        v.sectors > size * 512 / v.bps)
        return;
    std::vector<uint8_t> ne = pe;
    memcpy(&ne[off], kBasicData, 16);
    uint32_t crc = crc_core(ne.data(), ne.size(), 0);
    auto seal = [crc](const uint8_t* h, uint8_t* out) {
        memcpy(out, h, 512);
        put32(out + 88, crc);
        put32(out + 16, 0);
        put32(out + 16, crc_core(out, le32(h + 12), 0));
    };
    seal(bh, nbh);
    seal(ph, nph);
    const uint64_t at[4] = {(le64(bh + 72) + sec) * 512, last * 512, (le64(ph + 72) + sec) * 512, 512};
    const uint8_t* was[4] = {&be[sec * 512], bh, &pe[sec * 512], ph};
    const uint8_t* want[4] = {&ne[sec * 512], nbh, &ne[sec * 512], nph};
    for (int k = 0; k < 4; k++) {
        j.gpt_step = k + 1;
        j.part_err = ops.write_sector(fd, at[k], was[k], want[k], got, &j.part_wrote);
        if (j.part_err)
            return;
    }
    j.gpt_step = 5;
}

void part_job(SysOps& ops, int fd, const std::string& block, const std::string& d, unsigned num, bool wide, bool gpt,
              SdJob& j)
{
    std::string sys = block + "/" + d + "/" + d + "p" + std::to_string(num);
    uint64_t start = strtoull(read_small(sys + "/start").c_str(), nullptr, 10);
    uint64_t size = strtoull(read_small(sys + "/size").c_str(), nullptr, 10);
    uint8_t s[512];
    if (ops.read_at(fd, 0, s, sizeof s))
        return;
    OpsReader r(ops, fd, start * 512);
    FatVolume v;
    int rc = fat_volume(r, size * 512, &v);
    if (v.fs == "fat32" && (rc == kFatBlocking || rc == kFatIo))
        return;
    j.part_n = num;
    if (gpt_mbr(s)) {
        if (gpt && !(board::kExfatReadOnly && v.fs == "exfat"))
            gpt_type(ops, fd, block, d, start, size, num, v, wide, j);
        return;
    }
    if (num > 4) {
        j.part_logical = v.fs == "fat32" || v.fs == "exfat";
        return;
    }
    uint8_t to = board::kExfatReadOnly && v.fs == "exfat" ? 0 : part_type(s, num, start, size, v, wide);
    if (!to)
        return;
    uint8_t w[512], got[512];
    size_t at = 446 + 16 * (num - 1) + 4;
    memcpy(w, s, sizeof w);
    w[at] = to;
    j.part_was = s[at];
    j.part_to = to;
    j.part_err = ops.write_sector(fd, 0, s, w, got, &j.part_wrote);
    if (j.part_err == EILSEQ) {
        j.part_got = got[at];
        j.part_old = memcmp(got, s, sizeof got) == 0;
    }
}

void table_job(SysOps& ops, const std::string& node, const std::string& block, const std::string& d,
               const std::string& seqf, const std::string& mseq, uint64_t start, uint64_t total, uint8_t type,
               bool table, bool wipe, SdJob& j)
{
    int fd = -1, e = ops.claim(node, &fd);
    uint8_t s[512], w[512] = {}, got[512];
    auto clear = [&](uint64_t lba) {
        int wrote = kNotWritten;
        int c = ops.read_at(fd, lba * 512, s, sizeof s);
        if (!c && !memcmp(s, "EFI PART", 8))
            c = ops.write_sector(fd, lba * 512, s, w, got, &wrote);
        j.part_wrote = std::max(j.part_wrote, wrote);
        return c;
    };
    j.text = "claim";
    if (!e) {
        j.text = "gpt backup header";
        e = clear(total - 1);
    }
    if (!e && (table || wipe)) {
        j.text = "gpt header";
        e = clear(1);
    }
    if (!e && (table || wipe)) {
        j.text = "sector 0";
        e = ops.read_at(fd, 0, s, sizeof s);
    }
    if (!e && table) {
        w[450] = type;
        for (int i = 0; i < 4; i++) {
            w[454 + i] = (uint8_t)(start >> 8 * i);
            w[458 + i] = (uint8_t)((total - start) >> 8 * i);
        }
        w[510] = 0x55;
        w[511] = 0xAA;
        j.text = "write";
        int wrote = kNotWritten;
        e = ops.write_sector(fd, 0, s, w, got, &wrote);
        j.part_wrote = std::max(j.part_wrote, wrote);
    } else if (!e && wipe) {
        uint8_t z[512];
        memcpy(z, s, sizeof z);
        memset(z + 446, 0, 64);
        if (memcmp(z, s, sizeof z)) {
            j.text = "write";
            int wrote = kNotWritten;
            e = ops.write_sector(fd, 0, s, z, got, &wrote);
            j.part_wrote = std::max(j.part_wrote, wrote);
        }
    }
    ops.drop(fd);
    if (e || !table) {
        j.rc = {e};
        return;
    }
    j.text = "BLKRRPART";
    e = ops.rereadpt(node);
    if (!e)
        e = read_layout(ops, node, block, d, j, (int64_t)start);
    j.rc = {e};
    std::string n = !e && board::kCardNodesMdev ? trim(read_small(seqf)) : "";
    if (!numeric(n.c_str()))
        return;
    int64_t seq = (int64_t)strtoull(n.c_str(), nullptr, 10), end = clock_ms(CLOCK_MONOTONIC) + kSeqWaitMs;
    while (access(mseq.c_str(), R_OK) == 0 && clock_ms(CLOCK_MONOTONIC) < end) {
        std::string t = trim(read_small(mseq));
        if (numeric(t.c_str()) && (int64_t)strtoull(t.c_str(), nullptr, 10) > seq)
            return;
        usleep(20000);
    }
}

void part_log(const SdJob& j)
{
    static const char* const steps[] = {"", "backup array", "backup header", "primary array", "primary header"};
    if (j.part_logical)
        log_event("funeos: sd partition %u is a logical partition, its type byte is kept\n", j.part_n);
    if (j.gpt_step == 0)
        fprintf(stderr, "funeos: sd partition %u type kept: %s\n", j.part_n, j.part_why);
    else if (j.gpt_step == 5)
        log_event("funeos: sd partition %u type set to basic data\n", j.part_n);
    else if (j.gpt_step > 0)
        fprintf(stderr, "funeos: sd partition %u type to basic data: %s %s: %s\n", j.part_n, steps[j.gpt_step],
                j.part_wrote == kWritten ? "written" : j.part_wrote == kWriteSent ? "write failed, maybe written"
                                                                                  : "not written",
                strerror(j.part_err));
    if (!j.part_to)
        return;
    if (!j.part_err) {
        log_event("funeos: sd partition %u type %02x set to %02x, the volume is %s\n", j.part_n, j.part_was, j.part_to,
                  j.part_to == 0x07 ? "exfat" : "fat32");
        return;
    }
    if (j.part_err == EILSEQ) {
        fprintf(stderr, "funeos: sd partition %u type %02x to %02x: read back type %02x, sector 0 %s\n", j.part_n,
                j.part_was, j.part_to, j.part_got, j.part_old ? "still the old one" : "now matches neither");
        return;
    }
    if (j.part_wrote == kWritten) {
        fprintf(stderr, "funeos: sd partition %u type %02x to %02x: written, read back failed: %s\n", j.part_n,
                j.part_was, j.part_to, strerror(j.part_err));
        return;
    }
    if (j.part_wrote == kWriteSent) {
        fprintf(stderr, "funeos: sd partition %u type %02x to %02x: write failed, maybe written: %s\n", j.part_n,
                j.part_was, j.part_to, strerror(j.part_err));
        return;
    }
    fprintf(stderr, "funeos: sd partition %u type %02x to %02x: %s\n", j.part_n, j.part_was, j.part_to,
            j.part_err == ESTALE ? "sector 0 changed, not written" : strerror(j.part_err));
}

}

const char* sd_state_name(SdState s)
{
    switch (s) {
    case SdState::Mounted:
        return "mounted";
    case SdState::Unmounted:
        return "unmounted";
    case SdState::CardOut:
        return "card out";
    case SdState::Exported:
        return "exported";
    case SdState::Formatting:
        return "formatting";
    case SdState::Releasing:
        return "releasing";
    case SdState::Mounting:
        return "mounting";
    }
    return "?";
}

const char* sd_then_name(SdThen t)
{
    switch (t) {
    case SdThen::Export:
        return "export";
    case SdThen::Format:
        return "format";
    case SdThen::Check:
        return "check";
    case SdThen::Eject:
        return "eject";
    }
    return "?";
}

const char* run_step_name(RunStep s)
{
    switch (s) {
    case RunStep::Mount:
        return "mount";
    case RunStep::Repair:
        return "repair";
    case RunStep::Handover:
        return "handover";
    case RunStep::Index:
        return "index";
    case RunStep::Scan:
        return "scan";
    case RunStep::Scanning:
        return "scanning";
    case RunStep::KnownGood:
        return "known good";
    }
    return "?";
}

const char* sd_step_name(SdStep s)
{
    switch (s) {
    case SdStep::Rmdir:
        return "rmdir";
    case SdStep::LunWrite:
        return "lun";
    case SdStep::LunClear:
        return "clear";
    case SdStep::Mkdir:
        return "mkdir";
    case SdStep::Poweroff:
        return "poweroff";
    }
    return "?";
}

SdPaths SdPaths::at(const std::string& root, const std::string& run_dir, const std::string& data_dir)
{
    SdPaths p;
    p.root = root;
    p.present = *board::kernel().card_present ? root + board::kernel().card_present : "";
    p.block = root + "/sys/block";
    p.mounts = root + "/proc/mounts";
    p.filesystems = root + "/proc/filesystems";
    p.proc = root + "/proc";
    p.mnt = root + board::kMount;
    p.dev = root + board::kBlockDir;
    p.uevent_seq = root + "/sys/kernel/uevent_seqnum";
    p.mdev_seq = root + "/dev/mdev.seq";
    p.lun = root + board::kernel().gadget_lun;
    p.marker = run_dir + "/funeos.mkfs";
    p.check_marker = run_dir + "/funeos.fatck";
    p.check_out = run_dir + "/funeos.fatck.out";
    p.check_seen = run_dir + "/funeos.fatck.seen";
    p.proven = run_dir + "/funeos.proven";
    p.record = data_dir + "/fatcheck.vol";
    p.stray = data_dir + "/sdmnt-stray.";
    p.holders = data_dir + "/sd.holders";
    p.release = run_dir + "/funeos.sdrel";
    p.fail = run_dir + "/funeos.fail";
    p.menu = run_dir + "/funeos-rescue.card";
    p.fix_marker = run_dir + "/funeos.fatfix";
    p.fix_out = run_dir + "/funeos.fatfix.out";
    p.fix_prog = run_dir + "/funeos.fatfix.prog";
    p.fix_want = run_dir + "/funeos.fatfix.want";
    p.card_rw = run_dir + "/funeos.cardrw";
    p.card_cid = run_dir + "/funeos.cardcid";
    p.fix_fold = data_dir + "/fatfix.out";
    p.fix_log = data_dir + "/fatfix.log";
    p.fix_pend = data_dir + "/fatfix.pend";
    p.fix_cut = data_dir + "/fatfix.cut";
    p.fix_side = data_dir;
#if FD_DEVCTL
    p.run_off = data_dir + "/dev/nomountscreen";
#endif
    p.writer = data_dir + "/sd.writer";
    p.fmt_pend = data_dir + "/format.pend";
    p.fmt_out = run_dir + "/funeos.fmtpend.out";
    return p;
}

bool find_mount(const std::string& text, const std::string& dst, MountLine* out)
{
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos)
            b = text.size();
        char src[1024], d[1024], type[64], opts[1024];
        std::string line = text.substr(a, b - a);
        a = b + 1;
        if (line.find(dst) == std::string::npos)
            continue;
        if (sscanf(line.c_str(), "%1023s %1023s %63s %1023s", src, d, type, opts) != 4 || dst != d)
            continue;
        if (out)
            *out = MountLine{src, d, type, opts};
        return true;
    }
    return false;
}

MountOpts mount_opts(const std::string& opts)
{
    static const struct {
        const char* name;
        unsigned long flag;
    } table[] = {{"ro", MS_RDONLY},         {"rw", 0},
                 {"nosuid", MS_NOSUID},     {"nodev", MS_NODEV},
                 {"noexec", MS_NOEXEC},     {"sync", MS_SYNCHRONOUS},
                 {"mand", MS_MANDLOCK},     {"dirsync", MS_DIRSYNC},
                 {"noatime", MS_NOATIME},   {"nodiratime", MS_NODIRATIME},
                 {"relatime", MS_RELATIME}, {"strictatime", MS_STRICTATIME}};
    MountOpts o;
    size_t a = 0;
    while (a <= opts.size()) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string w = opts.substr(a, b - a);
        a = b + 1;
        if (w.empty())
            continue;
        bool flag = false;
        for (const auto& t : table)
            if (w == t.name) {
                o.flags |= t.flag;
                flag = true;
            }
        if (!flag)
            o.data += (o.data.empty() ? "" : ",") + w;
    }
    return o;
}

bool mount_masked(const std::string& opts)
{
    if (!*board::kCardMask)
        return true;
    long fm = -1, dm = -1, um = -1;
    size_t a = 0;
    while (a <= opts.size()) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string w = opts.substr(a, b - a);
        a = b + 1;
        long* at = w.compare(0, 6, "fmask=") == 0 ? &fm : w.compare(0, 6, "dmask=") == 0 ? &dm
                   : w.compare(0, 6, "umask=") == 0                                     ? &um
                                                                                       : nullptr;
        char* end = nullptr;
        if (at && w.size() > 6) {
            long v = strtol(w.c_str() + 6, &end, 8);
            if (*end == 0 && v >= 0)
                *at = v;
        }
    }
    if (fm < 0)
        fm = um;
    if (dm < 0)
        dm = um;
    return fm >= 0 && dm >= 0 && (fm & 7) == 7 && (dm & 7) == 7;
}

const char* exfat_tree_why(const std::string& opts, bool* utf8)
{
    std::string t = "," + opts + ",";
    if (!board::kExfatTreePass)
        return "exfat off";
    if (t.find(",delayed_meta,") != std::string::npos)
        return "exfat delayed";
    if (t.find(",iocharset=utf8,") == std::string::npos)
        return "exfat charset";
    *utf8 = board::kExfatUtf8Charset || t.find(",utf8,") != std::string::npos;
    return nullptr;
}

bool exfat_any_hash(const std::string& version) { return trim(version) == "FS Version 2.2.0-3arter97-namehash"; }

bool exfat_tree_covered(const std::string& opts, const std::string& version)
{
    std::string t = "," + opts + ",";
    bool utf8 = false;
    return !exfat_tree_why(opts, &utf8) && t.find(",namecase=0,") != std::string::npos &&
           t.find(",tz=UTC,") == std::string::npos &&
           (trim(version) == "FS Version 2.2.0-3arter97" || exfat_any_hash(version));
}

uint8_t part_type(const uint8_t* s, unsigned num, uint64_t start, uint64_t size, const FatVolume& v, bool wide)
{
    if (s[510] != 0x55 || s[511] != 0xAA || num < 1 || num > 4 || gpt_mbr(s))
        return 0;
    const uint8_t* e = s + 446 + 16 * (num - 1);
    uint32_t at = le32(e + 8), n = le32(e + 12);
    if (at != start || at < 2048 || n != size)
        return 0;
    bool ex = v.fs == "exfat";
    if ((!ex && v.fs != "fat32") || !v.sectors || !v.bps || v.sectors > (uint64_t)n * 512 / v.bps)
        return 0;
    uint8_t t = e[4], want = ex ? 0x07 : 0x0C;
    if (t == want || (!ex && t == 0x0B))
        return 0;
    if (wide)
        return t == 0x00 || t == 0x05 || t == 0x0F || t == 0x85 ? 0 : want;
    for (int k : {0x01, 0x04, 0x06, 0x07, 0x0B, 0x0C, 0x0E, 0x83})
        if (t == k)
            return want;
    return 0;
}

unsigned format_spc(uint64_t sectors)
{
    if (sectors > UINT32_MAX)
        return 0;
    uint64_t bytes = sectors * 512;
    unsigned spc = bytes <= 260ull << 20   ? 1
                   : bytes <= 8ull << 30   ? 8
                   : bytes <= 16ull << 30  ? 16
                   : bytes <= 192ull << 30 ? 32
                                           : 64;
    for (; spc <= 128; spc *= 2)
        if (sectors / spc <= kFatUnitClusters)
            return spc;
    return 0;
}

namespace {

uint64_t erase_bound(const std::string& block, const std::string& d)
{
    uint64_t au = strtoull(read_small(block + "/" + d + "/device/preferred_erase_size").c_str(), nullptr, 10);
    return au ? std::min<uint64_t>(au & -au, 64u << 20) : 4u << 20;
}

bool fat32_fits(uint64_t sectors, uint64_t hidden, uint64_t bound, unsigned spc, bool padded)
{
    uint64_t b = padded && bound / 512 ? bound / 512 : 1, align = std::min<uint64_t>(b, (16u << 20) / 512);
    uint64_t first = padded ? 6 : 32, res = first + (align - (hidden + first) % align) % align;
    if (!spc || sectors <= res)
        return false;
    uint64_t fat = (((sectors - res) / spc + 2) * 4 + 511) / 512;
    for (uint64_t i = 0; i < b && (hidden + res + 2 * fat) % b; i++)
        fat++;
    return res + 2 * fat + spc < sectors && (sectors - res - 2 * fat) / spc >= 65525;
}

}

std::string names_key(const MountLine& m)
{
    if (m.type == "exfat")
        return "exfat";
    std::string cp = "default", io = "default", sn = "default";
    bool utf8 = false;
    size_t a = 0;
    while (a <= m.opts.size()) {
        size_t b = m.opts.find(',', a);
        if (b == std::string::npos)
            b = m.opts.size();
        std::string w = m.opts.substr(a, b - a);
        a = b + 1;
        if (w.compare(0, 9, "codepage=") == 0)
            cp = w.compare(9, 2, "cp") == 0 ? w.substr(11) : w.substr(9);
        else if (w.compare(0, 10, "iocharset=") == 0)
            io = w.substr(10);
        else if (w.compare(0, 10, "shortname=") == 0)
            sn = w.substr(10);
        else if (w == "utf8" || w == "utf8=1")
            utf8 = true;
    }
    if (utf8)
        io = "utf8";
    return m.type + " " + cp + " " + io + " " + sn;
}

int RealOps::mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
                   const std::string& data)
{
    return ::mount(src.c_str(), dst.c_str(), type.c_str(), flags, data.empty() ? nullptr : data.c_str()) == 0 ? 0
                                                                                                              : errno;
}

int RealOps::umount(const std::string& dst) { return umount2(dst.c_str(), 0) == 0 ? 0 : errno; }

int RealOps::detach(const std::string& dst) { return umount2(dst.c_str(), MNT_DETACH) == 0 ? 0 : errno; }

int RealOps::claim(const std::string& path, int* fd)
{
    int f = ::open(path.c_str(), O_RDONLY | O_EXCL | O_CLOEXEC);
    if (f < 0)
        return errno;
    if (fd)
        *fd = f;
    else
        ::close(f);
    return 0;
}

int RealOps::claim_rw(const std::string& path, int* fd)
{
    int f = ::open(path.c_str(), O_RDWR | O_EXCL | O_CLOEXEC);
    if (f < 0)
        return errno;
    *fd = f;
    return 0;
}

void RealOps::drop(int fd)
{
    if (fd >= 0)
        ::close(fd);
}

int RealOps::read_at(int fd, uint64_t off, void* buf, size_t n)
{
    FatFdReader r(fd);
    return r.read(off, buf, n);
}

int RealOps::write_sector(int fd, uint64_t off, const uint8_t* was, const uint8_t* want, uint8_t* got, int* wrote)
{
    *wrote = kNotWritten;
    std::string path = "/proc/self/fd/" + std::to_string(fd);
    int f = ::open(path.c_str(), O_RDWR | O_DIRECT | O_DSYNC | O_CLOEXEC);
    if (f < 0)
        return errno;
    FatFdWriter w(f, true);
    int e = w.read_direct(off, got, 512);
    if (!e && memcmp(got, was, 512) != 0)
        e = ESTALE;
    if (!e) {
        *wrote = kWriteSent;
        e = w.write(off, want, 512);
    }
    ::close(f);
    if (e)
        return e;
    *wrote = kWritten;
    f = ::open(path.c_str(), O_RDONLY | O_DIRECT | O_CLOEXEC);
    if (f < 0)
        return errno;
    FatFdWriter r(f, true);
    e = r.read_direct(off, got, 512);
    ::close(f);
    return e ? e : memcmp(got, want, 512) != 0 ? EILSEQ : 0;
}

int RealOps::rereadpt(const std::string& disk)
{
    int fd = ::open(disk.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    int e = ioctl(fd, BLKRRPART) == 0 ? 0 : errno;
    ::close(fd);
    return e;
}

int RealOps::mknod(const std::string& path, unsigned major, unsigned minor)
{
    return ::mknod(path.c_str(), S_IFBLK | 0660, makedev(major, minor)) == 0 ? 0 : errno;
}

int RealOps::rdev(const std::string& path, unsigned* maj, unsigned* min)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return errno;
    if (!S_ISBLK(st.st_mode))
        return ENOTBLK;
    *maj = major(st.st_rdev);
    *min = minor(st.st_rdev);
    return 0;
}

int RealOps::put(const std::string& path, const std::string& data)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    ssize_t n = write(fd, data.data(), data.size());
    int e = n == (ssize_t)data.size() ? 0 : n < 0 ? errno : EIO;
    if (::close(fd) != 0 && !e)
        e = errno;
    return e;
}

int RealOps::insmod(const std::string& path, const std::string& args)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return errno;
    int e = syscall(SYS_finit_module, fd, args.c_str(), 0) == 0 ? 0 : errno;
    ::close(fd);
    return e;
}

int RealOps::rmmod(const char* module)
{
    return syscall(SYS_delete_module, module, O_NONBLOCK) == 0 ? 0 : errno;
}

int RealOps::mkdir(const std::string& path) { return ::mkdir(path.c_str(), 0755) == 0 ? 0 : errno; }

int RealOps::rmdir(const std::string& path) { return ::rmdir(path.c_str()) == 0 ? 0 : errno; }

int RealOps::symlink(const std::string& target, const std::string& path)
{
    return ::symlink(target.c_str(), path.c_str()) == 0 ? 0 : errno;
}

int RealOps::unlink(const std::string& path) { return ::unlink(path.c_str()) == 0 ? 0 : errno; }

void RealOps::sync() { ::sync(); }

void RealOps::syncfs(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;
    if (::syncfs(fd) != 0)
        fprintf(stderr, "funeos: sd syncfs %s: %s\n", path.c_str(), strerror(errno));
    ::close(fd);
}

int RealOps::flush(const std::string& part)
{
    int fd = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    int e = ::fsync(fd) == 0 ? 0 : errno;
    ::close(fd);
    return e;
}

pid_t RealOps::spawn(const std::vector<std::string>& argv, int keep, bool oom, bool idle)
{
    pid_t pid = fd::spawn(argv, -1, keep, idle ? 19 : 0, oom);
    if (idle && pid > 0)
        plat::set_io_idle(pid);
    return pid;
}

bool RealOps::reap(pid_t pid, int* code)
{
    int st = 0;
    pid_t r;
    while ((r = waitpid(pid, &st, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (r == 0)
        return false;
    if (r < 0 && errno == ECHILD) {
        const char* bins[] = {kMkfs, kFatck, kMkfsExfat};
        for (const char* b : bins)
            if (*b && proc_cmdline("/proc", pid, real_of(b)).compare(0, strlen(b) + 1, b, strlen(b) + 1) == 0)
                return false;
    }
    *code = r == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return true;
}

void RealOps::stop(pid_t pid) { ::kill(pid, SIGKILL); }

void RealOps::term(pid_t pid) { ::kill(pid, SIGTERM); }

void RealOps::kill_group(pid_t pid)
{
    if (pid > 0)
        ::kill(-pid, SIGKILL);
}

void RealOps::kill_uid(int uid)
{
    if (uid > 0)
        uid_kill("/proc", (uid_t)uid);
}

int RealOps::open_ro(const std::string& path, int* fd)
{
    int f = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return errno;
    *fd = f;
    return 0;
}

int RealOps::remount(const std::string& dst, unsigned long flags, const std::string& data)
{
    return ::mount("", dst.c_str(), "", MS_REMOUNT | flags, data.empty() ? nullptr : data.c_str()) == 0 ? 0 : errno;
}

int RealOps::volume(const std::string& part, FatVolume* v)
{
    auto failed = [&](const std::string& step, int e) {
        std::string w = part + " volume read failed at " + step + ": " + strerror(e);
        uint32_t k = crc32(w.data(), w.size()) | 1;
        if (vol_fail_.exchange(k) != k)
            fprintf(stderr, "funeos: sd %s\n", w.c_str());
    };
    int f = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0) {
        int e = errno;
        failed("open", e);
        return kFatIo;
    }
    uint64_t size = 0;
    struct stat st;
    int rc = fstat(f, &st) != 0 ? kFatIo
             : S_ISBLK(st.st_mode) ? (ioctl(f, BLKGETSIZE64, &size) == 0 ? kFatClean : kFatIo)
                                   : (size = (uint64_t)st.st_size, kFatClean);
    if (rc == kFatClean) {
        ErrnoReader r(f);
        rc = fat_volume(r, size, v);
        if (rc == kFatClean && v->scale >= 2)
            rc = kFatNotChecked;
        if (r.err)
            failed("read " + std::to_string(r.at), r.err);
        else
            vol_fail_ = 0;
    } else {
        int e = errno;
        failed("size", e);
    }
    ::close(f);
    return rc;
}

int RealOps::backup_volume(const std::string& part, FatVolume* v)
{
    int f = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return kFatIo;
    uint64_t size = 0;
    int rc = ioctl(f, BLKGETSIZE64, &size) == 0 ? kFatClean : kFatIo;
    if (rc == kFatClean) {
        FatFdReader r(f);
        rc = fat_backup_volume(r, size, v);
    }
    ::close(f);
    return rc;
}

void RealOps::volume_rearm() { vol_fail_ = 0; }

int64_t RealOps::now_ms() { return clock_ms(CLOCK_MONOTONIC); }

SdIo::SdIo(SysOps& ops, std::string fail, Spawn spawn) : ops_(&ops), fail_(std::move(fail))
{
    auto w = std::make_shared<Worker>();
    w->ops = &ops;
    try {
        std::function<void()> f = [w] { loop(w); };
        th_ = spawn ? spawn(f) : std::thread(f);
        w_ = w;
    } catch (const std::system_error& e) {
        ok_ = false;
        err_ = e.what();
    }
}

SdIo::~SdIo()
{
    if (!w_)
        return;
    bool idle;
    {
        std::lock_guard<std::mutex> l(w_->mu);
        w_->quit = true;
        idle = !w_->running;
    }
    w_->cv.notify_all();
    if (idle)
        th_.join();
    else
        th_.detach();
}

void SdIo::loop(const std::shared_ptr<Worker>& w)
{
    pthread_setname_np(pthread_self(), "fd-sdio");
    w->tid = self_tid();
    for (;;) {
        std::shared_ptr<SdJob> j;
        {
            std::unique_lock<std::mutex> l(w->mu);
            w->cv.wait(l, [&w] { return w->quit || w->slot; });
            if (w->quit)
                return;
            j.swap(w->slot);
            w->running = true;
        }
        j->run(*w->ops, *j);
        std::lock_guard<std::mutex> l(w->mu);
        if (w->hold)
            w->hold();
        w->running = false;
        j->done = true;
    }
}

void SdIo::set_hold(std::function<void()> f)
{
    if (!w_)
        return;
    std::lock_guard<std::mutex> l(w_->mu);
    w_->hold = std::move(f);
}

void SdIo::start(const std::shared_ptr<SdJob>& j)
{
    job_ = j;
    parked_ = false;
    if (mode_ == Mode::Parked) {
        parked_ = true;
        return;
    }
    if (mode_ == Mode::Inline) {
        j->run(*ops_, *j);
        j->done = true;
        return;
    }
    std::unique_lock<std::mutex> l;
    if (w_)
        l = std::unique_lock<std::mutex>(w_->mu);
    if (w_ && !w_->slot) {
        w_->slot = j;
        l.unlock();
        w_->cv.notify_one();
        return;
    }
    std::string why = w_ ? std::string(w_->slot->name) + " queued" : "no worker";
    fprintf(stderr, "funeos: sd io %s refused, %s\n", j->name, why.c_str());
    if (!fail_.empty())
        fail_record(fail_, "sd", std::string("io ") + j->name + " refused, " + why);
    j->failed = true;
    j->done = true;
}

bool SdIo::unpark()
{
    if (!parked_ || !job_)
        return false;
    parked_ = false;
    job_->run(*ops_, *job_);
    job_->done = true;
    return true;
}

std::shared_ptr<SdJob> SdIo::take()
{
    if (!job_ || !job_->done.load())
        return nullptr;
    std::shared_ptr<SdJob> j;
    j.swap(job_);
    return j;
}

SdMachine::SdMachine(const SdPaths& p, SysOps& ops, SdHooks& hooks, SdIo::Spawn spawn)
    : p_(p), ops_(ops), hooks_(hooks), io_(ops, p_.fail, std::move(spawn)),
      clock_([] { return clock_ms(CLOCK_MONOTONIC); })
{
}

bool SdMachine::observe()
{
    if (board::kSdManaged)
        return false;
    if (parked_)
        return true;
    MountLine m;
    bool mt = mounted(&m);
    if (state_ == SdState::Mounted && !mt) {
        abandon();
        left_ = true;
        hooks_.hold(HoldKind::Gone);
    }
    set(mt ? SdState::Mounted : SdState::CardOut);
    std::string key = mt ? m.src + " " + names_key(m) : "";
    if (mt && key != dir_key_) {
        bool boot = dir_key_.empty() && !absent_ && !mounts_;
        dir_key_ = key;
        observe_mount(m, boot);
    }
    return true;
}

void SdMachine::observe_mount(const MountLine& m, bool boot)
{
    std::string src = m.src, part = src[0] == '/' ? p_.root + src : "", blocks = p_.root + "/sys/class/block/";
    std::string key = dir_key_, names = names_key(m);
    io("observe",
       [part, blocks](SysOps& ops, SdJob& j) {
           j.rc = {part.empty() ? kFatIo : ops.volume(part, &j.vol)};
           char* r = part.empty() ? nullptr : realpath(part.c_str(), nullptr);
           std::string node = r ? r : part;
           free(r);
           std::string at = node.empty() ? "" : blocks + node.substr(node.rfind('/') + 1);
           if (!at.empty())
               j.cid = trim(read_small(at + (exists(at + "/partition") ? "/../device/cid" : "/device/cid")));
       },
       [this, src, key, names, boot](SdJob& j) {
           if (state_ != SdState::Mounted || dir_key_ != key)
               return;
           if (j.vol.fs.empty()) {
               fprintf(stderr, "funeos: sd %s volume not read, rc %d, the library has no card\n", src.c_str(),
                       j.rc[0]);
           } else if (!ident_same(j)) {
               ident_ = j.vol;
               ident_cid_ = j.cid;
               ident_on_ = true;
               hooks_.card_ident(&ident_, ident_cid_);
           }
           bool left = left_;
           left_ = false;
           if (absent_) {
               absent_ = false;
               mounts_++;
           }
           hooks_.resume(left);
           hooks_.card_mounted(names);
           if (!boot)
               hooks_.rescan();
       });
}

void SdMachine::set(SdState s)
{
    seen_ = false;
    if (s != state_)
        log_event("funeos: sd %s -> %s\n", sd_state_name(state_), sd_state_name(s));
    if (s == SdState::CardOut)
        foreign_.clear();
    if (s != SdState::Mounted) {
        dir_key_.clear();
        if (back_due_) {
            back_due_ = 0;
            backs_--;
            ro_noted_ = false;
        }
        if (s != SdState::Releasing)
            single_ = false;
    }
    if (s == SdState::Mounted) {
        held_ = false;
        MountLine m;
        writable(mounted(&m) && !(mount_opts(m.opts).flags & MS_RDONLY));
    }
    if (s == SdState::CardOut) {
        pend_tried_ = io_failed_ = fmt_type_ = held_ = false;
        backs_ = 0;
        refused_.clear();
        made_.clear();
        reused_ = noted_ = busy_noted_ = false;
        hooks_.card_out();
    }
    if (s == SdState::Formatting)
        hooks_.card_formatting();
    else
        fmt_table_ = false;
    if (s == SdState::Exported)
        lend();
    if (s == SdState::CardOut || s == SdState::Unmounted || s == SdState::Exported || s == SdState::Formatting) {
        absent_ = true;
        writable(false);
        if (ident_on_) {
            ident_on_ = false;
            hooks_.card_ident(nullptr, "");
        }
        if (!mounted())
            menu_over();
    }
    if (state_ == SdState::Releasing && s != SdState::Releasing)
        ::unlink(p_.release.c_str());
    state_ = s;
}

void SdMachine::io(const char* name, std::function<void(SysOps&, SdJob&)> run, std::function<void(SdJob&)> after)
{
    auto j = std::make_shared<SdJob>();
    j->name = name;
    j->run = std::move(run);
    if (io_.busy()) {
        waiting_.push_back({j, std::move(after)});
        return;
    }
    after_ = std::move(after);
    io_at_ = now();
    io_late_ = false;
    io_.start(j);
    io_done();
}

void SdMachine::io_done()
{
    std::shared_ptr<SdJob> j = io_.take();
    if (!j) {
        if (io_.running() && !io_late_ && now() - io_at_ >= kIoLateMs) {
            io_late_ = true;
            fprintf(stderr, "funeos: sd io %s still running after %lld ms\n", io_.name(),
                    (long long)(now() - io_at_));
        }
        return;
    }
    std::function<void(SdJob&)> after;
    after.swap(after_);
    if (j->failed) {
        abandon();
        clearing_ = false;
        io_failed_ = true;
        mount_exit(SdState::Unmounted);
        hooks_.note(SdNote::CardError);
        return;
    }
    if (after)
        after(*j);
    if (j->fd >= 0) {
        ops_.drop(j->fd);
        j->fd = -1;
    }
    if (io_.busy() || waiting_.empty())
        return;
    auto w = std::move(waiting_.front());
    waiting_.pop_front();
    after_ = std::move(w.second);
    io_at_ = now();
    io_late_ = false;
    io_.start(w.first);
    io_done();
}

void SdMachine::abandon()
{
    after_ = nullptr;
    waiting_.clear();
    detaching_ = false;
}

void SdMachine::poll()
{
    if (parked_)
        return;
    io_done();
    if (state_ == SdState::Releasing)
        advance_release();
    else if (state_ == SdState::Mounting)
        advance_mount();
    run_tick();
}

std::string SdMachine::disk() const
{
    if (!disk_.empty() && exists(p_.block + "/" + disk_) && on_card_host(p_.block, disk_))
        return disk_;
    std::vector<std::string> names;
    if (DIR* d = opendir(p_.block.c_str())) {
        while (dirent* e = readdir(d))
            if (!strncmp(e->d_name, "mmcblk", 6) && !strstr(e->d_name, "boot") && !strstr(e->d_name, "rpmb") &&
                on_card_host(p_.block, e->d_name))
                names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    return names.empty() ? disk_ : names[0];
}

bool SdMachine::present(const std::string& d) const
{
    if (!*board::kernel().card_present)
        return !d.empty() && exists(p_.block + "/" + d) && exists(p_.dev + "/" + d) && on_card_host(p_.block, d);
    return !d.empty() && trim(read_small(p_.present)) == "Y" && exists(p_.block + "/" + d) && exists(p_.dev + "/" + d) &&
           on_card_host(p_.block, d);
}

bool SdMachine::lun_empty(std::string* value) const
{
    std::string v = trim(read_small(p_.lun));
    if (value)
        *value = v;
    return v.empty();
}

bool SdMachine::mounted(MountLine* m) const { return find_mount(read_small(p_.mounts), p_.mnt_name, m); }

bool SdMachine::take_mount(MountLine* m)
{
    if (!std::exchange(seen_, false))
        return mounted(m);
    *m = std::move(seen_mount_);
    return true;
}

bool SdMachine::releasing() const { return state_ == SdState::Releasing && !ui_end_; }

bool SdMachine::busy() const
{
    auto under = [&](const std::string& l) {
        return l == p_.mnt_name || l.compare(0, p_.mnt_name.size() + 1, p_.mnt_name + "/") == 0;
    };
    DIR* d = opendir(p_.proc.c_str());
    if (!d)
        return false;
    bool hit = false;
    while (!hit) {
        dirent* e = readdir(d);
        if (!e)
            break;
        if (!numeric(e->d_name) && strcmp(e->d_name, "self") != 0)
            continue;
        std::string base = p_.proc + "/" + e->d_name;
        if (under(link_of(base + "/cwd"))) {
            fprintf(stderr, "funeos: sd busy: %s cwd\n", e->d_name);
            hit = true;
            break;
        }
        if (DIR* f = opendir((base + "/fd").c_str())) {
            while (dirent* x = readdir(f))
                if (x->d_name[0] != '.' && under(link_of(base + "/fd/" + x->d_name))) {
                    fprintf(stderr, "funeos: sd busy: %s fd %s\n", e->d_name, x->d_name);
                    hit = true;
                    break;
                }
            closedir(f);
        }
        if (!hit && strcmp(e->d_name, "self") == 0 &&
            read_small(base + "/maps").find(" " + p_.mnt_name + "/") != std::string::npos) {
            fprintf(stderr, "funeos: sd busy: self maps\n");
            hit = true;
        }
    }
    closedir(d);
    return hit;
}

int SdMachine::dir_kind() const
{
    struct stat st;
    if (lstat(p_.mnt.c_str(), &st) != 0)
        return 0;
    if (!S_ISDIR(st.st_mode))
        return 2;
    DIR* d = opendir(p_.mnt.c_str());
    if (!d)
        return 2;
    int k = 1;
    while (dirent* e = readdir(d))
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            k = 2;
    closedir(d);
    return k;
}

void SdMachine::tidy() { free_point(); }

bool SdMachine::free_point()
{
    struct stat st;
    if (lstat(p_.mnt.c_str(), &st) != 0)
        return true;
    if (!S_ISDIR(st.st_mode) || read_small(p_.mounts).find(" " + p_.mnt_name + "/") != std::string::npos)
        return false;
    auto free_name = [&st](const std::string& pre) {
        int i = 1;
        while (lstat((pre + std::to_string(i)).c_str(), &st) == 0)
            i++;
        return pre + std::to_string(i);
    };
    std::string out = free_name(p_.mnt + ".out.");
    if (::rename(p_.mnt.c_str(), out.c_str()) != 0)
        return ::rmdir(p_.mnt.c_str()) == 0;
    if (::rmdir(out.c_str()) == 0)
        return true;
    ::chmod(out.c_str(), 0755);
    std::string to = free_name(p_.stray);
    if (::rename(out.c_str(), to.c_str()) != 0)
        to = out;
    log_event("funeos: sd %s not empty, moved to %s\n", p_.mnt.c_str(), to.c_str());
    return true;
}

std::string SdMachine::vol_node() const
{
    std::string pre = p_.dev + "/";
    return part_.compare(0, pre.size(), pre) == 0 ? part_.substr(pre.size()) : "";
}

bool SdMachine::part_node(const std::string& d, const std::string& n, unsigned* maj, unsigned* min) const
{
    if (n.empty())
        return false;
    std::string node = p_.dev + "/" + n, sys = node_sys(p_.block, d, n);
    bool attr = sscanf(trim(read_small(sys + "/dev")).c_str(), "%u:%u", maj, min) == 2;
    unsigned a = 0, b = 0;
    int e = ops_.rdev(node, &a, &b);
    return exists(sys) && (e == 0 || e == ENOTBLK) && (!attr || (e == 0 && a == *maj && b == *min));
}

bool SdMachine::mount_dev(unsigned* maj, unsigned* min) const
{
    std::string text = read_small(p_.proc + "/self/mountinfo");
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos)
            b = text.size();
        char dev[64], d[1024];
        std::string line = text.substr(a, b - a);
        a = b + 1;
        if (sscanf(line.c_str(), "%*s %*s %63s %*s %1023s", dev, d) != 2 || p_.mnt_name != d)
            continue;
        return sscanf(dev, "%u:%u", maj, min) == 2;
    }
    return false;
}

DevMatch SdMachine::dev_match(const std::string& d, const std::string& n) const
{
    unsigned a = 0, b = 0, c = 0, e = 0;
    if (n.empty() || !mount_dev(&a, &b) ||
        sscanf(trim(read_small(node_sys(p_.block, d, n) + "/dev")).c_str(), "%u:%u", &c, &e) != 2)
        return DevMatch::Unknown;
    return a == c && b == e ? DevMatch::Same : DevMatch::Different;
}

bool SdMachine::mount()
{
    if (observe())
        return false;
    if (parked_ || state_ == SdState::Formatting || state_ == SdState::Releasing || state_ == SdState::Mounting)
        return false;
    if (state_ == SdState::Mounted && mounted())
        return true;
    begin_mount();
    return state_ == SdState::Mounted;
}

void SdMachine::begin_mount(Adopt a, RunTrigger t)
{
    ioend_pending_ = false;
    if (observe() || parked_ || out_ || state_ == SdState::Formatting)
        return;
    if (a != Adopt::Kept && !(t == RunTrigger::Insert && busy_logged_))
        run_begin(t);
    named_.clear();
    foreign_.clear();
    kick_ = false;
    mount_failed_ = false;
    io_failed_ = false;
    reread_ = false;
    adopt_ = a;
    mstep_ = Mstep::Wait;
    mount_at_ = now();
    d_at_ = 0;
    d_logged_ = d_wait_ = mount_logged_ = false;
    part_tries_ = 0;
    pend_ok_ = false;
    set(SdState::Mounting);
    advance_mount();
}

bool SdMachine::reader_in_d()
{
    if (now() < d_at_)
        return d_wait_;
    d_at_ = now() + 1000;
    d_wait_ = false;
    for (const SdTask& t : hooks_.unheld()) {
        if (t.tid <= 0)
            continue;
        std::string base = p_.proc + "/self/task/" + std::to_string(t.tid);
        if (proc_state(base) != 'D')
            continue;
        if (!d_logged_) {
            d_logged_ = true;
            fprintf(stderr, "funeos: sd mount waits, reader %s in D %s\n", t.name.c_str(),
                    trim(read_small(base + "/wchan")).c_str());
        }
        d_wait_ = true;
        return true;
    }
    return false;
}

void SdMachine::advance_mount()
{
    if (state_ != SdState::Mounting)
        return;
    if (mstep_ == Mstep::Repair) {
        repair_poll();
        return;
    }
    if (mstep_ == Mstep::Pend) {
        pend_poll();
        return;
    }
    if (mstep_ == Mstep::Seq) {
        seq_poll();
        return;
    }
    if (mstep_ == Mstep::Node) {
        if (now() >= node_at_)
            node_ready();
        return;
    }
    if (mstep_ != Mstep::Wait || io_.busy())
        return;
    if (!hooks_.held()) {
        if (now() - mount_at_ < kMountWaitMs || reader_in_d())
            return;
        if (!mount_logged_) {
            mount_logged_ = true;
            std::string names;
            for (const SdTask& t : hooks_.unheld())
                names += (names.empty() ? "" : ", ") + t.name;
            fprintf(stderr, "funeos: sd mount with readers %s\n", names.c_str());
        }
    }
    mount_prepare();
}

void SdMachine::mount_prepare()
{
    bool fmt = fmt_type_;
    fmt_type_ = false;
    if (!lun_empty()) {
        mount_exit(SdState::Exported);
        return;
    }
    std::string d = disk();
    MountLine m;
    if (mounted(&m)) {
        if (!ours(m) || (!(mount_opts(m.opts).flags & MS_RDONLY) && hw_ro())) {
            refuse(m);
            return;
        }
        std::string n = node_of(p_.block, d, m.src);
        if (present(d) && !n.empty() && dev_match(d, n) == DevMatch::Same && !exists(p_.marker)) {
            disk_ = d;
            part_ = p_.dev + "/" + n;
            mount_type_ = m.type;
            if (adopt_ == Adopt::None)
                adopt_ = Adopt::Check;
            bool rw = !(mount_opts(m.opts).flags & MS_RDONLY), wp = hw_ro(), mode = exfat_ro(m) || wp;
            bool lay = adopt_ != Adopt::Kept;
            if (lay)
                rec_ = cover_ = false;
            std::string part = part_, cid = p_.block + "/" + d + "/device/cid", node = p_.dev + "/" + d;
            std::string block = p_.block;
            std::vector<FatFmtLine> pend;
            int pe = 0;
            int64_t prefer = fat_fmt_read(p_.fmt_pend, &pend, &pe) ? fat_fmt_start(pend, trim(read_small(cid))) : -1;
            mstep_ = Mstep::Tail;
            io("adopt",
               [part, cid, lay, node, block, d, prefer](SysOps& ops, SdJob& j) {
                   j.rc = {ops.volume(part, &j.vol), lay ? read_layout(ops, node, block, d, j, prefer) : 0};
                   j.cid = trim(read_small(cid));
               },
               [this, rw, mode, wp](SdJob& j) { adopt_done(j, rw, mode, wp); });
            return;
        }
        mount_exit(SdState::Unmounted);
        return;
    }
    adopt_ = Adopt::None;
    if (!present(d)) {
        have_cap_ = false;
        tidy();
        mount_exit(SdState::CardOut);
        return;
    }
    int k = dir_kind();
    if (k == 2 && !free_point()) {
        fprintf(stderr, "funeos: sd %s is not an empty directory, no mount\n", p_.mnt.c_str());
        mount_exit(SdState::Unmounted);
        return;
    }
    if (k == 1)
        ::rmdir(p_.mnt.c_str());
    disk_ = d;
    unsigned num = part_num(d, vol_node());
    part_.clear();
    rec_ = cover_ = false;
    mount_type_.clear();
    foreign_.clear();
    mstep_ = Mstep::Probe;
    std::string node = p_.dev + "/" + d, cid = p_.block + "/" + d + "/device/cid", fcid = fmt_cid_;
    std::string seqf = p_.uevent_seq, block = p_.block;
    bool type = fmt && num && !fcid.empty() && !hw_ro() && hooks_.power_ok(), wide = fmt_wide_;
    std::vector<FatFmtLine> pend;
    int pe = 0;
    int64_t prefer = fat_fmt_read(p_.fmt_pend, &pend, &pe) ? fat_fmt_start(pend, trim(read_small(cid))) : -1;
    io("probe",
       [node, cid, fcid, num, seqf, type, wide, block, d, prefer](SysOps& ops, SdJob& j) {
           int fd = -1;
           if (type && !ops.claim(node, &fd)) {
               if (trim(read_small(cid)) == fcid)
                   part_job(ops, fd, block, d, num, wide, true, j);
               ops.drop(fd);
           }
           j.rc = {ops.rereadpt(node), read_layout(ops, node, block, d, j, prefer)};
           if (board::kCardNodesMdev) {
               std::string s = trim(read_small(seqf));
               if (numeric(s.c_str()))
                   j.seq = (int64_t)strtoull(s.c_str(), nullptr, 10);
           }
       },
       [this](SdJob& j) { probe_done(j); });
}

void SdMachine::probe_done(SdJob& j)
{
    part_log(j);
    if (state_ != SdState::Mounting)
        return;
    if (j.rc[0] && !busy_logged_)
        fprintf(stderr, "funeos: sd BLKRRPART %s: %s\n", disk_.c_str(), strerror(j.rc[0]));
    if (j.rc[1]) {
        fprintf(stderr, "funeos: sd %s layout: %s: %s\n", disk_.c_str(), j.text.c_str(), strerror(j.rc[1]));
        if (j.rc[1] == EAGAIN && (j.text == "gpt" || (j.text == "partition table not listed" && !j.rc[0])))
            disk_target();
        mount_exit(SdState::Unmounted);
        return;
    }
    log_event("funeos: sd %s layout %s\n", disk_.c_str(), card_layout_line(j.lay).c_str());
    if (board::kRecoveryCard && !j.rec)
        log_event("funeos: sd %s: recovery cannot read this card\n", disk_.c_str());
    part_ = j.lay.node.empty() ? "" : p_.dev + "/" + j.lay.node;
    rec_ = j.rec;
    cover_ = j.cover;
    mount_type_ = card_mount_type(j.lay.fs);
    foreign_ = j.lay.foreign;
    if (!board::kCardNodesMdev) {
        node_ready();
        return;
    }
    if (j.seq < 0) {
        if (!busy_logged_)
            fprintf(stderr, "funeos: sd %s not read\n", p_.uevent_seq.c_str());
        node_ready();
        return;
    }
    mstep_ = Mstep::Seq;
    seq_ = j.seq;
    seq_at_ = now();
}

void SdMachine::seq_poll()
{
    if (access(p_.mdev_seq.c_str(), R_OK) != 0) {
        if (!seq_missing_logged_) {
            seq_missing_logged_ = true;
            fprintf(stderr, "funeos: sd %s: %s\n", p_.mdev_seq.c_str(), strerror(errno));
        }
        node_ready();
        return;
    }
    std::string t = trim(read_small(p_.mdev_seq));
    int64_t waited = now() - seq_at_;
    bool num = numeric(t.c_str());
    if (num && (int64_t)strtoull(t.c_str(), nullptr, 10) > seq_) {
        node_ready();
        return;
    }
    if (waited < kSeqWaitMs)
        return;
    if (!busy_logged_) {
        std::string held = t.empty() ? "nothing" : num ? t : std::to_string(t.size()) + " bytes";
        fprintf(stderr, "funeos: sd %s holds %s after %lld ms, uevent seqnum %lld\n", p_.mdev_seq.c_str(),
                held.c_str(), (long long)waited, (long long)seq_);
    }
    node_ready();
}

void SdMachine::node_ready()
{
    std::string n = vol_node();
    if (n.empty()) {
        fprintf(stderr, "funeos: sd %s lists no volume node\n", disk_.c_str());
        disk_target();
        mount_exit(SdState::Unmounted);
        return;
    }
    unsigned maj = 0, min = 0;
    if (!part_node(disk_, n, &maj, &min)) {
        if (++part_tries_ < 3) {
            mstep_ = Mstep::Node;
            node_at_ = now() + 1000;
            return;
        }
        if (!exists(node_sys(p_.block, disk_, n)) || !maj || ops_.mknod(part_, maj, min) != 0) {
            fprintf(stderr, "funeos: sd %s missing\n", part_.c_str());
            mount_exit(SdState::Unmounted);
            return;
        }
        log_event("funeos: sd created %s %u:%u\n", part_.c_str(), maj, min);
    }
    if (::mkdir(p_.mnt.c_str(), 0777) != 0) {
        int e = errno;
        if (e == EEXIST && dir_kind() == 1)
            e = 0;
        else if (e == EEXIST && free_point())
            e = ::mkdir(p_.mnt.c_str(), 0777) == 0 ? 0 : errno;
        if (e) {
            if (e == EEXIST)
                fprintf(stderr, "funeos: sd %s is not an empty directory, no mount\n", p_.mnt.c_str());
            else
                fprintf(stderr, "funeos: sd mkdir %s: %s\n", p_.mnt.c_str(), strerror(e));
            mount_exit(SdState::Unmounted);
            return;
        }
    }
    hooks_.step(SdStep::Mkdir);
    read_volume();
}

void SdMachine::disk_target()
{
    if (hw_ro())
        return;
    part_ = p_.dev + "/" + disk_;
    rec_ = cover_ = false;
    mount_failed_ = true;
}

void SdMachine::read_volume()
{
    mstep_ = Mstep::Volume;
    std::string part = part_, cid = p_.block + "/" + disk_ + "/device/cid";
    bool label = fmt_note_ == 2, made = fmt_note_ == 1;
    bool backup = !trim(read_small(p_.fix_pend)).empty();
    std::string old = "-";
    std::vector<FatFmtLine> lines;
    int e = 0;
    if (label && fat_fmt_read(p_.fmt_pend, &lines, &e)) {
        std::string now_cid = trim(read_small(cid));
        for (const FatFmtLine& l : lines)
            if (l.cid == now_cid)
                old = l.serial;
    }
    io("volume",
       [part, label, made, cid, backup, old](SysOps& ops, SdJob& j) {
           int f = made ? ops.flush(part) : 0;
           j.rc = {ops.volume(part, &j.vol), f};
           if (backup)
               ops.backup_volume(part, &j.vol2);
           j.cid = trim(read_small(cid));
           j.ok = {label && made_here(part, old)};
       },
       [this](SdJob& j) { volume_done(j); });
}

void SdMachine::volume_done(SdJob& j)
{
    if (state_ != SdState::Mounting)
        return;
    landed(j);
    if (reread_) {
        reread_ = false;
        if (j.rc[0] == kFatClean || (j.rc[0] == kFatNotChecked && j.vol.scale >= 2)) {
            vol_ = j.vol;
            have_vol_ = true;
            mount_type_ = card_mount_type(j.vol.fs);
        }
        mount_now(reread_need_, reread_ro_);
        return;
    }
    if (fmt_note_ == 1 && j.rc[1]) {
        fprintf(stderr, "funeos: sd format: flush %s: %s, %s kept\n", part_.c_str(), strerror(j.rc[1]),
                p_.fmt_pend.c_str());
        mount_failed_ = true;
        ::rmdir(p_.mnt.c_str());
        mount_exit(SdState::Unmounted);
        return;
    }
    if (fmt_note_ == 1 || (fmt_note_ == 2 && j.ok[0]))
        fmt_drop(j.cid);
    if (!fmt_gate(j))
        return;
    if (board::kFormatK && fmt_note_ == 1 && !j.rc[1] && !j.vol.fs.empty())
        hooks_.card_made(j.vol, j.cid);
    label_ok_ = j.ok[0];
    bool asked = wants_check(disk_, j.rc[0], j.vol), need = asked && !detached_present_;
    if (asked && !need)
        record("deep");
    fix_card_ = false;
    int want = detached_present_ ? 0 : repair_wanted(j);
    if (want == 2) {
        fprintf(stderr, "funeos: sd repair pending and tried twice, the check only\n");
        mount_now(true, false);
        return;
    }
    if (want == 4) {
        fprintf(stderr, "funeos: sd repair pending with a torn sector, card read only, no check\n");
        check_note(SdNote::ErrorsComputer, forced_);
        forced_ = false;
        mount_now(false, true);
        return;
    }
    if (want == 5) {
        fprintf(stderr, "funeos: sd repair pending on a card only CHECK CARD checks, card read only, no check\n");
        check_note(SdNote::ErrorsCheck, false);
        mount_now(false, true);
        return;
    }
    if (want == 3)
        hooks_.note(SdNote::RepairBattery);
    if (want == 1 && lun_empty()) {
        fix_need_ = need;
        mstep_ = Mstep::Repair;
        run_step(RunStep::Repair);
        std::string part = part_, block = p_.block, d = disk_, n = vol_node();
        io("claim",
           [part, block, d, n](SysOps& ops, SdJob& c) {
               int fd = -1;
               uint64_t size = 0;
               c.rc = {ops.claim_rw(part, &fd)};
               c.fd = fd;
               if (!read_node(block, d, n, &size, &c.text))
                   c.text.clear();
           },
           [this](SdJob& c) { repair_claimed(c); });
        return;
    }
    mount_now(need, false);
}

bool SdMachine::reads_exfat() const
{
    return (have_cap_ && cap_.type == "exfat") || read_small(p_.filesystems).find("\texfat") != std::string::npos;
}

void SdMachine::mount_now(bool need, bool ro_only)
{
    std::string type = mount_type_;
    bool exfat = type == "exfat", wp = hw_ro();
    if (part_.empty()) {
        fprintf(stderr, "funeos: sd %s has no volume node, not mounted\n", disk_.c_str());
        ::rmdir(p_.mnt.c_str());
        mount_exit(SdState::Unmounted);
        return;
    }
    if (type.empty() || (exfat && !reads_exfat())) {
        std::string what = !type.empty()      ? "exfat not supported by this kernel"
                           : foreign_.empty() ? part_ + " holds no fat or exfat volume"
                                              : part_ + " holds " + foreign_ + ", no fat or exfat volume";
        fprintf(stderr, "funeos: sd %s\n", what.c_str());
        ::rmdir(p_.mnt.c_str());
        bool other = type.empty() && !foreign_.empty();
        if (wp) {
            if (!ro_noted_) {
                ro_noted_ = true;
                fprintf(stderr, "funeos: sd %s is read only\n", disk_.c_str());
                hooks_.note(other ? SdNote::CardForeign : SdNote::ReadOnly);
            }
        } else {
            if (run_.live)
                hooks_.note(other ? SdNote::CardForeign : SdNote::CardError);
            fail_record(p_.fail, "sd", "mount " + what);
            mount_failed_ = true;
        }
        mount_exit(SdState::Unmounted);
        return;
    }
    bool cap = have_cap_ && !left_ && cap_.type == type;
    std::vector<std::pair<std::string, MountOpts>> tries = {
        {type, mount_opts(exfat ? board::kCardGroup : cap ? cap_.opts : board::kVfatData)}};
    if (wp || exfat_ro(type))
        tries[0].second.flags |= MS_RDONLY;
    closed_was_.clear();
    if (!need && !ro_only && !(tries[0].second.flags & MS_RDONLY) && !unclose()) {
        fprintf(stderr, "funeos: sd check record %s not reopened, card read only\n", p_.record.c_str());
        hooks_.note(SdNote::ReadOnly);
        ro_only = true;
    }
    unsigned long flags = need || ro_only ? (unsigned long)MS_RDONLY : 0ul;
    std::string part = part_, mnt = p_.mnt;
    mstep_ = Mstep::Mount;
    io("mount",
       [part, mnt, tries, flags](SysOps& ops, SdJob& j) {
           const auto& t = tries[0];
           j.rc = {ops.mount(part, mnt, t.first, t.second.flags | flags, t.second.data)};
       },
       [this, tries, need, ro_only, wp](SdJob& j) { mount_done(j, tries, need, ro_only, wp); });
}

void SdMachine::mount_done(SdJob& j, const std::vector<std::pair<std::string, MountOpts>>& tries, bool need,
                           bool ro_only, bool wp)
{
    if (state_ != SdState::Mounting)
        return;
    bool ok = !j.rc.empty() && j.rc.back() == 0, busy = true;
    for (size_t i = 0; i < j.rc.size(); i++) {
        const auto& t = tries[i];
        int e = j.rc[i];
        if (!e) {
            log_event("funeos: sd mounted %s %s%s%s\n", part_.c_str(), t.first.c_str(), t.second.data.empty() ? "" : " ",
                      t.second.data.c_str());
            busy_logged_ = false;
            break;
        }
        busy = busy && e == EBUSY;
        if (e != EBUSY || !busy_logged_)
            fprintf(stderr, "funeos: sd mount %s %s: %s\n", part_.c_str(), t.first.c_str(), strerror(e));
    }
    std::string was;
    was.swap(closed_was_);
    if (!ok) {
        if (!was.empty())
            rec(vol_, [&](FatRecord& r) { r.closed = was; });
        if (run_.live && (busy || !wp))
            hooks_.note(SdNote::CardError);
        if (busy ? !busy_logged_ : !wp) {
            std::string what = "mount";
            for (size_t i = 0; i < j.rc.size(); i++)
                what += (i ? ", " : " ") + tries[i].first + " " + strerror(j.rc[i]);
            fail_record(p_.fail, "sd", what);
        }
        if (busy)
            busy_logged_ = true;
        ::rmdir(p_.mnt.c_str());
        if (busy) {
            kick_ = true;
            if (detached_present_ && !held_logged_) {
                held_logged_ = true;
                fprintf(stderr, "funeos: sd old mount still held\n");
            }
        } else if (wp) {
            if (!ro_noted_) {
                ro_noted_ = true;
                fprintf(stderr, "funeos: sd %s is read only\n", disk_.c_str());
                hooks_.note(SdNote::ReadOnly);
            }
        } else {
            mount_failed_ = true;
        }
        mount_exit(SdState::Unmounted);
        return;
    }
    MountLine own;
    if (mounted(&own) && !ours(own)) {
        drop_mount(own);
        return;
    }
    menu_over();
    detached_present_ = held_logged_ = false;
    ro_noted_ = ro_by_check_ = false;
    if (ro_only) {
        ro_noted_ = ro_by_check_ = true;
        append(AppendKind::Restart);
    } else if (need) {
        ro_noted_ = ro_by_check_ = true;
        if (!start_check(part_)) {
            if (have_vol_ && pend_has(vol_))
                finish_mount();
            else
                remount_rw([this](bool) {
                    if (state_ == SdState::Mounting)
                        finish_mount();
                });
            return;
        }
    } else {
        if (wp) {
            log_event("funeos: sd %s is write protected, mounted read only\n", disk_.c_str());
            hooks_.note(SdNote::ReadOnly);
            mode_ro();
        } else if (exfat_ro(tries[j.rc.size() - 1].first)) {
            mode_ro();
        } else {
            rw_mark();
            append(mount_kind_);
        }
    }
    finish_mount();
}

void SdMachine::adopt_done(SdJob& j, bool rw, bool mode, bool wp)
{
    if (state_ != SdState::Mounting)
        return;
    if (adopt_ != Adopt::Kept && (j.rc[1] || j.lay.node != vol_node())) {
        if (j.rc[1])
            fprintf(stderr, "funeos: sd %s layout: %s: %s\n", disk_.c_str(), j.text.c_str(), strerror(j.rc[1]));
        else
            fprintf(stderr, "funeos: sd %s is not the card volume %s, umount\n", part_.c_str(),
                    j.lay.node.empty() ? "none" : j.lay.node.c_str());
        if (boot_run_ > 0) {
            kill_fatck(boot_run_);
            ::unlink(p_.check_marker.c_str());
        }
        mount_exit(SdState::Unmounted);
        dead_retry(present(disk_));
        return;
    }
    if (adopt_ != Adopt::Kept) {
        rec_ = j.rec;
        cover_ = j.cover;
    }
    landed(j);
    if (adopt_ != Adopt::Kept) {
        have_vol_ = j.rc[0] == kFatClean || (j.rc[0] == kFatNotChecked && j.vol.scale >= 2);
        if (have_vol_)
            vol_ = j.vol;
    }
    std::string menu = read_small(p_.menu);
    loose_ = menu.compare(0, 12, "rw unchecked") == 0;
    if (loose_)
        log_event("funeos: sd mounted with no check by the recovery menu, no logs and no close stamp until a check\n");
    bool sure = rw && !loose_;
    bool left = adopt_ != Adopt::Kept && !rw && !mode && boot_run_ <= 0 && !exists(p_.check_marker) &&
                menu.compare(0, 3, "ro ") == 0;
    if (left) {
        log_event("funeos: sd left read only by the recovery menu, %s\n", trim(menu).c_str());
        restart_check_ = true;
    }
    if (adopt_ == Adopt::Boot && !left) {
        if (boot_run_ > 0) {
            check_ = boot_run_;
            check_own_ = false;
            check_until_ = ops_.now_ms() + j.vol.scale * kCheckMs + kCheckSlackMs;
            ro_noted_ = ro_by_check_ = !rw;
            log_event("funeos: sd check %d still runs\n", (int)boot_run_);
            append(AppendKind::Restart);
        } else if (exists(p_.check_marker)) {
            ro_noted_ = ro_by_check_ = !rw;
            boot_end_ = true;
        } else {
            append(sure ? adopt_kind(j) : AppendKind::Restart);
            single_ = sure && known_single();
            if (rw)
                opened();
        }
        boot_run_ = 0;
    } else {
        if (adopt_ != Adopt::Kept)
            ro_noted_ = false;
        bool again = restart_check_;
        restart_check_ = false;
        if (again && start_check(part_)) {
            ro_noted_ = ro_by_check_ = true;
        } else if (again && !rw) {
            if (have_vol_ && pend_has(vol_)) {
                ro_noted_ = ro_by_check_ = true;
                finish_mount();
            } else {
                remount_rw([this](bool) {
                    if (state_ == SdState::Mounting)
                        finish_mount();
                });
            }
            return;
        } else if (!again) {
            append(sure ? adopt_kind(j) : AppendKind::Restart);
            if (rw && adopt_ == Adopt::Check)
                opened();
        }
    }
    if (mode && !rw) {
        if (wp && !ro_noted_) {
            log_event("funeos: sd %s is write protected, mounted read only\n", disk_.c_str());
            hooks_.note(SdNote::ReadOnly);
        }
        mode_ro();
    }
    finish_mount();
}

bool SdMachine::ident_same(const SdJob& j) const
{
    return ident_on_ && j.vol.fs == ident_.fs && j.vol.has_serial == ident_.has_serial &&
           j.vol.serial == ident_.serial && j.vol.sectors == ident_.sectors && j.cid == ident_cid_;
}

void SdMachine::landed(SdJob& j)
{
    bool same = ident_same(j);
    ident_quiet_ = adopt_ == Adopt::Kept && ident_on_ && (same || j.vol.fs.empty());
    if (ident_quiet_ || same)
        return;
    ident_ = j.vol;
    ident_cid_ = j.cid;
    ident_on_ = true;
    hooks_.card_ident(&ident_, ident_cid_);
}

void SdMachine::finish_mount()
{
    MountLine own;
    if (mounted(&own) && !ours(own)) {
        if (adopt_ == Adopt::None)
            drop_mount(own);
        else
            refuse(own);
        return;
    }
    Adopt a = adopt_;
    adopt_ = Adopt::None;
    bool quiet = ident_quiet_;
    ident_quiet_ = false;
    set(SdState::Mounted);
    if (a == Adopt::Kept && !quiet)
        run_begin(RunTrigger::Kept);
    if (quiet) {
        if (run_.step == RunStep::Mount || run_.step == RunStep::Repair)
            run_end("quiet");
    } else if (run_.live) {
        run_step(RunStep::Handover);
    }
    MountLine m;
    bool mt = mounted(&m);
    if (!check_)
        forced_ = false;
    bool left = left_;
    left_ = false;
    if (absent_) {
        absent_ = false;
        mounts_++;
    }
    hooks_.card_masked(mt && mount_masked(m.opts));
    hooks_.resume(left);
    if (!quiet && mt)
        hooks_.card_mounted(names_key(m));
    hooks_.raw_ok(!mt || !(mount_opts(m.opts).flags & MS_RDONLY) || ro_by_check_ || hw_ro() || exfat_ro(m));
    if (a != Adopt::Boot && a != Adopt::Kept)
        hooks_.rescan();
    hooks_.drain();
    if (boot_end_) {
        boot_end_ = false;
        check_end();
    }
    if (state_ == SdState::Mounted) {
        std::string d2 = disk();
        if (!present(d2))
            pull();
        else if (!mounted())
            lost();
    }
    format_note(state_ == SdState::Mounted);
}

void SdMachine::mount_exit(SdState s)
{
    run_end(sd_state_name(s));
    fmt_type_ = false;
    adopt_ = Adopt::None;
    ident_quiet_ = false;
    boot_run_ = 0;
    boot_end_ = false;
    if (!check_)
        forced_ = false;
    set(s);
    if (s == SdState::Unmounted)
        hooks_.card_error();
    hooks_.drain();
    format_note(false);
}

void SdMachine::format_note(bool ok)
{
    if (fmt_note_ < 0) {
        if (fmt_live_) {
            format_over(false);
            if (board::kFormatK)
                hooks_.note(SdNote::FormatFailed);
        }
        return;
    }
    bool fine = ok && (fmt_note_ == 1 || (fmt_note_ == 2 && label_ok_));
    fmt_note_ = -1;
    format_over(fine);
    hooks_.note(fine ? SdNote::Formatted : SdNote::FormatFailed);
}

void SdMachine::format_over(bool ok)
{
    if (!fmt_live_)
        return;
    fmt_live_ = false;
    fmt_fs_ = FormatFs::Fat32;
    fmt_whole_ = false;
    hooks_.format_end(fmt_spawned_, ok);
}

bool SdMachine::begin_release(SdThen t)
{
    hold(HoldKind::Release);
    then_ = t;
    phase_ = Phase::Hold;
    deadline_ = now() + kReleaseMs;
    ui_end_ = cancel_ = false;
    set(SdState::Releasing);
    release_mark(t);
    advance_release();
    return true;
}

void SdMachine::release_mark(SdThen t)
{
    std::string text = std::string(sd_then_name(t)) + " " + std::to_string(clock_ms(CLOCK_BOOTTIME)) + "\n";
    if (!write_atomic(p_.release, text.data(), text.size()))
        fprintf(stderr, "funeos: sd release marker %s not written\n", p_.release.c_str());
}

void SdMachine::back_mounted() { set(SdState::Mounted); }

void SdMachine::then_note()
{
    if (then_ == SdThen::Format)
        format_over(false);
    if (rerun_) {
        rerun_ = false;
        return;
    }
    switch (then_) {
    case SdThen::Export:
        hooks_.note(SdNote::ExportFailed);
        return;
    case SdThen::Format:
        hooks_.note(SdNote::FormatFailed);
        return;
    case SdThen::Check:
        hooks_.note(SdNote::NotChecked);
        return;
    case SdThen::Eject:
        hooks_.note(SdNote::Busy);
        return;
    }
}

void SdMachine::advance_release()
{
    if (state_ != SdState::Releasing)
        return;
    if (phase_ != Phase::Hold) {
        if (!ui_end_ && phase_ == Phase::Flush && now() >= deadline_) {
            ui_end_ = true;
            then_note();
        }
        return;
    }
    if (!hooks_.held() || io_.busy()) {
        if (now() >= deadline_)
            release_timeout();
        return;
    }
    if (busy()) {
        back_mounted();
        hooks_.resume(false);
        if (then_ == SdThen::Format)
            format_over(false);
        if (!rerun_)
            hooks_.note(SdNote::Busy);
        rerun_ = false;
        artfix_end();
        return;
    }
    std::string mnt = p_.mnt;
    restart_check_ = checking();
    stop_check();
    MountLine m;
    if (mounted(&m)) {
        cap_ = m;
        cap_.opts = masked_opts(rw_opts(m.opts));
        have_cap_ = true;
    }
    phase_ = Phase::Flush;
    io("flush",
       [mnt](SysOps& ops, SdJob& j) {
           ops.syncfs(mnt);
           j.rc = {ops.umount(mnt)};
       },
       [this](SdJob& j) { flush_done(j); });
}

void SdMachine::release_timeout()
{
    std::string names;
    for (const SdTask& t : hooks_.unheld())
        names += (names.empty() ? "" : ", ") + t.name;
    fprintf(stderr, "funeos: sd release timed out, readers %s\n", names.empty() ? "none" : names.c_str());
    back_mounted();
    hooks_.resume(false);
    artfix_end();
    then_note();
}

void SdMachine::flush_done(SdJob& j)
{
    if (state_ != SdState::Releasing)
        return;
    int e = j.rc[0];
    if (e) {
        fprintf(stderr, "funeos: sd umount: %s\n", strerror(e));
        if (then_ == SdThen::Format)
            format_over(false);
        if (!ui_end_ && !cancel_ && !rerun_)
            hooks_.note(SdNote::Busy);
        rerun_ = false;
        artfix_end();
        begin_mount(Adopt::Kept);
        return;
    }
    ::rmdir(p_.mnt.c_str());
    ::unlink(p_.card_rw.c_str());
    ro_by_check_ = restart_check_ = artfix_ = false;
    hooks_.step(SdStep::Rmdir);
    if (ui_end_ || cancel_) {
        begin_mount(Adopt::None, then_trigger());
        return;
    }
    release_tail();
}

void SdMachine::release_tail()
{
    phase_ = Phase::Tail;
    if (then_ == SdThen::Check) {
        forced_ = !rerun_ || (have_vol_ && vol_.scale >= 2);
        rerun_ = false;
        begin_mount(Adopt::None, RunTrigger::CheckCard);
        return;
    }
    if (then_ == SdThen::Format) {
        format_tail();
        return;
    }
    if (then_ == SdThen::Eject) {
        hold(HoldKind::Gone);
        left_ = out_ = true;
        set(SdState::Unmounted);
        log_event("funeos: sd card ejected\n");
        hooks_.note(SdNote::Ejected);
        return;
    }
    if (mounted() || !lun_empty()) {
        begin_mount(Adopt::None, RunTrigger::ExportEnd);
        return;
    }
    if (have_vol_)
        record("deep");
    if (!unclose()) {
        fprintf(stderr, "funeos: sd check record %s not reopened, no export\n", p_.record.c_str());
        hooks_.note(SdNote::ExportFailed);
        begin_mount(Adopt::None, RunTrigger::ExportEnd);
        return;
    }
    lun_begin();
}

void SdMachine::lun_begin()
{
    phase_ = Phase::Lun;
    std::string d = disk(), dk = p_.dev + "/" + d, v = dev_path(d), lun = p_.lun, block = p_.block;
    unsigned num = part_num(d, vol_node());
    bool type = !hw_ro() && num;
    io("lun",
       [dk, v, lun, block, d, num, type](SysOps& ops, SdJob& j) {
           int fd = -1;
           int c = ops.claim(dk, &fd);
           int e = 0;
           if (!c) {
               if (type)
                   part_job(ops, fd, block, d, num, false, false, j);
               e = ops.put(lun, v);
               j.text = trim(read_small(lun));
               if (e || j.text != v)
                   ops.put(lun, "\n");
               ops.drop(fd);
           }
           j.rc = {c, e};
       },
       [this, v](SdJob& j) { lun_done(j, v); });
}

void SdMachine::lun_done(SdJob& j, const std::string& v)
{
    part_log(j);
    if (state_ != SdState::Releasing)
        return;
    int c = j.rc[0], e = j.rc[1];
    if (c) {
        fprintf(stderr, "funeos: sd export: claim %s: %s\n", disk().c_str(), strerror(c));
        if (!cancel_)
            hooks_.note(c == EBUSY ? SdNote::Busy : SdNote::CardError);
        begin_mount(Adopt::None, RunTrigger::ExportEnd);
        return;
    }
    if (!e && j.text == v) {
        left_ = true;
        clear_refused_ = false;
        set(SdState::Exported);
        hooks_.step(SdStep::LunWrite);
        return;
    }
    fprintf(stderr, "funeos: sd lun write %s: %s, read back [%s]\n", v.c_str(), e ? strerror(e) : "ok", j.text.c_str());
    if (!cancel_)
        hooks_.note(SdNote::ExportFailed);
    begin_mount(Adopt::None, RunTrigger::ExportEnd);
}

bool SdMachine::unmounted_export() const
{
    return state_ == SdState::Unmounted && !keep_ && !detaching_ && !io_failed_ && present(disk()) && !mounted() &&
           lun_empty();
}

bool SdMachine::export_card()
{
    if (observe())
        return false;
    if (state_ == SdState::Releasing && then_ == SdThen::Export && !ui_end_)
        return true;
    if (unmounted_export()) {
        if (!unclose_all()) {
            fprintf(stderr, "funeos: sd check record %s not reopened, no export\n", p_.record.c_str());
            hooks_.note(SdNote::ExportFailed);
            return false;
        }
        hold(HoldKind::Gone);
        then_ = SdThen::Export;
        ui_end_ = cancel_ = false;
        set(SdState::Releasing);
        release_mark(SdThen::Export);
        lun_begin();
        return true;
    }
    if (state_ != SdState::Mounted) {
        if (state_ != SdState::Exported)
            hooks_.note(state_ == SdState::CardOut                                          ? SdNote::CardOut
                        : state_ == SdState::Formatting || state_ == SdState::Releasing ? SdNote::Busy
                                                                                          : SdNote::CardError);
        return false;
    }
    return begin_release(SdThen::Export);
}

bool SdMachine::eject_card()
{
    if (observe())
        return false;
    if (state_ == SdState::Releasing && then_ == SdThen::Eject && !ui_end_)
        return true;
    if (state_ == SdState::Unmounted && out_) {
        hooks_.note(SdNote::Ejected);
        return true;
    }
    if (state_ != SdState::Mounted) {
        hooks_.note(state_ == SdState::CardOut     ? SdNote::CardOut
                    : state_ == SdState::Exported  ? SdNote::EjectFirst
                    : state_ == SdState::Unmounted ? SdNote::CardError
                                                   : SdNote::Busy);
        return false;
    }
    return begin_release(SdThen::Eject);
}

bool SdMachine::remount_card()
{
    if (observe() || state_ != SdState::Unmounted || !out_)
        return false;
    out_ = false;
    begin_mount(Adopt::None, RunTrigger::ExportEnd);
    return true;
}

bool SdMachine::unexport(bool remount, bool quiet)
{
    if (observe())
        return false;
    if (state_ != SdState::Exported)
        return lun_empty();
    if (clearing_)
        return true;
    clearing_ = true;
    std::string lun = p_.lun;
    io("clear",
       [lun](SysOps& ops, SdJob& j) {
           j.rc = {ops.put(lun, "\n")};
           j.text = trim(read_small(lun));
       },
       [this, remount, quiet](SdJob& j) {
           clearing_ = false;
           if (state_ != SdState::Exported)
               return;
           int e = j.rc[0];
           if (e || !j.text.empty()) {
               clear_refused_ = true;
               if (!quiet) {
                   fprintf(stderr, "funeos: sd lun clear: %s, read back [%s]\n", e ? strerror(e) : "ok",
                           j.text.c_str());
                   hooks_.note(SdNote::EjectFirst);
               }
               return;
           }
           clear_refused_ = false;
           set(SdState::Unmounted);
           hooks_.step(SdStep::LunClear);
           if (remount)
               begin_mount(Adopt::None, RunTrigger::ExportEnd);
           else
               parked_ = true;
       });
    return state_ != SdState::Exported || clearing_;
}

void SdMachine::cancel()
{
    if (state_ != SdState::Releasing || then_ != SdThen::Export || cancel_)
        return;
    log_event("funeos: sd release cancelled\n");
    if (phase_ == Phase::Hold) {
        back_mounted();
        hooks_.resume(false);
        return;
    }
    cancel_ = true;
}

void SdMachine::abort()
{
    run_end("power off");
    if (state_ == SdState::Releasing && phase_ == Phase::Hold)
        back_mounted();
    abandon();
    adopt_ = Adopt::None;
}

void SdMachine::power_release(int64_t bound, bool repair, bool recovery)
{
    if (!board::kSdManaged) {
        abandon();
        park();
        return;
    }
    bool fixing = fix_ > 0;
    stop_check();
    stop_fix(true);
    stop_pend();
    abandon();
    ::unlink(p_.holders.c_str());
    int64_t start = clock_ms(CLOCK_MONOTONIC), grace = repair && fixing ? std::max(bound, kCheckSlackMs) : bound,
            end = start + bound, cap = end + 1000;
    while (!stopped_.empty() && clock_ms(CLOCK_MONOTONIC) < start + grace) {
        reap_checks();
        if (!stopped_.empty())
            usleep(20000);
    }
    reap_checks();
    if (!stopped_.empty()) {
        fprintf(stderr, "funeos: sd power off, %d stopped runs still going, killed\n", (int)stopped_.size());
        for (pid_t s : stopped_)
            kill_fatck(s);
    }
    auto wait = [&] {
        while (io_.running() && clock_ms(CLOCK_MONOTONIC) < end)
            usleep(20000);
        auto t = io_.take();
        if (t && t->fd >= 0) {
            ops_.drop(t->fd);
            t->fd = -1;
        }
    };
    wait();
    if (!io_.busy() && state_ != SdState::Exported && !lun_empty()) {
        std::string lun = p_.lun;
        auto c = std::make_shared<SdJob>();
        c->name = "clear";
        c->run = [lun](SysOps& ops, SdJob& r) { r.rc = {ops.put(lun, "\n")}; };
        io_.start(c);
        wait();
        fprintf(stderr, "funeos: sd power off with the lun set, clear: %s\n",
                c->failed ? "refused" : !c->done.load() ? "still running" : c->rc[0] ? strerror(c->rc[0]) : "ok");
    }
    auto held = [this](const std::string& why) {
        std::string h = holders(), hn = h.empty() ? "none" : h, text = hn + "\n";
        if (!write_atomic(p_.holders, text.data(), text.size(), "", board::kDataMode))
            fprintf(stderr, "funeos: sd holders %s not written\n", p_.holders.c_str());
        fail_record(p_.fail, "sd", "busy power " + why + hn);
        return hn;
    };
    MountLine m;
    if (mounted(&m) && io_.busy()) {
        std::string hn = held(std::string("io ") + io_.name() + " running, ");
        fprintf(stderr, "funeos: sd power off, io %s still running, held by %s, mount kept\n", io_.name(), hn.c_str());
    } else if (mounted(&m)) {
        bool lock = board::kRescue && cardfw_counts(), took = !lock || card_lock();
        while (!took && clock_ms(CLOCK_MONOTONIC) < end) {
            usleep(20000);
            took = card_lock();
        }
        if (!took) {
            std::string lp = lock_pid(AT_FDCWD, kCardfwLock);
            lp = lp.empty() ? lock_pid(AT_FDCWD, kCardfwLockOld) : lp;
            lp = lp.empty() ? "?" : lp;
            std::string hn = held("card writer lock held by " + lp + ", ");
            fprintf(stderr, "funeos: sd power off, card writer lock held by %s, held by %s, not unmounted\n",
                    lp.c_str(), hn.c_str());
            park();
            return;
        }
        std::string mnt = p_.mnt, n = node_of(p_.block, disk_, m.src), part = p_.dev + "/" + n;
        if ((mount_opts(m.opts).flags & MS_RDONLY) && !ro_by_check_ && !hw_ro() && !exfat_ro(m))
            record("deep");
        std::string line = record_line();
        bool own = (mount_opts(m.opts).flags & MS_RDONLY) || rw_marked();
        bool vol = !loose_ && !line.empty() && own && dev_match(disk_, n) == DevMatch::Same;
        ::unlink(p_.card_rw.c_str());
        auto j = std::make_shared<SdJob>();
        j->name = "umount";
        j->run = [mnt, part, vol](SysOps& ops, SdJob& r) {
            int e = ops.umount(mnt);
            r.rc = {e, !e && vol ? ops.volume(part, &r.vol) : kFatIo};
        };
        io_.start(j);
        end = std::min(cap, std::max(end, clock_ms(CLOCK_MONOTONIC) + 1000));
        while (io_.running() && clock_ms(CLOCK_MONOTONIC) < end)
            usleep(20000);
        bool done = j->done.load() && !j->failed;
        if (lock && (j->done.load() || j->failed))
            card_unlock();
        if (!done || j->rc[0]) {
            std::string hn = held(done ? "" : j->failed ? "umount refused, " : "umount running, ");
            fprintf(stderr, "funeos: sd power off umount %s, held by %s, mount kept\n",
                    done ? strerror(j->rc[0]) : j->failed ? "refused" : "still running", hn.c_str());
        }
        if (done && !j->rc[0] && j->rc[1] == kFatClean && fat_key(j->vol) == fat_key(vol_)) {
            FatRecord was = fat_record(line);
            std::string fp = board::kRecoveryCardRw && recovery ? "" : j->vol.fp;
            rec(vol_, [&](FatRecord& r) { r.closed = fp; });
            uint64_t size = 0;
            std::string from;
            if (repair && was.fix && !was.torn && was.fixfail < 2 && read_node(p_.block, disk_, n, &size, &from)) {
                std::string want = dev_path(n) + " " + fat_vol(vol_.serial, vol_.total) + " " + from + "\n";
                if (!write_atomic(p_.fix_want, want.data(), want.size()))
                    fprintf(stderr, "funeos: sd repair want %s not written\n", p_.fix_want.c_str());
                else
                    log_event("funeos: sd repair left to the launcher\n");
            }
        }
    }
    park();
}

void SdMachine::stray_lun()
{
    if (!io_.running() || std::string(io_.name()) != "lun")
        return;
    after_ = [this](SdJob&) {
        if (state_ == SdState::Releasing || state_ == SdState::Exported || lun_empty())
            return;
        std::string lun = p_.lun;
        io("clear", [lun](SysOps& ops, SdJob& j) { j.rc = {ops.put(lun, "\n")}; },
           [](SdJob& j) {
               fprintf(stderr, "funeos: sd lun of an abandoned export cleared: %s\n", j.rc[0] ? strerror(j.rc[0]) : "ok");
           });
    };
}

void SdMachine::pull()
{
    run_end("pull");
    fmt_type_ = false;
    stop_check();
    stop_fix();
    stop_pend();
    reread_ = false;
    ro_by_check_ = rerun_ = artfix_ = false;
    hold(HoldKind::Gone);
    have_cap_ = false;
    abandon();
    stray_lun();
    adopt_ = Adopt::None;
    format_note(false);
    if (!mounted()) {
        tidy();
        left_ = true;
        set(SdState::CardOut);
        return;
    }
    if (!present(disk())) {
        int e = ops_.detach(p_.mnt);
        if (e) {
            fprintf(stderr, "funeos: sd detach after pull: %s\n", strerror(e));
            set(SdState::Unmounted);
            hooks_.card_out();
            return;
        }
        tidy();
        left_ = true;
        set(SdState::CardOut);
        return;
    }
    detaching_ = detached_present_ = true;
    set(SdState::Unmounted);
    std::string mnt = p_.mnt;
    io("detach", [mnt](SysOps& ops, SdJob& j) { j.rc = {ops.detach(mnt)}; },
       [this](SdJob& j) {
           detaching_ = false;
           if (j.rc[0]) {
               fprintf(stderr, "funeos: sd detach after pull: %s\n", strerror(j.rc[0]));
               return;
           }
           tidy();
           left_ = true;
           set(SdState::CardOut);
       });
}

void SdMachine::lost()
{
    run_end("lost");
    stop_check();
    stop_fix();
    reread_ = false;
    ro_by_check_ = rerun_ = artfix_ = false;
    hold(HoldKind::Gone);
    abandon();
    stray_lun();
    tidy();
    kick_ = true;
    set(SdState::Unmounted);
    hooks_.card_error();
    format_note(false);
}

void SdMachine::dead_retry(bool pres)
{
    if (detaching_ || io_.busy())
        return;
    if (!pres) {
        int e = ops_.detach(p_.mnt);
        if (e) {
            fprintf(stderr, "funeos: sd detach: %s\n", strerror(e));
            return;
        }
        fprintf(stderr, "funeos: sd dead mount detached\n");
        tidy();
        set(SdState::CardOut);
        return;
    }
    MountLine m;
    bool mt = mounted(&m);
    if (mt && !ours(m)) {
        refuse(m);
        return;
    }
    std::string dn = disk(), n = mt ? node_of(p_.block, dn, m.src) : "";
    bool gone = mt && (n.empty() || dev_match(dn, n) == DevMatch::Different);
    std::string mnt = p_.mnt, key = mt ? m.src + " " + m.type + " " + m.opts : "";
    detaching_ = true;
    io("umount", [mnt](SysOps& ops, SdJob& j) { j.rc = {ops.umount(mnt)}; },
       [this, gone, mnt, key](SdJob& j) {
           detaching_ = false;
           int e = j.rc[0];
           if (e && e != EBUSY) {
               fprintf(stderr, "funeos: sd dead mount umount: %s\n", strerror(e));
               dropped(e, key, false);
               return;
           }
           if (!e) {
               tidy();
               begin_mount();
               return;
           }
           if (!gone) {
               dropped(e, key, false);
               return;
           }
           std::string h = holders();
           fprintf(stderr, "funeos: sd dead mount held by %s, detach\n", h.empty() ? "none" : h.c_str());
           if (!busy_noted_) {
               busy_noted_ = true;
               fail_record(p_.fail, "sd", "busy dead_retry " + (h.empty() ? std::string("none") : h));
           }
           detaching_ = true;
           io("detach", [mnt](SysOps& ops, SdJob& d) { d.rc = {ops.detach(mnt)}; },
              [this](SdJob& d) {
                  detaching_ = false;
                  if (d.rc[0]) {
                      fprintf(stderr, "funeos: sd detach: %s\n", strerror(d.rc[0]));
                      return;
                  }
                  fprintf(stderr, "funeos: sd dead mount detached\n");
                  detached_present_ = true;
                  tidy();
                  begin_mount();
              });
       });
}

bool SdMachine::ours(const MountLine& m) const
{
    std::string o = "," + m.opts + ",";
    if (board::kMtpId && o.find(",gid=" + std::to_string(board::kMtpId) + ",") == std::string::npos)
        return false;
    if (!mount_masked(m.opts))
        return false;
    if (m.type == "vfat")
        return names_key(m) == names_key(MountLine{"", "", "vfat", board::kVfatData});
    return m.type == "exfat" && o.find(",iocharset=utf8,") != std::string::npos &&
           (!exfat_ro(m) || (mount_opts(m.opts).flags & MS_RDONLY));
}

void SdMachine::refuse(const MountLine& m)
{
    refused_ = m.src + " " + m.type + " " + m.opts;
    held_state(refused_ + " is not a funeOS mount, card held", "foreign " + refused_);
}

void SdMachine::held_state(const std::string& line, const std::string& what)
{
    fprintf(stderr, "funeos: sd %s\n", line.c_str());
    if (!noted_) {
        noted_ = true;
        fail_record(p_.fail, "sd", what);
        hooks_.note(SdNote::CardError);
    }
    mount_exit(SdState::Unmounted);
}

bool SdMachine::holding(const MountLine* m, bool pres)
{
    if (!pres)
        return false;
    std::string key = m ? m->src + " " + m->type + " " + m->opts : "";
    if (!made_.empty()) {
        if (key == made_) {
            if (made_try_ && !io_.busy() && !made_held()) {
                made_links_.clear();
                if (holders(&made_links_).empty()) {
                    made_try_ = false;
                    made_umount();
                }
            }
            return true;
        }
        made_.clear();
        if (made_drop_ && !reused_) {
            reused_ = true;
            reuse_wait_ = node_mounted();
        } else if (!made_drop_ && !m) {
            begin_mount();
            return true;
        }
    }
    if (!refused_.empty()) {
        if (key == refused_)
            return true;
        refused_.clear();
        begin_mount();
        return true;
    }
    if (!reused_)
        return false;
    if (reuse_wait_ && !node_mounted()) {
        reused_ = false;
        begin_mount();
    }
    return true;
}

bool SdMachine::node_mounted() const
{
    std::string text = read_small(p_.mounts), d = disk();
    for (size_t a = 0; a < text.size();) {
        size_t b = text.find('\n', a), sp = text.find(' ', a);
        b = b == std::string::npos ? text.size() : b;
        if (sp < b && !node_of(p_.block, d, text.substr(a, sp - a)).empty())
            return true;
        a = b + 1;
    }
    return false;
}

void SdMachine::drop_mount(const MountLine& m)
{
    std::string key = m.src + " " + m.type + " " + m.opts, mnt = p_.mnt;
    mstep_ = Mstep::Drop;
    io("drop", [mnt](SysOps& ops, SdJob& j) { j.rc = {ops.umount(mnt)}; },
       [this, key](SdJob& j) {
           if (state_ == SdState::Mounting && mstep_ == Mstep::Drop)
               dropped(j.rc[0], key, true);
       });
}

void SdMachine::made_umount()
{
    std::string key = made_, mnt = p_.mnt;
    bool drop = made_drop_;
    io("umount", [mnt](SysOps& ops, SdJob& j) { j.rc = {ops.umount(mnt)}; },
       [this, key, drop](SdJob& j) {
           if (state_ == SdState::Unmounted && made_ == key)
               dropped(j.rc[0], key, drop);
       });
}

void SdMachine::dropped(int e, const std::string& key, bool drop)
{
    if (e && mounted()) {
        made_links_.clear();
        std::string h = holders(&made_links_), hn = h.empty() ? "none" : h;
        bool first = made_ != key;
        made_ = key;
        made_drop_ = drop;
        made_try_ = !h.empty();
        std::string what = drop          ? "foreign held " + hn
                           : e == EBUSY ? "busy dead_retry " + hn
                                        : std::string("dead_retry umount ") + strerror(e) + ", " + hn;
        if (first)
            held_state(key + (drop ? " is not a funeOS mount, our mount held by " : " held by ") + hn, what);
        return;
    }
    made_.clear();
    tidy();
    if (!drop) {
        begin_mount();
        return;
    }
    reused_ = true;
    reuse_wait_ = node_mounted();
    held_state(key + " is not a funeOS mount, card held", "foreign " + key);
}

bool SdMachine::under_mnt(const std::string& l) const
{
    return l == p_.mnt_name || l.compare(0, p_.mnt_name.size() + 1, p_.mnt_name + "/") == 0;
}

std::string SdMachine::holders(std::vector<std::string>* links) const
{
    std::string out;
    auto add = [&](const std::string& h, const std::string& at) {
        out += (out.empty() ? "" : ", ") + h;
        if (links)
            links->push_back(at);
    };
    if (DIR* d = opendir(p_.proc.c_str())) {
        while (dirent* e = readdir(d)) {
            if (!numeric(e->d_name))
                continue;
            std::string base = p_.proc + "/" + e->d_name, comm = trim(read_small(base + "/comm"));
            std::string who = std::string(e->d_name) + " " + (comm.empty() ? "?" : comm), c = link_of(base + "/cwd");
            if (under_mnt(c))
                add(who + " cwd " + c, base + "/cwd");
            if (DIR* f = opendir((base + "/fd").c_str())) {
                while (dirent* x = readdir(f)) {
                    std::string l = x->d_name[0] == '.' ? "" : link_of(base + "/fd/" + x->d_name);
                    if (under_mnt(l))
                        add(who + " fd " + x->d_name + " " + l, base + "/fd/" + x->d_name);
                }
                closedir(f);
            }
        }
        closedir(d);
    }
    if (self_maps())
        add("self maps", "maps");
    for (const SdTask& t : hooks_.unheld())
        add(t.name, "tasks");
    return out;
}

bool SdMachine::self_maps() const
{
    return read_small(p_.proc + "/self/maps").find(" " + p_.mnt_name + "/") != std::string::npos;
}

bool SdMachine::made_held() const
{
    for (const std::string& l : made_links_)
        if (l == "maps" ? self_maps() : l == "tasks" ? !hooks_.unheld().empty() : under_mnt(link_of(l)))
            return true;
    return false;
}

void SdMachine::check()
{
    seen_ = false;
    if (observe())
        return;
    if (parked_)
        return;
    io_done();
    reap_checks();
    run_tick();
    std::string d = disk();
    bool pres = present(d);
    bool changed = pres != last_present_ || d != last_disk_;
    bool kick = kick_ || changed;
    kick_ = false;
    if (changed) {
        ops_.volume_rearm();
        busy_logged_ = ro_noted_ = false;
        refused_.clear();
        made_.clear();
        reused_ = noted_ = busy_noted_ = false;
    }
    last_present_ = pres;
    last_disk_ = d;
    MountLine m;
    bool mt = mounted(&m);
    std::string n = mt ? node_of(p_.block, d, m.src) : "";
    bool ours_now = state_ == SdState::Mounted || state_ == SdState::Releasing;
    bool moved = mt && (n.empty() || dev_match(d, n) == DevMatch::Different || (ours_now && p_.dev + "/" + n != part_));
    switch (state_) {
    case SdState::Exported:
        if (!clearing_ && lun_empty()) {
            log_event("funeos: sd lun empty, host eject\n");
            ejected_ = true;
            set(SdState::Unmounted);
            begin_mount(Adopt::None, RunTrigger::ExportEnd);
        }
        return;
    case SdState::Mounted:
        if (!pres || moved) {
            pull();
        } else if (!mt) {
            lost();
        } else if (!ro_noted_ && (mount_opts(m.opts).flags & MS_RDONLY)) {
            turned_ro(m);
        } else if (back_due_ && now() >= back_due_ && !io_.busy()) {
            back_due_ = 0;
            remount_rw(nullptr);
        } else {
            seen_ = true;
            seen_mount_ = std::move(m);
        }
        return;
    case SdState::Releasing:
        if (!pres || moved)
            pull();
        else
            advance_release();
        return;
    case SdState::Mounting:
        if (!pres || moved)
            pull();
        else
            advance_mount();
        return;
    case SdState::Unmounted:
        if (out_ && pres && !mt && !changed)
            return;
        out_ = false;
        if (detaching_ || (io_failed_ && !kick) || holding(mt ? &m : nullptr, pres))
            return;
        if (mt && pres && !moved && dev_match(d, n) == DevMatch::Same && !exists(p_.marker))
            begin_mount(Adopt::Check);
        else if (mt)
            dead_retry(pres);
        else if (!pres) {
            tidy();
            set(SdState::CardOut);
        } else if (kick)
            begin_mount();
        return;
    case SdState::CardOut:
        if (detaching_)
            return;
        if (mt) {
            set(SdState::Unmounted);
            dead_retry(pres);
        } else if (pres) {
            left_ = true;
            begin_mount();
        }
        return;
    case SdState::Formatting:
        child();
        return;
    }
}

void SdMachine::turned_ro(const MountLine& m)
{
    mode_ro();
    fprintf(stderr, "funeos: sd %s mounted read only\n", m.src.c_str());
    writable(false);
    bool driver = !ro_by_check_ && !hw_ro();
    if (driver) {
        hooks_.raw_ok(false);
        if (have_vol_)
            record("deep");
    }
    if (driver && single_ && checkable() && !pend_has(vol_)) {
        int64_t t = now();
        int most = (int)(sizeof kBackMs / sizeof kBackMs[0]);
        if (t - back_at_ >= kBackSpanMs)
            backs_ = 0;
        if (backs_ < most) {
            back_due_ = back_at_ = t + kBackMs[backs_++];
            log_event("funeos: sd remount rw in %d ms, %d of %d\n", (int)(back_due_ - t), backs_, most);
            return;
        }
        fprintf(stderr, "funeos: sd turned read only %d times within %d min of each other, read only until a check\n",
                backs_ + 1, (int)(kBackSpanMs / 60000));
    }
    hooks_.note(card_ro_check() ? SdNote::ReadOnlyCheck : SdNote::ReadOnly);
}

bool SdMachine::card_ro_check() const
{
    if (hw_ro() || exfat_ro(mount_type_) || !checkable())
        return false;
    if (!have_vol_)
        return true;
    FatRecord r = fat_record(record_line());
    if (pend_has(vol_))
        return !r.torn && (r.fixfail < 2 || vol_.scale >= 2 || vol_.fs == "exfat");
    return r.cls != "errors" || r.fix;
}

bool SdMachine::known_single() const
{
    return have_vol_ && vol_.fs == "exfat" && fat_record(record_line()).cls == "reported";
}

void SdMachine::uevent(const Uevent& e)
{
    if (e.subsystem != "block" || e.devname.compare(0, 6, "mmcblk") != 0 || state_ == SdState::Exported ||
        state_ == SdState::Formatting)
        return;
    if (e.devtype == "disk" && (e.action == "add" || e.action == "remove") &&
        (e.devname == disk_ || on_card_host(p_.block, e.devname)))
        reused_ = noted_ = false;
    if (e.action == "add") {
        if (e.devtype == "disk" && on_card_host(p_.block, e.devname))
            disk_ = e.devname;
        kick_ = true;
    }
    check();
}

void SdMachine::retry()
{
    kick_ = true;
    check();
}

bool SdMachine::is_child_as(pid_t pid, const char* bin, const std::string& want, const std::string& part) const
{
    std::string c = proc_cmdline(p_.proc, pid, want);
    if (c.compare(0, strlen(bin) + 1, bin, strlen(bin) + 1) != 0)
        return false;
    if (strcmp(bin, kFatck) == 0 && c.find(std::string("\0--repair\0", 10)) != std::string::npos)
        return false;
    return part.empty() || c.find(std::string(1, '\0') + part + std::string(1, '\0')) != std::string::npos;
}

bool SdMachine::is_child(pid_t pid, const char* bin, const std::string& part) const
{
    return is_child_as(pid, bin, real_of(bin), part);
}

pid_t SdMachine::find_child(const char* bin, const std::string& part) const
{
    pid_t hit = 0;
    std::string want = real_of(bin);
    if (DIR* d = opendir(p_.proc.c_str())) {
        while (dirent* e = readdir(d))
            if (numeric(e->d_name) && is_child_as((pid_t)atoi(e->d_name), bin, want, part)) {
                hit = (pid_t)atoi(e->d_name);
                break;
            }
        closedir(d);
    }
    return hit;
}

bool SdMachine::orphan()
{
    std::string s = trim(read_small(p_.marker)), d = disk();
    pid_t pid = (pid_t)atoi(s.c_str());
    size_t sp = s.find(' ');
    std::string cid = sp == std::string::npos ? "" : trim(s.substr(sp + 1));
    std::vector<std::string> nodes;
    if (!d.empty())
        nodes.push_back(p_.dev + "/" + d);
    for (const CardPart& c : card_parts(p_.block, d))
        nodes.push_back(p_.dev + "/" + d + "p" + std::to_string(c.n));
    if (pid <= 0 || !is_mkfs(pid, "")) {
        pid = 0;
        for (size_t i = 0; i < nodes.size() && pid <= 0; i++) {
            pid = find_child(kMkfs, nodes[i]);
            if (pid <= 0 && *kMkfsExfat)
                pid = find_child(kMkfsExfat, nodes[i]);
        }
        cid.clear();
    }
    if (pid > 0) {
        orphan_ = pid;
        fmt_cid_ = cid;
        for (const std::string& n : nodes)
            if (is_mkfs(pid, n))
                part_ = n;
        rec_ = cover_ = false;
        return true;
    }
    orphan_ = 0;
    if (!s.empty())
        ::unlink(p_.marker.c_str());
    return false;
}

bool SdMachine::formattable() const
{
    if (!board::kSdManaged || keep_)
        return false;
    if (state_ == SdState::Mounted)
        return true;
    return state_ == SdState::Unmounted && mount_failed_ && lun_empty() && present(disk()) && !mounted();
}

bool SdMachine::format_too_large() const
{
    uint64_t size = 0;
    std::string d = disk(), start;
    return read_node(p_.block, d, format_whole() ? d : vol_node(), &size, &start) && !format_spc(size);
}

bool SdMachine::format_too_small() const
{
    uint64_t size = 0;
    std::string d = disk(), start;
    if (!read_node(p_.block, d, format_whole() ? d : vol_node(), &size, &start))
        return false;
    unsigned spc = format_spc(size);
    return spc && !fat32_fits(size, strtoull(start.c_str(), nullptr, 10), erase_bound(p_.block, d), spc,
                              board::kMkfsAlign);
}

bool SdMachine::capped(const std::string& cid, std::string* held) const
{
    std::vector<FatFmtLine> lines;
    int e = 0;
    return fat_fmt_read(p_.fmt_pend, &lines, &e) && fat_fmt_capped(lines, cid, held);
}

FormatFs SdMachine::card_fs() const
{
    return state_ == SdState::Mounted && ident_on_ && ident_.fs == "exfat" ? FormatFs::Exfat : FormatFs::Fat32;
}

bool SdMachine::format_capped() const
{
    std::string held;
    return capped(trim(read_small(p_.block + "/" + disk() + "/device/cid")), &held);
}

void SdMachine::capped_note(const std::string& held)
{
    fprintf(stderr, "funeos: sd format: format.pend holds %s, the format is refused\n", held.c_str());
    hooks_.note(SdNote::FormatCapped);
}

int SdMachine::format(FormatFs fs)
{
    if (observe())
        return EPERM;
    bool ex = fs == FormatFs::Exfat;
    if (!formattable() || (ex ? !*kMkfsExfat || board::kExfatReadOnly : format_too_large() || format_too_small()))
        return EINVAL;
    bool whole = format_whole();
    std::string d = disk(), n = whole ? d : vol_node(), held;
    std::string cid = trim(read_small(p_.block + "/" + d + "/device/cid"));
    if (capped(cid, &held)) {
        capped_note(held);
        return EDQUOT;
    }
    unsigned maj = 0, min = 0;
    if (!part_node(d, n, &maj, &min)) {
        fprintf(stderr, "funeos: sd format: no %s\n",
                n.empty() ? ("volume on " + d).c_str() : (p_.dev + "/" + n).c_str());
        hooks_.note(SdNote::FormatFailed);
        return ENOENT;
    }
    if (whole && n != vol_node())
        log_event("funeos: sd format: a partition above %s covers it, the whole card %s is formatted\n",
                  part_.c_str(), d.c_str());
    fmt_whole_ = whole;
    fmt_live_ = true;
    fmt_spawned_ = false;
    fmt_fs_ = fs;
    held_ = false;
    fmt_hcid_ = !cid.empty() && ident_cid_ == cid ? cid : "";
    fmt_hash_ = fmt_hcid_.empty() || ident_.hash.empty() ? "-" : ident_.hash;
    fmt_ident_ = ident_on_ && ident_cid_ == cid && (!cid.empty() || state_ == SdState::Mounted);
    if (ident_cid_ != cid)
        have_vol_ = false;
    char serial[12] = "-";
    if (state_ == SdState::Mounted && ident_on_ && !fmt_hcid_.empty() && ident_.has_serial)
        snprintf(serial, sizeof serial, "%08x", ident_.serial);
    fmt_serial_ = serial;
    if (state_ == SdState::Mounted) {
        begin_release(SdThen::Format);
        return 0;
    }
    hold(HoldKind::Gone);
    disk_ = d;
    return format_tail();
}

int SdMachine::format_tail()
{
    std::string d = disk(), n = fmt_whole_ ? d : vol_node(), part = p_.dev + "/" + n, held;
    std::string cid = trim(read_small(p_.block + "/" + d + "/device/cid"));
    bool ex = fmt_fs_ == FormatFs::Exfat;
    uint64_t bound = erase_bound(p_.block, d);
    bool disk_done = fmt_disk_;
    fmt_disk_ = false;
    if (!d.empty() && n == d && !disk_done)
        return format_table(d, cid, bound, ex);
    int claim = -1;
    int ce = ops_.claim(part, board::kMkfsExcl || ex ? nullptr : &claim);
    if (ce) {
        fprintf(stderr, "funeos: sd format: claim %s: %s\n", part.c_str(), strerror(ce));
        format_over(false);
        hooks_.note(ce == EBUSY ? SdNote::Busy : SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return ce;
    }
    if (capped(cid, &held)) {
        ops_.drop(claim);
        format_over(false);
        capped_note(held);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return EDQUOT;
    }
    std::vector<std::string> argv;
    uint64_t size = 0;
    std::string start;
    bool gone = !read_node(p_.block, d, n, &size, &start);
    unsigned spc = gone || ex ? 0 : format_spc(size);
    if (gone || (!ex && !spc)) {
        fprintf(stderr, "funeos: sd format: %s %s, not formatted\n", part.c_str(),
                gone ? "gone" : "over the cluster cap");
        ops_.drop(claim);
        format_over(false);
        hooks_.note(SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return EIO;
    }
    if (ex)
        argv = {kMkfsExfat, "-K", "-C", "-b", std::to_string(bound), "-L", board::kMkfsLabel, part};
    else if (board::kMkfsAlign)
        argv = {kMkfs, "-F", "32", "-s", std::to_string(spc), "-h", start, "-B", std::to_string(bound), "-n",
                board::kMkfsLabel, part};
    else
        argv = {kMkfs, "-F", "32", "-s", std::to_string(spc), "-n", board::kMkfsLabel, part};
    uint64_t span = 0;
    std::string from;
    int we = fmt_write(cid, read_node(p_.block, d, n, &span, &from) ? from : "");
    if (we) {
        fprintf(stderr, "funeos: sd format: %s not written: %s, the format is refused\n", p_.fmt_pend.c_str(),
                strerror(we));
        ops_.drop(claim);
        format_over(false);
        hooks_.note(we == ENOSPC  ? SdNote::FormatUnitFull
                    : we == EROFS ? SdNote::FormatUnitReadOnly
                                  : SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return we;
    }
    pid_t pid = ops_.spawn(argv, claim, true);
    ops_.drop(claim);
    fmt_spawned_ = pid > 0;
    if (pid <= 0) {
        fprintf(stderr, "funeos: sd format: spawn %s failed\n", argv[0].c_str());
        if (fmt_added_)
            fmt_drop(cid);
        format_over(false);
        hooks_.note(SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return EIO;
    }
    if (trim(read_small(p_.proc + "/" + std::to_string(pid) + "/oom_score_adj")) != "-1000")
        fprintf(stderr, "funeos: sd format: oom_score_adj of %d not set\n", (int)pid);
    std::string text = std::to_string(pid) + " " + cid + "\n";
    if (!write_atomic(p_.marker, text.data(), text.size())) {
        fprintf(stderr, "funeos: sd format: marker %s not written, mkfs stopped\n", p_.marker.c_str());
        ops_.stop(pid);
        stopped_.push_back(pid);
        format_over(false);
        hooks_.note(SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return EIO;
    }
    mkfs_ = pid;
    fmt_cid_ = cid;
    disk_ = d;
    left_ = true;
    set(SdState::Formatting);
    log_event("funeos: sd format %s, pid %d\n", part.c_str(), (int)pid);
    return 0;
}

int SdMachine::format_table(const std::string& d, const std::string& cid, uint64_t bound, bool ex)
{
    std::string held, node = p_.dev + "/" + d, block = p_.block, seqf = p_.uevent_seq, mseq = p_.mdev_seq;
    uint64_t total = strtoull(read_small(p_.block + "/" + d + "/size").c_str(), nullptr, 10), start = bound / 512;
    if (capped(cid, &held)) {
        format_over(false);
        capped_note(held);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return EDQUOT;
    }
    bool table = board::kFormatTable;
    if (total < 2 || (table && (!start || start >= total || total - start > 0xFFFFFFFFu))) {
        if (table)
            fprintf(stderr,
                    "funeos: sd format: %s of %llu sectors takes no partition from sector %llu, not formatted\n",
                    d.c_str(), (unsigned long long)total, (unsigned long long)start);
        else
            fprintf(stderr, "funeos: sd format: %s of %llu sectors, not formatted\n", d.c_str(),
                    (unsigned long long)total);
        format_over(false);
        hooks_.note(SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return EIO;
    }
    uint8_t type = ex ? 0x07 : 0x0C;
    bool wipe = !table && fmt_whole_;
    fmt_table_ = true;
    set(SdState::Formatting);
    if (table)
        log_event("funeos: sd format %s: partition table, partition 1 from sector %llu, type %02x\n", node.c_str(),
                  (unsigned long long)start, type);
    io("table",
       [node, block, d, seqf, mseq, start, total, type, table, wipe](SysOps& ops, SdJob& j) {
           table_job(ops, node, block, d, seqf, mseq, start, total, type, table, wipe, j);
       },
       [this, d, start](SdJob& j) { table_done(j, d, start); });
    return 0;
}

void SdMachine::table_done(SdJob& j, const std::string& d, uint64_t start)
{
    if (state_ != SdState::Formatting)
        return;
    set(SdState::Unmounted);
    if (j.part_wrote)
        left_ = true;
    std::string p1 = d + "p1";
    int e = j.rc[0];
    bool table = board::kFormatTable;
    unsigned maj = 0, min = 0;
    if (!e && table && (j.lay.node != p1 || j.lay.start != start)) {
        e = ENOENT;
        j.text = "layout " + card_layout_line(j.lay);
    } else if (!e && table && !part_node(d, p1, &maj, &min)) {
        e = ENOENT;
        j.text = p_.dev + "/" + p1;
    }
    if (e) {
        fprintf(stderr, "funeos: sd format: %s: %s: %s, the card %s, not formatted\n", d.c_str(), j.text.c_str(),
                strerror(e), j.part_wrote == kWritten ? "written" : j.part_wrote ? "maybe written" : "as before");
        format_over(false);
        hooks_.note(e == EBUSY && j.text == "claim" ? SdNote::Busy : SdNote::FormatFailed);
        begin_mount(Adopt::None, RunTrigger::FormatEnd);
        return;
    }
    if (table) {
        log_event("funeos: sd format: %s partition table written, layout %s\n", d.c_str(),
                  card_layout_line(j.lay).c_str());
        part_ = p_.dev + "/" + p1;
        rec_ = cover_ = false;
    } else {
        if (j.part_wrote)
            log_event("funeos: sd format: %s old partition table cleared\n", d.c_str());
        fmt_disk_ = true;
    }
    format_tail();
}

void SdMachine::child()
{
    reap_checks();
    if (state_ != SdState::Formatting || fmt_table_)
        return;
    int code = -1;
    if (mkfs_ > 0) {
        if (!ops_.reap(mkfs_, &code))
            return;
    } else if (is_mkfs(orphan_, part_) || orphan()) {
        return;
    }
    formatted(code);
}

void SdMachine::formatted(int code)
{
    log_event("funeos: sd format ended, %s %d\n", mkfs_ > 0 ? "exit" : "orphan", code);
    bool own = mkfs_ > 0;
    if (own && code == 0)
        hooks_.card_formatted(fmt_ident_ && ident_cid_ == fmt_cid_ ? ident_ : FatVolume(), fmt_cid_);
    if (own && code == 0 && have_vol_) {
        record("");
        std::vector<uint64_t> runs;
        std::string old = read_small(p_.fix_pend), text = fat_pend_drop(old, vol_, &runs);
        if (!runs.empty()) {
            if (!write_atomic(p_.fix_pend, text.data(), text.size(), "", board::kDataMode))
                fprintf(stderr, "funeos: sd format: %s not rewritten\n", p_.fix_pend.c_str());
            char serial[12];
            snprintf(serial, sizeof serial, "%08x", vol_.serial);
            if (DIR* d = opendir(p_.fix_side.c_str())) {
                while (dirent* e = readdir(d))
                    for (uint64_t r : runs) {
                        std::string pre = std::string("fatfix.") + serial + "." + std::to_string(r) + ".";
                        if (strncmp(e->d_name, pre.c_str(), pre.size()) == 0)
                            ::unlink((p_.fix_side + "/" + e->d_name).c_str());
                    }
                closedir(d);
            }
            log_event("funeos: sd format: the old card's pending repair dropped\n");
        }
    }
    fmt_type_ = true;
    fmt_wide_ = own && code == 0;
    ::unlink(p_.marker.c_str());
    mkfs_ = orphan_ = 0;
    fmt_note_ = own ? (code == 0 ? 1 : 0) : 2;
    left_ = true;
    set(SdState::Unmounted);
    begin_mount(Adopt::None, RunTrigger::FormatEnd);
}

int SdMachine::fmt_write(const std::string& cid, const std::string& start)
{
    std::vector<FatFmtLine> lines;
    int e = 0;
    fmt_added_ = false;
    if (cid.empty())
        return 0;
    if (!fat_fmt_read(p_.fmt_pend, &lines, &e))
        return e;
    for (FatFmtLine& l : lines) {
        if (l.cid != cid)
            continue;
        if (start.empty() || l.start == start)
            return 0;
        l.start = start;
        return fat_fmt_put(p_.fmt_pend, lines);
    }
    bool same = fmt_hcid_ == cid;
    lines.push_back({cid, same ? fmt_serial_ : "-", same ? fmt_hash_ : "-", "-", start});
    e = fat_fmt_put(p_.fmt_pend, lines);
    fmt_added_ = e == 0;
    return e;
}

void SdMachine::fmt_drop(const std::string& cid)
{
    std::vector<FatFmtLine> lines;
    int e = 0;
    if (!fat_fmt_read(p_.fmt_pend, &lines, &e)) {
        fprintf(stderr, "funeos: sd %s not read: %s\n", p_.fmt_pend.c_str(), strerror(e));
        return;
    }
    auto it = std::find_if(lines.begin(), lines.end(), [&](const FatFmtLine& l) { return l.cid == cid; });
    if (it == lines.end())
        return;
    lines.erase(it);
    if ((e = fat_fmt_put(p_.fmt_pend, lines)))
        fprintf(stderr, "funeos: sd %s: the line of %s not dropped: %s\n", p_.fmt_pend.c_str(), cid.c_str(),
                strerror(e));
}

bool SdMachine::fmt_gate(SdJob& j)
{
    if (pend_ok_)
        return true;
    FatFmtLine l;
    int e = 0;
    switch (fat_fmt_gate(p_.fmt_pend, j.cid, j.vol.hash, &l, &e)) {
    case FatFmtGate::None:
        return true;
    case FatFmtGate::Dropped:
        log_event("funeos: sd %s sector 0 as before its format, the format.pend line dropped\n", part_.c_str());
        return true;
    case FatFmtGate::DropFailed:
        fprintf(stderr, "funeos: sd %s: the line of %s not dropped: %s, mounted\n", p_.fmt_pend.c_str(),
                j.cid.c_str(), strerror(e));
        return true;
    case FatFmtGate::Unread:
        fprintf(stderr, "funeos: sd %s not read: %s, mounted\n", p_.fmt_pend.c_str(), strerror(e));
        return true;
    case FatFmtGate::Held:
        break;
    }
    if (j.vol.hash.empty()) {
        held_end("sector 0 not read");
    } else if (l.seen == j.vol.hash) {
        held_end("its check failed on this sector 0 before");
    } else if (j.rc[0] == kFatNotChecked && j.vol.scale >= 2 && !forced_) {
        fprintf(stderr,
                "funeos: sd %s format not finished on a card only CHECK CARD checks, card read only, no check\n",
                part_.c_str());
        vol_ = j.vol;
        have_vol_ = true;
        label_ok_ = j.ok[0];
        if (run_.live && !seen("fmthold")) {
            see("fmthold");
            hooks_.note(SdNote::FormatUnfinished);
        }
        mount_now(false, true);
    } else {
        pend_begin(j, l);
    }
    return false;
}

void SdMachine::pend_begin(const SdJob& j, const FatFmtLine& l)
{
    pend_line_ = l;
    pend_hash_ = j.vol.hash;
    mstep_ = Mstep::Pend;
    run_step(RunStep::Repair);
    if (j.vol.fs == "exfat") {
        std::string part = part_;
        io("fmtpend",
           [part](SysOps&, SdJob& r) {
               int fd = ::open(part.c_str(), O_RDONLY | O_CLOEXEC);
               uint64_t size = 0;
               if (fd < 0 || ioctl(fd, BLKGETSIZE64, &size) != 0) {
                   r.rc = {-1};
                   r.text = std::string("open: ") + strerror(errno);
               } else {
                   r.rc = {exfat_roots_set(fd, size, &r.text)};
               }
               if (fd >= 0)
                   ::close(fd);
           },
           [this](SdJob& r) {
               if (state_ == SdState::Mounting && mstep_ == Mstep::Pend)
                   pend_end(r.rc[0] == 0, r.rc[0] > 0, "exfat roots: " + r.text);
           });
        return;
    }
    ::unlink(p_.fmt_out.c_str());
    int fd = -1;
    int e = ops_.open_ro(part_, &fd);
    if (e) {
        pend_end(false, false, std::string("open: ") + strerror(e));
        return;
    }
    int64_t ms = j.vol.scale * kCheckMs;
    pid_t pid = ops_.spawn({kFatck, "--bound", std::to_string(ms), "--out", p_.fmt_out}, fd, true);
    ops_.drop(fd);
    if (pid <= 0) {
        pend_end(false, false, std::string("spawn ") + kFatck + " failed");
        return;
    }
    pend_ = pid;
    pend_until_ = ops_.now_ms() + ms + kCheckSlackMs;
    log_event("funeos: sd check %s after a format that did not finish, pid %d\n", part_.c_str(), (int)pid);
}

void SdMachine::pend_poll()
{
    if (pend_ <= 0)
        return;
    int code = -1;
    if (ops_.reap(pend_, &code)) {
        pend_ = 0;
        std::string res = read_small(p_.fmt_out), vol;
        ::unlink(p_.fmt_out.c_str());
        int cls = !res.empty() && res[0] >= '0' && res[0] <= '9' ? atoi(res.c_str()) : -1;
        bool dirty = true;
        for (size_t a = res.find('\n'); a != std::string::npos && a + 1 < res.size();) {
            size_t b = res.find('\n', a + 1);
            std::string line = res.substr(a + 1, (b == std::string::npos ? res.size() : b) - a - 1);
            a = b;
            if (line.compare(0, 6, "dirty ") == 0)
                dirty = line != "dirty 0";
            else if (line.compare(0, 4, "vol ") == 0)
                vol = line.substr(4);
        }
        bool pass = cls == kFatClean && !dirty && vol.size() > 8 && vol.compare(0, 8, pend_line_.serial) != 0;
        pend_end(pass, cls >= 0 && cls != kFatIo,
                 "check class " + std::to_string(cls) + (dirty ? ", dirty" : "") + (vol.empty() ? "" : ", vol " + vol));
        return;
    }
    if (ops_.now_ms() < pend_until_)
        return;
    char s = proc_state(p_.proc + "/" + std::to_string(pend_));
    stop_pend();
    pend_end(false, false,
             "check still running " + std::to_string(kCheckSlackMs / 1000) + " s after its bound in state " + s +
                 ", stopped");
}

void SdMachine::pend_end(bool pass, bool seen, const std::string& why)
{
    if (pass) {
        log_event("funeos: sd %s whole after a format that did not finish (%s)\n", part_.c_str(), why.c_str());
        fmt_drop(pend_line_.cid);
        pend_ok_ = true;
        read_volume();
        return;
    }
    std::vector<FatFmtLine> lines;
    int e = 0;
    if (seen && fat_fmt_read(p_.fmt_pend, &lines, &e)) {
        for (FatFmtLine& l : lines)
            if (l.cid == pend_line_.cid)
                l.seen = pend_hash_;
        if ((e = fat_fmt_put(p_.fmt_pend, lines)))
            fprintf(stderr, "funeos: sd %s not rewritten: %s\n", p_.fmt_pend.c_str(), strerror(e));
    }
    held_end(why);
}

void SdMachine::stop_pend()
{
    if (pend_ <= 0)
        return;
    kill_fatck(pend_);
    stopped_.push_back(pend_);
    pend_ = 0;
    ::unlink(p_.fmt_out.c_str());
}

void SdMachine::held_end(const std::string& why)
{
    fprintf(stderr, "funeos: sd %s not mounted, its format did not finish: %s\n", part_.c_str(), why.c_str());
    bool note = run_.live;
    held_ = true;
    mount_failed_ = true;
    ::rmdir(p_.mnt.c_str());
    mount_exit(SdState::Unmounted);
    if (note)
        hooks_.note(SdNote::FormatUnfinished);
}

std::string SdMachine::card_id() const
{
    std::string d = disk();
    return d + " " + trim(read_small(p_.block + "/" + d + "/device/cid"));
}

std::function<std::string()> SdMachine::card_cid() const
{
    std::string d = disk(), at = p_.block + "/" + d + "/device/cid";
    return [d, at] { return d + " " + trim(read_small(at)); };
}

void SdMachine::reconcile()
{
    if (observe())
        return;
    fold_cut();
    fold_launcher();
    if (orphan()) {
        disk_ = disk();
        set(SdState::Formatting);
        log_event("funeos: sd mkfs %d still runs, formatting\n", (int)orphan_);
        return;
    }
    std::string d = disk();
    bool pres = present(d);
    last_present_ = pres;
    last_disk_ = d;
    MountLine m;
    bool mt = mounted(&m);
    if (!lun_empty()) {
        clear_refused_ = false;
        set(SdState::Exported);
        if (!mt) {
            tidy();
            return;
        }
        std::string mnt = p_.mnt;
        io("umount", [mnt](SysOps& ops, SdJob& j) { j.rc = {ops.umount(mnt)}; },
           [this](SdJob& j) {
               if (j.rc[0]) {
                   fprintf(stderr, "funeos: sd lun set and mounted, umount: %s\n", strerror(j.rc[0]));
                   hooks_.note(SdNote::CardError);
               }
               if (!mounted())
                   tidy();
           });
        return;
    }
    if (!mt && pres && adopt_fix()) {
        run_begin(RunTrigger::BootMount);
        run_step(RunStep::Repair);
        return;
    }
    pid_t run = (pid_t)atoi(trim(read_small(p_.check_marker)).c_str());
    if (!is_child(run, kFatck, ""))
        run = find_child(kFatck, "");
    std::string n = mt ? node_of(p_.block, d, m.src) : "";
    if (mt && pres && !n.empty() && dev_match(d, n) == DevMatch::Same) {
        disk_ = d;
        boot_run_ = run;
        begin_mount(Adopt::Boot, RunTrigger::BootAdopt);
        return;
    }
    if (run > 0) {
        kill_fatck(run);
        ::unlink(p_.check_marker.c_str());
    }
    if (mt) {
        set(SdState::Unmounted);
        dead_retry(pres);
        return;
    }
    if (pres) {
        begin_mount(Adopt::None, RunTrigger::BootMount);
        return;
    }
    tidy();
    set(SdState::CardOut);
}

bool SdMachine::wants_check(const std::string& d, int r, const FatVolume& v)
{
    bool forced = forced_;
    auto skip = [&] {
        if (forced) {
            forced_ = false;
            hooks_.note(SdNote::NotChecked);
        }
        return false;
    };
    have_vol_ = false;
    ::unlink(p_.card_rw.c_str());
    mount_kind_ = AppendKind::Restart;
    if (trim(read_small(p_.block + "/" + d + "/ro")) == "1")
        return skip();
    if (r == kFatIo)
        return skip();
    vol_ = v;
    have_vol_ = true;
    if (r == kFatNotChecked && (v.scale < 2 || (!forced && !pend_has(v)))) {
        if (!record_line().empty())
            record("");
        mount_kind_ = AppendKind::Copy;
        return skip();
    }
    bool need = forced || r == kFatBlocking || pend_has(v) || fat_probe(v, read_small(p_.record)) == kFatProbeCheck;
    if (!need) {
        single_ = known_single();
        std::string line = record_line();
        if (line.compare(0, 8, "checked ") == 0)
            mount_kind_ = AppendKind::Proven;
        else if (appendable(line))
            mount_kind_ = AppendKind::Copy;
    }
    if (need && !forced && !pend_has(v) && seen("unknown") >= 2) {
        if (seen("skip") == 0) {
            see("skip");
            fprintf(stderr, "funeos: sd check ended unknown twice this boot, mounted with no check\n");
        }
        need = false;
    }
    return need;
}

bool SdMachine::start_check(const std::string& part)
{
    if (have_vol_)
        rec(vol_, [](FatRecord& r) {
            if (r.cls != "fixed")
                r.cls = "deep";
            r.closed.clear();
        });
    append(AppendKind::Restart);
    ::unlink(p_.check_out.c_str());
    if (settled_)
        return spawn_check(part);
    if (!write_atomic(p_.check_marker, "0\n", 2)) {
        fprintf(stderr, "funeos: sd check: marker %s not written, check not started\n", p_.check_marker.c_str());
        forced_ = false;
        return false;
    }
    due_ = part;
    log_event("funeos: sd check %s waits for the start to end, card read only\n", part.c_str());
    return true;
}

bool SdMachine::spawn_check(const std::string& part)
{
    int fd = -1;
    int e = ops_.open_ro(part, &fd);
    if (e) {
        fprintf(stderr, "funeos: sd check: open %s: %s\n", part.c_str(), strerror(e));
        forced_ = false;
        return false;
    }
    int64_t ms = (have_vol_ ? vol_.scale : 1) * kCheckMs;
    pid_t pid = ops_.spawn({kFatck, "--bound", std::to_string(ms), "--out", p_.check_out}, fd, true, true);
    ops_.drop(fd);
    if (pid <= 0) {
        fprintf(stderr, "funeos: sd check: spawn %s failed\n", kFatck);
        forced_ = false;
        return false;
    }
    if (trim(read_small(p_.proc + "/" + std::to_string(pid) + "/oom_score_adj")) != "-1000")
        fprintf(stderr, "funeos: sd check: oom_score_adj of %d not set\n", (int)pid);
    std::string text = std::to_string(pid) + "\n";
    if (!write_atomic(p_.check_marker, text.data(), text.size())) {
        fprintf(stderr, "funeos: sd check: marker %s not written, check stopped\n", p_.check_marker.c_str());
        kill_fatck(pid);
        stopped_.push_back(pid);
        forced_ = false;
        return false;
    }
    check_ = pid;
    check_own_ = true;
    check_until_ = ops_.now_ms() + ms + kCheckSlackMs;
    ioend_check_ = ioend_pending_ ? pid : 0;
    log_event("funeos: sd check %s, pid %d, card read only\n", part.c_str(), (int)pid);
    return true;
}

void SdMachine::settle()
{
    settled_ = true;
}

void SdMachine::due_run()
{
    std::string part;
    part.swap(due_);
    if (spawn_check(part))
        return;
    ::unlink(p_.check_marker.c_str());
    if (have_vol_ && pend_has(vol_))
        return;
    remount_rw(nullptr);
}

void SdMachine::kill_fatck(pid_t pid)
{
    ops_.stop(pid);
    ops_.kill_uid(board::kFsckId);
}

void SdMachine::stop_check()
{
    if (!due_.empty()) {
        log_event("funeos: sd check %s dropped before it started\n", due_.c_str());
        due_.clear();
        forced_ = false;
        ::unlink(p_.check_marker.c_str());
    }
    if (check_ <= 0)
        return;
    log_event("funeos: sd check %d stopped\n", (int)check_);
    kill_fatck(check_);
    if (check_own_)
        stopped_.push_back(check_);
    check_ = 0;
    ioend_check_ = 0;
    forced_ = false;
    ::unlink(p_.check_marker.c_str());
}

void SdMachine::reap_checks()
{
    for (size_t i = 0; i < stopped_.size();) {
        int code;
        if (ops_.reap(stopped_[i], &code))
            stopped_.erase(stopped_.begin() + (long)i);
        else
            i++;
    }
    if (settled_ && !due_.empty() && state_ == SdState::Mounted) {
        due_run();
        return;
    }
    if (check_ <= 0)
        return;
    int code = -1;
    if (check_own_ ? ops_.reap(check_, &code) : !is_child(check_, kFatck, "")) {
        check_end();
        return;
    }
    if (ops_.now_ms() < check_until_)
        return;
    char s = proc_state(p_.proc + "/" + std::to_string(check_));
    fprintf(stderr, "funeos: sd check %d still running %d s after its bound in state %c, stopped\n", (int)check_,
            (int)(kCheckSlackMs / 1000), s);
    kill_fatck(check_);
    if (check_own_)
        stopped_.push_back(check_);
    ::unlink(p_.check_out.c_str());
    check_end(s);
}

namespace {

std::string user_entry(const std::vector<std::string>& named)
{
    for (auto& s : named)
        if (s.compare(0, 5, "user ") == 0 || s.compare(0, 5, "dead ") == 0)
            return s.substr(5);
    return {};
}

}

void SdMachine::check_end(char stopped)
{
    bool commit = ioend_check_ > 0 && ioend_check_ == check_;
    ioend_check_ = 0;
    check_ = 0;
    ::unlink(p_.check_marker.c_str());
    bool forced = forced_;
    forced_ = false;
    std::string res = read_small(p_.check_out), why, found, crc, rvol;
    int cls = !res.empty() && res[0] >= '0' && res[0] <= '9' ? atoi(res.c_str()) : -1;
    bool dirty = false;
    std::vector<std::string> named;
    static const char* const kFound[] = {"bad_bpb",    "media_both", "media_fat1",    "revisit",     "into_free",
                                         "through_bad", "short_chain", "start_range", "start0_size", "range_reached",
                                         "depth",      "art_drop",   "art_cut",       "lost",        "lost_chains",
                                         "range_lost", "long_chain", "long_svc",      "long_art",    "size0_start",
                                         "erased",     "erased_art", "exfat_fix",     "exfat_cut",   "exfat_drop",
                                         "exfat_name", "exfat_keep", "exfat_one",     "exfat_under", "dead_user"};
    for (size_t a = res.find('\n'); a != std::string::npos && a + 1 < res.size();) {
        size_t b = res.find('\n', a + 1);
        std::string line = res.substr(a + 1, (b == std::string::npos ? res.size() : b) - a - 1);
        a = b;
        std::string k = line.substr(0, line.find(' ')), v = line.size() > k.size() ? line.substr(k.size() + 1) : "";
        if (k == "dirty")
            dirty = v == "1";
        else if (k == "why")
            why = v;
        else if (k == "fatcrc")
            crc = v;
        else if (k == "vol")
            rvol = v;
        else if (k == "entry")
            named.push_back(v);
        else if (k == "exfat_line" || k == "exfat_stop")
            fprintf(stderr, "funeos: sd check %s: %s\n", k == "exfat_stop" ? "read only for" : "said", v.c_str());
        for (const char* f : kFound)
            if (k == f)
                found += (found.empty() ? "" : ", ") + v + " " + k;
    }
    bool mt = (state_ == SdState::Mounted || (state_ == SdState::Releasing && phase_ == Phase::Hold)) && mounted();
    log_event("funeos: sd check ended, class %d\n", cls);
    for (auto& s : named)
        fprintf(stderr, "funeos: sd check found: %s\n", s.c_str());
    named_ = user_entry(named);
    if (!mt) {
        fprintf(stderr, "funeos: sd check ended class %d with the card gone\n", cls);
        return;
    }
    menu_over();
    if (commit && cls != kFatIo && rvol == fat_vol(ioend_vol_.serial, ioend_vol_.total)) {
        count_fail(ioend_vol_);
        fprintf(stderr, "funeos: sd repair io end counted after the check\n");
    }
    bool ex = have_vol_ && vol_.fs == "exfat";
    single_ = ex && cls == kFatReport;
    if (cls == kFatClean || cls == kFatReport)
        backs_ = 0;
    if (ex && (cls == kFatClean || cls == kFatReport || cls == kFatNotChecked) && pend_has(vol_))
        pend_drop();
    FatRecord was = fat_record(record_line());
    bool fixed = was.cls == "fixed";
    bool few = false, repairable = fat_repairable(res, &few);
    bool art = cls == kFatBlocking && repairable && !ex;
    bool trimmed = art && (found.find(" short_chain") != std::string::npos ||
                           found.find(" into_free") != std::string::npos ||
                           found.find(" revisit") != std::string::npos);
    std::string state = fat_rerun_state(cls, dirty, crc);
    bool stale = was.veto == "cap" && !crc.empty() && was.veto_crc == crc && (cls == kFatClean || cls == kFatReport) &&
                 repairable && few && was.cap_rerun != state;
    bool exfix = ex && cls == kFatBlocking && !board::kExfatReadOnly;
    bool spendable = (cls == kFatClean || cls == kFatReport || art || exfix) && repairable && !was.torn;
    bool own = have_vol_ && !pend_has(vol_);
    bool moved = own && spendable && was.fixfail >= 2 && was.veto == "spent" && !crc.empty() && crc != was.veto_crc;
    bool rearm = moved && was.rerun != state, spend = own && !rearm && was.fixfail >= 2 && !crc.empty();
    bool fix = spendable && (was.fixfail < 2 || rearm || exfix) && (was.veto.empty() || was.veto_crc != crc || stale);
    auto respend = [rearm, spend, crc, state](FatRecord& r) {
        if (rearm) {
            r.fixfail = 1;
            r.veto = r.veto_crc = "";
            r.rerun = state;
        } else if (spend) {
            r.veto = "spent";
            r.veto_crc = crc;
            if (!r.rerun.empty())
                r.rerun = state;
        }
    };
    auto mark = [this, fix, crc, stale, state, respend](const char* c) {
        if (!have_vol_)
            return;
        rec(vol_, [&](FatRecord& r) {
            if (!*c) {
                r = FatRecord{};
                return;
            }
            r.cls = c;
            r.closed.clear();
            r.fix = fix;
            if (!r.veto.empty() && !crc.empty() && r.veto_crc != crc)
                r.veto = r.veto_crc = "";
            if (stale && r.veto == "cap" && r.veto_crc == crc) {
                r.veto = r.veto_crc = "";
                r.cap_rerun = state;
            }
            respend(r);
        });
    };
    if ((cls == kFatClean || cls == kFatReport) && have_vol_ && pend_has(vol_)) {
        bool clean = cls == kFatClean && !dirty;
        if (was.fixfail >= 2 && was.veto == "spent" && ((!crc.empty() && crc != was.veto_crc) || clean)) {
            if (was.rerun != state) {
                log_event("funeos: sd repair runs once more for this card state\n");
                rec(vol_, [&](FatRecord& r) {
                    r.fixfail = 1;
                    r.veto = r.veto_crc = "";
                    r.rerun = state;
                });
                if (state_ == SdState::Mounted) {
                    rerun_ = true;
                    begin_release(SdThen::Check);
                }
                return;
            }
            log_event("funeos: sd repair ran once more for this card state, not run again\n");
        }
        fprintf(stderr, "funeos: sd check ended %d with a repair pending, card read only\n", cls);
        mark(cls == kFatReport ? "reported" : dirty ? "checked" : "deep");
        if (was.fixfail >= 2 && !crc.empty())
            rec(vol_, [&](FatRecord& r) {
                r.veto = "spent";
                r.veto_crc = crc;
                if (!r.rerun.empty())
                    r.rerun = state;
            });
        append(AppendKind::Restart);
        check_note(SdNote::ErrorsComputer, forced);
        return;
    }
    if (rearm)
        log_event("funeos: sd repair runs once more for this card state\n");
    else if (moved)
        log_event("funeos: sd repair ran once more for this card state, not run again\n");
    auto held = [this, cls, forced] {
        fprintf(stderr, "funeos: sd check ended %d with a repair pending, card read only\n", cls);
        append(AppendKind::Restart);
        if (forced)
            hooks_.note(SdNote::NotChecked);
        else
            check_note(SdNote::ErrorsComputer, false);
    };
    switch (cls) {
    case kFatClean:
        remount_rw([this, dirty, forced, fixed, mark](bool ok) {
            mark(dirty ? "checked" : "");
            append(ok ? AppendKind::Proven : AppendKind::Restart);
            if (fixed) {
                if (forced || !seen("repaired")) {
                    see("repaired");
                    hooks_.note(SdNote::Repaired);
                }
            } else if (forced) {
                hooks_.note(SdNote::Checked);
            }
        });
        return;
    case kFatReport:
        fprintf(stderr, "funeos: sd check %s, card rw\n", found.c_str());
        remount_rw([this, forced, mark](bool) {
            mark("reported");
            append(AppendKind::Restart);
            check_note(SdNote::CheckErrors, forced);
        });
        return;
    case kFatBlocking:
    case kFatMismatch:
        if (trimmed) {
            fprintf(stderr, "funeos: sd check errors: %s, card read only%s\n", found.c_str(),
                    fix ? " until repaired" : "");
            mark("errors");
        } else if (art) {
            fprintf(stderr, "funeos: sd check errors only in the art cache: %s, card read only%s\n", found.c_str(),
                    fix ? " until repaired" : "");
            mark("errors");
        } else {
            fprintf(stderr, "funeos: sd check errors: %s, card read only\n",
                    cls == kFatMismatch ? "reads differ" : found.empty() ? why.c_str() : found.c_str());
            if (have_vol_)
                rec(vol_, [fix, exfix, respend](FatRecord& r) {
                    r.cls = "errors";
                    r.fix = fix;
                    if (fix && exfix)
                        r.fixfail = 0;
                    r.closed.clear();
                    respend(r);
                });
        }
        append(AppendKind::Restart);
        if (fix && (art || exfix) && have_vol_ && !hw_ro() && repair_due(vol_) && !seen("artfix") && lun_empty() &&
            state_ == SdState::Mounted) {
            see("artfix");
            rerun_ = artfix_ = true;
            begin_release(SdThen::Check);
            return;
        }
        check_note(fix && !fix_card_ && have_vol_ && !hw_ro() ? SdNote::ErrorsCheck : SdNote::ErrorsComputer, forced);
        return;
    case kFatNotChecked: {
        fprintf(stderr, "funeos: sd check not done: %s%s%s\n", why.c_str(), found.empty() ? "" : ", ", found.c_str());
        bool budget = why == "budget" || why == "time" || why == "memory";
        auto kept = [this, budget] {
            if (have_vol_)
                rec(vol_, [budget](FatRecord& r) {
                    r.cls = budget ? "partial" : "deep";
                    r.closed.clear();
                    if (!budget && !r.fix && !r.torn && !r.fixfail && r.veto.empty() && r.rerun.empty() &&
                        r.cap_rerun.empty())
                        r = FatRecord{};
                });
        };
        if (have_vol_ && pend_has(vol_)) {
            kept();
            held();
            return;
        }
        remount_rw([this, budget, forced, kept](bool ok) {
            kept();
            append(ok && !budget && appendable(record_line()) ? AppendKind::Copy : AppendKind::Restart);
            if (forced)
                hooks_.note(SdNote::NotChecked);
        });
        return;
    }
    default:
        fprintf(stderr, "funeos: sd check ended %s%s\n", cls < 0 ? "with no result" : "with exit 4: ",
                cls < 0 ? "" : why.c_str());
        if (cls < 0) {
            see("unknown");
            fail_record(p_.fail, "sd",
                        stopped ? std::string("check stopped in state ") + stopped : std::string("check no result"));
        }
        if (have_vol_ && pend_has(vol_)) {
            held();
            return;
        }
        remount_rw([this, forced](bool) {
            append(AppendKind::Restart);
            if (forced)
                hooks_.note(SdNote::NotChecked);
        });
        return;
    }
}

void SdMachine::remount_rw(std::function<void(bool)> after)
{
    MountLine m;
    if (!mounted(&m)) {
        if (after)
            after(false);
        return;
    }
    if (exfat_ro(m)) {
        log_event("funeos: sd exfat card stays read only\n");
        if (after)
            after(false);
        mode_ro();
        return;
    }
    if (!unclose()) {
        fprintf(stderr, "funeos: sd check record %s not reopened, card read only\n", p_.record.c_str());
        ro_noted_ = false;
        if (after)
            after(false);
        return;
    }
    MountOpts o = mount_opts(m.opts);
    std::string mnt = p_.mnt, data = o.data;
    unsigned long flags = o.flags & ~(unsigned long)MS_RDONLY;
    io("remount", [mnt, flags, data](SysOps& ops, SdJob& j) { j.rc = {ops.remount(mnt, flags, data)}; },
       [this, after](SdJob& j) {
           int e = j.rc[0];
           if (e) {
               fprintf(stderr, "funeos: sd remount rw: %s, card read only\n", strerror(e));
               ro_noted_ = false;
           } else {
               ro_by_check_ = ro_noted_ = false;
               log_event("funeos: sd remounted rw\n");
               rw_mark();
               writable(true);
               hooks_.raw_ok(true);
           }
           if (after)
               after(e == 0);
       });
}

void SdMachine::menu_over()
{
    loose_ = false;
    ::unlink(p_.menu.c_str());
}

void SdMachine::mode_ro()
{
    ro_noted_ = true;
    append(AppendKind::Restart);
}

void SdMachine::writable(bool on)
{
    on = on && !loose_;
    if (!on)
        ::unlink(p_.card_rw.c_str());
    hooks_.card_writable(on);
}

bool SdMachine::unclose()
{
    closed_was_ = fat_record(record_line()).closed;
    if (!have_vol_)
        return unclose_all();
    if (closed_was_.empty())
        return true;
    rec(vol_, [](FatRecord& r) { r.closed.clear(); });
    return fat_record(record_line()).closed.empty();
}

bool SdMachine::unclose_all() const
{
    std::string text = read_small(p_.record);
    if (text.find(" closed ") == std::string::npos)
        return true;
    text = fat_reopen(text);
    return write_atomic(p_.record, text.data(), text.size(), "", board::kDataMode);
}

void SdMachine::opened()
{
    bool open = unclose();
    std::string was;
    was.swap(closed_was_);
    if (!open)
        fprintf(stderr, "funeos: sd check record %s not reopened\n", p_.record.c_str());
    if (!have_vol_ || (!loose_ && rw_marked()))
        return;
    if (open && !loose_ && !exists(p_.menu) && (!was.empty() || record_line().empty())) {
        rw_mark();
        return;
    }
    ::unlink(p_.card_rw.c_str());
    record("deep");
}

std::string SdMachine::rw_line(std::string* cid) const
{
    unsigned a = 0, b = 0;
    *cid = trim(read_small(p_.block + "/" + disk_ + "/device/cid")) + "\n";
    if (!have_vol_ || *cid == "\n" || !mount_dev(&a, &b))
        return "";
    return std::to_string(a) + ":" + std::to_string(b) + " " + fat_vol(vol_.serial, vol_.total) + "\n";
}

bool SdMachine::rw_marked() const
{
    std::string cid, line = rw_line(&cid);
    return !line.empty() && read_small(p_.card_rw) == line && read_small(p_.card_cid) == cid;
}

void SdMachine::rw_mark()
{
    std::string cid, line = loose_ ? "" : rw_line(&cid);
    if (!line.empty() && write_atomic(p_.card_cid, cid.data(), cid.size()) &&
        write_atomic(p_.card_rw, line.data(), line.size()))
        return;
    ::unlink(p_.card_rw.c_str());
    if (!loose_ && have_vol_)
        fprintf(stderr, "funeos: sd %s not written\n", p_.card_rw.c_str());
}

bool SdMachine::appendable(const std::string& line) const
{
    return line.empty() || line.compare(0, 8, "checked ") == 0 || line == "checked";
}

AppendKind SdMachine::adopt_kind(const SdJob& j) const
{
    if (j.rc[0] == kFatNotChecked)
        return AppendKind::Copy;
    if (j.rc[0] != kFatClean)
        return AppendKind::Restart;
    std::string line = fat_line(read_small(p_.record), j.vol);
    if (pend_has(j.vol) || fat_record(line).fix)
        return AppendKind::Restart;
    if (trim(read_small(p_.proven)) == trim(fat_key(j.vol) + " " + j.cid))
        return AppendKind::Proven;
    return appendable(line) ? AppendKind::Copy : AppendKind::Restart;
}

void SdMachine::append(AppendKind a)
{
    hooks_.append(a);
    std::string key = fat_key(vol_) + " " + ident_cid_ + "\n";
    if (a != AppendKind::Proven || !have_vol_ || (state_ != SdState::Mounted && state_ != SdState::Mounting))
        ::unlink(p_.proven.c_str());
    else if (!write_atomic(p_.proven, key.data(), key.size()))
        fprintf(stderr, "funeos: sd %s not written\n", p_.proven.c_str());
}

void SdMachine::hold(HoldKind k)
{
    hooks_.hold(k);
    append(AppendKind::Restart);
}

std::string SdMachine::record_line() const { return have_vol_ ? fat_line(read_small(p_.record), vol_) : ""; }

void SdMachine::record(const std::string& cls)
{
    if (!have_vol_)
        return;
    rec(vol_, [&](FatRecord& r) {
        if (cls.empty()) {
            r = FatRecord{};
            return;
        }
        r.cls = cls;
        r.closed.clear();
    });
}

int SdMachine::seen(const std::string& what) const
{
    std::string text = read_small(p_.check_seen), line = fat_key(vol_) + " " + what + "\n";
    int n = 0;
    for (size_t a = text.find(line); a != std::string::npos; a = text.find(line, a + 1))
        if (a == 0 || text[a - 1] == '\n')
            n++;
    return n;
}

void SdMachine::see(const std::string& what)
{
    std::string text = read_small(p_.check_seen) + fat_key(vol_) + " " + what + "\n";
    if (!write_atomic(p_.check_seen, text.data(), text.size()))
        fprintf(stderr, "funeos: sd check %s not written\n", p_.check_seen.c_str());
}

void SdMachine::check_note(SdNote n, bool always)
{
    if (!always && seen("toast"))
        return;
    see("toast");
    hooks_.note(n);
}

void SdMachine::artfix_end()
{
    if (!artfix_)
        return;
    artfix_ = false;
    check_note(SdNote::CheckErrors, false);
}

bool SdMachine::pend_has(const FatVolume& v) const
{
    if (!exists(p_.fix_pend))
        return false;
    if (access(p_.fix_pend.c_str(), R_OK) != 0)
        return true;
    return fat_pend_has(read_small(p_.fix_pend), v);
}

void SdMachine::pend_drop()
{
    FatFileStore s;
    std::string text;
    std::vector<uint64_t> runs;
    if (s.get(p_.fix_pend, &text) || !s.put(p_.fix_pend, fat_pend_drop(text, vol_, &runs))) {
        fprintf(stderr, "funeos: sd %s not written\n", p_.fix_pend.c_str());
        return;
    }
    rec(vol_, [](FatRecord& r) { r.fixfail = 0; });
    log_event("funeos: sd pending repair %s after the check\n", pend_has(vol_) ? "not read, kept" : "dropped");
}

bool SdMachine::fix_child(pid_t pid, std::string* cmd) const
{
    std::string c = proc_cmdline(p_.proc, pid, real_of(kFatck));
    bool ok = c.compare(0, sizeof kFatck, kFatck, sizeof kFatck) == 0 &&
              c.find(std::string("\0--repair\0", 10)) != std::string::npos;
    if (ok && cmd)
        *cmd = std::move(c);
    return ok;
}

int SdMachine::repair_wanted(SdJob& j)
{
    if (!have_vol_ || trim(read_small(p_.block + "/" + disk_ + "/ro")) == "1")
        return 0;
    if (board::kExfatReadOnly && vol_.fs == "exfat")
        return 0;
    FatVolume v = vol_;
    if (j.rc[0] != kFatClean && j.vol2.has_serial && !pend_has(v) && pend_has(j.vol2))
        v = j.vol2;
    fix_vol_ = v;
    FatRecord r = fat_record(fat_line(read_small(p_.record), v));
    bool pend = pend_has(v), spent = r.fixfail >= 2;
    if (pend && r.torn)
        return 4;
    if (pend && v.scale >= 2 && !forced_)
        return 5;
    if (pend && spent && !(forced_ && vol_.fs == "exfat"))
        return 2;
    if (forced_) {
        if (!pend && !hooks_.power_ok())
            return 3;
        fix_card_ = true;
        return 1;
    }
    if (pend)
        return pend_tried_ ? 0 : 1;
    return v.scale < 2 && r.fix && !r.torn && !spent && repair_due(v) ? 1 : 0;
}

bool SdMachine::repair_due(const FatVolume& v) const
{
    std::string key = fat_key(v) + " repair\n", seen_text = read_small(p_.check_seen);
    return seen_text.compare(0, key.size(), key) != 0 && seen_text.find("\n" + key) == std::string::npos &&
           hooks_.power_ok();
}

void SdMachine::repair_claimed(SdJob& j)
{
    int e = j.rc[0], fd = j.fd;
    j.fd = -1;
    if (state_ != SdState::Mounting) {
        ops_.drop(fd);
        return;
    }
    auto unrepaired = [this] {
        fix_card_ = false;
        mount_now(fix_need_, false);
    };
    if (e) {
        fprintf(stderr, "funeos: sd repair: claim %s: %s, mounted as for a check\n", part_.c_str(), strerror(e));
        unrepaired();
        return;
    }
    if (j.text.empty()) {
        fprintf(stderr, "funeos: sd repair: no partition start, mounted as for a check\n");
        ops_.drop(fd);
        unrepaired();
        return;
    }
    lend();
    std::vector<std::string> argv = {kFatck,     "--repair", "--vol",  fat_vol(fix_vol_.serial, fix_vol_.total),
                                     "--start",  j.text,     "--out",  p_.fix_out,
                                     "--log",    p_.fix_log, "--pend", p_.fix_pend,
                                     "--side",   p_.fix_side, "--progress", p_.fix_prog,
                                     "--bound",  std::to_string(fix_vol_.fix_scale * kRepairMs)};
    if (fix_vol_.fs == "exfat") {
        argv.push_back("--fs");
        argv.push_back("exfat");
    }
    std::string line;
    for (const std::string& a : argv)
        line += (line.empty() ? "" : " ") + a;
    std::string text = "0\n" + line + "\n";
    ::unlink(p_.fix_out.c_str());
    ::unlink(p_.fix_prog.c_str());
    if (!write_atomic(p_.fix_marker, text.data(), text.size())) {
        fprintf(stderr, "funeos: sd repair: marker %s not written, mounted as for a check\n", p_.fix_marker.c_str());
        ops_.drop(fd);
        unrepaired();
        return;
    }
    pid_t pid = ops_.spawn(argv, fd, true);
    ops_.drop(fd);
    if (pid <= 0) {
        fprintf(stderr, "funeos: sd repair: spawn %s failed, mounted as for a check\n", kFatck);
        ::unlink(p_.fix_marker.c_str());
        unrepaired();
        return;
    }
    if (trim(read_small(p_.proc + "/" + std::to_string(pid) + "/oom_score_adj")) != "-1000")
        fprintf(stderr, "funeos: sd repair: oom_score_adj of %d not set\n", (int)pid);
    text = std::to_string(pid) + "\n" + line + "\n";
    if (!write_atomic(p_.fix_marker, text.data(), text.size()))
        fprintf(stderr, "funeos: sd repair: marker %s not rewritten\n", p_.fix_marker.c_str());
    fix_ = pid;
    fix_own_ = true;
    fix_prog_ = true;
    fix_adopted_ = fix_launcher_ = false;
    fix_ms_ = repair_ms(fix_vol_);
    fix_until_ = ops_.now_ms() + fix_ms_;
    if (pend_has(fix_vol_))
        pend_tried_ = true;
    if (!fix_card_) {
        std::string seen_text = read_small(p_.check_seen) + fat_key(fix_vol_) + " repair\n";
        if (!write_atomic(p_.check_seen, seen_text.data(), seen_text.size()))
            fprintf(stderr, "funeos: sd check %s not written\n", p_.check_seen.c_str());
    }
    log_event("funeos: sd repair %s, pid %d\n", part_.c_str(), (int)pid);
}

namespace {

std::string worker_dir(const std::string& proc, pid_t of)
{
    std::string hit;
    DIR* d = opendir(proc.c_str());
    if (!d)
        return hit;
    while (dirent* e = readdir(d)) {
        if (!numeric(e->d_name))
            continue;
        std::string st = read_small(proc + "/" + e->d_name + "/stat");
        size_t at = st.rfind(')');
        if (at != std::string::npos && at + 4 < st.size() && atoi(st.c_str() + at + 4) == (int)of) {
            hit = proc + "/" + e->d_name;
            break;
        }
    }
    closedir(d);
    return hit;
}

}

void SdMachine::repair_poll()
{
    if (fix_ <= 0 || io_.busy())
        return;
    int code = -1;
    if (fix_own_ ? ops_.reap(fix_, &code) : !fix_child(fix_)) {
        repair_end();
        return;
    }
    if (ops_.now_ms() < fix_until_)
        return;
    fix_until_ = ops_.now_ms() + kCheckSlackMs;
    std::string pd = worker_dir(p_.proc, fix_), on;
    if (pd.empty())
        pd = p_.proc + "/" + std::to_string(fix_);
    char s = proc_state(pd);
    if (fix_killed_) {
        if (s == 'D')
            ops_.term(fix_);
        else
            kill_fatck(fix_);
        return;
    }
    if (s == 'D')
        stop_where(pd, &on);
    count_fail(fix_vol_);
    fix_counted_ = true;
    fprintf(stderr, "funeos: sd repair %d still running after %d s in state %c%s, counted, stopped\n", (int)fix_,
            (int)(fix_ms_ / 1000), s, on.c_str());
    ops_.term(fix_);
    ::unlink((fix_launcher_ ? p_.fix_fold : p_.fix_out).c_str());
    ::unlink(p_.fix_prog.c_str());
    fix_killed_ = true;
}

void SdMachine::stop_where(const std::string& pd, std::string* on) const
{
    std::string sc = trim(read_small(pd + "/syscall"));
    char nr[24] = "";
    unsigned long long a0 = 0;
    if (sscanf(sc.c_str(), "%23s %llx", nr, &a0) != 2 || nr[0] == '-') {
        *on = ", syscall " + std::string(sc.empty() ? "?" : nr[0] == '-' ? nr : sc.c_str());
        return;
    }
    std::string fd = pd + "/fd/" + std::to_string(a0), link = link_of(fd);
    *on = ", fd " + std::to_string(a0) + " " + (link.empty() ? std::string("?") : link);
}

void SdMachine::repair_end()
{
    fix_ = 0;
    fix_killed_ = false;
    ::unlink(p_.fix_marker.c_str());
    ::unlink(p_.fix_prog.c_str());
    const std::string& out = fix_launcher_ ? p_.fix_fold : p_.fix_out;
    if (fix_counted_)
        ::unlink(out.c_str());
    std::string res = read_small(out);
    bool ro_only = false, need = false, card = false;
    int cls = fold(res, fix_vol_, &ro_only, &need, &card);
    single_ = cls == kFatReport && fix_vol_.fs == "exfat";
    if (cls == kFatClean || cls == kFatReport)
        backs_ = 0;
    if (fix_launcher_)
        ::unlink(p_.fix_fold.c_str());
    fix_counted_ = fix_launcher_ = false;
    if (!ro_only && pend_has(fix_vol_))
        need = true;
    mount_kind_ = appendable(fat_line(read_small(p_.record), fix_vol_)) ? AppendKind::Copy : AppendKind::Restart;
    bool reread =
        fix_adopted_ || mount_type_.empty() || fix_vol_.serial != vol_.serial || fix_vol_.total != vol_.total;
    fix_adopted_ = false;
    if (reread) {
        vol_ = fix_vol_;
        have_vol_ = true;
    }
    switch (cls) {
    case kFatClean:
        if (fix_card_)
            hooks_.note(SdNote::Checked);
        break;
    case kFatReport:
    case kFatBlocking:
    case kFatMismatch:
        if (cls != kFatReport || !need)
            check_note(cls == kFatReport ? SdNote::CheckErrors : SdNote::ErrorsComputer, fix_card_);
        break;
    case kFatNotChecked:
        if (fix_card_ && !need)
            hooks_.note(SdNote::NotChecked);
        break;
    default:
        break;
    }
    forced_ = need && fix_card_;
    if (state_ != SdState::Mounting)
        return;
    ioend_pending_ = card;
    ioend_vol_ = fix_vol_;
    if (reread) {
        reread_ = true;
        reread_need_ = need;
        reread_ro_ = ro_only;
        read_volume();
        return;
    }
    mount_now(need, ro_only);
}

int SdMachine::fold(const std::string& res, const FatVolume& v, bool* ro_only, bool* need, bool* card)
{
    int cls = !res.empty() && res[0] >= '0' && res[0] <= '9' ? atoi(res.c_str()) : -1;
    std::string why, crc, lost = "0", writes = "0", drops = "0", cuts = "0", more;
    std::vector<std::string> named;
    bool dirty = false, dropped = false, art = false;
    for (size_t a = res.find('\n'); a != std::string::npos && a + 1 < res.size();) {
        size_t b = res.find('\n', a + 1);
        std::string line = res.substr(a + 1, (b == std::string::npos ? res.size() : b) - a - 1);
        a = b;
        std::string k = line.substr(0, line.find(' ')), val = line.size() > k.size() ? line.substr(k.size() + 1) : "";
        if (k == "why")
            why = val;
        else if (k == "fatcrc")
            crc = val;
        else if (k == "dirty")
            dirty = val == "1";
        else if (k == "fix_lost")
            lost = val;
        else if (k == "fix_drop")
            drops = val;
        else if (k == "fix_cut")
            cuts = val;
        else if (k.compare(0, 4, "fix_") == 0)
            more += ", " + line;
        else if (k == "entry")
            named.push_back(val);
        else if (k == "exfat_line" || k == "exfat_stop")
            fprintf(stderr, "funeos: sd repair %s: %s\n", k == "exfat_stop" ? "read only for" : "said", val.c_str());
        else if (k == "writes")
            writes = val;
        else if (k == "redo_drop")
            dropped = true;
        else if (k == "art_drop" || k == "art_cut")
            art = true;
    }
    named_ = user_entry(named);
    bool refused = cls == kFatBlocking && art &&
                   (why == "veto" || why == "cap" || why == "lostdir" || why == "onefat" || why == "budget");
    bool veto = (why == "veto" || why == "lostdir" || why == "cap" || refused) && !crc.empty(), pending = pend_has(v);
    std::string state = fat_rerun_state(cls, dirty, crc);
    rec(v, [&](FatRecord& r) {
        bool had = r.fix;
        r.closed.clear();
        r.fix = false;
        if (dropped && !pending)
            r.fixfail = 0;
        if (veto) {
            r.veto = why;
            r.veto_crc = crc;
            if (why == "cap")
                r.cap_rerun = state;
        }
        switch (cls) {
        case kFatClean:
            if (!dirty)
                r = FatRecord{};
            else
                r.cls = "checked";
            return;
        case kFatRepaired:
            r = FatRecord{};
            r.cls = "fixed";
            if (veto) {
                r.veto = why;
                r.veto_crc = crc;
                if (why == "cap")
                    r.cap_rerun = state;
            }
            return;
        case kFatReport:
            r.cls = "reported";
            return;
        case kFatBlocking:
        case kFatMismatch:
            r.cls = "errors";
            r.torn = r.torn || why == "torn";
            if (cls == kFatBlocking && (why == "time" || why == "exfat"))
                r.fixfail++;
            return;
        case kFatNotChecked:
            if (r.cls.empty())
                r = FatRecord{};
            return;
        default:
            r.cls = "deep";
            r.fix = had;
            if (why == "readback" || why == "neighbour" || (cls == kFatIo && why == "exfat") ||
                (cls < 0 && pending && !fix_counted_))
                r.fixfail++;
            return;
        }
    });
    if (((cls == kFatClean && !dirty) || cls == kFatRepaired) &&
        trim(read_small(p_.fix_cut)) == fat_vol(v.serial, v.total))
        ::unlink(p_.fix_cut.c_str());
    std::string kept = fat_record(fat_line(read_small(p_.record), v)).cls;
    if (card)
        *card = cls == kFatIo && (why == "io" || why == "write");
    *ro_only = cls == kFatBlocking || cls == kFatMismatch;
    bool ex = v.fs == "exfat" || res.find("\nfs exfat\n") != std::string::npos;
    *need = cls == kFatRepaired || (cls == kFatReport && ex) ||
            (cls != kFatClean && cls != kFatReport && cls != kFatNotChecked && !*ro_only) ||
            (cls == kFatNotChecked && (kept == "deep" || ex));
    if (cls == kFatRepaired) {
        fprintf(stderr, "funeos: sd repair: %s art folders dropped, %s cut, %s lost freed, %s writes%s\n",
                drops.c_str(), cuts.c_str(), lost.c_str(), writes.c_str(), more.c_str());
        for (auto& s : named)
            fprintf(stderr, "funeos: sd repair fixed: %s\n", s.c_str());
    } else if (cls == kFatBlocking && why == "torn")
        fprintf(stderr, "funeos: sd repair stopped: a torn sector, card read only\n");
    else if (cls < 0)
        fprintf(stderr, "funeos: sd repair ended with no result\n");
    else if (!why.empty())
        fprintf(stderr, "funeos: sd repair ended %d: %s\n", cls, why.c_str());
    else
        log_event("funeos: sd repair ended %d\n", cls);
    return cls;
}

void SdMachine::stop_fix(bool ask)
{
    if (fix_ <= 0)
        return;
    log_event("funeos: sd repair %d stopped\n", (int)fix_);
    if (ask)
        ops_.term(fix_);
    else
        kill_fatck(fix_);
    if (fix_own_ || ask)
        stopped_.push_back(fix_);
    fix_ = 0;
    fix_killed_ = fix_counted_ = false;
    ::unlink(p_.fix_marker.c_str());
    ::unlink(p_.fix_prog.c_str());
}

void SdMachine::fold_launcher()
{
    std::string res = read_small(p_.fix_fold);
    if (res.empty() && !exists(p_.fix_fold))
        return;
    lend();
    size_t at = res.find("\nvol ");
    unsigned serial = 0;
    unsigned long long total = 0;
    if (at != std::string::npos && sscanf(res.c_str() + at + 5, "%8x:%llu", &serial, &total) == 2) {
        FatVolume v;
        v.serial = serial;
        v.total = (uint32_t)total;
        bool ro_only, need;
        fprintf(stderr, "funeos: sd repair at power off ended %d\n", fold(res, v, &ro_only, &need));
    } else {
        fprintf(stderr, "funeos: sd repair at power off: no volume in %s\n", p_.fix_fold.c_str());
    }
    ::unlink(p_.fix_fold.c_str());
}

void SdMachine::fold_cut()
{
    std::string cut = read_small(p_.fix_cut);
    if (cut.empty() && !exists(p_.fix_cut))
        return;
    unsigned serial = 0;
    unsigned long long total = 0;
    if (sscanf(cut.c_str(), "%8x:%llu", &serial, &total) == 2) {
        FatVolume v;
        v.serial = serial;
        v.total = (uint32_t)total;
        std::string res = read_small(p_.fix_fold);
        int cls = !res.empty() && res[0] >= '0' && res[0] <= '9' ? atoi(res.c_str()) : -1;
        size_t w = res.find("\nwhy ");
        std::string why = w == std::string::npos ? "" : res.substr(w + 5, res.find('\n', w + 5) - w - 5);
        bool settled = cls == kFatClean || cls == kFatRepaired ||
                       (cls == kFatBlocking && (why == "time" || why == "exfat")) ||
                       (cls == kFatIo && (why == "exfat" || why == "readback" || why == "neighbour"));
        if (settled && res.find("\nvol " + fat_vol(v.serial, v.total) + "\n") != std::string::npos) {
            log_event("funeos: sd repair cut at the launcher's bound, its result counts\n");
        } else {
            count_fail(v);
            fprintf(stderr, "funeos: sd repair cut at the launcher's bound, counted\n");
        }
    } else {
        fprintf(stderr, "funeos: sd repair cut: no volume in %s\n", p_.fix_cut.c_str());
    }
    ::unlink(p_.fix_cut.c_str());
}

void SdMachine::lend()
{
    std::string n = std::to_string(strtoull(read_small(p_.writer).c_str(), nullptr, 10) + 1) + "\n";
    if (!write_atomic(p_.writer, n.data(), n.size(), "", board::kDataMode))
        fprintf(stderr, "funeos: sd %s not written\n", p_.writer.c_str());
}

bool SdMachine::hw_ro() const
{
    return trim(read_small(p_.block + "/" + disk() + "/ro")) == "1";
}

bool SdMachine::errors_held() const
{
    return ro_by_check_ && !checking() && have_vol_ && (pend_has(vol_) || fat_record(record_line()).cls == "errors");
}

bool SdMachine::adopt_fix()
{
    pid_t pid = (pid_t)atoi(trim(read_small(p_.fix_marker)).c_str());
    std::string c;
    if (!fix_child(pid, &c)) {
        pid = 0;
        if (DIR* d = opendir(p_.proc.c_str())) {
            while (dirent* e = readdir(d))
                if (numeric(e->d_name) && fix_child((pid_t)atoi(e->d_name), &c)) {
                    pid = (pid_t)atoi(e->d_name);
                    break;
                }
            closedir(d);
        }
    }
    if (pid <= 0) {
        ::unlink(p_.fix_marker.c_str());
        ::unlink(p_.fix_prog.c_str());
        return false;
    }
    fix_prog_ = c.find(std::string("\0--progress\0", 12)) != std::string::npos;
    if (!fix_prog_)
        ::unlink(p_.fix_prog.c_str());
    size_t at = c.find(std::string("\0--vol\0", 7));
    unsigned serial = 0;
    unsigned long long total = 0;
    if (at == std::string::npos || sscanf(c.c_str() + at + 7, "%8x:%llu", &serial, &total) != 2)
        return false;
    std::string d = disk();
    fix_vol_ = FatVolume{};
    fix_vol_.serial = serial;
    fix_vol_.total = (uint32_t)total;
    vol_ = fix_vol_;
    have_vol_ = true;
    fix_ = pid;
    fix_own_ = false;
    fix_adopted_ = true;
    fix_launcher_ = c.find(std::string("\0--out\0", 7) + p_.fix_fold + '\0') != std::string::npos;
    lend();
    fix_card_ = fix_need_ = false;
    unsigned long long bound = 0;
    size_t b = c.find(std::string("\0--bound\0", 9));
    if (b != std::string::npos)
        sscanf(c.c_str() + b + 9, "%9llu", &bound);
    bool slack = c.find(std::string("\0--claim\0", 9)) != std::string::npos ||
                 c.find(std::string("\0--fs\0exfat\0", 12)) != std::string::npos;
    fix_ms_ = std::max<int64_t>(kRepairMs, (int64_t)bound) + (slack ? kCheckSlackMs : 0);
    fix_until_ = ops_.now_ms() + fix_ms_;
    int64_t prefer = -1;
    unsigned long long from = 0;
    size_t st = c.find(std::string("\0--start\0", 9));
    if (st != std::string::npos && sscanf(c.c_str() + st + 9, "%19llu", &from) == 1)
        prefer = (int64_t)from;
    disk_ = d;
    part_.clear();
    rec_ = cover_ = false;
    mount_type_.clear();
    foreign_.clear();
    std::string node = p_.dev + "/" + d, block = p_.block;
    io("layout",
       [node, block, d, prefer](SysOps& ops, SdJob& j) { j.rc = {read_layout(ops, node, block, d, j, prefer)}; },
       [this](SdJob& j) {
           if (j.rc[0]) {
               fprintf(stderr, "funeos: sd %s layout: %s: %s\n", disk_.c_str(), j.text.c_str(), strerror(j.rc[0]));
               return;
           }
           part_ = j.lay.node.empty() ? "" : p_.dev + "/" + j.lay.node;
           rec_ = j.rec;
           cover_ = j.cover;
           mount_type_ = card_mount_type(j.lay.fs);
           foreign_ = j.lay.foreign;
       });
    adopt_ = Adopt::None;
    mount_at_ = now();
    d_at_ = 0;
    d_logged_ = d_wait_ = mount_logged_ = false;
    part_tries_ = 0;
    mstep_ = Mstep::Repair;
    set(SdState::Mounting);
    if (::mkdir(p_.mnt.c_str(), 0777) != 0 && errno != EEXIST)
        fprintf(stderr, "funeos: sd mkdir %s: %s\n", p_.mnt.c_str(), strerror(errno));
    log_event("funeos: sd repair %d still runs\n", (int)pid);
    return true;
}

void SdMachine::rec(const FatVolume& v, const std::function<void(FatRecord&)>& edit)
{
    std::string old = read_small(p_.record);
    FatRecord r = fat_record(fat_line(old, v));
    edit(r);
    std::string text = fat_put(old, v, fat_record_text(r));
    if (text != old && !write_atomic(p_.record, text.data(), text.size(), "", board::kDataMode))
        fprintf(stderr, "funeos: sd check record %s not written\n", p_.record.c_str());
}

void SdMachine::count_fail(const FatVolume& v)
{
    rec(v, [](FatRecord& r) {
        if (r.cls.empty())
            r.cls = "deep";
        r.fixfail++;
    });
}

int SdMachine::check_card()
{
    if (observe())
        return EPERM;
    if (!checkable())
        return EINVAL;
    if (state_ == SdState::Mounted) {
        begin_release(SdThen::Check);
        return 0;
    }
    hold(HoldKind::Gone);
    forced_ = true;
    begin_mount(Adopt::None, RunTrigger::CheckCard);
    return 0;
}

RunTrigger SdMachine::then_trigger() const
{
    return then_ == SdThen::Format  ? RunTrigger::FormatEnd
           : then_ == SdThen::Check ? RunTrigger::CheckCard
                                    : RunTrigger::ExportEnd;
}

void SdMachine::run_begin(RunTrigger t)
{
    run_end("replaced");
#if FD_DEVCTL
    if (exists(p_.run_off))
        return;
#endif
    run_ = SdRun{};
    run_.id = ++run_ids_;
    run_.live = true;
    run_.trigger = t;
    run_.start = now();
    run_moved_ = now();
    log_event("funeos: sd run %u starts, trigger %d\n", run_.id, (int)t);
}

void SdMachine::run_step(RunStep s)
{
    if (!run_.live || run_.step == s)
        return;
    run_.step = s;
    run_.known = false;
    run_.phase.clear();
    run_.k = run_.n = 0;
    run_.done = run_.total = 0;
    run_.stalled = false;
    run_moved_ = now();
    prog_at_ = now() - kProgMs;
}

void SdMachine::run_end(const char* why)
{
    keep_ = false;
    if (!run_.live)
        return;
    log_event("funeos: sd run %u ends in %s: %s, %lld ms\n", run_.id, run_step_name(run_.step), why,
              (long long)(now() - run_.start));
    run_.live = false;
}

void SdMachine::card_step(uint32_t id, CardStep s)
{
    if (!run_.live || id != run_.id || run_.step == RunStep::Mount || run_.step == RunStep::Repair ||
        run_.step == RunStep::KnownGood)
        return;
    if (s == CardStep::Done) {
        run_end("done");
        return;
    }
    run_step(s == CardStep::Index  ? RunStep::Index
             : s == CardStep::Scan ? RunStep::Scan
                                   : RunStep::Scanning);
}

void SdMachine::keep_begin()
{
    run_begin(RunTrigger::KnownGood);
    run_step(RunStep::KnownGood);
    keep_ = true;
}

void SdMachine::keep_end(const char* why)
{
    if (keep_)
        run_end(why);
}

void SdMachine::card_live(uint32_t id)
{
    if (!run_.live || id != run_.id || run_.step != RunStep::Index)
        return;
    run_moved_ = now();
    run_.stalled = false;
}

void SdMachine::run_tick()
{
    if (!run_.live)
        return;
    if (run_.step == RunStep::Mount || run_.step == RunStep::Repair)
        run_step(state_ == SdState::Mounting && (mstep_ == Mstep::Repair || mstep_ == Mstep::Pend) ? RunStep::Repair
                                                                                                   : RunStep::Mount);
    bool child = run_.step == RunStep::Repair && (fix_ > 0 || pend_ > 0);
    if (child && fix_prog_ && now() - prog_at_ >= kProgMs) {
        prog_at_ = now();
        run_progress();
    }
    if (run_.stalled || child || run_.step == RunStep::Scanning || run_.step == RunStep::KnownGood ||
        now() - run_moved_ < kRunStallMs)
        return;
    run_.stalled = true;
    fprintf(stderr, "funeos: sd run stalled in %s\n", run_step_name(run_.step));
    fail_record(p_.fail, "sd", std::string("stalled ") + run_step_name(run_.step));
}

void SdMachine::run_progress()
{
    std::string text = read_small(p_.fix_prog);
    if (text.empty()) {
        if (!exists(p_.fix_prog))
            run_.known = false;
        return;
    }
    char ph[16] = {};
    unsigned k = 0, n = 0;
    unsigned long long done = 0, total = 0;
    if (text.back() != '\n' || sscanf(text.c_str(), "%15s %u %u %llu %llu", ph, &k, &n, &done, &total) != 5 || !k ||
        n < k || done > total)
        return;
    if (run_.known && (k < run_.k || (k == run_.k && done < run_.done)))
        return;
    run_.known = true;
    run_.phase = ph;
    run_.k = k;
    run_.n = n;
    run_.done = done;
    run_.total = total;
}

}
