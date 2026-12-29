#include "fwlist.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>

#include "../board/board.h"
#include "../core/ifaces.h"

namespace fd {

namespace {

std::string lower(std::string s)
{
    for (char& c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

bool ends(const std::string& s, const std::string& tail)
{
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

bool real_dir(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool twin_ok(const std::string& b, const std::string& n)
{
    std::string head = b + ".upt.";
    if (n.size() <= head.size() + 4 || n.compare(0, head.size(), head) != 0 || !ends(n, ".bak"))
        return false;
    std::string m = n.substr(head.size(), n.size() - head.size() - 4);
    return !m.empty() && std::all_of(m.begin(), m.end(), fw_name_char);
}

bool digits(const std::string& s, size_t max)
{
    return !s.empty() && s.size() <= max && s.find_first_not_of("0123456789") == std::string::npos;
}

std::vector<std::string> fields(const std::string& s, size_t n, std::string& rest)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (out.size() < n) {
        size_t sp = s.find(' ', at);
        if (sp == std::string::npos)
            return {};
        out.push_back(s.substr(at, sp - at));
        at = sp + 1;
    }
    rest = s.substr(at);
    return out;
}

std::string dev_short(const std::string& v)
{
    size_t g = v.rfind("-g");
    if (g == std::string::npos || g == 0)
        return "";
    std::string h = v.substr(g + 2);
    if (h.size() < 7 || h.size() > 40 || h.find_first_not_of("0123456789abcdef") != std::string::npos)
        return "";
    return v.substr(0, g);
}

std::string bare_title(const std::string& t) { return t.compare(0, 5, "fune ") ? t : t.substr(5); }

bool signed_row(const FwImage& m) { return m.cls == FwClass::Signed && !m.damaged; }

int group(const FwImage& m) { return signed_row(m) || m.known ? 0 : 1; }

void mark_folders(std::vector<FwImage>& rows)
{
    for (FwImage& m : rows) {
        int same = 0;
        for (const FwImage& o : rows)
            same += o.title == m.title;
        if (same < 2)
            continue;
        size_t sl = m.name.rfind('/');
        m.folder = sl == std::string::npos ? "card root" : fw_shown(m.name.substr(0, sl), "", m.name.substr(0, sl));
    }
}

}

bool fw_hex32(const std::string& s)
{
    return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string fw_name(const std::string& claim, const std::string& build, const std::string& md5)
{
    if (fw_name_ok(claim))
        return claim;
    if (fw_hex32(build))
        return build.substr(0, 8);
    if (fw_hex32(md5))
        return md5.substr(0, 8);
    return "";
}

std::string fw_shown(const std::string& claim, const std::string& build, const std::string& file)
{
    std::string n = fw_name(claim, build, "");
    if (!n.empty())
        return n;
    std::string b = file.substr(file.rfind('/') == std::string::npos ? 0 : file.rfind('/') + 1);
    if (ends(lower(b), ".upt"))
        b = b.substr(0, b.size() - 4);
    std::string kept;
    for (char c : b)
        if (fw_name_char(c))
            kept += c;
    return fw_name_ok(kept) ? kept : "unknown";
}

bool fw_record(const std::string& text, const std::string& board, FwRecord& out)
{
    if (text.size() >= 256 || text.empty() || text.back() != '\n' || text.find('\n') != text.size() - 1)
        return false;
    std::string rest;
    std::vector<std::string> f = fields(text.substr(0, text.size() - 1), 4, rest);
    if (f.size() != 4 || rest.find(' ') != std::string::npos)
        return false;
    if ((f[0] != "v1" && f[0] != "r1") || f[0] != board || !fw_hex32(f[1]) || !twin_ok(f[0], f[2]) || !fw_hex32(f[3]) ||
        !fw_hex32(rest))
        return false;
    out = {f[0], f[1], f[2], f[3], rest};
    return true;
}

FwWalk fw_walk(const std::string& card, const char* board, int max_entries, int64_t budget_ms, FwClock now,
               bool images)
{
    FwWalk L;
    int64_t t0 = now();
    std::string own = lower(std::string(board) + ".upt");
    std::vector<std::string> dirs = {card};
    struct stat rs;
    std::string rf = card + "/" + board + ".upt";
    if (images && lstat(rf.c_str(), &rs) == 0 && S_ISREG(rs.st_mode)) {
        FwImage m;
        m.path = L.root = rf;
        m.name = rf.substr(card.size() + 1);
        m.size = (int64_t)rs.st_size;
        m.mtime = (int64_t)rs.st_mtime;
        m.root = true;
        L.found.push_back(m);
    }
    for (size_t di = 0; di < dirs.size() && !L.capped; di++) {
        bool top = di == 0;
        DIR* d = opendir(dirs[di].c_str());
        if (!d)
            continue;
        while (dirent* e = readdir(d)) {
            L.timed = now() - t0 > budget_ms;
            if (++L.entries > max_entries || L.timed) {
                L.capped = true;
                break;
            }
            std::string n = e->d_name;
            if (n.empty() || n[0] == '.' || !fw_plain(n))
                continue;
            std::string full = dirs[di] + "/" + n, ln = lower(n);
            if (top && real_dir(full)) {
                if (ln != "funeos-backup" && ln != "funeos-logs")
                    dirs.push_back(full);
                continue;
            }
            struct stat st;
            bool pkg = ends(ln, ".fnpl");
            if ((!pkg && (!images || !ends(ln, ".upt"))) || ln.find(".part.") != std::string::npos ||
                (top && ln == own) || lstat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
                continue;
            if (top && ln == "update.upt") {
                L.update = true;
                L.update_path = full;
                continue;
            }
            FwImage m;
            m.path = full;
            m.name = full.substr(card.size() + 1);
            m.size = (int64_t)st.st_size;
            m.mtime = (int64_t)st.st_mtime;
            m.package = pkg;
            (pkg ? L.packages : L.found).push_back(m);
        }
        closedir(d);
    }
    return L;
}

void fw_newest(std::vector<FwImage>& found)
{
    std::stable_sort(found.begin(), found.end(), [](const FwImage& a, const FwImage& b) {
        if (a.root != b.root)
            return a.root;
        return a.mtime != b.mtime ? a.mtime > b.mtime : a.path < b.path;
    });
}

std::string fw_list_line(const FwImage& m)
{
    static const char* cls[] = {"signed", "unknownkey", "unsigned", "hidden", "unread"};
    static const char* hide[] = {"none", "old", "nocardfw", "board", "noform", "disagree"};
    auto dash = [](const std::string& s) { return s.empty() ? std::string("-") : s; };
    return std::string(cls[(int)m.cls]) + " " + (m.older ? "1" : "0") + " " + (m.test ? "1" : "0") + " " +
           (m.id ? "1" : "0") + " " + std::to_string(m.seq) + " " + dash(m.key) + " " + dash(m.build) + " " +
           (m.cardfw ? "1" : "0") + " " + (m.rescue ? "1" : "0") + " " + hide[(int)m.hide] + " " + dash(m.version) +
           " " + m.path;
}

bool fw_list_read(const std::string& line, FwImage& m)
{
    std::string rest;
    std::vector<std::string> f = fields(line, 11, rest);
    if (f.size() != 11 || rest.empty() || !fw_plain(rest))
        return false;
    static const char* cls[] = {"signed", "unknownkey", "unsigned", "hidden", "unread"};
    static const char* hide[] = {"none", "old", "nocardfw", "board", "noform", "disagree"};
    int c = -1, h = -1;
    for (int i = 0; i < 5; i++)
        if (f[0] == cls[i])
            c = i;
    for (int i = 0; i < 6; i++)
        if (f[9] == hide[i])
            h = i;
    auto bit = [](const std::string& s) { return s == "0" || s == "1"; };
    if (c < 0 || h < 0 || !bit(f[1]) || !bit(f[2]) || !bit(f[3]) || !bit(f[7]) || !bit(f[8]) || !digits(f[4], 10) ||
        strtoull(f[4].c_str(), nullptr, 10) > 0xffffffffull)
        return false;
    FwImage o;
    o.cls = (FwClass)c;
    o.hide = (FwHide)h;
    o.older = f[1] == "1";
    o.test = f[2] == "1";
    o.id = f[3] == "1";
    o.seq = (uint32_t)strtoull(f[4].c_str(), nullptr, 10);
    o.key = f[5] == "-" ? "" : f[5];
    o.build = f[6] == "-" ? "" : f[6];
    o.cardfw = f[7] == "1";
    o.rescue = f[8] == "1";
    o.version = f[10] == "-" ? "" : f[10];
    o.path = rest;
    o.name = m.name;
    o.size = m.size;
    o.mtime = m.mtime;
    o.root = m.root;
    o.known = m.known;
    o.update = m.update;
    if (!fw_hex32(o.build))
        o.build.clear();
    m = o;
    return true;
}

std::vector<FwImage> fw_order(std::vector<FwImage> imgs, const std::string& running, const FwRecord* k)
{
    std::vector<FwImage> out;
    for (FwImage& m : imgs) {
        if (!m.known && (m.cls == FwClass::Hidden || m.cls == FwClass::Unread))
            continue;
        if (!fw_hex32(m.build))
            m.build.clear();
        m.running = !m.damaged && (m.known ? k && k->build == running
                                           : signed_row(m) && m.id && !m.build.empty() && m.build == running);
        out.push_back(m);
    }
    std::stable_sort(out.begin(), out.end(), [](const FwImage& a, const FwImage& b) {
        if (group(a) != group(b))
            return group(a) < group(b);
        if (a.seq != b.seq)
            return a.seq > b.seq;
        if (group(a) == 0 && a.version != b.version)
            return a.version > b.version;
        return a.path < b.path;
    });
    std::vector<FwImage> rows;
    for (const FwImage& m : out) {
        bool merged = false;
        if (signed_row(m) && m.id && !m.build.empty() && !m.known) {
            if (k && m.build == k->build)
                merged = true;
            for (const FwImage& r : rows)
                merged = merged || (signed_row(r) && r.id && !r.known && r.build == m.build);
        }
        if (!merged)
            rows.push_back(m);
    }
    for (FwImage& m : rows)
        m.title = (fw_name_ok(m.version) ? "fune " : "") + fw_shown(m.version, m.build, m.name);
    for (FwImage& m : rows) {
        std::string s = dev_short(m.title);
        bool clash = s.empty();
        for (const FwImage& o : rows)
            clash = clash || (&o != &m && (o.title == s || dev_short(o.title) == s));
        if (!clash)
            m.title = s;
    }
    mark_folders(rows);
    return rows;
}

const char* fw_word(const FwImage& m)
{
    if (m.cls == FwClass::UnknownKey)
        return "unknownkey";
    if (m.cls != FwClass::Signed || m.damaged)
        return "unsigned";
    return m.older ? "older" : m.test ? "test" : "signed";
}

std::string fw_value(const FwImage& m)
{
    if (m.package && m.word == "pin")
        return "for fune " + m.pin_version;
    std::vector<std::string> v;
    if (m.running && (m.known || signed_row(m) || m.package))
        v.push_back("running");
    if (m.package) {
        v.push_back(m.skipped ? "skipped" : "player update");
        if (m.older)
            v.push_back("older");
    } else if (m.known) {
        v.push_back("safe");
    } else if (signed_row(m)) {
        if (m.older)
            v.push_back("older");
        if (m.test)
            v.push_back("test");
    } else {
        v.push_back("unsigned");
    }
    if (!m.folder.empty())
        v.push_back(m.folder);
    std::string s;
    for (const std::string& w : v)
        s += (s.empty() ? "" : ", ") + w;
    return s;
}

std::string fw_title(const FwImage& m)
{
    if (m.package && m.older && !m.running)
        return "install older " + bare_title(m.title) + "?";
    if (m.package)
        return m.running ? "reinstall player update?" : "install player update?";
    if (m.known && !signed_row(m))
        return "install the safe version?";
    if (m.cls == FwClass::UnknownKey)
        return "install firmware with an unknown key?";
    if (!signed_row(m))
        return "install unsigned firmware?";
    std::string v = bare_title(m.title.empty() ? fw_shown(m.version, m.build, m.name) : m.title);
    if (m.running)
        return "reinstall " + v + "?";
    return (m.older ? "install older " + v : m.test ? "install test " + v : "update " + v) + "?";
}

std::pair<std::string, std::string> fw_body(const FwImage& m, const std::string& k, bool record)
{
    if (m.package && !m.nokeep.empty())
        return {kNoWayBack, m.nokeep};
    if (m.package)
        return {"this restarts the player",
                m.kept.empty() ? "to go back: settings > system > about > built in player"
                               : "to go back: settings > system > about > previous version"};
    std::string v = bare_title(m.title.empty() ? fw_shown(m.version, m.build, m.name) : m.title), kv = bare_title(k);
    bool sg = signed_row(m);
    std::string two = !sg || m.older || m.test || !m.id ? kSettingsBack : !m.rescue ? "to go back: hold volume up at power on" : "";
    if (m.known)
        return {"this restarts the dap to install it", ""};
    if (m.damaged)
        return {"the file does not match its signature", kSettingsBack};
    if (m.running && sg)
        return {kSameRunning, ""};
    if (!record)
        return {kNoRecordBody, two};
    if (!sg)
        return {k.empty() ? std::string("not signed. if it fails, you will need a computer")
                          : "says " + v + ", not signed. if it does not start, only a computer can bring " + kv +
                                " back",
                kSettingsBack};
    if (!m.id)
        return {kImageTest, kSettingsBack};
    return {k.empty() ? std::string("this restarts the dap to install it. the safe version stays")
                      : "this restarts the dap to install it. " + kv + " stays as the safe version",
            two};
}

bool fw_ours(const FwImage& m)
{
    if (m.cls == FwClass::Hidden)
        return m.hide == FwHide::Old || m.hide == FwHide::NoCardfw || m.hide == FwHide::Disagree;
    return m.cls == FwClass::Signed || m.cls == FwClass::UnknownKey || m.cls == FwClass::Unsigned;
}

std::vector<FwImage> fw_candidates(const std::string& card, const FwWalk& w, const FwRecord* k, bool root_k, FwList& L)
{
    std::vector<FwImage> out;
    L.update = w.update;
    L.capped = w.capped;
    L.walk_timed = w.timed;
    if (k && !k->twin.empty()) {
        FwImage t;
        t.path = card + "/" + k->twin;
        t.name = k->twin;
        t.known = true;
        out.push_back(t);
    }
    std::vector<FwImage> found = w.found;
    fw_newest(found);
    for (const FwImage& f : found)
        if (f.root && !root_k)
            out.push_back(f);
    if (!w.update_path.empty()) {
        FwImage u;
        u.path = w.update_path;
        u.name = w.update_path.substr(card.size() + 1);
        u.update = true;
        out.push_back(u);
    }
    int n = 0;
    for (const FwImage& f : found) {
        if (f.root)
            continue;
        if (n++ < kFwIdentify) {
            out.push_back(f);
        } else {
            L.not_read++;
            L.cut = true;
        }
    }
    return out;
}

void fw_collect(FwList& L, const std::vector<FwImage>& got, const FwRecord* k, const std::string& running, int64_t ksize)
{
    std::vector<FwImage> imgs;
    bool root = std::any_of(got.begin(), got.end(), [](const FwImage& m) { return m.root; });
    L.k_bad = L.k_bad || (L.record && !k);
    auto too_old = [](const FwImage& m) {
        return m.cls == FwClass::Hidden && (m.hide == FwHide::Old || m.hide == FwHide::NoCardfw);
    };
    for (FwImage m : got) {
        if (m.known) {
            if (!k)
                continue;
            m.build = k->build;
            if (m.version.empty() && m.name.size() > k->board.size() + 9) {
                std::string v = m.name.substr(k->board.size() + 5, m.name.size() - k->board.size() - 9);
                m.version = v.substr(0, v.rfind('-'));
            }
            imgs.push_back(m);
            continue;
        }
        if (m.cls == FwClass::Unread) {
            L.not_read++;
            L.timed = true;
            continue;
        }
        if (m.update) {
            if (!L.record && !root) {
                L.recovery = m;
                L.recovery_row = true;
                L.recovery_hidden = too_old(m);
            } else {
                L.update_ours = fw_ours(m);
            }
            continue;
        }
        if (m.root && !L.record) {
            L.recovery = m;
            L.recovery_row = true;
            L.recovery_hidden = too_old(m);
            continue;
        }
        if (m.root && L.record && (!k || (m.id ? m.build == k->build : ksize >= 0 && m.size == ksize)))
            continue;
        if (m.cls == FwClass::Hidden || fw_name(m.version, "", "") != m.version) {
            L.not_listed++;
            continue;
        }
        imgs.push_back(m);
    }
    L.rows = fw_order(imgs, running, k);
    if (L.recovery_row)
        L.recovery.title = (fw_name_ok(L.recovery.version) ? "fune " : "") +
                           fw_shown(L.recovery.version, L.recovery.build, L.recovery.name);
}

bool fw_own_player(const std::string& exe, bool safe) { return exe == "/usr/bin/funeos" && !safe; }

std::string fw_line(const FwList& L, const FwLineCtx& c)
{
    std::string first = [&]() -> std::string {
        if (!c.card.empty())
            return c.card;
        if (L.busy)
            return "card busy";
        if (!L.images)
            return "";
        if (L.update && L.record)
            return L.update_ours ? "update.upt blocks flashing, move it"
                                 : "remove update.upt on a computer";
        if (!L.record && L.recovery_hidden)
            return L.recovery.name + " is too old";
        if (!L.record)
            return "no safe version on the card";
        if (c.k_damaged || L.k_bad)
            return "the safe version is damaged";
        return "";
    }();
    if (!c.image.empty())
        return first.empty() ? c.image : first + "\n" + c.image;
    if (!first.empty())
        return first;
    bool only_k = L.images && std::all_of(L.rows.begin(), L.rows.end(), [](const FwImage& m) { return m.known; });
    bool none = !L.images && !L.recovery_row && L.rows.empty();
    const char* lone = L.image_off ? board::kPlayerFile : board::kUpdateFile;
    if ((only_k || none) && L.not_listed == 0 && L.not_read == 0 && !L.capped)
        return only_k ? std::string("copy a fune .upt to a card folder")
                      : "copy " + std::string(lone) + " to the card root";
    if (L.not_listed > 0)
        return std::to_string(L.not_listed) + " not listed: old, unsigned or for another model";
    if (L.not_read > 0)
        return std::string(L.timed              ? "stopped after 5 s, "
                           : L.cut && L.pkg_cut ? "32 of each listed, "
                           : L.cut              ? "32 firmware files listed, "
                           : L.pkg_cut          ? "32 player updates listed, "
                                                : "") +
               std::to_string(L.not_read) + " unreadable";
    if (L.capped)
        return L.walk_timed ? "stopped after 3 s, put update files near the card root"
                            : "stopped at 4096 files, put update files near the card root";
    if (!c.paged.empty())
        return c.paged;
    return c.running.empty() ? "" : (c.package ? "firmware " : "running ") + c.running;
}

std::string fw_handoff(const FwImage& m)
{
    if (m.known)
        return "firmware known-good " + m.build;
    return std::string("firmware ") + fw_word(m) + " " + m.version + " " + std::to_string(m.seq) + " " +
           std::to_string(m.size) + " " + std::to_string(m.mtime) + " " + (m.build.empty() ? "-" : m.build) + " " +
           m.name;
}

std::string fw_keep_handoff(const FwImage& m)
{
    return "keepk " + m.version + " " + std::to_string(m.seq) + " " + std::to_string(m.size) + " " +
           std::to_string(m.mtime) + " " + m.build + " " + m.name;
}

static_assert(kPlslotIface == 4);

bool fw_pl_read(const std::string& line, FwImage& m)
{
    std::string rest;
    std::vector<std::string> f = fields(line, 3, rest);
    if (f.empty()) {
        if (line.empty() || !fw_plain(line) || line.find(' ') != std::string::npos)
            return false;
        m.word = line;
        return true;
    }
    if ((f[0] != "ok" && f[0] != "older" && f[0] != "pin") || !fw_name_ok(f[1]) || !digits(f[2], 10) ||
        strtoull(f[2].c_str(), nullptr, 10) > 0xffffffffull || !fw_name_ok(rest))
        return false;
    m.word = f[0];
    m.version = f[1];
    m.seq = (uint32_t)strtoull(f[2].c_str(), nullptr, 10);
    m.pin_version = rest;
    return true;
}

std::pair<std::string, std::string> fw_pl_result(const std::string& line, int battery_min, bool back,
                                                 const std::string& left)
{
    size_t c = line.find(": ");
    if (c == std::string::npos && back && ends(line, " installed"))
        return {"back to " + line.substr(0, line.size() - 10), left.empty() ? "" : "fune " + left + " skipped"};
    if (c == std::string::npos)
        return {line, ends(line, " installed") ? "player updated" : ""};
    std::string w = line.substr(c + 2);
    if (w.empty() || !std::all_of(w.begin(), w.end(), [](char x) { return x >= 'a' && x <= 'z'; }))
        return {line.substr(0, c), w == "not enough room on the unit" ? "not enough room on the dap"
                                   : w == "the file did not read"     ? "file unreadable"
                                                                      : w};
    if (w == "battery")
        return {"battery under " + std::to_string(battery_min) + "%", "plug it in first"};
    return {line.substr(0, c), fw_pl_why(w, "not for this firmware")};
}

void fw_packages(FwList& L, std::vector<FwImage> got, uint32_t left, uint32_t running)
{
    std::vector<FwImage> pk;
    for (FwImage& m : got) {
        if (m.word != "ok" && m.word != "older" && m.word != "pin") {
            (m.word == "file" ? L.not_read : L.not_listed)++;
            continue;
        }
        m.older = m.word == "older" && m.seq < running;
        m.skipped = m.word != "pin" && left && m.seq == left;
        m.title = "fune " + m.version;
        pk.push_back(m);
    }
    std::stable_sort(pk.begin(), pk.end(), [](const FwImage& a, const FwImage& b) {
        return a.seq != b.seq ? a.seq > b.seq : a.path < b.path;
    });
    mark_folders(pk);
    for (const FwImage& p : pk)
        L.rows.insert(std::find_if(L.rows.begin(), L.rows.end(),
                                   [&](const FwImage& r) { return !r.package && (group(r) != 0 || r.seq < p.seq); }),
                      p);
}

std::string fw_pl_why(const std::string& w, const std::string& pin)
{
    bool a105 = board::kUpdateKind == board::UpdateKind::A105Ab;
    const char* rescue = a105 ? "the install stopped" : "the install did not start";
    return w == "signature" || w == "size"      ? "file damaged"
           : w == "key"                         ? "signed with an unknown key"
           : w == "board"                       ? "not for this model"
           : w == "firmware" || w == "unsigned" ? "not a player update"
           : w == "pin"                         ? pin
           : w == "trust"                       ? "not for this firmware"
           : w == "older"                       ? "older than installed"
           : w == "dev"                         ? "remove the dev binary first"
           : w == "space"                       ? "not enough room on the dap"
           : w == "changed"                     ? "the file changed since it was picked"
           : w == "busy"                        ? "try again in a minute"
           : w == "card"                        ? "card busy"
           : w == "handoff" || w == "fit"       ? "the install did not start"
           : w == "rescue"                      ? rescue
           : w == "bound"                       ? "the check took too long"
           : w == "keep"                        ? "the old version could not be kept"
                                                : "file unreadable";
}

static_assert(kHandoffIface == 3);

std::string fw_pl_handoff(const FwImage& m, uint64_t need, bool quiet)
{
    std::string head = m.back ? std::string(kHandoffBack) + " "
                       : quiet  ? std::string(kHandoffQuiet) + " "
                                : std::string("player ");
    return head + m.version + " " + std::to_string(m.seq) + " " + std::to_string(m.size) + " " +
           std::to_string(m.mtime) + " " + std::to_string(need) + " " + m.name;
}

bool fw_pl_install(const std::string& line)
{
    std::string quiet = std::string(kHandoffQuiet) + " ", back = std::string(kHandoffBack) + " ", player = "player ";
    return line.compare(0, player.size(), player) == 0 || line.compare(0, quiet.size(), quiet) == 0 ||
           line.compare(0, back.size(), back) == 0;
}

std::vector<FwChange> fw_changes(const std::string& text)
{
    std::vector<FwChange> out;
    for (size_t at = 0; at < text.size();) {
        size_t e = text.find('\n', at), sp = text.find(' ', at);
        if (e == std::string::npos || sp == std::string::npos || sp > e)
            break;
        std::string v = text.substr(at, sp - at);
        if (out.empty() || out.back().version != v)
            out.push_back({v, {}});
        out.back().lines.push_back(text.substr(sp + 1, e - sp - 1));
        at = e + 1;
    }
    return out;
}

std::vector<FwChange> fw_changes_since(const std::string& text, const std::string& running)
{
    std::vector<FwChange> out = fw_changes(text);
    out.erase(std::find_if(out.begin(), out.end(), [&](const FwChange& c) { return c.version == running; }), out.end());
    return out;
}

std::vector<FwChange> fw_news(const std::string& notes, const std::string& image, size_t most)
{
    std::vector<FwChange> out = fw_changes(notes), more = fw_changes(image);
    out.insert(out.end(), more.begin(), more.end());
    if (out.size() > most)
        out.resize(most);
    return out;
}

namespace {

bool pl_result(const std::string& line, const std::string& head, std::string& v, std::string& w)
{
    if (line.compare(0, head.size(), head) != 0)
        return false;
    size_t sp = line.find(' ', head.size());
    if (sp == std::string::npos)
        return false;
    v = line.substr(head.size(), sp - head.size());
    std::string tail = line.substr(sp + 1);
    const std::string no = "not installed: ";
    if (tail == "installed")
        w = "ok";
    else if (tail == "install cut off")
        w = "cut";
    else if (tail.compare(0, no.size(), no) == 0)
        w = tail.substr(no.size());
    else
        return false;
    return fw_name_ok(v);
}

bool word_ok(const std::string& w)
{
    return !w.empty() && std::all_of(w.begin(), w.end(), [](char c) { return c >= 'a' && c <= 'z'; });
}

}

bool fw_quiet_line(const std::string& line, FwQuiet& q)
{
    std::string v, w;
    if (!pl_result(line, std::string(kHandoffQuiet) + " fune ", v, w) || !word_ok(w))
        return false;
    q = FwQuiet{w, v, 0, false};
    return true;
}

bool fw_pl_line(const std::string& line, FwQuiet& q)
{
    std::string v, w;
    if (!pl_result(line, "fune ", v, w) || w == "ok")
        return false;
    q = FwQuiet{word_ok(w) ? w : "other", v, 0, false};
    return true;
}

bool fw_quiet_mark(const std::string& text, FwQuiet& q)
{
    std::string rest;
    std::vector<std::string> f = fields(text.substr(0, text.find('\n')), 2, rest);
    if (f.empty() || (f[0] != "busy" && f[0] != "battery" && f[0] != "card" && f[0] != "handoff" && f[0] != "rescue") ||
        !fw_name_ok(f[1]) || !digits(rest, 10) || strtoull(rest.c_str(), nullptr, 10) > 0xffffffffull)
        return false;
    q = FwQuiet{f[0], f[1], (uint32_t)strtoull(rest.c_str(), nullptr, 10), true};
    return true;
}

bool fw_refusal(const std::string& word)
{
    for (const char* w : {"space", "trust", "older", "pin", "board", "key", "handoff", "rescue", "unsigned",
                          "signature", "size", "firmware", "cut"})
        if (word == w)
            return true;
    return false;
}

bool fw_fixable(const std::string& word)
{
    for (const char* w : {"space", "handoff", "rescue", "unsigned", "signature", "size", "firmware", "cut"})
        if (word == w)
            return true;
    return false;
}

bool fw_refused(const std::string& line, FwRefused& r)
{
    std::string rest;
    std::vector<std::string> f = fields(line, 2, rest);
    if (f.empty() || !fw_hex32(f[0]) || !digits(f[1], 10) || strtoull(f[1].c_str(), nullptr, 10) > 0xffffffffull ||
        !fw_refusal(rest))
        return false;
    r = FwRefused{f[0], rest, (uint32_t)strtoull(f[1].c_str(), nullptr, 10)};
    return true;
}

bool fw_picked(const std::string& note, const std::string& version, uint32_t& seq)
{
    std::string rest;
    std::vector<std::string> f = fields(note, 1, rest);
    if (f.empty() || f[0] != version || !digits(rest, 10) || strtoull(rest.c_str(), nullptr, 10) > 0xffffffffull)
        return false;
    seq = (uint32_t)strtoull(rest.c_str(), nullptr, 10);
    return true;
}

bool fw_mark(const std::string& line, FwMark& k)
{
    std::string rest;
    std::vector<std::string> f = fields(line, 1, rest);
    size_t sp = rest.find(' '), to = sp == std::string::npos ? sp : rest.find(' ', sp + 1);
    std::string sha = rest.substr(0, sp), seq = sp == std::string::npos ? "" : rest.substr(sp + 1, to - sp - 1);
    if (f.empty() || f[0].empty() || sha.empty() ||
        (!seq.empty() && (!digits(seq, 10) || strtoull(seq.c_str(), nullptr, 10) > 0xffffffffull)))
        return false;
    k = FwMark{f[0], sha, seq.empty() ? 0 : (uint32_t)strtoull(seq.c_str(), nullptr, 10)};
    return true;
}

}
