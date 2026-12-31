#include "upttext.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "../board/board.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105upt.h"

namespace fd {

std::string upt_arm_text(const std::string& why)
{
    if constexpr (board::kUpdateKind == board::UpdateKind::RkRec) {
        if (why.rfind("logo entry ", 0) == 0)
            return "install it from a computer";
    }
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (why.rfind("heads: ", 0) == 0) {
            bool unknown = why.find(" has no boot row") != std::string::npos;
            return unknown || why == "heads: the unit's parts match no funeos row"
                       ? "installed firmware unknown, use a computer"
                       : upt_file_words() + " failed the check";
        }
    }
    std::string f = upt_file_words();
    if (why.find(" boot tries left, want ") != std::string::npos)
        return "too few boot tries are left";
    if (why == "unsigned, statement key")
        return f + " is signed with an unknown key";
    if (why == "unsigned, statement board")
        return f + " is not for this model";
    if (why == "unsigned, statement size")
        return f + " failed the check";
    if (why.rfind("unsigned", 0) == 0)
        return f + " is not signed";
    if (why == "older")
        return f + " is older";
    if (why.rfind("model:", 0) == 0)
        return "model unknown, use a computer";
    if (why.rfind("layout: the loader ", 0) == 0 || why.rfind("layout: start bits ", 0) == 0 ||
        why.rfind("layout: sony's recovery ", 0) == 0)
        return "install it from a computer";
    if (why.rfind("layout: ", 0) == 0)
        return "installed firmware unknown, use a computer";
    if (why.rfind("loader not read", 0) == 0)
        return "installed firmware unreadable";
    if (why == "no file" || why.rfind("file not in ", 0) == 0)
        return f + " not found";
    if (why.rfind("container: ", 0) == 0 || why.rfind("statement seq ", 0) == 0 || why == "another version" ||
        why.find(" above its partition") != std::string::npos)
        return f + " failed the check";
    if (why == "no room")
        return "not enough room on the dap";
    if (why == "the player update was not removed")
        return "player update not removed";
    if (why.rfind("tee entry ", 0) == 0 || why == "no writer")
        return "install it from a computer";
    return "it did not start";
}

std::string upt_result_text(const std::string& word)
{
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (word == "held")
            return board::kUpdateKind == board::UpdateKind::RkRec ? "it did not finish, install it from recovery"
                                                                  : "it did not finish, use a computer";
        if (word == "heads")
            return "installed firmware unknown, use a computer";
        if (word == "model")
            return "model unknown, use a computer";
        if (word == "tee")
            return "install it from a computer";
    }
    static const std::pair<const char*, const char*> words[] = {
        {"interrupted", "stopped before it began"},
        {"battery", "battery low, plug it in and try again"},
        {"nofile", " not found"},
        {"badsig", " is not signed"},
        {"seq", " is older"},
        {"size", " failed the check"},
        {"stale", "fune was installed again"},
        {"tries", "it failed 3 times"},
        {"write", "could not write the update"},
        {"arm", "it did not start"},
    };
    if (word.empty() || word == "ok")
        return "";
    if (word.rfind("arm ", 0) == 0)
        return upt_arm_text(word.substr(4));
    for (const auto& w : words)
        if (word == w.first)
            return w.second[0] == ' ' ? upt_file_words() + w.second : w.second;
    return word;
}

std::string init_result_text(const std::string& word)
{
    if (word == "file" || word == "statement" || word == "record")
        return upt_file_words() + " failed the check";
    if (word == "slot" || word == "node" || word == "unpack")
        return upt_result_text("write");
    if (word == "part")
        return "the update could not be written, try again";
    if (word == "space")
        return "not enough room on the player";
    if (word == "busy")
        return "try again in a minute";
    if (word == "tries")
        return "the update did not finish";
    return upt_result_text(word);
}

bool upt_read(int fd, uint8_t* p, size_t n, uint64_t at)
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

namespace {

const UptBoard& upt_form(const uint8_t* raw)
{
    return kUptJoint && memcmp(raw, kUptJoint->magic, kUptMagic) == 0 ? *kUptJoint : kUptBoard;
}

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

UptError upt_head(const uint8_t* raw, uint64_t file_size, UptHeader& out)
{
    UptError r = upt_whole(raw, file_size, out);
    if (r == UptError::Ok)
        upt_pick_own(raw, out);
    return r;
}

UptError upt_open(int fd, uint64_t file_size, UptHeader& out)
{
    uint8_t raw[kUptHead];
    if (file_size < kUptHead)
        return UptError::Size;
    if (!upt_read(fd, raw, sizeof raw, 0))
        return UptError::Io;
    UptError r = upt_head(raw, file_size, out);
    if (r == UptError::Ok &&
        !upt_inside(out, raw, [fd](uint8_t* p, size_t n, uint64_t at) { return upt_read(fd, p, n, at); }))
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
                               : sig::fw_statement(path, s);
}

}
