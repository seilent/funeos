#include "report.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "backup.h"
#include "clock.h"
#include "ops.h"
#include "os.h"
#include "release.h"
#include "unit.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pwd.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

namespace fd::inst {

namespace {

constexpr size_t kLogCap = 19 * 1024 * 1024 / 10;
constexpr const char* kFffd = "\xef\xbf\xbd";
constexpr const char* kCutLine = " older lines are left out.";
const char* const kKinds[] = {"internal", "gpt", "parts", "releases", "logs"};
const char* const kShared[] = {"/sdcard/", "/storage/emulated/", "/data/media/"};
const char* const kNvpMarks[] = {"nvp mid ", "nvp ser ", "nvp fpi "};
const char* const kStockReads[] = {"read android ", "read bootimg ", "read tee1 ", "read tee2 "};
const char* const kStockParts[] = {"bootloader", "boot", "dtbo", "vbmeta", "vendor", "system", "m4_os"};
const char* const kUnitSums[] = {"parts done ", "internal done ", "gpt_written "};
const char* const kChunkSums[] = {" sent ", " got ", " unit '"};
#ifdef _WIN32
const char* const kOwnWords[] = {"administrator", "default", "owner", "player", "public"};
#else
const char* const kUserDirs[] = {"/media/", "/run/media/", "/home/", "/var/home/"};
#endif

struct Scrub {
    std::vector<std::string> serials, users;
    std::vector<std::pair<std::string, std::string>> folders;
    size_t below = 0;
};

void put(std::string& s, std::initializer_list<std::string_view> parts)
{
    for (std::string_view p : parts)
        s.append(p.data(), p.size());
}

bool word_char(char c) { return isalnum((unsigned char)c) != 0; }

bool is_sep(char c) { return c == '\\' || c == '/'; }

bool bounded(const std::string& l, size_t at, size_t n)
{
    return (!at || !word_char(l[at - 1])) && (at + n >= l.size() || !word_char(l[at + n]));
}

size_t stamp_end(const std::string& l)
{
    return l.size() > 21 && l[4] == '-' && l[10] == 'T' && l[19] == 'Z' && l[20] == ' ' ? 21 : 0;
}

bool marked(const std::string& l, const char* key) { return l.compare(stamp_end(l), strlen(key), key) == 0; }

bool stock_part(std::string_view n)
{
    for (const char* p : kStockParts) {
        size_t k = strlen(p);
        if (n.size() == k + 2 && n.compare(0, k, p) == 0 && n[k] == '_' && (n[k + 1] == 'a' || n[k + 1] == 'b'))
            return true;
    }
    return false;
}

void mask_tail(std::string& l, size_t n, const char* mark)
{
    size_t at = l.rfind(' ') + 1;
    if (l.size() - at == n && l.find_first_not_of("0123456789abcdef", at) == std::string::npos)
        l.replace(at, n, mark);
}

size_t find_ci(const std::string& l, std::string_view low, size_t from)
{
    for (size_t at = from; at + low.size() <= l.size(); at++) {
        size_t i = 0;
        while (i < low.size() && tolower((unsigned char)l[at + i]) == low[i])
            i++;
        if (i == low.size())
            return at;
    }
    return std::string::npos;
}

size_t path_end(const std::string& l, size_t at, size_t from)
{
    char q = at ? l[at - 1] : 0;
    size_t end = q == '"' || q == '\'' ? l.find(q, from) : std::string::npos;
    return end == std::string::npos ? l.size() : end;
}

std::string cleaned(const std::string& s) { return clean_text(s, kFffd, "\t"); }

void put_folder(std::string& l, const std::pair<std::string, std::string>& f, bool below)
{
    for (size_t at = find_ci(l, f.first, 0), next = 0; at != std::string::npos; at = find_ci(l, f.first, next)) {
        size_t after = at + f.first.size();
        next = at + 1;
        if (at && word_char(l[at - 1]))
            continue;
        if (below && after + 1 < l.size() && is_sep(l[after]) && l[after + 1] != ' ' && l[after + 1] != '"' &&
            l[after + 1] != '\'') {
            size_t end = path_end(l, at, after);
            std::string_view kind;
            for (std::string_view k : kKinds)
                for (size_t d = find_ci(l, k, after); kind.empty() && d < end; d = find_ci(l, k, d + 1))
                    if (is_sep(l[d - 1]) && (d + k.size() == end || is_sep(l[d + k.size()])))
                        kind = k;
            std::string mark = "<";
            put(mark, {kind, kind.empty() ? "" : " ", "file>"});
            l.replace(at, end - at, mark);
            next = at + mark.size();
        } else if (after >= l.size() || !(word_char(l[after]) || l[after] == '_' || l[after] == '-')) {
            l.replace(at, f.first.size(), f.second);
            next = at + f.second.size();
        }
    }
}

std::string scrubbed(const std::string& line, const Scrub& s)
{
    std::string l = cleaned(line);
    for (size_t i = 0; i < s.folders.size(); i++)
        if (s.folders[i].first.size() >= 2)
            put_folder(l, s.folders[i], i < s.below);
    for (const char* p : kShared)
        for (size_t at = l.find(p); at != std::string::npos; at = l.find(p, at + 1)) {
            size_t after = at + strlen(p);
            if (after < l.size() && l[after] != ' ' && l[after] != '"' && l[after] != '\'')
                l.replace(at, path_end(l, at, after) - at, "<file>");
        }
    for (size_t at = l.find("/storage/"); at != std::string::npos; at = l.find("/storage/", at + 1)) {
        size_t b = at + 9, e = b;
        while (e < l.size() && (word_char(l[e]) || l[e] == '-'))
            e++;
        if (e > b && l.compare(b, e - b, "emulated") != 0 && l.compare(b, e - b, "self") != 0)
            l.replace(b, e - b, "<card>");
    }
    for (const std::string& k : s.serials) {
        std::string m = std::string("player-").append(k, k.size() - 4, 4);
        for (size_t at = find_ci(l, k, 0), next = 0; at != std::string::npos; at = find_ci(l, k, next)) {
            next = at + 1;
            if (k.size() >= 8 || bounded(l, at, k.size())) {
                l.replace(at, k.size(), m);
                next = at + m.size();
            }
        }
    }
    for (const char* m : kNvpMarks)
        for (size_t at = l.find(m); at != std::string::npos; at = l.find(m, at + 1)) {
            size_t b = at + strlen(m), e = b;
            while (e < l.size() && isxdigit((unsigned char)l[e]))
                e++;
            if (e > b)
                l.replace(b, e - b, "<nvp>");
        }
    size_t s0 = stamp_end(l);
    if (l.compare(s0, 5, "read ") == 0) {
        bool stock = false;
        for (const char* p : kStockReads)
            stock = stock || l.compare(s0, strlen(p), p) == 0;
        if (!stock)
            mask_tail(l, 64, "<sha256>");
    }
    if (l.rfind("item ", 0) == 0) {
        size_t e = l.find(' ', 5);
        if (e == std::string::npos || !stock_part(std::string_view(l).substr(5, e - 5)))
            mask_tail(l, 32, "<md5>");
    }
    for (const char* p : kUnitSums)
        if (l.compare(s0, strlen(p), p) == 0) {
            mask_tail(l, 64, "<sha256>");
            mask_tail(l, 32, "<md5>");
        }
    size_t bg = l.rfind(" begin ");
    if (bg != std::string::npos && bg + 6 == l.rfind(' '))
        mask_tail(l, 64, "<sha256>");
    for (const char* m : kChunkSums)
        for (size_t at = l.find(m); at != std::string::npos; at = l.find(m, at + 1)) {
            size_t b = at + strlen(m);
            if (b + 32 <= l.size() && bounded(l, b, 32) &&
                l.find_first_not_of("0123456789abcdef", b) >= b + 32)
                l.replace(b, 32, "<md5>");
        }
#ifdef _WIN32
    for (size_t at = find_ci(l, "\\users\\", 0); at != std::string::npos; at = find_ci(l, "\\users\\", at + 7)) {
        size_t b = at + 7, e = l.find('\\', b);
        if (e != std::string::npos && e > b && e - b <= 64)
            l.replace(b, e - b, "<user>");
    }
#else
    for (const char* p : kUserDirs)
        for (size_t at = l.find(p); at != std::string::npos; at = l.find(p, at + 1)) {
            size_t b = at + strlen(p), e = l.find('/', b);
            bool start = !at || !(word_char(l[at - 1]) || l[at - 1] == '/' || l[at - 1] == '.');
            if (start && e != std::string::npos && e > b && e - b <= 64)
                l.replace(b, e - b, "<user>");
        }
#endif
    for (const std::string& n : s.users) {
        bool word = false;
#ifdef _WIN32
        size_t chars = 0;
        for (char c : n)
            chars += ((unsigned char)c & 0xc0) != 0x80;
        word = chars >= 6;
        for (const char* w : kOwnWords)
            word = word && n != w;
#endif
        for (size_t at = find_ci(l, n, 0); at != std::string::npos; at = find_ci(l, n, at + 1)) {
            size_t after = at + n.size(), b = at;
            if (!bounded(l, at, n.size()) || (at && (l[at - 1] == '%' || l[at - 1] == '<')))
                continue;
            while (b && (l[b - 1] == ' ' || l[b - 1] == ':' || l[b - 1] == '='))
                b--;
            bool form = b >= 4 && find_ci(l, "user", b - 4) == b - 4 && (b == 4 || !word_char(l[b - 5]));
            bool path = (at && is_sep(l[at - 1])) || (after < l.size() && is_sep(l[after]));
            if (path || form || word)
                l.replace(at, n.size(), "<user>");
        }
    }
    for (size_t at = 0; at + 47 <= l.size(); at++) {
        bool fp = (!at || (!isxdigit((unsigned char)l[at - 1]) && l[at - 1] != ':')) &&
                  (at + 47 == l.size() || (!isxdigit((unsigned char)l[at + 47]) && l[at + 47] != ':'));
        for (size_t i = 0; fp && i < 47; i++)
            fp = i % 3 == 2 ? l[at + i] == ':' : isxdigit((unsigned char)l[at + i]) != 0;
        if (fp)
            l.erase(at, 39);
    }
    for (size_t at = 0; at + 36 <= l.size(); at++) {
        bool guid = bounded(l, at, 36);
        for (size_t i = 0; guid && i < 36; i++)
            guid = i == 8 || i == 13 || i == 18 || i == 23 ? l[at + i] == '-' : isxdigit((unsigned char)l[at + i]) != 0;
        if (guid)
            l.replace(at, 36, l.rfind("disk ", 0) == 0 ? "<disk>" : "<guid>");
    }
    return l;
}

void harvest(const std::string& l, const char* mark, bool any, std::vector<std::string>& keys)
{
    size_t n = strlen(mark);
    for (size_t at = l.find(mark); at != std::string::npos; at = l.find(mark, at + n)) {
        size_t e = at + n;
        while (e < l.size() && (word_char(l[e]) || l[e] == '.' || l[e] == '_' || l[e] == '-'))
            e++;
        while (e > at + n && l[e - 1] == '.')
            e--;
        std::string w = l.substr(at + n, e - at - n);
        if (any || (w.find_first_of("0123456789") != std::string::npos && w.rfind("0x", 0) != 0))
            keys.push_back(w);
    }
}

bool hex32(const std::string& s)
{
    return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

void serial_words(const std::string& l, std::vector<std::string>& keys)
{
    harvest(l, "serial ", l.find(" open ") != std::string::npos, keys);
    harvest(l, "emmc cid ", true, keys);
    for (size_t at = l.find("dx160 key "); at != std::string::npos; at = l.find("dx160 key ", at + 10)) {
        size_t nl = l.find('\n', at), cid = l.find(" cid ", at), w = l.find_first_of(" \n", at + 10);
        size_t e = cid < nl ? l.find_first_not_of("0123456789abcdef", cid + 5) : cid;
        if (l.compare(at + 10, strlen(kDX160Prefix), kDX160Prefix) == 0)
            keys.push_back(l.substr(at + 10, w - at - 10));
        if (cid < nl && hex32(l.substr(cid + 5, e - cid - 5)))
            keys.push_back(l.substr(cid + 5, 32));
    }
    harvest(l, "expect ", false, keys);
    harvest(l, "serialno OKAY ", true, keys);
    harvest(l, "drained OKAY", false, keys);
#ifdef _WIN32
    for (size_t at = find_ci(l, "usb\\vid_", 0); at != std::string::npos; at = find_ci(l, "usb\\vid_", at + 8)) {
        size_t b = l.find('\\', at + 4), e = b;
        if (b == std::string::npos || l.find_first_of(" '\"", at + 4) < b)
            continue;
        while (e + 1 < l.size() && word_char(l[e + 1]))
            e++;
        if (e > b && (e + 1 >= l.size() || l[e + 1] != '&'))
            keys.push_back(l.substr(b + 1, e - b));
    }
#endif
}

std::vector<std::string> logged_dirs(const ReportIn& in, const std::string& head, const char* key, std::string seed)
{
    std::vector<std::string> dirs;
    auto take = [&dirs](std::string d) {
        while (!d.empty() && is_sep(d.back()))
            d.pop_back();
        if (d.find_first_of("\\/") != std::string::npos && std::find(dirs.begin(), dirs.end(), d) == dirs.end())
            dirs.push_back(d);
    };
    auto scan = [&](const std::string& l) {
        if (marked(l, key))
            take(l.substr(stamp_end(l) + strlen(key)));
    };
    take(seed);
    for (const std::string& l : lines_of(head))
        scan(l);
    for (const std::string& l : in.log)
        scan(l);
    return dirs;
}

Scrub scrub_of(const ReportIn& in, const std::string& head)
{
    Scrub s;
    std::vector<std::string> keys;
    if (!in.data.empty())
        unit_serials(in.data, keys, nullptr);
    keys.push_back(in.serial);
    s.folders.push_back({in.folder, "%BACKUP%"});
    s.folders.push_back({in.chosen, "%BACKUP%"});
    if (in.journal)
        for (const auto& l : in.journal->lines()) {
            bool label = (l.first == "cid" || l.first == "cache") && hex32(l.second);
            if (l.first == "unit" || l.first == "serial" || l.first == "expect" || label)
                keys.push_back(l.second);
            if (l.first == "folder")
                s.folders.push_back({l.second, "%BACKUP%"});
        }
    serial_words(head, keys);
    for (const std::string& l : in.log)
        serial_words(l, keys);
    for (size_t i = 0; i < keys.size(); i++) {
        std::string k = lower(keys[i]);
        bool had = k.size() < 5 || !unit_key_ok(k);
        for (const std::string& h : s.serials)
            had = had || h == k;
        if (!had)
            s.serials.push_back(k);
        if (!had && k.rfind(kA30Prefix, 0) == 0)
            keys.push_back(k.substr(strlen(kA30Prefix)));
    }
    for (const std::string& d : logged_dirs(in, head, kSetLog, ""))
        s.folders.push_back({d, "%BACKUP%"});
    s.folders.push_back({in.data, "%DATA%"});
    s.below = s.folders.size();
    for (const std::string& d : logged_dirs(in, head, kReleaseLog, in.release))
        s.folders.push_back({d, "%RELEASE%"});
    std::string home = home_dir(), name;
    while (!home.empty() && is_sep(home.back()))
        home.pop_back();
#ifdef _WIN32
    s.folders.push_back({narrow(_wgetenv(L"LOCALAPPDATA")), "%LOCALAPPDATA%"});
    s.folders.push_back({home, "%USERPROFILE%"});
    wchar_t user[257] = {};
    DWORD n = 257;
    if (GetUserNameW(user, &n))
        name = lower(narrow(user));
#else
    s.folders.push_back({home, "~"});
    const struct passwd* pw = getpwuid(getuid());
    if (pw && pw->pw_name)
        name = lower(pw->pw_name);
#endif
    size_t cut = home.find_last_of("\\/");
    std::string base = cut == std::string::npos ? "" : lower(home.substr(cut + 1));
    if (!name.empty())
        s.users.push_back(name);
    if (!base.empty() && base != name)
        s.users.push_back(base);
    std::sort(s.users.begin(), s.users.end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    std::vector<std::pair<std::string, std::string>> forms;
    size_t below = 0;
    for (size_t i = 0; i < s.folders.size(); i++) {
        std::string a = lower(cleaned(s.folders[i].first)), b = lower(clean_text(s.folders[i].first, " ", ""));
        for (std::string* f : {&a, &b})
            while (!f->empty() && is_sep(f->back()))
                f->pop_back();
        for (const std::string* f : {&a, &b}) {
            bool had = false;
            for (const auto& x : forms)
                had = had || x.first == *f;
            if (!had)
                forms.push_back({*f, s.folders[i].second});
        }
        if (i + 1 == s.below)
            below = forms.size();
    }
    s.folders.swap(forms);
    s.below = below;
    return s;
}

std::string json_text(const std::string& s)
{
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        } else {
            out += (char)c;
        }
    }
    return out + "\"";
}

}

std::string os_text()
{
#ifdef _WIN32
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE n = GetModuleHandleW(L"ntdll.dll");
    Fn f = n ? (Fn)(void*)GetProcAddress(n, "RtlGetVersion") : nullptr;
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    if (f && f(&v) == 0)
        return "Windows " + std::to_string(v.dwMajorVersion) + "." + std::to_string(v.dwMinorVersion) + " build " +
               std::to_string(v.dwBuildNumber);
    return "Windows";
#else
    std::string name = "Linux", rel;
    if (read_file("/etc/os-release", rel, kReadMax, Link::Follow))
        for (const std::string& l : lines_of(rel))
            if (l.rfind("PRETTY_NAME=", 0) == 0) {
                name = l.substr(12);
                if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
                    name = name.substr(1, name.size() - 2);
            }
    struct utsname u;
    if (uname(&u) == 0)
        put(name, {", kernel ", u.release, " ", u.machine});
    return name;
#endif
}

std::string tool_banner(const std::string& version)
{
    std::string b = "funeos-install ";
    put(b, {version, " ", trust_class(), " on ", os_text()});
    return b;
}

std::string log_text(const ReportIn& in)
{
    std::string head = "time ", parts;
    put(head, {utc_text(in.at), "\nplayer ", in.serial, "\noutcome ", in.outcome, "\nbackup folder ",
               in.folder, "\n\n[journal]\n"});
    if (in.journal)
        for (const auto& l : in.journal->lines())
            put(head, {l.first, l.second.empty() ? "" : " ", l.second, "\n"});
    head += "\n[reads]\n";
    for (const std::string& r : in.reads)
        put(head, {r, "\n"});
    head += "\n[parts.txt]\n";
    if (in.folder.empty() || !read_file(path_join(in.folder, "parts.txt"), parts, kReadMax)) {
        head += "none\n";
    } else {
        std::vector<std::string> lines = lines_of(parts);
        put(head, {std::to_string(lines.size()), " lines\n"});
        for (size_t i = 0; i < lines.size() && i < 200; i++)
            put(head, {lines[i], "\n"});
    }
    head += "\n[log]\n";
    Scrub s = scrub_of(in, head);
    std::string out = cleaned(tool_banner(in.version)) + "\n", tail;
    for (const std::string& l : lines_of(head))
        put(out, {scrubbed(l, s), "\n"});
    for (const std::string& l : in.log)
        put(tail, {scrubbed(l, s), "\n"});
    size_t total = json_text(out).size() + json_text(tail).size(), at = 0, cut = 0;
    if (total > kLogCap) {
        total += json_text(std::to_string(in.log.size()) + kCutLine).size();
        for (; at < tail.size() && total > kLogCap; cut++) {
            size_t end = tail.find('\n', at) + 1;
            total -= json_text(tail.substr(at, end - at)).size() - 2;
            at = end;
        }
        if (cut)
            put(out, {std::to_string(cut), kCutLine, "\n"});
    }
    return out.append(tail, at, std::string::npos);
}

namespace {

std::string log_name(const ReportIn& in)
{
    std::string name = "funeOS installer log ";
    put(name, {utc_stamp(in.at), ".txt"});
    return name;
}

}

std::string write_log(const ReportIn& in, const std::string& dir, std::string& why)
{
    std::string name = log_name(in), path = path_join(dir, name);
    if (dir.empty() || !write_file(path, log_text(in))) {
        why = "The log did not save (";
        put(why, {dir.empty() ? "its folder did not read" : path, dir.empty() ? "" : " did not write", ")."});
        return "";
    }
    return path;
}

std::string saved_line(const ReportIn& in, const std::string& path, const std::string& why)
{
    std::string name = log_name(in), what = why;
    if (!path.empty())
        what = path.substr(path.find_last_of("\\/") + 1);
    else if (why.find(name) != std::string::npos)
        what = name + " did not write";
    return "saved log: " + scrubbed(what, scrub_of(in, ""));
}

ReportIn newest_log(const std::string& data, const std::string& version, size_t max_lines, Journal& j)
{
    ReportIn in;
    in.version = version;
    in.data = data;
    in.outcome = "an earlier launch";
    in.at = system_clock().unix_s();
    std::string dir = path_join(data, "logs"), why, at, text;
    std::vector<std::string> names;
    list_dir(dir, names);
    for (const std::string& n : names) {
        if (n.size() < 16 || n.compare(n.size() - 4, 4, ".log") != 0 ||
            !read_file(path_join(dir, n), text, kRecordMax) || text.size() < 2)
            continue;
        size_t last = text.rfind('\n', text.size() - 2) + 1;
        if (text.compare(last, 20, at) > 0) {
            at = text.substr(last, 20);
            in.serial = n.substr(11, n.size() - 15);
        }
    }
    in.log = unit_log(data, in.serial, max_lines);
    if (in.serial == "none")
        in.serial.clear();
    std::string path = path_join(unit_dir(data, in.serial), kJournalFile);
    if (!in.serial.empty() && unit_key_ok(in.serial) && file_exists(path)) {
        if (j.open(path, why, false)) {
            in.journal = &j;
            in.folder = j.folder();
        } else {
            in.reads.push_back(why);
        }
    }
    return in;
}

std::deque<std::string> unit_log(const std::string& data, const std::string& serial, size_t max_lines)
{
    std::deque<std::string> out, kept;
    std::string dir = path_join(data, "logs"), tail = "-" + serial + ".log";
    std::vector<std::string> names, all;
    std::string why;
    if (!list_dir(dir, all, &why))
        out.push_back("The installer's log folder did not read (" + why + ").");
    for (const std::string& n : all)
        if (!serial.empty() && n.size() > tail.size() && n.compare(n.size() - tail.size(), tail.size(), tail) == 0)
            names.push_back(n);
    std::sort(names.begin(), names.end());
    for (const std::string& n : names) {
        std::string text;
        if (!read_file(path_join(dir, n), text, kRecordMax))
            continue;
        for (const std::string& l : lines_of(text)) {
            out.push_back(l);
            if (out.size() <= max_lines)
                continue;
            if (marked(out.front(), kReleaseLog) || marked(out.front(), kSetLog))
                kept.push_back(out.front());
            out.pop_front();
        }
    }
    out.insert(out.begin(), kept.begin(), kept.end());
    return out;
}

}
