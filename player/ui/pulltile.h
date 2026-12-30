#pragma once
#include <array>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <utility>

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
constexpr int kPullCells = (int)std::size(kPullIcons) + 1;
static_assert((int)PullFn::Count + 1 <= kPullCells, "the editor's grid has a cell for every function and for none");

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
        return i >= 0 ? i : f == PullFn::None ? -1 : pull_tile(f).icon;
    }
    bool operator==(const PullTiles& o) const { return fn == o.fn && icon == o.icon; }
};

inline PullTiles pull_placed(const PullTiles& t, uint32_t offered)
{
    if (t.fixed())
        return t;
    PullTiles p;
    p.fn.fill(PullFn::None);
    size_t n = 0;
    for (size_t i = 0; i < t.fn.size(); i++)
        if (offered >> (int)t.fn[i] & 1) {
            p.fn[n] = t.fn[i];
            p.icon[n++] = t.icon[i];
        }
    return p;
}

inline PullTiles pull_stored(PullTiles p, uint32_t offered, const PullTiles& was)
{
    PullTiles d;
    std::array<PullFn, kPullPlaces> seen = p.fn;
    for (PullFn& f : seen)
        if (f != PullFn::None && !(offered >> (int)f & 1))
            f = PullFn::None;
    if (seen == pull_placed(d, offered).fn) {
        for (size_t i = 0; i < d.fn.size(); i++) {
            const PullTiles& from = p.place(d.fn[i]) >= 0 ? p : was;
            if (int at = from.place(d.fn[i]); at >= 0)
                d.icon[i] = from.icon[(size_t)at];
        }
        return d;
    }
    for (size_t i = 0; i < was.fn.size(); i++) {
        PullFn f = was.fn[i];
        if (f == PullFn::None || (offered >> (int)f & 1) || p.place(f) >= 0)
            continue;
        for (size_t k = p.fn.size(); k-- > 0;)
            if (p.fn[k] == PullFn::None) {
                p.fn[k] = f;
                p.icon[k] = was.icon[i];
                break;
            }
    }
    return p;
}

inline PullTiles pull_picked(PullTiles p, int at, PullFn f)
{
    int was = p.place(f);
    if (was == at)
        return p;
    if (was >= 0) {
        std::swap(p.fn[(size_t)was], p.fn[(size_t)at]);
        std::swap(p.icon[(size_t)was], p.icon[(size_t)at]);
        return p;
    }
    p.fn[(size_t)at] = f;
    p.icon[(size_t)at] = -1;
    return p;
}

}
