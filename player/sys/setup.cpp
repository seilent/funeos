#include "setup.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/mmc/ioctl.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr uint32_t kSendExtCsd = 8, kR1Adtc = 0xb5;
constexpr size_t kAlignBytes = 4096;
constexpr uint32_t kZeroHead = 8, kTailChunk = 2048;
constexpr uint64_t kGiB = 2097152;
constexpr const char* kNotWritten = "internal storage could not be written";
constexpr const char *kDamaged = "storage layout damaged", *kSetupFailed = "setup failed";

const char* shape_name(const GptCopy& c)
{
    if (!c.valid)
        return "bad";
    return c.shape == GptShape::Old ? "old" : c.shape == GptShape::New ? "new" : "foreign";
}

const char* state_word(SetupState s)
{
    switch (s) {
    case SetupState::SplitStarted:
        return "split";
    case SetupState::FormatPending:
        return "pending";
    case SetupState::Done:
        return "done";
    case SetupState::RestoreStarted:
        return "restore";
    case SetupState::Restored:
        return "restored";
    case SetupState::None:
        break;
    }
    return "none";
}

std::string failed(const std::string& detail, const char* why)
{
    fprintf(stderr, "funeos: setup %s\n", detail.c_str());
    return why;
}

GptShape shape_of(const GptCopy& c) { return c.valid ? c.shape : GptShape::Invalid; }

bool write_copy(BlockDev& d, const Sectors& raw, bool primary)
{
    uint64_t n = d.sectors();
    const uint8_t* h = raw.data() + (primary ? 0 : kGptEntrySectors * kSector);
    const uint8_t* e = raw.data() + (primary ? kSector : 0);
    uint64_t hl = primary ? 1 : n - 1, el = primary ? 2 : n - kGptCopySectors, at = primary ? 1 : el;
    Sectors back(raw.size());
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!d.write(el, e, kGptEntrySectors) || !d.write(hl, h, 1) || !d.flush() ||
            !d.read(at, back.data(), kGptCopySectors))
            return false;
        if (back == raw)
            return true;
    }
    return false;
}

bool zero_sectors(BlockDev& d, uint64_t lba, uint32_t n)
{
    Sectors z((size_t)n * kSector, 0);
    return put_sectors(d, lba, z.data(), n);
}

bool old_pair(const Sectors& p, const Sectors& b, uint64_t n)
{
    GptCopy a = gpt_parse(p, true, n), c = gpt_parse(b, false, n);
    return a.shape == GptShape::Old && c.shape == GptShape::Old && gpt_same(a, c);
}

bool read_setup_file(const std::string& path, size_t skip, Sectors& out)
{
    std::vector<uint8_t> raw;
    size_t want = (size_t)kGptCopySectors * kSector;
    if (!read_file(path, raw, want + skip) || raw.size() != want + skip)
        return false;
    out.assign(raw.begin() + (long)skip, raw.end());
    return true;
}

bool fits(const Sectors& orig_primary, const GptCopy& live)
{
    if (!live.valid || orig_primary.size() != (size_t)kGptCopySectors * kSector)
        return false;
    const uint8_t* e = orig_primary.data() + kSector;
    return memcmp(e, live.entries(), (kStockParts - 1) * kGptEntrySize) == 0 &&
           memcmp(e + (kStockParts - 1) * kGptEntrySize, live.entries() + (kStockParts - 1) * kGptEntrySize, 40) == 0;
}

const GptCopy* live_copy(const DiskCheck& k)
{
    for (GptShape s : {GptShape::New, GptShape::Old})
        for (const GptCopy* c : {&k.primary, &k.backup})
            if (shape_of(*c) == s)
                return c;
    return nullptr;
}

bool split_originals(const DiskCheck& k, uint64_t n, Sectors& p, Sectors& b)
{
    if (shape_of(k.primary) != GptShape::Old)
        return false;
    p = k.primary.raw;
    if (shape_of(k.backup) == GptShape::Old && gpt_same(k.primary, k.backup))
        b = k.backup.raw;
    else if (k.rec.payload && k.rec.orig_primary == p && old_pair(k.rec.orig_primary, k.rec.orig_backup, n))
        b = k.rec.orig_backup;
    else
        b = gpt_mirror(k.primary, n);
    return true;
}

bool originals(const DiskCheck& k, const std::string& setup_dir, uint64_t n, Sectors& p, Sectors& b)
{
    const GptCopy* live = live_copy(k);
    if (!live)
        return false;
    if (k.rec.payload && old_pair(k.rec.orig_primary, k.rec.orig_backup, n) && fits(k.rec.orig_primary, *live)) {
        p = k.rec.orig_primary;
        b = k.rec.orig_backup;
        return true;
    }
    if (!setup_dir.empty() && read_setup_file(setup_dir + "/" + kSetupFiles[0], kSector, p) &&
        read_setup_file(setup_dir + "/" + kSetupFiles[1], 0, b) && old_pair(p, b, n) && fits(p, *live))
        return true;
    if (shape_of(k.primary) == GptShape::Old && shape_of(k.backup) == GptShape::Old && gpt_same(k.primary, k.backup)) {
        p = k.primary.raw;
        b = k.backup.raw;
        return true;
    }
    if (shape_of(k.primary) == GptShape::Old) {
        p = k.primary.raw;
        b = gpt_mirror(k.primary, n);
        return true;
    }
    if (shape_of(k.backup) == GptShape::Old) {
        b = k.backup.raw;
        p = gpt_mirror(k.backup, n);
        return true;
    }
    const GptCopy& c = shape_of(k.primary) == GptShape::New ? k.primary : k.backup;
    return gpt_unsplit(c, n, p, b);
}

std::string tail_check(BlockDev& d, const DiskCheck& k)
{
    uint64_t n = d.sectors(), from = k.primary.parts[kStockParts - 1].last + 1, to = n - 1 - kGptCopySectors;
    uint64_t rec = record_lba(n);
    Sectors buf((size_t)kTailChunk * kSector);
    for (uint64_t at = from; at <= to;) {
        uint32_t m = (uint32_t)std::min<uint64_t>(kTailChunk, to - at + 1);
        if (!d.read(at, buf.data(), m))
            return failed("tail unreadable", "internal storage unreadable");
        for (uint32_t i = 0; i < m; i++) {
            uint64_t lba = at + i;
            if (lba >= rec && lba < rec + kRecordSectors)
                continue;
            const uint8_t* s = buf.data() + (size_t)i * kSector;
            if (std::any_of(s, s + kSector, [](uint8_t v) { return v != 0; }))
                return failed("the end of storage is not empty", "storage layout not known");
        }
        at += m;
    }
    return "";
}

void fail(DiskCheck& k, std::string why)
{
    k.action = SetupAction::Error;
    k.why = std::move(why);
}

}

EmmcDev::EmmcDev(const std::string& path)
{
    fd_ = ::open(path.c_str(), O_RDWR | O_DIRECT | O_CLOEXEC);
    uint64_t bytes = 0;
    if (fd_ >= 0 && ioctl(fd_, BLKGETSIZE64, &bytes) == 0)
        n_ = bytes / kSector;
}

EmmcDev::~EmmcDev()
{
    if (fd_ >= 0)
        ::close(fd_);
}

bool EmmcDev::read(uint64_t lba, void* buf, uint32_t n)
{
    size_t len = (size_t)n * kSector, cap = (len + kAlignBytes - 1) / kAlignBytes * kAlignBytes;
    if (fd_ < 0 || lba + n > n_)
        return false;
    uint8_t* b = (uint8_t*)aligned_alloc(kAlignBytes, cap);
    if (!b)
        return false;
    size_t done = 0;
    while (done < len) {
        ssize_t r = pread(fd_, b + done, len - done, (off_t)(lba * kSector + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        done += (size_t)r;
    }
    if (done == len)
        memcpy(buf, b, len);
    free(b);
    return done == len;
}

bool EmmcDev::write(uint64_t lba, const void* buf, uint32_t n)
{
    size_t len = (size_t)n * kSector, cap = (len + kAlignBytes - 1) / kAlignBytes * kAlignBytes;
    if (fd_ < 0 || lba + n > n_)
        return false;
    uint8_t* b = (uint8_t*)aligned_alloc(kAlignBytes, cap);
    if (!b)
        return false;
    memcpy(b, buf, len);
    size_t done = 0;
    while (done < len) {
        ssize_t w = pwrite_at(fd_, b + done, len - done, (off_t)(lba * kSector + done));
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        done += (size_t)w;
    }
    free(b);
    return done == len;
}

bool EmmcDev::flush() { return fd_ >= 0 && fsync(fd_) == 0; }

bool EmmcDev::ext_csd(uint8_t* out)
{
    if (fd_ < 0)
        return false;
    uint8_t* b = (uint8_t*)aligned_alloc(kAlignBytes, kAlignBytes);
    if (!b)
        return false;
    mmc_ioc_cmd c{};
    c.opcode = kSendExtCsd;
    c.flags = kR1Adtc;
    c.blksz = kSector;
    c.blocks = 1;
    mmc_ioc_cmd_set_data(c, b);
    bool ok = ioctl(fd_, MMC_IOC_CMD, &c) == 0;
    if (ok)
        memcpy(out, b, kSector);
    free(b);
    return ok;
}

const char* setup_action_name(SetupAction a)
{
    switch (a) {
    case SetupAction::Offer:
        return "offer";
    case SetupAction::OfferAgain:
        return "offer again";
    case SetupAction::Format:
        return "format";
    case SetupAction::Normal:
        return "normal";
    case SetupAction::FinishRestore:
        return "finish restore";
    case SetupAction::Restored:
        return "restored";
    case SetupAction::Error:
        break;
    }
    return "error";
}

DiskCheck setup_check(BlockDev& d, bool full)
{
    DiskCheck k;
    uint64_t n = d.sectors();
    k.lba0.assign(kSector, 0);
    if (n < 4 * kGptAlign || !d.read(0, k.lba0.data(), 1)) {
        fail(k, failed("disk unreadable", "internal storage unreadable"));
        return k;
    }
    if (!gpt_mbr_ok(k.lba0.data())) {
        fail(k, failed("protective mbr", kDamaged));
        return k;
    }
    k.primary = gpt_read(d, true);
    k.backup = gpt_read(d, false);
    k.rec = record_read(d);
    for (const GptCopy* c : {&k.primary, &k.backup})
        if (c->valid && c->shape == GptShape::Invalid) {
            fail(k, failed(std::string(c->primary ? "primary " : "backup ") + c->why, kDamaged));
            return k;
        }
    GptShape p = shape_of(k.primary), b = shape_of(k.backup);
    bool same = gpt_same(k.primary, k.backup);
    SetupState rs = k.rec.valid ? k.rec.state : SetupState::None;
    bool tracked = rs == SetupState::SplitStarted || rs == SetupState::FormatPending || rs == SetupState::Done;
    bool again = shape_of(k.primary) == GptShape::Old && rs == SetupState::SplitStarted;
    for (const GptCopy* c : {&k.primary, &k.backup})
        if (tracked && !again && shape_of(*c) == GptShape::New && !(gpt_split_of(*c) == k.rec.split)) {
            fail(k, failed("partitions differ from fune's setup", "storage layout changed"));
            return k;
        }
    using S = GptShape;
    using St = SetupState;
    bool hit = true;
    if (p == S::Old && b == S::Old && same &&
        (rs == St::None || rs == St::Restored || rs == St::FormatPending || rs == St::Done)) {
        k.action = SetupAction::Offer;
    } else if (p == S::Old && (b != S::Old || same) && rs == St::SplitStarted) {
        k.action = SetupAction::OfferAgain;
    } else if (p != S::Old && b == S::New && rs == St::SplitStarted) {
        k.action = SetupAction::Format;
        k.pending = true;
        k.repair_primary = !(p == S::New && same);
    } else if (p == S::New && b == S::New && same && rs == St::FormatPending) {
        k.action = SetupAction::Format;
    } else if ((rs == St::None || rs == St::Done) && p == S::New && b == S::New && same) {
        k.action = SetupAction::Normal;
    } else if ((rs == St::None || rs == St::Done) && p == S::New && b == S::Invalid) {
        k.action = SetupAction::Normal;
        k.repair_backup = true;
    } else if ((rs == St::None || rs == St::Done) && p == S::Invalid && b == S::New) {
        k.action = SetupAction::Normal;
        k.repair_primary = true;
    } else if (rs == St::RestoreStarted && p == S::Old && b == S::Old && same) {
        k.action = SetupAction::Restored;
    } else if (rs == St::RestoreStarted && !(p == S::Old && b == S::Old) && (p != S::Invalid || b != S::Invalid)) {
        k.action = SetupAction::FinishRestore;
    } else {
        hit = false;
    }
    if (!hit) {
        std::string shapes = std::string(shape_name(k.primary)) + "/" + shape_name(k.backup);
        fail(k, failed("state " + shapes + "/" + state_word(rs), kDamaged));
        return k;
    }
    if (k.action != SetupAction::Offer && k.action != SetupAction::OfferAgain)
        return k;
    if (full) {
        uint8_t ext[kSector];
        if (!d.ext_csd(ext)) {
            fail(k, failed("ext_csd unread", "internal storage unreadable"));
            return k;
        }
        if (!reliable_writes(ext)) {
            fail(k, failed("no reliable writes", "storage not supported"));
            return k;
        }
        std::string t = k.rec.valid ? "" : tail_check(d, k);
        if (!t.empty()) {
            fail(k, t);
            return k;
        }
    }
    k.sizes = gpt_sizes(k.primary, n);
    if (k.sizes.empty()) {
        fail(k, "not enough space");
        return k;
    }
    k.pick = 0;
    for (size_t i = 0; i < k.sizes.size(); i++)
        if (k.action == SetupAction::OfferAgain ? k.sizes[i].split.userdata_last == k.rec.split.userdata_last
                                                : k.sizes[i].initial)
            k.pick = (int)i;
    return k;
}

SetupPlan setup_plan(const DiskCheck& k, const std::string& mode, bool restore)
{
    SetupPlan pl;
    bool normal = mode == "normal";
    switch (k.action) {
    case SetupAction::Offer:
    case SetupAction::OfferAgain:
        pl.run = normal ? SetupRun::Player : SetupRun::Setup;
        break;
    case SetupAction::Format:
        pl.run = normal ? SetupRun::Player : SetupRun::Format;
        pl.mark_done = normal;
        break;
    case SetupAction::Normal:
        if (restore)
            pl.run = SetupRun::Restore;
        else if (normal)
            pl.run = SetupRun::Player;
        else if (mode == "format")
            pl.run = SetupRun::Format;
        else if (mode == "choice")
            pl.run = SetupRun::Choice;
        else
            pl.run = SetupRun::Error;
        break;
    case SetupAction::FinishRestore:
    case SetupAction::Restored:
        pl.run = SetupRun::Restore;
        break;
    case SetupAction::Error:
        pl.run = normal && !restore ? SetupRun::Player : SetupRun::Error;
        break;
    }
    return pl;
}

std::string setup_split(BlockDev& d, const DiskCheck& k, const Split& s)
{
    if (k.action != SetupAction::Offer && k.action != SetupAction::OfferAgain)
        return failed("not in setup", kSetupFailed);
    uint64_t n = d.sectors();
    SetupRecord r = k.rec;
    if (!split_originals(k, n, r.orig_primary, r.orig_backup))
        return failed("no original table", kSetupFailed);
    GptCopy op = gpt_parse(r.orig_primary, true, n);
    if (!gpt_split(op, s, n, r.new_primary, r.new_backup))
        return failed("split out of range", kSetupFailed);
    if (!zero_sectors(d, op.parts[kStockParts - 1].first, kZeroHead) || !zero_sectors(d, s.funeos_first, kGptAlign))
        return failed("zero write", kNotWritten);
    r.state = SetupState::SplitStarted;
    r.split = s;
    if (!record_write(d, r, true))
        return failed("record write", kNotWritten);
    if (!write_copy(d, r.new_backup, false))
        return failed("backup write", kNotWritten);
    if (!write_copy(d, r.new_primary, true))
        return failed("primary write", kNotWritten);
    r.state = SetupState::FormatPending;
    if (!record_write(d, r, false))
        return failed("record write", kNotWritten);
    return "";
}

std::string setup_repair(BlockDev& d, DiskCheck& k)
{
    uint64_t n = d.sectors();
    if (k.repair_primary && !write_copy(d, gpt_mirror(k.backup, n), true))
        return failed("primary repair", kNotWritten);
    if (k.repair_backup && !write_copy(d, gpt_mirror(k.primary, n), false))
        return failed("backup repair", kNotWritten);
    if (k.pending) {
        k.rec.state = SetupState::FormatPending;
        if (!record_write(d, k.rec, false))
            return failed("record write", kNotWritten);
    }
    if (k.repair_primary)
        k.primary = gpt_read(d, true);
    if (k.repair_backup)
        k.backup = gpt_read(d, false);
    k.repair_primary = k.repair_backup = k.pending = false;
    return "";
}

std::string setup_done(BlockDev& d, DiskCheck& k)
{
    if (!k.rec.valid || k.rec.state == SetupState::Done)
        return "";
    k.rec.state = SetupState::Done;
    return record_write(d, k.rec, false) ? "" : failed("record write", kNotWritten);
}

std::vector<std::string> mke2fs_args(const FormatIo& io, uint64_t first, uint64_t last)
{
    return {io.mke2fs, "-q", "-F", "-t", "ext4", "-b", "4096", "-E", "lazy_itable_init=0,lazy_journal_init=0", io.dev,
            std::to_string((last - first + 1) * kSector / 4096)};
}

std::string setup_format(BlockDev& d, DiskCheck& k, const FormatIo& io)
{
    const GptCopy& c = shape_of(k.primary) == GptShape::New ? k.primary : k.backup;
    if (shape_of(c) != GptShape::New)
        return failed("no funeos entry", kDamaged);
    const GptPart& f = c.parts[kStockParts];
    int rc = io.run(mke2fs_args(io, f.first, f.last));
    if (rc != 0)
        return failed("mke2fs exit " + std::to_string(rc), "formatting failed");
    if (!io.mount(io.dev, io.mnt))
        return failed("mount", "formatting failed");
    std::string why, dir = io.mnt + "/funeos/setup";
    if (k.rec.payload) {
        Sectors p = k.lba0, rec((size_t)kRecordSectors * kSector);
        p.insert(p.end(), k.rec.orig_primary.begin(), k.rec.orig_primary.end());
        if (!mkdirs(dir_of(dir)) || !mkdirs(dir, dir_mode(board::kDataMode)) ||
            !write_atomic(dir + "/" + kSetupFiles[0], p.data(), p.size(), "", board::kDataMode) ||
            !write_atomic(dir + "/" + kSetupFiles[1], k.rec.orig_backup.data(), k.rec.orig_backup.size(), "",
                          board::kDataMode) ||
            !d.read(record_lba(d.sectors()), rec.data(), (uint32_t)kRecordSectors) ||
            !write_atomic(dir + "/" + kSetupFiles[2], rec.data(), rec.size(), "", board::kDataMode) || !fsync_dir(dir))
            why = failed("setup copies", "formatting failed");
    }
    std::string mark = guid_text(f.guid) + "\n";
    if (why.empty() && (!write_atomic(io.mnt + "/" + kDataMarker, mark.data(), mark.size()) || !fsync_dir(io.mnt)))
        why = failed("marker", "formatting failed");
    if (!io.umount(io.mnt) && why.empty())
        why = failed("umount", "formatting failed");
    if (!why.empty())
        return why;
    return setup_done(d, k);
}

std::string setup_restore(BlockDev& d, const DiskCheck& k, const RestoreIo& io)
{
    uint64_t n = d.sectors();
    if (k.action != SetupAction::Normal && k.action != SetupAction::FinishRestore &&
        k.action != SetupAction::Restored)
        return failed("not restorable", "restore failed");
    SetupRecord r = k.rec;
    if (k.action != SetupAction::Restored) {
        Sectors op, ob;
        if (!originals(k, io.setup_dir, n, op, ob))
            return failed("no original table", "original storage layout not found");
        GptCopy o = gpt_parse(op, true, n);
        if (io.start_screen)
            io.start_screen();
        if (!zero_sectors(d, o.parts[kStockParts - 1].first, kZeroHead))
            return failed("zero write", kNotWritten);
        if (r.state != SetupState::RestoreStarted) {
            const GptCopy& c = shape_of(k.primary) == GptShape::New ? k.primary : k.backup;
            bool payload = !r.payload;
            if (payload) {
                r.orig_primary = op;
                r.orig_backup = ob;
                r.new_primary = c.primary ? c.raw : gpt_mirror(c, n);
                r.new_backup = c.primary ? gpt_mirror(c, n) : c.raw;
                r.split = gpt_split_of(c);
            }
            r.state = SetupState::RestoreStarted;
            if (!record_write(d, r, payload))
                return failed("record write", kNotWritten);
        }
        if (!write_copy(d, ob, false))
            return failed("backup write", kNotWritten);
        if (!write_copy(d, op, true))
            return failed("primary write", kNotWritten);
    }
    if (!io.stock_slot || !io.stock_slot())
        return "could not switch to android";
    r.state = SetupState::Restored;
    if (!record_write(d, r, false))
        return failed("record write", kNotWritten);
    if (io.fastboot && !io.fastboot())
        fprintf(stderr, "funeos: setup way back: bootonce-bootloader not written\n");
    return "";
}

std::string size_word(const SizeChoice& c)
{
    uint64_t tenths = (c.split.funeos_last - c.split.funeos_first + 1) * 10 / kGiB;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " gb";
}

std::string size_item(const SizeChoice& c) { return size_word(c) + " (android " + std::to_string(c.android / kGiB) + " gb)"; }

std::string guid_text(const uint8_t* g)
{
    char s[40];
    snprintf(s, sizeof s, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", g[3], g[2], g[1], g[0],
             g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    return s;
}

std::string disk_guid(const DiskCheck& k)
{
    const GptCopy* c = k.primary.valid ? &k.primary : k.backup.valid ? &k.backup : nullptr;
    return c ? guid_text(c->header() + 56) : "";
}

bool fresh_guid(uint8_t* g)
{
    if (getrandom(g, 16, 0) != 16)
        return false;
    g[7] = (uint8_t)((g[7] & 0x0f) | 0x40);
    g[8] = (uint8_t)((g[8] & 0x3f) | 0x80);
    return true;
}

FormatIo format_io(const std::string& dev, const std::string& mnt)
{
    FormatIo io;
    io.dev = dev;
    io.mnt = mnt;
    io.run = [](const std::vector<std::string>& a) {
        std::vector<char*> v;
        for (const std::string& s : a)
            v.push_back(const_cast<char*>(s.c_str()));
        v.push_back(nullptr);
        pid_t p = fork();
        if (p == 0) {
            sigset_t none;
            sigemptyset(&none);
            sigprocmask(SIG_SETMASK, &none, nullptr);
            execv(v[0], v.data());
            _exit(127);
        }
        if (p < 0)
            return -1;
        int st = 0;
        while (waitpid(p, &st, 0) < 0)
            if (errno != EINTR)
                return -1;
        return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    };
    io.mount = [](const std::string& dev, const std::string& at) {
        return mkdirs(at) && ::mount(dev.c_str(), at.c_str(), "ext4", MS_NOATIME | MS_NODEV | MS_NOSUID, nullptr) == 0;
    };
    io.umount = [](const std::string& at) { return ::umount(at.c_str()) == 0; };
    return io;
}

std::vector<std::pair<std::string, std::vector<uint8_t>>> setup_files(const std::string& dir)
{
    std::vector<std::pair<std::string, std::vector<uint8_t>>> out;
    for (const char* name : kSetupFiles) {
        std::vector<uint8_t> b;
        if (!read_file(dir + "/" + name, b, (size_t)kRecordSectors * kSector) || b.empty())
            return {};
        out.emplace_back(name, std::move(b));
    }
    return out;
}

bool stock_slot_active(const std::string& misc, const std::string& ab_conf, const std::string& cmdline,
                       const MiscIo& io)
{
    AbConfig cfg;
    return !misc.empty() && ab_config(ab_conf, cmdline, cfg) && cfg.other == SlotRole::Stock &&
           ab_write(misc, 1 - cfg.own, AbEdit::Reset, io) == AbError::Ok;
}

bool restore_to_fastboot(bool restore, const std::string& end, const std::string& boot_id, int64_t now)
{
    std::string t = trim(end), id = trim(boot_id);
    size_t a = t.find(' '), b = a == std::string::npos ? a : t.find(' ', a + 1);
    if (!restore || id.empty() || b == std::string::npos || t.compare(0, a, "fastboot") != 0 ||
        t.substr(a + 1, b - a - 1) != id)
        return false;
    std::string at = t.substr(b + 1);
    if (at.empty() || at.size() > 18 || at.find_first_not_of("0123456789") != std::string::npos)
        return false;
    int64_t age = now - (int64_t)strtoll(at.c_str(), nullptr, 10);
    return age >= 0 && age < 1800;
}

std::string stop_copy(const std::string& pid_file, int term_ms, int kill_ms)
{
    pid_t p = (pid_t)atoi(trim(read_text(pid_file)).c_str());
    std::string proc = "/proc/" + std::to_string(p);
    auto copy = [&proc, p] {
        std::string cmd = p > 1 ? read_text(proc + "/cmdline") : "";
        std::replace(cmd.begin(), cmd.end(), '\0', ' ');
        return cmd.find("stock-copy") != std::string::npos;
    };
    auto gone = [&proc] {
        std::string st = read_text(proc + "/stat");
        size_t r = st.rfind(')');
        return r == std::string::npos || r + 2 >= st.size() || st[r + 2] == 'Z' || st[r + 2] == 'X';
    };
    for (int sig : {SIGTERM, SIGKILL}) {
        if (!copy())
            return "";
        kill(p, sig);
        for (int waited = 0; waited < (sig == SIGTERM ? term_ms : kill_ms); waited += 50) {
            if (gone())
                return "";
            usleep(50000);
        }
    }
    return gone() ? "" : failed("stock copy running", "try again in a minute");
}

}
