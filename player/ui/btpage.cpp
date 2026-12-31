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
constexpr uint64_t kSongKey = 0x9e3779b97f4a7c15ull, kToKey = 0xc2b2ae3d27d4eb4full, kFromKey = 0x165667b19e3779f9ull;
fx state_base() { return tok::page_contentTop + sz().btStateDrop; }
fx row_top() { return tok::page_contentTop + sz().btRowDrop; }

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

std::string device_name(const BtDevice& d) { return d.alias.empty() ? d.address : d.alias; }

template <class Less>
void put_order(std::vector<BtPage::HRow>& v, std::vector<std::string>& order, Less&& less)
{
    auto at = [&](const BtPage::HRow& h) { return std::find(order.begin(), order.end(), h.path) - order.begin(); };
    std::stable_sort(v.begin(), v.end(), [&](const BtPage::HRow& a, const BtPage::HRow& b) {
        auto x = at(a), y = at(b);
        return x != y ? x < y : less(a, b);
    });
    order.clear();
    for (const BtPage::HRow& h : v)
        order.push_back(h.path);
}

void song_row(const std::string& title, const std::string& artist, bool playing, Row& r)
{
    r.primary = title;
    r.secondary = artist;
    r.ring = true;
    r.glyph = playing ? "pause" : "play";
}

}

void BtPage::Rows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    const HRow& h = v[(size_t)row];
    out.kind = h.kind == HRow::Wait ? Row::Label : Row::Item;
    if (h.kind == HRow::Song) {
        song_row(h.name, h.state, h.playing, out);
        return;
    }
    out.primary = h.kind == HRow::Wait ? std::string() : h.name;
    out.secondary = h.kind == HRow::Wait ? h.name : h.state;
    out.bold = true;
    out.inset = h.kind == HRow::Choice;
}

uint64_t BtPage::Rows::key(int row, int) const
{
    const HRow& h = v[(size_t)row];
    switch (h.kind) {
    case HRow::Find:
        return 1;
    case HRow::Add:
        return 2;
    case HRow::Wait:
        return 3;
    case HRow::Radio:
        return 4;
    case HRow::Song:
        return (hash_path(h.path) ^ kSongKey) | 1;
    case HRow::Choice:
        return (hash_path(h.path) ^ (h.out ? kToKey : kFromKey)) | 1;
    case HRow::Device:
        break;
    }
    return hash_path(h.path) + 1;
}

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
        chrome_.measure(fonts_, "bluetooth", {"devices", "pair a device"}, true);
    else
        chrome_.measure(fonts_, "bluetooth", {"devices", "eq", "settings", "pair a device"}, true);
    list_.set_fonts(&fonts_);
    list_.attach(&rows_, sz().rowHeight, tok::page_contentTop, content_bottom());
    list_.press_rows = list_.ring_rows = true;
    eq_.set_stages(true);
    eq_.start();
    settings_mix_.set(kOne);
}

Rect BtPage::content_rect() const { return {0, px(tok::page_contentTop), canvas_px(), px(content_bottom())}; }

void BtPage::set_model(const BtModel& m, bool present, bool lost, int64_t now)
{
    if (m.bonding.empty() && !m_.bonding.empty() && focus_path_ == m_.bonding)
        focus_path_.clear();
    if (m_.switching && !m.switching)
        aim_.clear();
    bool blocked = m_.switching || starting();
    std::string came;
    for (const BtDevice& d : m.devices) {
        const BtDevice* o = bt_device(m_, d.path);
        if (d.ask && d.paired && d.connected && !(o && o->connected && o->ask))
            came = d.path;
    }
    m_ = m;
    present_ = present;
    down_ = bt_down(m_, present_, lost);
    phone_ = bt_phone(m_);
    if (blocked != (m_.switching || starting())) {
        rev_++;
        dirty_ = true;
    }
    if (eqs_ && eq_output() != eq_.output() % kEqOutputs) {
        eq_.open(eqs_, eq_output(), now);
        dirty_ = true;
    }
    if (!tap_.empty() && m_.window == BtWindow::Both) {
        post(BtCommand::Pair, tap_, "", 1);
        tap_.clear();
    }
    fresh_ = fresh_ && now < fresh_end_ && !m_.searching && m_.window != BtWindow::Source &&
             !(m_.window == BtWindow::Both && !m_.searched);
    const BtDevice* t = bt_device(m_, turn_);
    if (!t || t->runs == (turn_out_ ? BtWay::To : BtWay::From) || (turn_out_ && t->held == BtHold::Jack) ||
        m_.connect_failed == turn_)
        turn_.clear();
    if (const BtDevice* c = bt_device(m_, choice_); !c || !c->ask)
        choice_.clear();
    ask_due_ = ask_due_ || !came.empty();
    if (ask_due_ && choice_.empty() && pivot_ == Devices) {
        choice_ = came.empty() ? next_ask("") : came;
        ask_due_ = false;
    }
    build(now);
}

void BtPage::tick(int64_t now)
{
    bool due = held_rows_ && !list_.pressed();
    if (fresh_ && now >= fresh_end_) {
        fresh_ = false;
        due = true;
    }
    if (!tap_.empty() && now >= tap_end_) {
        tap_.clear();
        due = true;
    }
    if (!turn_.empty() && now >= turn_end_) {
        turn_.clear();
        due = true;
    }
    if (!ask_.path.empty() && !ask_.token && now >= ask_.end) {
        ask_ = Question();
        due = true;
    }
    if (due)
        build(now);
}

int64_t BtPage::wake_at() const
{
    int64_t w = -1;
    for (int64_t at : {fresh_ ? fresh_end_ : -1, tap_.empty() ? -1 : tap_end_, turn_.empty() ? -1 : turn_end_,
                       ask_.path.empty() || ask_.token ? -1 : ask_.end})
        w = at < 0 ? w : w < 0 ? at : std::min(w, at);
    return w;
}

void BtPage::set_jack_first(bool on, bool usb, int64_t now)
{
    if (on == jack_first_ && usb == usb_first_)
        return;
    jack_first_ = on;
    usb_first_ = usb;
    build(now);
}

void BtPage::set_audio(bool on, int64_t now)
{
    if (on == audio_)
        return;
    audio_ = on;
    rev_++;
    dirty_ = true;
    build(now);
}

const char* BtPage::held_word() const
{
    return !audio_ ? "off in settings" : usb_first_ ? "usb dac in use" : "jack in use";
}

std::string BtPage::next_ask(const std::string& but) const
{
    for (const BtDevice& d : m_.devices)
        if (d.ask && d.paired && d.connected && d.path != but)
            return d.path;
    return "";
}

void BtPage::set_no_output(bool on, int64_t now)
{
    if (on == no_output_)
        return;
    no_output_ = on;
    build(now);
}

const char* BtPage::radio_word(bool none) const
{
    return !m_.radio || off() ? "off" : down_ ? "unavailable" : starting() && !fresh_ && none ? "starting" : nullptr;
}

std::string BtPage::link_state(const BtDevice& d, bool playing, const char* codec) const
{
    std::string s = bt_link_word(d, playing), c = codec_of(d.path, codec);
    return c.empty() ? s : s + ", " + c;
}

bool BtPage::turning(const BtDevice& d) const
{
    return d.path == turn_ || (m_.switching && m_.role_switch && d.path == aim_);
}

std::string BtPage::source_state(const BtDevice& d) const
{
    bool main = d.path == main_phone(), link = main && bt_audio_peer(m_) == &d && d.path != m_.handoff_hold;
    if (!main)
        return d.connected ? link_state(d, false, "A2DP-sink") : "";
    if (no_output_ && (phone_.active || link))
        return "no audio output";
    if (phone_.active || link)
        return link_state(d, phone_.active && !quiet_, "A2DP-sink");
    return d.path == m_.connect_target ? wait_word_ : d.path == m_.connect_failed ? "could not connect" : "";
}

std::string BtPage::sink_state(const BtDevice& d, bool audio) const
{
    bool open = false, failed = d.path == m_.connect_failed;
    for (const BtPcm& c : m_.pcms)
        open = open || (c.device == d.path && c.transport == "A2DP-source" && c.opened && !c.stray);
    if (open)
        return link_state(d, true, "A2DP-source");
    if (d.path == m_.connect_target)
        return wait_word_;
    if (d.connected && audio)
        return link_state(d, false, "A2DP-source");
    bool next = d.connected || failed || (d.path == m_.last_headset && !bt_connected(m_));
    if ((jack_first_ && next && audio_) || (!audio_ && d.connected))
        return std::string(d.connected ? "connected, " : "") + held_word();
    return failed ? "could not connect" : d.connected ? "connected" : "";
}

std::vector<BtPage::HRow> BtPage::device_rows() const
{
    std::vector<HRow> v;
    bool rx = m_.role == BtRole::Receiver;
    for (const BtDevice& d : m_.devices) {
        bool bonding = d.path == m_.bonding && !d.paired;
        if (bonding ? bt_sink_only(d) : !d.paired || (!bt_source(d) && !bt_sink(d)))
            continue;
        HRow h;
        h.path = d.path;
        h.name = device_name(d);
        h.found = bonding;
        h.rank = d.rank;
        h.source = bonding || bt_source(d);
        h.sink = bt_sink(d) && !(m_.companion && d.path == m_.companion_phone);
        h.both = d.both && !bonding;
        h.ask = d.ask && !bonding && !board::kHosted;
        h.out = d.out || board::kHosted;
        h.idle = d.connected && d.held != BtHold::None;
        bool peer = !h.idle && (rx ? h.source : h.sink);
        h.connected = d.connected && (peer || h.idle);
        for (const BtPcm& c : m_.pcms) {
            bool own = c.device == d.path && !c.stray;
            h.audio = h.audio || (h.sink && own && c.transport == "A2DP-source");
            h.playing = h.playing || (own && (rx ? c.running : c.opened));
        }
        h.audio = h.audio || (board::kHosted && h.connected);
        h.connecting = turning(d) || bonding || (peer && d.path == m_.connect_target);
        if (h.connecting)
            h.state = wait_word_;
        else if (m_.switching && m_.role_switch)
            h.state = "";
        else if (starting() && !m_.stopped && d.path == main_phone())
            h.state = "starting";
        else if (h.idle)
            h.state = d.held == BtHold::Jack ? std::string("connected, ") + held_word() : "connected";
        else if (peer)
            h.state = rx ? source_state(d) : sink_state(d, h.audio);
        v.push_back(std::move(h));
    }
    if (!m_.last_phone.empty() && !m_.last_phone_name.empty() && !bt_device(m_, m_.last_phone)) {
        HRow h;
        h.path = m_.last_phone;
        h.name = m_.last_phone_name;
        h.source = true;
        h.state = starting() && !m_.stopped ? "starting" : "";
        v.push_back(std::move(h));
    }
    return v;
}

std::vector<BtPage::HRow> BtPage::search_rows() const
{
    std::vector<HRow> v;
    const std::string& target = tap_.empty() ? m_.pair_target : tap_;
    for (const BtDevice& d : m_.devices) {
        if ((d.paired && !(d.window_paired && d.source_paired)) || !bt_audio_sink(d))
            continue;
        HRow h;
        h.path = d.path;
        h.name = device_name(d);
        h.found = true;
        h.ask = d.ask && !board::kHosted;
        h.state = d.path == target              ? wait_word_
                  : d.path == m_.pair_timed_out ? "timed out"
                  : m_.pin_needed.count(d.path) ? "pin needed"
                  : d.path == m_.pair_failed    ? "could not pair"
                                                : "";
        v.push_back(std::move(h));
    }
    return v;
}

void BtPage::add_choice(std::vector<HRow>& v) const
{
    auto at = std::find_if(v.begin(), v.end(), [&](const HRow& h) {
        return h.kind == HRow::Device && h.path == choice_ && h.ask;
    });
    if (at == v.end())
        return;
    HRow to, from;
    to.kind = from.kind = HRow::Choice;
    to.path = from.path = choice_;
    to.name = kPlayTo;
    to.out = true;
    from.name = kPlayFrom;
    v.insert(at + 1, {to, from});
}

std::vector<BtPage::HRow> BtPage::home_rows()
{
    std::vector<HRow> v = device_rows();
    HRow h;
    if (const char* word = radio_word(v.empty())) {
        h.kind = HRow::Radio;
        h.name = "bluetooth";
        h.state = word;
        return {h};
    }
    put_order(v, order_, newer);
    auto at = std::find_if(v.begin(), v.end(), [&](const HRow& r) { return r.path == phone_.path; });
    if (phone_.connected && at != v.end() && (phone_.active || (phone_.player && !phone_.title.empty()))) {
        h.kind = HRow::Song;
        h.path = phone_.path;
        h.name = phone_.title;
        h.state = phone_.artist;
        h.playing = phone_.playing();
        v.insert(at + 1, h);
    }
    add_choice(v);
    h = HRow();
    h.kind = HRow::Add;
    h.name = "pair a device";
    v.push_back(h);
    return v;
}

const std::string& BtPage::waits() const
{
    static const std::string none;
    return !turn_.empty()                                       ? turn_
           : m_.switching && m_.role_switch && !aim_.empty()    ? aim_
           : !m_.bonding.empty()                                ? m_.bonding
           : !m_.connect_target.empty()                         ? m_.connect_target
           : !tap_.empty()                                      ? tap_
           : !m_.pair_target.empty()                            ? m_.pair_target
           : ask_.token                                         ? none
                                                                : ask_.path;
}

void BtPage::set_wait(int s, int64_t now)
{
    std::string w = wait_word(s);
    if (w == wait_word_ || list_.glow_live(now))
        return;
    wait_word_ = std::move(w);
    build(now);
}

void BtPage::build(int64_t now)
{
    home_ = home_rows();
    std::vector<HRow> v;
    if (pivot_ != Search || home_[0].kind == HRow::Radio) {
        v = home_;
    } else {
        v = search_rows();
        put_order(v, found_order_, [](const HRow&, const HRow&) { return false; });
        bool none = v.empty();
        add_choice(v);
        if (m_.pair_target.empty() && tap_.empty()) {
            bool waits = fresh_ || m_.searching || m_.pending == BtWindow::Both || m_.window == BtWindow::Source;
            HRow h;
            h.kind = waits ? HRow::Wait : HRow::Find;
            h.name = waits ? "searching" : m_.searched ? "search again" : "search";
            h.state = !waits && m_.searched && none ? "nothing found" : "";
            v.push_back(h);
        }
    }
    put(std::move(v), now);
    apply_focus(now);
}

void BtPage::put(std::vector<HRow> v, int64_t now)
{
    bool named = !board::kHosted && pivot_ == Search && (search_up() || fresh_) &&
                 (v.empty() || v[0].kind != HRow::Radio);
    held_rows_ = list_.pressed() && !rows_.v.empty();
    if (held_rows_) {
        std::vector<HRow> kept = rows_.v;
        for (HRow& h : kept)
            for (const HRow& n : v)
                if (n.kind == h.kind && n.path == h.path && (h.kind != HRow::Choice || n.out == h.out)) {
                    h = n;
                    break;
                }
        v = std::move(kept);
        named = named_;
    }
    fx top = named ? row_top() : tok::page_contentTop;
    bool moved = top != list_.top(), changed = v != rows_.v;
    if ((changed || moved) && visible_ && drawn_at_ >= 0 && !motion_.active(now) && places_.empty())
        for (int r = 0; r < rows_.count(); r++)
            places_.push_back({rows_.key(r, 0), (pos64)list_.top() + list_.row_top(r) - list_.offset()});
    if (changed) {
        uint64_t key = list_.model() && list_.model()->count() ? list_.focus_key() : 0;
        rows_.v = std::move(v);
        list_.reset_model(&rows_, now, key);
        list_.invalidate();
        if (int r = list_.focus_row(); r < rows_.count() && rows_.v[(size_t)r].kind == HRow::Wait)
            list_.set_focus(0, 0, now, false);
    }
    if (moved)
        list_.set_top(top);
    named_ = named;
    if (changed || moved || visible() != shown_visible_ || (named_ && m_.alias != shown_alias_)) {
        rev_++;
        dirty_ = true;
    }
    shown_visible_ = visible();
    shown_alias_ = m_.alias;
}

void BtPage::enter(int was, int64_t now)
{
    if (was == Search || pivot_ == Search) {
        order_.clear();
        found_order_.clear();
    }
    std::string aim;
    aim.swap(focus_path_);
    choice_ = pivot_ == Devices && ask_due_ ? next_ask("") : "";
    ask_due_ = ask_due_ && pivot_ != Devices;
    build(now);
    places_.clear();
    ride_at_ = -1;
    if (pivot_ == Devices || pivot_ == Search) {
        list_.set_focus(0, 0, now, false);
        list_.scroll().set(0);
        if (was == Search && aim.empty()) {
            list_.set_focus(rows_.count() - 1, 0, now, false);
            list_.ensure_visible(now);
        }
    }
    aim.swap(focus_path_);
    apply_focus(now);
}

void BtPage::land_pivot(int p, int64_t now)
{
    if (p == pivot_)
        return;
    if (visible_)
        switch_pivot(p, now);
    else
        show_pivot(p, now);
}

void BtPage::focus_device(const std::string& path, int64_t now)
{
    focus_path_ = path;
    apply_focus(now);
}

void BtPage::leave_search(const std::string& path, int64_t now)
{
    fresh_ = false;
    tap_.clear();
    ask_ = Question();
    focus_path_ = path;
    if (pivot_ == Search)
        land_pivot(Devices, now);
    else
        apply_focus(now);
}

void BtPage::refused(int64_t now)
{
    fresh_ = false;
    tap_.clear();
    build(now);
}

void BtPage::ask_gone(const std::string& path, int64_t now)
{
    if (ask_.path.empty() || path != ask_.path)
        return;
    ask_ = Question();
    build(now);
}

bool BtPage::question(const BtEvent& e, const std::string& name, int64_t now)
{
    if (e.type == BtEvent::ConfirmEnd) {
        bool open = ask_.token && (e.token == ask_.token || (e.token == 0 && e.path == ask_.path));
        bool late = !ask_.token && !ask_.path.empty() && e.path == ask_.path && !e.value.empty();
        if (!open && !late)
            return false;
        ask_ = Question();
    } else {
        if (pivot_ != Search || e.ask != BtAsk::Code || e.code)
            return false;
        choice_.clear();
        ask_ = {e.token, e.replaces, e.path, name, -1};
    }
    build(now);
    return true;
}

void BtPage::answer(bool yes, int64_t now)
{
    if (!ask_.token)
        return;
    post(BtCommand::PairConfirm, "", std::to_string(ask_.token), yes ? 1 : 0);
    ask_.token = 0;
    ask_.end = now + kBtTurnMs;
    if (!yes)
        ask_ = Question();
    build(now);
}

void BtPage::open_choice(const std::string& path, int64_t now)
{
    bool due = ask_due_ && pivot_ == Devices;
    choice_ = path.empty() && due ? next_ask(choice_) : path;
    ask_due_ = ask_due_ && !due;
    build(now);
    for (int r = 0; r < rows_.count() && !choice_.empty(); r++)
        if (rows_.v[(size_t)r].kind == HRow::Choice && rows_.v[(size_t)r].out) {
            list_.set_focus(r, 0, now, true);
            list_.ensure_visible(now);
        }
}

void BtPage::link(const std::string& path, bool out)
{
    aim_ = path;
    post(out ? BtCommand::Connect : BtCommand::PhoneSelect, path);
}

void BtPage::turn(const std::string& path, bool out, int64_t now)
{
    post(BtCommand::Way, path, "", out ? 1 : 0);
    const BtDevice* d = bt_device(m_, path);
    if (!d || d->runs != (out ? BtWay::To : BtWay::From)) {
        turn_ = path;
        turn_out_ = out;
        turn_end_ = now + kBtTurnMs;
        link(path, out);
    }
    build(now);
}

void BtPage::choose(const std::string& path, bool out, int64_t now)
{
    choice_ = pivot_ == Devices ? next_ask(path) : "";
    ask_due_ = ask_due_ && pivot_ != Devices;
    const BtDevice* d = bt_device(m_, path);
    if (d && !d->paired) {
        post(BtCommand::Way, path, "", out ? 1 : 0);
        for (const HRow& h : std::vector<HRow>(rows_.v))
            if (h.kind == HRow::Device && h.path == path) {
                find_action(h, now);
                break;
            }
        build(now);
    } else if (d) {
        turn(path, out, now);
    }
}

void BtPage::apply_focus(int64_t now)
{
    if (focus_path_.empty())
        return;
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

void BtPage::ring_spot()
{
    list_.ring_x = px(tok::hubEdge) + px(sz().rowRing) / 2;
    list_.ring_y = px(sz().rowHeight) / 2;
    list_.ring_r = px(sz().rowHeight / 2);
}

bool BtPage::pressed_item() const
{
    if (pivot_ == Eq)
        return eq_.pressed_item();
    int r = touch_list_ ? list_.pressed_row() : -1;
    return r >= 0 && r < rows_.count() && rows_.v[(size_t)r].kind == HRow::Device && !rows_.v[(size_t)r].found;
}

void BtPage::open(int pivot, int64_t now)
{
    pivot_ = std::clamp(pivot, (int)Devices, pivots() - 1);
    focus_path_.clear();
    tap_.clear();
    ask_ = Question();
    turn_.clear();
    choice_ = next_ask("");
    ask_due_ = false;
    places_.clear();
    ride_at_ = -1;
    fresh_ = false;
    order_.clear();
    eq_.open(eqs_, eq_output(), now);
    motion_.end();
    chrome_.set_active(pivot_);
    cancel_touch();
    build(now);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    settings_prev_ = -1;
    settings_mix_.set(kOne);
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

void BtPage::unpress_focus(int64_t now)
{
    list_.unpress_focus(now);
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
    touch_down_ = touch_list_ = false;
    list_.cancel();
    press_dirty_ = glow_.off() || press_dirty_;
    press_dirty_ = back_glow_.off() || press_dirty_;
    key_glow_ = false;
    eq_.cancel_touch();
}

bool BtPage::step(int64_t now)
{
    bool moved = list_.step(now);
    return pivot_ == Eq ? eq_.list().step(now) || moved : moved;
}

void BtPage::to_top(int64_t now)
{
    if (press_list() && list_.to_top(now))
        dirty_ = true;
}

void BtPage::switch_pivot(int p, int64_t now, int dir)
{
    p = p == Search ? (int)Search : std::clamp(p, (int)Devices, pivots() - 1);
    if (p == pivot_)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    int was = pivot_;
    cancel_touch();
    if (pivot_ == Eq)
        eq_.close(now);
    if (p == Eq)
        eq_.open(eqs_, eq_output(), now);
    reset_presses();
    if (!scratch_.px) {
        pivot_ = p;
        chrome_.set_active(label_of(p));
        enter(was, now);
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
        dir = p == Search ? 1 : was == Search ? -1 : loop_dir(was, p, pivots());
    pivot_ = p;
    fade_.show(now);
    enter(was, now);
    chrome_.switch_to(label_of(p), now, dir);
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
    return stamp_mix({rev_, (uint64_t)pivot_, list_.gen(), (uint64_t)list_.offset(), (uint64_t)(int64_t)list_.top(),
                      eq_.list().gen(), (uint64_t)eq_.list().offset(),
                      (uint64_t)scheme_gen()});
}

void BtPage::post(BtCommand::Type t, const std::string& path, const std::string& value, int n)
{
    if (!send_)
        return;
    BtCommand c;
    c.type = t;
    c.path = path;
    c.value = value;
    c.n = n;
    send_->post(c);
}

bool BtPage::retry()
{
    if (!down_)
        return false;
    post(BtCommand::Page);
    return true;
}

BtPage::Act BtPage::row_action(int row, bool ring, int64_t now)
{
    if (row < 0 || row >= rows_.count())
        return Act::None;
    const HRow h = rows_.v[(size_t)row];
    return row_action(h, ring, now);
}

BtPage::Act BtPage::row_action(const HRow& h, bool ring, int64_t now)
{
    switch (h.kind) {
    case HRow::Radio:
        if (!m_.radio)
            return Act::Radio;
        retry();
        return Act::None;
    case HRow::Add:
        open_search(now);
        return Act::None;
    case HRow::Find:
        ask_search(true, now);
        return Act::None;
    case HRow::Song:
        return song_act(ring);
    case HRow::Device:
        if (h.ask || !choice_.empty()) {
            bool shown = std::any_of(rows_.v.begin(), rows_.v.end(), [&](const HRow& r) {
                return r.kind == HRow::Choice && r.path == h.path;
            });
            open_choice(h.ask && !shown ? h.path : "", now);
        }
        if (h.ask)
            return Act::None;
        if (h.found && pivot_ == Search)
            find_action(h, now);
        else if (!h.found)
            device_action(h, now);
        return Act::None;
    case HRow::Choice:
        choose(h.path, h.out, now);
        return Act::None;
    case HRow::Wait:
        break;
    }
    return Act::None;
}

BtPage::Act BtPage::song_act(bool ring)
{
    if (!phone_.connected)
        return Act::None;
    if (!ring)
        return Act::NowPlaying;
    bool play = !phone_.playing();
    post(BtCommand::Player, phone_.path, play ? "Play" : "Pause");
    return play ? Act::Played : Act::None;
}

void BtPage::device_action(const HRow& h, int64_t now)
{
    bool rx = m_.role == BtRole::Receiver;
    bool linked = !h.idle && (rx ? phone_.connected && h.path == phone_.path
                                 : h.connected && (h.audio || h.connecting) && !m_.dropping.count(h.path));
    if (linked)
        post(BtCommand::Disconnect, h.path);
    else
        link(h.path, h.out);
    if (h.path == turn_)
        turn_.clear();
    build(now);
}

void BtPage::find_action(const HRow& h, int64_t now)
{
    if (!m_.pair_target.empty() || !tap_.empty())
        return;
    if (board::kHosted) {
        post(BtCommand::Pair, h.path);
        return;
    }
    if (m_.window == BtWindow::Both) {
        post(BtCommand::Pair, h.path, "", 1);
        return;
    }
    tap_ = h.path;
    tap_end_ = now + kBtFreshMs;
    ask_search(false, now);
}

void BtPage::ask_search(bool again, int64_t now)
{
    fresh_ = true;
    fresh_end_ = now + kBtFreshMs;
    if (board::kHosted)
        post(BtCommand::Search);
    else
        post(BtCommand::PairMenu, "", "", again ? 2 : 1);
    build(now);
}

void BtPage::open_search(int64_t now, bool moves)
{
    fresh_ = true;
    fresh_end_ = now + kBtFreshMs;
    if (moves)
        switch_pivot(Search, now, 1);
    else
        show_pivot(Search, now);
    ask_search(false, now);
}

void BtPage::close_search(int64_t now)
{
    if (board::kHosted)
        post(BtCommand::CloseWindow);
    else
        post(BtCommand::PairMenu);
    leave_search("", now);
}

int BtPage::opens_at(fx x, fx y)
{
    int col = 0;
    bool ring = false;
    int r = pivot_ == Devices && !m_.switching && !starting() ? list_.hit(x, y, col, ring) : -1;
    return r >= 0 && rows_.v[(size_t)r].kind == HRow::Add ? label_of(Search) : -1;
}

std::vector<BtPage::HRow> BtPage::known() const
{
    std::vector<HRow> out;
    for (const HRow& h : home_)
        if (h.kind == HRow::Device && !h.found)
            out.push_back(h);
    std::stable_sort(out.begin(), out.end(), newer);
    return out;
}

BtPage::Act BtPage::known_act(const std::string& path)
{
    if (m_.switching || starting() || path.empty())
        return Act::None;
    if (retry())
        return Act::None;
    bool rx = m_.role == BtRole::Receiver;
    auto at = std::find_if(home_.begin(), home_.end(), [&](const HRow& h) {
        return h.kind == HRow::Device && h.path == path && !h.found;
    });
    if (at == home_.end())
        return Act::None;
    if (rx && !at->idle && path == main_phone() && phone_.connected)
        return song_act(true);
    if (!rx && !at->idle && at->connected && (at->audio || at->connecting) && !m_.dropping.count(path))
        post(BtCommand::Disconnect, path);
    else
        link(path, at->out);
    return Act::None;
}

BtPage::Act BtPage::tile_act(const std::string& path, int64_t now)
{
    if (m_.switching || starting())
        return Act::None;
    for (const HRow& r : pivot_ == Search ? rows_.v : home_)
        if (r.path == path && (r.kind == HRow::Device || r.kind == HRow::Radio)) {
            const HRow h = r;
            return row_action(h, false, now);
        }
    return Act::None;
}

std::vector<BtPage::RailRow> BtPage::rail_rows(int pivot) const
{
    std::vector<RailRow> out;
    bool live = !m_.switching && !starting();
    if (pivot == Search && pivot_ == Search && !ask_.path.empty()) {
        bool open = ask_.token != 0;
        out.push_back({ask_.name, open ? "" : wait_word_, ask_.path, (int)RailKey::Device, false, true});
        if (open) {
            out.push_back({ask_.again ? "pair it again?" : "pair it?", "", "", (int)RailKey::Ask});
            out.push_back({"yes", "", ask_.path, (int)RailKey::Answer, live, false, false, "no"});
        }
    } else if (pivot == Search && pivot_ == Search) {
        for (const HRow& h : rows_.v) {
            bool wait = h.kind == HRow::Wait, found = h.kind == HRow::Device, pick = h.kind == HRow::Choice;
            bool busy = found && (!m_.pair_target.empty() || !tap_.empty());
            RailKey key = wait ? RailKey::Wait : found ? RailKey::Device : !pick ? RailKey::Find
                          : h.out ? RailKey::To : RailKey::From;
            out.push_back({h.name, h.state, h.path, (int)key, live && !wait && !busy, found, wait});
        }
    } else if (pivot == Settings) {
        for (int i = 0; i < settings_rows(); i++) {
            Act a = settings_act(i);
            RailKey k = a == Act::Codec ? RailKey::Codec : a == Act::Hybrid ? RailKey::Hybrid : RailKey::Audio;
            out.push_back({settings_title(i), settings_value(i), "", (int)k, live});
        }
    }
    return out;
}

void BtPage::show_pivot(int p, int64_t now)
{
    int was = pivot_;
    cancel_touch();
    if (pivot_ == Eq && p != Eq)
        eq_.close(now);
    if (p == Eq)
        eq_.open(eqs_, eq_output(), now);
    pivot_ = p;
    chrome_.set_active(label_of(p));
    enter(was, now);
    dirty_ = true;
}

bool BtPage::aim(const std::string& path, int64_t now)
{
    if (pivot_ != Devices)
        show_pivot(Devices, now);
    for (int r = 0; r < rows_.count(); r++)
        if (rows_.v[(size_t)r].path == path && rows_.v[(size_t)r].kind == HRow::Device) {
            list_.set_focus(r, 0, now, false);
            return true;
        }
    return false;
}

BtPage::Act BtPage::pick(int key, const std::string& path, bool second, int64_t now)
{
    if ((RailKey)key == RailKey::Answer) {
        if (path == ask_.path)
            answer(!second, now);
        return Act::None;
    }
    if (m_.switching || starting())
        return Act::None;
    switch ((RailKey)key) {
    case RailKey::Device:
        return tile_act(path, now);
    case RailKey::Find:
        if (!rows_.v.empty() && rows_.v.back().kind == HRow::Radio)
            return row_action(rows_.count() - 1, false, now);
        if (m_.pair_target.empty() && tap_.empty())
            ask_search(true, now);
        return Act::None;
    case RailKey::Codec:
        return Act::Codec;
    case RailKey::Hybrid:
        return hybrid_row() ? Act::Hybrid : Act::None;
    case RailKey::Audio:
        return m_.role == BtRole::Headphones ? Act::Bluetooth : Act::None;
    case RailKey::To:
    case RailKey::From:
        choose(path, (RailKey)key == RailKey::To, now);
        return Act::None;
    case RailKey::Wait:
    case RailKey::Answer:
    case RailKey::Ask:
        break;
    }
    return Act::None;
}

bool BtPage::play_key()
{
    if ((pivot_ != Devices && pivot_ != Eq) || !phone_.connected || phone_.active || m_.switching || starting())
        return false;
    post(BtCommand::Player, phone_.path, phone_.playing() ? "Pause" : "Play");
    return true;
}

bool BtPage::device_ways(const std::string& path, bool& both, bool& out) const
{
    auto at = std::find_if(home_.begin(), home_.end(), [&](const HRow& h) {
        return h.kind == HRow::Device && h.path == path && !h.found;
    });
    if (at == home_.end())
        return false;
    both = at->both;
    out = at->out;
    return true;
}

bool BtPage::device_target(std::string& path, std::string& name, bool& both, bool& out) const
{
    if (pivot_ != Devices)
        return false;
    int r = list_.pressed_row() >= 0 ? list_.pressed_row() : list_.focus_row();
    if (r < 0 || r >= rows_.count() || rows_.v[(size_t)r].kind != HRow::Device || rows_.v[(size_t)r].found)
        return false;
    const HRow& h = rows_.v[(size_t)r];
    path = h.path;
    name = h.name;
    both = h.both;
    out = h.out;
    return true;
}

BtPage::Act BtPage::header_action(int64_t now)
{
    if (!choice_.empty())
        open_choice("", now);
    else if (ask_.token)
        answer(false, now);
    else if (pivot_ == Search)
        close_search(now);
    else
        return Act::Back;
    return Act::None;
}

bool BtPage::bond_pending() const
{
    const BtDevice* d = bt_device(m_, m_.bonding);
    return !m_.bonding.empty() && (!d || !d->paired);
}

bool BtPage::text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip)
{
    Rect keep = c.clip();
    c.set_clip(clip.intersect(keep));
    bool ok = c.clip().empty() || fonts_.draw(c, st, s.c_str(), x64, base, kWhite, a);
    c.set_clip(keep);
    return ok;
}

void BtPage::warm_phone(const BtPhone& p, std::vector<WarmText>& out)
{
    Row r;
    song_row(p.title, p.artist, p.playing(), r);
    warm_list_row(r, out);
}

bool BtPage::draw_name(Canvas& c)
{
    Rect clip{px(tok::hubEdge), px(tok::page_contentTop), px(canvas_w() - tok::hubEdge), px(content_bottom())};
    std::string line = one_line(fonts_, role::npArtist.style(), own_name(), clip.x1 * 64 - to64(tok::hubEdge));
    int d = mark_drop(fonts_, role::npArtist.style(), line, to64(tok::hubEdge), clip, px(kNameBase), clip.y0);
    PageInk name(c, InkRole::Plane, kPgTitle);
    bool ok = text(c, role::npArtist.style(), line, to64(tok::hubEdge), px(kNameBase) + std::max(0, d),
                   alpha256(tok::type_listPrimary_alphaDim), clip) &&
              d >= 0;
    if (!visible())
        return ok;
    PageInk state(c, InkRole::Sub, kPgStatus);
    return text(c, sz().listCount.style(), "visible", to64(tok::hubEdge), px(state_base()),
                alpha256(sz().listCount.alpha), clip) &&
           ok;
}

void BtPage::ride_start(int64_t now)
{
    if (places_.empty())
        return;
    std::vector<std::pair<uint64_t, pos64>> was;
    was.swap(places_);
    int first = -1, fresh = -1;
    pos64 by = 0;
    for (int r = 0; r < rows_.count(); r++) {
        uint64_t key = rows_.key(r, 0);
        auto at = std::find_if(was.begin(), was.end(), [key](const auto& p) { return p.first == key; });
        if (at == was.end()) {
            fresh = first < 0 && fresh < 0 ? r : fresh;
            continue;
        }
        pos64 d = at->second - ((pos64)list_.top() + list_.row_top(r) - list_.offset());
        if (first < 0 && !d) {
            fresh = -1;
            continue;
        }
        if (first < 0) {
            first = r;
            by = d;
        } else if (d != by) {
            return;
        }
    }
    if (first < 0)
        return;
    ride_from_ = fresh < 0 ? first : fresh;
    ride_row_ = first;
    ride_dy_ = px64(by);
    ride_at_ = now;
}

bool BtPage::ride_band(int64_t now) const
{
    return press_list_rest(now) && (rides(now) || rides(drawn_at_));
}

bool BtPage::press_list_rest(int64_t now) const
{
    return (pivot_ == Devices || pivot_ == Search) && !list_.moving() && !list_.pressed() && !list_.animating(now) &&
           !list_.animating(drawn_at_) && !list_.glow_live(now) && !list_.press_stale(now);
}

int BtPage::ride_px(int64_t now) const
{
    if (!rides(now))
        return 0;
    fx e = curve(Curve::EaseOut, (fx)((now - ride_at_) * kOne / ms_of(tok::motion_pivotRows)));
    return ride_dy_ - fx_round(fx_mul(fx_int(ride_dy_), e));
}

void BtPage::draw_list(Canvas& c, int64_t now, bool hide_focus)
{
    if (named_ && !draw_name(c))
        retry_ = true;
    ring_spot();
    ListView& l = list_;
    int n = rows_.count();
    Rect keep = c.clip();
    c.set_clip(Rect{0, px(l.top()), canvas_px(), px(content_bottom())}.intersect(keep));
    l.settle_view();
    if (!rest_)
        ride_start(now);
    int dy = ride_px(now), foot = px(content_bottom()), lead = l.row_px(ride_row_) + dy;
    Rect all = c.clip();
    for (int r = l.first_visible(); r < n; r++) {
        int top = l.row_px(r);
        bool low = dy && r >= ride_row_, fresh = dy && r >= ride_from_ && !low;
        top += low ? dy : 0;
        if (top >= foot || (!dy && r > l.last_visible()))
            break;
        const Row& row = l.slot(r);
        if (row.ring)
            l.press_draw(r, 0, now);
        fx a = l.row_alpha(r, now, tok::type_listPlaylist_alpha, tok::type_listPlaylist_alphaDim);
        bool focused = !hide_focus && r == l.focus_row();
        c.set_clip(fresh ? all.intersect({0, all.y0, canvas_px(), lead}) : all);
        if (!c.clip().empty() && !draw_list_row(c, fonts_, &glyphs_, row, top, a, focused, l.glow(r, now), now))
            retry_ = true;
    }
    c.set_clip(keep);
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

static_assert(board::kRadioRestMs < 0 || !board::kStyleUi, "the rail page does not say that bluetooth rests");

const char* BtPage::row_sub(int i) const
{
    if (i || settings_rows() < 2)
        return nullptr;
    return SettingsPage::sub_of(hybrid_row() ? SettingsPage::Key::BtHybrid : SettingsPage::Key::BtAudio);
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

int BtPage::focus_part() const { return pivot_ == Settings ? settings_focus() : -1; }

Rect BtPage::focus_part_rect(int part, int pad) const { return row_rect(part, pad); }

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

void BtPage::mark(int64_t now)
{
    rows_drawn_.clear();
    if (pivot_ == Settings)
        settings_touch(rows_drawn_, now);
    else if (ListView* l = press_list())
        l->touch_rows(rows_drawn_, now);
    else if (pivot_ == Eq)
        eq_.mark(now);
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
    } else {
        list_.timed_rows(out, now);
    }
}

void BtPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    if (pivot_ == Eq) {
        if (!eq_.draw_content(c, now, hide_focus))
            retry_ = true;
    } else if (pivot_ == Settings) {
        draw_settings(c, now);
    } else {
        draw_list(c, now, hide_focus);
    }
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
    bool content = pivot_ == Eq && (eq_.content_dirty() || eq_.parts_owed());
    eq_.drawn();
    press_dirty_ = false;
    dirty_ = (!motion_.take_serve() && (dirty_ || content)) || retry_;
    return thumb_;
}

bool BtPage::pane_live(int64_t now) const
{
    return rides(now) || (pivot_ == Settings && !settings_mix_.done(now));
}

uint64_t BtPage::pane_version() const
{
    return stamp_mix({pane_stamp(), (uint64_t)(int64_t)list_.focus_row(), (uint64_t)(int64_t)settings_focus_});
}

Thumb BtPage::thumb(int64_t now)
{
    const ListView* l = rest_list();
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
    if (dirty_ || press_dirty_ || retry_ || rides(now) || rides(drawn_at_) || motion_.active(now) ||
        chrome_.moving(now) || glow_.moving(now) || back_glow_.moving(now))
        return true;
    if (pivot_ == Settings)
        return !settings_mix_.done(now);
    if (pivot_ == Eq)
        return eq_.animating(now, drawn_at_) || eq_.list().offset() != drawn_off_;
    return list_.animating(now) || list_.animating(drawn_at_) || list_.dragging() || list_.offset() != drawn_off_;
}

void BtPage::key_down(int64_t now)
{
    if (motion_.active(now))
        land(motion_.kept());
    if (m_.switching || starting())
        return;
    if (press_list())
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
    for (int64_t d : {list_.press_due(now), glow_.due(now), eq_.press_due(now)})
        if (d >= 0 && (w < 0 || d < w))
            w = d;
    return w;
}

bool BtPage::idle(int64_t now) const
{
    return !list_.moving() && !list_.pressed() && !touch_down_ && !motion_.active(now) &&
           !chrome_.moving(now) && (pivot_ != Eq || (eq_.settled() && !eq_.animating(now, drawn_at_)));
}

bool BtPage::rest_busy(int64_t now)
{
    if (motion_.active(now))
        return true;
    if (pivot_ == Settings)
        return false;
    ListView* l = press_list();
    if (!l)
        return eq_.list().offset() != drawn_off_ || eq_.rest_busy(now, drawn_at_);
    return l->moving() || l->offset() != drawn_off_;
}

bool BtPage::in_motion(int64_t now) const
{
    if (rides(now) || motion_.active(now) || chrome_.moving(now) || glow_.moving(now) || back_glow_.moving(now))
        return true;
    if (pivot_ == Settings)
        return !settings_mix_.done(now);
    if (pivot_ == Eq)
        return eq_.in_motion(now, drawn_at_) || eq_.list().offset() != drawn_off_;
    return list_.moving() || list_.animating(now) || list_.animating(drawn_at_) || list_.glow_moving(now) ||
           list_.offset() != drawn_off_;
}

bool BtPage::still(int64_t now) const
{
    if (pivot_ == Settings)
        return idle(now);
    return !list_.moving() && !list_.pressed() && !list_.animating(now) && !list_.glow_live(now) &&
           !rides(now) && !motion_.active(now) && !chrome_.moving(now) &&
           (pivot_ != Eq || (eq_.still(now) && !eq_.animating(now, drawn_at_)));
}

bool BtPage::held(int64_t now, HeldRows* out) const
{
    if (!out || pivot_ == Settings)
        return still(now);
    if (list_.moving() || list_.pressed() || list_.press_stale(now) || rides(now) || motion_.active(now) ||
        chrome_.moving(now))
        return false;
    if (pivot_ == Eq)
        return !list_.animating(now) && !list_.glow_live(now) && eq_.held(now, drawn_at_, *out);
    list_.held_rows(*out, now);
    return true;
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
    bool whole = retry_;
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    if (content && !grew && !whole && ride_band(now) && list_offset() == drawn_off_)
        area.y0 = std::clamp(list_.row_px(ride_from_), area.y0, area.y1);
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
        return header_action(now);
    int pv = chrome_.pivot_hit(x, y);
    if (pv == pivot_ && !m_.switching && !starting())
        eq_.to_top(now);
    else if (pv >= 0 && !m_.switching && !starting())
        switch_pivot(pv, now, 1);
    return Act::None;
}

BtPage::Act BtPage::event(const Event& e, int64_t now)
{
    visible_ = true;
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
        int d = e.kind == Ev::KnobCw ? 1 : -1, to = list_.focus_row() + d;
        if (pivot_ == Settings)
            move_setting(std::clamp(settings_focus() + d, 0, settings_rows() - 1), now);
        else if (to >= 0 && to < rows_.count() && rows_.v[(size_t)to].kind != HRow::Wait)
            list_.move(d, now);
        return Act::None;
    }
    case Ev::KnobSelect:
        if (blocked)
            return Act::None;
        return pivot_ == Settings ? settings_act(settings_focus()) : row_action(list_.focus_row(), false, now);
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = press_list() && e.y >= list_.top() && !blocked && !rides(now);
        int col = 0;
        bool ring = false;
        if (touch_list_) {
            ring_spot();
            int r = list_.hit(e.x, e.y, col, ring);
            bool dead = r >= 0 && rows_.v[(size_t)r].kind == HRow::Wait;
            list_.press(e.x, e.y, e.ms, now, dead ? -1 : ListView::kByPlace);
        }
        press_dirty_ = glow_.off() || press_dirty_;
        if (pivot_ == Settings && !blocked && settings_hit(e.x, e.y) >= 0) {
            glow_.down(settings_hit(e.x, e.y), now);
            press_dirty_ = true;
        }
        return Act::None;
    }
    case Ev::TouchMove:
        if (touch_list_)
            list_.move_touch(e.x, e.y, e.ms, now);
        if (touch_down_ && !touch_tap(touch_x_, touch_y_, e.x, e.y))
            press_dirty_ = glow_.off() || press_dirty_;
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        bool tap = touch_tap(touch_x_, touch_y_, e.x, e.y);
        if (!tap) {
            press_dirty_ = glow_.off() || press_dirty_;
        } else if (glow_.key() >= 0) {
            glow_.idle_up(now);
            press_dirty_ = true;
        }
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            bool ring = list_.ring_down(), hit = list_.release(e.x, e.y, e.ms, now, row, col) && row >= 0;
            dirty_ = true;
            return hit ? row_action(row, ring, now) : Act::None;
        }
        if (!tap)
            return Act::None;
        fx x = touch_x_, y = touch_y_;
        if (chrome_.header_hit(x, y))
            return header_action(now);
        if (blocked)
            return Act::None;
        if (int label = chrome_.pivot_hit(x, y); label >= 0) {
            if (int p = tab_of(label); p == pivot_)
                to_top(now);
            else
                switch_pivot(p, now, 1);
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
