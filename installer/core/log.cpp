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

bool renamed(const std::string& from, const std::string& to, bool ok)
{
    return ok || (path_missing(from) && !path_missing(to));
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
    if (!grew_ || scrub_file(path_, "", why))
        return;
    f_ = open_append(path_);
    line("log " + name_of(path_) + " was not scrubbed again (" + why + ")");
    if (f_)
        fclose(f_);
}

bool Log::open(const std::string& path)
{
    std::string was = path_, dir = dir_of(path), data = dir_of(dir), why, use = path;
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
    if (!was.empty() && (was != path || grew_) && !scrub_file(was, "", why))
        line("log " + name_of(was) + " was not scrubbed again (" + why + ")");
    bool made = path_missing(use), marked = !made && log_marked(use);
    if (!made && (!marked || unfinished(use)) && !scrub_file(use, "", why)) {
        if (marked) {
            line("log " + name_of(path) + " was not scrubbed again (" + why + "), so this run appends to it");
        } else {
            std::string base = use.substr(0, use.size() - 4);
            for (int i = 2; i <= kSeqMax && !path_missing(use); i++)
                use = base + "." + std::to_string(i) + ".log";
            if (!path_missing(use)) {
                line("log " + name_of(path) + " was not scrubbed (" + why + "), and no free name is left beside it");
                return false;
            }
            line("log " + name_of(path) + " was not scrubbed (" + why + "), so this run writes " + name_of(use));
            made = true;
        }
    }
    f_ = open_append(use);
    if (!f_)
        return false;
    path_ = use;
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
    if (!list_dir(dir, names))
        return;
    if (!unit_serials(dir_of(dir), units, &unread))
        line(unread);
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
        if (old) {
            std::string base = n.substr(0, 11) + log_tag(none ? "" : tag, units), from = path_join(dir, n);
            bool moved = false;
            for (int i = 1; !moved && i <= kSeqMax; i++) {
                at = base + (i == 1 ? "" : "." + std::to_string(i)) + ".log";
                std::string to = path_join(dir, at);
                moved = renamed(from, to, rename_new(from, to));
                if (!moved && same_inode(from, to)) {
                    moved = remove_file(from);
                    if (moved)
                        line("log " + n + " was a second name of " + at + ", so that name was dropped");
                    break;
                }
                if (!moved && path_missing(to))
                    break;
            }
            if (!moved) {
                line("log " + n + " was not renamed to " + base + ".log");
                if (!scrub_file(from, none ? "" : tag, why))
                    line("log " + n + " was not scrubbed (" + why + ")");
                continue;
            }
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
            bool moved = false;
            for (int i = seq; !moved && i <= kSeqMax; i++) {
                to = path_join(dir, n.substr(0, 11) + now + (i == 1 ? "" : "." + std::to_string(i)) + ".log");
                moved = renamed(from, to, rename_new(from, to));
                if (!moved && path_missing(to))
                    break;
            }
            if (!moved)
                line("log " + n + " was not renamed to " + name_of(to));
            for (const char* m : {".part", ".redo"})
                if (moved && file_exists(from + m) && !rename_file(from + m, to + m))
                    line("log " + n + m + " was not renamed to " + name_of(to) + m);
        }
    }
}

bool Log::scrub_file(const std::string& path, const std::string& key, std::string& why)
{
    why = "it did not read";
    FILE* in = open_read(path);
    if (!in)
        return false;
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
    seed_keys(s);
    bool ok = !ferror(in) && seek_file(in, 0), made = false, head = true;
    if (ok) {
        why = "it did not write";
        FILE* out = open_owner(tmp);
        Scrub sc = scrub_make(s);
        made = out != nullptr;
        ok = made && fprintf(out, "%s\n", kLogMark) > 0;
        while (ok && read_line(in, l)) {
            if (!head || l != kLogMark)
                ok = fputs((scrubbed(l, sc) + "\n").c_str(), out) >= 0;
            head = false;
        }
        if (ok && ferror(in)) {
            ok = false;
            why = "it did not read";
        }
        ok = made && flush_file(out) && ok;
        ok = made && fclose(out) == 0 && ok;
    }
    fclose(in);
    ok = ok && renamed(tmp, path, rename_file(tmp, path));
    if (!ok && made)
        remove_file(tmp);
    if (ok && file_exists(path + ".redo"))
        remove_file(path + ".redo");
    else if (!ok && log_marked(path))
        write_file(path + ".redo", "", true);
    return ok;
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
    bool unmarked = f_ && !grew_ && !write_file(path_ + ".redo", "", true);
    grew_ = true;
    scrub_ = scrub_make(seed_);
    for (std::string& l : kept_)
        l = scrubbed(l, scrub_);
    for (std::string& l : tail_)
        l = scrubbed(l, scrub_);
    if (unmarked)
        line("log " + name_of(path_) + ".redo was not written");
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
