#include "a105upt.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105update.h"

namespace fd {

namespace {

constexpr size_t kChunk = 1u << 20;
constexpr size_t kBeatSync = 8u << 20;
constexpr bool kRk = board::kUpdateKind == board::UpdateKind::RkRec;

bool read_all(int fd, uint8_t* p, size_t n, uint64_t at)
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

}

const char* upt_error_name(UptError e)
{
    switch (e) {
    case UptError::Ok:
        return "ok";
    case UptError::Io:
        return "io error";
    case UptError::Magic:
        return "bad magic";
    case UptError::Version:
        return "unknown version";
    case UptError::Crc:
        return "bad header crc";
    case UptError::Layout:
        return "bad entry layout";
    case UptError::Size:
        return "bad size";
    case UptError::Hash:
        return "entry hash differs";
    case UptError::Seq:
        return "statement seq differs from the container seq";
    case UptError::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

namespace {

const UptBoard& upt_form(const uint8_t* raw)
{
    return kUptJoint && memcmp(raw, kUptJoint->magic, kUptMagic) == 0 ? *kUptJoint : kUptBoard;
}

void upt_pick_own(const uint8_t* raw, UptHeader& h)
{
    const UptBoard& form = upt_form(raw);
    if (&form != &kUptBoard)
        upt_take(form, kUptBoard, h);
}

UptError upt_whole(const uint8_t* raw, uint64_t file_size, UptHeader& out)
{
    size_t at = 0;
    switch (upt_parse(raw, file_size, upt_form(raw), crc32(raw, kUptCrcAt), out, at)) {
    case UptFault::Ok:
        return UptError::Ok;
    case UptFault::Magic:
        return UptError::Magic;
    case UptFault::Version:
        return UptError::Version;
    case UptFault::Crc:
        return UptError::Crc;
    case UptFault::Total:
    case UptFault::Size:
    case UptFault::End:
        return UptError::Size;
    case UptFault::Count:
    case UptFault::Release:
    case UptFault::Changes:
    case UptFault::Name:
    case UptFault::Offset:
        break;
    }
    return UptError::Layout;
}

}

UptError upt_head(const uint8_t* raw, uint64_t file_size, UptHeader& out)
{
    UptError r = upt_whole(raw, file_size, out);
    if (r == UptError::Ok)
        upt_pick_own(raw, out);
    return r;
}

UptError upt_scan(int fd, uint64_t file_size, UptHeader& out, uint8_t* sha, const std::atomic<bool>* cancel,
                  const std::function<void()>& tick)
{
    if (file_size < kUptHead)
        return UptError::Size;
    std::vector<uint8_t> buf(kChunk);
    uint8_t raw[kUptHead];
    if (!read_all(fd, raw, kUptHead, 0))
        return UptError::Io;
    UptError r = upt_whole(raw, file_size, out);
    if (r != UptError::Ok)
        return r;
    sig::Sha256 whole;
    std::vector<sig::Sha256> part(out.e.size());
    for (uint64_t at = 0; at < file_size;) {
        if (cancel && cancel->load())
            return UptError::Cancelled;
        if (tick)
            tick();
        size_t n = (size_t)std::min<uint64_t>(kChunk, file_size - at);
        if (!read_all(fd, buf.data(), n, at))
            return UptError::Io;
        whole.add(buf.data(), n);
        for (size_t i = 0; i < part.size(); i++) {
            const UptEntry& e = out.e[i];
            uint64_t a = std::max(at, e.off), b = std::min(at + n, e.off + e.size);
            if (a < b)
                part[i].add(buf.data() + (a - at), (size_t)(b - a));
        }
        at += n;
    }
    whole.end(sha);
    for (size_t i = 0; i < part.size(); i++) {
        uint8_t got[32];
        part[i].end(got);
        if (memcmp(got, out.e[i].sha, sizeof(got)) != 0)
            return UptError::Hash;
    }
    upt_pick_own(raw, out);
    return UptError::Ok;
}

UptError upt_sig(const std::string& sig_path, const std::string& inside, const uint8_t* sha, uint64_t size,
                 uint64_t head_seq, uint32_t floor, UptSig& out)
{
    out = UptSig{};
    std::vector<uint8_t> b(inside.begin(), inside.end());
    ssize_t n = (ssize_t)b.size();
    if (inside.empty()) {
        int sfd = ::open(sig_path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (sfd < 0)
            return UptError::Ok;
        struct stat st;
        b.resize(sig::kFwStatementMax + 1);
        n = fstat(sfd, &st) == 0 && S_ISREG(st.st_mode) ? read(sfd, b.data(), b.size()) : -1;
        close(sfd);
    }
    sig::FwStatement s;
    out.why = n > 0 ? sig::fw_problem(b.data(), (size_t)n, board::kName, size, sha, s) : "statement unreadable";
    if (!out.why.empty())
        return UptError::Ok;
    out.version = s.version;
    out.seq = s.seq;
    if (s.seq != head_seq)
        return UptError::Seq;
    if (sig::check_seq(s, floor) != sig::FwCheck::Ok)
        out.sign = UptSign::Older;
    else if (sig::test_key(sig::Purpose::Firmware, s.id))
        out.sign = UptSign::TestSigned;
    else
        out.sign = UptSign::Signed;
    return UptError::Ok;
}

int upt_pick(const UptHeader& h, const std::function<bool(uint64_t n, uint8_t* sha)>& table, const std::string& model)
{
    for (size_t c : {kUptDtbo, kUptDtbo004}) {
        uint8_t sha[32];
        if (table && table(h.e[c].size, sha) && memcmp(sha, h.e[c].sha, sizeof(sha)) == 0)
            return (int)c;
    }
    static const char* const kModels[] = {"icx1293_000", "icx1293_001", "icx1293_002",
                                          "icx1293_003", "icx1293_004", "icx1293_005"};
    std::string m = trim(model);
    for (const char* k : kModels)
        if (m == k)
            return (int)(m == "icx1293_004" ? kUptDtbo004 : kUptDtbo);
    return -1;
}

namespace {

enum class SlotMatch { Same, Other, Failed, Cancelled };

SlotMatch slot_same(const UptHeader& h, const UpdEnv* given, const std::atomic<bool>* cancel, std::string& why)
{
    if constexpr (board::kUpdateKind != board::UpdateKind::A105Ab) {
        why = "no a/b slots";
        return SlotMatch::Failed;
    } else {
        const UpdEnv& env = given ? *given : upd_env();
        if (slot_of(env.cmdline) < 0) {
            why = "slot suffix not read";
            return SlotMatch::Failed;
        }
        AbConfig cfg;
        int fs = ab_config(env.ab_conf, env.cmdline, cfg) ? funeos_slot(cfg) : -1;
        if (fs < 0) {
            why = "ab.conf not read";
            return SlotMatch::Failed;
        }
        if (fs != cfg.own)
            return SlotMatch::Other;
        for (size_t i : {kRecEntries - 1, (size_t)1, (size_t)2, (size_t)0}) {
            std::string dev = slot_part(env, board::kRecNames[i], fs);
            uint64_t room = dev.empty() ? 0 : part_bytes(env, dev);
            bool hit = false, read = room > 0;
            for (size_t c = upt_entry(i, kUptDtbo); read && !hit && c <= upt_entry(i, kUptDtbo004); c++) {
                uint8_t sha[32];
                if (h.e[c].size > room)
                    continue;
                read = part_sha(dev, h.e[c].size, sha, {}, env.io, cancel);
                hit = read && memcmp(sha, h.e[c].sha, sizeof(sha)) == 0;
            }
            if (cancel && cancel->load())
                return SlotMatch::Cancelled;
            if (!read) {
                why = std::string(board::kRecNames[i]) + slot_suffix(fs) + " not read";
                return SlotMatch::Failed;
            }
            if (!hit)
                return SlotMatch::Other;
        }
        return SlotMatch::Same;
    }
}

}

UptCheck a105_check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                        uint32_t floor, const UpdEnv* env)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return UptCheck::Missing;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return UptCheck::Bad;
    }
    if (stamp)
        *stamp = {(int64_t)st.st_size, (int64_t)st.st_mtime, (uint64_t)st.st_ino};
    UptHeader head;
    uint8_t sha[32];
    std::string inside;
    uint64_t body = sig::fw_body(fd, (uint64_t)st.st_size, inside);
    UptError r = upt_scan(fd, body, head, sha, cancel);
    close(fd);
    if (r != UptError::Ok)
        return r == UptError::Cancelled ? UptCheck::Cancelled : UptCheck::Bad;
    if (!info)
        return UptCheck::Ok;
    if constexpr (board::card_stage(board::kUpdateKind)) {
        struct stat ds;
        if (lstat((env ? env->data_dir : std::string(kUpdDataDir)).c_str(), &ds) == 0 &&
            (!S_ISDIR(ds.st_mode) || !stage_dir_ok(ds))) {
            info->why = "could not save the update, use a computer";
            return UptCheck::Bad;
        }
    }
    info->version.clear();
    UptSig s;
    UptError e = upt_sig(path + ".sig", inside, sha, body, head.seq, floor, s);
    std::string why;
    SlotMatch m = SlotMatch::Other;
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (e != UptError::Ok) {
            fprintf(stderr, "funeos: update check, %s\n", upt_error_name(e));
            return UptCheck::Bad;
        }
        uint64_t seq = 0;
        if (s.sign == UptSign::Signed || s.sign == UptSign::TestSigned) {
            const UpdEnv& ue = env ? *env : upd_env();
            if constexpr (kRk)
                why = ue.recovery ? rk_layout(ue) : rk_running(ue, path, head, cancel);
            else
                why = nwa_running(ue, path, head, seq, cancel);
            if (!why.empty())
                why = "heads: " + why;
            else if constexpr (!kRk)
                why = nwa_fit(ue, path, head);
            m = cancel && cancel->load()  ? SlotMatch::Cancelled
                : !why.empty()            ? SlotMatch::Failed
                : !kRk && seq == head.seq ? SlotMatch::Same
                                          : SlotMatch::Other;
        } else if (s.sign == UptSign::Older && upt_computer_only(s.seq)) {
            fprintf(stderr, "funeos: update check, image seq %llu has no install on the player\n",
                    (unsigned long long)s.seq);
            info->why = s.version + " can only be installed from a computer";
            return UptCheck::Bad;
        } else if (s.sign == UptSign::Older) {
            const UpdEnv& ue = env ? *env : upd_env();
            if constexpr (kRk)
                why = rk_layout(ue);
            else
                why = nwa_fit(ue, path, head);
            m = why.empty() ? SlotMatch::Other : SlotMatch::Failed;
        }
    } else {
        m = slot_same(head, env, cancel, why);
    }
    if (m == SlotMatch::Cancelled)
        return UptCheck::Cancelled;
    if (m == SlotMatch::Failed) {
        fprintf(stderr, "funeos: update check, %s\n", why.c_str());
        info->why = board::card_stage(board::kUpdateKind) ? upt_arm_text(why) : "installed firmware unreadable";
        return UptCheck::Bad;
    }
    info->running = m == SlotMatch::Same;
    if (e != UptError::Ok && !info->running)
        return UptCheck::Bad;
    info->sign = s.sign;
    info->version = s.version;
    info->seq = s.seq;
    info->why = e == UptError::Ok ? s.why : upt_error_name(e);
    info->changes = head.changes;
    return UptCheck::Ok;
}

int dir_space(const std::string& dir, uint64_t& avail, uint64_t& total)
{
    struct statvfs v;
    if (statvfs(dir.c_str(), &v) != 0)
        return errno;
    avail = (uint64_t)v.f_bavail * v.f_frsize;
    total = (uint64_t)v.f_blocks * v.f_frsize;
    return 0;
}

bool upt_computer_only(uint64_t seq)
{
    if constexpr (board::kImageInstallSeq > 0)
        return seq < board::kImageInstallSeq;
    return false;
}

std::string upt_confirm(const UptInfo& info) { return info.sign == UptSign::Unsigned ? "unsigned" : ""; }

namespace {

uint64_t file_size(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
}

std::atomic<uint32_t> work_all{0}, work_done{0};

bool landed(int out, uint64_t at, uint64_t n)
{
    return n == 0 ||
           sync_file_range(out, (off_t)at, (off_t)n,
                           SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER) == 0 ||
           errno == ENOSYS;
}

bool copy_part(const std::string& from, const std::string& to, const UptKeepIo& io, uint64_t left = UINT64_MAX)
{
    int in = ::open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        return false;
    std::string part = to + ".part";
    int out = ::unlink(part.c_str()) == 0 || errno == ENOENT
                  ? ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, board::kDataMode)
                  : -1;
    bool ok = out >= 0;
    std::vector<uint8_t> buf(kChunk);
    size_t unsynced = 0;
    uint64_t at = 0, last = 0;
    while (ok) {
        if (io.cancel && io.cancel->load()) {
            ok = false;
            break;
        }
        ssize_t n = read(in, buf.data(), (size_t)std::min<uint64_t>(buf.size(), left));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        left -= (uint64_t)n;
        ok = write(out, buf.data(), (size_t)n) == n;
        if constexpr (kUptCounts) {
            ok = ok && landed(out, at - last, last) &&
                 (sync_file_range(out, (off_t)at, (off_t)n, SYNC_FILE_RANGE_WRITE) == 0 || errno == ENOSYS);
            if (last)
                upt_worked(kUptCopyCost);
            at += (uint64_t)n;
            last = (uint64_t)n;
        }
        if (!io.beat)
            continue;
        unsynced += (size_t)n;
        if (ok && unsynced >= kBeatSync) {
            ok = io.sync(out) == 0;
            unsynced = 0;
        }
        io.beat();
    }
    close(in);
    ok = ok && landed(out, at - last, last) && io.sync(out) == 0;
    if (last)
        upt_worked(kUptCopyCost);
    if (io.beat)
        io.beat();
    if (out >= 0)
        close(out);
    ok = ok && io.rename(part.c_str(), to.c_str()) == 0;
    if (!ok)
        unlink(part.c_str());
    return ok;
}

}

int upt_kept()
{
    uint32_t all = work_all.load(), done = work_done.load();
    return all == 0 ? -1 : (int)std::min<uint64_t>((uint64_t)done * 100 / all, 99);
}

void upt_work(uint32_t mb)
{
    work_all = 0;
    work_done = 0;
    work_all = mb;
}

void upt_worked(uint32_t mb)
{
    if (work_all.load() > 0)
        work_done += mb;
}

std::string upt_keep(const std::string& path, const std::string& dir, const UptKeepIo& io)
{
    constexpr bool kStage = board::card_stage(board::kUpdateKind);
    std::string to = dir + "/" + (kStage ? std::string(board::kUpdateFile) : base_of(path));
    if constexpr (kStage) {
        struct stat ds;
        if (!mkdirs(dir, 0700))
            return "no update dir";
        if (lstat(dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode) || !stage_dir_ok(ds))
            return "update dir not private";
    } else if (!mkdirs(dir, dir_mode(board::kDataMode))) {
        return "no update dir";
    }
    std::string inside;
    uint64_t body = file_size(path);
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        body = sig::fw_body(fd, body, inside);
        close(fd);
    }
    uint64_t need = body + (inside.empty() ? file_size(path + ".sig") : inside.size());
    if (need == 0)
        return "no file";
    if (kStage && to != path) {
        unlink(to.c_str());
        unlink((to + ".sig").c_str());
    }
    for (const char* left : {".part", ".sig.part"})
        unlink((to + left).c_str());
    uint64_t avail = 0, total = 0;
    if (int e = io.space(dir, avail, total))
        return std::string("statvfs: ") + strerror(e);
    uint64_t have = avail + file_size(to) + file_size(to + ".sig");
    if (need + (kStage ? 0 : std::max<uint64_t>(64ull << 20, total / 20)) > have)
        return "no room";
    if (!copy_part(path, to, io, body) ||
        !(inside.empty() ? copy_part(path + ".sig", to + ".sig", io)
                         : write_atomic(to + ".sig", inside.data(), inside.size(), to + ".sig.part", board::kDataMode)))
        return io.cancel && io.cancel->load() ? "cancelled" : "copy failed";
    int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = d >= 0 && io.sync(d) == 0;
    if (d >= 0)
        close(d);
    return ok ? "" : "copy failed";
}

std::string upt_keep_text(const std::string& why)
{
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (why == "update dir not private")
            return "could not save the update, use a computer";
    }
    return why == "no room" ? "not enough room on the player"
                            : (kUptJoint ? "could not copy the " : "could not copy ") + upt_file_words() + " to the player";
}

std::string upt_confirm_text(const UptInfo& info)
{
    if (board::card_stage(board::kUpdateKind) && info.why == "no statement")
        return std::string(board::kUpdateFile) + ".sig not found";
    if (info.why == "statement key")
        return upt_file_words() + " is signed with an unknown key";
    if (info.why == upt_error_name(UptError::Seq))
        return upt_file_words() + " failed the check";
    return upt_result_text("badsig");
}

std::string upt_same_title(const UptInfo& info)
{
    return upt_confirm(info).empty() ? "no update" : kSameRunning;
}

std::string upt_same_text(const UptInfo& info)
{
    return upt_confirm(info).empty() ? kSameRunning : upt_confirm_text(info);
}

bool upt_drop_on_ok(const std::string& word, const std::string& dir)
{
    if (word != "ok")
        return true;
    std::string kept = dir + "/" + board::kUpdateFile;
    bool gone = unlink(kept.c_str()) == 0 || errno == ENOENT;
    return (unlink((kept + ".sig").c_str()) == 0 || errno == ENOENT) && gone;
}

std::string upt_result_title(const std::string& word)
{
    return word.rfind("arm model:", 0) == 0 ? "update refused" : "update failed";
}

}
