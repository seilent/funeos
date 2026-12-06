#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "settings.h"
#include "steps.h"

namespace fd {

struct RowDesc {
    const char* id = nullptr;
    uint8_t kind = 0;
    bool ini = false, web = false;
    std::vector<std::string> values, words;
    int min = 0, max = 0, step = 0, draft = -1, role = -1;
    std::vector<uint8_t> flags;

    bool has(uint8_t flag) const;
    bool settable() const;
};

struct LiveRow {
    int pivot;
    RowDesc d;
    std::string title, value;
    SettingsPage::Key key = SettingsPage::Key::None;
};

RowDesc row_desc(SettingsPage::Key k, BtRole role);
RowDesc update_row();
RowDesc minor_updates_row();
std::vector<int> row_steps(SettingsPage::Key k);

}
