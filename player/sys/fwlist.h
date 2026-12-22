#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd {

constexpr int kFwEntries = 4096;
constexpr int kFwIdentify = 32;
constexpr int64_t kFwBudgetMs = 5000;
constexpr int64_t kFwWalkMs = 3000;
constexpr const char* kSettingsBack = "some settings may reset";
constexpr const char* kImageTest = "it will install only if it has a recovery menu";
constexpr const char* kNoRecordBody = "no safe version to fall back to";
constexpr const char* kNoWayBack = "no way back after this update";
constexpr const char* kSameRunning = "same as the running firmware";

enum class FwClass : uint8_t { Signed, UnknownKey, Unsigned, Hidden, Unread };
enum class FwHide : uint8_t { None, Old, NoCardfw, Board, NoForm, Disagree };

struct FwImage {
    std::string path, name, version, build, key, title, folder, pin_version, word, changes, kept, nokeep, allow;
    FwClass cls = FwClass::Unread;
    FwHide hide = FwHide::None;
    uint32_t seq = 0;
    int64_t size = -1, mtime = -1, kept_size = -1, kept_mtime = -1;
    bool older = false, test = false, id = false, cardfw = false, rescue = false;
    bool root = false, known = false, running = false, damaged = false, update = false, package = false;
    bool lines_bad = false, back = false, skipped = false;
};

struct FwRecord {
    std::string board, card, twin, md5, build;
};

struct FwWalk {
    std::vector<FwImage> found, packages;
    std::string root, update_path;
    int entries = 0;
    bool capped = false, timed = false, update = false;
};

struct FwList {
    std::vector<FwImage> rows;
    FwImage recovery;
    int not_listed = 0, not_read = 0;
    bool capped = false, timed = false, walk_timed = false, cut = false, update = false, record = false;
    bool pkg_cut = false, recovery_row = false, recovery_hidden = false, update_ours = false, k_bad = false;
    bool busy = false, images = true, image_off = false;
};

struct FwChange {
    std::string version;
    std::vector<std::string> lines;
};

struct FwQuiet {
    std::string word, version;
    uint32_t seq = 0;
    bool mark = false;
    std::string keep;
};

struct FwRefused {
    std::string build, word;
    uint32_t seq = 0;
};

struct FwMark {
    std::string name, sha;
    uint32_t seq = 0;
};

struct FwLineCtx {
    std::string card, image, paged, running;
    bool k_damaged = false, package = false;
};

using FwClock = int64_t (*)();

bool fw_hex32(const std::string& s);

inline bool fw_name_char(char c) { return isalnum((unsigned char)c) || c == '.' || c == '_' || c == '+' || c == '-'; }

inline bool fw_name_ok(const std::string& s)
{
    if (s.empty() || s[0] == '.' || s[0] == '-' || s.find("..") != std::string::npos)
        return false;
    return std::all_of(s.begin(), s.end(), fw_name_char);
}

inline bool fw_plain(const std::string& s)
{
    return std::none_of(s.begin(), s.end(), [](char c) { return (unsigned char)c < 0x20 || c == 0x7f; });
}

std::string fw_name(const std::string& claim, const std::string& build, const std::string& md5);
std::string fw_shown(const std::string& claim, const std::string& build, const std::string& file);
bool fw_record(const std::string& text, const std::string& board, FwRecord& out);
FwWalk fw_walk(const std::string& card, const char* board, int max_entries, int64_t budget_ms, FwClock now,
               bool images = true);
void fw_newest(std::vector<FwImage>& found);
std::string fw_list_line(const FwImage& m);
bool fw_list_read(const std::string& line, FwImage& m);
std::vector<FwImage> fw_order(std::vector<FwImage> imgs, const std::string& running, const FwRecord* k);
const char* fw_word(const FwImage& m);
std::string fw_value(const FwImage& m);
std::string fw_title(const FwImage& m);
std::pair<std::string, std::string> fw_body(const FwImage& m, const std::string& k, bool record);
bool fw_ours(const FwImage& m);
std::vector<FwImage> fw_candidates(const std::string& card, const FwWalk& w, const FwRecord* k, bool root_k, FwList& L);
void fw_collect(FwList& L, const std::vector<FwImage>& got, const FwRecord* k, const std::string& running, int64_t ksize);
bool fw_own_player(const std::string& exe, bool safe);
std::string fw_line(const FwList& L, const FwLineCtx& c);
std::string fw_handoff(const FwImage& m);
std::string fw_keep_handoff(const FwImage& m);
bool fw_pl_read(const std::string& line, FwImage& m);
std::pair<std::string, std::string> fw_pl_result(const std::string& line, int battery_min, bool back = false,
                                                 const std::string& left = "");
void fw_packages(FwList& L, std::vector<FwImage> got, uint32_t left, uint32_t running);
std::string fw_pl_why(const std::string& word, const std::string& pin);
std::string fw_pl_handoff(const FwImage& m, uint64_t need, bool quiet = false);
bool fw_pl_install(const std::string& line);
std::vector<FwChange> fw_changes(const std::string& text);
std::vector<FwChange> fw_changes_since(const std::string& text, const std::string& running);
std::vector<FwChange> fw_news(const std::string& notes, const std::string& image, size_t most);
bool fw_quiet_line(const std::string& line, FwQuiet& q);
bool fw_pl_line(const std::string& line, FwQuiet& q);
bool fw_quiet_mark(const std::string& text, FwQuiet& q);
bool fw_refusal(const std::string& word);
bool fw_fixable(const std::string& word);
bool fw_refused(const std::string& line, FwRefused& r);
bool fw_picked(const std::string& note, const std::string& version, uint32_t& seq);
bool fw_mark(const std::string& line, FwMark& k);

}
