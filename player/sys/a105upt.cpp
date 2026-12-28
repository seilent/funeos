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
constexpr bool kNw = board::kUpdateKind == board::UpdateKind::NwRec;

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

UptError upt_head(const uint8_t* raw, uint64_t file_size, UptHeader& out)
{
    size_t at = 0;
    switch (upt_parse(raw, file_size, kUptBoard, crc32(raw, kUptCrcAt), out, at)) {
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

UptError upt_scan(int fd, uint64_t file_size, UptHeader& out, uint8_t* sha, const std::atomic<bool>* cancel,
                  const std::function<void()>& tick)
{
    if (file_size < kUptHead)
        return UptError::Size;
    std::vector<uint8_t> buf(kChunk);
    if (!read_all(fd, buf.data(), kUptHead, 0))
        return UptError::Io;
    UptError r = upt_head(buf.data(), file_size, out);
    if (r != UptError::Ok)
        return r;
    if (!upt_inside(out, buf.data(), [fd](uint8_t* p, size_t n, uint64_t at) { return read_all(fd, p, n, at); }))
        return UptError::Io;
    sig::Sha256 whole;
    sig::Sha256 part[kUptBoard.entries];
    for (uint64_t at = 0; at < file_size;) {
        if (cancel && cancel->load())
            return UptError::Cancelled;
        if (tick)
            tick();
        size_t n = (size_t)std::min<uint64_t>(kChunk, file_size - at);
        if (!read_all(fd, buf.data(), n, at))
            return UptError::Io;
        if (at == 0) {
            uint8_t again[32];
            sig::sha256(buf.data(), kUptHead, again);
            if (memcmp(again, out.sha, sizeof again) != 0)
                return UptError::Io;
        }
        whole.add(buf.data(), n);
        upt_fill(out, buf.data(), n, at);
        for (size_t i = 0; i < kUptBoard.entries; i++) {
            const UptEntry& e = out.e[i];
            uint64_t a = std::max(at, e.off), b = std::min(at + n, e.off + e.size);
            if (a < b)
                part[i].add(buf.data() + (a - at), (size_t)(b - a));
        }
        at += n;
    }
    whole.end(sha);
    for (size_t i = 0; i < kUptBoard.entries; i++) {
        uint8_t got[32];
        part[i].end(got);
        if (memcmp(got, out.e[i].sha, sizeof(got)) != 0)
            return UptError::Hash;
    }
    return UptError::Ok;
}

UptError upt_open(int fd, uint64_t file_size, UptHeader& out)
{
    uint8_t raw[kUptHead];
    if (file_size < kUptHead)
        return UptError::Size;
    if (!read_all(fd, raw, sizeof raw, 0))
        return UptError::Io;
    UptError r = upt_head(raw, file_size, out);
    if (r == UptError::Ok &&
        !upt_inside(out, raw, [fd](uint8_t* p, size_t n, uint64_t at) { return read_all(fd, p, n, at); }))
        return UptError::Io;
    return r;
}

bool upt_marked(const std::string& path, UptHeader& h)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
              upt_open(fd, (uint64_t)st.st_size, h) == UptError::Ok && h.marked;
    if (fd >= 0)
        close(fd);
    return ok;
}

bool upt_statement(const std::string& path, sig::FwStatement& s)
{
    UptHeader h;
    return upt_marked(path, h) ? sig::parse_fw((const uint8_t*)h.inside.data(), h.inside.size(), s)
                               : sig::fw_sidecar((path + ".sig").c_str(), s);
}

UptError upt_sig(const std::string& sig_path, const UptHeader& head, const uint8_t* sha, uint64_t size, uint32_t floor,
                 UptSig& out)
{
    out = UptSig{};
    sig::FwStatement s;
    if (head.marked) {
        out.why = upt_inside_why(head, board::kName, size, s);
    } else {
        int sfd = ::open(sig_path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (sfd < 0)
            return UptError::Ok;
        struct stat st;
        std::vector<uint8_t> b(sig::kFwStatementMax + 1);
        ssize_t n = fstat(sfd, &st) == 0 && S_ISREG(st.st_mode) ? read(sfd, b.data(), b.size()) : -1;
        close(sfd);
        out.why = n > 0 ? sig::fw_problem(b.data(), (size_t)n, board::kName, size, sha, s) : "statement unreadable";
    }
    if (!out.why.empty())
        return UptError::Ok;
    out.version = s.version;
    out.seq = s.seq;
    if (s.seq != head.seq)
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
    UptError r = upt_scan(fd, (uint64_t)st.st_size, head, sha, cancel);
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
    UptError e = upt_sig(path + ".sig", head, sha, (uint64_t)st.st_size, floor, s);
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
                why = rk_running(ue, path, head, cancel);
            else
                why = nwa_running(ue, path, head, seq, cancel);
            if (!why.empty())
                why = "heads: " + why;
            else if constexpr (!kRk)
                why = nwa_fit(ue, head);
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
                why = nwa_fit(ue, head);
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

std::atomic<int> kept{-1};

void keep_step(uint64_t done, uint64_t all)
{
    if (all > kChunk)
        kept.store(done < all ? (int)(done * 100 / all) : 99);
}

bool copy_part(const std::string& from, const std::string& to, const UptKeepIo& io)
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
    uint64_t done = 0, all = 0;
    if constexpr (kNw) {
        all = file_size(from);
        keep_step(done, all);
    }
    size_t unsynced = 0;
    while (ok) {
        if (io.cancel && io.cancel->load()) {
            ok = false;
            break;
        }
        ssize_t n = read(in, buf.data(), buf.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        ok = write(out, buf.data(), (size_t)n) == n;
        if constexpr (kNw)
            keep_step(done += (uint64_t)n, all);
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
    ok = ok && io.sync(out) == 0;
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

#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
int upt_kept(bool clear)
{
    if (clear)
        kept.store(-1);
    return kept.load();
}
#endif

std::string upt_keep(const std::string& path, const std::string& dir, const UptKeepIo& io)
{
    std::string name = base_of(path), to = dir + "/" + name;
    if constexpr (board::card_stage(board::kUpdateKind)) {
        struct stat ds;
        if (!mkdirs(dir, 0700))
            return "no update dir";
        if (lstat(dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode) || !stage_dir_ok(ds))
            return "update dir not private";
    } else if (!mkdirs(dir, dir_mode(board::kDataMode))) {
        return "no update dir";
    }
    uint64_t need = file_size(path) + file_size(path + ".sig");
    if (need == 0)
        return "no file";
    uint64_t avail = 0, total = 0;
    if (int e = io.space(dir, avail, total))
        return std::string("statvfs: ") + strerror(e);
    uint64_t have = avail + file_size(to) + file_size(to + ".sig");
    if (need + (board::card_stage(board::kUpdateKind) ? 0 : std::max<uint64_t>(64ull << 20, total / 20)) > have)
        return "no room";
    UptHeader head;
    bool alone = upt_marked(path, head) && file_size(path + ".sig") == 0;
    if (!copy_part(path, to, io) || (alone ? unlink((to + ".sig").c_str()) != 0 && errno != ENOENT
                                           : !copy_part(path + ".sig", to + ".sig", io)))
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
    return why == "no room" ? "not enough room on the dap"
                            : "could not copy " + std::string(board::kUpdateFile) + " to the dap";
}

std::string upt_confirm_text(const UptInfo& info)
{
    if (board::card_stage(board::kUpdateKind) && info.why == "no statement")
        return std::string(board::kUpdateFile) + ".sig not found";
    if (info.why == "statement key")
        return std::string(board::kUpdateFile) + " is signed with an unknown key";
    if (info.why == upt_error_name(UptError::Seq))
        return std::string(board::kUpdateFile) + " failed the check";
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

bool upt_arm_final(const std::string& why)
{
    for (const char* p : {"tee entry ", "model: ", "layout: ", "heads: "})
        if (why.rfind(p, 0) == 0)
            return true;
    return false;
}

std::string upt_result_title(const std::string& word)
{
    return word.rfind("arm model:", 0) == 0 ? "update refused" : "update failed";
}

}
