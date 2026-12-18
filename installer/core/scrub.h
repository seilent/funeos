#pragma once
#include <string>
#include <utility>
#include <vector>

namespace fd::inst {

class Journal;

constexpr const char* kReleaseLog = "release folder ";
constexpr const char* kSetLog = "set folder ";
constexpr const char* kLogMark = "funeos-install log, with user names, folders and player serials masked";
constexpr const char* kNoUnitTag = "no player";

struct Scrub {
    std::vector<std::pair<std::string, std::string>> serials, folders;
    std::vector<std::string> users;
    size_t below = 0;
};

struct ScrubSeed {
    std::vector<std::string> keys, backups, releases;
    std::string data;
};

Scrub scrub_make(const ScrubSeed& in);
std::string scrubbed(const std::string& line, const Scrub& s);
std::string scrubbed_name(const std::string& name, const Scrub& s);
std::string logmask(const std::string& line);
void serial_words(const std::string& l, std::vector<std::string>& keys, const std::string& data);
bool folder_line(const std::string& l, const char* key, std::string& dir);
bool stale_folder(const std::string& l, std::string& dir);
void seed_line(const std::string& key, const std::string& value, ScrubSeed& s);
void seed_journal(const Journal& j, ScrubSeed& s);
void seed_keys(ScrubSeed& s);
std::string scrub_clean(const std::string& s);
size_t stamp_end(const std::string& l);
bool marked(const std::string& l, const char* key);
bool hex32(const std::string& s);
std::string log_tag(const std::string& key, const std::vector<std::string>& units);
std::string name_tag(const std::string& name, int* seq = nullptr);

}
