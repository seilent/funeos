#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <map>
#include <utility>

#include "../board/board.h"
#include "../core/log.h"
#include "../lib/tz.h"
#include "../lib/util.h"
#include "app.h"
#include "rowdesc.h"

namespace fd {

namespace {

namespace kind = proto::val::ROW_KIND;
namespace flag = proto::val::ROW_FLAG;
using K = SettingsPage::Key;

constexpr int kBluetoothPivot = (int)SettingsPage::Pivot::Count;
const char* link_pivot(int p) { return p == kBluetoothPivot ? "bluetooth" : SettingsPage::pivot_name(p); }
const char* kUsbWords[] = {"storage", "charge", "audio", "mtp", "prompt", "web"};
static_assert(std::size(kUsbWords) == (size_t)UsbMode::Web + 1);
const char* kHoldIds[] = {"holdScreen", "holdVolume", "holdPlay", "holdSkip", "holdPower",
                          "holdAirplane", "holdLowPower"};
static_assert(std::size(kHoldIds) == std::size(kHoldClasses));

int hold_index(const std::string& id)
{
    for (size_t i = 0; i < std::size(kHoldIds); i++)
        if (id == kHoldIds[i])
            return (int)i;
    return -1;
}

const uint8_t kBandTypes[] = {proto::val::BAND_TYPE::off, proto::val::BAND_TYPE::peak, proto::val::BAND_TYPE::lowShelf,
                              proto::val::BAND_TYPE::highShelf};

Prefs open_rows(Prefs p)
{
    p.nav_bar = p.apps = p.wifi_radio = p.bt_radio = true;
    p.lyrics_style = LyricsStyle::MV;
    p.when_idle = WhenIdle::Sleep;
    return p;
}

std::vector<LiveRow> live_rows(Fonts& fonts, const Prefs& p, const SettingsInfo& info)
{
    SettingsPage page(fonts);
    std::vector<LiveRow> out;
    for (const SettingsPage::Shown& s : page.listed(p, info)) {
        if (s.key == K::Keyboard) {
            out.push_back({(int)s.pivot, row_desc(K::KanaKeys, info.bt_role), "kana keys", p.kana_keys ? "on" : "off",
                           K::KanaKeys});
            if (kAccentKeys)
                out.push_back({(int)s.pivot, row_desc(K::AccentKeys, info.bt_role), "accent keys",
                               p.accent_keys ? "on" : "off", K::AccentKeys});
            continue;
        }
        RowDesc d = row_desc(s.key, info.bt_role);
        if (!d.id || s.key == K::UiStyle || s.key == K::ColorScheme || s.key == K::DynamicColor)
            continue;
        if (s.key == K::UsbHost) {
            d.kind = kind::info;
            d.ini = false;
            d.values.clear();
            d.words.clear();
        }
        bool held = (info.held & SettingsPage::held_bit(s.key)) != 0;
        if (((s.key == K::UsbMode && s.read_only) || held) && !d.has(flag::readOnly))
            d.flags.insert(d.flags.begin(), flag::readOnly);
        if (s.key == K::UsbMode && !board::kUsbCleared) {
            d.values = {"charge"};
            d.words = {"CHARGE"};
        }
        if (s.key == K::Hold) {
            for (size_t i = 0; i < d.words.size(); i++)
                d.words[i] = row_upper(hold_set_shown(uint8_t(hold_near_set((int)i) | (p.hold_set & kHoldActs))));
            d.words[(size_t)hold_near(p.hold_set)] = row_upper(hold_set_shown(p.hold_set));
        }
        if (s.key == K::OutputPriority && !info.jack_detect) {
            d.values.erase(d.values.begin());
            d.words.erase(d.words.begin());
        }
        if (s.key == K::NavButton)
            for (int b = kNavButtons - 1; b >= 0; b--)
                if (!nav_button_listed((NavButton)b)) {
                    d.values.erase(d.values.begin() + b);
                    d.words.erase(d.words.begin() + b);
                }
        out.push_back({(int)s.pivot, std::move(d), s.title, s.value, s.key});
        if (s.key == K::Accent)
            out.push_back({(int)s.pivot, row_desc(K::AccentOff, info.bt_role), "accent off", p.accent_off ? "on" : "off"});
        if (s.key != K::UsbMode || !board::kUsbCleared)
            continue;
        if (board::uac_feedback())
            out.push_back({(int)s.pivot, row_desc(K::UsbFeedback, info.bt_role), "usb dac feedback",
                           p.usb_feedback ? "on" : "off"});
        if (board::kUsbDac && usb_bt_output()) {
            RowDesc o = row_desc(K::UsbOutput, info.bt_role);
            bool bt = p.usb_output == UsbOutput::Bluetooth;
            if (!info.headset && !bt) {
                o.values.pop_back();
                o.words.pop_back();
            }
            out.push_back({(int)s.pivot, std::move(o), "usb dac output", usb_output_word(p, info.headset)});
        }
    }
    if (!board::kBtCleared)
        return out;
    if (info.bt_role == BtRole::Headphones)
        out.push_back({kBluetoothPivot, row_desc(K::BtAudio, info.bt_role), "bluetooth", p.bt_audio ? "on" : "off"});
    if (board::kHybrid && info.bt_role == BtRole::Receiver)
        out.push_back({kBluetoothPivot, row_desc(K::BtHybrid, info.bt_role), kHybridTitle, p.bt_hybrid ? "on" : "off"});
    BtCodec c = info.bt_role == BtRole::Receiver ? p.bt_codec : p.bt_codec_headphones;
    out.push_back({kBluetoothPivot, row_desc(K::BtCodec, info.bt_role), "codec", codec_word(c)});
    return out;
}

bool same_defs(const std::vector<LiveRow>& a, const std::vector<LiveRow>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++) {
        const RowDesc &x = a[i].d, &y = b[i].d;
        if (a[i].pivot != b[i].pivot || a[i].title != b[i].title || std::strcmp(x.id, y.id) || x.kind != y.kind ||
            x.values != y.values || x.words != y.words || x.min != y.min || x.max != y.max || x.step != y.step ||
            x.flags != y.flags)
            return false;
    }
    return true;
}

bool whole(const std::string& v)
{
    size_t i = !v.empty() && v[0] == '-' ? 1 : 0;
    if (v.size() <= i || v.size() > 9)
        return false;
    for (; i < v.size(); i++)
        if (v[i] < '0' || v[i] > '9')
            return false;
    return true;
}

uint8_t band_wire(fa::BandType t)
{
    namespace bt = proto::val::BAND_TYPE;
    switch (t) {
    case fa::BandType::Off:
        return bt::off;
    case fa::BandType::LowShelf:
        return bt::lowShelf;
    case fa::BandType::HighShelf:
        return bt::highShelf;
    default:
        return bt::peak;
    }
}

bool profile_of(const LinkField& f, EqProfileI& out)
{
    namespace bt = proto::val::BAND_TYPE;
    LinkBody b{f.rec};
    EqProfileI p = eq_fresh();
    if (b.has("preamp10"))
        p.preamp10 = (int)b.i("preamp10");
    std::vector<const LinkField*> bands = b.all("band");
    if (bands.empty() || bands.size() > (size_t)fa::kEqStageBands)
        return false;
    p.count = (int)bands.size();
    const EqBandI fresh = p.bands[0];
    for (size_t i = 0; i < bands.size(); i++) {
        LinkBody bb{bands[i]->rec};
        EqBandI& o = p.bands[i];
        o = fresh;
        if (bb.has("type")) {
            uint64_t t = bb.u("type");
            if (std::find(std::begin(kBandTypes), std::end(kBandTypes), t) == std::end(kBandTypes))
                return false;
            o.type = t == bt::off        ? fa::BandType::Off
                     : t == bt::lowShelf ? fa::BandType::LowShelf
                     : t == bt::highShelf ? fa::BandType::HighShelf
                                          : fa::BandType::Peak;
        }
        if (bb.has("grid"))
            o.grid = (int)bb.i("grid");
        if (o.grid >= 0 && o.grid < kEqGrid)
            o.milli_hz = eq_grid_milli_hz(o.grid);
        if (bb.has("milliHz") && (!bb.has("grid") || o.grid < 0)) {
            o.grid = -1;
            o.milli_hz = (int32_t)bb.i("milliHz");
        }
        if (bb.has("gain10"))
            o.gain10 = (int)bb.i("gain10");
        if (bb.has("q100"))
            o.q100 = (int)bb.i("q100");
    }
    if (!eq_in_range(p))
        return false;
    out = p;
    return true;
}

bool gains_of(const LinkField& f, int out[fa::kEqStageBands])
{
    LinkBody gb{f.rec};
    std::vector<const LinkField*> bands = gb.all("band");
    if (bands.size() != (size_t)fa::kEqStageBands)
        return false;
    const EqProfileI flat = eq_flat();
    int g[fa::kEqStageBands];
    for (size_t i = 0; i < bands.size(); i++) {
        LinkBody b{bands[i]->rec};
        if (b.i("grid", -1) != flat.bands[i].grid)
            return false;
        g[i] = (int)b.i("gain10");
    }
    if (!eq_graphic_in_range(g))
        return false;
    std::copy(g, g + fa::kEqStageBands, out);
    return true;
}

void graphic_wire(const int gains[fa::kEqStageBands], LinkWriter& w)
{
    namespace gt = proto::tag::Graphic;
    namespace gb = proto::tag::GraphicBand;
    const EqProfileI flat = eq_flat();
    w.i32(gt::preamp10, eq_graphic(gains).preamp10);
    for (int i = 0; i < fa::kEqStageBands; i++) {
        LinkWriter b;
        b.i32(gb::grid, flat.bands[i].grid).i32(gb::gain10, gains[i]);
        w.rec(gt::band, b);
    }
}

const uint8_t kActOps[] = {proto::val::EQ_PRESET_OP::save, proto::val::EQ_PRESET_OP::update,
                           proto::val::EQ_PRESET_OP::resetCustom, proto::val::EQ_PRESET_OP::remove,
                           proto::val::EQ_PRESET_OP::rename, proto::val::EQ_PRESET_OP::exportPreset};

LinkResult eq_refusal(EqRefusal why)
{
    switch (why) {
    case EqRefusal::Busy:
        return LinkResult(proto::err::busy);
    case EqRefusal::Name:
    case EqRefusal::Profile:
        return LinkResult(proto::err::badValue);
    case EqRefusal::Exists:
        return LinkResult(proto::err::exists);
    case EqRefusal::Full:
        return LinkResult(proto::err::noSpace);
    case EqRefusal::NotFound:
        return LinkResult(proto::err::notFound);
    case EqRefusal::ReadOnly:
        return LinkResult(proto::err::readOnly);
    default:
        return LinkResult(proto::err::refused);
    }
}

const char* web_sub(K k)
{
    switch (k) {
    case K::Tube: return "add tube harmonics on the jack and in the browser";
    case K::Crossfeed: return "blend left and right on the jack and in the browser";
    case K::Width: return "widen or narrow the stereo on the jack and in the browser";
    default: return SettingsPage::sub_of(k);
    }
}

bool listed_op(const LinkEq& e, uint8_t op) { return std::find(e.act.begin(), e.act.end(), op) != e.act.end(); }

}

void App::link_cancel(int64_t now)
{
    now = step_time(now);
    idle_from_ = std::max(idle_from_, now);
    if (edit_cancel(now))
        log_info("funeos: companion cancels the local edit\n");
}

bool App::edit_cancel(int64_t now)
{
    bool any = sheet_.value || sheet_.type || sheet_.choice || sheet_.led || sheet_.playlists || sheet_.zone ||
               row_field() || over_ == Over::Adjust || over_ == Over::Picker;
    adjust_close(true, now);
    picker_close();
    close_value_sheet(true, true, now);
    if (sheet_.choice || sheet_.playlists)
        close_row_sheet(true, now);
    else if (sheet_.type)
        type_close(false, false, now);
    else if (sheet_.zone)
        zone_close(false, now);
    else if (sheet_.led)
        led_form_close(false, false, now);
    else if (row_field())
        row_drop(now);
    row_return_ = {};
    if (settings_.cancel(now)) {
        any = true;
        settings_apply(now);
    }
    bool eq = eq_.cancel(now);
    eq = bt_page_.eq_pane().cancel(now) || eq;
    eq = usb_dac_page_.eq_pane().cancel(now) || eq;
    if (eq) {
        any = true;
        eq_changed(now);
    }
    if (kbd_.active() && kbd_.request().target != KbTarget::DevEcho) {
        any = true;
        close_keyboard(now);
    }
    if (link_draft_open() || (eq_confirm_open() && !over_closing_)) {
        any = true;
        dialog_dismiss(now);
    }
    return any;
}

#ifndef FD_ALSA
std::vector<std::string> App::import_rows() const
{
    SettingsInfo i = settings_info();
    i.held = 0;
    i.jack_reads = i.full_scale = i.led = i.fx = i.fx_vinyl = i.sleep = i.charge = i.speed = i.streaming = i.boot_own = true;
    std::vector<std::string> out;
    for (const LiveRow& r : live_rows(fonts_, open_rows(Prefs{}), i))
        if (r.d.settable())
            out.push_back(r.d.id);
    return out;
}
#endif

uint8_t App::merge_prefs(const std::string& text, const std::vector<std::string>& extra, std::vector<std::string>& kept,
                         std::vector<std::string>& refused, int64_t now, bool apply, bool import, bool web,
                         LogBy by, std::vector<std::string>* left)
{
    kept.clear();
    refused.clear();
    Prefs cur = prefs();
    SettingsInfo info = settings_info();
    if (import)
        info.held = 0;
    std::vector<LiveRow> rows = live_rows(fonts_, import ? open_rows(cur) : cur, info);
    std::map<std::string, std::string> same;
    if (import)
        same = ini_map(prefs_text(cur).s);
    std::string lines, seconds, base_lines;
    bool mode = false, mode_ok = false, locked = false;
    uint8_t locks = cur.hold_set;
    uint32_t held = 0;
    size_t held_n = 0, at = 0;
    Overlay to_base;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        std::string k = trim(std::string_view(line).substr(0, eq == std::string::npos ? line.size() : eq));
        if ((k.empty() && trim(line).empty()) ||
            std::find(std::begin(kRetiredKeys), std::end(kRetiredKeys), k) != std::end(kRetiredKeys))
            continue;
        const LiveRow* r = nullptr;
        for (const LiveRow& x : rows)
            if (x.d.id == k)
                r = &x;
        bool more = std::find(extra.begin(), extra.end(), k) != extra.end();
        int lock = more ? hold_index(k) : -1;
        bool ok = eq != std::string::npos && (more || (r && r->d.settable() && (!web || r->d.web)));
        if (ok && !more) {
            std::string v = trim(std::string_view(line).substr(eq + 1));
            if (k == "chargeSpeed" && v == "normal") {
                v = std::to_string(board::kChargeFastMa);
                line = k + "=" + v;
            }
            if (import && k == "scrobble" && v != "off") {
                v = "on";
                line = k + "=" + v;
            }
            if (r->d.kind == kind::choice || r->d.kind == kind::toggle)
                ok = std::find(r->d.values.begin(), r->d.values.end(), v) != r->d.values.end();
            else
                ok = whole(v);
            if (k == "bootLogo" && v == "picture" && !import)
                ok = false;
            if (k == "playThrough" && v == "playlist" && !import && !(marks_ && !marks_->through().empty()))
                ok = false;
            bool jack = cur.output_priority == OutputPriority::Headphones;
            if (phone_guard() && ((k == "outputPriority" && jack && v != priority_word(OutputPriority::Headphones)) ||
                                  (k == "btAudio" && v == "on" && !cur.bt_audio)))
                ok = false;
        } else if (ok && k == "saverMode") {
            std::string v = trim(std::string_view(line).substr(eq + 1));
            ok = v == "off" || v == "on" || v == "charge";
        } else if (ok && k == "saverSeconds") {
            ok = whole(trim(std::string_view(line).substr(eq + 1)));
        } else if (ok && k == "holdSet") {
            uint8_t set = 0;
            ok = hold_set_of(trim(std::string_view(line).substr(eq + 1)), set);
        } else if (ok && k == "holdModes") {
            uint8_t set = 0;
            ok = hold_set_of(trim(std::string_view(line).substr(eq + 1)), set, kHoldActs);
        } else if (ok && lock >= 0) {
            std::string v = trim(std::string_view(line).substr(eq + 1));
            ok = v == "on" || v == "off";
        } else if (ok) {
            std::string v = trim(std::string_view(line).substr(eq + 1));
            int8_t pick = 0;
            LedLevel level = LedLevel::High;
            for (int i = 0; i < kLedSlots; i++)
                if (k == led_slot_key((LedSlot)i))
                    ok = led_pick_of((LedSlot)i, v, pick);
                else if (k == led_slot_level_key((LedSlot)i))
                    ok = led_level_of(v, level);
        }
        uint32_t bit = overlay_key(ov_, lock < 0 ? k : "holdSet");
        bool base_only = bit && import && ok;
        if (base_only) {
            to_base.mask |= bit;
            base_lines += line + "\n";
        } else if (bit) {
            ok = false;
            held |= bit;
        }
        if (ok && !base_only && k == "saverSeconds")
            seconds = trim(std::string_view(line).substr(eq + 1));
        if (ok && k == "hold") {
            locks = uint8_t(parse_prefs(WireText{line + "\n"}).hold_set | (locks & kHoldActs));
        } else if (ok && lock >= 0) {
            uint8_t bits = kHoldClasses[lock].bits;
            locks = trim(std::string_view(line).substr(eq + 1)) == "on" ? locks | bits : locks & ~bits;
            line = hold_lines(locks);
            line.pop_back();
            locked = true;
        }
        if (auto o = same.find(k); !ok && o != same.end() && eq != std::string::npos &&
                                   o->second == trim(std::string_view(line).substr(eq + 1)))
            continue;
        if (import && !more && !r) {
            if (left)
                left->push_back(k);
            continue;
        }
        mode = mode || k == "saverMode";
        mode_ok = mode_ok || (ok && k == "saverMode");
        std::vector<std::string>& to = ok ? kept : refused;
        if (std::find(to.begin(), to.end(), k) == to.end()) {
            to.push_back(k);
            if (bit && !ok)
                held_n++;
        }
        if (ok && !base_only)
            lines += line + "\n";
    }
    if (mode && !mode_ok && !seconds.empty()) {
        kept.erase(std::find(kept.begin(), kept.end(), "saverSeconds"));
        if (std::find(refused.begin(), refused.end(), "saverSeconds") == refused.end())
            refused.push_back("saverSeconds");
        seconds.clear();
    }
    ov_refused_ = 0;
    if (kept.empty()) {
        ov_refused_ = held_n == refused.size() ? held : 0;
        return proto::err::refused;
    }
    if (!seconds.empty() && !mode) {
        Prefs old = parse_prefs(WireText{"saverSeconds=" + seconds + "\n"});
        std::vector<std::pair<const char*, std::string>> mapped;
        if (old.saver_mode == SaverMode::Off || cur.saver_mode == SaverMode::Off)
            mapped.push_back({"saverMode", saver_mode_word(old.saver_mode)});
        for (const auto& [k, v] : mapped) {
            lines += std::string(k) + "=" + v + "\n";
            if (std::find(kept.begin(), kept.end(), k) == kept.end())
                kept.push_back(k);
        }
    }
    if (std::find(kept.begin(), kept.end(), "accentHue") != kept.end() &&
        std::find(kept.begin(), kept.end(), "accentOff") == kept.end() &&
        std::find(refused.begin(), refused.end(), "accentOff") == refused.end()) {
        lines += "accentOff=off\n";
        kept.push_back("accentOff");
    }
    PrefsRead read;
    Prefs merged = parse_prefs(WireText{prefs_text(cur).s + lines}, &read);
    std::map<std::string, std::string> a = ini_map(prefs_text(cur).s), b = ini_map(prefs_text(merged).s);
    for (const auto& kv : b)
        a.emplace(kv.first, "");
    auto in_kept = [&kept](const char* k) { return std::find(kept.begin(), kept.end(), k) != kept.end(); };
    bool power_row = in_kept("powerOnScale") || in_kept("maxVolume");
    bool saver_row = in_kept("saverMode");
    std::vector<std::string> smuggled;
    for (const auto& kv : a) {
        auto o = b.find(kv.first);
        bool differs = o == b.end() ? !kv.second.empty() : o->second != kv.second;
        if (differs && !in_kept(kv.first.c_str()) && !(power_row && kv.first == "powerOnVolume") &&
            !(saver_row && kv.first == "saverSeconds") && !((locked || in_kept("hold")) && kv.first == "holdSet") &&
            !(locked && (kv.first == "hold" || kv.first == "holdModes")))
            smuggled.push_back(kv.first);
    }
    if (!smuggled.empty()) {
        refused.insert(refused.end(), smuggled.begin(), smuggled.end());
        kept.clear();
        return proto::err::refused;
    }
    if (in_kept("powerOnScale") && !in_kept("powerOnLevel"))
        power_on_pick(merged, std::exchange(merged.power_on_volume, cur.power_on_volume));
    power_on_keep(merged, cur);
    gain_raise(merged, cur);
    fit_style(merged, style_faces_, read);
    if (apply && merged != cur) {
        apply_prefs(merged, now, by);
        settings_.set_prefs(prefs(), now);
    }
    if (apply && to_base.any())
        store_prefs(overlay_view(prefs(), parse_prefs(WireText{prefs_text(cur).s + base_lines}), to_base), now,
                    to_base.mask);
    ov_refused_ = held;
    return 0;
}

uint8_t App::link_set(const std::string& text, std::vector<std::string>& kept, std::vector<std::string>& refused,
                      int64_t now, bool web, LinkPages pages, LogBy by)
{
    link_cancel(now);
    bool rich = pages != LinkPages::None;
    std::vector<std::string> extra;
    if (!web)
        extra = {"saverMode", "saverSeconds"};
    link_gen(now);
    if (rich && link_led_rows())
        for (int i = 0; i < kLedSlots; i++) {
            extra.push_back(led_slot_key((LedSlot)i));
            extra.push_back(led_slot_level_key((LedSlot)i));
        }
    if (rich && board::kPlayerPkg)
        extra.push_back(minor_updates_row().id);
    if (board::kHasHold && pages == LinkPages::Hold)
        extra.insert(extra.end(), std::begin(kHoldIds), std::end(kHoldIds));
    uint8_t r = merge_prefs(text, extra, kept, refused, now, true, false, web, by);
    if (!r)
        log_info("funeos: companion SET %zu kept, %zu refused\n", kept.size(), refused.size());
    return r;
}

uint8_t App::link_draft(const LinkBody& b, bool& pending, int64_t now, bool web)
{
    now = step_time(now);
    namespace dk = proto::val::DRAFT_KIND;
    pending = false;
    uint64_t dkind = b.u("kind", 255);
    K row = dkind == dk::usbMode   ? K::UsbMode
            : dkind == dk::btCodec ? K::BtCodec
            : dkind == dk::sleep   ? K::Sleep
            : dkind == dk::clock   ? K::DateTime
                                   : K::None;
    if (web && row != K::Sleep && !row_desc(row, bt_.role).web)
        return proto::err::refused;
    bool automatic = dkind == dk::clock && b.u("automatic") != 0;
    if (!automatic)
        link_cancel(now);
    if (!b.has("kind"))
        return proto::err::badValue;
    switch (b.u("kind")) {
    case dk::usbMode: {
        if (!board::kUsbCleared)
            return proto::err::refused;
        std::string v = b.str("value");
        int m = -1;
        for (UsbMode u : usb_picks())
            if (v == kUsbWords[(int)u])
                m = (int)u;
        if (m < 0)
            return proto::err::badValue;
        if (sys_ && sys_->charge_file())
            return proto::err::refused;
        if ((UsbMode)m == UsbMode::Audio && (usb_audio_refused() || bridge_shut()))
            return proto::err::refused;
        if (!usb_mode_to((UsbMode)m, now))
            return proto::err::refused;
        if (link_draft_open()) {
            pending = true;
            return 0;
        }
        UsbMode shown = usb_dac_on() ? UsbMode::Audio : prefs().usb_mode;
        return shown == (UsbMode)m ? 0 : (uint8_t)proto::err::busy;
    }
    case dk::btCodec: {
        if (!board::kBtCleared)
            return proto::err::refused;
        BtRole r = b.has("role") ? (b.u("role") == proto::val::BT_ROLE::headphones ? BtRole::Headphones : BtRole::Receiver)
                                 : bt_.role;
        if (r != bt_.role)
            return proto::err::refused;
        std::string v = b.str("value");
        BtCodec c = BtCodec::Auto;
        bool found = false;
        for (BtCodec x : codec_steps(r))
            if (v == codec_word(x)) {
                c = x;
                found = true;
            }
        if (!found)
            return proto::err::badValue;
        Prefs p = prefs();
        BtCodec& slot = r == BtRole::Receiver ? p.bt_codec : p.bt_codec_headphones;
        if (slot == c)
            return 0;
        slot = c;
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
        BtCommand cmd;
        cmd.type = BtCommand::Codec;
        cmd.role = r;
        cmd.codec = c;
        if (bt_send_)
            bt_send_->post(cmd);
        return 0;
    }
    case dk::sleep: {
        if (b.has("sleepEnd")) {
            if (b.has("minutes") || !b.u("sleepEnd"))
                return proto::err::badValue;
            if (!end_track_ok())
                return proto::err::refused;
            start_sleep(kSleepEnd, now);
            return 0;
        }
        if (!b.has("minutes"))
            return proto::err::badValue;
        RowDesc d = row_desc(K::Sleep, bt_.role);
        uint64_t m = b.u("minutes");
        if (m > (uint64_t)d.max)
            return proto::err::badValue;
        start_sleep((int)m, now);
        return 0;
    }
    case dk::clock: {
        if (!b.has("unixS"))
            return proto::err::badValue;
        int64_t unix_s = b.i("unixS"), zone_s = b.i("zoneS");
        if (unix_s < 0 || unix_s > (int64_t)UINT32_MAX || std::llabs(zone_s) > 50400)
            return proto::err::badValue;
        bool has_zone = b.has("zoneS") || (playlog_ && playlog_->has_zone());
        int32_t zone = b.has("zoneS") ? (int32_t)zone_s : has_zone ? playlog_->zone_s() : 0;
        int64_t s = unix_s + zone;
        time_t ts = (time_t)s;
        std::tm t{};
        if (!gmtime_r(&ts, &t) || t.tm_year + 1900 < (tok::settings_yearMin >> kFxBits) ||
            t.tm_year + 1900 > (tok::settings_yearMax >> kFxBits))
            return proto::err::badValue;
        if (automatic && clock_busy())
            return proto::err::refused;
        bool keep = !b.has("zoneS") || (place_ >= 0 && zone == tz::offset_at(place_, unix_s));
        if (automatic && wall_ && std::llabs(s - wall_()) < 2) {
            log_info("funeos: companion clock within 2 s, not set\n");
            zone_to(has_zone, zone);
            wall_timed_ = true;
            keep ? place_write(unix_s) : place_drop();
            return 0;
        }
        if (!clock_to(s, has_zone, zone))
            return proto::err::busy;
        wall_timed_ = true;
        keep ? place_write(unix_s) : place_drop();
        settings_.set_info(settings_info(), now);
        return 0;
    }
    default:
        return proto::err::badValue;
    }
}

uint8_t App::link_eq_set(const LinkBody& b, int o, int64_t now, bool stages)
{
    now = step_time(now);
    namespace md = proto::val::EQ_MODE;
    link_cancel(now);
    if (o < 0)
        return proto::err::badValue;
    bool has_key = b.has("key"), has_gkey = b.has("graphicKey"), has_mode = b.has("mode");
    std::string key = b.str("key"), gkey = b.str("graphicKey");
    bool def = (has_key && key == "default") || (has_gkey && gkey == "default");
    if (def && !(eqs_.own(o) || eqs_.following(o)))
        return proto::err::badValue;
    if (def) {
        if (b.has("on") || b.get("ints") || b.get("gains"))
            return proto::err::badValue;
        if (!eqs_.set_profile(o, "default", now) && eqs_.own(o))
            return eqs_.listed_once() ? proto::err::noSpace : proto::err::busy;
        eq_changed(now);
        return 0;
    }
    const LinkField* ints = b.get("ints");
    const LinkField* gains = b.get("gains");
    bool para = has_key || ints, graph = has_gkey || gains;
    if (has_mode ? b.u("mode") > md::graphic : para == graph && !b.has("on"))
        return proto::err::badValue;
    if (has_key && key != "off" && key != "custom") {
        if (!eqs_.listed_once())
            return proto::err::busy;
        bool found = false;
        for (const EqSource& s : eqs_.sources())
            found = found || s.path == key;
        if (!found)
            return proto::err::badValue;
    }
    if (has_gkey && gkey != "off" && gkey != "flat" && gkey != "custom") {
        if (!eqs_.listed_once())
            return proto::err::busy;
        bool found = false;
        for (const EqGraphicSource& g : eqs_.graphics())
            found = found || g.path == gkey;
        if (!found)
            return proto::err::badValue;
    }
    EqProfileI p;
    if (ints && !profile_of(*ints, p))
        return proto::err::badValue;
    int g[fa::kEqStageBands];
    if (gains && !gains_of(*gains, g))
        return proto::err::badValue;
    EqSnap snap = eqs_.snapshot(o);
    if (has_mode || para || graph)
        snap.graphic = has_mode ? b.u("mode") == md::graphic : graph;
    if (ints) {
        snap.key = "custom";
        snap.custom = p;
        snap.origin.clear();
    }
    if (has_key)
        snap.key = key;
    if (gains) {
        std::copy(g, g + fa::kEqStageBands, snap.gains);
        snap.preset = "custom";
        snap.gorigin.clear();
    }
    if (has_gkey)
        snap.preset = gkey;
    if (b.has("on"))
        snap.on = b.u("on") != 0;
    else if (!stages)
        snap.on = true;
    EqSnap cur = eqs_.snapshot(o);
    if (cur.follow && snap.key == cur.key && snap.preset == cur.preset && snap.graphic == cur.graphic &&
        snap.on == cur.on && snap.custom == cur.custom && std::equal(snap.gains, snap.gains + fa::kEqStageBands, cur.gains))
        return 0;
    bool pk = !(snap.custom == cur.custom) && !(cur.key == "custom" && snap.key == "custom");
    bool gk = !std::equal(snap.gains, snap.gains + fa::kEqStageBands, cur.gains) &&
              !(cur.preset == "custom" && snap.preset == "custom");
    if (pk && gk ? !eqs_.keep_pair(o, now)
                 : (pk && !eqs_.keep_custom(o, false, now)) || (gk && !eqs_.keep_custom(o, true, now)))
        return eqs_.listed_once() ? proto::err::noSpace : proto::err::busy;
    snap.follow = false;
    eqs_.restore(o, snap, now);
    eqs_.keep_stamp(o);
    eq_changed(now);
    log_info("funeos: companion EQ_SET output %d, %s\n", o, snap.graphic ? eqs_.preset(o).c_str() : eqs_.key(o).c_str());
    return 0;
}

LinkResult App::link_eq_preset(const LinkBody& b, int o, std::string& key, uint64_t& made, int64_t now)
{
    now = step_time(now);
    namespace op = proto::val::EQ_PRESET_OP;
    link_cancel(now);
    uint64_t what = b.u("op", UINT64_MAX);
    bool save = what == op::save, replace = b.u("replace") != 0;
    bool graphic = b.u("mode") == proto::val::EQ_MODE::graphic;
    std::string name = b.str("name"), path = b.str("key");
    if (what > op::exportPreset || b.u("mode") > proto::val::EQ_MODE::graphic || o == -1)
        return LinkResult(proto::err::badValue);
    if (what == op::exportPreset) {
        if (o < 0 || !b.has("key"))
            return LinkResult(proto::err::badValue);
        LinkEq e;
        link_eq_values(o, e);
        if (!listed_op(e, op::exportPreset) || path != (eqs_.graphic(o) ? eqs_.preset(o) : eqs_.key(o)))
            return LinkResult(proto::err::staleRev);
        ListEdit w = card_write_check();
        if (w == ListEdit::ReadOnly)
            return LinkResult(proto::err::readOnly, "card read only", card_ro_sub());
        if (w == ListEdit::Ok)
            made = eqs_.export_preset(o);
        if (!made)
            return LinkResult(proto::err::busy, kCardUnavailable);
        log_info("funeos: companion EQ_PRESET op %u, %s\n", (unsigned)what, path.c_str());
        return LinkResult();
    }
    if (what == op::resetCustom) {
        if (o < 0)
            return LinkResult(proto::err::badValue);
        LinkEq e;
        link_eq_values(o, e);
        if (!listed_op(e, op::resetCustom))
            return LinkResult(proto::err::staleRev);
        eqs_.reset_custom(o, now);
        eq_changed(now);
        log_info("funeos: companion EQ_PRESET op %u\n", (unsigned)what);
        return LinkResult();
    }
    if (what == op::update) {
        if (o < 0 || !b.has("key") || b.has(graphic ? "ints" : "gains"))
            return LinkResult(proto::err::badValue);
        const LinkField* sent = b.get(graphic ? "gains" : "ints");
        std::vector<uint8_t> was;
        if (sent)
            link_encode(sent->rec, was);
        LinkEq e;
        link_eq_values(o, e);
        if (!listed_op(e, op::update) || eqs_.graphic(o) != graphic || path != e.origin ||
            (sent && was != (graphic ? e.gains : e.ints).data()))
            return LinkResult(proto::err::staleRev);
        EqRefusal why = EqRefusal::None;
        if (!eqs_.update_preset(o, graphic, path, eqs_.preset_name(path), now, &why))
            return eq_refusal(why);
        key = path;
        eq_changed(now);
        log_info("funeos: companion EQ_PRESET op %u, %s\n", (unsigned)what, key.c_str());
        return LinkResult();
    }
    if (save ? o < 0 : !b.has("key") || (what == op::rename && !b.has("name")))
        return LinkResult(proto::err::badValue);
    if ((save && b.has("name") && name.empty()) || b.has(graphic ? "ints" : "gains"))
        return LinkResult(proto::err::badValue);
    int out = save ? o : 0;
    EqProfileI p = eqs_.custom(out);
    EqSnap cur = eqs_.snapshot(out);
    int g[fa::kEqStageBands];
    std::copy(cur.gains, cur.gains + fa::kEqStageBands, g);
    const LinkField* ints = save && !graphic ? b.get("ints") : nullptr;
    const LinkField* gains = save && graphic ? b.get("gains") : nullptr;
    if (ints && !profile_of(*ints, p))
        return LinkResult(proto::err::badValue);
    if (gains && !gains_of(*gains, g))
        return LinkResult(proto::err::badValue);
    if (!save && (path == "off" || path == "custom" || (graphic && path == "flat")))
        return LinkResult(proto::err::readOnly);
    if (!eqs_.listed_once())
        return LinkResult(proto::err::busy);
    bool listed = save;
    if (graphic)
        for (const EqGraphicSource& s : eqs_.graphics())
            listed = listed || s.path == path;
    else
        for (const EqSource& s : eqs_.sources())
            listed = listed || s.path == path;
    if (!listed)
        return LinkResult(proto::err::notFound);
    EqRefusal why = EqRefusal::None;
    bool ok = save && graphic   ? eqs_.save_graphic(out, g, name, replace, now, &why)
              : save               ? eqs_.save_preset(out, p, name, replace, now, &why)
              : what == op::rename ? eqs_.rename_preset(path, name, now, replace, &why)
                                   : eqs_.delete_preset(path, now, &why);
    if (!ok)
        return eq_refusal(why);
    if (save) {
        key = graphic ? eqs_.preset(out) : eqs_.key(out);
    } else if (what == op::rename) {
        std::string to = eqs_.preset_taken(graphic, name, path);
        key = to.empty() ? path : to;
    }
    eq_changed(now);
    log_info("funeos: companion EQ_PRESET op %u, %s\n", (unsigned)what, save ? key.c_str() : path.c_str());
    return LinkResult();
}

uint32_t App::link_gen(const Prefs& p, const SettingsInfo& info, int64_t) const
{
    LinkMemo& m = link_memo_;
    if (m.built && p == m.prefs && info == m.info)
        return m.gen;
    m.prefs = p;
    m.info = info;
    std::vector<LiveRow> rows = live_rows(fonts_, p, info);
    if (!m.built || !same_defs(rows, m.rows))
        m.defs++;
    m.rows = std::move(rows);
    m.built = true;
    return ++m.gen;
}

void App::link_closed()
{
    LinkMemo& m = link_memo_;
    uint32_t gen = m.gen, defs = m.defs, builds = m.builds;
    m = {};
    m.gen = gen;
    m.defs = defs;
    m.builds = builds;
    qp_full_ = QpLists();
    qp_full_ok_ = false;
}

const LinkSchema& App::link_schema(int64_t now, bool legacy, bool web, LinkPages pages) const
{
    bool rich = pages != LinkPages::None, hold = board::kHasHold && pages == LinkPages::Hold;
    uint32_t gen = link_gen(now);
    LinkMemo& m = link_memo_;
    int k = link_row_set(web, pages);
    LinkSchema& out = m.schema[k][legacy];
    if (m.schema_gen[k][legacy] == gen)
        return out;
    m.schema_gen[k][legacy] = gen;
    bool defs = legacy || m.schema_defs[k][legacy] != m.defs;
    m.schema_defs[k][legacy] = m.defs;
    out.defs = m.defs;
    out.live.clear();
    bool led = rich && link_led_rows(), pkg = rich && board::kPlayerPkg;
    if (defs) {
        m.builds++;
        out.rows.clear();
        out.legacy.clear();
        for (int p = 0; p <= kBluetoothPivot; p++) {
            out.rows.push_back({link_pivot(p), {}});
            if (legacy)
                out.legacy.push_back({link_pivot(p), {}});
        }
    }
    std::vector<std::string> live(kBluetoothPivot + 1);
    namespace r = proto::tag::Row;
    for (const LiveRow& x : m.rows) {
        if (web && !x.d.web)
            continue;
        bool fallback = x.d.words.empty() && x.d.kind != kind::range && !x.value.empty();
        auto row = [&](bool word) {
            LinkWriter w;
            w.str(r::key, x.d.id)
                .str(r::label, row_upper(x.title))
                .str(r::pivot, link_pivot((int)x.pivot))
                .u8(r::kind, x.d.kind);
            for (const std::string& v : x.d.values)
                w.str(r::value, v);
            if (x.d.kind == kind::range)
                w.i32(r::min, x.d.min).i32(r::max, x.d.max).i32(r::step, x.d.step);
            else if (x.d.max > x.d.min)
                w.i32(r::min, x.d.min).i32(r::max, x.d.max);
            for (const std::string& v : x.d.words)
                w.str(r::word, v);
            if (word)
                w.str(r::word, row_upper(x.value));
            for (uint8_t f : x.d.flags)
                w.u8(r::flag, f);
            if (const char* sub = web ? web_sub(x.key) : rich ? SettingsPage::sub_of(x.key) : nullptr)
                w.str(r::sub, sub);
            if (led && x.key == K::Led)
                w.str(r::page, "led");
            if (hold && x.key == K::Hold)
                w.str(r::page, "hold");
            if (x.d.draft >= 0)
                w.u8(r::draft, (uint8_t)x.d.draft);
            if (x.d.role >= 0)
                w.u8(r::role, (uint8_t)x.d.role);
            return w;
        };
        if (defs) {
            if (legacy)
                out.legacy[(size_t)x.pivot].rows.push_back(row(fallback));
            out.rows[(size_t)x.pivot].rows.push_back(fallback || !legacy ? row(false)
                                                                         : out.legacy[(size_t)x.pivot].rows.back());
        }
        if (defs && pkg && x.key == K::About) {
            RowDesc u = update_row();
            LinkWriter w;
            w.str(r::key, u.id).str(r::label, "UPDATE FIRMWARE").str(r::pivot, link_pivot((int)x.pivot));
            w.u8(r::kind, u.kind);
            for (uint8_t f : u.flags)
                w.u8(r::flag, f);
            w.str(r::page, "firmware");
            out.rows[(size_t)x.pivot].rows.push_back(std::move(w));
        }
        if (fallback) {
            std::string v = row_upper(x.value);
            std::replace(v.begin(), v.end(), '\r', ' ');
            std::replace(v.begin(), v.end(), '\n', ' ');
            live[(size_t)x.pivot] += std::string(x.d.id) + "=" + v + "\n";
        }
    }
    if (defs && led) {
        out.rows.push_back({"led", {}});
        for (int i = 0; i < kLedSlots; i++) {
            LedSlot s = (LedSlot)i;
            LinkWriter w;
            w.str(r::key, led_slot_key(s))
                .str(r::label, row_upper(led_slot_title(s)))
                .str(r::pivot, "led")
                .u8(r::kind, kind::choice);
            std::vector<int8_t> picks = led_picks(s);
            for (int8_t p : picks)
                w.str(r::value, led_pick_key(s, p));
            for (int8_t p : picks)
                w.str(r::word, row_upper(led_pick_word(s, p)));
            w.u8(r::flag, flag::boardOnly);
            out.rows.back().rows.push_back(std::move(w));
            LinkWriter b;
            b.str(r::key, led_slot_level_key(s))
                .str(r::label, row_upper(std::string(led_slot_title(s)) + " brightness"))
                .str(r::pivot, "led")
                .u8(r::kind, kind::choice);
            for (LedLevel l : {LedLevel::Low, LedLevel::Mid, LedLevel::High})
                b.str(r::value, led_word(l));
            for (LedLevel l : {LedLevel::Low, LedLevel::Mid, LedLevel::High})
                b.str(r::word, row_upper(led_word(l)));
            b.u8(r::flag, flag::boardOnly);
            out.rows.back().rows.push_back(std::move(b));
        }
    }
    if (defs && hold)
        for (const LiveRow& x : m.rows) {
            if (x.key != K::Hold)
                continue;
            out.rows.push_back({"hold", {}});
            for (size_t i = 0; i < std::size(kHoldIds); i++) {
                LinkWriter w;
                w.str(r::key, kHoldIds[i])
                    .str(r::label, row_upper(kHoldClasses[i].title))
                    .str(r::pivot, "hold")
                    .u8(r::kind, kind::toggle);
                for (const char* v : {"off", "on"})
                    w.str(r::value, v);
                for (const char* v : {"OFF", "ON"})
                    w.str(r::word, v);
                for (uint8_t f : x.d.flags)
                    w.u8(r::flag, f);
                out.rows.back().rows.push_back(std::move(w));
            }
        }
    if (defs && pkg) {
        RowDesc d = minor_updates_row();
        LinkWriter w;
        w.str(r::key, d.id).str(r::label, "AUTO UPDATE").str(r::pivot, "firmware").u8(r::kind, d.kind);
        for (const std::string& v : d.values)
            w.str(r::value, v);
        for (const std::string& v : d.words)
            w.str(r::word, v);
        for (uint8_t f : d.flags)
            w.u8(r::flag, f);
        out.rows.push_back({"firmware", {}});
        out.rows.back().rows.push_back(std::move(w));
    }
    for (const std::string& l : live)
        out.live += l;
    if (defs && web) {
        auto empty = [](const LinkPivot& pv) { return pv.rows.empty(); };
        out.rows.erase(std::remove_if(out.rows.begin(), out.rows.end(), empty), out.rows.end());
        out.legacy.erase(std::remove_if(out.legacy.begin(), out.legacy.end(), empty), out.legacy.end());
    }
    return out;
}

bool App::link_led_rows() const
{
    for (const LiveRow& x : link_memo_.rows)
        if (x.key == K::Led)
            return true;
    return false;
}

uint64_t App::link_through() const
{
    return marks_ ? hash64(marks_->through()) : 0;
}

std::string App::link_settings(int64_t now, bool web, LinkPages pages) const
{
    bool rich = pages != LinkPages::None;
    std::vector<std::string> keys;
    if (!web)
        keys = {"btCodec", "btCodecHeadphones", "saverSeconds"};
    link_gen(now);
    for (const LiveRow& x : link_memo_.rows)
        if (x.d.ini && (!web || x.d.web))
            keys.push_back(x.d.id);
    if (rich && link_led_rows())
        for (int i = 0; i < kLedSlots; i++) {
            keys.push_back(led_slot_key((LedSlot)i));
            keys.push_back(led_slot_level_key((LedSlot)i));
        }
    if (rich && board::kPlayerPkg)
        keys.push_back(minor_updates_row().id);
    Prefs shown = prefs();
    if (usb_dac_on())
        shown.usb_mode = UsbMode::Audio;
    if (!board::kUsbCleared)
        shown.usb_mode = UsbMode::Charge;
    shown.radio = shown.radio_on(air_seen_ > 0) ? RadioShown::On : RadioShown::Off;
    std::shared_ptr<const Snapshot> s = link_library();
    if (!web && shown.artists == ArtistsBy::Album && s && s->tracks() && !link_artist_list())
        shown.artists = ArtistsBy::Track;
    std::string out, all = prefs_text(shown).s;
    size_t at = 0;
    while (at < all.size()) {
        size_t nl = all.find('\n', at);
        std::string line = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at + 1);
        at = nl == std::string::npos ? all.size() : nl + 1;
        std::string k = line.substr(0, line.find('='));
        if (std::find(keys.begin(), keys.end(), k) != keys.end())
            out += line;
    }
    if (board::kHasHold && pages == LinkPages::Hold)
        for (size_t i = 0; i < std::size(kHoldIds); i++)
            out += std::string(kHoldIds[i]) + (shown.hold_set & kHoldClasses[i].bits ? "=on\n" : "=off\n");
    if (web) {
        char b[32];
        snprintf(b, sizeof b, "throughPick=%016llx\n", (unsigned long long)link_through());
        out += b;
    }
    return out;
}

void App::link_eq_names(int o, LinkEq& e) const
{
    e.names.clear();
    e.graphic_names.clear();
    if (o == kEqSlots - 1 && !eqs_.headset().empty())
        e.names.push_back({"default", row_upper("default (" + eqs_.default_text() + ")")});
    e.names.push_back({"off", "OFF"});
    e.names.push_back({"custom", "CUSTOM"});
    for (const EqSource& s : eqs_.sources())
        e.names.push_back({s.path, s.name, eqs_.device(s.path)});
    if (o == kEqSlots - 1 && !eqs_.headset().empty())
        e.graphic_names.push_back({"default", row_upper("default (" + eqs_.default_text() + ")")});
    e.graphic_names.push_back({"off", "OFF"});
    e.graphic_names.push_back({"flat", "FLAT"});
    for (const EqGraphicSource& g : eqs_.graphics())
        e.graphic_names.push_back({g.path, g.name, true});
    e.graphic_names.push_back({"custom", "CUSTOM"});
}

void App::link_eq_values(int o, LinkEq& e) const
{
    namespace pt = proto::tag::Profile;
    namespace bt = proto::tag::Band;
    e.key = eqs_.following(o) ? "default" : eqs_.key(o);
    e.on = eqs_.on(o);
    e.target = eqs_.target(o);
    e.headset.clear();
    if (o == kEqSlots - 1 && !eqs_.headset().empty())
        e.headset = eqs_.headset_name();
    EqPaneRows r = eq_pane_rows(eqs_, o);
    e.has_total = r.has_total;
    e.total10 = r.total10;
    e.total_off = row_upper(r.total_off);
    e.has_peak = r.peak && r.has_peak;
    e.peak10 = r.peak10;
    e.origin = r.origin;
    e.act.clear();
    for (EqAct a : r.acts)
        e.act.push_back(kActOps[(int)a]);
    const EqProfileI* parametric = &eqs_.custom(o);
    for (const EqSource& s : eqs_.sources())
        if (s.path == eqs_.key(o))
            parametric = &s.profile;
    const EqProfileI& p = *parametric;
    e.graphic = eqs_.graphic(o);
    e.graphic_key = eqs_.following(o) ? "default" : eqs_.preset(o);
    e.gains = LinkWriter();
    if (eqs_.preset(o) != "off" && !eqs_.preset_missing(o)) {
        int g[fa::kEqStageBands];
        for (int i = 0; i < fa::kEqStageBands; i++)
            g[i] = eqs_.gain(o, i);
        graphic_wire(g, e.gains);
    }
    e.ints = LinkWriter();
    e.ints.i32(pt::preamp10, p.preamp10);
    if (p.auto_preamp)
        e.ints.flag(pt::autoPreamp, true);
    for (int i = 0; i < p.count; i++) {
        const EqBandI& b = p.bands[i];
        LinkWriter w;
        w.u8(bt::type, band_wire(b.type)).i32(bt::grid, b.grid).i32(bt::milliHz, b.milli_hz).i32(bt::gain10, b.gain10)
            .i32(bt::q100, b.q100);
        e.ints.rec(pt::band, w);
    }
}

std::vector<LinkEqSlot> App::link_eq_slots() const
{
    std::vector<LinkEqSlot> out;
    for (int o = 0; o < kEqOutputs; o++)
        out.push_back({eq_output_key(o), row_upper(eq_output_key(o))});
    for (int o = 0; o < kEqOutputs; o++)
        out.push_back({std::string("ear") + eq_output_key(o), row_upper(o ? "correction bluetooth" : "correction jack")});
    return out;
}

std::vector<uint8_t> App::link_band_types() const { return {std::begin(kBandTypes), std::end(kBandTypes)}; }

}
