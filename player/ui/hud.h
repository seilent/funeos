#pragma once
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "../core/event.h"
#include "../core/fx.h"
#include "../core/press.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "frame.h"
#include "list.h"
#include "tokens.h"

namespace fd {

constexpr int kHudInkTopMille = 1322, kHudInkBottomMille = 549;
constexpr int kFaceAscent = 2027, kFaceDescent = 431, kFaceUpem = 2048;

constexpr int face_box(int px)
{
    return (kFaceAscent * px + kFaceUpem - 1) / kFaceUpem + (kFaceDescent * px + kFaceUpem - 1) / kFaceUpem;
}

Surface cov_view(int w, int h);

struct VolLay {
    fx ring_y, minus_y, text_bottom;
};

constexpr VolLay vol_lay()
{
    const bool land = landscape();
    VolLay l{};
    l.ring_y = land ? tok::vol_ringYLand : tok::vol_ringY;
    l.minus_y = land ? tok::vol_minusYLand : tok::vol_minusY;
    l.text_bottom = land ? tok::canvasH - tok::overlayBottomMargin : 0;
    return l;
}

class VolumeHud {
public:
    enum Hit { None = -1, Exit, Plus, Minus, Prev, Ring, Next, Find };
    enum class Act : uint8_t { None, Pass, Plus, Minus, Prev, Ring, Next, Volume, Seek, Draw, SeekEnd, Find };
    struct Pos {
        bool on = false;
        int64_t ms = 0, dur = 0;
        uint32_t track = 0;
    };
    struct Line {
        fx a = 0, dx = 0;
    };
    struct Look {
        fx group = kOne, k = kOne, size = kOne, number = kOne, exit = kOne, text = kOne, text_dx = 0, scrim = kOne,
           seek = 0;
        fx exit_glow = 0, press = 0;
        Line line[2], old[2];
        bool cross = false;
    };
    enum Part {
        PNumber,
        PPlus,
        PPrev,
        PNext,
        PRing,
        PPlay,
        PPause,
        PDisc,
        PGlowPrev,
        PGlowRing,
        PGlowNext,
        PGlowPlus,
        PGlowMinus,
        PReadout,
        PMinus,
        PLabel,
        PExit,
        PArtist,
        PTitle,
        POldArtist,
        POldTitle,
        PExitGlow,
        PNumLo,
        PNumHi,
        PNumLo2,
        PNumHi2,
        PSeek,
        PFind,
        kParts
    };
    static constexpr int kPlateParts = PExit;
    static constexpr int kPlateIcons = 8, kPlateSteps = kPlateIcons + 5;

    void show(int64_t now, int percent, bool playing, const std::string& artist, const std::string& title);
    void dismiss()
    {
        fade_at_ = close_at_ = press_up_ = -1;
        press_ = None;
        exit_press_.reset();
        release();
        shown_ = false;
        tilt_ = false;
        up_at_ = -1;
        seek_in_ = seek_end_ = seek_out_ = num_cut_ = -1;
        seek_dir_ = 0;
        key_held_ = false;
        drop_touch();
    }
    bool set_track(bool playing, const std::string& artist, const std::string& title, int64_t now = -1);
    static int text_top(Fonts& f);
    void hide(int64_t now);
    bool visible(int64_t now) const
    {
        return shown_ && !(close_at_ >= 0 && now >= close_at_ + close_ms()) &&
               !(fade_at_ >= 0 &&
                 now >= fade_at_ + ms_of(tok::motion_volumeRestSlow) + ms_of(tok::motion_volumeScrimOut));
    }
    bool closing(int64_t now) const
    {
        return close_at_ >= 0 || (fade_at_ >= 0 && now >= fade_at_ + ms_of(tok::motion_volumeRestSlow));
    }
    Look look(int64_t now) const;
    bool moving(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    fx opacity(int64_t now) const;
    void prepare(Fonts& f, GlyphCache& g, int percent, bool playing, const std::string& artist,
                 const std::string& title, int64_t now, int groups);
    bool prepared(int percent, const std::string& artist, const std::string& title, bool faces) const;
    bool waits(const Fonts& f) const { return wait_ && f.worker() && f.landed() == wait_landed_; }
    void step(Fonts& f, GlyphCache& g, int64_t now);
    void ops(Frame& fr, int64_t now, uint16_t first, bool dims = true) const;
    int op_count(int64_t now) const;
    int dim(int64_t now) const;
    int op_part(int i) const { return i == PPlay && playing_ ? PPause : i; }
    void drawn(int64_t now);
    bool part(int i, Surface& s, const uint8_t*& mask, Rect& r) const;
    uint32_t builds() const { return builds_; }
    int artist_base() const { return artist_base_; }
    int title_base() const { return title_base_; }
    uint32_t part_version(int i) const { return i >= 0 && i < kParts ? part_[i].ver : 0; }
    size_t part_bytes() const;
    long plate_ink() const;
    static void warm(const std::string& artist, const std::string& title, std::vector<WarmText>& out);
    static void icons(std::vector<Icon>& out);
    int hit(fx x, fx y, fx k = kOne, fx size = kOne) const;
#if FD_DEVCTL
    void hit_look(int64_t now, fx& k, fx& size) const
    {
        Look lk = look(now);
        k = at_rest_ ? kOne : lk.k;
        size = at_rest_ ? kOne : lk.size;
    }
    void rect_of(int part, fx k, fx size, fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        fx r = fx_mul(tok::vol_hit / 2, size), cx = tok::canvasW / 2, ry = vol_lay().ring_y, gx = cx, gy = ry, h = r;
        switch (part) {
        case Exit:
            gx = tok::vol_exitX;
            gy = tok::vol_exitY;
            h = tok::adjustExit / 2;
            break;
        case Plus:
            gy = ry + fx_mul(tok::vol_plusY - ry, k);
            break;
        case Minus:
            gy = ry + fx_mul(tok::vol_minusY - ry, k);
            break;
        case Prev:
            gx = cx - fx_mul(tok::vol_skipX, k);
            break;
        case Ring:
            h = fx_mul(tok::vol_ring / 2, size);
            break;
        case Find:
            x0 = find_left();
            y0 = tok::vol_numberY - tok::adjustExit / 2;
            x1 = tok::canvasW;
            y1 = tok::vol_numberY + tok::adjustExit / 2;
            return;
        case Next:
            gx = cx + fx_mul(tok::vol_skipX, k);
            break;
        default:
            h = 0;
            break;
        }
        x0 = gx - h;
        y0 = gy - h;
        x1 = gx + h;
        y1 = gy + h;
    }
    int down_hit() const { return own_ && drag_ == Drag::Tap ? hit_ : None; }
    bool bottom_band() const { return bottom_band_; }
#endif
    Act event(const Event& in, int64_t now, int percent, const Pos& at);
    void set_step(int pct) { step_ = pct; }
    void set_blank(bool on)
    {
        if (on == blank_)
            return;
        blank_ = on;
        for (int i : {PNumber, PNumLo, PNumHi, PNumLo2, PNumHi2})
            part_[i].value = -2;
    }
    void set_bottom_band(bool on) { bottom_band_ = on; }
    bool set_find(bool on) { return std::exchange(find_, on) != on; }
    bool find() const { return find_; }
    bool words_ready() const;
    void set_near(int below, int above, int below2, int above2)
    {
        near_[0] = below;
        near_[1] = above;
        near_[2] = below2;
        near_[3] = above2;
    }
    int part_value(int i) const { return i >= 0 && i < kParts ? part_[i].value : -1; }
    int number() const { return to_; }
    void took(int percent) { keep_ = percent; }
    void anchor(int percent);
    bool seeking() const { return seeking_; }
    bool seek_moved() const { return seek_to_ != at_.ms; }
    int64_t seek_to() const { return seek_to_; }
    uint32_t seek_track() const { return at_.track; }
    const std::string& readout() const { return readout_; }
    int label_px() const { return label_px_; }
    bool held() const { return held_; }
    int hold_due(int64_t now);
    bool holding() const { return holding_ != 0; }
    void hold_refuse()
    {
        holding_ = 0;
        hold_touch_ = false;
    }
    void seek_show(int dir, int64_t pos, int64_t dur, int64_t now, bool opened);
    void seek_final(int64_t now);
    void seek_drop(int64_t now);
    bool seek_count(int64_t pos);
    bool lingering(int64_t now) const { return seek_end_ >= 0 && seek_k(now) > 0; }
    fx number_k(int64_t now) const;
    void key_hold(bool on, int64_t now);
    const std::string& seek_left() const { return seek_left_; }
    const std::string& seek_right() const { return seek_right_; }
    void release()
    {
        part_[POldArtist] = PartBuf{};
        part_[POldTitle] = PartBuf{};
    }
    size_t glow_bytes() const
    {
        size_t n = 0;
        for (int i : {PGlowPrev, PGlowRing, PGlowNext, PGlowPlus, PGlowMinus})
            n += part_[i].cov.size();
        return n;
    }
    bool playing() const { return playing_; }
    bool exit_lit() const { return exit_lit_; }
    bool owns() const { return own_; }
    bool drops() const { return drop_; }
    void touch() { own_ = drop_ = false; }
    void drop_touch();
    void cancel(int64_t now);
    int keep() const { return own_ && drag_ == Drag::Volume ? keep_ : -1; }
    enum Box { BExit, BFind, BNumber, BPlus, BRow, BMinus, BLabel, BArtist, BTitle, kBoxes };
    fx tilt_k(int64_t now) const;
    void tilt_frame(int64_t now);
    void tilt(int64_t now, double& rx, double& ry, double& depth) const;
    void plate(fx k, double* h) const;
    static double eye_px();
    Rect box(int i) const;
    Rect readout_box() const { return seeking_ ? part_[PReadout].r : Rect{}; }
    bool plate_moved() const { return plate_moved_; }
#ifndef FD_ALSA
    void shot_seek(int64_t to, int64_t dur);
    void shot_tilt(double rx, double ry);
#endif

private:
    enum class Drag : uint8_t { Tap, Volume, Seek, Off };
    enum class Up : uint8_t { Held, Acted, Idle, Cancelled };
    struct Shrink {
        int ok = 0, cut = 0, down = 0;
    };
    struct PartBuf {
        std::vector<uint8_t> cov;
        int w = 0, h = 0, value = -1;
        Rect r;
        uint32_t ver = 0;
        bool owed = false;
    };
    static constexpr int64_t ms_of(fx t) { return t >> kFxBits; }
public:
    static int64_t close_ms()
    {
        return std::max(ms_of(tok::motion_volumeTouchClose),
                        ms_of(tok::motion_volumeTouchScrim) - ms_of(tok::motion_volumeTouchScrimLead));
    }
    static int64_t cross_ms()
    {
        return std::max({ms_of(tok::motion_volumeTextOutFade), ms_of(tok::motion_volumeTextOut),
                         ms_of(tok::motion_volumeTextInAt) +
                             std::max(ms_of(tok::motion_volumeTextIn), ms_of(tok::motion_volumeTextInFade))});
    }
    int64_t end_at() const { return in_at_ + ms_of(tok::motion_volumeOpenEnd); }
    bool scrimmed(int64_t now) const { return scrim_k(now) * 2 >= kOne; }

private:
    int64_t number_at() const
    {
        return std::max(end_at(), chg_at_) + num_shift_ + ms_of(tok::motion_volumeNumberHold);
    }
    void rest_from(int64_t now)
    {
        fade_at_ = held_ || key_held_ ? -1 : std::max(end_at(), now) + ms_of(tok::motion_volumeRestHold);
    }
    void hold_end(int64_t now)
    {
        if (held_at_ >= 0)
            num_shift_ += now - held_at_;
        held_at_ = -1;
    }
    fx rest(int64_t now) const;
    fx scrim_k(int64_t now) const;
    fx seek_k(int64_t now) const;
    int glyph_hit(fx x, fx y) const;
    void seek_text_set(int64_t pos);
    void build_seek(Fonts& f);
    void revive(int64_t now);
    int cut_ms() const
    {
        return ms_of(cut_from_ ? fx_mul(tok::motion_volumeNumberFade, kOne - tok::seekNumberJoin)
                               : tok::motion_volumeNumberFade);
    }
    int number_room64() const;
    TextStyle number_style(Fonts& f, const std::string& num) const;
    static void number_place(Fonts& f, const TextStyle& ns, const std::string& num, int& x64, int& base);
    static TextStyle label_style(int& base);
    static int text_right();
    static constexpr fx find_left() { return tok::canvasW - tok::edge - tok::adjustExit; }
    static int pause_px();
    static int play_px();
    static std::string number_text(int percent) { return (percent < 10 ? "0" : "") + std::to_string(percent); }
    Act slide(const Event& e, int percent, const Pos& at);
    void tilt_at(fx x, fx y);
    void tilt_in(int64_t now, bool snap);
    void tilt_up(int64_t now, bool tap);
    void pose_at(fx k, double& rx, double& ry) const;
    int64_t tilt_hold() const { return tilt_tap_ ? ms_of(tok::motion_volumeTiltTapHold) : 0; }
    void corners(const double* h, int* out) const;
    bool corners_moved() const;
    template <class D> void build_part(int i, Rect r, D draw);
    void build_glyph(int i, const Coverage& cv, int cx, int cy);
    void build_glow_word(int i, Fonts& f, const char* word, int x64, int base);
    void build_value(int i, Fonts& f, int value);
    void near_values(int percent, int* out) const;
    bool numbers(Fonts& f, bool spare, bool& owed);
    void cross_lines(int64_t c, Line* line, Line* old) const;
    void look_key(const Look& l, int* out) const;
    void build_text(int i, Fonts& f, const TextStyle& st, const std::string& s, int x64, int base, Rect keep);
    static void line_bases(Fonts& f, int& artist, int& title);
    void place_lines(Fonts& f, int& artist, int& title, int& tpx, Shrink& s, bool& owed) const;
    void build_line(int i, Fonts& f, const std::string& s);
    void build_readout(Fonts& f);
    void build_plate(GlyphCache& g, int k);
    void build_glow(GlyphCache& g, int k);
    bool build_lines(Fonts& f);
    bool build(Fonts& f, GlyphCache& g, bool spare, int groups);
    fx press_k(int64_t now) const;
    int part_alpha(int i, const Look& l, fx pk) const;
    void anchor_of(int i, int& ax, int& ay) const;
    Xform flat_xform(int i, const Look& l) const;
    Rect line_clip(const Look& l) const;
    template <class F> void each_line(const Look& l, F fn) const;
    int part_ops(Frame* fr, int64_t now, uint16_t first, bool dims) const;
    int64_t press_end() const;
    bool shown_ = false, find_ = false;
    int percent_ = 0;
    bool playing_ = false;
    std::string artist_, title_;
    int64_t in_at_ = 0, fade_at_ = -1, chg_at_ = -1, close_at_ = -1, back_at_ = -1, held_at_ = -1, num_shift_ = 0,
            cross_at_ = -1;
    fx back_from_ = kOne, scrim_from_ = kOne, close_from_ = kOne, close_scrim_ = kOne, num_from_ = kOne, close_k_ = kOne,
       close_size_ = kOne, cut_from_ = 0;
    bool at_rest_ = false, cross_swap_ = false, num_seek_ = false;
    static constexpr int kLookKey = 20;
    int drawn_look_[kLookKey] = {};
    Line out_from_[2] = {{kOne, 0}, {kOne, 0}};
    bool held_ = false, own_ = false, drop_ = false, row_ = false, seeking_ = false, exit_lit_ = false, bottom_band_ = true;
    Drag drag_ = Drag::Tap;
    int hit_ = None, from_ = 0, to_ = 0, keep_ = -1, label_px_ = 0, step_ = (int)(tok::volume_stepDefault >> kFxBits);
    fx x0_ = 0, y0_ = 0, ax_ = 0, ay_ = 0, ly_ = 0;
    int64_t seek_to_ = 0;
    Pos at_;
    std::string readout_;
    bool tilt_ = false, tilt_tap_ = false, plate_moved_ = false, blank_ = false;
    int plate_ = 0;
    uint32_t wait_landed_ = 0;
    bool wait_ = false;
    double rx_ = 0, ry_ = 0, frx_ = 0, fry_ = 0;
    int64_t up_at_ = -1, up_from_ = -1, tilt_down_ = -1, in_from_ = -1;
    fx tx_ = 0, ty_ = 0, drawn_tx_ = 0, drawn_ty_ = 0, drawn_k_ = 0, tilt_from_ = 0, tilt_lift_ = kOne;
    PartBuf part_[kParts];
    Press exit_press_;
    int press_ = None, word_ = Exit, glow_word_ = None;
    int64_t press_up_ = -1;
    Up press_end_ = Up::Held;
    int corner_[kBoxes * 8] = {};
    uint32_t ver_seq_ = 0, builds_ = 0;
    int near_[4] = {-1, -1, -1, -1};
    int artist_base_ = 0, title_base_ = 0, title_px_ = 0;
    std::string artist_line_, title_line_;
    Shrink shrink_;
    bool lift_set_ = false, lift_ready_ = false;
    std::string lift_for_, lift_artist_;
    std::string part_readout_, part_artist_, part_title_;
    int glyph_ = None, holding_ = 0, seek_dir_ = 0;
    bool hold_touch_ = false, key_held_ = false;
    int64_t glyph_at_ = -1, seek_in_ = -1, seek_end_ = -1, seek_out_ = -1, num_cut_ = -1, seek_dur_ = 0, seek_pos_ = -1;
    std::string seek_left_, seek_right_, part_seek_l_, part_seek_r_;
};

class AdjustHud {
public:
    struct Col {
        std::string num, label;
        bool up = true, down = true;
        bool operator==(const Col& o) const { return num == o.num && label == o.label && up == o.up && down == o.down; }
    };
    enum Hit { None = -1, Exit, Up0, Down0, Up1, Down1 };
    enum Part {
        AExit,
        APlus0,
        AMinus0,
        ALabel0,
        ANum0,
        APlus1,
        AMinus1,
        ALabel1,
        ANum1,
        ALine1,
        ALine2,
        AGlowPlus,
        AGlowMinus,
        AGlowExit,
        kAdjParts
    };

    void open(int64_t now, std::vector<Col> cols, const std::string& line1, const std::string& line2);
    void set(std::vector<Col> cols, const std::string& line2, int64_t now);
    void hide(int64_t now)
    {
        if (hide_at_ < 0)
            hide_at_ = now;
        press_cancel(now);
    }
    void press(int h, int64_t now);
    void press_cancel(int64_t now);
    void press_up(bool tap, int64_t now);
    void drop(bool keep = false)
    {
        shown_ = false;
        hide_at_ = pop_at_[0] = pop_at_[1] = -1;
        drawn_pop_[0] = drawn_pop_[1] = kOne;
        dirty_ = true;
        press_reset();
        if (!keep)
            for (AdjPart& p : parts_)
                p = AdjPart{};
    }
    bool shown() const { return shown_; }
    bool closing() const { return hide_at_ >= 0; }
    bool visible(int64_t now) const { return shown_ && (hide_at_ < 0 || now < hide_at_ + fade_ms()); }
    bool opening(int64_t now) const;
    bool moving(int64_t now) const;
    int hit(fx x, fx y) const;
#if FD_DEVCTL
    Rect rect_of(int h) const
    {
        int e = px(tok::adjustExit), r = px(tok::overlayRing) / 2, i = (h - Up0) / 2;
        bool down = (h - Up0) % 2;
        if (h == Exit)
            return {0, 0, e, e};
        if (h < Up0 || i >= (int)cols_.size() || i >= 2 || !(down ? cols_[(size_t)i].down : cols_[(size_t)i].up))
            return {};
        int cx = col_x(i), cy = px(down ? tok::overlayMinusY : tok::overlayPlusY);
        return {cx - r, cy - r, cx + r, cy + r};
    }
#endif
    int number_at(fx x, fx y) const;
    Rect number_rect(int i) const { return i >= 0 && i < 2 ? num_rect_[i] : Rect{}; }
    void center(int h, fx& x, fx& y) const;
    const std::vector<Col>& cols() const { return cols_; }
    const std::string& line2() const { return line2_; }
    void invalidate() { dirty_ = true; }
    void step(Fonts& f, GlyphCache& g, int64_t now);
    void ops(Frame& fr, int64_t now, uint16_t first) const;
    bool part(int i, Surface& s, const uint8_t*& mask, Rect& r) const;
    uint32_t part_version(int i) const { return i >= 0 && i < kAdjParts ? parts_[i].ver : 0; }

private:
    static constexpr int kGlows = kAdjParts - AGlowPlus;
    enum class Up : uint8_t { Held, Acted, Idle, Cancelled };
    struct Legs {
        fx scrim = 0, number = 0, exit = 0, group = 0, text = 0, text_dx = 0, sign_glow = 0, exit_glow = 0;
    };
    struct AdjPart {
        std::vector<uint8_t> cov;
        int w = 0, h = 0;
        Rect r;
        uint32_t ver = 0;
        std::string key;
        bool owed = false;
    };
    static int fade_ms();
    Legs legs(int64_t now) const;
    fx pop(int i, int64_t now) const;
    int alpha_of(int i, const Legs& o) const;
    int col_x(int i) const;
    void press_reset();
    fx press_k(int64_t now) const;
    int64_t press_end() const;
    int press_glow() const
    {
        return exit_lit_ ? AGlowExit : press_ == None ? -1 : (press_ - Up0) % 2 ? AGlowMinus : AGlowPlus;
    }
    void step_parts(Fonts& f, GlyphCache& g);
    void step_glow(int i, Fonts& f, GlyphCache& g);
    bool shown_ = false, dirty_ = true, exit_lit_ = false;
    uint8_t glows_due_ = 0;
    int press_ = None;
    Up press_end_ = Up::Held;
    Press exit_press_;
    std::vector<Col> cols_;
    std::string line1_, line2_;
    int64_t in_at_ = 0, hide_at_ = -1, press_up_ = -1, pop_at_[2] = {-1, -1};
    fx pop_from_[2] = {kOne, kOne};
    mutable fx drawn_pop_[2] = {kOne, kOne};
    mutable int drawn_sign_ = 0, drawn_exit_ = 0;
    Rect num_rect_[2];
    AdjPart parts_[kAdjParts];
    uint32_t ver_seq_ = 0;
};

class Toast {
public:
    enum Place { Top, Bottom };
    struct Look {
        Rect strip, clip;
        int y = 0, h = 0, scrim = 0;
        fx a = 0, lit = 0;
    };
    Toast();
    void show(int64_t now, const std::string& artist, const std::string& title, bool track = false, bool typed = false);
    bool placed() const { return placed_; }
    bool bottom() const { return placed_ && place_ == Bottom; }
    void set_place(Place p, int64_t now);
    void to_top(int64_t now);
    void set_nav(bool on) { nav_ = on; }
    void follow(fx text, fx strip)
    {
        follow_text_ = text;
        follow_strip_ = strip;
    }
    void hide()
    {
        phase_ = Hidden;
        reset();
    }
    bool visible(int64_t now) const { return phase(now) != Hidden; }
    bool showing(int64_t now) const
    {
        Phase p = phase(now);
        return p == In || p == Hold;
    }
    const std::string& artist() const { return artist_; }
    const std::string& title() const { return title_; }
    bool track() const { return track_; }
    bool typed() const { return typed_; }
    bool rising(int64_t now) const { return phase(now) == In; }
    void leave(int64_t now)
    {
        if (phase(now) == Hold)
            hold_at_ -= hold_end() - now;
    }
    uint32_t shows() const { return shows_; }
    int64_t hold_end() const;
    bool hit(int64_t now, fx x, fx y) const;
#if FD_DEVCTL
    fx shown_pos(int64_t now) const { return pos(now); }
    fx surface_y() const { return surface(); }
    fx strip_h() const { return height(); }
#endif
    bool target() const { return target_; }
    bool pressed() const { return press_.held(); }
    void down(int64_t now)
    {
        press_.down(now);
        target_ = true;
    }
    bool tap(int64_t now)
    {
        press_.tap(now, target_);
        bool t = target_;
        target_ = false;
        return t;
    }
    void cancel(int64_t now)
    {
        press_.cancel(now);
        target_ = false;
    }
    void slop_cancel(int64_t now)
    {
        press_.slop_cancel(now, true);
        target_ = false;
    }
    void reset()
    {
        press_.reset();
        target_ = false;
        glow_.clear();
    }
    bool moving(int64_t now) const;
    bool in_motion(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    Rect rect() const;
    bool covers(int64_t now) const;
    void draw(Canvas& c, Fonts& f, int64_t now);
    void lay(Fonts& f);
    bool look(Fonts& f, int64_t now, Look& l);
    const std::string& line(int i) const { return i ? title_ : artist_; }
    bool text_at(Canvas& c, Fonts& f, int y, Rect clip, fx a, fx lit);
    bool glow_at(Canvas& c, Fonts& f, int y, Rect clip, fx a, fx lit);
    bool lines_at(Canvas& c, Fonts& f, int y, Rect clip, fx a);
    static int height_max();
    static std::string face_misfit(Fonts& f);
    static void warm(const std::string& artist, const std::string& title, std::vector<WarmText>& out,
                     bool typed = false);
    static int out_ms();

private:
    enum Phase { Hidden, In, Hold, Out };
    Phase phase(int64_t now) const;
    fx pos(int64_t now) const;
    fx fade(int64_t now) const;
    int in_ms() const;
    fx surface() const;
    int surface_px() const;
    int strip_y(fx e) const;
    fx height() const;
    int height_px() const;
    int lines_of(int i) const;
    int first_base(int i) const;
    int x64_of() const;
    int room64_of(int i) const;

    Phase phase_ = Hidden;
    fx drawn_e_ = -1, drawn_f_ = -1;
    fx follow_text_ = kOne, follow_strip_ = kOne;
    int64_t in_at_ = 0;
    fx in_from_ = 0, fade_from_ = 0;
    int64_t hold_at_ = 0;
    std::string artist_, title_;
    bool track_ = false, target_ = false, changed_ = false, typed_ = false;
    bool placed_ = false, nav_ = false;
    Place place_ = Top;
    uint32_t shows_ = 0;
    Press press_;
    PressGlow glow_;
    TextBlock b_[2];
    std::vector<GlowText> glow_t_;
    int box_[2] = {0, 0}, laid_px_[2] = {0, 0}, laid_room_[2] = {0, 0}, more_ = 0, laid_h_ = -1;
    bool laid_ = false, laid_ok_ = false, laid_ready_ = false, laid_typed_ = false;
};

class NavStrip {
public:
    void show(int64_t now);
    void hide(int64_t now);
    void drop() { phase_ = Hidden; }
    bool visible(int64_t now) const { return phase(now) != Hidden; }
    bool moving(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    fx eased(int64_t now) const;
    fx fade(int64_t now) const;
    void drawn(int64_t now)
    {
        drawn_ = eased(now);
        drawn_f_ = fade(now);
    }

private:
    enum Phase { Hidden, In, Hold, Out };
    Phase phase(int64_t now) const;

    Phase phase_ = Hidden;
    int64_t in_at_ = 0, hold_at_ = 0, out_at_ = -1;
    fx in_from_ = 0, fade_from_ = 0, out_from_ = kOne, fade_out_ = kOne, drawn_ = -1, drawn_f_ = -1;
};

}
