#include "pagemove.h"

#include <algorithm>
#include <cstring>

#include "tokens.h"

namespace fd {

namespace {

int ms(int32_t t) { return t >> kFxBits; }

bool on(const char* mode, const char* want) { return std::strcmp(mode, want) == 0; }

ContentForm form_of(const char* mode)
{
    return on(mode, "step") ? ContentForm::Step : on(mode, "rest") ? ContentForm::Rest : ContentForm::Zoom;
}

constexpr int kTail = 17;

}

fx Leg::at(int64_t e) const
{
    if (dur <= 0)
        return e >= delay ? to : from;
    if (e <= delay)
        return from;
    if (e >= end())
        return to;
    fx p = (fx)((e - delay) * kOne / dur);
    return fx_lerp(from, to, fd::curve(curve, p));
}

MoveForms MoveForms::board()
{
    MoveForms f;
    f.leave_fade = on(tok::motion_leaveFade, "fade");
    f.content = form_of(tok::motion_contentZoom);
    f.chrome_slide = on(tok::motion_chromeSlide, "slide");
    f.header_zoom = on(tok::motion_headerForm, "zoom");
    f.t3m_fade = on(tok::motion_t3mForm, "fade");
    f.word_morph = on(tok::motion_wordForm, "morph");
    f.hub_rows = form_of(tok::motion_contentHubRows);
    f.page_rows = form_of(tok::motion_contentPageRows);
    return f;
}

const Leg* PageMove::leg(Part p, Prop q) const
{
    for (const Leg& l : legs_)
        if (l.part == p && l.prop == q)
            return &l;
    return nullptr;
}

fx PageMove::eval(const Leg& l, int64_t e) const
{
    if (held(l.part)) {
        if (l.part != Part::Word && l.part != Part::LeaveWord)
            return base_[(int)l.part][(int)l.prop];
        return l.at(std::min<int64_t>(e, (int64_t)l.delay - 1));
    }
    if (tied_ >> (int)l.part & 1 && (held(Part::Word) || held(Part::LeaveWord)))
        return l.at(std::min<int64_t>(e, (int64_t)l.delay - 1));
    if (l.part == Part::Leave && held(Part::Content))
        return l.at(std::min<int64_t>(e, l.dur > kTail ? l.end() - kTail : (int64_t)l.delay - 1));
    return l.at(e);
}

fx PageMove::at(Part p, Prop q, int64_t t) const
{
    const Leg* l = leg(p, q);
    return l ? eval(*l, t - t0_) : base_[(int)p][(int)q];
}

bool PageMove::moving(Part p, int64_t t) const
{
    int64_t e = t - t0_;
    for (const Leg& l : legs_)
        if (l.part == p && l.dur > 0 && e > l.delay && e < l.end())
            return true;
    return false;
}

int64_t PageMove::part_end(Part p) const
{
    int64_t end = 0;
    for (const Leg& l : legs_)
        if (l.part == p)
            end = std::max(end, l.end());
    return t0_ + end;
}

void PageMove::set(Part p, Prop q, fx v) { base_[(int)p][(int)q] = v; }

void PageMove::from(Part p, Prop q, fx v)
{
    for (Leg& l : legs_)
        if (l.part == p && l.prop == q) {
            l.from = v;
            return;
        }
    set(p, q, v);
}

void PageMove::add(const Leg& l)
{
    for (Leg& x : legs_)
        if (x.part == l.part && x.prop == l.prop) {
            x = l;
            return;
        }
    legs_.push_back(l);
}

void PageMove::ramp(Part p, Prop q, fx from, fx to, int delay, int dur, Curve c)
{
    add(Leg{p, q, from, to, delay, std::max(dur, 0), c});
}

void PageMove::step(Part p, Prop q, fx from, fx to, int delay) { add(Leg{p, q, from, to, delay, 0, Curve::Linear}); }

void PageMove::finish()
{
    int end = std::max(end_, swap_);
    for (const Leg& l : legs_)
        end = std::max(end, (int)l.end());
    end_ = end;
    if (end_at_ > 0)
        end_ = std::max(swap_, end_at_);
}

int PageMove::word_legs(WordLeg k, const MoveEnds& e, int delay)
{
    auto box = [&](Part p, fx s0, fx s1, fx x0, fx x1, fx y0, fx y1, int sd, int sl, int xd, int xl, int yd, int yl,
                   Curve sc, Curve xc, Curve yc) {
        if (!morph_)
            return;
        ramp(p, Prop::S, s0, s1, delay + sd, sl, sc);
        ramp(p, Prop::X, x0, x1, delay + xd, xl, xc);
        ramp(p, Prop::Y, y0, y1, delay + yd, yl, yc);
    };
    auto pair = [&](int sd, int sl, int xd, int xl, int yd, int yl, Curve sc, Curve xc, Curve yc, int ad, int al) {
        for (Part p : {Part::LeaveWord, Part::Word})
            box(p, e.morph_s0, e.morph_s1, e.morph_x0, e.morph_x1, e.morph_y0, e.morph_y1, sd, sl, xd, xl, yd, yl, sc,
                xc, yc);
        ramp(Part::LeaveWord, Prop::A, kOne, 0, delay + ad, al, Curve::Linear);
        ramp(Part::Word, Prop::A, 0, kOne, delay + ad, al, Curve::Linear);
        return delay + std::max({sd + sl, xd + xl, yd + yl, ad + al});
    };
    auto word = [&](int sd, int sl, int xd, int xl, int yd, int yl, Curve sc, Curve xc, Curve yc, int out) {
        box(Part::Word, e.word_s0, e.word_s1, e.word_x0, e.word_x1, e.word_y0, e.word_y1, sd, sl, xd, xl, yd, yl, sc, xc,
            yc);
        step(Part::Word, Prop::A, kOne, 0, delay + out);
    };
    int t4md = ms(tok::motion_t4mDelay);
    switch (k) {
    case WordLeg::HomeOpen: {
        int wl = ms(tok::motion_t2Word), bd = ms(tok::motion_t2BaseDelay), bl = ms(tok::motion_t2Base);
        int end = std::max(wl, bd + bl);
        word(0, wl, bd, bl, bd, bl, Curve::WordOpen, Curve::EaseOut, Curve::EaseOut, end);
        return delay + end;
    }
    case WordLeg::HomeBack: {
        int sd = e.retarget ? 0 : ms(tok::motion_t4hWordDelay), bl = ms(tok::motion_t4hBox);
        int sl = ms(tok::motion_t4hWordDelay) + ms(tok::motion_t4hWord) - sd;
        word(sd, sl, 0, bl, 0, bl, Curve::PowOut15, Curve::PowOut15, Curve::PowOut15,
             ms(tok::motion_t4hSwap) + ms(tok::motion_t4hItems));
        return delay + std::max(sd + sl, bl);
    }
    case WordLeg::Push:
        if (e.morph_kind == MorphKind::Row) {
            int sl = ms(tok::motion_morphScale), pd = ms(tok::motion_morphRowPenDelay), pl = ms(tok::motion_morphRowPen);
            return pair(0, sl, pd, pl, 0, sl, Curve::EaseOut, Curve::EaseOut, Curve::EaseOut, 0, pd + pl);
        } else {
            int l = ms(tok::motion_morphPush);
            return pair(t4md, l, t4md, l, t4md, l, Curve::CubicOut, Curve::CubicOut, Curve::CubicOut, t4md, l);
        }
    case WordLeg::Pop:
        if (e.morph_kind == MorphKind::Row) {
            int end = ms(tok::motion_morphRowPop), sd = e.retarget ? 0 : ms(tok::motion_morphRowPopDelay);
            return pair(sd, end - sd, 0, end, 0, end, Curve::PowOut15, Curve::PowOut15, Curve::PowOut15, 0, end);
        } else {
            int l = ms(tok::motion_morphPop);
            return pair(t4md, l, t4md, l, t4md, l, Curve::CubicOut, Curve::CubicOut, Curve::CubicOut, t4md, l);
        }
    case WordLeg::Grow: {
        int ld = ms(tok::motion_t3mLabelDelay), ll = ms(tok::motion_t3mLabel);
        int bd = ms(tok::motion_t3mBaseDelay), bl = ms(tok::motion_t3mBase);
        int end = std::max(ld + ll, bd + bl);
        word(ld, ll, ld, ll, bd, bl, Curve::EaseOut, Curve::EaseOut, Curve::CubicOut, end);
        return delay + end;
    }
    case WordLeg::Shrink: {
        int l = ms(tok::motion_t4m);
        word(t4md, l, t4md, l, t4md, l, Curve::CubicOut, Curve::CubicOut, Curve::CubicOut, t4md + l);
        return delay + t4md + l;
    }
    case WordLeg::Hold: {
        set(Part::Word, Prop::S, e.word_s0);
        set(Part::Word, Prop::X, e.word_x0);
        set(Part::Word, Prop::Y, e.word_y0);
        set(Part::Word, Prop::A, kOne);
        int end = std::max(end_, swap_);
        for (const Leg& l : legs_)
            end = std::max(end, (int)l.end());
        return end;
    }
    }
    return delay;
}

void PageMove::rows_in(const MoveEnds& e, const MoveForms& f)
{
    bool t2 = kind_ == MoveKind::T2 || kind_ == MoveKind::T2n;
    legs_.erase(std::remove_if(legs_.begin(), legs_.end(), [](const Leg& l) { return l.part == Part::Content; }),
                legs_.end());
    set(Part::Content, Prop::S, kOne);
    if (f.content == ContentForm::Rest) {
        step(Part::Content, Prop::A, 0, kOne, 0);
        step(Part::Leave, Prop::A, kOne, 0, 0);
    } else {
        int rl = ms(tok::motion_rows);
        ramp(Part::Content, Prop::S, tok::motion_rowsDy, kOne, 0, rl, Curve::PowOut15);
        ramp(Part::Content, Prop::X, e.rows_dx, 0, 0, rl, Curve::PowOut15);
        if (f.content == ContentForm::Step)
            step(Part::Content, Prop::A, 0, kOne, 0);
        else if (t2)
            ramp(Part::Content, Prop::A, tok::motion_rowsT2Alpha, kOne, 0, ms(tok::motion_rowsT2Fade), Curve::Linear);
        else
            ramp(Part::Content, Prop::A, 0, kOne, 0, ms(tok::motion_rowsFade), Curve::SmoothStep);
    }
    if (t2) {
        Leg g = *leg(Part::Content, Prop::A);
        g.part = Part::Ground;
        add(g);
        hold(Part::Ground);
    }
}

void PageMove::pop_in(const MoveEnds& e, const MoveForms& f)
{
    int after = ms(tok::motion_contentAfter), from = ms(tok::motion_leave);
    int word = word_end_ > 0 ? word_end_ : ms(tok::motion_headerDelay) + ms(tok::motion_header);
    int end = std::max(word + after, from + after);
    legs_.erase(std::remove_if(legs_.begin(), legs_.end(), [](const Leg& l) { return l.part == Part::Content; }),
                legs_.end());
    if (f.content == ContentForm::Zoom)
        add(Leg{Part::Content, Prop::A, 0, kOne, from, end - from, Curve::Linear, after});
    else
        step(Part::Content, Prop::A, 0, kOne, from);
    if (!e.rows && f.content != ContentForm::Rest)
        add(Leg{Part::Content, Prop::S, tok::motion_contentScale, kOne, from, end - from, Curve::EaseOut, after});
    else
        set(Part::Content, Prop::S, kOne);
}

int PageMove::np_ink(NpForm form, const MoveForms& f)
{
    switch (form) {
    case NpForm::Front:
        return ms(tok::motion_t7PaneInk);
    case NpForm::Ring:
        return (f.leave_fade ? ms(tok::motion_t7RingLeave) : 0) + ms(tok::motion_t7RingDark);
    case NpForm::Page:
        break;
    }
    return ms(tok::motion_t7Leave) + ms(tok::motion_npDark);
}

void PageMove::np_legs(MoveKind k, const MoveEnds& e, const MoveForms& f)
{
    if (k == MoveKind::T8) {
        int out = ms(tok::motion_t8OutEnd), in = out + ms(tok::motion_npDark);
        ramp(Part::NpOut, Prop::R, 0, tok::motion_t8OutAngle, ms(tok::motion_t8OutDelay), ms(tok::motion_t8Out),
             Curve::PowIn15);
        step(Part::NpOut, Prop::A, kOne, 0, out);
        if (e.np_cut) {
            step(Part::NpUnder, Prop::A, 0, kOne, in);
        } else if (e.np_form == NpForm::Front) {
            ramp(Part::NpUnder, Prop::A, 0, kOne, in, ms(tok::motion_t8InFade), Curve::Linear);
            ramp(Part::NpUnder, Prop::R, tok::motion_t8InAngle, 0, in + ms(tok::motion_t8InDelay), ms(tok::motion_t8In),
                 Curve::CubicOut);
            int sd = in + ms(tok::motion_t8SlideDelay), sl = ms(tok::motion_t8Slide);
            ramp(Part::NpUnder, Prop::X, e.np_x, 0, sd, sl, Curve::CubicOut);
            ramp(Part::NpUnder, Prop::Y, e.np_y, 0, sd, sl, Curve::CubicOut);
        } else {
            ramp(Part::NpUnder, Prop::A, 0, kOne, in + ms(tok::motion_t8PageFadeDelay), ms(tok::motion_t8PageFade),
                 Curve::Linear);
            ramp(Part::NpUnder, Prop::X, e.np_x, 0, in, ms(tok::motion_t8Page), Curve::CubicOut);
        }
        return;
    }
    switch (e.np_form) {
    case NpForm::Page:
        if (f.leave_fade)
            ramp(Part::NpLeave, Prop::A, kOne, 0, 0, ms(tok::motion_t7Leave), Curve::Linear);
        else
            step(Part::NpLeave, Prop::A, kOne, 0, 0);
        break;
    case NpForm::Front: {
        int sh = ms(tok::motion_t7PaneShift), st = ms(tok::motion_t7PaneStep);
        ramp(Part::NpLeave, Prop::X, 0, e.np_left, 0, sh, Curve::Linear);
        ramp(Part::NpEdge, Prop::X, 0, e.np_right, 0, st, Curve::Linear);
        ramp(Part::NpEdge, Prop::Y, 0, e.np_back - e.np_right, st, st, Curve::Linear);
        ramp(Part::NpPeek, Prop::A, kOne, 0, 0, sh, Curve::Linear);
        ramp(Part::NpLeave, Prop::R, 0, tok::motion_t7PaneAngle, ms(tok::motion_t7PaneDelay), ms(tok::motion_t7PaneTurn),
             Curve::PowIn15);
        step(Part::NpLeave, Prop::A, kOne, 0, ms(tok::motion_t7PaneEnd));
        break;
    }
    case NpForm::Ring:
        if (f.leave_fade) {
            int rl = ms(tok::motion_t7RingLeave), md = ms(tok::motion_t7RingMusicDelay), ml = ms(tok::motion_t7RingMusic);
            ramp(Part::NpLeave, Prop::X, 0, e.np_x, 0, rl, Curve::Linear);
            ramp(Part::NpLeave, Prop::A, kOne, 0, 0, rl, Curve::Linear);
            ramp(Part::NpPeek, Prop::A, kOne, 0, 0, rl, Curve::Linear);
            ramp(Part::NpMusic, Prop::X, 0, e.np_x, md, ml, Curve::Linear);
            ramp(Part::NpMusic, Prop::A, kOne, 0, md, ml, Curve::Linear);
        } else {
            step(Part::NpLeave, Prop::A, kOne, 0, 0);
            step(Part::NpPeek, Prop::A, kOne, 0, 0);
            step(Part::NpMusic, Prop::A, kOne, 0, 0);
        }
        break;
    }
    int ink = np_ink(e.np_form, f);
    if (e.np_cut) {
        step(Part::NpIn, Prop::A, 0, kOne, ink);
        step(Part::NpPhoto, Prop::A, 0, kOne, ink);
        return;
    }
    ramp(Part::NpIn, Prop::A, 0, kOne, ink, ms(tok::motion_t7Fade), Curve::EaseOut);
    ramp(Part::NpIn, Prop::R, tok::motion_t7Angle, 0, ink + ms(tok::motion_t7TurnDelay), ms(tok::motion_t7Turn),
         Curve::QuartOut);
    step(Part::NpPhoto, Prop::A, 0, kOne, ink + ms(tok::motion_t7Rest));
}

void PageMove::page_in(const MoveEnds& e, const MoveForms& f)
{
    int hd = ms(tok::motion_headerDelay), hl = ms(tok::motion_header);
    if (!e.zoom) {
        step(Part::Header, Prop::A, 0, kOne, hd);
    } else if (!f.header_zoom) {
        step(Part::Header, Prop::A, 0, kOne, hd + hl);
    } else {
        ramp(Part::Zoom, Prop::S, tok::motion_headerZoom, kOne, hd, hl, Curve::EaseOut);
        step(Part::Zoom, Prop::A, 0, kOne, hd);
        step(Part::Header, Prop::A, 0, kOne, hd + hl);
    }
    if (e.pivots) {
        int pd = ms(tok::motion_pivotDelay), pl = ms(tok::motion_pivotIn), pf = ms(tok::motion_pivotFade);
        if (f.chrome_slide) {
            ramp(Part::Pivots, Prop::X, e.pivot_x, 0, pd, pl, Curve::EaseOut);
            ramp(Part::Pivots, Prop::Y, e.pivot_y, 0, pd, pl, Curve::EaseOut);
            ramp(Part::Pivots, Prop::A, 0, kOne, pd, pf, Curve::Linear);
        } else {
            step(Part::Pivots, Prop::A, 0, kOne, pd + pl);
        }
    }
    if (e.grounds)
        ramp(Part::Ground, Prop::A, 0, kOne, ms(tok::motion_groundDelay), ms(tok::motion_ground), Curve::Linear);
    if (kind_ == MoveKind::T4 || kind_ == MoveKind::T4m || kind_ == MoveKind::T4a) {
        pop_in(e, f);
        return;
    }
    int cd = ms(tok::motion_contentDelay), cl = ms(tok::motion_content);
    if (f.content == ContentForm::Rest) {
        step(Part::Content, Prop::A, 0, kOne, cd + cl);
        set(Part::Content, Prop::S, kOne);
    } else {
        ramp(Part::Content, Prop::S, tok::motion_contentScale, kOne, cd, cl, Curve::EaseOut);
        if (f.content == ContentForm::Step)
            step(Part::Content, Prop::A, 0, kOne, cd);
        else
            ramp(Part::Content, Prop::A, 0, kOne, cd, cl, Curve::Linear);
    }
    if (e.rows)
        rows_in(e, f);
}

void PageMove::tile_back(const MoveEnds& e)
{
    if (!e.tile_back)
        return;
    int l = ms(tok::motion_tileBack);
    ramp(Part::Tile, Prop::S, e.tile_s0, e.tile_s1, 0, l, Curve::CubicOut);
    ramp(Part::Tile, Prop::X, e.tile_x0, e.tile_x1, 0, l, Curve::CubicOut);
    ramp(Part::Tile, Prop::Y, e.tile_y0, e.tile_y1, 0, l, Curve::CubicOut);
    set(Part::Tile, Prop::A, kOne);
}

void PageMove::col_legs(const MoveEnds& e, const MoveForms& f)
{
    swap_ = ms(tok::motion_swap);
    step(Part::Leave, Prop::A, kOne, 0, 0);
    if (f.leave_fade)
        ramp(Part::LeaveHeader, Prop::A, kOne, 0, 0, ms(tok::motion_leave), Curve::Linear);
    else
        step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
    step(Part::LeavePivots, Prop::A, kOne, 0, 0);
    int g = ms(tok::motion_ground);
    if (e.grounds) {
        ramp(Part::LeaveGround, Prop::A, kOne, 0, 0, g, Curve::Linear);
        ramp(Part::Ground, Prop::A, 0, kOne, 0, g, Curve::Linear);
    } else {
        set(Part::LeaveGround, Prop::A, kOne);
    }
    int word_end = std::max(ms(tok::motion_t3mLabelDelay) + ms(tok::motion_t3mLabel),
                            ms(tok::motion_t3mBaseDelay) + ms(tok::motion_t3mBase));
    if (e.word)
        word_end = word_end_ = word_legs(WordLeg::Grow, e);
    step(Part::Header, Prop::A, 0, kOne, word_end);
    tie(Part::Header);
    const Leg* s = leg(Part::Word, Prop::S);
    int from = s ? (int)s->end() : ms(tok::motion_t3mLabelDelay) + ms(tok::motion_t3mLabel);
    if (f.t3m_fade)
        ramp(Part::Content, Prop::A, 0, kOne, from, ms(tok::motion_t3cFade), Curve::Linear);
    else
        step(Part::Content, Prop::A, 0, kOne, from);
    set(Part::Content, Prop::S, kOne);
}

void PageMove::art_legs(const MoveEnds& e, const MoveForms& f)
{
    swap_ = ms(tok::motion_swap);
    step(Part::Leave, Prop::A, kOne, 0, 0);
    step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
    step(Part::LeavePivots, Prop::A, kOne, 0, 0);
    int g = ms(tok::motion_ground);
    if (e.grounds) {
        ramp(Part::LeaveGround, Prop::A, kOne, 0, 0, g, Curve::Linear);
        ramp(Part::Ground, Prop::A, 0, kOne, 0, g, Curve::Linear);
    } else {
        set(Part::LeaveGround, Prop::A, kOne);
    }
    int td = ms(tok::motion_t3mTileDelay), tl = ms(tok::motion_t3mTile);
    ramp(Part::Tile, Prop::S, e.tile_s0, e.tile_s1, td, tl, Curve::CubicOut);
    ramp(Part::Tile, Prop::X, e.tile_x0, e.tile_x1, td, tl, Curve::CubicOut);
    ramp(Part::Tile, Prop::Y, e.tile_y0, e.tile_y1, td, tl, Curve::CubicOut);
    set(Part::Tile, Prop::A, kOne);
    int fd = ms(tok::motion_t3aFadeDelay), fl = ms(tok::motion_t3aFade);
    if (f.t3m_fade)
        ramp(Part::Content, Prop::A, 0, kOne, fd, fl, Curve::Linear);
    else
        step(Part::Content, Prop::A, 0, kOne, fd);
    set(Part::Content, Prop::S, kOne);
    int word_end = fd + fl;
    if (e.word)
        word_end = word_end_ = word_legs(e.col_hold ? WordLeg::Hold : WordLeg::Grow, e);
    step(Part::Header, Prop::A, 0, kOne, word_end);
    tie(Part::Header);
}

void PageMove::art_back_legs(const MoveEnds& e, const MoveForms& f)
{
    int leave = ms(tok::motion_leave);
    if (f.leave_fade)
        ramp(Part::Leave, Prop::A, kOne, 0, 0, leave, Curve::Linear);
    else
        step(Part::Leave, Prop::A, kOne, 0, 0);
    step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
    set(Part::LeaveGround, Prop::A, kOne);
    tile_back(e);
    if (e.col_hold) {
        swap_ = 0;
        set(Part::Content, Prop::A, kOne);
        set(Part::Content, Prop::S, kOne);
        set(Part::Pivots, Prop::A, kOne);
        set(Part::Ground, Prop::A, kOne);
        if (e.word)
            word_end_ = word_legs(WordLeg::Hold, e);
        step(Part::Header, Prop::A, 0, kOne, word_end_);
        tie(Part::Header);
        return;
    }
    swap_ = ms(tok::motion_swap);
    if (e.word)
        word_end_ = word_legs(WordLeg::Shrink, e);
    page_in(e, f);
}

void PageMove::start(MoveKind k, int64_t t0, const MoveEnds& e, const MoveForms& f)
{
    kind_ = k;
    t0_ = t0;
    live_ = true;
    reversed_ = false;
    morph_ = f.word_morph;
    legs_.clear();
    for (auto& row : base_)
        for (int q = 0; q < (int)Prop::Count; q++)
            row[q] = q == (int)Prop::S ? kOne : 0;
    swap_ = end_ = word_end_ = 0;
    end_at_ = e.end_at;
    held_ = tied_ = 0;
    int leave = ms(tok::motion_leave);
    auto leave_page = [&](int dur, bool header) {
        if (f.leave_fade) {
            ramp(Part::Leave, Prop::A, kOne, 0, 0, dur, Curve::Linear);
            if (header)
                ramp(Part::LeaveHeader, Prop::A, kOne, 0, 0, dur, Curve::Linear);
        } else {
            step(Part::Leave, Prop::A, kOne, 0, 0);
            if (header)
                step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
        }
        if (e.grounds)
            ramp(Part::LeaveGround, Prop::A, kOne, 0, 0, f.leave_fade ? dur : 0, Curve::Linear);
        else
            set(Part::LeaveGround, Prop::A, kOne);
    };
    switch (k) {
    case MoveKind::T3:
    case MoveKind::T4:
    case MoveKind::T4m: {
        swap_ = ms(tok::motion_swap);
        bool row = k == MoveKind::T3 && e.morph && e.morph_kind == MorphKind::Row;
        leave_page(leave, true);
        if (f.leave_fade)
            ramp(Part::LeavePivots, Prop::A, kOne, 0, 0, leave, Curve::Linear);
        else
            step(Part::LeavePivots, Prop::A, kOne, 0, 0);
        if (k != MoveKind::T4m && e.morph)
            word_end_ = word_legs(k == MoveKind::T3 ? WordLeg::Push : WordLeg::Pop, e);
        if (k == MoveKind::T4m && e.word)
            word_end_ = word_legs(WordLeg::Shrink, e);
        if (k == MoveKind::T4m)
            tile_back(e);
        page_in(e, f);
        if (k != MoveKind::T4m && e.morph) {
            if (e.morph_header_in) {
                step(Part::Header, Prop::A, 0, kOne, word_end_);
                tie(Part::Header);
            }
            if (e.morph_header_out)
                step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
        }
        if (row) {
            step(Part::Leave, Prop::A, kOne, 0, 0);
            const Leg* s = leg(Part::Word, Prop::S);
            const Leg* y = leg(Part::Word, Prop::Y);
            int out = word_end_;
            for (int t = 0; s && y && t < word_end_; t += kTail)
                if (y->at(t) - fx_mul(e.row_ascent, s->at(t)) <= e.row_band) {
                    out = t;
                    break;
                }
            if (e.row_live) {
                ramp(Part::LeaveHeader, Prop::A, kOne, 0, 0, word_end_, Curve::Linear);
                ramp(Part::LeavePivots, Prop::A, kOne, 0, 0, word_end_, Curve::Linear);
            } else {
                step(Part::LeaveHeader, Prop::A, kOne, 0, out);
                step(Part::LeavePivots, Prop::A, kOne, 0, out);
            }
            tie(Part::LeaveHeader);
            tie(Part::LeavePivots);
        }
        break;
    }
    case MoveKind::T3c:
        col_legs(e, f);
        break;
    case MoveKind::T3a:
        art_legs(e, f);
        break;
    case MoveKind::T4a:
        art_back_legs(e, f);
        break;
    case MoveKind::T3m: {
        swap_ = ms(tok::motion_swap);
        step(Part::Leave, Prop::A, kOne, 0, 0);
        if (f.leave_fade)
            ramp(Part::LeaveHeader, Prop::A, kOne, 0, 0, leave, Curve::Linear);
        else
            step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
        step(Part::LeavePivots, Prop::A, kOne, 0, 0);
        int g = ms(tok::motion_ground);
        if (e.grounds) {
            ramp(Part::LeaveGround, Prop::A, kOne, 0, 0, g, Curve::Linear);
            ramp(Part::Ground, Prop::A, 0, kOne, 0, g, Curve::Linear);
        } else {
            set(Part::LeaveGround, Prop::A, kOne);
        }
        int td = ms(tok::motion_t3mTileDelay), tl = ms(tok::motion_t3mTile);
        ramp(Part::Tile, Prop::S, e.tile_s0, e.tile_s1, td, tl, Curve::CubicOut);
        ramp(Part::Tile, Prop::X, e.tile_x0, e.tile_x1, td, tl, Curve::CubicOut);
        ramp(Part::Tile, Prop::Y, e.tile_y0, e.tile_y1, td, tl, Curve::CubicOut);
        set(Part::Tile, Prop::A, kOne);
        int word_end = std::max(ms(tok::motion_t3mLabelDelay) + ms(tok::motion_t3mLabel),
                                ms(tok::motion_t3mBaseDelay) + ms(tok::motion_t3mBase));
        if (e.word)
            word_end = word_end_ = word_legs(WordLeg::Grow, e);
        step(Part::Header, Prop::A, 0, kOne, word_end);
        tie(Part::Header);
        int fd = ms(tok::motion_t3mFadeDelay), fl = ms(tok::motion_t3mFade);
        if (f.t3m_fade)
            ramp(Part::Content, Prop::A, 0, kOne, fd, fl, Curve::Linear);
        else
            step(Part::Content, Prop::A, 0, kOne, fd);
        set(Part::Content, Prop::S, kOne);
        break;
    }
    case MoveKind::T2:
    case MoveKind::T2n: {
        bool word = k == MoveKind::T2 && e.word;
        swap_ = ms(word ? tok::motion_t2Swap : tok::motion_swap);
        step(Part::Home, Prop::A, kOne, 0, 0);
        ramp(Part::Peek, Prop::A, e.peek0, 0, 0, ms(tok::motion_t2Peek), Curve::Linear);
        if (!word) {
            page_in(e, f);
            break;
        }
        word_end_ = word_legs(WordLeg::HomeOpen, e);
        step(Part::Header, Prop::A, 0, kOne, word_end_);
        tie(Part::Header);
        if (e.pivots) {
            int pd = ms(tok::motion_t2PivotDelay), pl = ms(tok::motion_pivotIn), pf = ms(tok::motion_pivotFade);
            if (f.chrome_slide) {
                ramp(Part::Pivots, Prop::X, e.pivot_x, 0, pd, pl, Curve::EaseOut);
                ramp(Part::Pivots, Prop::Y, e.pivot_y, 0, pd, pl, Curve::EaseOut);
                ramp(Part::Pivots, Prop::A, 0, kOne, pd, pf, Curve::Linear);
            } else {
                step(Part::Pivots, Prop::A, 0, kOne, pd + pl);
            }
        }
        if (e.rows) {
            rows_in(e, f);
            break;
        }
        ramp(Part::Ground, Prop::A, 0, kOne, ms(tok::motion_t2GroundDelay), ms(tok::motion_t2Ground), Curve::Linear);
        int cd = ms(tok::motion_t2ContentDelay), cl = ms(tok::motion_t2Content);
        int ad = ms(tok::motion_t2FadeDelay), al = ms(tok::motion_t2Fade);
        if (f.content == ContentForm::Rest) {
            step(Part::Content, Prop::A, 0, kOne, cd + cl);
        } else {
            ramp(Part::Content, Prop::S, tok::motion_contentScale, kOne, cd, cl, Curve::EaseOut);
            if (f.content == ContentForm::Step)
                step(Part::Content, Prop::A, 0, kOne, ad);
            else
                ramp(Part::Content, Prop::A, 0, kOne, ad, al, Curve::Linear);
        }
        break;
    }
    case MoveKind::T4h:
    case MoveKind::T4n: {
        bool word = k == MoveKind::T4h && e.word;
        swap_ = ms(tok::motion_t4hSwap);
        int pl = ms(tok::motion_t4hPivot), cl = ms(tok::motion_t4hContent);
        leave_page(cl, !word);
        if (f.leave_fade && f.chrome_slide) {
            ramp(Part::LeavePivots, Prop::X, 0, e.pivot_x, 0, pl, Curve::EaseIn);
            ramp(Part::LeavePivots, Prop::Y, 0, e.pivot_y, 0, pl, Curve::EaseIn);
            ramp(Part::LeavePivots, Prop::A, kOne, 0, 0, pl, Curve::EaseIn);
        } else if (f.leave_fade) {
            ramp(Part::LeavePivots, Prop::A, kOne, 0, 0, pl, Curve::EaseIn);
        } else {
            step(Part::LeavePivots, Prop::A, kOne, 0, 0);
        }
        int hd = swap_, hl = ms(tok::motion_t4hItems);
        ramp(Part::Home, Prop::A, 0, kOne, hd, hl, Curve::Linear);
        ramp(Part::Peek, Prop::A, 0, e.peek1, ms(tok::motion_t4hPeekDelay), ms(tok::motion_t4hPeek), Curve::Linear);
        if (word) {
            word_end_ = word_legs(WordLeg::HomeBack, e);
            ramp(Part::Look, Prop::A, 0, kOne, hd, hl, Curve::Linear);
            tie(Part::Look);
            ramp(Part::Sub, Prop::A, 0, e.sub, ms(tok::motion_t4hSubDelay), ms(tok::motion_t4hSub), Curve::EaseOut);
        } else {
            ramp(Part::Sub, Prop::A, 0, e.sub, hd, hl, Curve::Linear);
        }
        break;
    }
    case MoveKind::T7:
    case MoveKind::T8:
        np_legs(k, e, f);
        break;
    case MoveKind::None:
        break;
    }
    if (k != MoveKind::T3m &&
        std::any_of(legs_.begin(), legs_.end(), [](const Leg& l) { return l.part == Part::Content; }))
        hold(Part::Content);
    finish();
}

void PageMove::reverse(int64_t now)
{
    int64_t e = std::max<int64_t>(now - t0_, 0);
    std::vector<Leg> back;
    back.reserve(legs_.size());
    int end = 0;
    for (const Leg& l : legs_) {
        Leg r = l;
        r.curve = Curve::Linear;
        r.pin = 0;
        r.from = eval(l, e);
        r.to = l.from;
        if (l.dur <= 0) {
            r.delay = e >= l.delay ? (int)(e - l.delay) : 0;
            r.dur = 0;
        } else {
            r.delay = 0;
            r.dur = (int)std::clamp<int64_t>(e - l.delay, 0, l.dur);
        }
        end = std::max(end, (int)r.end());
        back.push_back(r);
    }
    legs_.swap(back);
    t0_ = now;
    swap_ = 0;
    end_ = end;
    end_at_ = 0;
    held_ = tied_ = 0;
    reversed_ = true;
}

void PageMove::shift(Part p, int ms, int64_t from)
{
    if (ms <= 0)
        return;
    for (Leg& l : legs_)
        if (l.part == p && (held(p) || t0_ + l.delay >= from))
            l.delay += ms;
    finish();
}

int PageMove::release(Part p, int64_t at)
{
    if (!held(p))
        return 0;
    held_ &= ~(1u << (int)p);
    int64_t shown = at - t0_, r = std::max<int64_t>(shown - kTail, 0), first = INT64_MAX;
    for (const Leg& l : legs_)
        if (l.part == p && !l.pin)
            first = std::min<int64_t>(first, l.delay);
    int d = first == INT64_MAX ? 0 : (int)std::max<int64_t>(0, r - first);
    for (Leg& l : legs_) {
        if (l.part != p)
            continue;
        if (l.pin) {
            int64_t end = l.end(), s = std::max<int64_t>(l.delay, r);
            l.delay = (int)s;
            l.dur = (int)std::max<int64_t>(end - s, l.pin);
        } else {
            l.delay += d;
        }
    }
    if (p == Part::Content)
        for (Leg& l : legs_)
            if (l.part == Part::Leave && l.end() < shown + kTail) {
                if (l.dur <= 0)
                    l.delay = (int)(shown + kTail);
                else
                    l.dur = (int)(shown + kTail - l.delay);
            }
    finish();
    return d;
}

int PageMove::release_words(int64_t at)
{
    uint32_t words = 1u << (int)Part::Word | 1u << (int)Part::LeaveWord;
    if (!(held_ & words))
        return 0;
    held_ &= ~words;
    int64_t r = std::max<int64_t>(at - t0_, 0), first = INT64_MAX;
    for (const Leg& l : legs_)
        if (words >> (int)l.part & 1)
            first = std::min<int64_t>(first, l.delay);
    int d = first == INT64_MAX ? 0 : (int)std::max<int64_t>(0, r - first);
    for (Leg& l : legs_)
        if ((words | tied_) >> (int)l.part & 1)
            l.delay += d;
    word_end_ += d;
    finish();
    return d;
}

void PageMove::np_pop(int delay)
{
    for (Leg& l : legs_)
        if (l.part == Part::Content && l.delay < delay) {
            int end = (int)l.end();
            l.delay = delay;
            l.dur = std::max(0, end - delay);
        }
    finish();
}

void PageMove::np_shift(int ms)
{
    if (ms <= 0)
        return;
    for (Leg& l : legs_)
        if (l.part == Part::NpIn || l.part == Part::NpPhoto)
            l.delay += ms;
    if (end_at_ > 0)
        end_at_ += ms;
    finish();
}

}
