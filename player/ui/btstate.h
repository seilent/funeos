#pragma once
#include <cstdint>
#include <string>

#include "../bt/core.h"

namespace fd {

struct BtPhone {
    bool connected = false, active = false;
    std::string path, name, title, artist, album, status, shuffle = "off", repeat = "off";
    uint32_t track = 0, tracks = 0, duration = 0, position = 0;
    int64_t position_at = 0;

    bool playing() const { return status == "playing"; }
    int64_t position_ms(int64_t now) const;
    bool operator==(const BtPhone& o) const;
    bool operator!=(const BtPhone& o) const { return !(*this == o); }
};

const BtDevice* bt_device(const BtModel& m, const std::string& path);
const BtDevice* bt_connected(const BtModel& m, bool scope = true);
bool bt_headset(const BtDevice& d);
bool bt_audio_sink(const BtDevice& d);
BtPhone bt_phone(const BtModel& m, bool scope = true);
bool bt_down(const BtModel& m, bool present, bool lost);
bool bt_blocks_suspend(const BtModel& m);
int bt_seconds(const BtModel& m, int64_t now);
std::string bt_home_sub(const BtModel& m, bool present, bool lost, int64_t now, bool scope = true);
std::string bt_address(const std::string& path);
std::string bt_path(const std::string& address);

}
