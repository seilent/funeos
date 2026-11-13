#pragma once
#include <string>
#include <vector>

namespace fd {

enum class DataTag { User, Device, Secret, State, Keep };

struct DataKey {
    const char* name;
    DataTag tag;
    bool board = false;
    bool loud = false;
    bool live = false;
};

struct DataPath {
    const char* pattern;
    DataTag tag;
    bool live = false;
    bool tar = false;
};

constexpr int kDataTableVersion = 1;

const std::vector<DataKey>& data_keys();
const std::vector<DataPath>& data_paths();
const std::vector<const char*>& data_never();
const DataKey* data_key(const std::string& name);
bool data_key_is(const std::string& name, DataTag tag);
std::vector<std::string> data_keys_tagged(DataTag tag);
std::vector<std::string> data_keys_board();
std::vector<std::string> data_keys_loud();
bool data_path_matches(const char* pattern, const std::string& rel);
int data_path_rank(const char* pattern);
const DataPath* data_path_of(const std::string& rel);
bool data_path_never(const std::string& rel);
DataTag data_path_tag(const std::string& rel);
const char* data_tag_word(DataTag t);
std::string data_table_text();

}
