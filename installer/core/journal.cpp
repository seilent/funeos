#include "journal.h"

#include "os.h"

namespace fd::inst {

namespace {

constexpr const char* kCopyKeys[] = {"flow", "orientation", "to_fastboot", "unlock_start"};

std::string first_word(const std::string& s) { return s.substr(0, s.find(' ')); }

std::string whole_lines(const std::string& text)
{
    size_t cut = text.rfind('\n');
    return cut == std::string::npos ? "" : text.substr(0, cut + 1);
}

}

std::string journal_shown(const std::string& text)
{
    std::string s;
    for (char c : text)
        if ((unsigned char)c >= 0x20 && c != 0x7f && s.size() < 80)
            s += c;
    return s;
}

bool journal_key_ok(const std::string& key)
{
    if (key.empty() || key.size() > 64)
        return false;
    for (char c : key)
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '_')
            return false;
    return true;
}

bool journal_closes(const std::string& key)
{
    return key == "done" || key == "full_stock_restored" || key == "stop" || key == "handed";
}

bool journal_unlock_running(const Journal& j) { return j.flow_open() && j.later("unlock_start", "unlock_done"); }

bool journal_lock_running(const Journal& j) { return j.flow_open() && j.later("lock_start", "lock_done"); }

int64_t journal_time(const std::string& v)
{
    return v.empty() || v.find_first_not_of("0123456789") != std::string::npos ? 0 : std::stoll(v);
}

std::string unit_dir(const std::string& data, const std::string& serial)
{
    return path_join(path_join(data, "units"), serial);
}

int Journal::parse(const std::string& text, std::string& bad)
{
    lines_.clear();
    has_flow_ = false;
    flow_at_ = 0;
    bad.clear();
    size_t at = 0;
    int n = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            break;
        std::string line = text.substr(at, end - at);
        at = end + 1;
        n++;
        size_t sp = line.find(' ');
        std::string key = line.substr(0, sp), value = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (!journal_key_ok(key)) {
            bad = journal_shown(line);
            return n;
        }
        lines_.push_back({key, value});
        if (key == "flow") {
            flow_at_ = lines_.size() - 1;
            has_flow_ = true;
        }
    }
    return 0;
}

std::string Journal::text() const
{
    std::string t;
    for (const auto& l : lines_)
        t += l.first + (l.second.empty() ? "" : " " + l.second) + "\n";
    return t;
}

bool Journal::open(const std::string& path, std::string& why)
{
    path_ = path;
    folder_.clear();
    err_.clear();
    broken_ = false;
    std::string text, bad;
    parse("", bad);
    if (!read_file(path, text)) {
        if (file_exists(path)) {
            why = "cannot read " + path;
            return false;
        }
        if (!make_dirs(dir_of(path))) {
            why = "cannot make " + dir_of(path);
            return false;
        }
        return true;
    }
    std::string keep = whole_lines(text);
    if (int n = parse(keep, bad)) {
        std::string folder = kept("folder");
        why = "The journal " + path + " line " + std::to_string(n) + " is damaged (" + bad +
              "). Move it away; the next run then loads the copy in " +
              (folder.empty() ? std::string("the backup folder") : folder) + " when there is one.";
        parse("", bad);
        return false;
    }
    if (keep.size() != text.size() && !write_file(path, keep)) {
        why = "cannot repair " + path;
        return false;
    }
    folder_ = kept("folder");
    return true;
}

bool Journal::add(const std::string& key, const std::string& value)
{
    err_.clear();
    if (broken_) {
        err_ = path_ + " failed a write; open it again";
        return false;
    }
    if (!journal_key_ok(key) || value.find_first_of("\r\n") != std::string::npos) {
        err_ = "bad journal line " + key;
        return false;
    }
    std::string line = key + (value.empty() ? "" : " " + value) + "\n";
    if (!append_sync(path_, line)) {
        broken_ = true;
        err_ = "cannot write " + path_;
        return false;
    }
    lines_.push_back({key, value});
    if (key == "flow") {
        flow_at_ = lines_.size() - 1;
        has_flow_ = true;
    }
    for (const char* k : kCopyKeys)
        if (key == k && !folder_.empty() && !copy())
            err_ = "cannot copy the journal to " + folder_;
    return true;
}

bool Journal::start(const std::string& kind, const std::string& run, int64_t at)
{
    return add("flow", kind + " " + run + " " + std::to_string(at));
}

bool Journal::flow_open() const
{
    if (!has_flow_)
        return false;
    for (size_t i = flow_at_ + 1; i < lines_.size(); i++)
        if (journal_closes(lines_[i].first))
            return false;
    return true;
}

std::string Journal::flow() const { return has_flow_ ? first_word(lines_[flow_at_].second) : ""; }

bool Journal::has(const std::string& key) const
{
    if (!has_flow_)
        return false;
    for (size_t i = flow_at_ + 1; i < lines_.size(); i++)
        if (lines_[i].first == key)
            return true;
    return false;
}

bool Journal::later(const std::string& key, const std::string& than) const
{
    if (!has_flow_)
        return false;
    size_t a = 0, b = 0;
    for (size_t i = flow_at_ + 1; i < lines_.size(); i++) {
        if (lines_[i].first == key)
            a = i;
        if (lines_[i].first == than)
            b = i;
    }
    return a > b;
}

std::string Journal::get(const std::string& key) const
{
    std::string v;
    if (!has_flow_)
        return v;
    for (size_t i = flow_at_ + 1; i < lines_.size(); i++)
        if (lines_[i].first == key)
            v = lines_[i].second;
    return v;
}

std::string Journal::kept(const std::string& key) const
{
    std::string v;
    for (const auto& l : lines_)
        if (l.first == key)
            v = l.second;
    return v;
}

bool Journal::bind_unit(const std::string& serial, std::string& why)
{
    std::string mine = kept("unit");
    if (mine == serial && !serial.empty())
        return true;
    if (!mine.empty() || serial.empty()) {
        why = "the journal is for the player " + mine + ", not " + serial;
        return false;
    }
    if (!add("unit", serial)) {
        why = err_;
        return false;
    }
    return true;
}

bool Journal::set_folder(const std::string& folder)
{
    if (folder.empty() || !add("folder", folder))
        return false;
    folder_ = folder;
    return copy();
}

bool Journal::copy() const
{
    if (folder_.empty() || !make_dirs(folder_))
        return false;
    return write_file(path_join(folder_, kJournalFile), text());
}

bool Journal::load_copy(const std::string& folder, const std::string& serial, std::string& why, bool* damaged)
{
    if (!lines_.empty()) {
        why = "this computer already has a journal for the player";
        return false;
    }
    std::string text, bad, from = path_join(folder, kJournalFile);
    if (!read_file(from, text)) {
        why = std::string("no ") + kJournalFile + " in " + folder;
        return false;
    }
    std::string keep = whole_lines(text);
    Journal copy;
    int n = copy.parse(keep, bad);
    if (n || keep.size() != text.size()) {
        std::string what = n ? "line " + std::to_string(n) + ": " + bad : std::string("cut short");
        why = "The journal copy " + from + " is damaged (" + what + "). Move it away to run without it.";
        if (damaged)
            *damaged = true;
        return false;
    }
    if (serial.empty() || copy.kept("unit") != serial) {
        why = "the journal in " + folder + " is for the player " + copy.kept("unit") + ", not " + serial;
        return false;
    }
    if (!make_dirs(dir_of(path_)) || !write_file(path_, keep)) {
        why = "cannot write " + path_;
        return false;
    }
    parse(keep, bad);
    folder_ = folder;
    return true;
}

}
