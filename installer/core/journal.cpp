#include "journal.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <sstream>
#include <system_error>

#include "backup.h"
#include "log.h"
#include "ops.h"
#include "os.h"
#include "unit.h"

namespace fd::inst {

namespace {

constexpr const char* kA105CopyKeys[] = {"flow", "orientation", "to_fastboot", "unlock_start"};
constexpr const char* kA30CopyKeys[] = {"flow", "unit", "model", "stock", "backup", "before", "try", "write",
                                        "rollback", "done", "stop"};
constexpr const char* kDX160CopyKeys[] = {"flow", "unit", "stock", "recovery", "keep", "before", "try", "write",
                                          "rollback", "done", "stop"};
constexpr const char* kM500CopyKeys[] = {"flow", "unit", "model", "fw", "android_slot", "hiby_slot", "fb_slot",
                                         "switch", "write", "pushed", "apply", "apply_failed", "done", "stop"};
constexpr const char* kPendingKeys[] = {"release", "series", "serial", "expect", "asked", "battery"};

std::string first_word(const std::string& s) { return s.substr(0, s.find(' ')); }

bool value_ok(const std::string& key, const std::string& value) { return key != "backup_sub" || stamp_form(value); }

bool copy_key(const std::string& unit, const std::string& key)
{
    if (unit.empty())
        return false;
    auto in = [&](const auto& keys) { return std::find(std::begin(keys), std::end(keys), key) != std::end(keys); };
    if (!key_cid(unit).empty())
        return in(kA30CopyKeys);
    if (unit.rfind(kM500Prefix, 0) == 0)
        return in(kM500CopyKeys);
    return unit.rfind(kDX160Prefix, 0) == 0 ? in(kDX160CopyKeys) : in(kA105CopyKeys);
}

bool pending_key(const std::string& key)
{
    for (const char* k : kPendingKeys)
        if (key == k)
            return true;
    return false;
}

std::string whole_lines(const std::string& text)
{
    size_t cut = text.rfind('\n');
    return cut == std::string::npos ? "" : text.substr(0, cut + 1);
}

bool file_lines(const std::string& path, std::vector<std::string>& out, uint64_t max)
{
    std::string text;
    out.clear();
    if (!read_file(path, text, max))
        return path_missing(path);
    if (text.find('\0') != std::string::npos)
        return false;
    out = lines_of(text.compare(0, 3, "\xef\xbb\xbf") == 0 ? text.substr(3) : text);
    return true;
}

bool names_other(const std::vector<std::string>& lines, const std::string& key, const std::string& mine)
{
    for (const std::string& l : lines)
        if (head_word(l) == key && l.substr(std::min(l.size(), key.size() + 1)) != mine)
            return true;
    return false;
}

bool names_key(const std::vector<std::string>& lines, const std::string& key)
{
    for (const std::string& l : lines)
        if (head_word(l) == key)
            return true;
    return false;
}

}

bool stamp_form(const std::string& v)
{
    if (v.size() != 15 || v[8] != '-')
        return false;
    for (size_t i = 0; i < v.size(); i++)
        if (i != 8 && (v[i] < '0' || v[i] > '9'))
            return false;
    return true;
}

std::string clean_text(const std::string& text, const char* put, const std::string& keep)
{
    std::string s;
    for (size_t i = 0; i < text.size();) {
        uint32_t c = 0;
        size_t n = utf8_at(text, i, c);
        bool bad = !n || (c < 0x20 && keep.find((char)c) == std::string::npos) || (c >= 0x7f && c <= 0x9f) ||
                   c == 0x61c || (c >= 0x200b && c <= 0x200f) || (c >= 0x202a && c <= 0x202e) || c == 0x2028 ||
                   c == 0x2029 || (c >= 0x2066 && c <= 0x2069) || c == 0xfeff;
        if (bad)
            s += put;
        else
            s.append(text, i, n);
        i += n ? n : 1;
    }
    return s;
}

std::string shown_text(const std::string& text, bool lines) { return clean_text(text, "", lines ? "\n" : ""); }

std::string journal_shown(const std::string& text)
{
    std::string s = shown_text(text, false);
    size_t cut = std::min<size_t>(s.size(), 80);
    while (cut < s.size() && ((unsigned char)s[cut] & 0xc0) == 0x80)
        cut--;
    return s.substr(0, cut);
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

bool journal_broken(const Journal& j)
{
    for (const PartState& p : j.part_states())
        if (p.open)
            return true;
    return false;
}

bool journal_wrote_funeos(const Journal& j) { return j.has("flash_F") || j.has("fb_write") || j.has("gpt_written"); }

bool journal_keeps_release(const Journal& j)
{
    std::string f = j.flow_open() ? j.flow() : "";
    bool card = j.has("card") && !j.later("card_drop", "card");
    return (f == "install" || f == "reinstall") && (card || journal_wrote_funeos(j));
}

std::vector<std::string> journal_begun(const Journal& j)
{
    std::vector<std::string> out;
    for (const auto& l : j.lines()) {
        std::istringstream in(l.second);
        std::string part, word;
        in >> part >> word;
        if (l.first == "flow")
            out.clear();
        if (l.first == "write" && word == "begin" && std::find(out.begin(), out.end(), part) == out.end())
            out.push_back(part);
    }
    return out;
}

bool journal_rolling(const Journal& j)
{
    bool back = false;
    for (const auto& l : j.lines()) {
        std::istringstream in(l.second);
        std::string part, word;
        in >> part >> word;
        back = l.first != "flow" && (back || (l.first == "rollback" && word == "begin"));
    }
    return back;
}

int64_t journal_time(const std::string& v)
{
    int64_t t = 0;
    auto r = std::from_chars(v.data(), v.data() + v.size(), t);
    return r.ec == std::errc() && r.ptr == v.data() + v.size() && t >= 0 ? t : 0;
}

std::string unit_dir(const std::string& data, const std::string& serial)
{
    return path_join(path_join(data, "units"), serial);
}

std::string default_folder(const std::string& serial)
{
#ifdef _WIN32
    return path_join(path_join(home_dir(), "funeOS backup"), serial);
#else
    return path_join(path_join(home_dir(), "funeos-backup"), serial);
#endif
}

bool holds_other(const std::string& folder, const std::string& key, std::string* unread)
{
    std::vector<std::string> journal, parts, unit, names;
    if (unread)
        unread->clear();
    const char* const files[] = {kJournalFile, "parts.txt", "unit.txt"};
    const uint64_t caps[] = {kRecordMax, kReadMax, kReadMax};
    std::vector<std::string>* const outs[] = {&journal, &parts, &unit};
    for (size_t i = 0; i < std::size(files); i++) {
        std::string path = path_join(folder, files[i]);
        if (!file_lines(path, *outs[i], caps[i])) {
            if (unread)
                *unread = list_dir(folder, names) ? path : folder;
            return true;
        }
    }
    std::string cid = key_cid(key);
    return names_other(journal, "unit", key) || names_other(parts, "serial", key) || names_other(unit, "key", key) ||
           (!cid.empty() ? names_other(unit, "cid", cid) : (names_key(unit, "cid") && !names_key(unit, "key")));
}

int Journal::parse(const std::string& text, std::string& bad)
{
    lines_.clear();
    unit_.clear();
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
        if (!journal_key_ok(key) || !value_ok(key, value)) {
            bad = journal_shown(line);
            return n;
        }
        lines_.push_back({key, value});
        if (key == "unit")
            unit_ = value;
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

bool Journal::open(const std::string& path, std::string& why, bool write)
{
    path_ = path;
    folder_.clear();
    err_.clear();
    broken_ = false;
    std::string text, bad;
    parse("", bad);
    if (!read_file(path, text, kRecordMax)) {
        if (file_exists(path)) {
            why = is_link(path) ? "The installer's progress file " + path +
                                      " is a link. Move it away, then run the installer again."
                                : "cannot read " + path;
            return false;
        }
        if (write && !make_dirs(dir_of(path))) {
            why = "cannot make " + dir_of(path);
            return false;
        }
        return true;
    }
    std::string keep = whole_lines(text);
    if (int n = parse(keep, bad)) {
        std::string folder = kept("folder");
        why = "The installer's progress file " + path + " is damaged at line " + std::to_string(n) + " (" + bad +
              "). Move it away, then run the installer again to use the backup of that file in " +
              (folder.empty() ? std::string("the backup folder") : folder) + ", if there is one.";
        parse("", bad);
        return false;
    }
    if (write && keep.size() != text.size() && !write_file(path, keep, true)) {
        why = "cannot repair " + path;
        return false;
    }
    folder_ = kept("folder");
    if (log_)
        log_->add_folder(folder_);
    return true;
}

bool Journal::add(const std::string& key, const std::string& value)
{
    err_.clear();
    if (broken_) {
        err_ = path_ + " failed a write; open it again";
        return false;
    }
    if (!journal_key_ok(key) || !value_ok(key, value) ||
        value.find_first_of(std::string("\r\n\0", 3)) != std::string::npos) {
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
    if (key == "unit")
        unit_ = value;
    if (copy_key(unit_, key) && !folder_.empty() && !copy())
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

std::vector<PartState> Journal::part_states() const
{
    std::vector<PartState> out;
    for (const auto& l : lines_) {
        if (l.first == "done" || (l.first == "stop" && first_word(l.second) == "rolled_back"))
            for (PartState& p : out)
                p.open = false;
        if (l.first != "write" && l.first != "rollback")
            continue;
        PartState s;
        std::istringstream in(l.second);
        in >> s.part >> s.word >> s.sha;
        s.step = l.first;
        s.open = s.word == "begin" || (s.step == "rollback" && s.word == "differ");
        auto at = std::find_if(out.begin(), out.end(), [&](const PartState& p) { return p.part == s.part; });
        if (at == out.end())
            out.push_back(s);
        else
            *at = s;
    }
    return out;
}

bool Journal::merge(const Journal& pending)
{
    err_.clear();
    std::vector<std::pair<std::string, std::string>> take;
    std::string text;
    for (size_t i = pending.has_flow_ ? pending.flow_at_ + 1 : pending.lines_.size(); i < pending.lines_.size(); i++) {
        const auto& l = pending.lines_[i];
        bool held = l.first == "release" && has("release");
        if (!pending_key(l.first) || held)
            continue;
        take.push_back(l);
        text += l.first + (l.second.empty() ? "" : " " + l.second) + "\n";
    }
    if (text.empty())
        return true;
    if (broken_ || !append_sync(path_, text)) {
        broken_ = true;
        err_ = "cannot write " + path_;
        return false;
    }
    lines_.insert(lines_.end(), take.begin(), take.end());
    return true;
}

bool Journal::bind_unit(const std::string& key, std::string& why)
{
    std::string mine = kept("unit");
    if (mine == key && !key.empty())
        return true;
    if (!mine.empty() || key.empty()) {
        why = "the journal is for the player " + mine + ", not " + key;
        return false;
    }
    if (!add("unit", key)) {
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
    if (log_)
        log_->add_folder(folder_);
    return copy();
}

bool Journal::copy() const
{
    if (folder_.empty())
        return false;
    bool refused = false;
    std::string why, bad;
    if (holds_other(folder_, unit_, &bad))
        why = bad.empty() ? "it holds the backup of another player" : "cannot read " + bad;
    else if (!make_dirs(folder_, true, folder_ == default_folder(unit_) ? Found::Own : Found::Keep, &refused))
        why = refused ? "cannot make the folder owner only" : "cannot make the folder";
    else if (!write_file(path_join(folder_, kJournalFile), text(), true))
        why = std::string("cannot write ") + kJournalFile;
    std::string said = why.empty() ? "" : "journal copy to " + folder_ + " failed: " + why;
    if (!said.empty() && said != copy_said_ && log_)
        log_->line(said);
    copy_said_ = said;
    return why.empty();
}

bool Journal::load_copy(const std::string& folder, const std::string& key, std::string& why, bool* damaged)
{
    if (!lines_.empty()) {
        why = "this computer already has a journal for the player";
        return false;
    }
    std::string text, bad, from = path_join(folder, kJournalFile);
    if (!read_file(from, text, kRecordMax)) {
        why = std::string("no ") + kJournalFile + " in " + folder;
        return false;
    }
    std::string keep = whole_lines(text);
    Journal copy;
    int n = copy.parse(keep, bad);
    if (n || keep.size() != text.size()) {
        std::string what = n ? "line " + std::to_string(n) + ": " + bad : std::string("cut short");
        why = "The backup of the installer's progress in " + from + " is damaged (" + what +
              "). Move it away to go on without it.";
        if (damaged)
            *damaged = true;
        return false;
    }
    if (key.empty() || copy.kept("unit") != key) {
        why = "the journal in " + folder +
              (copy.kept("unit").empty() ? std::string(" names no player") : " is for another player, not " + key);
        return false;
    }
    if (!make_dirs(dir_of(path_)) || !write_file(path_, keep, true)) {
        why = "cannot write " + path_;
        return false;
    }
    parse(keep, bad);
    folder_ = folder;
    if (log_)
        log_->add_folder(folder_);
    return true;
}

}
