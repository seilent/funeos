#include "btpage.h"

#include <algorithm>
#include <cctype>

#include "../lib/util.h"
#include "accent.h"
#include "prefs.h"
#include "settings.h"
#include "size.h"

namespace fd {

namespace {

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms_of(fx t) { return t >> kFxBits; }

constexpr fx kNameBase = tok::page_contentTop + tok::btNameDrop;
fx state_base() { return tok::page_contentTop + sz().btStateDrop; }
fx row_top() { return tok::page_contentTop + sz().btRowDrop; }

fx name_cap_top() { return kNameBase - fx_mul(tok::capHeight, tok::type_npArtist_size); }

std::string lower(std::string s)
{
    for (char& ch : s)
        ch = (char)std::tolower((unsigned char)ch);
    return s;
}

uint64_t hash_path(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : s)
        h = (h ^ ch) * 1099511628211ull;
    return h | 1;
}

Row phone_row(const BtPhone& p)
{
    Row r;
    r.primary = p.title;
    r.secondary = p.artist;
    r.ring = true;
    return r;
}

}

void BtPage::Rows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    const HRow& h = v[(size_t)row];
    out.primary = h.name;
    out.secondary = h.state;
    out.bold = true;
}

uint64_t BtPage::Rows::key(int row, int) const { return v[(size_t)row].search ? 1 : hash_path(v[(size_t)row].path) + 1; }

bool BtPage::Rows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void BtPage::start()
{
    if (board::kHosted)
        chrome_.measure(fonts_, "bluetooth", {"transmitter"});
    else
        chrome_.measure(fonts_, "bluetooth", {"receiver", "pairing", "transmitter", "eq", "settings"});
    list_.set_fonts(&fonts_);
    phones_list_.set_fonts(&fonts_);
    list_.attach(&rows_, sz().rowHeight, tok::page_contentTop, content_bottom());
    list_.press_rows = true;
    phones_list_.attach(&phones_, sz().rowHeight, phones_top(), content_bottom());
    phones_list_.press_rows = true;
    eq_.set_stages(true);
    eq_.start();
    settings_mix_.set(kOne);
}

Rect BtPage::content_rect() const { return {0, px(tok::page_contentTop), canvas_px(), px(content_bottom())}; }

Rect BtPage::phone_rect() const
{
    if (!phone_.active)
        return {};
    int reach = phone_glow_.reach();
    return Rect{0, px(row_top()) - reach, canvas_px(), px(phones_top()) + reach}.intersect(kScreen);
}

void BtPage::set_model(const BtModel& m, bool present, bool lost, int64_t now)
{
    BtPhone was = phone_;
    bool had_window = m_.window == BtWindow::Receiver;
    bool bonded = !m.bonding.empty() && (m.bonding != m_.bonding || m.pair_confirms != m_.pair_confirms);
    bool bond_changed = m.bonding != m_.bonding;
    if (m.bonding.empty() && !m_.bonding.empty() && focus_path_ == m_.bonding)
        focus_path_.clear();
    bool state = m.up == m_.up && m.companion == m_.companion;
    m_ = m;
    if (bonded)
        focus_path_ = m_.bonding;
    present_ = present;
    down_ = bt_down(m_, present_, lost);
    phone_ = bt_phone(m_);
    if (m_.switching || starting())
        press_.reset();
    if (eqs_ && eq_output() != eq_.output() % kEqOutputs) {
        eq_.open(eqs_, eq_output(), now);
        dirty_ = true;
    }
    if (phone_.connected && !was.connected)
        ring_pulse_ = now;
    if (phone_.active && !was.active)
        phone_focus_ = 1;
    build(now);
    if (((had_window && m_.window == BtWindow::None && phone_.connected) || bonded) && pivot_ == Pairing)
        land_pivot(Phone, now);
    bool shown = state && phone_.title == was.title && phone_.artist == was.artist && phone_.active == was.active &&
                 phone_.connected == was.connected && m_.window == shown_window_ && m_.switching == shown_switching_ &&
                 down_ == shown_down_;
    shown_window_ = m_.window;
    shown_switching_ = m_.switching;
    shown_down_ = down_;
    if (!shown || rows_changed_ || name_ != shown_name_ || m_.alias != shown_alias_ || bond_changed) {
        rev_++;
        dirty_ = true;
    }
    shown_name_ = name_;
    shown_alias_ = m_.alias;
}

void BtPage::set_jack_first(bool on, bool usb, int64_t now)
{
    if (on == jack_first_ && usb == usb_first_)
        return;
    jack_first_ = on;
    usb_first_ = usb;
    build(now);
    dirty_ = dirty_ || rows_changed_;
}

void BtPage::set_no_output(bool on, int64_t now)
{
    if (on == no_output_)
        return;
    no_output_ = on;
    build(now);
}

void BtPage::build(int64_t now)
{
    std::string was = state_;
    if (phone_.connected) {
        name_ = phone_.name;
        path_ = phone_.path;
    } else if (const BtDevice* d = bt_device(m_, m_.last_phone)) {
        name_ = d->alias.empty() ? d->address : d->alias;
        path_ = d->path;
    } else if (!m_.last_phone.empty() && !m_.last_phone_name.empty()) {
        name_ = m_.last_phone_name;
        path_ = m_.last_phone;
    } else {
        name_.clear();
        path_.clear();
    }
    const BtDevice* bd = bt_device(m_, path_);
    bool rx = m_.role == BtRole::Receiver, tx = m_.role == BtRole::Headphones;
    bool role_switch = m_.switching && m_.role_switch;
    bool link = rx && bd && bt_audio_peer(m_) == bd && bd->path != m_.handoff_hold;
    if (down_)
        state_ = "unavailable";
    else if (starting() && !m_.stopped && !name_.empty())
        state_ = "starting";
    else if (rx && no_output_ && (phone_.active || link))
        state_ = "no audio output";
    else if (phone_.active)
        state_ = "playing";
    else if (link)
        state_ = "connected";
    else if (rx && !path_.empty() && path_ == m_.connect_target)
        state_ = "connecting";
    else if (rx && !path_.empty() && path_ == m_.connect_failed)
        state_ = "could not connect";
    else if (phone_.connected || name_.empty())
        state_.clear();
    else
        state_ = "not connected";
    std::string codec = codec_of(path_, "A2DP-sink");
    if (!down_ && (phone_.active || link) && !codec.empty())
        state_ += ", " + codec;
    if (role_switch)
        state_.clear();
    if (state_ != was) {
        rev_++;
        dirty_ = true;
    }
    std::vector<HRow> v;
    HRow search;
    search.search = true;
    search.name = "search";
    if (down_)
        search.state = "unavailable";
    else if (off())
        search.state = "bluetooth off";
    else if (m_.window == BtWindow::Source)
        search.state = "searching";
    v.push_back(search);
    std::vector<HRow> heads;
    for (const BtDevice& d : m_.devices) {
        if (!d.paired || !bt_sink(d) || (m_.companion && d.path == m_.companion_phone))
            continue;
        HRow h;
        h.path = d.path;
        h.name = d.alias.empty() ? d.address : d.alias;
        h.connected = d.connected && m_.role == BtRole::Headphones;
        bool open = false;
        for (const BtPcm& c : m_.pcms)
            open = open || (tx && c.device == d.path && c.transport == "A2DP-source" && c.opened && !c.stray);
        std::string codec = codec_of(d.path, "A2DP-source");
        bool a2dp = false;
        for (const BtPcm& c : m_.pcms)
            a2dp = a2dp || (c.device == d.path && c.transport == "A2DP-source" && !c.stray);
        h.audio = a2dp || (board::kHosted && h.connected);
        h.connecting = tx && d.path == m_.connect_target;
        if (open)
            h.state = "playing";
        else if (h.connecting)
            h.state = "connecting";
        else if (h.connected && a2dp)
            h.state = "connected";
        else if (jack_first_)
            h.state = usb_first_ ? "usb dac in use" : "jack in use";
        else if (tx && d.path == m_.connect_failed)
            h.state = "could not connect";
        else if (h.connected)
            h.state = "connected";
        if ((open || (h.connected && d.path != m_.connect_target)) && !codec.empty())
            h.state += ", " + codec;
        if (role_switch)
            h.state.clear();
        heads.push_back(h);
    }
    std::stable_sort(heads.begin(), heads.end(), [](const HRow& a, const HRow& b) { return lower(a.name) < lower(b.name); });
    std::vector<HRow> found;
    for (const BtDevice& d : m_.devices) {
        if (d.paired || !bt_audio_sink(d))
            continue;
        HRow h;
        h.path = d.path;
        h.name = d.alias.empty() ? d.address : d.alias;
        h.found = true;
        h.state = d.path == m_.pair_target       ? "pairing"
                  : m_.pin_needed.count(d.path) ? "pin needed"
                  : d.path == m_.pair_failed    ? "could not pair"
                                                : "not paired";
        found.push_back(h);
    }
    std::stable_sort(found.begin(), found.end(), [](const HRow& a, const HRow& b) { return lower(a.name) < lower(b.name); });
    heads.insert(heads.end(), found.begin(), found.end());
    for (HRow& h : heads)
        v.push_back(h);
    std::vector<HRow> ph;
    for (const BtDevice& d : m_.devices) {
        bool bonding = d.path == m_.bonding && !d.paired;
        if ((bonding ? bt_sink_only(d) : !d.paired || !bt_source(d)) || d.path == path_)
            continue;
        HRow h;
        h.path = d.path;
        h.name = d.alias.empty() ? d.address : d.alias;
        h.connected = d.connected && m_.role == BtRole::Receiver;
        h.state = role_switch ? "" : bonding ? "pairing" : !down_ && h.connected ? "connected" : "";
        h.found = bonding;
        ph.push_back(h);
    }
    std::stable_sort(ph.begin(), ph.end(), [](const HRow& a, const HRow& b) { return lower(a.name) < lower(b.name); });
    bool moved = phones_list_.top() != phones_top(), phones_changed = ph != phones_.v || moved;
    if (ph != phones_.v) {
        uint64_t key = phones_list_.model() && phones_list_.model()->count() ? phones_list_.focus_key() : 0;
        phones_.v = std::move(ph);
        phones_list_.reset_model(&phones_, now, key);
        phones_list_.invalidate();
    }
    if (moved)
        phones_list_.set_top(phones_top());
    rows_changed_ = v != rows_.v || phones_changed;
    if (v != rows_.v) {
        uint64_t key = list_.model() && list_.model()->count() ? list_.focus_key() : 0;
        rows_.v = std::move(v);
        list_.reset_model(&rows_, now, key);
        list_.invalidate();
    }
    if (phone_focus_ == 1 && !phone_.active)
        phone_focus_ = 0;
    if (phone_focus_ == 2 && phones_.v.empty())
        phone_focus_ = phone_.active ? 1 : 0;
    if (phone_focus_ == 0 && !block_focusable())
        phone_focus_ = phone_.active ? 1 : phones_.v.empty() ? 0 : 2;
    apply_focus(now);
}

void BtPage::land_pivot(int p, int64_t now)
{
    if (board::kHosted) {
        pivot_ = Headphones;
        chrome_.set_active(0);
    } else if (visible_) {
        switch_pivot(p, now);
    } else {
        pivot_ = p;
        chrome_.set_active(p);
    }
}

void BtPage::focus_device(const std::string& path, int64_t now)
{
    focus_path_ = path;
    apply_focus(now);
}

void BtPage::apply_focus(int64_t now)
{
    if (focus_path_.empty())
        return;
    if (focus_path_ == path_ && block_focusable()) {
        focus_path_.clear();
        move_phone(0, now);
        return;
    }
    for (int r = 0; r < phones_.count(); r++)
        if (phones_.v[(size_t)r].path == focus_path_) {
            focus_path_.clear();
            move_phone(2, now);
            phones_list_.set_focus(r, 0, now, true);
            phones_list_.ensure_visible(now);
            dirty_ = true;
            return;
        }
    for (int r = 0; r < rows_.count(); r++)
        if (rows_.v[(size_t)r].path == focus_path_) {
            focus_path_.clear();
            list_.set_focus(r, 0, now, true);
            list_.ensure_visible(now);
            dirty_ = true;
            return;
        }
}

std::string BtPage::codec_of(const std::string& path, const char* transport) const
{
    for (const BtPcm& c : m_.pcms)
        if (!path.empty() && c.device == path && c.transport == transport && !c.stray && !c.codec.empty())
            for (BtCodec b : {BtCodec::Ldac, BtCodec::Aptx, BtCodec::Aac, BtCodec::Sbc})
                if (lower(c.codec).rfind(codec_word(b), 0) == 0)
                    return codec_word(b);
    return "";
}

fx BtPage::phones_top() const { return row_top() + (phone_.active ? sz().rowHeight : 0); }

const Row& BtPage::phone_laid() const
{
    uint64_t key = stamp_mix({hash64(phone_.title), hash64(phone_.artist), (uint64_t)fonts_.faces_ready(),
                              (uint64_t)(uint32_t)ppu()});
    if (key != phone_key_) {
        phone_key_ = key;
        phone_row_ = phone_row(phone_);
        list_row_lines(fonts_, phone_row_, phone_row_.lines, 1);
    }
    return phone_row_;
}

bool BtPage::pressed_item() const
{
    if (pivot_ == Eq)
        return eq_.pressed_item();
    if (pivot_ == Phone)
        return (touch_phones_ && phones_list_.pressed_row() >= 0) || (touch_block_ && touch_down_ && block_focusable());
    return touch_list_ && list_.pressed_row() > 0;
}

void BtPage::open(int pivot, int64_t now)
{
    pivot_ = board::kHosted ? (int)Headphones : std::clamp(pivot, (int)Phone, (int)Settings);
    focus_path_.clear();
    eq_.open(eqs_, eq_output(), now);
    motion_.end();
    chrome_.set_active(board::kHosted ? 0 : pivot_);
    phone_focus_ = phone_.active ? 1 : block_focusable() || phones_.v.empty() ? 0 : 2;
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    phones_list_.set_focus(0, 0, now, false);
    phones_list_.scroll().set(0);
    settings_prev_ = -1;
    settings_mix_.set(kOne);
    cancel_touch();
    press_.reset();
    reset_presses();
    dirty_ = true;
}

void BtPage::move_setting(int to, int64_t now)
{
    if (to != settings_focus()) {
        settings_prev_ = settings_focus();
        settings_mix_.run(now, 0, kOne, ms_of(tok::motion_focusAlpha), Curve::Linear);
    }
    settings_focus_ = to;
    if (key_glow_ && glow_.key() >= 0 && glow_.key() != settings_focus()) {
        std::swap(glow_, back_glow_);
        back_glow_.fade(now);
        glow_.down(settings_focus(), now);
        press_dirty_ = true;
    }
}

void BtPage::move_phone(int to, int64_t now)
{
    if (to == phone_focus_ || (to == 1 && !phone_.active) || (to == 0 && !block_focusable()) ||
        (to == 2 && phones_.v.empty()))
        return;
    if (to == 2)
        phones_list_.set_focus(0, 0, now, false);
    phone_press_.cancel(now);
    phone_focus_ = to;
    dirty_ = true;
}

void BtPage::unpress_focus(int64_t now)
{
    if (was_phone_ >= 0) {
        phone_focus_ = was_phone_;
        was_phone_ = -1;
        dirty_ = true;
    }
    list_.unpress_focus(now);
    phones_list_.unpress_focus(now);
    eq_.list().unpress_focus(now);
}

void BtPage::land(bool kept)
{
    motion_.end();
    chrome_.land();
    eq_.land();
    dirty_ = dirty_ || !kept;
}

void BtPage::cancel_touch()
{
    touch_down_ = touch_list_ = touch_phones_ = touch_block_ = false;
    press_.drop();
    phone_press_.drop();
    list_.cancel();
    phones_list_.cancel();
    press_dirty_ = glow_.off() || press_dirty_;
    press_dirty_ = back_glow_.off() || press_dirty_;
    key_glow_ = false;
    eq_.cancel_touch();
}

bool BtPage::step(int64_t now)
{
    bool moved = list_.step(now);
    moved = phones_list_.step(now) || moved;
    return pivot_ == Eq ? eq_.list().step(now) || moved : moved;
}

bool BtPage::header_pressed() const
{
    if (pivot_ == Eq)
        return eq_.touch_held() && chrome_.header_hit(eq_.touch_x(), eq_.touch_y());
    return touch_down_ && !touch_list_ && chrome_.header_hit(touch_x_, touch_y_);
}

void BtPage::to_top(int64_t now)
{
    if ((pivot_ == Headphones && list_.to_top(now)) || (pivot_ == Phone && phones_list_.to_top(now)))
        dirty_ = true;
}

void BtPage::switch_pivot(int p, int64_t now, int dir)
{
    if (board::kHosted)
        return;
    int n = pivots();
    if (n <= 1)
        return;
    p = std::clamp(p, (int)Phone, (int)Settings);
    if (p == pivot_)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    cancel_touch();
    if (pivot_ == Eq)
        eq_.close(now);
    if (p == Eq)
        eq_.open(eqs_, eq_output(), now);
    reset_presses();
    if (!scratch_.px) {
        pivot_ = p;
        chrome_.set_active(p);
        fade_.show(now);
        dirty_ = true;
        return;
    }
    land();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(pivot_, p, n);
    pivot_ = p;
    fade_.show(now);
    if (p == Headphones) {
        list_.set_focus(0, 0, now, false);
        list_.scroll().set(0);
    }
    chrome_.switch_to(p, now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void BtPage::leave(int64_t now)
{
    Canvas sc(motion_.out());
    Rect area = content_rect();
    sc.set_clip(area);
    page_ground(sc, area, ui_scheme());
    fonts_.begin_frame(-1);
    draw_content(sc, now, false);
    fonts_.begin_frame(kGlyphCap);
    keep_leave(now);
}

void BtPage::keep_leave(int64_t now)
{
    from_pivot_ = pivot_;
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void BtPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp()))
        leave(now);
}

uint64_t BtPage::pane_stamp() const
{
    return stamp_mix({rev_, (uint64_t)pivot_, list_.gen(), (uint64_t)list_.offset(), phones_list_.gen(),
                      (uint64_t)phones_list_.offset(), eq_.list().gen(), (uint64_t)eq_.list().offset(),
                      (uint64_t)scheme_gen()});
}

void BtPage::post(BtCommand::Type t, const std::string& path, const std::string& value)
{
    if (!send_)
        return;
    BtCommand c;
    c.type = t;
    c.path = path;
    c.value = value;
    send_->post(c);
}

bool BtPage::retry()
{
    if (!down_)
        return false;
    post(BtCommand::Page);
    return true;
}

BtPage::Act BtPage::block_action()
{
    if (retry())
        return Act::None;
    if (!block_focusable())
        return m_.role == BtRole::Receiver && m_.last_phone.empty() && phones_.count() == 0 ? Act::NoPhone : Act::None;
    if (phone_.connected) {
        bool play = !phone_.playing();
        post(BtCommand::Player, phone_.path, play ? "Play" : "Pause");
        return play ? Act::Played : Act::None;
    }
    if (m_.role != BtRole::Receiver)
        post(BtCommand::PhoneSelect, path_);
    else
        return Act::NoPhone;
    return Act::None;
}

void BtPage::phone_action(int row)
{
    if (retry() || row < 0 || row >= phones_.count() || phones_.v[(size_t)row].found)
        return;
    post(BtCommand::PhoneSelect, phones_.v[(size_t)row].path);
}

void BtPage::ring_action()
{
    if (retry() || m_.window == BtWindow::Receiver)
        return;
    post(BtCommand::Pairing);
}

void BtPage::headset_action(int row)
{
    if (retry() || row < 0 || row >= rows_.count())
        return;
    const HRow& h = rows_.v[(size_t)row];
    if (h.search) {
        if (m_.window != BtWindow::Source && !off())
            post(BtCommand::Search);
        return;
    }
    if (off())
        return;
    if (h.found) {
        if (h.path != m_.pair_target)
            post(BtCommand::Pair, h.path);
        return;
    }
    bool dropping = m_.role == BtRole::Headphones && m_.dropping.count(h.path);
    post(h.connected && (h.audio || h.connecting) && !dropping ? BtCommand::Disconnect : BtCommand::Connect, h.path);
}

std::vector<BtPage::HRow> BtPage::known() const
{
    std::vector<HRow> out;
    bool rx = m_.role == BtRole::Receiver;
    if (rx && block_focusable()) {
        HRow h;
        h.path = path_;
        h.name = name_;
        h.state = state_;
        h.connected = phone_.connected;
        out.push_back(h);
    }
    for (const HRow& h : rx ? phones_.v : rows_.v)
        if (!h.search && !h.found)
            out.push_back(h);
    return out;
}

BtPage::Act BtPage::tile_act(const std::string& path)
{
    if (m_.switching || starting() || m_.role != BtRole::Receiver || path.empty() || path != path_ || !phone_.connected)
        return known_act(path);
    if (!retry())
        post(BtCommand::Disconnect, path);
    return Act::None;
}

BtPage::Act BtPage::known_act(const std::string& path)
{
    if (m_.switching || starting() || path.empty())
        return Act::None;
    if (m_.role != BtRole::Receiver) {
        for (int r = 0; r < rows_.count(); r++)
            if (rows_.v[(size_t)r].path == path) {
                headset_action(r);
                break;
            }
        return Act::None;
    }
    if (path == path_)
        return block_action();
    for (int r = 0; r < phones_.count(); r++)
        if (phones_.v[(size_t)r].path == path) {
            phone_action(r);
            break;
        }
    return Act::None;
}

std::vector<BtPage::RailRow> BtPage::rail_rows(int pivot, bool track) const
{
    std::vector<RailRow> out;
    bool live = !m_.switching && !starting();
    if (pivot == Phone) {
        bool bare = !block_focusable(), ask = m_.role == BtRole::Receiver && m_.last_phone.empty() && phones_.v.empty();
        out.push_back({rail_name(), bare ? std::string() : state_, path_, (int)RailKey::Block,
                       live && (down_ || !bare || ask), !bare});
        if (track && phone_.active)
            out.push_back({phone_.title, phone_.artist, "", (int)RailKey::Track, live, true});
        for (const HRow& h : phones_.v)
            out.push_back({h.name, h.state, h.path, (int)RailKey::Known, live && (down_ || !h.found), true});
    } else if (pivot == Headphones) {
        for (const HRow& h : rows_.v) {
            bool source = m_.window == BtWindow::Source, busy = h.search ? source || off() : h.path == m_.pair_target;
            bool counts = h.search && source && !down_ && !off();
            out.push_back({h.name, counts ? std::string() : h.state, h.path,
                           (int)(h.search ? RailKey::Search : RailKey::Device), live && (down_ || !busy), !h.search});
        }
    } else if (pivot == Pairing) {
        out.push_back({bt_own_name(m_), "", "", (int)RailKey::OwnName,
                       live && (down_ || m_.window != BtWindow::Receiver), true});
        std::string open = m_.window == BtWindow::Receiver ? "pair from your phone, go back to stop"
                           : bond_pending()                ? ""
                                                           : "tap the name so devices can find this dap";
        std::string app = down_ || !board::kCompanionCleared ? ""
                          : m_.companion                     ? "Pair the phone app in Settings > System"
                                                             : "Turn on the phone app in Settings > System";
        if (down_)
            open = empty_words();
        for (const std::string& s : {open, app})
            if (!s.empty())
                out.push_back({s, "", s, (int)RailKey::Hint, false, false, true});
    } else if (pivot == Settings) {
        for (int i = 0; i < settings_rows(); i++) {
            Act a = settings_act(i);
            RailKey k = a == Act::Codec ? RailKey::Codec : a == Act::Hybrid ? RailKey::Hybrid : RailKey::Audio;
            out.push_back({settings_title(i), settings_value(i), "", (int)k, live});
        }
    }
    return out;
}

std::string BtPage::rail_count(int64_t now) const
{
    if (pivot_ == Pairing)
        return pairing_state(now);
    if (pivot_ == Headphones && m_.window == BtWindow::Source && !down_ && !off())
        return "searching " + std::to_string(bt_seconds(m_, now));
    return "";
}

void BtPage::show_pivot(int p, int64_t now)
{
    cancel_touch();
    if (pivot_ == Eq && p != Eq)
        eq_.close(now);
    if (p == Eq)
        eq_.open(eqs_, eq_output(), now);
    pivot_ = p;
    chrome_.set_active(p);
    dirty_ = true;
}

bool BtPage::aim(int key, const std::string& path, int64_t now)
{
    auto at = [&](const std::vector<HRow>& v) {
        for (size_t i = 0; i < v.size(); i++)
            if (!v[i].search && v[i].path == path)
                return (int)i;
        return -1;
    };
    int r = -1;
    switch ((RailKey)key) {
    case RailKey::Block:
        move_phone(0, now);
        return path == path_;
    case RailKey::Known:
        if (r = at(phones_.v); r < 0)
            return false;
        move_phone(2, now);
        phones_list_.set_focus(r, 0, now, false);
        return true;
    case RailKey::Device:
        if (r = at(rows_.v); r < 0)
            return false;
        list_.set_focus(r, 0, now, false);
        return true;
    case RailKey::Search:
        list_.set_focus(0, 0, now, false);
        return true;
    default:
        return true;
    }
}

BtPage::Act BtPage::pick(int key, const std::string& path, int64_t now)
{
    if (m_.switching || starting() || !aim(key, path, now))
        return Act::None;
    switch ((RailKey)key) {
    case RailKey::Block:
        return block_action();
    case RailKey::Known:
        phone_action(phones_list_.focus_row());
        return Act::None;
    case RailKey::Track:
        return phone_.active ? Act::NowPlaying : Act::None;
    case RailKey::Search:
    case RailKey::Device:
        headset_action(list_.focus_row());
        return Act::None;
    case RailKey::OwnName:
        ring_action();
        return Act::None;
    case RailKey::Codec:
        return Act::Codec;
    case RailKey::Hybrid:
        return hybrid_row() ? Act::Hybrid : Act::None;
    case RailKey::Audio:
        return m_.role == BtRole::Headphones ? Act::Bluetooth : Act::None;
    case RailKey::Hint:
        break;
    }
    return Act::None;
}

bool BtPage::header_closes() const
{
    bool receiver = m_.window == BtWindow::Receiver || m_.pending == BtWindow::Receiver;
    bool source = m_.window == BtWindow::Source || m_.pending == BtWindow::Source;
    return (pivot_ == Pairing && receiver) || (pivot_ == Headphones && source);
}

BtPage::Act BtPage::header_action()
{
    if (header_closes()) {
        post(BtCommand::CloseWindow);
        return Act::None;
    }
    return Act::Back;
}

bool BtPage::play_key()
{
    if ((pivot_ != Phone && pivot_ != Eq) || !phone_.connected || phone_.active || m_.switching || starting())
        return false;
    post(BtCommand::Player, phone_.path, phone_.playing() ? "Pause" : "Play");
    return true;
}

bool BtPage::phone_target(std::string& path, std::string& name) const
{
    if (pivot_ != Phone)
        return false;
    int r = touch_phones_ ? phones_list_.pressed_row() : !touch_down_ && phone_focus_ == 2 ? phones_list_.focus_row() : -1;
    if (r >= 0 && r < phones_.count() && phones_.v[(size_t)r].found)
        return false;
    if (r >= 0 && r < phones_.count()) {
        path = phones_.v[(size_t)r].path;
        name = phones_.v[(size_t)r].name;
        return true;
    }
    bool block = touch_down_ ? touch_block_ : phone_focus_ == 0;
    if (!block || !block_focusable() || path_.empty())
        return false;
    path = path_;
    name = name_;
    return true;
}

bool BtPage::headset_target(std::string& path, std::string& name) const
{
    if (pivot_ != Headphones)
        return false;
    int r = list_.pressed_row() >= 0 ? list_.pressed_row() : list_.focus_row();
    if (r <= 0 || r >= rows_.count() || rows_.v[(size_t)r].found)
        return false;
    path = rows_.v[(size_t)r].path;
    name = rows_.v[(size_t)r].name;
    return true;
}

std::string BtPage::pairing_state(int64_t now) const
{
    if (down_)
        return "unavailable";
    if (m_.window == BtWindow::Receiver)
        return "pairing " + std::to_string(bt_seconds(m_, now));
    return bond_pending() ? "pairing" : "";
}

bool BtPage::bond_pending() const
{
    const BtDevice* d = bt_device(m_, m_.bonding);
    return !m_.bonding.empty() && (!d || !d->paired);
}

std::string BtPage::hint() const
{
    if (down_)
        return "bluetooth unavailable";
    std::string h;
    if (m_.window == BtWindow::Receiver)
        h = "pair from your device, tap bluetooth to stop. ";
    else if (!bond_pending())
        h = "tap the ring so devices can find this dap. ";
    if (!board::kCompanionCleared)
        return h.empty() ? h : h.substr(0, h.size() - 2);
    return h + app_words();
}

bool BtPage::text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip)
{
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    bool ok = c.clip().empty() || fonts_.draw(c, st, s.c_str(), x64, base, kWhite, a);
    c.set_clip(keep);
    return ok;
}

void BtPage::warm_phone(const BtPhone& p, std::vector<WarmText>& out) { warm_list_row(phone_row(p), out); }

void BtPage::draw_phone(Canvas& c, int64_t now, bool hide_focus)
{
    Rect clip{px(tok::hubEdge), px(tok::page_contentTop), px(canvas_w() - tok::hubEdge), px(content_bottom())};
    std::string line = one_line(fonts_, role::npArtist.style(), name_, clip.x1 * 64 - to64(tok::hubEdge));
    int d = mark_drop(fonts_, role::npArtist.style(), line, to64(tok::hubEdge), clip, px(kNameBase), clip.y0);
    fx na = phone_focus_ == 0 ? role::npArtist.alpha : tok::type_listPrimary_alphaDim;
    PageInk name(c, InkRole::Plane, kPgTitle);
    bool ok = text(c, role::npArtist.style(), line, to64(tok::hubEdge), px(kNameBase) + std::max(0, d), alpha256(na),
                   clip) &&
              d >= 0;
    bool bare = name_.empty() && phones_.v.empty() && !phone_.active;
    PageInk state(c, InkRole::Sub, kPgStatus);
    if (bare && (down_ || (!starting() && !m_.switching)))
        ok = text(c, role::quickplayHint.style(), !down_ ? "no devices" : hint(),
                  to64(tok::hubEdge), px(tok::page_contentTop + tok::qpHintDrop), alpha256(role::quickplayHint.alpha),
                  clip) &&
             ok;
    if (!bare || !down_)
        ok = text(c, sz().listCount.style(), state_, to64(tok::hubEdge), px(state_base()),
                  alpha256(sz().listCount.alpha), Rect{0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}) &&
             ok;
    if (phone_.active) {
        const Row& r = phone_laid();
        bool f = phone_focus_ == 1;
        fx a = f ? tok::type_listPrimary_alpha : tok::type_listPrimary_alphaDim;
        PressGlow* glow = rest_ ? nullptr : phone_glow_.follow(0, phone_press_.look(now), phone_press_.framed(now));
        ok = draw_list_row(c, fonts_, &glyphs_, r, px(row_top()), a, f && !hide_focus, glow, now) && ok;
    }
    ListView& l = phones_list_;
    int n = phones_.count();
    Rect keep = c.clip();
    c.set_clip(Rect{0, px(l.top()), canvas_px(), px(content_bottom())}.intersect(keep));
    l.settle_view();
    for (int r = l.first_visible(); r <= l.last_visible() && r < n; r++) {
        int top = l.row_px(r);
        const Row& row = l.slot(r);
        bool focused = !hide_focus && phone_focus_ == 2 && r == l.focus_row();
        fx a = phone_focus_ == 2 ? l.row_alpha(r, now, tok::type_listPlaylist_alpha, tok::type_listPlaylist_alphaDim)
                                 : l.row_flat(r, tok::type_listPlaylist_alphaDim);
        ok = draw_list_row(c, fonts_, &glyphs_, row, top, a, focused, l.glow(r, now), now) && ok;
    }
    c.set_clip(keep);
    if (!ok)
        retry_ = true;
}

int BtPage::pairing_sweep(int64_t now) const
{
    return m_.window == BtWindow::Receiver ? 360 * bt_seconds(m_, now) / (tok::bt_pairingS >> kFxBits) : 0;
}

void BtPage::draw_pairing(Canvas& c, int64_t now)
{
    if (!pairing_.draw(c, fonts_, glyphs_, bt_own_name(m_), pairing_state(now), hint(), pairing_sweep(now),
                       !rest_         ? ring_scale(now)
                       : ring_hidden_ ? 0
                                      : kOne,
                       rest_ ? 0 : press_.look(now)))
        retry_ = true;
}

void BtPage::draw_headphones(Canvas& c, int64_t now, bool hide_focus)
{
    ListView& l = list_;
    int n = rows_.count();
    l.settle_view();
    for (int r = l.first_visible(); r <= l.last_visible() && r < n; r++) {
        int top = l.row_px(r);
        Row row = l.slot(r);
        const HRow& h = rows_.v[(size_t)r];
        if (h.search && m_.window == BtWindow::Source && !down_ && !off())
            row.secondary = "searching " + std::to_string(bt_seconds(m_, now));
        fx a = l.row_alpha(r, now, tok::type_listPlaylist_alpha, tok::type_listPlaylist_alphaDim);
        bool focused = !hide_focus && r == l.focus_row();
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, focused, l.glow(r, now), now))
            retry_ = true;
    }
}

bool BtPage::settings_box(int i, fx& x1, fx& y0, fx& y1) const
{
    lay();
    if (i < 0 || i >= settings_rows() || i + 1 >= (int)tops_.size())
        return false;
    x1 = canvas_w() - tok::hubEdge;
    y0 = tok::page_contentTop + (i ? tops_[(size_t)i] : 0);
    y1 = tok::page_contentTop + tops_[(size_t)i + 1];
    return true;
}

int BtPage::settings_hit(fx x, fx y) const
{
    fx x1, y0, y1;
    for (int i = 0; settings_box(i, x1, y0, y1); i++) {
        if (x >= x1 || y < y0)
            return -1;
        if (y < y1)
            return i;
    }
    return -1;
}

bool BtPage::phone_box(fx& y0, fx& y1) const
{
    y0 = row_top();
    y1 = phones_top();
    return phone_.active;
}

bool BtPage::phone_hit(fx y) const
{
    fx y0, y1;
    return phone_box(y0, y1) && y >= y0 && y < y1;
}

void BtPage::block_box(fx& x1, fx& y0, fx& y1) const
{
    x1 = canvas_w() - tok::hubEdge;
    y0 = name_cap_top();
    y1 = state_base();
}

bool BtPage::block_hit(fx x, fx y) const
{
    fx x1, y0, y1;
    block_box(x1, y0, y1);
    return x < x1 && y >= y0 && y < y1;
}

const char* BtPage::row_sub(int i) const
{
    return hybrid_row() && i == 0 ? SettingsPage::sub_of(SettingsPage::Key::BtHybrid) : nullptr;
}

void BtPage::lay() const
{
    int n = settings_rows();
    uint64_t key = stamp_mix({hash64(codec_), (uint64_t)audio_, (uint64_t)hybrid_, (uint64_t)n,
                              (uint64_t)m_.role, (uint64_t)fonts_.faces_ready(), (uint64_t)(uint32_t)ppu()});
    if (laid_ && key == laid_key_)
        return;
    laid_ = true;
    laid_key_ = key;
    size_t most = (size_t)(tok::textLines >> kFxBits);
    heights_.assign((size_t)n, 0);
    pads_.assign((size_t)n, 0);
    bands_.assign((size_t)n, 0);
    sub_ys_.assign((size_t)n, 0);
    row_lines_.assign((size_t)n, SettingsLines{});
    sub_lines_.assign((size_t)n, {});
    for (int i = 0; i < n; i++) {
        size_t k = (size_t)i;
        int h = settings_row_h(fonts_, role::pageRowTitle, settings_title(i), settings_value(i), {}, false, most,
                               &row_lines_[k]);
        bands_[k] = h;
        if (const char* s = row_sub(i)) {
            const SettingsLines& l = row_lines_[k];
            bands_[k] = settings_drawn_h(fonts_, role::pageRowTitle, l.title.size(), l.value.size());
            h = settings_sub_lay(fonts_, role::pageRowTitle, s, bands_[k], bands_[k], most, sub_lines_[k], pads_[k],
                                 sub_ys_[k]);
        }
        heights_[k] = h;
    }
    settings_tops(heights_, tops_);
}

BtPage::Act BtPage::settings_act(int row) const
{
    return row == settings_rows() - 1 ? Act::Codec : hybrid_row() ? Act::Hybrid : Act::Bluetooth;
}

void BtPage::draw_settings(Canvas& c, int64_t now)
{
    int n = settings_rows();
    for (int i = 0; i < n; i++) {
        if (rest_ && i == hide_whole_)
            continue;
        PressGlow* g = rest_ ? nullptr : glow_.key() == i ? &glow_ : back_glow_.key() == i ? &back_glow_ : nullptr;
        int top = row_px(i);
        size_t k = (size_t)i;
        fx mix = settings_mix(i, now);
        if (!draw_settings_row(c, fonts_, role::pageRowTitle, settings_title(i), settings_value(i), top + pads_[k],
                               mix, {}, false, g, now, false, false, bands_[k], (size_t)(tok::textLines >> kFxBits),
                               &row_lines_[k]))
            retry_ = true;
        if (!sub_lines_[k].empty() &&
            !draw_settings_sub(c, fonts_, sub_lines_[k], top, sub_ys_[k],
                               Rect{0, top, to64(canvas_w() - tok::hubEdge) >> 6, row_px(i + 1)},
                               alpha256(fx_lerp(tok::type_settingsSub_alphaDim, tok::type_settingsSub_alpha, mix))))
            retry_ = true;
    }
}

fx BtPage::settings_mix(int row, int64_t now) const
{
    if (rest_)
        return row == step_row_ ? (step_up_ ? kOne : 0) : row == rest_row_ ? kOne : 0;
    fx m = settings_mix_.at(now);
    return row == settings_focus() ? m : row == settings_prev_ ? kOne - m : 0;
}

int BtPage::row_px(int i) const
{
    lay();
    return px(tok::page_contentTop + tops_[(size_t)std::clamp(i, 0, (int)tops_.size() - 1)]);
}

Rect BtPage::row_rect(int i, int pad) const
{
    if (i < 0 || i >= settings_rows())
        return {};
    return Rect{0, row_px(i) - pad, canvas_px(), row_px(i + 1) + pad}.intersect(kScreen);
}

int BtPage::focus_part() const
{
    if (pivot_ == Settings)
        return 3 + settings_focus();
    if (pivot_ == Pairing)
        return 2;
    return pivot_ == Phone && phone_focus_ != 2 ? phone_focus_ : -1;
}

Rect BtPage::focus_part_rect(int part, int pad) const
{
    if (part > 2)
        return row_rect(part - 3, pad);
    if (part == 1)
        return phone_rect();
    if (part)
        return {};
    fx x1, y0, y1;
    block_box(x1, y0, y1);
    return Rect{0, px(y0) - pad, kPortraitW, px(y1) + pad}.intersect(kScreen);
}

uint64_t BtPage::row_stamp(int i) const { return stamp_mix({hash64(settings_title(i)), hash64(settings_value(i))}); }

void BtPage::row_parts(int i, int top, SettingsParts& p, const LineBox& box) const
{
    int h = row_px(i + 1) - row_px(i);
    size_t k = (size_t)std::clamp(i, 0, (int)heights_.size() - 1);
    p = settings_row_parts(fonts_, role::pageRowTitle, settings_title(i), settings_value(i), top + pads_[k], top + h,
                           {}, false, false, box, bands_[k], (size_t)(tok::textLines >> kFxBits), &row_lines_[k]);
    if (sub_lines_[k].empty())
        return;
    p.band = Rect{0, top, kPortraitW, top + h};
    p.sub = settings_sub_box(fonts_, sub_lines_[k], top, sub_ys_[k],
                             Rect{0, top, to64(canvas_w() - tok::hubEdge) >> 6, top + h}.intersect(p.band), box);
}

void BtPage::settings_touch(HeldRows& out, int64_t now) const
{
    int pad = std::max(glow_.reach(), back_glow_.reach());
    for (int r : {settings_focus(), focus_moving(now) ? settings_prev_ : -1, glow_.key(), back_glow_.key()})
        held_add(out, row_rect(r, pad));
}

void BtPage::phone_touch(HeldRows& out, int64_t now) const
{
    if (pivot_ == Phone && phone_.active && (!phone_press_.rest(now) || phone_glow_.key() >= 0))
        held_add(out, phone_rect());
}

PressGlow* BtPage::phone_glow(int64_t now, size_t& n, Rect& clip, int& a)
{
    if (pivot_ != Phone || !phone_.active)
        return nullptr;
    PressGlow* g = phone_glow_.follow(0, phone_press_.lit(now), phone_press_.framed(now));
    size_t k = g ? list_glow_lines(fonts_, phone_laid(), px(row_top()), true, 0, phone_text_, clip) : 0;
    if (!k)
        return nullptr;
    a = g->alpha_at(g->level_at(now), now);
    if (a <= 0)
        return nullptr;
    n = k;
    return g;
}

void BtPage::mark(int64_t now)
{
    rows_drawn_.clear();
    if (pivot_ == Settings)
        settings_touch(rows_drawn_, now);
    else if (ListView* l = press_list())
        l->touch_rows(rows_drawn_, now);
    else if (pivot_ == Eq)
        eq_.mark(now);
    phone_touch(rows_drawn_, now);
}

void BtPage::rows_rest(int64_t now)
{
    if (pivot_ == Settings) {
        press_dirty_ = false;
        if (glow_.key() >= 0 && !glow_.live(now))
            glow_.clear();
        if (back_glow_.key() >= 0 && !back_glow_.live(now))
            back_glow_.clear();
        glow_.mark_end(now);
        back_glow_.mark_end(now);
    }
    mark(now);
}

void BtPage::press_rows(int64_t now, HeldRows& out)
{
    if (pivot_ == Settings) {
        HeldRows drawn;
        settings_touch(drawn, now);
        held_owe(rows_drawn_, drawn, content_rect(), out);
    } else if (ListView* l = press_list()) {
        HeldRows drawn;
        l->touch_rows(drawn, now);
        phone_touch(drawn, now);
        held_owe(rows_drawn_, drawn, content_rect(), out);
    } else if (pivot_ == Eq) {
        eq_.press_rows(now, out);
    }
}

void BtPage::timed_rows(HeldRows& out, int64_t now) const
{
    if (pivot_ == Settings) {
        int pad = std::max(glow_.reach(), back_glow_.reach());
        if (focus_moving(now))
            for (int r : {settings_focus(), settings_prev_})
                held_add(out, row_rect(r, pad));
        for (const PressGlow* g : {&glow_, &back_glow_})
            if (g->live(now))
                held_add(out, row_rect(g->key(), g->reach()));
    } else if (pivot_ == Eq) {
        eq_.timed_rows(out, now);
    } else if (pivot_ == Phone || pivot_ == Headphones) {
        (pivot_ == Phone ? phones_list_ : list_).timed_rows(out, now);
        if (pivot_ == Phone && phone_.active && (!phone_press_.rest(now) || phone_glow_.live(now)))
            held_add(out, phone_rect());
    }
}

void BtPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    if (pivot_ == Phone)
        draw_phone(c, now, hide_focus);
    else if (pivot_ == Pairing)
        draw_pairing(c, now);
    else if (pivot_ == Eq && !eq_.draw_content(c, now, hide_focus))
        retry_ = true;
    else if (pivot_ == Headphones)
        draw_headphones(c, now, hide_focus);
    else if (pivot_ == Settings)
        draw_settings(c, now);
    drawn_secs_ = bt_seconds(m_, now);
}

void BtPage::pivot_band(int64_t now)
{
    Rect area = content_rect();
    Rect band = motion_.in_band(area, now, pane_stamp());
    if (!band.empty()) {
        Canvas sc(motion_.in());
        sc.set_clip(band);
        page_ground(sc, band, ui_scheme());
        bool keep = retry_;
        retry_ = false;
        uint32_t owed = fonts_.owed_epoch();
        fonts_.begin_frame(-1);
        draw_content(sc, now, false);
        fonts_.begin_frame(kGlyphCap);
        motion_.band_done(band, area, !retry_ && fonts_.owed_epoch() == owed);
        retry_ = keep || retry_;
    }
}

void BtPage::draw_motion(Canvas& c, int64_t now)
{
    pivot_band(now);
    Rect area = content_rect();
    Rect keep = c.clip();
    c.set_clip(area.intersect(keep));
    page_ground(c, area, ui_scheme());
    Rect rs[PivotMotion::kRows];
    int n = pivot_rows(now, rs, PivotMotion::kRows);
    motion_.compose(c, area, rs, n, now, pivot_ground());
    c.set_clip(keep);
}

int BtPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    (void)now;
    if (cap < 1)
        return 0;
    out[0] = PivotMotion::row_rect(content_rect(), tok::page_contentTop, canvas_h() - tok::page_contentTop);
    return 1;
}

Thumb BtPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = list_offset();
    drawn_at_ = now;
    bool content = pivot_ == Eq && eq_.content_dirty();
    eq_.drawn();
    press_dirty_ = false;
    dirty_ = (!motion_.take_serve() && (dirty_ || content)) || retry_;
    return thumb_;
}

bool BtPage::pane_live(int64_t now) const
{
    return (pivot_ != Eq && m_.window != BtWindow::None) || now - ring_pulse_ < ms_of(tok::motion_pulse_t4) ||
           (pivot_ == Settings && !settings_mix_.done(now));
}

uint64_t BtPage::pane_version() const
{
    return stamp_mix({pane_stamp(), (uint64_t)(int64_t)list_.focus_row(), (uint64_t)(int64_t)phone_focus_,
                       (uint64_t)(int64_t)settings_focus_, (uint64_t)m_.window});
}

Thumb BtPage::thumb(int64_t now)
{
    const ListView* l = pivot_ == Phone        ? &phones_list_
                        : pivot_ == Headphones ? &list_
                        : pivot_ == Eq         ? &eq_.list()
                                               : nullptr;
    Thumb t = pivot_ == Eq ? eq_.thumb(now) : l ? thumb_of(*l) : Thumb{};
    fade_.track(t, l && l->moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void BtPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
{
    bool was = retry_;
    retry_ = false;
    c.set_clip(kScreen);
    page_ground(c, kScreen, ui_scheme());
    if (!bare && !chrome_.draw(c, fonts_, now))
        retry_ = true;
    c.set_clip(kScreen);
    bool moving = motion_.active(now) || chrome_.repaints(now);
    c.set_clip(content_rect());
    if (motion_.active(now) && !rest_)
        draw_motion(c, now);
    else
        draw_content(c, now, hide_focus);
    if (twin_) {
        retry_ = was;
        c.set_clip(kScreen);
        return;
    }
    thumb_ = thumb(now);
    PageInk ink(c, InkRole::Plane, kPgScroll);
    draw_thumb(c, thumb_);
    c.set_clip(kScreen);
    drawn_off_ = list_offset();
    drawn_at_ = now;
    eq_.drawn();
    mark(now);
    press_dirty_ = false;
    dirty_ = retry_ || moving;
}

bool BtPage::animating(int64_t now) const
{
    if (dirty_ || press_dirty_ || retry_ || ring_hidden_ || motion_.active(now) || chrome_.moving(now) ||
        glow_.moving(now) || back_glow_.moving(now))
        return true;
    if ((pivot_ == Settings && !settings_mix_.done(now)) || now - ring_pulse_ < ms_of(tok::motion_pulse_t4) ||
        (pivot_ == Pairing && press_.stale(now)) || (pivot_ == Phone && phone_.active && phone_press_.stale(now)))
        return true;
    if (pivot_ == Phone && (phones_list_.animating(now) || phones_list_.animating(drawn_at_) || phones_list_.dragging() ||
                            phones_list_.offset() != drawn_off_))
        return true;
    if (pivot_ != Eq && m_.window != BtWindow::None && bt_seconds(m_, now) != drawn_secs_)
        return true;
    if (pivot_ == Eq)
        return eq_.animating(now, drawn_at_) || eq_.list().offset() != drawn_off_;
    return pivot_ == Headphones && (list_.animating(now) || list_.animating(drawn_at_) || list_.dragging() ||
                                    list_.offset() != drawn_off_);
}

void BtPage::key_down(int64_t now)
{
    if (motion_.active(now))
        land(motion_.kept());
    if (m_.switching || starting())
        return;
    if (pivot_ == Pairing)
        press_.down(now);
    else if (pivot_ == Phone && phone_focus_ == 1 && phone_.active)
        phone_press_.down(now);
    else if (pivot_ == Phone && phone_focus_ == 2)
        phones_list_.key_down(now);
    else if (pivot_ == Headphones)
        list_.key_down(now);
    else if (pivot_ == Eq)
        eq_.key_down(now);
    else if (pivot_ == Settings) {
        glow_.down(settings_focus(), now);
        key_glow_ = true;
        press_dirty_ = true;
    }
}

int64_t BtPage::press_due(int64_t now) const
{
    int64_t w = -1;
    for (int64_t d : {press_.due(now), phone_press_.due(now), list_.press_due(now), phones_list_.press_due(now),
                      glow_.due(now), eq_.press_due(now)})
        if (d >= 0 && (w < 0 || d < w))
            w = d;
    return w;
}

bool BtPage::idle(int64_t now) const
{
    return !list_.moving() && !list_.pressed() && !phones_list_.moving() && !phones_list_.pressed() && !touch_down_ &&
           !motion_.active(now) && !chrome_.moving(now) &&
           (pivot_ != Eq || (eq_.settled() && !eq_.animating(now, drawn_at_)));
}

bool BtPage::ring_pulses(int64_t now) const
{
    return pivot_ == Pairing && now - ring_pulse_ < ms_of(tok::motion_pulse_t4);
}

bool BtPage::rest_busy(int64_t now)
{
    if (motion_.active(now))
        return true;
    if (pivot_ == Settings || pivot_ == Pairing)
        return false;
    ListView* l = press_list();
    if (!l)
        return eq_.list().offset() != drawn_off_ || eq_.rest_busy(now, drawn_at_);
    return l->moving() || l->offset() != drawn_off_;
}

int BtPage::press_ring(int64_t now, RingAt& at, fx& lit) const
{
    lit = pivot_ == Pairing ? press_.lit(now) : 0;
    if (lit <= 0)
        return 0;
    at = pairing_.press_ring();
    at.clip = at.clip.intersect(content_rect());
    at.arc = pairing_sweep(now);
    return 1;
}

bool BtPage::in_motion(int64_t now) const
{
    if (motion_.active(now) || chrome_.moving(now) || glow_.moving(now) || back_glow_.moving(now) ||
        now - ring_pulse_ < ms_of(tok::motion_pulse_t4))
        return true;
    switch (pivot_) {
    case Settings:
        return !settings_mix_.done(now);
    case Pairing:
        return press_.stale(now);
    case Phone:
        return (phone_.active && phone_press_.stale(now)) || phones_list_.moving() || phones_list_.animating(now) ||
               phones_list_.animating(drawn_at_) || phones_list_.glow_moving(now) ||
               phones_list_.offset() != drawn_off_;
    case Eq:
        return eq_.in_motion(now, drawn_at_) || eq_.list().offset() != drawn_off_;
    case Headphones:
        return list_.moving() || list_.animating(now) || list_.animating(drawn_at_) || list_.glow_moving(now) ||
               list_.offset() != drawn_off_;
    }
    return false;
}

bool BtPage::still(int64_t now) const
{
    if (pivot_ == Pairing || pivot_ == Settings)
        return idle(now);
    return !list_.moving() && !list_.pressed() && !list_.animating(now) && !list_.glow_live(now) &&
           !phones_list_.moving() && !phones_list_.pressed() && !phones_list_.animating(now) &&
           !phones_list_.glow_live(now) && !motion_.active(now) && !chrome_.moving(now) &&
           (pivot_ != Headphones || m_.window == BtWindow::None) &&
           (pivot_ != Eq || (eq_.still(now) && !eq_.animating(now, drawn_at_)));
}

bool BtPage::held(int64_t now, HeldRows* out) const
{
    if (!out || pivot_ == Pairing || pivot_ == Settings)
        return still(now);
    if (list_.moving() || list_.pressed() || list_.press_stale(now) || phones_list_.moving() ||
        phones_list_.pressed() || phones_list_.press_stale(now) || motion_.active(now) || chrome_.moving(now) ||
        (pivot_ == Headphones && m_.window != BtWindow::None))
        return false;
    const ListView* drawn = pivot_ == Phone ? &phones_list_ : pivot_ == Headphones ? &list_ : nullptr;
    for (const ListView* l : {&list_, &phones_list_})
        if (l != drawn && (l->animating(now) || l->glow_live(now)))
            return false;
    if (pivot_ == Eq)
        return eq_.held(now, drawn_at_, *out);
    drawn->held_rows(*out, now);
    return true;
}

int64_t BtPage::wake_at(int64_t now) const
{
    if (m_.window == BtWindow::None)
        return -1;
    int64_t left = m_.window_end - now;
    if (left <= 0)
        return -1;
    return now + (left % 1000 == 0 ? 1000 : left % 1000);
}

Rect BtPage::update(Canvas& c, int64_t now)
{
    if (dirty_ || press_dirty_ || motion_.active(now) || chrome_.repaints(now) || (pivot_ == Eq && eq_.dirty())) {
        render(c, now, 0, false);
        return kScreen;
    }
    ListView* shown = rest_list();
    bool grew = shown && shown->settle_view();
    bool content = grew || animating(now) || animating(drawn_at_);
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    bool secs = content && !grew && !retry_ && !in_motion(now) && !in_motion(drawn_at_) &&
                m_.window != BtWindow::None && bt_seconds(m_, now) != drawn_secs_;
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    if (secs)
        area = seconds_rect().unite(t == thumb_ ? Rect{} : thumb_column(t, thumb_).intersect(content_rect()));
    Rect keep = c.clip();
    c.set_clip(area);
    page_ground(c, area, ui_scheme());
    draw_content(c, now, false);
    draw_thumb(c, t);
    if (content)
        mark(now);
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = list_offset();
    dirty_ = retry_;
    return area;
}

Rect BtPage::seconds_rect() const
{
    if (pivot_ == Pairing) {
        TextStyle st = sz().listCount.style();
        int base = px(tok::page_contentTop + sz().btStateDrop);
        Rect state{0, base - fonts_.ascent(st.px), canvas_px(), base + fonts_.descent(st.px)};
        return state.unite(pairing_.ring_rect());
    }
    Rect r;
    for (int i = list_.first_visible(); pivot_ == Headphones && i <= list_.last_visible() && i < rows_.count(); i++)
        if (rows_.v[(size_t)i].search)
            r = r.unite(list_.row_rect(i, 0));
    return r;
}

BtPage::Act BtPage::eq_event(const Event& e, int64_t now)
{
    EqPane::Act a = eq_.event(e, now);
    if (a != EqPane::Act::Tap)
        return a == EqPane::Act::Changed  ? Act::EqChanged
               : a == EqPane::Act::Delete ? Act::EqDelete
               : a == EqPane::Act::Rename ? Act::EqRename
               : a == EqPane::Act::Band   ? Act::EqBand
               : a == EqPane::Act::BandAdded ? Act::EqBandAdded
               : a == EqPane::Act::Import ? Act::EqImport
               : a == EqPane::Act::Pick   ? Act::EqPick
               : a == EqPane::Act::Export ? Act::EqExport
               : a == EqPane::Act::Update ? Act::EqUpdate
               : a == EqPane::Act::Reset  ? Act::EqReset
                                          : Act::None;
    fx x = eq_.touch_x(), y = eq_.touch_y();
    if (chrome_.header_hit(x, y))
        return header_action();
    int pv = chrome_.pivot_hit(x, y);
    if (pv == pivot_ && !m_.switching && !starting())
        eq_.to_top(now);
    else if (pv >= 0 && !m_.switching && !starting())
        switch_pivot(pv, now, 1);
    return Act::None;
}

BtPage::Act BtPage::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now)) {
        touch_list_ = touch_down_ = false;
        eq_.drop_touch();
        return Act::None;
    }
    if (pivot_ == Eq)
        return eq_event(e, now);
    bool blocked = m_.switching || starting();
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        int d = e.kind == Ev::KnobCw ? 1 : -1;
        if (pivot_ == Phone)
            was_phone_ = -1;
        if (pivot_ == Phone && phone_focus_ == 2 && (d > 0 || phones_list_.focus_row() > 0))
            phones_list_.move(d, now);
        else if (pivot_ == Phone && phone_focus_ == 2)
            move_phone(phone_.active ? 1 : 0, now);
        else if (pivot_ == Phone && d > 0)
            move_phone(phone_focus_ == 0 && phone_.active ? 1 : 2, now);
        else if (pivot_ == Phone)
            move_phone(0, now);
        else if (pivot_ == Headphones)
            list_.move(d, now);
        else if (pivot_ == Settings)
            move_setting(std::clamp(settings_focus() + d, 0, settings_rows() - 1), now);
        return Act::None;
    }
    case Ev::KnobSelect:
        if (blocked)
            return Act::None;
        if (pivot_ == Phone) {
            if (phone_focus_ == 1 && phone_.active)
                return Act::NowPlaying;
            if (phone_focus_ == 2) {
                phone_action(phones_list_.focus_row());
                return Act::None;
            }
            return block_action();
        } else if (pivot_ == Pairing) {
            ring_action();
        } else if (pivot_ == Settings) {
            return settings_act(settings_focus());
        } else {
            headset_action(list_.focus_row());
        }
        return Act::None;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = pivot_ == Headphones && e.y >= tok::page_contentTop && !blocked;
        if (touch_list_)
            list_.press(e.x, e.y, e.ms, now);
        if (pivot_ == Pairing && !blocked && pairing_.ring_hit(e.x, e.y))
            press_.down(now);
        touch_phones_ = pivot_ == Phone && !blocked && !phones_.v.empty() && e.y >= phones_top();
        touch_block_ = false;
        was_phone_ = pivot_ == Phone ? phone_focus_ : -1;
        press_dirty_ = glow_.off() || press_dirty_;
        if (pivot_ == Settings && !blocked && settings_hit(e.x, e.y) >= 0) {
            glow_.down(settings_hit(e.x, e.y), now);
            press_dirty_ = true;
        }
        if (touch_phones_) {
            int wr = phones_list_.focus_row(), wc = phones_list_.focus_col();
            move_phone(2, now);
            phones_list_.press(e.x, e.y, e.ms, now);
            phones_list_.set_unpress(wr, wc);
        } else if (pivot_ == Phone && !blocked && phone_hit(e.y)) {
            move_phone(1, now);
            phone_press_.down(now);
        }
        else if (pivot_ == Phone && !blocked && block_hit(e.x, e.y)) {
            move_phone(0, now);
            touch_block_ = true;
        }
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_)
            list_.move_touch(e.x, e.y, e.ms, now);
        if (touch_phones_)
            phones_list_.move_touch(e.x, e.y, e.ms, now);
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            press_.slop_cancel(now);
            phone_press_.slop_cancel(now, true);
            touch_block_ = false;
            press_dirty_ = glow_.off() || press_dirty_;
        }
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            if (glow_.key() >= 0) {
                glow_.idle_up(now);
                press_dirty_ = true;
            }
            press_.tap(now);
            phone_press_.tap(now);
        } else {
            press_.slop_cancel(now);
            phone_press_.slop_cancel(now, true);
            press_dirty_ = glow_.off() || press_dirty_;
        }
        touch_block_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            if (list_.release(e.x, e.y, e.ms, now, row, col) && row >= 0)
                headset_action(row);
            dirty_ = true;
            return Act::None;
        }
        if (touch_phones_) {
            touch_phones_ = false;
            int row = -1, col = 0;
            if (phones_list_.release(e.x, e.y, e.ms, now, row, col) && row >= 0)
                phone_action(row);
            dirty_ = true;
            return Act::None;
        }
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        fx x = touch_x_, y = touch_y_;
        if (chrome_.header_hit(x, y))
            return header_action();
        if (blocked)
            return Act::None;
        int pv = chrome_.pivot_hit(x, y);
        if (board::kHosted && pv >= 0)
            pv = pivot_;
        if (pv >= 0) {
            if (pv == pivot_)
                to_top(now);
            else
                switch_pivot(pv, now, 1);
            return Act::None;
        }
        if (pivot_ == Phone) {
            if (phone_hit(y))
                return Act::NowPlaying;
            if (block_hit(x, y))
                return block_action();
        } else if (pivot_ == Pairing && pairing_.ring_hit(x, y)) {
            ring_action();
        } else if (pivot_ == Settings && settings_hit(x, y) >= 0) {
            move_setting(settings_hit(x, y), now);
            press_dirty_ = true;
            return settings_act(settings_focus_);
        }
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
