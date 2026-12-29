#include "imgchanges.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../lib/uptdata.h"
#include "../sig/sig.h"
#include "a105upt.h"
#include "ext4.h"

namespace fd {

namespace {

constexpr char kNoLines[] = "no change lines";

bool file_read(int fd, uint64_t off, uint8_t* p, size_t n)
{
    for (size_t at = 0; at < n;) {
        ssize_t r = pread(fd, p + at, n - at, (off_t)(off + at));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        at += (size_t)r;
    }
    return true;
}

bool part_read(void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    out.resize((size_t)n);
    return ((UptData*)arg)->get(off, out.data(), out.size());
}

std::string changes_in(int fd, const UptStamp& want, std::string& why)
{
    struct stat st;
    uint8_t raw[kUptHead];
    std::string inside;
    UptHeader head;
    if (fstat(fd, &st) != 0 ||
        !(UptStamp{(int64_t)st.st_size, (int64_t)st.st_mtime, (uint64_t)st.st_ino} == want)) {
        why = "changed since its check";
        return "";
    }
    if (pread(fd, raw, sizeof raw, 0) != (ssize_t)sizeof raw ||
        upt_head(raw, sig::fw_body(fd, (uint64_t)st.st_size, inside), head) != UptError::Ok) {
        why = "header not read";
        return "";
    }
    for (const UptEntry& e : head.e) {
        if (e.name != "android")
            continue;
        UptData data;
        if (!data.open(e, [fd](uint64_t off, uint8_t* p, size_t n) { return file_read(fd, off, p, n); })) {
            why = "not read";
            return "";
        }
        Ext4 x{part_read, &data, e.full};
        uint32_t ino = 2;
        std::vector<uint8_t> node;
        std::string text;
        bool ok = ext_open(x, false);
        if (ok && x.incompat & 0x4) {
            why = "its journal is not empty";
            return "";
        }
        for (const char* n : {"etc", "funeos", "changes"}) {
            ok = ok && ext_find(x, ino, n, ino);
            if (ok && !ino) {
                why = kNoLines;
                return "";
            }
        }
        if (!ok || !ext_inode(x, ino, node) || !ext_kind(x, node, 0x8000, "no regular file") ||
            !ext_file(x, node, sig::kPlNotesMax, text)) {
            why = x.why ? x.why : "not read";
            return "";
        }
        why = sig::changes_problem(text.data(), text.size(), "");
        return why.empty() ? text : "";
    }
    why = "no android part";
    return "";
}

}

std::string image_changes(const std::string& path, const UptStamp& want, bool& unread)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    std::string why = "not opened", text;
    if (fd >= 0) {
        text = changes_in(fd, want, why);
        ::close(fd);
    }
    unread = !why.empty() && why != kNoLines;
    if (!why.empty())
        fprintf(stderr, "funeos: change lines of %s: %s\n", path.c_str(), why.c_str());
    return text;
}

}
