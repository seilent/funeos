#include "report.h"

#include <algorithm>
#include <cstdio>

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

int64_t last_flow_time(const Journal& j)
{
    int64_t t = 0;
    for (const auto& l : j.lines())
        if (l.first == "flow") {
            std::string v = l.second;
            size_t sp = v.rfind(' ');
            std::string n = sp == std::string::npos ? "" : v.substr(sp + 1);
            if (!n.empty() && n.find_first_not_of("0123456789") == std::string::npos)
                t = journal_time(n);
        }
    return t;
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
    if (read_file("/etc/os-release", rel))
        for (const std::string& l : lines_of(rel))
            if (l.rfind("PRETTY_NAME=", 0) == 0) {
                name = l.substr(12);
                if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
                    name = name.substr(1, name.size() - 2);
            }
    struct utsname u;
    if (uname(&u) == 0)
        name += std::string(", kernel ") + u.release + " " + u.machine;
    return name;
#endif
}

std::string tool_banner(const std::string& version)
{
    return "funeos-install " + version + " " + trust_class() + " on " + os_text();
}

std::string report_text(const ReportIn& in)
{
    std::string t = "funeOS installer report\n";
    t += "tool " + in.version + "\nsystem " + os_text() + "\ntime " + utc_text(in.at) + "\nplayer " + in.serial +
         "\noutcome " + in.outcome + "\nbackup folder " + in.folder + "\n";
    t += "\n[journal]\n";
    if (in.journal)
        for (const auto& l : in.journal->lines())
            t += l.first + (l.second.empty() ? "" : " " + l.second) + "\n";
    t += "\n[reads]\n";
    for (const std::string& r : in.reads)
        t += r + "\n";
    for (const char* m : {"internal.txt", "parts.txt"}) {
        std::string text, path = path_join(in.folder, m);
        t += std::string("\n[") + m + "]\n";
        if (!read_file(path, text)) {
            t += "none\n";
            continue;
        }
        std::vector<std::string> lines = lines_of(text);
        t += std::to_string(lines.size()) + " lines\n";
        for (size_t i = 0; i < lines.size() && i < 200; i++)
            t += lines[i] + "\n";
    }
    t += "\n[log]\n";
    for (const std::string& l : in.log)
        t += l + "\n";
    return t;
}

std::string write_report(const ReportIn& in, std::string& why)
{
    std::string name =
        "report-" + (in.serial.empty() ? std::string("none") : in.serial) + "-" + utc_stamp(in.at) + ".txt";
    std::string text = report_text(in);
    for (const std::string& dir : {in.folder, path_join(in.data, "reports")}) {
        if (dir.empty() || !make_dirs(dir))
            continue;
        std::string path = path_join(dir, name);
        if (write_file(path, text))
            return path;
    }
    why = "no folder for the report could be written";
    return "";
}

std::deque<std::string> unit_log(const std::string& data, const std::string& serial, size_t max_lines)
{
    std::deque<std::string> out;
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
        if (!read_file(path_join(dir, n), text))
            continue;
        for (const std::string& l : lines_of(text)) {
            out.push_back(l);
            if (out.size() > max_lines)
                out.pop_front();
        }
    }
    return out;
}

std::string newest_unit(const std::string& data, std::vector<std::string>* damaged)
{
    std::string best;
    int64_t at = -1;
    std::vector<std::string> units;
    std::string unread;
    if (!unit_serials(data, units, &unread) && damaged)
        damaged->push_back(unread);
    for (const std::string& s : units) {
        if (!unit_key_ok(s))
            continue;
        Journal j;
        std::string why, path = path_join(unit_dir(data, s), kJournalFile);
        if (!file_exists(path))
            continue;
        if (!j.open(path, why)) {
            if (damaged)
                damaged->push_back(why);
            continue;
        }
        int64_t t = last_flow_time(j);
        if (t > at) {
            at = t;
            best = s;
        }
    }
    return best;
}

}
