#include "report.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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
#include <sys/utsname.h>
#endif

namespace fd::inst {

namespace {

constexpr size_t kLogCap = 19 * 1024 * 1024 / 10;
constexpr const char* kCutLine = " older lines are left out.";

void put(std::string& s, std::initializer_list<std::string_view> parts)
{
    for (std::string_view p : parts)
        s.append(p.data(), p.size());
}

std::string first_stamp(const std::string& path)
{
    FILE* f = open_read(path);
    std::string l, at;
    while (f && at.empty() && read_line(f, l))
        if (stamp_end(l))
            at = l.substr(0, 20);
    if (f)
        fclose(f);
    return at;
}

std::vector<std::string> logged_dirs(const ReportIn& in, const std::string& head, const char* key, std::string seed)
{
    std::vector<std::string> dirs;
    std::string d;
    auto scan = [&](const std::string& l) {
        if (folder_line(l, key, d) && std::find(dirs.begin(), dirs.end(), d) == dirs.end())
            dirs.push_back(d);
    };
    scan(key + seed);
    for (const std::string& l : lines_of(head))
        scan(l);
    for (const std::string& l : in.log)
        scan(l);
    return dirs;
}

Scrub scrub_of(const ReportIn& in, const std::string& head)
{
    ScrubSeed s;
    std::vector<std::string> names;
    if (!in.data.empty())
        unit_serials(in.data, names, nullptr);
    for (const std::string& n : names)
        if (unit_key_ok(n))
            s.keys.push_back(n);
    s.keys.push_back(in.serial);
    s.backups = {in.folder, in.chosen};
    if (in.journal)
        seed_journal(*in.journal, s);
    serial_words(head, s.keys, in.data);
    std::string d;
    for (const std::string& l : in.log) {
        serial_words(l, s.keys, in.data);
        if (stale_folder(l, d))
            s.backups.push_back(d);
    }
    for (const std::string& d : logged_dirs(in, head, kSetLog, ""))
        s.backups.push_back(d);
    s.data = in.data;
    s.releases = logged_dirs(in, head, kReleaseLog, in.release);
    seed_keys(s);
    return scrub_make(s);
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
    if (uname(&u) == 0) {
        std::string rel = u.release;
        put(name, {", kernel ", rel.substr(0, rel.find_first_not_of("0123456789.")), " ", u.machine});
    }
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
    std::string out = scrubbed(tool_banner(in.version), s) + "\n", tail;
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
    return "saved log: " + scrubbed_name(what, scrub_of(in, ""));
}

std::string write_player_logs(const ReportIn& in, const std::vector<std::pair<std::string, std::string>>& files,
                              const std::string& dir, std::string& why)
{
    std::string name = "funeOS player logs " + utc_stamp(in.at), out;
    std::string path = path_join(dir, name + ".txt");
    for (int n = 2; !dir.empty() && file_exists(path) && n <= 99; n++)
        path = path_join(dir, name + " " + std::to_string(n) + ".txt");
    Scrub s = scrub_of(in, "");
    put(out, {scrubbed(tool_banner(in.version), s), "\ntime ", utc_text(in.at), "\nplayer ", scrubbed(in.serial, s),
              "\n"});
    for (const auto& f : files)
        put(out, {"\n[", f.first, "]\n", player_log_text(in, f.second)});
    if (dir.empty() || file_exists(path) || !write_file(path, out, true)) {
        why = "The logs did not save (";
        put(why, {dir.empty() ? "its folder did not read" : path, dir.empty() ? "" : " did not write", ")."});
        return "";
    }
    return path;
}

std::string player_log_text(const ReportIn& in, const std::string& text)
{
    Scrub s = scrub_of(in, "");
    std::string out;
    for (const std::string& l : lines_of(text))
        put(out, {scrubbed(logmask(l), s), "\n"});
    return out;
}

bool player_logs_read(Ext4& x, std::vector<std::pair<std::string, std::string>>& files, std::string& skipped)
{
    constexpr uint64_t kMax = 1 << 20;
    constexpr size_t kTail = 65536;
    uint32_t dir = 0;
    if (!ext_find(x, 2, "funeos", dir))
        return false;
    for (const char* name : {"crash.log", "hang.log"}) {
        uint32_t ino = 0;
        std::vector<uint8_t> node;
        std::string text;
        x.why = nullptr;
        bool ok = !dir || (ext_find(x, dir, name, ino) &&
                           (!ino || (ext_inode(x, ino, node) &&
                                     ext_kind(x, node, 0x8000, "a log that is no regular file") &&
                                     ext_file(x, node, kMax, text))));
        if (!ok && !x.why)
            return false;
        if (!ok) {
            put(skipped, {" ", name, " was not saved (", x.why, ")."});
            continue;
        }
        if (!ino)
            continue;
        if (text.size() > kTail) {
            text.erase(0, text.size() - kTail);
            size_t nl = text.find('\n');
            text = nl == std::string::npos ? "" : text.substr(nl + 1);
        }
        files.push_back({name, text});
    }
    return true;
}

std::string player_logs_line(const ReportIn& in, const std::string& path, const std::string& why)
{
    std::string what = path.empty() ? why : path.substr(path.find_last_of("\\/") + 1);
    return "saved player logs: " + scrubbed_name(what, scrub_of(in, ""));
}

ReportIn newest_log(const std::string& data, const std::string& version, size_t max_lines, Journal& j)
{
    ReportIn in;
    in.version = version;
    in.data = data;
    in.outcome = "an earlier launch";
    in.at = system_clock().unix_s();
    std::string dir = path_join(data, "logs"), why, at, text, tag;
    std::vector<std::string> names, keys;
    list_dir(dir, names);
    for (const std::string& n : names) {
        if (name_tag(n).empty() || !read_file(path_join(dir, n), text, kRecordMax) || text.size() < 2)
            continue;
        size_t last = text.rfind('\n', text.size() - 2) + 1;
        if (stamp_end(text.substr(last)) && text.compare(last, 20, at) > 0) {
            at = text.substr(last, 20);
            tag = name_tag(n);
        }
    }
    in.log = unit_log(data, tag, max_lines);
    if (tag.rfind("player-", 0) == 0) {
        if (unit_serials(data, keys, nullptr))
            for (const std::string& k : keys)
                if (log_tag(k, keys) == tag)
                    in.serial = in.serial.empty() ? k : tag;
        if (in.serial.empty())
            in.serial = tag;
    } else if (tag != "none" && tag != kNoUnitTag) {
        in.serial = tag;
    }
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
    std::string dir = path_join(data, "logs");
    bool none = serial == "none" || serial == kNoUnitTag;
    std::vector<std::string> all, units;
    unit_serials(data, units, nullptr);
    std::string tag = none ? kNoUnitTag : log_tag(serial, units);
    std::vector<std::pair<std::pair<std::string, int>, std::string>> names;
    std::string why;
    if (!list_dir(dir, all, &why))
        out.push_back("The installer's log folder did not read (" + why + ").");
    for (const std::string& n : all) {
        int seq = 1;
        std::string t = name_tag(n, &seq);
        if (!serial.empty() && (t == tag || t == serial || (none && t == "none")))
            names.push_back({{first_stamp(path_join(dir, n)), seq}, n});
    }
    std::sort(names.begin(), names.end());
    for (const auto& x : names) {
        std::string text;
        if (!read_file(path_join(dir, x.second), text, kRecordMax))
            continue;
        for (const std::string& l : lines_of(text)) {
            if (l == kLogMark)
                continue;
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
