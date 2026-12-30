#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../core/event.h"
#include "../core/fx.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "frame.h"

namespace fd {

enum class KbDir : uint8_t { Tap, Left, Up, Right, Down };
enum class KbPad : uint8_t { Up, Down, Left, Right, Accept, Back, Context, Start };
enum class KbKind : uint8_t { Text, Password, Number };
enum class KbTarget : uint8_t {
    DevEcho,
    WifiPassword,
    WifiSsid,
    EqRename,
    EqValue,
    ClockField,
    Search,
    LyricsOffset,
    Balance,
    SvcSearch,
    BtPin,
    PlRename,
    FindTitle,
    FindArtist,
    MoveTo,
    NothingText,
    NothingSubtext,
    TagText,
    SyncAddress,
    StationAddress,
    StationName
};

struct KbRequest {
    KbTarget target = KbTarget::DevEcho;
    std::string title, initial, hint;
    KbKind kind = KbKind::Text;
    size_t min = 0, max = 64;
    std::string extras, unit;
    int decimals = 0;
    std::function<std::string(const std::string&)> validate;
};

struct KbPalette {
    uint32_t ground, key, key_pressed, key_text, dim, field, accent, pick_text;
};

struct KbDress {
    KbPalette pal{};
    Rect row;
    int w = 0, fade = 0;
    bool line = true;
    uint32_t (*ink)(uint32_t from, uint32_t to, fx t, uint32_t ground) = nullptr;
    std::string show, hide, unit, del, cancel, done, space, shift;
};

struct KbFan {
    struct Place {
        fx x = 0, y = 0, side = 0;
    };
    fx down_x = 0, down_y = 0, row_y = 0;
    fx x[4] = {};
    KbDir dir[4] = {};
    int n = 0;
    Place place[2];
    int8_t at[4] = {};
    int8_t home = 0;
};

struct KbForms {
    static constexpr int kMax = 11;
    int n = 0, cols = 1, dir = 1;
    uint32_t ch[kMax] = {};
    Rect cell[kMax], all, frame, ground[2];
};

struct KbFanLook {
    fx ground = 0, parts = 0, k = 0, size = 0, pop = 0;
    double rx = 0, ry = 0;
    int pick = -1, place = 0;
    bool tap = false, rest = false, on = false, forms = false;
};

inline constexpr bool kAccentKeys = kPortraitW < kPortraitH;

KbDir kb_dir(fx dx, fx dy);
enum KbPage : int { KbLetters, KbKana, KbSymbols, KbSymbols2 };

uint32_t kb_char(int page, int digit, KbDir d);
bool kb_find(uint32_t c, int& page, int& digit, KbDir& d);
uint32_t kb_mark(uint32_t c);
KbFan kb_fan(fx x, fx y, int n, fx w, fx bottom, bool cover);

class Keyboard {
public:
    enum class Act { None, Redraw, Done, Back, Refused };
    enum Code : int { Shift = 10, Symbols, Delete, Space, Done, Cancel, Toggle, Minus, Point, Kana, SymPage };
    struct Key {
        int code;
        fx x, y, w, h;
    };

    void open(KbRequest r);
    void close(bool held = false);
    void clear();
    void wipe();
    void set_canvas(fx w, fx h);
    void set_live_done(bool on) { live_done_ = on; }
    void set_kana(bool on) { kana_on_ = on; }
    void set_qwerty(bool on) { qwerty_on_ = on; }
    void set_accents(bool on) { accents_on_ = on; }
    void set_palette(const KbPalette* p);
    void dress(const KbDress* d, int keys = 0);
    bool dressed() const { return dress_on_; }
    int keys_top() const;
    int row_top(int k) const;
    bool row_joined(int k) const;
    std::string shown_text() const;
    bool secret_parts(Rect& row, Rect& press) const;
    bool active() const { return open_; }
    const KbRequest& request() const { return req_; }
    const std::string& text() const { return text_; }
    const std::string& refusal() const { return refusal_; }
    const std::string& word() const { return word_; }
    void set_word(std::string w) { word_ = std::move(w); }
    bool edited() const { return !text_.empty() && text_ != req_.initial; }
    bool ready() const { return text_.size() >= req_.min && text_.size() <= req_.max; }
    Act event(const Event& e, int64_t now);
    Act pad(KbPad k, bool repeat, int64_t now);
    bool tick(int64_t now, bool whole = true);
    int64_t wake_at(int64_t now = -1) const
    {
        int64_t p = pend_code_ >= 0 && !pend_held_ ? pend_until_ : -1;
        p = p < 0 || (rep_at_ >= 0 && rep_at_ < p) ? rep_at_ : p;
        int64_t h = hold_wake(now);
        return p < 0 || (h >= 0 && h < p) ? h : p;
    }
    void cancel_touch();
    void render(Canvas& c, Fonts& f, bool under = false, bool toast = false);
    bool fade_step(int64_t now, bool whole);
    bool fading() const;
    void keys_step(bool toast);
    void keys_take(const Keyboard& k);
    uint32_t keys_seq() const { return keys_seq_; }
    uint32_t keys_was() const { return keys_was_; }
    Rect drawn_field() const { return keys_look_.field; }
    Rect drawn_keys() const
    {
        Rect r = keys_look_.keys;
        for (const Rect& p : keys_look_.press)
            r = r.unite(p);
        return r;
    }
    Rect drawn_press(int i) const { return keys_look_.press[i]; }
    void keys_refresh() { keys_fresh_ = true; }
    bool keys_toast() const { return keys_look_.toast; }
    bool keys_span(uint32_t v0, uint32_t v1, Rect& r) const { return keys_log_.span(v0, v1, r); }
    int keys_damage(uint32_t v0, uint32_t v1, Rect* out, int cap) const
    {
        return keys_log_.bands(v0, v1, out, cap, true);
    }
    void fan_ops(Frame& fr, const KbFanLook& l, uint16_t first, uint16_t layer, uint16_t rings) const;
    static Rect fan_slot(int i);
    uint32_t fan_seq(int k) const { return fan_seq_[k]; }
    int fan_damage(int k, uint32_t v0, uint32_t v1, Rect* out, int cap) const
    {
        return fan_log_[k].bands(v0, v1, out, cap, true);
    }
    void fan_prep(Fonts& f) { fan_paint(f); }
    bool fan_owed() const { return fan_owed_; }
    bool fan_behind() const { return fan_serial_ && sheet_.serial != fan_serial_; }
    bool fan_ringed() const;
    const uint8_t* fan_cov(int k) const { return fan_cov_[k].empty() ? nullptr : fan_cov_[k].data(); }
    size_t held_bytes() const
    {
        return mem::block(fan_cov_[0].capacity()) + mem::block(fan_cov_[1].capacity()) +
               mem::block(fan_tmp_.capacity()) + fan_px_.held_bytes();
    }
    static Surface fan_view(int k);
    uint32_t ground() const { return colors().ground; }
    static constexpr int kFanOps = 16, kFanRing = 10, kFanParts = 12;
    bool secret(Rect& r) const;
    int secret_keys(Rect out[2]) const;
    int field_px() const;
    bool secret_text() const { return secret_request(req_); }
    static bool secret_request(const KbRequest& r) { return r.kind == KbKind::Password || r.target == KbTarget::BtPin; }

    static constexpr int kKeysMax = 33;
    static constexpr size_t kLabelMax = 32;
    std::vector<Key> keys() const;
    int keys_into(Key* out, int cap) const;
    const std::string* dress_word(int code) const;
    size_t label_into(int code, char* out, size_t cap) const;
#if FD_DEVCTL
    int down_code() const { return down_; }
    int hit_at(fx x, fx y) const { return hit(x, y); }
    fx hit_margin() const { return qwerty() ? tok::qpGutter / 2 : 0; }
    bool toggle_of(Key& k) const
    {
        if (!password())
            return false;
        k = toggle_key();
        return true;
    }
#endif
    void set_bottom(fx b, fx at);
    bool center(int code, fx& x, fx& y) const;
    int hit(fx x, fx y) const;
    bool key_of(uint32_t c, int& page, int& code, KbDir& d) const;
    int page_key(int from, int to, int& next) const;
    int focus_code() const { return focus_ >= 0 && focus_ < (int)order_.size() ? order_[(size_t)focus_] : -1; }
    bool focus_on(int code);
    bool fan() const { return fan_ == FanTouch || fan_ == FanKnob; }
    bool fan_ahead() const
    {
        int code = focus_code();
        return hold_ == HoldReady || hold_ == HoldOpen || fan_ == FanArmed ||
               (driven_ && fan_ == FanOff && code >= 0 && code <= 9 && !number());
    }
    const KbFan& fan_layout() const { return lay_; }
    bool forms_ready() const { return hold_ == HoldReady; }
    bool forms_up(int64_t now) const;
    bool form_point(int i, fx& x, fx& y) const;
    bool fan_point(int code, KbDir d, fx& x, fx& y) const;
    KbFanLook fan_look(int64_t now) const;
    bool fan_moving(int64_t now) const;
    int shift() const { return shift_; }
    bool symbols() const { return page_ == KbSymbols; }
    int page() const { return page_; }
    bool qwerty() const { return qwerty_on_ && !land() && !number(); }
    bool hidden() const { return hidden_; }

private:
    fx bottom_ = tok::canvasH, lift_ = 0;
    fx canvas_w_ = tok::canvasW, canvas_h_ = tok::canvasH;
    bool canvas_set_ = false, live_done_ = false, kana_on_ = false, qwerty_on_ = false, pal_on_ = false,
         accents_on_ = false;
    KbPalette pal_{};
    bool dress_on_ = false;
    KbDress dress_;
    int keys_top_ = 0;
    struct Grid {
        fx x, y, kw, kh;
    };
    enum Fan { FanOff, FanArmed, FanTouch, FanKnob };
    enum Hold { HoldOff, HoldReady, HoldOpen, HoldShut };
    struct FanCache {
        KbFan lay;
        fx w = 0, b = 0;
        bool cover = false, on = false;
    };
    struct FanSprite {
        Rect box;
        double cx = 0, cy = 0;
    };
    struct FanSheet {
        FanSprite square, small[4], big[5], ring[2];
        bool ringed = false;
        int q = 0;
        uint32_t serial = 0;
    };
    static constexpr int kFades = 4;
    struct KeyFade {
        int code = -1, from = 0, p = 0;
        int64_t at = -1, out = -1;
    };
    KeyFade fades_[kFades];
    int64_t fade_late_ = -1;
    int fade_at(const KeyFade& k, int64_t now) const;
    int fade_of(int code) const;
    void fade_in(int code, int64_t now);
    struct KeysLook {
        Rect fade[kFades];
        int fade_p[kFades] = {};
        Rect press[kFades];
        Rect field, keys, down, focus, done, mark;
        KbPalette pal{};
        std::string word;
        uint32_t edits = 0, gen = 0;
        int shift = 0, page = 0, pend = -1;
        bool hidden = false, toast = false, ready = false, qwerty = false, off = false, step = false;
    };
    std::string label(int code) const;
    bool password() const { return req_.kind == KbKind::Password; }
    bool slash() const { return req_.extras.find('/') != std::string::npos; }
    bool number() const { return req_.kind == KbKind::Number; }
    bool land() const { return canvas_w_ > canvas_h_; }
    Grid grid() const;
    template <class F> void each_key(F&& f) const;
    Grid land_grid(fx bottom) const;
    Key field_key() const;
    Key toggle_key() const;
    void type(uint32_t c);
    bool mark(bool kanas);
    bool kana() const { return page_ == KbKana; }
    bool page_pair() const { return password() || !kana_on_; }
    KbPalette colors() const;
    void erase();
    Act press(int code, int64_t now);
    Act accept(int64_t now);
    Act step_focus(KbPad k);
    void reorder(int code);
    void qwerty_rows();
    Act qwerty_step(KbPad k);
    const KbFan& layout_for(int code, fx x, fx y, bool cover);
    void open_fan(Fan by, int64_t now);
    int near_pick(fx x, fx y) const;
    bool set_pick(int i, int64_t now);
    void pose_at(int64_t now, double& rx, double& ry) const;
    bool closing(int64_t now) const;
    Act end_fan(bool typed, int64_t now);
    Act step_fan(int d, int64_t now);
    void cycle(int code, int64_t now);
    bool commit_pending();
    void drop_touch();
    void draw_key(Canvas& c, Fonts& f, const Key& k, bool bare);
    void draw_field(Canvas& c, Fonts& f, bool bare);
    void draw_row(Canvas& c, Fonts& f);
    Rect field_rect() const;
    size_t pend_tail() const;
    struct PressCell {
        int code = -1;
        Rect box, pad;
    };
    Key press_key(const Key& k, int p) const;
    bool press_cell(int i, PressCell& cell) const;
    Rect press_box() const;
    void draw_press(Canvas& c, Fonts& f);
    void fan_paint(Fonts& f);
    void prepare_fan(int code, fx x, fx y, bool cover);
    void hold_stop();
    bool hold_key(int code) const;
    bool step_page() const;
    int64_t hold_wake(int64_t now) const;
    bool hold_tick(int64_t now, bool whole);
    bool prepare_forms();
    int form_at(fx x, fx y) const;
    void type_form();
    Rect form_box(int i) const;
    void forms_paint(Fonts& f);
    void forms_ops(Frame& fr, const KbFanLook& l, uint16_t first, uint16_t layer) const;

    KbRequest req_;
    std::string text_, refusal_, word_;
    bool open_ = false, hidden_ = false;
    int page_ = KbLetters;
    int shift_ = 0;
    int64_t shift_at_ = -1;
    std::vector<int> order_;
    int focus_ = 0;
    static constexpr int kQKeys = kKeysMax;
    Key qkeys_[kQKeys] = {};
    int qkeys_n_ = 0;
    Fan fan_ = FanOff;
    int fan_code_ = -1, pick_ = -1;
    uint32_t fan_ch_[4] = {}, fan_tap_ = 0;
    KbFan lay_;
    FanCache cache_[3][10];
    struct Tilt {
        double rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
        int64_t at = -1;
        bool in = true;
    };
    Tilt tilt_;
    int64_t fan_at_ = -1, pop_at_ = -1, close_at_ = -1;
    Hold hold_ = HoldOff;
    KbForms forms_;
    int form_ = -1;
    fx last_x_ = 0, last_y_ = 0, from_x_ = 0, from_y_ = 0;
    int64_t rest_at_ = -1, forms_at_ = -1, shut_at_ = -1;
    int pend_code_ = -1;
    KbDir pend_d_ = KbDir::Tap;
    bool pend_upper_ = false, pend_held_ = false;
    int64_t pend_until_ = -1;
    FanSheet sheet_;
    std::vector<uint8_t> fan_cov_[2], fan_tmp_;
    Buffer fan_px_{1, 1};
    Rect fan_box_[kFanParts];
    DamageLog fan_log_[2];
    uint32_t fan_seq_[2] = {}, fan_serial_ = 0;
    KeysLook keys_look_;
    DamageLog keys_log_;
    uint32_t keys_seq_ = 0, keys_was_ = 0, edits_ = 0;
    bool keys_fresh_ = true;
    bool knob_ = false, prep_cover_ = false, prep_ring_ = false, prep_forms_ = false, driven_ = false,
         close_blank_ = false, fan_owed_ = false, step_ = false;
    int down_ = -2;
    fx down_x_ = 0, down_y_ = 0;
    int64_t rep_at_ = -1;
    int reps_ = 0;
};

}
