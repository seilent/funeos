#include "switchset.h"

#include <algorithm>

#include "../lib/util.h"
#include "steps.h"

namespace fd {

namespace {

struct ActName {
    uint8_t bit;
    const char* name;
};

const ActName kActs[] = {{kSwLock, "lock"}, {kSwWireless, "wireless"}, {kSwLowPower, "lowpower"}};

struct LockName {
    uint8_t bit;
    const char* name;
};

const LockName kLocks[] = {{kLockTouch, "touch"},
                           {kLockVolume, "volume"},
                           {kLockMedia, "media"},
                           {kLockPower, "power"},
                           {kLockOther, "other"}};

struct SavedKey {
    PKey key;
    const char* name;
};

const SavedKey kSavedKeys[] = {{PKey::WifiRadio, "wifi"},     {PKey::BtRadio, "bt"},
                               {PKey::ScreenOff, "screen"},   {PKey::Brightness, "bright"},
                               {PKey::SaverMode, "saver"},    {PKey::FetchLyrics, "lyrics"},
                               {PKey::FetchArt, "art"},       {PKey::ArtistPhoto, "photo"}};

static_assert(sizeof kSavedKeys / sizeof kSavedKeys[0] == size_t(PKey::Count), "every overlay key has a saved name");

void saved_set(PKey k, Prefs& p, int v)
{
    switch (k) {
    case PKey::WifiRadio:
        p.wifi_radio = v != 0;
        break;
    case PKey::BtRadio:
        p.bt_radio = v != 0;
        break;
    case PKey::ScreenOff:
        p.screen_off_s = step_nearest(token_steps(tok::settings_screenOffSteps), v);
        break;
    case PKey::Brightness:
        p.brightness = step_nearest(token_steps(tok::settings_brightnessSteps), v);
        break;
    case PKey::SaverMode:
        p.saver_mode = v == int(SaverMode::Charge) ? SaverMode::Charge : v == int(SaverMode::On) ? SaverMode::On
                                                                                                   : SaverMode::Off;
        break;
    case PKey::FetchLyrics:
        p.fetch_lyrics = v != 0;
        break;
    case PKey::FetchArt:
        p.fetch_art = v != 0;
        break;
    case PKey::ArtistPhoto:
        p.artist_photo = v != 0;
        break;
    default:
        break;
    }
}

int low_screen(int s)
{
    std::vector<int> steps = token_steps(tok::settings_screenOffSteps);
    steps.erase(std::remove(steps.begin(), steps.end(), 0), steps.end());
    return step_nearest(steps, s);
}

std::vector<std::string> words(const std::string& s)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= s.size()) {
        size_t c = s.find(',', at);
        std::string w = trim(std::string_view(s).substr(at, c == std::string::npos ? std::string::npos : c - at));
        if (!w.empty())
            out.push_back(w);
        if (c == std::string::npos)
            break;
        at = c + 1;
    }
    return out;
}

uint8_t acts_of(const std::string& s)
{
    uint8_t m = 0;
    for (const std::string& w : words(s))
        for (const ActName& a : kActs)
            if (w == a.name)
                m |= a.bit;
    return m;
}

uint8_t lock_of_text(const std::string& s)
{
    uint8_t m = 0;
    for (const std::string& w : words(s))
        for (const LockName& l : kLocks)
            if (w == l.name)
                m |= l.bit;
    return m;
}

int number(const std::map<std::string, std::string>& m, const std::string& key, int def, int lo, int hi)
{
    auto it = m.find(key);
    int n = 0;
    if (it == m.end() || !parse_int(trim(it->second), n))
        return def;
    return std::clamp(n, lo, hi);
}

bool flag(const std::map<std::string, std::string>& m, const std::string& key, bool def)
{
    auto it = m.find(key);
    if (it == m.end())
        return def;
    std::string v = trim(it->second);
    return v == "on" ? true : v == "off" ? false : def;
}

std::string text_of(const std::map<std::string, std::string>& m, const std::string& key)
{
    auto it = m.find(key);
    return it == m.end() ? std::string() : trim(it->second);
}

bool switch_name_ok(const std::string& name)
{
    if (name.empty() || name.size() > 20)
        return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' ||
               c == '_';
    });
}

const SwSaved* switch_saved(const SwitchCfg& c, const std::string& name)
{
    for (const SwSaved& s : c.saved)
        if (s.name == name)
            return &s;
    return nullptr;
}

}

SwitchCfg parse_switch(const std::string& text)
{
    SwitchCfg c;
    std::map<std::string, std::string> m = ini_map(text);
    if (m.empty())
        return c;
    c.held.acts = m.count("switchHeld") ? acts_of(text_of(m, "switchHeld")) : c.held.acts;
    c.held.saved = text_of(m, "switchHeldSaved");
    c.free.acts = acts_of(text_of(m, "switchFree"));
    c.free.saved = text_of(m, "switchFreeSaved");
    c.lock = lock_of_text(text_of(m, "lockSet"));
    c.low.screen_off_s = low_screen(number(m, "lowScreenOff", c.low.screen_off_s, 1, 3600));
    c.low.brightness =
        step_nearest(token_steps(tok::settings_brightnessSteps), number(m, "lowBrightness", c.low.brightness, 1, 100));
    c.low.cpu = number(m, "lowCpu", c.low.cpu, 0, kCpuCapSteps);
    c.low.saver_off = flag(m, "lowSaver", c.low.saver_off);
    c.low.fetch_off = flag(m, "lowFetchOff", c.low.fetch_off);
    for (size_t i = 0; i < kSwSavedMax; i++) {
        std::string pre = "saved" + std::to_string(i);
        SwSaved s;
        s.name = text_of(m, pre + "Name");
        if (!switch_name_ok(s.name))
            continue;
        Prefs v;
        for (const SavedKey& k : kSavedKeys) {
            std::string key = pre + "." + k.name;
            int n = number(m, key, -1, -1, 1 << 20);
            if (n < 0)
                continue;
            saved_set(k.key, v, n);
            s.ov.put(k.key, v);
        }
        if (s.ov.any())
            c.saved.push_back(s);
    }
    return c;
}

SwitchPlan switch_plan(const SwitchCfg& c, bool held, const Prefs& base)
{
    const SwPos& pos = held ? c.held : c.free;
    SwitchPlan pl;
    if (pos.acts & kSwWireless) {
        Prefs v;
        v.wifi_radio = false;
        v.bt_radio = false;
        pl.ov.put(PKey::WifiRadio, v);
        pl.ov.put(PKey::BtRadio, v);
    }
    if (pos.acts & kSwLowPower) {
        Prefs v;
        v.screen_off_s = base.screen_off_s > 0 ? std::min(base.screen_off_s, c.low.screen_off_s) : c.low.screen_off_s;
        v.brightness = std::min(base.brightness, c.low.brightness);
        pl.ov.put(PKey::ScreenOff, v);
        pl.ov.put(PKey::Brightness, v);
        if (c.low.saver_off) {
            v.saver_mode = SaverMode::Off;
            pl.ov.put(PKey::SaverMode, v);
        }
        if (c.low.fetch_off) {
            v.fetch_lyrics = v.fetch_art = v.artist_photo = false;
            pl.ov.put(PKey::FetchLyrics, v);
            pl.ov.put(PKey::FetchArt, v);
            pl.ov.put(PKey::ArtistPhoto, v);
        }
        pl.cpu = c.low.cpu;
    }
    if (const SwSaved* s = pos.saved.empty() ? nullptr : switch_saved(c, pos.saved))
        for (size_t k = 0; k < size_t(PKey::Count); k++)
            if (s->ov.has(PKey(k)))
                pl.ov.put(PKey(k), s->ov.vals);
    return pl;
}

void SwitchStore::load()
{
    std::vector<uint8_t> in;
    bool got = read_file(path(), in, 1u << 14);
    c_ = got ? parse_switch(std::string(in.begin(), in.end())) : SwitchCfg{};
}

}
