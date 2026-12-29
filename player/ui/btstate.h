#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../bt/core.h"
#include "../gfx/canvas.h"
#include "../lib/thumbs.h"

namespace fd {

class BtSend;

struct BtPhone {
    bool connected = false, active = false, player = false, has_shuffle = false, has_repeat = false;
    std::string path, address, name, app, title, artist, album, status, shuffle = "off", repeat = "off", img;
    uint32_t track = 0, tracks = 0, duration = 0, position = 0, psm = 0;
    int64_t position_at = 0;

    bool playing() const { return status == "playing"; }
    int64_t position_ms(int64_t now) const;
    bool operator==(const BtPhone& o) const;
    bool operator!=(const BtPhone& o) const { return !(*this == o); }
};

struct PhoneArt {
    uint32_t serial = 0, gen = 0;
    std::string address, handle;
    Image np, np_row, saver;
    std::vector<uint8_t> jpg;
    uint32_t crc = 0;
    int w = 0, h = 0;

    bool matches(const std::string& addr, const std::string& img) const
    {
        return serial && !np.mem.empty() && address == addr && handle == img;
    }
    const Image& cover() const { return kNpThumbs && np_bottom() ? np_row : np; }
    bool matches(const BtPhone& p) const { return matches(p.address, p.img); }
};

constexpr int64_t kBtFreshMs = 5000, kBtTurnMs = 25000;
inline constexpr const char* kPlayTo = "play to it";
inline constexpr const char* kPlayFrom = "play from it";

enum class BtApp { Named, Skipped, Unnamed };

const BtDevice* bt_device(const BtModel& m, const std::string& path);
const BtDevice* bt_connected(const BtModel& m, bool scope = true);
const BtDevice* bt_audio_peer(const BtModel& m);
bool bt_audio_sink(const BtDevice& d);
BtPhone bt_phone(const BtModel& m, bool scope = true);
bool bt_down(const BtModel& m, bool present, bool lost);
int bt_seconds(const BtModel& m, int64_t now);
std::string bt_link_word(const BtDevice& d, bool playing);
std::string bt_home_sub(const BtModel& m, bool present, bool lost, int64_t now, bool scope = true);
std::string bt_address(const std::string& path);
std::string bt_path(const std::string& address);
void bt_phone_set(BtSend& s, const std::string& prop, const std::string& value, const std::string& target = "");
bool bt_shuffle_on(const std::string& v);
int bt_repeat_mode(const std::string& v);
BtApp bt_app(const std::string& name);

}
