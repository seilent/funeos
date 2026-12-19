#include "log.h"

#include <algorithm>
#include <cstdarg>

#include "journal.h"
#include "os.h"
#include "unit.h"

namespace fd::inst {

namespace {

constexpr int kSeqMax = 999;

bool fresh(std::vector<std::string>& in, const std::string& v)
{
    if (v.empty() || std::find(in.begin(), in.end(), v) != in.end())
        return false;
    in.push_back(v);
    return true;
}

std::string name_of(const std::string& path) { return path.substr(path.find_last_of("\\/") + 1); }

bool unfinished(const std::string& path) { return file_exists(path + ".part") || file_exists(path + ".redo"); }

}

Log::Log(Clock& c) : clock_(c), scrub_(scrub_make(seed_)) {}

Log::~Log()
{
    std::string why;
    if (!f_)
        return;
    fclose(f_);
    f_ = nullptr;
    if (!grew_) {
        if (!remove_file(path_ + ".redo"))
            line("log " + name_of(path_) + ".redo was not removed");
        return;
    }
    if (scrub_file(path_, "", why))
        return;
    f_ = open_append(path_);
    line("log " + name_of(path_) + " was not scrubbed again (" + why + ")");
    if (f_)
        fclose(f_);
}

bool Log::open(const std::string& path)
{
    std::string was = path_, dir = dir_of(path), data = dir_of(dir), why;
    if (f_)
        fclose(f_);
    f_ = nullptr;
    path_.clear();
    if (seed_.data != data) {
        std::vector<std::string> keys;
        seed_.data = data;
        unit_serials(data, keys, nullptr);
        for (const std::string& k : keys)
            if (unit_key_ok(k))
                fresh(seed_.keys, k);
        rescrub();
    }
    if (!make_dirs(dir, true, Found::Own))
        return false;
    if (tidied_ != dir) {
        tidied_ = dir;
        tidy(dir);
    }
    if (!was.empty() && was == path && !grew_) {
        if (!remove_file(was + ".redo"))
            line("log " + name_of(was) + ".redo was not removed");
    } else if (!was.empty() && !scrub_file(was, "", why)) {
        line("log " + name_of(was) + " was not scrubbed again (" + why + ")");
    }
    bool made = path_missing(path);
    if (!made && (!log_marked(path) || unfinished(path)) && !scrub_file(path, "", why)) {
        line("log " + name_of(path) + " was not scrubbed (" + why + "), so no log file is written for this run");
        return false;
    }
    if (!write_file(path + ".redo", "", true)) {
        line("log " + name_of(path) + ".redo was not written, so no log file is written for this run");
        return false;
    }
    f_ = open_append(path);
    if (!f_) {
        line("log " + name_of(path) + " was not opened (" + os_error() + "), so no log file is written for this run");
        if (!remove_file(path + ".redo"))
            line("log " + name_of(path) + ".redo was not removed");
        return false;
    }
    path_ = path;
    if (made)
        fprintf(f_, "%s\n", kLogMark);
    for (const std::string& l : lines())
        fprintf(f_, "%s\n", l.c_str());
    fflush(f_);
    grew_ = false;
    return true;
}

void Log::tidy(const std::string& dir)
{
    std::vector<std::string> names, units;
    std::string unread;
    if (!unit_serials(dir_of(dir), units, &unread))
        line(unread);
    if (!list_dir(dir, names, &unread)) {
        line("log folder was not read (" + unread + ")");
        return;
    }
    for (const std::string& n : names) {
        std::string tag = name_tag(n);
        if (!tag.empty() && tag != "none" && tag != kNoUnitTag && tag.rfind("player-", 0) != 0)
            add_key(tag);
    }
    std::stable_partition(names.begin(), names.end(), [](const std::string& n) {
        std::string tag = name_tag(n);
        return !tag.empty() && (tag == "none" || (tag != kNoUnitTag && tag.rfind("player-", 0) != 0));
    });
    for (const std::string& n : names) {
        std::string tag = name_tag(n), at = n, why;
        if (tag.empty())
            continue;
        bool none = tag == "none", old = none || (tag != kNoUnitTag && tag.rfind("player-", 0) != 0);
        if (old && !rename_log(dir, n, n.substr(0, 11) + log_tag(none ? "" : tag, units), 1, at)) {
            if (!scrub_file(path_join(dir, n), none ? "" : tag, why))
                line("log " + n + " was not scrubbed (" + why + ")");
            continue;
        }
        std::string p = path_join(dir, at);
        if ((!log_marked(p) || unfinished(p)) && !scrub_file(p, old && !none ? tag : "", why))
            line("log " + at + " was not scrubbed (" + why + ")");
    }
}

void Log::retag(const std::string& data, const std::string& key)
{
    std::string dir = path_join(data, "logs");
    std::vector<std::string> units, others, names;
    if (!unit_serials(data, units, nullptr) || !list_dir(dir, names))
        return;
    for (const std::string& u : units)
        if (lower(u) != lower(key) && unit_key_ok(u))
            others.push_back(u);
    for (const std::string& u : others) {
        std::string was = log_tag(u, others), now = log_tag(u, units);
        if (was == now)
            continue;
        for (const std::string& n : names) {
            int seq = 1;
            if (name_tag(n, &seq) != was)
                continue;
            std::string from = path_join(dir, n), to;
            if (!rename_log(dir, n, n.substr(0, 11) + now, seq, to))
                continue;
            for (const char* m : {".part", ".redo"})
                if (file_exists(from + m) && !rename_file(from + m, path_join(dir, to) + m))
                    line("log " + n + m + " was not renamed to " + to + m);
        }
    }
}

bool Log::rename_log(const std::string& dir, const std::string& name, const std::string& base, int seq, std::string& at)
{
    for (int i = seq; i <= kSeqMax; i++) {
        at = base + (i == 1 ? "" : "." + std::to_string(i)) + ".log";
        if (!path_missing(path_join(dir, at)))
            continue;
        bool synced = true;
        if (!rename_file(path_join(dir, name), path_join(dir, at), &synced)) {
            std::string e = os_error();
            line("log " + name + " was not renamed to " + at + " (" + e + ")");
            return false;
        }
        if (!synced) {
            std::string e = os_error();
            line("log " + at + ": folder sync failed (" + e + ")");
        }
        return true;
    }
    line("log " + name + " was not renamed (no free name for " + base + ".log)");
    return false;
}

bool Log::scrub_file(const std::string& path, const std::string& key, std::string& why)
{
    auto failed = [&why](const char* step, bool crt) {
        std::string e = os_error(crt);
        why = std::string(step) + " failed: " + e;
        return false;
    };
    FILE* in = open_read(path);
    if (!in)
        return failed("read", false);
    ScrubSeed s = seed_;
    std::vector<std::string> words;
    std::string l, d, tmp = path + ".part";
    fresh(s.keys, key);
    while (read_line(in, l)) {
        words.clear();
        serial_words(l, words, s.data);
        for (const std::string& w : words)
            fresh(s.keys, w);
        if (folder_line(l, kSetLog, d) || stale_folder(l, d))
            fresh(s.backups, d);
        if (folder_line(l, kReleaseLog, d))
            fresh(s.releases, d);
    }
    bool ok = (!ferror(in) && seek_file(in, 0)) || failed("read", true), made = false, head = true;
    if (ok) {
        seed_keys(s);
        Scrub sc = scrub_make(s);
        FILE* out = open_owner(tmp);
        made = out != nullptr;
        ok = (made || failed("write", false)) && (fprintf(out, "%s\n", kLogMark) > 0 || failed("write", true));
        while (ok && read_line(in, l)) {
            if (!head || l != kLogMark)
                ok = fputs((scrubbed(l, sc) + "\n").c_str(), out) >= 0 || failed("write", true);
            head = false;
        }
        ok = ok && (!ferror(in) || failed("read", true));
        ok = ok && (flush_file(out) || failed("write", true));
        if (made && fclose(out) != 0 && ok)
            ok = failed("write", true);
    }
    fclose(in);
    bool synced = true, moved = ok && (rename_file(tmp, path, &synced) || failed("rename", false));
    if (!moved && made)
        remove_file(tmp);
    if (moved && !synced) {
        std::string e = os_error();
        line("log " + name_of(path) + ": folder sync failed (" + e + ")");
    }
    if (moved && file_exists(path + ".redo"))
        remove_file(path + ".redo");
    return moved;
}

void Log::take(const std::string& raw)
{
    std::vector<std::string> keys;
    serial_words(raw, keys, seed_.data);
    bool grew = false;
    for (const std::string& k : keys)
        grew = fresh(seed_.keys, k) || grew;
    std::string d;
    if (folder_line(raw, kSetLog, d) || stale_folder(raw, d))
        grew = fresh(seed_.backups, d) || grew;
    if (folder_line(raw, kReleaseLog, d))
        grew = fresh(seed_.releases, d) || grew;
    if (grew)
        rescrub();
}

void Log::rescrub()
{
    grew_ = true;
    scrub_ = scrub_make(seed_);
    for (std::string& l : kept_)
        l = scrubbed(l, scrub_);
    for (std::string& l : tail_)
        l = scrubbed(l, scrub_);
}

void Log::add_key(const std::string& key)
{
    if (fresh(seed_.keys, key))
        rescrub();
}

void Log::add_record(const std::string& key, const std::string& value)
{
    ScrubSeed s;
    seed_line(key, value, s);
    for (const std::string& k : s.keys)
        add_key(k);
    for (const std::string& d : s.backups)
        add_folder(d);
}

void Log::add_folder(const std::string& dir)
{
    std::string d = dir;
    while (!d.empty() && (d.back() == '/' || d.back() == '\\'))
        d.pop_back();
    if (d.find_first_of("\\/") != std::string::npos && fresh(seed_.backups, d))
        rescrub();
}

void Log::line(const std::string& text, bool kept)
{
    std::string raw = clean_text(utc_text(clock_.unix_s()) + " " + text, " ", "");
    take(raw);
    std::string l = scrubbed(raw, scrub_);
    if (kept)
        kept_.push_back(l);
    tail_.push_back(l);
    if (tail_.size() > kLogTail)
        tail_.pop_front();
    if (f_) {
        fprintf(f_, "%s\n", l.c_str());
        fflush(f_);
    }
}

std::deque<std::string> Log::lines() const
{
    std::deque<std::string> out;
    for (const std::string& l : kept_)
        if (std::find(tail_.begin(), tail_.end(), l) == tail_.end())
            out.push_back(l);
    out.insert(out.end(), tail_.begin(), tail_.end());
    return out;
}

void Log::say(const char* fmt, ...)
{
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    line(b);
}

std::string log_path(const std::string& data, int64_t unix_s, const std::string& serial)
{
    std::vector<std::string> units;
    unit_serials(data, units, nullptr);
    return path_join(path_join(data, "logs"), utc_date(unix_s) + "-" + log_tag(serial, units) + ".log");
}

bool log_marked(const std::string& path)
{
    FILE* f = open_file(path, "rb");
    if (!f)
        return false;
    char b[128] = {};
    bool got = fgets(b, sizeof b, f) != nullptr;
    fclose(f);
    std::string l = got ? b : "";
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
        l.pop_back();
    return l == kLogMark;
}

}
