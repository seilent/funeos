#include "a105upt.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/util.h"
#include "../sig/sig.h"

namespace fd {

namespace {

constexpr char kMagic[8] = {'F', 'N', 'A', '1', '0', '5', 'U', '1'};
constexpr size_t kEntriesAt = 24, kReleaseAt = kEntriesAt + kUptEntries * kUptEntrySize, kCrcAt = kUptHead - 4;
constexpr size_t kChunk = 1u << 20;

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

bool padded(const uint8_t* p, size_t n, std::string& out)
{
    size_t len = strnlen((const char*)p, n);
    for (size_t i = len; i < n; i++)
        if (p[i])
            return false;
    out.assign((const char*)p, len);
    for (char c : out)
        if (c < 0x21 || c > 0x7e)
            return false;
    return true;
}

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

UptError upt_head(const uint8_t* raw, uint64_t file_size, UptHead& out)
{
    out = UptHead{};
    if (memcmp(raw, kMagic, sizeof(kMagic)) != 0)
        return UptError::Magic;
    out.version = le32(raw + 8);
    if (out.version != kUptVersion)
        return UptError::Version;
    if (le32(raw + kCrcAt) != crc32(raw, kCrcAt))
        return UptError::Crc;
    if (le32(raw + 12) != kUptEntries)
        return UptError::Layout;
    out.seq = le64(raw + 16);
    if (!padded(raw + kReleaseAt, kUptRelease, out.release) || out.release.empty())
        return UptError::Layout;
    for (size_t i = kReleaseAt + kUptRelease; i < kCrcAt; i++)
        if (raw[i])
            return UptError::Layout;
    if (file_size > kUptTotalMax)
        return UptError::Size;
    uint64_t end = kUptHead;
    for (size_t i = 0; i < kUptEntries; i++) {
        const uint8_t* p = raw + kEntriesAt + i * kUptEntrySize;
        UptEntry& e = out.e[i];
        if (!padded(p, kUptName, e.name) || e.name != kUptNames[i])
            return UptError::Layout;
        e.off = le64(p + 16);
        e.size = le64(p + 24);
        memcpy(e.sha, p + 32, sizeof(e.sha));
        if (e.off != end)
            return UptError::Layout;
        if (e.size == 0 || e.size > kUptCaps[i] || e.size > kUptTotalMax)
            return UptError::Size;
        end = (e.off + e.size + kUptHead - 1) / kUptHead * kUptHead;
    }
    return end == file_size ? UptError::Ok : UptError::Size;
}

UptError upt_scan(int fd, uint64_t file_size, UptHead& out, uint8_t* sha, const std::atomic<bool>* cancel,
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
    sig::Sha256 whole;
    sig::Sha256 part[kUptEntries];
    for (uint64_t at = 0; at < file_size;) {
        if (cancel && cancel->load())
            return UptError::Cancelled;
        if (tick)
            tick();
        size_t n = (size_t)std::min<uint64_t>(kChunk, file_size - at);
        if (!read_all(fd, buf.data(), n, at))
            return UptError::Io;
        whole.add(buf.data(), n);
        for (size_t i = 0; i < kUptEntries; i++) {
            const UptEntry& e = out.e[i];
            uint64_t a = std::max(at, e.off), b = std::min(at + n, e.off + e.size);
            if (a < b)
                part[i].add(buf.data() + (a - at), (size_t)(b - a));
        }
        at += n;
    }
    whole.end(sha);
    for (size_t i = 0; i < kUptEntries; i++) {
        uint8_t got[32];
        part[i].end(got);
        if (memcmp(got, out.e[i].sha, sizeof(got)) != 0)
            return UptError::Hash;
    }
    return UptError::Ok;
}

UptError upt_sig(const std::string& sig_path, const uint8_t* sha, uint64_t size, uint64_t head_seq, uint32_t floor,
                 UptSig& out)
{
    out = UptSig{};
    int sfd = ::open(sig_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (sfd < 0)
        return UptError::Ok;
    struct stat st;
    std::vector<uint8_t> b(sig::kFwStatementMax + 1);
    ssize_t n = fstat(sfd, &st) == 0 && S_ISREG(st.st_mode) ? read(sfd, b.data(), b.size()) : -1;
    close(sfd);
    sig::FwStatement s;
    if (n <= 0 || !sig::parse_fw(b.data(), (size_t)n, s)) {
        out.why = "statement unreadable";
        return UptError::Ok;
    }
    sig::FwCheck c = sig::check_fw(s, board::kName, size);
    if (c == sig::FwCheck::Ok)
        c = sig::verify_fw(s);
    if (c != sig::FwCheck::Ok) {
        out.why = std::string("statement ") + sig::fw_reason(c);
        return UptError::Ok;
    }
    if (memcmp(s.sha, sha, sig::kShaLen) != 0) {
        out.why = "statement for other bytes";
        return UptError::Ok;
    }
    out.why.clear();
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

UptCheck a105_check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                        uint32_t floor)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return UptCheck::Missing;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return UptCheck::Bad;
    }
    if (stamp)
        *stamp = {(int64_t)st.st_size, (int64_t)st.st_mtime, (uint64_t)st.st_ino};
    UptHead head;
    uint8_t sha[32];
    UptError r = upt_scan(fd, (uint64_t)st.st_size, head, sha, cancel);
    close(fd);
    if (r != UptError::Ok)
        return r == UptError::Cancelled ? UptCheck::Cancelled : UptCheck::Bad;
    if (!info)
        return UptCheck::Ok;
    info->version.clear();
    UptSig s;
    if (upt_sig(path + ".sig", sha, (uint64_t)st.st_size, head.seq, floor, s) != UptError::Ok)
        return UptCheck::Bad;
    info->sign = s.sign;
    info->version = s.version;
    return UptCheck::Ok;
}

}
