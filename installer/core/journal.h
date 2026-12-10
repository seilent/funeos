#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd::inst {

class Log;

constexpr const char* kJournalFile = "journal.txt";
constexpr const char* kA30Pending = "a30-pending";

struct PartState {
    std::string part, step, word, sha;
    bool open = false;
};

bool stamp_form(const std::string& v);
bool journal_key_ok(const std::string& key);
std::string clean_text(const std::string& text, const char* put, const std::string& keep);
std::string shown_text(const std::string& text, bool lines);
std::string journal_shown(const std::string& text);
bool journal_closes(const std::string& key);
std::string unit_dir(const std::string& data, const std::string& serial);
std::string default_folder(const std::string& serial);
bool holds_other(const std::string& folder, const std::string& key, std::string* unread = nullptr);

class Journal {
public:
    bool open(const std::string& path, std::string& why, bool write = true);
    const std::string& path() const { return path_; }
    bool add(const std::string& key, const std::string& value = "");
    bool start(const std::string& kind, const std::string& run, int64_t at);
    bool flow_open() const;
    std::string flow() const;
    bool has(const std::string& key) const;
    bool later(const std::string& key, const std::string& than) const;
    std::string get(const std::string& key) const;
    std::string kept(const std::string& key) const;
    std::vector<PartState> part_states() const;
    bool merge(const Journal& pending);
    bool bind_unit(const std::string& key, std::string& why);
    bool set_folder(const std::string& folder);
    const std::string& folder() const { return folder_; }
    bool copy() const;
    bool load_copy(const std::string& folder, const std::string& key, std::string& why, bool* damaged = nullptr);
    const std::vector<std::pair<std::string, std::string>>& lines() const { return lines_; }
    const std::string& last_error() const { return err_; }
    bool broken() const { return broken_; }
    void set_log(Log* log) { log_ = log; }

private:
    int parse(const std::string& text, std::string& bad);
    std::string text() const;

    std::string path_, folder_, err_, unit_;
    std::vector<std::pair<std::string, std::string>> lines_;
    size_t flow_at_ = 0;
    bool has_flow_ = false, broken_ = false;
    Log* log_ = nullptr;
    mutable std::string copy_said_;
};

bool journal_unlock_running(const Journal& j);
bool journal_lock_running(const Journal& j);
bool journal_broken(const Journal& j);
bool journal_wrote_funeos(const Journal& j);
bool journal_keeps_release(const Journal& j);
int64_t journal_time(const std::string& v);
std::vector<std::string> journal_begun(const Journal& j);
bool journal_rolling(const Journal& j);

}
