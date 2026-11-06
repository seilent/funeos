#include "pagemove.h"

#include <algorithm>
#include <cstring>

#include "tokens.h"

namespace fd {

namespace {

int ms(int32_t t) { return t >> kFxBits; }

bool on(const char* mode, const char* want) { return std::strcmp(mode, want) == 0; }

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
    f.content = on(tok::motion_contentZoom, "step")   ? ContentForm::Step
                : on(tok::motion_contentZoom, "rest") ? ContentForm::Rest
                                                      : ContentForm::Zoom;
    f.chrome_slide = on(tok::motion_chromeSlide, "slide");
    f.header_zoom = on(tok::motion_headerForm, "zoom");
    f.t3m_fade = on(tok::motion_t3mForm, "fade");
    f.word_morph = on(tok::motion_wordForm, "morph");
    return f;
}

const Leg* PageMove::leg(Part p, Prop q) const
{
    for (const Leg& l : legs_)
        if (l.part == p && l.prop == q)
            return &l;
    return nullptr;
}

fx PageMove::at(Part p, Prop q, int64_t t) const
{
    const Leg* l = leg(p, q);
    return l ? l->at(t - t0_) : base_[(int)p][(int)q];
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
}

void PageMove::start(MoveKind k, int64_t t0, const MoveEnds& e, const MoveForms& f)
{
    kind_ = k;
    t0_ = t0;
    live_ = true;
    reversed_ = false;
    legs_.clear();
    for (auto& row : base_)
        for (int q = 0; q < (int)Prop::Count; q++)
            row[q] = q == (int)Prop::S ? kOne : 0;
    swap_ = end_ = 0;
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
        leave_page(leave, true);
        if (f.leave_fade)
            ramp(Part::LeavePivots, Prop::A, kOne, 0, 0, leave, Curve::Linear);
        else
            step(Part::LeavePivots, Prop::A, kOne, 0, 0);
        page_in(e, f);
        if (k != MoveKind::T4m && e.morph) {
            int d = ms(tok::motion_t4mDelay), l = ms(k == MoveKind::T3 ? tok::motion_morphPush : tok::motion_morphPop);
            for (Part p : {Part::LeaveWord, Part::Word}) {
                ramp(p, Prop::S, e.morph_s0, e.morph_s1, d, l, Curve::CubicOut);
                ramp(p, Prop::X, e.morph_x0, e.morph_x1, d, l, Curve::CubicOut);
                ramp(p, Prop::Y, e.morph_y0, e.morph_y1, d, l, Curve::CubicOut);
            }
            ramp(Part::LeaveWord, Prop::A, kOne, 0, d, l, Curve::Linear);
            ramp(Part::Word, Prop::A, 0, kOne, d, l, Curve::Linear);
            if (e.morph_header_in)
                step(Part::Header, Prop::A, 0, kOne, d + l);
            if (e.morph_header_out)
                step(Part::LeaveHeader, Prop::A, kOne, 0, 0);
        }
        if (k == MoveKind::T4m && e.word) {
            int d = ms(tok::motion_t4mDelay), l = ms(tok::motion_t4m);
            if (f.word_morph) {
                ramp(Part::Word, Prop::S, e.word_s0, e.word_s1, d, l, Curve::CubicOut);
                ramp(Part::Word, Prop::X, e.word_x0, e.word_x1, d, l, Curve::CubicOut);
                ramp(Part::Word, Prop::Y, e.word_y0, e.word_y1, d, l, Curve::CubicOut);
            }
            step(Part::Word, Prop::A, kOne, 0, d + l);
        }
        break;
    }
    case MoveKind::T3m: {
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
        int ld = ms(tok::motion_t3mLabelDelay), ll = ms(tok::motion_t3mLabel);
        int bd = ms(tok::motion_t3mBaseDelay), bl = ms(tok::motion_t3mBase);
        int word_end = std::max(ld + ll, bd + bl);
        if (e.word && f.word_morph) {
            ramp(Part::Word, Prop::S, e.word_s0, e.word_s1, ld, ll, Curve::EaseOut);
            ramp(Part::Word, Prop::X, e.word_x0, e.word_x1, ld, ll, Curve::EaseOut);
            ramp(Part::Word, Prop::Y, e.word_y0, e.word_y1, bd, bl, Curve::CubicOut);
        }
        if (e.word)
            step(Part::Word, Prop::A, kOne, 0, word_end);
        step(Part::Header, Prop::A, 0, kOne, word_end);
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
        int wl = ms(tok::motion_t2Word);
        if (f.word_morph) {
            ramp(Part::Word, Prop::S, e.word_s0, e.word_s1, 0, wl, Curve::CubicOut);
            ramp(Part::Word, Prop::X, e.word_x0, e.word_x1, 0, wl, Curve::CubicOut);
            ramp(Part::Word, Prop::Y, e.word_y0, e.word_y1, ms(tok::motion_t2BaseDelay), ms(tok::motion_t2Base),
                 Curve::SmoothStep);
        }
        step(Part::Word, Prop::A, kOne, 0, wl);
        step(Part::Header, Prop::A, 0, kOne, wl);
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
            int wl = ms(tok::motion_t4hWord);
            if (f.word_morph) {
                ramp(Part::Word, Prop::S, e.word_s0, e.word_s1, 0, wl, Curve::SmoothStep);
                ramp(Part::Word, Prop::X, e.word_x0, e.word_x1, 0, wl, Curve::SmoothStep);
                ramp(Part::Word, Prop::Y, e.word_y0, e.word_y1, 0, wl, Curve::SmoothStep);
            }
            step(Part::Word, Prop::A, kOne, 0, hd + hl);
            ramp(Part::Look, Prop::A, 0, kOne, hd, hl, Curve::Linear);
            ramp(Part::Sub, Prop::A, 0, e.sub, ms(tok::motion_t4hSubDelay), ms(tok::motion_t4hSub), Curve::EaseOut);
        } else {
            ramp(Part::Sub, Prop::A, 0, e.sub, hd, hl, Curve::Linear);
        }
        break;
    }
    }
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
        if (l.dur <= 0) {
            r.from = l.at(e);
            r.to = l.from;
            r.delay = e >= l.delay ? (int)(e - l.delay) : 0;
            r.dur = 0;
        } else {
            int64_t spent = std::clamp<int64_t>(e - l.delay, 0, l.dur);
            r.from = l.at(e);
            r.to = l.from;
            r.delay = 0;
            r.dur = (int)spent;
        }
        end = std::max(end, (int)r.end());
        back.push_back(r);
    }
    legs_.swap(back);
    t0_ = now;
    swap_ = 0;
    end_ = end;
    reversed_ = true;
}

void PageMove::shift(Part p, int ms)
{
    if (ms <= 0)
        return;
    for (Leg& l : legs_)
        if (l.part == p)
            l.delay += ms;
    finish();
}

}
