#include "initupt.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"
#include "a105upt.h"
#include "fwid.h"

namespace fd {

namespace {

constexpr size_t kRootfs = 2;
static_assert(std::string_view(kUptBoard.names[kRootfs]) == "rootfs");

bool gone(const std::string& path) { return unlink(path.c_str()) == 0 || errno == ENOENT; }

bool result_line(const std::string& line, std::string& word, uint32_t& seq)
{
    size_t a = line.find(' '), b = line.rfind(' ');
    if (a == std::string::npos)
        return false;
    std::string head = line.substr(0, a), tail = line.substr(b + 1);
    word = a == b ? "ok" : line.substr(a + 1, b - a - 1);
    bool form = head == "ok" ? a == b
                             : head == "fail" && a != b && !word.empty() &&
                                   word.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == std::string::npos;
    if (!form || tail.empty() || tail.size() > 10 || tail.find_first_not_of("0123456789") != std::string::npos ||
        strtoull(tail.c_str(), nullptr, 10) > 0xffffffffull)
        return false;
    seq = (uint32_t)strtoull(tail.c_str(), nullptr, 10);
    return true;
}

}

UptCheck init_check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                        uint32_t floor)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return UptCheck::Missing;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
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
    UptSig s;
    if (upt_sig(path + ".sig", sha, (uint64_t)st.st_size, head.seq, floor, s) != UptError::Ok)
        return UptCheck::Bad;
    info->sign = s.sign;
    info->version = s.version;
    info->why = s.why;
    info->changes = head.changes;
    info->seq = s.seq;
    info->sha = fw_hex(sha, sizeof sha);
    info->running = s.sign != UptSign::Unsigned && s.seq == floor;
    return UptCheck::Ok;
}

std::string init_arm(const std::string& dir, const std::string& path, const UptInfo& info)
{
    struct stat st;
    if ((mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) || lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 077))
        return "no update dir";
    std::string to = dir + "/" + board::kUpdateFile;
    if (path != to) {
        std::string why = upt_keep(path, dir);
        if (!why.empty())
            return why;
    }
    uint8_t raw[kUptHead];
    UptHeader head;
    int fd = ::open(to.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool read = fd >= 0 && fstat(fd, &st) == 0 && pread(fd, raw, sizeof raw, 0) == (ssize_t)sizeof raw &&
                upt_head(raw, (uint64_t)st.st_size, head) == UptError::Ok;
    if (fd >= 0)
        close(fd);
    if (!read)
        return "file not read";
    uint64_t avail = 0, total = 0;
    if (int e = dir_space(dir, avail, total))
        return std::string("statvfs: ") + strerror(e);
    if (avail < head.e[kRootfs].size * kM500UnpackFactor)
        return "no room";
    std::string line = "apply " + std::to_string(info.seq) + " " + info.sha + "\n";
    if (!gone(dir + "/" + kInitTries) || !write_atomic(dir + "/" + kInitApply, line.data(), line.size(), "", 0600))
        return "record not written";
    return "";
}

std::string init_result_text(const std::string& word)
{
    if (word == "file" || word == "statement" || word == "record")
        return std::string(board::kUpdateFile) + " failed the check";
    if (word == "slot" || word == "node" || word == "unpack")
        return upt_result_text("write");
    if (word == "initboot")
        return "the update could not be written, try again";
    if (word == "space")
        return "not enough room on the dap";
    if (word == "busy")
        return "try again in a minute";
    if (word == "tries")
        return "the update did not finish";
    return upt_result_text(word);
}

bool init_result(const std::string& dir, std::string& line, UptInfo& info)
{
    std::string res = dir + "/" + kInitResult, rec = dir + "/" + kInitApply, tries = dir + "/" + kInitTries, word;
    struct stat st;
    if (lstat(res.c_str(), &st) != 0) {
        if (lstat(rec.c_str(), &st) != 0)
            return false;
        if (!gone(rec) || !gone(tries))
            fprintf(stderr, "funeos: %s not cleared after no result, %s\n", dir.c_str(), strerror(errno));
        line = "none, the record was left";
        info.title = "update failed";
        info.other = "the update was not applied";
        return true;
    }
    line = read_mark(res);
    uint32_t seq = 0;
    bool read = result_line(line, word, seq), ok = read && word == "ok", again = read && word == "initboot";
    if ((!again && (!gone(rec) || !gone(tries))) || (ok && !upt_drop_on_ok(word, dir)) || !gone(res))
        fprintf(stderr, "funeos: %s not cleared after the result, %s\n", dir.c_str(), strerror(errno));
    if (!read) {
        fprintf(stderr, "funeos: %s not read, %s\n", res.c_str(), line.empty() ? "empty" : line.c_str());
        return false;
    }
    info.seq = seq;
    info.title = ok ? "firmware updated" : "update failed";
    info.other = ok ? "" : init_result_text(word);
    return true;
}

}
