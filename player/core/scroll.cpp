#include "scroll.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace fd {

namespace {

constexpr int kTick = (int)(tok::motion_flingTick >> kFxBits);
constexpr int kMaxStep = (int)(tok::motion_flingMaxStep >> kFxBits);
constexpr int kWindow = (int)(tok::motion_flingWindow >> kFxBits);
constexpr int kQ = 24;

constexpr double cln(double x)
{
    double y = (x - 1) / (x + 1), y2 = y * y, term = y, sum = 0;
    for (int i = 1; i < 80; i += 2) {
        sum += term / i;
        term *= y2;
    }
    return 2 * sum;
}

constexpr double cexp(double x)
{
    double r = x / 1024, term = 1, sum = 1;
    for (int i = 1; i < 14; i++) {
        term *= r / i;
        sum += term;
    }
    for (int i = 0; i < 10; i++)
        sum *= sum;
    return sum;
}

constexpr int kBackShort = (int)(tok::motion_overscrollBackShort >> kFxBits);
constexpr int kBackLong = (int)(tok::motion_overscrollBackLong >> kFxBits);
constexpr int kReleaseQp = (int)(tok::motion_overscrollReleaseQp >> kFxBits);
constexpr pos64 kLand = tok::motion_overscrollLand;
constexpr int kTailPx = board::kFlingTailPx;
constexpr int kTailSteps = 3;
constexpr int kTailHz = 60;
constexpr fx kTailFrom = fx_int(162);
constexpr int kLiftMs = 13;
constexpr int64_t kNoTime = INT64_MIN;
thread_local int64_t tl_glide_at = kNoTime;

struct Tables {
    int64_t keep[kMaxStep + 1];
    int64_t travel[kMaxStep + 1];
    int64_t back[kMaxStep + 1];
};

constexpr Tables make(fx retention, int back_ms)
{
    Tables t{};
    double ln_r = cln((double)retention / kOne), k = 1000.0 / kTick * -ln_r;
    for (int dt = 0; dt <= kMaxStep; dt++) {
        double f = cexp(ln_r * dt / kTick);
        t.keep[dt] = (int64_t)(f * (1 << kQ) + 0.5);
        t.travel[dt] = (int64_t)((1 - f) / k * (1 << kQ) + 0.5);
        t.back[dt] = back_ms > 0 ? (int64_t)(cexp(-(double)dt / back_ms) * (1 << kQ) + 0.5) : 0;
    }
    return t;
}

constexpr Tables kTab[] = {
    make(tok::motion_listFlingRetention, 0),
    make(tok::motion_qpFlingRetention, (int)(tok::motion_overscrollBackQp >> kFxBits)),
    make(tok::motion_flingRetention, 0),
    make(tok::motion_listFlingRetention, (int)(tok::motion_overscrollBackList >> kFxBits)),
};

const Tables& tab(ScrollKind k) { return kTab[(int)k]; }

constexpr double kListDecay = 1000.0 / kTick * -cln((double)tok::motion_listFlingRetention / kOne);
constexpr double kCoastDecay = 1000.0 / kTick * -cln((double)tok::motion_listFlingHardRetention / kOne);
constexpr double kRise = 3600 * -cln(1 - (double)tok::motion_listFlingOnsetStep / kOne);
constexpr int kEaseMs = (int)((kListDecay - kCoastDecay) / kRise * 1000);
static_assert(kCoastDecay > 0 && kCoastDecay < kListDecay && kRise > 0 && kEaseMs >= 1 && kEaseMs <= 255);

struct Ms {
    int64_t keep, travel;
};

constexpr Ms one_ms(double k)
{
    double f = cexp(-k / 1000);
    return {(int64_t)(f * (1 << kQ) + 0.5), (int64_t)((1 - f) / k * (1 << kQ) + 0.5)};
}

struct Ease {
    Ms row[kEaseMs + 1];
};

constexpr Ease make_ease()
{
    Ease e{};
    for (int i = 0; i <= kEaseMs; i++)
        e.row[i] = one_ms(kListDecay - kRise * i / 1000);
    return e;
}

constexpr Ms kCoast = one_ms(kCoastDecay);
constexpr Ease kEase = make_ease();

int64_t abs64(int64_t v) { return v < 0 ? -v : v; }

int64_t decay(const int64_t* keep, int64_t v, int64_t dt)
{
    for (; dt > 0 && v; dt -= kMaxStep)
        v = (v * keep[std::min<int64_t>(dt, kMaxStep)]) >> kQ;
    return v;
}

bool list_fling(ScrollKind k) { return k == ScrollKind::List || k == ScrollKind::Rail; }

int64_t stop_of(ScrollKind k)
{
    return std_u(list_fling(k)                ? tok::motion_listFlingStop
                 : k == ScrollKind::Quickplay ? tok::motion_qpFlingStop
                                              : tok::flingStop);
}

int glide(const Tables& t, int64_t& v, int& coast, int& ease, int64_t span, pos64& d)
{
    if (coast > 0 || ease > 0) {
        const Ms& m = coast > 0 ? kCoast : kEase.row[ease];
        if (coast > 0)
            coast--;
        else
            ease--;
        int64_t s = abs64(v), sign = v < 0 ? -1 : 1;
        d = sign * ((s * m.travel) >> kQ);
        v = sign * ((s * m.keep) >> kQ);
        return 1;
    }
    int dt = (int)std::min<int64_t>(span, kMaxStep);
    d = (v * t.travel[dt]) >> kQ;
    v = (v * t.keep[dt]) >> kQ;
    return dt;
}

pos64 tail_step() { return ((pos64)kTailPx << (2 * kFxBits)) / ppu(); }

bool tails(ScrollKind k, int64_t v) { return kTailPx > 0 && k == ScrollKind::List && abs64(v) < std_u(kTailFrom); }

pos64 lead_of(int64_t v, fx ms, fx cap) { return std::min<pos64>(abs64(v) * ms / (1000 * (int64_t)kOne), std_u(cap)); }

int back_ms(pos64 depth)
{
    pos64 from = std_u(tok::motion_overscrollBackDepth), full = std_u(tok::motion_overscrollCapList);
    return kBackShort +
           (int)((kBackLong - kBackShort) * std::clamp<pos64>(abs64(depth) - from, 0, full - from) / (full - from));
}

}

void Velocity::add(int64_t ms, fx y)
{
    int keep = 0;
    int old = -1;
    for (int i = 0; i < n_; i++)
        if (s_[i].ms < ms - 2 * kWindow)
            old = i;
    for (int i = std::max(old, 0); i < n_; i++)
        s_[keep++] = s_[i];
    n_ = keep;
    if (n_ == kCap) {
        for (int i = 1; i < n_; i++)
            s_[i - 1] = s_[i];
        n_--;
    }
    s_[n_++] = {ms, y};
}

int Velocity::moved() const
{
    int e = n_ - 1;
    while (e > 0 && s_[e].y == s_[e - 1].y)
        e--;
    return e;
}

int64_t Velocity::per_s() const
{
    int e = moved();
    if (e < 1 || s_[n_ - 1].ms - s_[e].ms > 2 * kWindow)
        return 0;
    const S& r = s_[e];
    int64_t at = r.ms - kWindow;
    int64_t at_ms = s_[0].ms;
    int64_t at_y = s_[0].y;
    if (at_ms < at) {
        for (int i = 0; i < e; i++) {
            const S& a = s_[i];
            const S& b = s_[i + 1];
            if (a.ms <= at && b.ms >= at) {
                at_y = b.ms > a.ms ? a.y + ((int64_t)b.y - a.y) * (at - a.ms) / (b.ms - a.ms) : a.y;
                at_ms = at;
                break;
            }
        }
    }
    int64_t dt = r.ms - at_ms;
    if (dt <= 0)
        return 0;
    return ((int64_t)r.y - at_y) * 1000 / dt;
}

void Follow::push(S s)
{
    if (n_ == (int)std::size(s_)) {
        std::copy(s_ + 1, s_ + n_, s_);
        n_--;
    }
    s_[n_++] = s;
}

void Follow::add(int64_t ms, fx v)
{
    S& l = s_[n_ - 1];
    if (ms <= l.ms) {
        l.v = v;
        return;
    }
    if (ms - l.ms > kPeriod)
        push({ms - kPeriod, l.v});
    push({ms, v});
}

fx Follow::at(int64_t now) const
{
    int64_t t = now - kPeriod;
    for (int i = n_ - 1; i > 0; i--) {
        const S &a = s_[i - 1], &b = s_[i];
        if (t >= b.ms)
            return b.v;
        if (t > a.ms)
            return a.v + (fx)(((int64_t)b.v - a.v) * (t - a.ms) / (b.ms - a.ms));
    }
    return s_[0].v;
}

int64_t fling_velocity(int64_t v)
{
    if (abs64(v) < std_u(tok::flingMin))
        return 0;
    v = std::clamp<int64_t>(v, -(int64_t)std_u(tok::flingCap), std_u(tok::flingCap));
    return -v;
}

bool Scroll::ends() const { return kind_ != ScrollKind::Grid && base_ > 0 && !reach_ && !dropping_; }

void Scroll::set_limit(pos64 limit)
{
    base_ = std::max<pos64>(0, limit);
    limit_ = std::max(base_, reach_);
    if (owes_)
        to_ = std::min(to_, limit_);
    pos64 room = room_past();
    pos_ = std::clamp<pos64>(pos_, -room, limit_ + room);
    if (!back_ || (kind_ == ScrollKind::List && pos_ - end() == rem_))
        return;
    if (pos_ >= 0 && pos_ <= limit_)
        back_ = false;
    else if (kind_ == ScrollKind::List)
        start_back(pos_ < 0 ? pos_ : pos_ - limit_, kNoTime, 0);
}

void Scroll::recede(pos64 limit, int64_t now)
{
    fling_ = anim_ = from_move_ = false;
    v_ = 0;
    coast_ms_ = ease_ms_ = 0;
    base_ = std::max<pos64>(0, limit);
    limit_ = std::max(base_, reach_);
    bool past = outside() != 0;
    if (past && !back_) {
        start_back(outside(), now * kOne, 0);
        last_ = now;
    }
    back_ = past;
}

void Scroll::recede(pos64 limit, int64_t now, int ms, Curve c)
{
    stop();
    settle();
    reach_ = limit_;
    base_ = std::max<pos64>(0, limit);
    limit_ = std::max(base_, reach_);
    drop(now, ms, c);
}

pos64 Scroll::room_past() const
{
    pos64 cap = std_u(tok::motion_overscrollCap), deep = std_u(tok::motion_overscrollCapList);
    if (anim_)
        return outside_ ? std::max(deep, abs64(outside())) : 0;
    if (back_)
        return std::max(!ends() ? 0 : kind_ == ScrollKind::List ? deep : cap, abs64(outside()));
    return held_ || line_ ? drag_room() : 0;
}

pos64 Scroll::drag_room() const
{
    return ends() ? std::max<pos64>(std_u(tok::motion_overscrollCap), room_) : reach_ ? 0 : room_;
}

void Scroll::start_back(pos64 depth, int64_t at, int64_t in)
{
    back_ = true;
    sink_ = rem_ = depth;
    back_at_ = at;
    sink_in_ = in;
}

void Scroll::lift(int64_t now, pos64 by, int ms, Curve c, bool home)
{
    pos64 at = pos_;
    dropping_ = false;
    home_ = home;
    reach_ = target() + by;
    set_limit(base_);
    pos_ = at;
    animate(now, reach_, ms, c);
}

void Scroll::drop(int64_t now, int ms, Curve c)
{
    if (!reach_)
        return;
    if (std::max(pos_, target()) <= rests()) {
        home_ = false;
        reach_ = 0;
        set_limit(base_);
        return;
    }
    dropping_ = true;
    drop_end_ = target() >= rests();
    animate(now, std::min(target(), rests()), ms, c);
    if (!anim_)
        settle();
}

void Scroll::unlift()
{
    home_ = false;
    reach_ = 0;
    limit_ = base_;
}

bool Scroll::settle()
{
    if (!dropping_)
        return false;
    pos64 was = pos_;
    dropping_ = home_ = false;
    reach_ = 0;
    set_limit(base_);
    return pos_ != was;
}

bool Scroll::write(pos64 p)
{
    pos64 c = std::clamp<pos64>(p, 0, limit_);
    pos_ = c;
    return c == p;
}

void Scroll::set(pos64 p)
{
    bool caught = held_ && reach_;
    stop();
    settle();
    held_ = caught;
    write(p);
}

void Scroll::fit(pos64 limit, pos64 lo, pos64 hi)
{
    pos64 at = target();
    if (at != fit_at_)
        rest_ = at;
    set_limit(limit);
    set(std::min(std::max(rest_, lo), hi));
    fit_at_ = pos_;
}

bool Scroll::shift(pos64 by)
{
    if (!anim_ && !fling_ && !owes_)
        return false;
    pos_ += by;
    from_ += by;
    to_ += by;
    glide_to_ += by;
    if (reach_)
        reach_ += by;
    return true;
}

void Scroll::carry(pos64 by, pos64 aim, pos64 reach)
{
    pos_ += by;
    start_pos_ += by;
    from_pos_ += by;
    to_ += aim;
    from_ = anim_ && anim_c_ < kOne ? (pos_ * kOne - to_ * anim_c_) / (kOne - anim_c_) : from_ + by;
    glide_to_ += by;
    if (reach_)
        reach_ += anim_ ? reach : by;
    if (fit_at_ >= 0) {
        fit_at_ += by;
        rest_ += by;
    }
}

void Scroll::stop()
{
    if (back_)
        pos_ = end();
    else if (line_)
        pos_ = pos_in();
    halt();
}

void Scroll::halt()
{
    back_ = held_ = past_ = short_ = false;
    fling_ = from_move_ = false;
    anim_ = wait_ = parked_ = owes_ = false;
    v_ = 0;
    coast_ms_ = ease_ms_ = 0;
    tail_left_ = 0;
    owed_ = 0;
    pull_ = late_ = -1;
    unmap();
    drop_line();
}

bool Scroll::grab(int64_t at)
{
    if (dropping_ && anim_) {
        stop();
        dropping_ = false;
        held_ = true;
        return false;
    }
    if (let_out() && !back_)
        start_back(outside(), kNoTime, 0);
    if (back_ && kind_ == ScrollKind::List) {
        if (let_)
            let_go();
        drop_line();
        if (abs64(rem_) > std_u(tok::motion_overscrollCapList)) {
            halt();
            room_ = abs64(outside());
            held_ = true;
            return false;
        }
        return abs64(rem_) > std_u(tok::motion_overscrollCap) ||
               (back_at_ != kNoTime && at * kOne < back_at_ + sink_in_);
    }
    const int64_t* keep = tab(kind_).keep;
    int64_t v = abs64(v_), min = kind_ == ScrollKind::Quickplay ? stop_of(kind_) : std_u(tok::flingMin);
    bool fast = fling_ && (at < last_ ? v >= decay(keep, min, last_ - at) : decay(keep, v, at - last_) >= min);
    if (anim_ && !wait_)
        pos_ = to_;
    stop();
    settle();
    return fast;
}

bool Scroll::land()
{
    drop_line();
    if (!anim_ && !back_ && !owes_)
        return false;
    pos64 was = pos_;
    if (anim_ || owes_)
        pos_ = to_;
    anim_ = owes_ = false;
    if (back_)
        pos_ = end();
    back_ = false;
    settle();
    return pos_ != was;
}

void Scroll::park()
{
    if (parked_)
        return;
    bool owes = anim_ && !reach_;
    if (owes || (back_ && kind_ == ScrollKind::List))
        halt();
    else
        land();
    parked_ = true;
    owes_ = owes;
}

void Scroll::unpark(bool shown, int64_t now)
{
    bool owes = std::exchange(owes_, false);
    if (!std::exchange(parked_, false) || anim_ || back_ || held_)
        return;
    if (owes && shown) {
        animate(now, to_, anim_ms_, curve_);
        wait_ = anim_;
    } else if (shown && outside()) {
        start_back(outside(), kNoTime, 0);
    } else {
        write(owes ? to_ : pos_);
    }
}

pos64 Scroll::outside() const { return pos_ < 0 ? pos_ : pos_ > limit_ ? pos_ - limit_ : 0; }

void Scroll::begin(fx finger, int64_t at)
{
    bool lead = back_ && edge_ == ScrollEdge::Lead;
    if (!lead) {
        halt();
        settle();
    }
    drop_line();
    fit_at_ = -1;
    start_pos_ = pos_;
    start_finger_ = finger;
    finger_.start(at, finger);
    held_ = true;
    past_ = lead;
    pull_ = lead ? abs64(rem_) : -1;
    room_ = abs64(outside());
}

void Scroll::drag(fx finger, int64_t at, int64_t v_finger)
{
    held_ = true;
    finger_v_ = v_finger;
    if constexpr (Follow::kPeriod > 0) {
        finger_.add(at, finger);
        line_ = true;
    } else {
        follow(finger);
    }
}

void Scroll::begin_map(fx finger, int64_t at, pos64 room, pos64 track, pos64 floor)
{
    begin(finger, at);
    from_pos_ = start_pos_ = pos_;
    from_finger_ = at_finger_ = finger;
    floor_ = floor;
    room_map_ = room;
    track_ = std::max<pos64>(track, 1);
}

void Scroll::remap(pos64 room, pos64 track)
{
    start_pos_ = aside_ ? from_pos_ : pos_;
    start_finger_ = aside_ ? from_finger_ : at_finger_;
    room_map_ = room;
    track_ = std::max<pos64>(track, 1);
}

pos64 Scroll::aim() const { return line_ ? std::clamp<pos64>(place(finger_.newest()), 0, limit_) : pos_in(); }

void Scroll::follow(fx finger)
{
    at_finger_ = finger;
    if (mapped()) {
        pos_ = std::max(std::min({place(finger), hi_, limit_}), std::max(lo_, floor_));
        short_ = false;
        return;
    }
    pos64 room = drag_room();
    pos64 want = place(finger), p = std::clamp(want, lo_, hi_);
    short_ = p != want;
    start_pos_ += p - want;
    if (edge_ == ScrollEdge::Follow || !room) {
        pos_ = std::clamp<pos64>(p, -room, limit_ + room);
        if (!let_)
            room_ = abs64(outside());
        return;
    }
    if (p >= 0 && p <= limit_) {
        pos_ = p;
        back_ = past_ = false;
        pull_ = -1;
        return;
    }
    if (past_) {
        if (pull_ >= 0)
            pull_ = p < 0 ? -p : p - limit_;
        return;
    }
    past_ = true;
    pos64 lead = lead_of(finger_v_, tok::motion_overscrollLead, tok::motion_overscrollCap);
    pos_ = p < 0 ? -lead : limit_ + lead;
    if (lead > 0)
        start_back(p < 0 ? -lead : lead, kNoTime, 0);
}

void Scroll::end_drag()
{
    if (!held_ && !let_out())
        return;
    drop_line();
    unmap();
    let_go();
    unlift();
    if (!back_ && outside()) {
        start_back(outside(), kNoTime, 0);
        last_ = kNoTime;
    }
}

void Scroll::let_go()
{
    if (back_ && pull_ >= 0 && pull_ <= abs64(rem_))
        start_back(rem_, kNoTime, 0);
    held_ = past_ = false;
    pull_ = -1;
}

void Scroll::release(int64_t now, int64_t v_finger) { release(now, v_finger, now); }

void Scroll::release(int64_t now, int64_t v_finger, int64_t clock)
{
    if (mapped()) {
        pos64 to = map_aim();
        held_ = false;
        finger_v_ = 0;
        let_ = line_;
        if (line_)
            return;
        lift_off(now, 0);
        late_ = to == pos_ ? -1 : to;
        return;
    }
    pos64 owed = 0;
    if (line_) {
        fx to = finger_.newest();
        pos64 p = place(to);
        if (reach_ && pos_ > 0 && p >= 0 && p <= limit_) {
            unlift();
            room_ = std::max(abs64(outside()), p - base_);
        }
        int64_t v = fling_velocity(v_finger);
        if (!reach_ && (kind_ == ScrollKind::Quickplay || p < 0 || p > limit_ || abs64(v) < stop_of(kind_) ||
                        tails(kind_, v))) {
            held_ = false;
            let_ = true;
            finger_v_ = v_finger;
            return;
        }
        fx at = finger_.at(clock + kLiftMs);
        pos64 near = place(at);
        if (!reach_ && near >= 0 && near <= limit_ && (p < near) == (v < 0)) {
            follow(at);
            owed = place(to) - pos_;
        } else {
            follow(to);
        }
        drop_line();
    }
    lift_off(now, v_finger, owed);
}

void Scroll::lift_off(int64_t now, int64_t v_finger, pos64 owed)
{
    if (past_) {
        let_go();
        fit_at_ = -1;
        return;
    }
    stop();
    unlift();
    fit_at_ = -1;
    if (pos64 out = outside()) {
        if (kind_ == ScrollKind::Quickplay)
            animate(now, end(), kReleaseQp, Curve::Sine);
        else
            start_back(out, now * kOne, 0);
        last_ = now;
        return;
    }
    if (kind_ == ScrollKind::Quickplay)
        v_finger = (v_finger * tok::motion_qpFlingScale) >> kFxBits;
    int64_t v = fling_velocity(v_finger);
    if (abs64(v) < stop_of(kind_))
        return;
    v_ = v;
    last_ = now;
    fling_ = true;
    owed_ = owed;
    owed_wait_ = true;
    tl_glide_at = now;
    if (list_fling(kind_)) {
        int n = 0;
        for (int64_t s = abs64(v_), knee = std_u(tok::motion_listFlingKnee); s > knee; n++)
            s = (s * kCoast.keep) >> kQ;
        coast_ms_ = std::max(0, n - kEaseMs);
        ease_ms_ = std::min(n, kEaseMs);
    }
    tail_steps_ = kTailSteps;
    if (tails(kind_, v_)) {
        tail_steps_ = 0;
        for (int64_t s = abs64(v_); s >= stop_of(kind_) && tail_steps_ < kTailSteps; tail_steps_++)
            s = decay(tab(kind_).keep, s, (1000 + kTailHz / 2) / kTailHz);
    }
    glide_to_ = glide_end();
}

pos64 Scroll::glide_end() const
{
    const Tables& t = tab(kind_);
    int64_t v = v_, stop = stop_of(kind_);
    int coast = coast_ms_, ease = ease_ms_;
    pos64 p = pos_ + owed_, d;
    while (abs64(v) >= stop) {
        if (tails(kind_, v))
            return p + (v < 0 ? -tail_steps_ : tail_steps_) * tail_step();
        glide(t, v, coast, ease, kMaxStep, d);
        p += d;
    }
    return p;
}

void Scroll::release(int64_t now, const Velocity& v)
{
    int64_t at = v.moved_at();
    bool moved = !v.stilled() && at <= now && v.last_at() - at <= kWindow;
    release(now, v.per_s(), moved ? at : now);
    if (!fling_ || !moved)
        return;
    last_ = at;
    from_move_ = true;
}

void Scroll::animate(int64_t now, pos64 to, int ms, Curve c)
{
    if (held_)
        unlift();
    halt();
    fit_at_ = -1;
    to = std::clamp<pos64>(to, 0, limit_);
    if (dropping_ && to != rests())
        home_ = false;
    if (to == pos_ || ms <= 0) {
        pos_ = to;
        return;
    }
    outside_ = outside() != 0;
    from_ = pos_;
    to_ = to;
    anim_start_ = now;
    anim_ms_ = ms;
    anim_c_ = 0;
    curve_ = c;
    anim_ = true;
    anims_++;
}

bool Scroll::hold(int64_t now)
{
    if (!anim_ || anim_c_)
        return false;
    anim_start_ = now;
    wait_ = true;
    return true;
}

bool Scroll::cross(int64_t now, int64_t v, pos64 p, int64_t since)
{
    pos64 depth = lead_of(v, tok::motion_overscrollLeadList, tok::motion_overscrollCapList);
    start_back(p < 0 ? -depth : depth, now * kOne - since, 2 * depth * 1000 * kOne / abs64(v));
    return step_back(now);
}

bool Scroll::step_back(int64_t now)
{
    int64_t at = now * kOne;
    if (back_at_ == kNoTime)
        back_at_ = at;
    int64_t r = std::max<int64_t>(0, at - back_at_), ms = back_ms(sink_);
    pos64 e = end(), d = 0;
    bool in = r < sink_in_;
    if (in)
        d = (sink_ * curve(Curve::EaseOut, (fx)(r * kOne / sink_in_))) >> kFxBits;
    else if (r - sink_in_ < ms * kOne)
        d = sink_ - ((sink_ * curve(Curve::CubicOut, (fx)((r - sink_in_) / ms))) >> kFxBits);
    if (pull_ >= 0)
        d = std::clamp<pos64>(d, -pull_, pull_);
    if (!in && abs64(d) < kLand)
        d = 0;
    rem_ = d;
    pos_ = e + d;
    back_ = in || d;
    return true;
}

bool Scroll::step_tail(int64_t now, int64_t span, bool pay)
{
    pos64 one = v_ < 0 ? -tail_step() : tail_step();
    bool first = !tail_left_;
    if (first) {
        tail_left_ = tail_steps_;
        tail_mark_ = (now - span) * kTailHz;
        v_ = one * kTailHz;
    }
    tl_glide_at = now;
    int n = (int)std::min<int64_t>((now * kTailHz - tail_mark_ + 500) / 1000, tail_left_);
    if (first)
        tail_mark_ = now * kTailHz;
    if (n <= 0)
        return true;
    if (!first)
        tail_mark_ += (int64_t)n * 1000;
    int64_t was = v_;
    pos64 want = pos_ + n * one + (pay || n == tail_left_ ? std::exchange(owed_, 0) : 0);
    pos64 p = std::clamp(want, lo_, hi_);
    short_ = p != want;
    glide_to_ += p - want;
    if ((p < 0 || p > limit_) && ends()) {
        halt();
        tl_glide_at = kNoTime;
        return cross(now, was, p, (p < 0 ? p : p - limit_) * 1000 / kTailHz * kOne / one);
    }
    tail_left_ -= n;
    if (!write(p) || !tail_left_) {
        stop();
        tl_glide_at = kNoTime;
    }
    return true;
}

void Scroll::later(int64_t ms)
{
    anim_start_ += ms;
    if (last_ != kNoTime)
        last_ += ms;
    if (back_at_ != kNoTime)
        back_at_ += ms * kOne;
    if (tail_left_)
        tail_mark_ += ms * kTailHz;
}

bool Scroll::step(int64_t now)
{
    if (line_) {
        follow(finger_.at(now));
        if (now >= finger_.end()) {
            line_ = false;
            if (std::exchange(let_, false))
                lift_off(finger_.end(), finger_v_);
        }
        if (!fling_ && !anim_ && !back_)
            return true;
    }
    if (anim_) {
        int64_t e = now - anim_start_;
        if (e >= anim_ms_) {
            pos_ = to_;
            anim_ = false;
            settle();
        } else if (e > 0) {
            fx t = (fx)(e * kOne / anim_ms_);
            anim_c_ = curve(curve_, t);
            pos_ = from_ + (((to_ - from_) * anim_c_) >> kFxBits);
            wait_ = false;
        }
        return true;
    }
    if (back_ && kind_ == ScrollKind::List)
        return step_back(now);
    const Tables& t = tab(kind_);
    if (back_) {
        int64_t dt = last_ == kNoTime ? 0 : std::max<int64_t>(0, now - last_);
        last_ = std::max(last_, now);
        pos64 e = end(), d = pos_ - e;
        for (; dt > 0 && abs64(d) >= kLand; dt -= kMaxStep)
            d = (d * t.back[std::min<int64_t>(dt, kMaxStep)]) >> kQ;
        pos_ = abs64(d) < kLand ? e : e + d;
        back_ = pos_ != e;
        return true;
    }
    if (!fling_)
        return settle();
    int64_t span = std::clamp<int64_t>(now - last_, 0, from_move_ ? kWindow + kMaxStep : kMaxStep);
    last_ = std::max(last_, now);
    from_move_ = short_ = false;
    bool pay = span > 0 && !std::exchange(owed_wait_, false);
    while (span > 0) {
        if (tails(kind_, v_))
            return step_tail(now, span, pay);
        int64_t was = v_;
        pos64 d;
        int dt = glide(t, v_, coast_ms_, ease_ms_, span, d);
        span -= dt;
        pos64 want = pos_ + d + (pay || abs64(v_) < stop_of(kind_) ? std::exchange(owed_, 0) : 0);
        pos64 p = std::clamp(want, lo_, hi_);
        short_ = short_ || p != want;
        glide_to_ += p - want;
        if ((p < 0 || p > limit_) && ends()) {
            halt();
            tl_glide_at = kNoTime;
            if (kind_ == ScrollKind::List)
                return cross(now, was, p, span * kOne + dt * (int64_t)kOne * (p < 0 ? p : p - limit_) / d);
            pos64 lead = lead_of(was, tok::motion_overscrollLead, tok::motion_overscrollCap);
            pos_ = p < 0 ? -lead : limit_ + lead;
            back_ = lead > 0;
            return true;
        }
        bool inside = write(p);
        if (!inside || abs64(v_) < stop_of(kind_)) {
            stop();
            tl_glide_at = kNoTime;
            return true;
        }
    }
    tl_glide_at = now;
    return true;
}

bool glide_running(int64_t now) { return tl_glide_at != kNoTime && now - tl_glide_at <= kWindow + kMaxStep; }

}
