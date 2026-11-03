#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "settings.h"

namespace fd {

struct RowDesc {
    const char* id = nullptr;
    uint8_t kind = 0;
    bool ini = false;
    std::vector<std::string> values, words;
    int min = 0, max = 0, step = 0;
    std::vector<uint8_t> flags;

    bool has(uint8_t flag) const;
    bool settable() const;
};

struct LiveRow {
    int pivot;
    RowDesc d;
    std::string title, value;
};

RowDesc row_desc(SettingsPage::Key k, BtRole role);
std::vector<int> row_steps(SettingsPage::Key k);
std::string row_upper(std::string s);
std::string row_minutes(int s);

}
