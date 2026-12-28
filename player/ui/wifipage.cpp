#include "wifipage.h"

#include <algorithm>

#include "../board/board.h"
#include "../lib/util.h"
#include "accent.h"
#include "size.h"

namespace fd {

namespace {

uint64_t hash_row(const std::string& s, int tag)
{
    uint64_t h = 1469598103934665603ull ^ (uint64_t)tag;
    for (unsigned char ch : s)
        h = (h ^ ch) * 1099511628211ull;
    return h | 1;
}

const char* sec_word(WifiSec s) { return s == WifiSec::Open ? "open" : s == WifiSec::Psk ? "secured" : "not supported"; }

}

int wifi_level(int dbm)
{
    if (dbm >= (tok::wifi_levelHigh >> kFxBits))
        return 3;
    if (dbm >= (tok::wifi_levelMid >> kFxBits))
        return 2;
    return 1;
}

void WifiPage::Rows::fill(int row, Row& out) const
{
    if (row < 0 || row >= count())
        return;
    const WRow& w = v[(size_t)row];
    out.primary = w.scan ? "scan" : w.other ? "other network" : wifi_shown(w.ssid);
    out.secondary = w.state;
    out.count_line = true;
    out.bold = w.scan || w.other;
    out.ring = true;
    out.glyph = w.other ? "plus" : "wifi";
    out.level = w.level;
    out.ring_toggle = !w.scan && !w.other;
    out.ring_on = w.connected;
    out.ring_bare = true;
}

uint64_t WifiPage::Rows::key(int row, int) const { return row_id(v[(size_t)row]); }

uint64_t WifiPage::row_id(const WRow& w)
{
    if (w.scan)
        return 1;
    if (w.other)
        return 2;
    return hash_row(w.ssid, (int)w.sec) + 2;
}

bool WifiPage::Rows::find(uint64_t k, int& row, int& col) const
{
    for (int r = 0; r < count(); r++)
        if (key(r, 0) == k) {
            row = r;
            col = 0;
            return true;
        }
    return false;
}

void WifiPage::start()
{
    chrome_.measure(fonts_, "wi-fi", {"networks", "saved"});
    chrome_.set_header_look(tok::page_headerX, tok::page_settingsHeaderAlpha);
    list_.set_fonts(&fonts_);
    list_.attach(&rows_, sz().rowHeight, tok::page_contentTop, content_bottom());
    list_.press_rows = true;
}

Rect WifiPage::content_rect() const { return {0, px(tok::page_contentTop), canvas_px(), px(content_bottom())}; }

void WifiPage::post(const WifiCommand& c)
{
    if (send_)
        send_->post(c);
}

void WifiPage::open(int64_t now, bool ask)
{
    pivot_ = Networks;
    motion_.end();
    chrome_.set_active(pivot_);
    scanned_ = scanning_ = false;
    hidden_ = false;
    ssid_.clear();
    wipe_text(typed_);
    typed_for_.clear();
    build(now);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    cancel_touch();
    if (ask)
        scan();
    dirty_ = true;
}

void WifiPage::scan()
{
    WifiCommand c;
    c.type = WifiCommand::Scan;
    post(c);
}

void WifiPage::set_model(const WifiModel& m, int64_t now)
{
    rev_++;
    if (m.scan == WifiScan::Scanning)
        scanning_ = true;
    else if (scanning_ && m.scan == WifiScan::Idle)
        scanned_ = true;
    if (m.scan != WifiScan::Scanning)
        scanning_ = false;
    if (!m.up)
        scanned_ = false;
    if (m.connected && m.join == WifiJoin::None && m.ssid == typed_for_) {
        wipe_text(typed_);
        typed_for_.clear();
    }
    m_ = m;
    hidden_tick();
    build(now);
}

void WifiPage::hidden_post(const WifiCommand& c)
{
    hid_ssid_ = c.ssid;
    hid_sec_ = c.sec;
    hid_word_.clear();
    hid_seq_ = m_.join_seq;
    hid_here_ = false;
    hid_ = 1;
}

void WifiPage::hidden_tick()
{
    if (!hid_ || m_.join_ssid != hid_ssid_ || m_.join_sec != hid_sec_)
        return;
    if (m_.join == WifiJoin::Connecting) {
        hid_ = 2;
        return;
    }
    bool ended = m_.join == WifiJoin::WrongKey || m_.join == WifiJoin::Failed;
    if (hid_ != 2 && !(ended && m_.join_seq != hid_seq_))
        return;
    for (const WifiNet& n : m_.nets)
        if (n.ssid == hid_ssid_ && n.sec == hid_sec_) {
            hid_ = 0;
            return;
        }
    bool here = m_.connected && m_.ssid == hid_ssid_;
    if (!here && hid_here_ && !ended) {
        hid_ = 0;
        return;
    }
    hid_here_ = hid_here_ || here;
    hid_word_ = m_.join == WifiJoin::WrongKey ? "wrong password"
                : m_.join == WifiJoin::Failed ? "not connected"
                : here && !m_.ip.empty()      ? "connected"
                : here && m_.no_address       ? "no ip address"
                                              : "";
    if (!hid_word_.empty())
        hid_ = 0;
}

bool WifiPage::take_hidden(std::string& word, std::string& ssid)
{
    if (hid_word_.empty())
        return false;
    word = hid_word_;
    ssid = hid_ssid_;
    hid_word_.clear();
    return true;
}

std::string WifiPage::scan_state() const
{
    if (m_.lost)
        return m_.left ? "off, restart to try again" : "unavailable";
    if (!m_.up)
        return "starting";
    if (m_.scan == WifiScan::Scanning)
        return "scanning";
    if (m_.scan == WifiScan::Failed)
        return "scan failed";
    if (scanned_ && m_.nets.empty())
        return m_.only24 ? "no 2.4 ghz networks" : "no networks";
    return m_.only24 ? "2.4 ghz networks" : "";
}

std::string WifiPage::state_of(const WifiNet& n) const
{
    bool mine = m_.join_ssid == n.ssid && m_.join_sec == n.sec;
    if (m_.connected && n.saved >= 0 && n.saved == m_.current)
        return !m_.ip.empty() ? "connected" : m_.no_address ? "no ip address" : wait_word_;
    if (mine && m_.join == WifiJoin::Connecting)
        return wait_word_;
    if (mine && m_.join == WifiJoin::WrongKey)
        return "wrong password";
    if (mine && m_.join == WifiJoin::Failed)
        return "not connected";
    if (n.sec == WifiSec::Unsupported)
        return "not supported";
    if (n.saved >= 0)
        return "saved";
    return sec_word(n.sec);
}

std::vector<WifiPage::WRow> WifiPage::list_rows(int pivot) const
{
    std::vector<WRow> v;
    if (pivot == Networks) {
        WRow s;
        s.scan = true;
        s.state = scan_state();
        v.push_back(s);
        if (m_.up)
            for (const WifiNet& n : m_.nets) {
                WRow w;
                w.ssid = n.ssid;
                w.sec = n.sec;
                w.saved = n.saved;
                w.freq = n.freq;
                w.dbm = n.level;
                w.level = wifi_level(n.level);
                w.connected = m_.connected && n.saved >= 0 && n.saved == m_.current;
                if (w.connected) {
                    w.dbm = m_.signal;
                    w.freq = m_.freq;
                    w.level = wifi_level(m_.signal);
                }
                w.state = state_of(n);
                v.push_back(w);
            }
        if (!m_.lost) {
            WRow o;
            o.other = true;
            v.push_back(o);
        }
    } else if (m_.up) {
        for (const WpaNet& s : m_.saved) {
            WRow w;
            w.ssid = s.ssid;
            w.saved = s.id;
            w.sec = s.sec;
            w.connected = m_.connected && s.id == m_.current;
            bool in = w.connected;
            for (const WifiNet& n : m_.nets)
                if (n.ssid == s.ssid && n.sec == s.sec) {
                    in = true;
                    w.sec = n.sec;
                    w.freq = n.freq;
                    w.dbm = n.level;
                }
            if (w.connected) {
                w.dbm = m_.signal;
                w.freq = m_.freq;
            }
            w.state = in ? "in range" : "not in range";
            v.push_back(w);
        }
    }
    return v;
}

bool WifiPage::focus_on(int pivot, uint64_t id, int64_t now)
{
    if (pivot != pivot_ && (pivot == Networks || pivot == Saved)) {
        cancel_touch();
        list_.reset_presses();
        land();
        pivot_ = pivot;
        chrome_.set_active(pivot);
        build(now);
        list_.scroll().set(0);
    }
    int row = 0, col = 0;
    if (pivot != pivot_ || !rows_.find(id, row, col))
        return false;
    list_.set_focus(row, 0, now, false);
    return true;
}

const std::string& WifiPage::waits() const
{
    static const std::string none;
    if (m_.join == WifiJoin::Connecting)
        return m_.join_ssid;
    return m_.connected && m_.ip.empty() && !m_.no_address ? m_.ssid : none;
}

void WifiPage::set_wait(int s, int64_t now)
{
    std::string w = wait_word(s);
    if (w == wait_word_ || list_.glow_live(now))
        return;
    wait_word_ = std::move(w);
    build(now);
}

void WifiPage::build(int64_t now)
{
    std::vector<WRow> v = list_rows(pivot_);
    if (v != rows_.v) {
        uint64_t key = list_.model() && list_.model()->count() ? list_.focus_key() : 0;
        rows_.v = std::move(v);
        list_.reset_model(&rows_, now, key);
        list_.invalidate();
        dirty_ = true;
    }
}

bool WifiPage::pressed_item() const
{
    int r = touch_list_ ? list_.pressed_row() : -1;
    return r >= 0 && r < rows_.count() && !rows_.v[(size_t)r].scan && !rows_.v[(size_t)r].other;
}

void WifiPage::land(bool kept)
{
    motion_.end();
    chrome_.land();
    dirty_ = dirty_ || !kept;
}

void WifiPage::cancel_touch()
{
    touch_down_ = touch_list_ = false;
    list_.cancel();
}

void WifiPage::switch_pivot(int p, int64_t now, int dir)
{
    p = std::clamp(p, (int)Networks, (int)Saved);
    if (p == pivot_)
        return;
    bool ready = scratch_.px && motion_.prepared(pane_stamp());
    cancel_touch();
    list_.reset_presses();
    if (!scratch_.px) {
        pivot_ = p;
        chrome_.set_active(p);
        fade_.show(now);
        build(now);
        list_.set_focus(0, 0, now, false);
        list_.scroll().set(0);
        dirty_ = true;
        return;
    }
    land();
    if (!ready)
        leave(now);
    else
        from_thumb_ = thumb(now);
    if (dir == 0)
        dir = loop_dir(pivot_, p, Saved + 1);
    pivot_ = p;
    fade_.show(now);
    build(now);
    list_.set_focus(0, 0, now, false);
    list_.scroll().set(0);
    chrome_.switch_to(p, now, dir);
    motion_.begin(now, dir);
    dirty_ = true;
}

void WifiPage::leave(int64_t now)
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

void WifiPage::keep_leave(int64_t now)
{
    from_thumb_ = thumb(now);
    motion_.prepare(pane_stamp());
}

void WifiPage::pivot_prepare(int64_t now)
{
    if (scratch_.px && !motion_.active(now) && !motion_.prepared(pane_stamp()))
        leave(now);
}

uint64_t WifiPage::pane_stamp() const
{
    return stamp_mix({rev_, (uint64_t)pivot_, list_.gen(), (uint64_t)list_.offset(), (uint64_t)scheme_gen()});
}

WifiPage::Act WifiPage::row_action(int row)
{
    if (row < 0 || row >= rows_.count() || starting())
        return Act::None;
    const WRow& w = rows_.v[(size_t)row];
    WifiCommand c;
    if (w.scan || m_.lost) {
        if (m_.lost || m_.scan != WifiScan::Scanning) {
            c.type = WifiCommand::Scan;
            post(c);
        }
        return Act::None;
    }
    hidden_ = false;
    target_ = w;
    if (row_kb(row, kb_))
        return Act::Keyboard;
    if (w.connected)
        return Act::Sheet;
    if (pivot_ == Saved) {
        if (w.state != "in range")
            return Act::None;
        c.type = WifiCommand::Select;
        c.n = w.saved;
        c.ssid = w.ssid;
        c.sec = w.sec;
        post(c);
        return Act::None;
    }
    if (w.sec == WifiSec::Unsupported || w.state == wait_word_)
        return Act::None;
    if (w.saved >= 0) {
        c.type = WifiCommand::Select;
        c.n = w.saved;
    } else {
        c.type = WifiCommand::Join;
    }
    c.ssid = w.ssid;
    c.sec = w.sec;
    post(c);
    return Act::None;
}

bool WifiPage::row_kb(int row, KbTarget& kb) const
{
    if (row < 0 || row >= rows_.count() || starting() || m_.lost)
        return false;
    const WRow& w = rows_.v[(size_t)row];
    if (w.scan)
        return false;
    if (w.other) {
        kb = KbTarget::WifiSsid;
        return true;
    }
    if (w.connected || pivot_ == Saved || w.sec == WifiSec::Unsupported || w.state == wait_word_ ||
        !(w.state == "wrong password" || (w.saved < 0 && w.sec == WifiSec::Psk)))
        return false;
    kb = KbTarget::WifiPassword;
    return true;
}

bool WifiPage::pressed_keyboard(KbRequest& r) const
{
    int row = touch_list_ ? list_.pressed_row() : -1;
    KbTarget kb = KbTarget::WifiPassword;
    if (!row_kb(row, kb) || kb == KbTarget::WifiPassword)
        return false;
    r = keyboard_for(kb, rows_.v[(size_t)row].ssid);
    return true;
}

KbRequest WifiPage::keyboard() const { return keyboard_for(kb_, target_.ssid); }

KbRequest WifiPage::keyboard_for(KbTarget kb, const std::string& ssid) const
{
    KbRequest r;
    r.target = kb;
    if (kb == KbTarget::WifiSsid) {
        r.title = "other network";
        r.initial = ssid_;
        r.min = 1;
        r.max = 32;
        return r;
    }
    r.title = wifi_shown(ssid);
    r.kind = KbKind::Password;
    r.initial = typed_for_ == ssid ? typed_ : "";
    r.min = 8;
    r.max = 64;
    r.validate = [](const std::string& s) {
        return std::string(wpa_psk_ok(s)    ? ""
                           : s.size() == 64 ? "64 characters: only 0 to 9 and a to f"
                                            : "8 to 63 characters");
    };
    return r;
}

WifiPage::Act WifiPage::typed(KbTarget t, const std::string& text)
{
    if (t == KbTarget::WifiSsid) {
        ssid_ = text;
        return Act::Security;
    }
    if (t != KbTarget::WifiPassword)
        return Act::None;
    wipe_text(typed_);
    typed_ = text;
    typed_for_ = target_.ssid;
    WifiCommand c;
    c.type = WifiCommand::Join;
    c.ssid = target_.ssid;
    c.sec = WifiSec::Psk;
    c.psk = text;
    c.hidden = hidden_;
    c.replace = target_.saved;
    if (hidden_)
        hidden_post(c);
    post(c);
    wipe_text(c.psk);
    return Act::None;
}

void WifiPage::drop_typed()
{
    wipe_text(typed_);
    typed_for_.clear();
}

WifiPage::Act WifiPage::security(bool open)
{
    hidden_ = true;
    target_ = WRow{};
    target_.ssid = ssid_;
    target_.sec = open ? WifiSec::Open : WifiSec::Psk;
    for (const WpaNet& s : m_.saved)
        if (s.ssid == ssid_ && s.sec == target_.sec)
            target_.saved = s.id;
    if (!open) {
        kb_ = KbTarget::WifiPassword;
        return Act::Keyboard;
    }
    WifiCommand c;
    c.type = target_.saved >= 0 ? WifiCommand::Select : WifiCommand::Join;
    c.n = target_.saved;
    c.ssid = ssid_;
    c.sec = WifiSec::Open;
    c.hidden = true;
    hidden_post(c);
    post(c);
    return Act::None;
}

const WifiPage::WRow* WifiPage::sheet_row() const
{
    int r = list_.pressed_row() >= 0 ? list_.pressed_row() : list_.focus_row();
    if (r < 0 || r >= rows_.count() || starting())
        return nullptr;
    const WRow& w = rows_.v[(size_t)r];
    return w.scan || w.other ? nullptr : &w;
}

bool WifiPage::sheet_target(std::string& title, std::vector<std::string>& verbs) const
{
    const WRow* w = sheet_row();
    return w && row_sheet(*w, title, verbs);
}

void WifiPage::sheet_pick()
{
    if (const WRow* w = sheet_row())
        target_ = *w;
}

bool WifiPage::target_sheet(std::string& title, std::vector<std::string>& verbs) const
{
    return row_sheet(target_, title, verbs);
}

bool WifiPage::row_sheet(const WRow& w, std::string& title, std::vector<std::string>& verbs) const
{
    title = wifi_shown(w.ssid);
    verbs.clear();
    if (pivot_ == Networks || w.connected)
        verbs.push_back("info");
    if (w.connected)
        verbs.push_back("disconnect");
    if (w.saved >= 0)
        verbs.push_back("forget");
    return !verbs.empty();
}

bool WifiPage::forget_ready() const
{
    if (target_.saved < 0 || forget_held())
        return false;
    for (const WpaNet& s : m_.saved)
        if (s.id == target_.saved)
            return s.ssid == target_.ssid && s.sec == target_.sec;
    return false;
}

void WifiPage::sheet_verb(const std::string& verb)
{
    WifiCommand c;
    if (verb == "disconnect") {
        c.type = WifiCommand::Disconnect;
    } else if (verb == "forget" && target_.saved >= 0) {
        c.type = WifiCommand::Forget;
        c.n = target_.saved;
        if (typed_for_ == target_.ssid)
            drop_typed();
    } else {
        return;
    }
    post(c);
}

void WifiPage::info(std::string& title, std::vector<std::string>& lines, int& mixed_row) const
{
    title = wifi_shown(target_.ssid);
    lines.clear();
    mixed_row = -1;
    lines.push_back(sec_word(target_.sec));
    if (target_.freq) {
        lines.push_back(std::to_string(target_.dbm) + " dbm");
        lines.push_back(std::to_string(target_.freq) + " mhz");
    }
    if (target_.connected)
        lines.push_back(m_.ip.empty() ? "no ip address" : m_.ip);
}

void WifiPage::draw_content(Canvas& c, int64_t now, bool hide_focus)
{
    ListView& l = list_;
    int n = rows_.count();
    l.settle_view();
    for (int r = l.first_visible(); r <= l.last_visible() && r < n; r++) {
        int top = l.row_px(r);
        Row row = l.slot(r);
        fx a = l.row_alpha(r, now, tok::type_listPrimary_alpha, tok::type_listPrimary_alphaDim);
        if (!draw_list_row(c, fonts_, &glyphs_, row, top, a, !hide_focus && r == l.focus_row(), l.glow(r, now), now))
            retry_ = true;
    }
}

void WifiPage::pivot_band(int64_t now)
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

void WifiPage::draw_motion(Canvas& c, int64_t now)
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

int WifiPage::pivot_rows(int64_t now, Rect* out, int cap) const
{
    (void)now;
    if (cap < 1)
        return 0;
    out[0] = PivotMotion::row_rect(content_rect(), tok::page_contentTop, canvas_h() - tok::page_contentTop);
    return 1;
}

Thumb WifiPage::pivot_tick(int64_t now)
{
    retry_ = false;
    pivot_band(now);
    thumb_ = thumb(now);
    drawn_off_ = list_.offset();
    drawn_at_ = now;
    dirty_ = (!motion_.take_serve() && dirty_) || retry_;
    return thumb_;
}

uint64_t WifiPage::pane_version() const
{
    return stamp_mix({pane_stamp(), (uint64_t)(int64_t)list_.focus_row()});
}

Thumb WifiPage::thumb(int64_t now)
{
    Thumb t = thumb_of(list_);
    fade_.track(t, list_.moving(), now);
    return motion_.thumb(from_thumb_, t.faded(fade_.at(now)), now);
}

void WifiPage::render(Canvas& c, int64_t now, bool bare, bool hide_focus)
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
    drawn_off_ = list_.offset();
    drawn_at_ = now;
    rows_rest(now);
    dirty_ = retry_ || moving;
}

bool WifiPage::animating(int64_t now) const
{
    if (dirty_ || retry_ || motion_.active(now) || chrome_.moving(now))
        return true;
    return list_.animating(now) || list_.animating(drawn_at_) || list_.dragging() || list_.offset() != drawn_off_;
}

bool WifiPage::idle(int64_t now) const
{
    return !list_.moving() && !list_.pressed() && !touch_down_ && !motion_.active(now) && !chrome_.moving(now);
}

bool WifiPage::in_motion(int64_t now) const
{
    return motion_.active(now) || chrome_.moving(now) || list_.moving() || list_.animating(now) ||
           list_.animating(drawn_at_) || list_.glow_moving(now) || list_.offset() != drawn_off_;
}

bool WifiPage::still(int64_t now) const
{
    return !list_.moving() && !list_.pressed() && !list_.animating(now) && !list_.glow_live(now) &&
           !motion_.active(now) && !chrome_.moving(now);
}

bool WifiPage::held(int64_t now, HeldRows* out) const
{
    if (!out)
        return still(now);
    if (list_.moving() || list_.pressed() || list_.press_stale(now) || motion_.active(now) || chrome_.moving(now))
        return false;
    list_.held_rows(*out, now);
    return true;
}

Rect WifiPage::update(Canvas& c, int64_t now)
{
    if (dirty_ || motion_.active(now) || chrome_.repaints(now)) {
        render(c, now, 0, false);
        return kScreen;
    }
    bool content = list_.settle_view() || animating(now) || animating(drawn_at_);
    Thumb t = thumb(now);
    if (!content && t == thumb_)
        return {};
    retry_ = false;
    Rect area = content ? content_rect() : thumb_column(t, thumb_).intersect(content_rect());
    Rect keep = c.clip();
    c.set_clip(area);
    page_ground(c, area, ui_scheme());
    draw_content(c, now, false);
    draw_thumb(c, t);
    if (content)
        rows_rest(now);
    c.set_clip(keep);
    thumb_ = t;
    drawn_at_ = now;
    drawn_off_ = list_.offset();
    dirty_ = retry_;
    return area;
}

WifiPage::Act WifiPage::event(const Event& e, int64_t now)
{
    if (motion_.lands(e, now))
        land(motion_.kept());
    if (motion_.active(now)) {
        touch_list_ = touch_down_ = false;
        return Act::None;
    }
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        list_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        dirty_ = true;
        return Act::None;
    case Ev::KnobSelect:
        return row_action(list_.focus_row());
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_list_ = e.y >= tok::page_contentTop;
        if (touch_list_)
            list_.press(e.x, e.y, e.ms, now);
        return Act::None;
    case Ev::TouchMove:
        if (touch_list_)
            list_.move_touch(e.x, e.y, e.ms, now);
        return Act::None;
    case Ev::TouchUp: {
        if (!touch_down_)
            return Act::None;
        touch_down_ = false;
        if (touch_list_) {
            touch_list_ = false;
            int row = -1, col = 0;
            Act a = Act::None;
            if (list_.release(e.x, e.y, e.ms, now, row, col) && row >= 0)
                a = row_action(row);
            dirty_ = true;
            return a;
        }
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y))
            return Act::None;
        if (chrome_.header_hit(touch_x_, touch_y_))
            return Act::Back;
        int pv = chrome_.pivot_hit(touch_x_, touch_y_);
        if (pv == pivot_ && list_.to_top(now))
            dirty_ = true;
        else if (pv >= 0)
            switch_pivot(pv, now, 1);
        return Act::None;
    }
    default:
        return Act::None;
    }
}

}
