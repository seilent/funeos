#include "fwid.h"

#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/hex.h"
#include "../sig/sig.h"
#include "isoread.h"

namespace fd {

namespace {

constexpr bool kPlainIso = board::kUpdateKind == board::UpdateKind::Ap80Iso;
constexpr const char* kIdFile = kPlainIso ? "FUNEOS.ID" : "funeos.id";
constexpr const char* kChangesFile = kPlainIso ? "FUNEOS.CHG" : "funeos.changes";

bool open_top(int fd, iso::Dir& top)
{
    iso::Extent root;
    return (kPlainIso ? iso::plain_root(fd, root) : iso::joliet_root(fd, root)) && iso::read_dir(fd, root, !kPlainIso, top);
}

bool printable(const std::string& s)
{
    if (s.empty() || s.size() > sig::kVersionMax)
        return false;
    for (char c : s)
        if ((unsigned char)c < 0x21 || (unsigned char)c > 0x7e)
            return false;
    return true;
}

int changes_of(int fd, const iso::Dir& top, std::string& out)
{
    out.clear();
    if (!top.count(kChangesFile))
        return 0;
    std::string t;
    if (!iso::read_text(fd, top, kChangesFile, t, sig::kPlNotesMax) ||
        !sig::changes_problem(t.data(), t.size(), "").empty())
        return -1;
    out = t;
    return 1;
}

}

bool fw_id_read(const std::string& text, FwId& out)
{
    FwId id;
    int got = 0;
    bool format = false;
    for (const std::string& l : iso::lines(text)) {
        size_t sp = l.find(' ');
        if (sp == std::string::npos)
            continue;
        std::string k = l.substr(0, sp), v = l.substr(sp + 1);
        if (k == "format") {
            format = v == "1";
        } else if (k == "board") {
            id.board = v;
            got |= 1;
        } else if (k == "version") {
            if (!printable(v))
                return false;
            id.version = v;
            got |= 2;
        } else if (k == "seq") {
            if (v.empty() || v.size() > 10 || v.find_first_not_of("0123456789") != std::string::npos ||
                strtoull(v.c_str(), nullptr, 10) > 0xffffffffull)
                return false;
            id.seq = (uint32_t)strtoull(v.c_str(), nullptr, 10);
            got |= 4;
        } else if (k == "build") {
            id.build = fw_hex32(v) ? v : "";
            got |= 8;
        } else if (k == "cardfw" || k == "rescue") {
            if (v != "yes" && v != "no")
                return false;
            (k == "cardfw" ? id.cardfw : id.rescue) = v == "yes";
            got |= k == "cardfw" ? 16 : 32;
        }
    }
    if (!format || got != 63)
        return false;
    out = id;
    return true;
}

bool fw_old(const std::string& key, uint32_t seq, const char* board, const char* old_key)
{
    return key == old_key && no_cardfw_seq(board) > 0 && seq <= no_cardfw_seq(board);
}

bool fw_changes_again(int fd, FwImage& m)
{
    iso::Dir top;
    std::string t;
    bool ok = open_top(fd, top) && changes_of(fd, top, t) >= 0;
    m.changes = ok ? t : "";
    return ok;
}

FwImage fw_identify(const std::string& path, const char* board, uint32_t floor, const char* old_key)
{
    FwImage m;
    m.path = path;
    m.cls = FwClass::Hidden;
    m.hide = FwHide::NoForm;
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0)
        return m;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return m;
    }
    sig::FwStatement s;
    uint64_t body = 0;
    sig::FwForm form;
    sig::FwCheck c = sig::fw_read(fd, (uint64_t)st.st_size, (path + ".sig").c_str(), board, s, body, form);
    FwId id;
    iso::Dir top;
    std::string text, changes;
    m.id = open_top(fd, top) && iso::read_text(fd, top, kIdFile, text) && fw_id_read(text, id);
    int lines = m.id ? changes_of(fd, top, changes) : 0;
    ::close(fd);
    bool stmt = form == sig::FwForm::Trailer || form == sig::FwForm::Sidecar;
    if (c == sig::FwCheck::Board || (m.id && id.board != board)) {
        m.hide = FwHide::Board;
        return m;
    }
    if (m.id) {
        m.version = id.version;
        m.seq = id.seq;
        m.build = id.build;
        m.cardfw = id.cardfw;
        m.rescue = id.rescue;
        m.changes = changes;
        m.lines_bad = lines < 0;
    }
    if (stmt && (c == sig::FwCheck::Ok || c == sig::FwCheck::Key))
        m.key = hex_str(s.id, sig::kIdLen);
    if (stmt && c == sig::FwCheck::Ok) {
        if (m.id && (id.version != s.version || id.seq != s.seq)) {
            m.hide = FwHide::Disagree;
            return m;
        }
        m.version = s.version;
        m.seq = s.seq;
        m.test = sig::test_key(sig::Purpose::Firmware, s.id);
        m.older = sig::check_seq(s, floor) != sig::FwCheck::Ok;
        if (fw_old(m.key, m.seq, board, old_key)) {
            m.hide = FwHide::Old;
            return m;
        }
        m.cls = FwClass::Signed;
    } else if (m.id) {
        m.cls = stmt && c == sig::FwCheck::Key ? FwClass::UnknownKey : FwClass::Unsigned;
    } else {
        return m;
    }
    if (m.id && !m.cardfw && !kPlainIso) {
        m.cls = FwClass::Hidden;
        m.hide = FwHide::NoCardfw;
        return m;
    }
    m.hide = FwHide::None;
    return m;
}

}
