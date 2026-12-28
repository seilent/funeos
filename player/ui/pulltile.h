#pragma once
#include <array>
#include <cstdint>
#include <iterator>
#include <string_view>

namespace fd {

struct PullIcon {
    const char* word;
    std::array<const char*, 3> part;
};

inline constexpr PullIcon kPullIcons[] = {
    {"bluetooth", {"bluetooth"}},
    {"wi-fi", {"wifiDot", "wifiArc1", "wifiArc2"}},
    {"airplane", {"airplane"}},
    {"battery", {"battery"}},
    {"bolt", {"bolt"}},
    {"moon", {"moon"}},
    {"sliders", {"sliders"}},
    {"headphones", {"phones"}},
    {"speaker", {"speaker", "speakerWaves"}},
    {"shuffle", {"shuffle"}},
    {"repeat", {"repeat"}},
    {"heart", {"heart"}},
    {"lock", {"lock"}},
    {"search", {"searchRing", "searchHandle"}},
    {"gear", {"gear"}},
    {"plug", {"plug"}},
    {"disc", {"disc"}},
    {"home", {"home"}},
    {"phone", {"phone"}},
};

constexpr int8_t pull_icon(std::string_view word)
{
    for (size_t i = 0; i < std::size(kPullIcons); i++)
        if (word == kPullIcons[i].word)
            return (int8_t)i;
    return -1;
}

enum class PullFn : int8_t {
    None = -1,
    Bluetooth,
    Wifi,
    Airplane,
    Gain,
    Sleep,
    Eq,
    Crossfeed,
    Shuffle,
    Repeat,
    Favorite,
    LockVolume,
    Search,
    Settings,
    UsbDac,
    Count
};

enum class PullKind : uint8_t { Switch, Sheet, RowSheet, Page };
enum class PullNeed : uint8_t { None, Bluetooth, Wifi, Radios, Gain, Unit, UsbDac };

struct PullTile {
    PullFn fn;
    const char* word;
    const char* id;
    const char* label;
    int8_t icon;
    PullNeed need;
    PullKind kind;
    const char* brief = nullptr;
};

inline constexpr PullTile kPullTiles[] = {
    {PullFn::Bluetooth, "bluetooth", "bluetooth", "bluetooth", pull_icon("bluetooth"), PullNeed::Bluetooth,
     PullKind::Switch, "bt"},
    {PullFn::Wifi, "wi-fi", "wifi", "wi-fi", pull_icon("wi-fi"), PullNeed::Wifi, PullKind::Switch},
    {PullFn::Airplane, "airplane", "airplane", "airplane", pull_icon("airplane"), PullNeed::Radios, PullKind::Switch},
    {PullFn::Gain, "gain", "gain", "gain", -1, PullNeed::Gain, PullKind::RowSheet},
    {PullFn::Sleep, "bedtime", "sleep", "bedtime", -1, PullNeed::None, PullKind::Sheet},
    {PullFn::Eq, "eq", "eq", "eq", pull_icon("sliders"), PullNeed::None, PullKind::Switch},
    {PullFn::Crossfeed, "crossfeed", "crossfeed", "crossfeed", pull_icon("headphones"), PullNeed::None,
     PullKind::RowSheet},
    {PullFn::Shuffle, "shuffle", "shuffle", "shuffle", pull_icon("shuffle"), PullNeed::None, PullKind::Switch},
    {PullFn::Repeat, "repeat", "repeat", "repeat", pull_icon("repeat"), PullNeed::None, PullKind::Switch},
    {PullFn::Favorite, "favorite", "favorite", "favorite", pull_icon("heart"), PullNeed::None, PullKind::Switch},
    {PullFn::LockVolume, "lock volume", "lockvolume", "lock volume", pull_icon("lock"), PullNeed::Unit,
     PullKind::Switch},
    {PullFn::Search, "search", "search", "search", pull_icon("search"), PullNeed::None, PullKind::Page},
    {PullFn::Settings, "settings", "settings", "settings", pull_icon("gear"), PullNeed::None, PullKind::Page},
    {PullFn::UsbDac, "usb dac", "usbdac", "usb dac", pull_icon("plug"), PullNeed::UsbDac, PullKind::Page},
};

constexpr bool pull_tiles_whole()
{
    for (size_t i = 0; i < std::size(kPullTiles); i++)
        if (kPullTiles[i].fn != (PullFn)i || (kPullTiles[i].icon < 0 && kPullTiles[i].kind != PullKind::Sheet &&
                                              kPullTiles[i].kind != PullKind::RowSheet))
            return false;
    return std::size(kPullTiles) == (size_t)PullFn::Count;
}
static_assert(pull_tiles_whole(), "one row per function in its order, each with an icon or a value");

constexpr const PullTile& pull_tile(PullFn f) { return kPullTiles[(size_t)f]; }

constexpr int kPullPlaces = 4;

struct PullTiles {
    std::array<PullFn, kPullPlaces> fn{PullFn::Bluetooth, PullFn::Wifi, PullFn::Gain, PullFn::Sleep};
    std::array<int8_t, kPullPlaces> icon{-1, -1, -1, -1};

    bool fixed() const { return fn != PullTiles{}.fn; }
    bool iconed() const { return icon != PullTiles{}.icon; }
    int place(PullFn f) const
    {
        for (int i = 0; i < kPullPlaces; i++)
            if (f != PullFn::None && fn[(size_t)i] == f)
                return i;
        return -1;
    }
    int icon_of(PullFn f) const
    {
        int at = place(f), i = at < 0 ? -1 : icon[(size_t)at];
        return i < 0 ? pull_tile(f).icon : i;
    }
    bool operator==(const PullTiles& o) const { return fn == o.fn && icon == o.icon; }
};

}
