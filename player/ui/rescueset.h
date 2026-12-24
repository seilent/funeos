#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum class SetRule : uint8_t { Any, Lower };
enum class SetWords : uint8_t { Percent, Minutes, Number };
enum class SetLaw : uint8_t { None, Ok, Old };

struct SetSpec {
    const char* key;
    const char* title;
    const char* steps;
    int def;
    SetRule rule;
    SetWords words;
    const char* law_key = nullptr;
    const char* law_value = nullptr;
    std::vector<const char*> covered{};
    bool wrap = false;
};

struct SetRead {
    int value = 0;
    SetLaw law = SetLaw::None;
    bool covered = false;
    bool usable() const { return law != SetLaw::Old || !covered; }
};

constexpr size_t kSetFileMax = 1u << 16;

const std::vector<SetSpec>& rescueset_specs();
const SetSpec* rescueset_spec(const std::string& key);
std::vector<int> rescueset_steps(const SetSpec& s);
SetRead rescueset_read(const std::string& text, const SetSpec& s);
std::string rescueset_load(const std::string& path);
std::string rescueset_word(const SetSpec& s, int v);
const char* rescueset_rule_word(SetRule r);
std::string rescueset_line(const SetSpec& s);

}
