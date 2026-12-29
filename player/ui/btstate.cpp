#include "btstate.h"

#include <algorithm>

#include "../bt/bt.h"
#include "../lib/playlog.h"

namespace fd {

int64_t BtPhone::position_ms(int64_t now) const
{
    int64_t p = position;
    if (playing() && position_at > 0 && now > position_at)
        p += now - position_at;
    return duration ? std::min<int64_t>(p, duration) : p;
}

bool BtPhone::operator==(const BtPhone& o) const
{
    return connected == o.connected && active == o.active && player == o.player && path == o.path && address == o.address &&
           name == o.name && app == o.app && title == o.title && artist == o.artist && album == o.album &&
           status == o.status && shuffle == o.shuffle && repeat == o.repeat && has_shuffle == o.has_shuffle &&
           has_repeat == o.has_repeat && img == o.img && track == o.track && tracks == o.tracks &&
           duration == o.duration && position == o.position && psm == o.psm && position_at == o.position_at;
}

const BtDevice* bt_device(const BtModel& m, const std::string& path)
{
    for (const BtDevice& d : m.devices)
        if (d.path == path)
            return &d;
    return nullptr;
}

bool bt_audio_sink(const BtDevice& d) { return bt_sink(d) || ((d.cls >> 8) & 0x1F) == 0x04; }

namespace {

const char* const kSkippedApps[] = {"youtube", "youtube kids"};
const char* const kUnnamedApps[] = {"", "bluetooth player"};

bool other_phone(const BtModel& m, const BtDevice& d)
{
    return m.role == BtRole::Receiver && !m.last_phone.empty() && d.path != m.last_phone;
}

bool app_is(const std::string& name, const char* want)
{
    std::string_view s = play_trim(name);
    size_t i = 0;
    for (; i < s.size() && *want; i++, want++)
        if ((s[i] >= 'A' && s[i] <= 'Z' ? s[i] - 'A' + 'a' : s[i]) != *want)
            return false;
    return i == s.size() && !*want;
}

}

const BtDevice* bt_connected(const BtModel& m, bool scope)
{
    if (m.role == BtRole::Receiver && (!scope || (!m.up && !m.switching)))
        return nullptr;
    for (const BtDevice& d : m.devices)
        if (d.connected && bt_role_peer(m.role, d) && !other_phone(m, d))
            return &d;
    return nullptr;
}

const BtDevice* bt_audio_peer(const BtModel& m)
{
    if (m.role == BtRole::Receiver && !m.up && !m.switching)
        return nullptr;
    for (const BtDevice& d : m.devices) {
        if (!d.connected || !bt_role_peer(m.role, d) || other_phone(m, d))
            continue;
        if (m.role == BtRole::Headphones || d.avrcp)
            return &d;
        for (const BtPcm& c : m.pcms)
            if (c.transport == "A2DP-sink" && c.device == d.path)
                return &d;
        for (const BtPlayer& pl : m.players)
            if (pl.device == d.path)
                return &d;
    }
    return nullptr;
}

BtPhone bt_phone(const BtModel& m, bool scope)
{
    BtPhone p;
    if (m.role != BtRole::Receiver)
        return p;
    const BtDevice* d = bt_connected(m, scope);
    if (!d)
        return p;
    p.connected = true;
    p.path = d->path;
    p.address = d->address;
    p.name = d->alias.empty() ? d->address : d->alias;
    for (const BtPcm& c : m.pcms)
        if (c.transport == "A2DP-sink" && c.running && c.device == d->path)
            p.active = true;
    for (const BtPlayer& pl : m.players)
        if (pl.device == d->path && pl.path == d->player) {
            p.player = true;
            p.app = pl.name;
            p.title = pl.title;
            p.artist = pl.artist;
            p.album = pl.album;
            p.status = pl.status;
            p.img = pl.img;
            p.psm = pl.obex_port;
            p.has_shuffle = !pl.shuffle.empty();
            p.has_repeat = !pl.repeat.empty();
            if (p.has_shuffle)
                p.shuffle = pl.shuffle;
            if (p.has_repeat)
                p.repeat = pl.repeat;
            p.track = pl.track;
            p.tracks = pl.tracks;
            p.duration = pl.duration;
            p.position = pl.position;
            p.position_at = pl.position_at;
            break;
        }
    return p;
}

bool bt_down(const BtModel& m, bool present, bool lost)
{
    return !present || m.safe || m.off || (lost && !m.up && !m.switching && !m.stopped);
}

int bt_seconds(const BtModel& m, int64_t now)
{
    if (m.window == BtWindow::None)
        return 0;
    return (int)std::max<int64_t>(0, (m.window_end - now + 999) / 1000);
}

std::string bt_link_word(const BtDevice& d, bool playing)
{
    if (d.both && d.runs != BtWay::None)
        return d.runs == BtWay::To ? "sending" : "receiving";
    return playing ? "playing" : "connected";
}

std::string bt_home_sub(const BtModel& m, bool present, bool lost, int64_t now, bool scope)
{
    if (!present || (!scope && m.role == BtRole::Receiver))
        return "not connected";
    if (bt_down(m, present, lost))
        return "unavailable";
    if (!m.up && !m.switching && !m.stopped)
        return "starting";
    if (const BtDevice* d = bt_connected(m))
        return d->alias.empty() ? d->address : d->alias;
    if (m.window == BtWindow::Receiver)
        return "pairing " + std::to_string(bt_seconds(m, now));
    if (m.window == BtWindow::Source)
        return "searching " + std::to_string(bt_seconds(m, now));
    return "not connected";
}

std::string bt_address(const std::string& path)
{
    size_t at = path.rfind("/dev_");
    if (at == std::string::npos || path.size() - at - 5 != 17)
        return "";
    std::string a = path.substr(at + 5);
    std::replace(a.begin(), a.end(), '_', ':');
    return a;
}

std::string bt_path(const std::string& address)
{
    if (address.empty())
        return "";
    std::string a = address;
    std::replace(a.begin(), a.end(), ':', '_');
    return "/org/bluez/hci0/dev_" + a;
}

void bt_phone_set(BtSend& s, const std::string& prop, const std::string& value, const std::string& target)
{
    BtCommand c;
    c.type = BtCommand::PlayerSet;
    c.path = prop;
    c.value = value;
    c.target = target;
    s.post(c);
}

bool bt_shuffle_on(const std::string& v) { return !v.empty() && v != "off"; }

int bt_repeat_mode(const std::string& v)
{
    if (v == "singletrack")
        return 2;
    return v == "alltracks" || v == "group" ? 1 : 0;
}

BtApp bt_app(const std::string& name)
{
    for (const char* k : kSkippedApps)
        if (app_is(name, k))
            return BtApp::Skipped;
    for (const char* k : kUnnamedApps)
        if (app_is(name, k))
            return BtApp::Unnamed;
    return BtApp::Named;
}

}
