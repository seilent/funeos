#include "saver.h"

#include <algorithm>
#include <utility>

#include "nowplaying.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

constexpr int64_t kR = 46341;
constexpr int64_t kRoot2 = 92682;
constexpr int64_t kNever = INT64_MAX / 4;

int to64(fx u) { return (to_px(u) + 512) >> 10; }
constexpr int ms(fx t) { return t >> kFxBits; }
int rnd(int64_t v) { return (int)((v + 32768) >> 16); }

using S = Saver::Src;
constexpr Weight kSemi = Weight::SemiLight, kReg = Weight::Regular, kBold = Weight::Bold;

#define FD_LANE(sc, id, ang, s1, s2, w1, w2, size, rep, look)                                                       \
    Saver::Spec                                                                                                      \
    {                                                                                                                \
        Saver::sc, ang, S::s1, S::s2, w1, w2, size, tok::motion_saver##id##Speed, tok::motion_saver##id##In,        \
            tok::saver##id##Across, rep, Saver::Look::look                                                           \
    }

#define FD_LANX(sc, id, ang, s1, s2, w1, w2, size, rep, look, ...)                                                  \
    Saver::Spec                                                                                                      \
    {                                                                                                                \
        Saver::sc, ang, S::s1, S::s2, w1, w2, size, tok::motion_saver##id##Speed, tok::motion_saver##id##In,        \
            tok::saver##id##Across, rep, Saver::Look::look, __VA_ARGS__                                              \
    }

fx length(int scene)
{
    switch (scene) {
    case Saver::A:
        return tok::motion_saverALength;
    case Saver::B:
        return tok::motion_saverBLength;
    case Saver::D:
        return tok::motion_saverDLength;
    case Saver::E:
        return tok::motion_saverELength;
    case Saver::F:
        return tok::motion_saverFLength;
    case Saver::H:
        return tok::motion_saverHLength;
    case Saver::S1:
        return tok::motion_saverSLength;
    case Saver::K:
        return tok::motion_saverKLength;
    case Saver::P:
        return tok::motion_saverPLength;
    case Saver::R:
        return tok::motion_saverRLength;
    case Saver::J:
        return tok::motion_saverJLength;
    case Saver::L:
        return tok::motion_saverLLength;
    case Saver::M:
        return tok::motion_saverMLength;
    case Saver::N:
        return tok::motion_saverNLength;
    case Saver::Q:
        return tok::motion_saverQLength;
    default:
        return 0;
    }
}

bool turned(int angle) { return angle == 45 || angle == -45; }

void dir_of(int angle, int64_t& dx, int64_t& dy)
{
    dx = angle == 90 ? 0 : angle ? kR : kOne;
    dy = angle == 90 ? -kOne : angle > 0 ? kR : angle < 0 ? -kR : 0;
}

int64_t step_len(int angle) { return turned(angle) ? kRoot2 : kOne; }

std::string first_char(const std::string& s)
{
    if (s.empty())
        return s;
    unsigned char c = (unsigned char)s[0];
    size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    return s.substr(0, std::min(n, s.size()));
}

int64_t uniform(std::mt19937& rng, fx lo, fx hi)
{
    return std::uniform_int_distribution<int64_t>(ms(lo), ms(hi))(rng);
}

}

const Saver::Spec Saver::kNoSpec{};
const std::string Saver::kNoText;

const std::vector<Saver::Spec>& Saver::specs()
{
    static const std::vector<Spec> s = {
        FD_LANX(A, A1, -45, Artist, None, kSemi, kSemi, tok::saverGiant, false, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverA1Shift, tok::motion_saverA1Entry),
        FD_LANE(A, A2, -45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANX(A, A3, -45, Time, Album, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, tok::motion_saverA3Stop),
        FD_LANE(A, A4, -45, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(A, A5, -45, Art, None, kSemi, kSemi, tok::saverTileA5, false, Plain),
        FD_LANE(A, A6, 45, Time, None, kBold, kBold, tok::saverDigits, false, Plain),
        FD_LANE(B, B1, 45, Title, None, kSemi, kSemi, tok::saverB1Size, false, Plain),
        FD_LANE(B, B2, 45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANE(B, B3, 45, Title, Time, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANX(B, B4, 45, Album, Time, kReg, kSemi, tok::saverLargeCjk, true, Plain, 0, 0, 0, 0, 0,
                tok::saverB4Period),
        FD_LANE(B, B5, 45, Art, None, kSemi, kSemi, tok::saverTileB5, false, Plain),
        FD_LANE(B, B6, -45, Time, None, kSemi, kSemi, tok::saverDigits, false, Plain),
        FD_LANE(B, B7, -45, Art, None, kSemi, kSemi, tok::saverTileB7, false, Plain),
        FD_LANX(D, D1, 45, Time, Album, kSemi, kBold, tok::saverGiantDigits, false, Plain, 0, 0, 0, 0,
                tok::saverD1Join),
        FD_LANE(D, D2, 45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANE(D, D3, 45, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(D, D4, 45, Artist, None, kSemi, kSemi, tok::saverGiant, false, Plain),
        FD_LANE(D, D5, 45, Art, None, kSemi, kSemi, tok::saverTileD5, false, Plain),
        FD_LANE(D, D6, -45, Art, None, kSemi, kSemi, tok::saverTileD6, false, Plain),
        FD_LANX(E, E1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverE1Shift, tok::motion_saverE1Entry),
        FD_LANX(E, E2, 0, Album, Title, kReg, kBold, tok::saverRowE, true, Plain, 0, 0, 0, 0, 0, tok::saverE2Period,
                0, 0, 0, 0, 0, false, false, true),
        FD_LANE(E, E3, 0, Artist, None, kSemi, kSemi, tok::saverSmallE, false, Plain),
        {E, 0, S::Title, S::Time, weight_of(tok::type_saverFourth_style), kBold, tok::type_saverFourth_size,
         tok::motion_saverE4Speed, tok::motion_saverE4In, tok::saverFourthBaseline, true, Look::Plain, 0, 0, 0, 0, 0,
         tok::saverE4Period},
        {E, 0, S::Art, S::None, kSemi, kSemi, tok::saverTileE5, tok::motion_saverE5Speed, tok::motion_saverE5In,
         tok::saverE5Across, false, Look::Plain, tok::motion_saverE5On, tok::motion_saverE5Off, tok::saverTileE5Tall},
        FD_LANX(F, F1, 45, Artist, None, kSemi, kSemi, tok::saverLarge, true, Slide, 0, 0, 0, 0, 0, 0, tok::saverF1Gap,
                tok::saverF1Shift, tok::motion_saverF1Entry, tok::motion_saverFFade, tok::saverF1Trail, false, true),
        FD_LANX(F, F2, 45, Album, None, kBold, kBold, tok::saverF2Size, true, Slide, 0, 0, 0, 0, 0, 0, tok::saverF2Gap,
                tok::saverF2Shift, tok::motion_saverF2Entry, tok::motion_saverFFade, tok::saverF2Trail, false, true),
        FD_LANE(F, F3, 45, First, None, kBold, kBold, tok::saverGiantCjk, false, Plain),
        FD_LANE(F, F4, -45, Art, None, kSemi, kSemi, tok::saverTileF4, false, Plain),
        FD_LANE(F, F5, 45, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(H, H1, 0, Art, None, kSemi, kSemi, tok::saverTileH1, false, FadeIn),
        FD_LANX(H, H2, 0, First, None, kSemi, kSemi, tok::saverGiant, false, Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                true),
        FD_LANE(H, H3, 0, Album, Title, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANX(H, H4, 0, Title, None, kSemi, kSemi, tok::saverGiant, true, Plain, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                true),
        FD_LANE(H, H5, 0, Artist, None, kBold, kBold, tok::saverLargeBlack, false, Plain),
        FD_LANE(H, H6, 0, Album, Title, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(H, H7, 0, Art, None, kSemi, kSemi, tok::saverTileH7, false, Plain),
        FD_LANX(H, H8, 0, Time, Title, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, tok::motion_saverH8Stop),
        FD_LANE(S1, S1, 90, Title, None, kBold, kBold, tok::saverS1Size, false, Plain),
        FD_LANE(S1, S2, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(S1, S3, 0, Art, None, kSemi, kSemi, tok::saverTileS3, false, Plain),
        FD_LANX(S1, S4, 0, Title, Album, kSemi, kBold, tok::saverS4Size, true, Plain, 0, 0, 0, 0, 0,
                tok::saverS4Period),
        FD_LANX(S1, S5, 0, Title, Time, kBold, kBold, tok::saverS5Size, true, Plain, 0, 0, 0, tok::motion_saverS5Stop),
        FD_LANE(S1, S6, 0, Art, None, kSemi, kSemi, tok::saverTileS6, false, Plain),
        FD_LANE(S1, S7, 0, Artist, None, kReg, kReg, tok::saverRowE, false, Plain),
        FD_LANX(K, K1, 0, Album, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverK1Shift, tok::motion_saverK1Entry, 0, 0, true),
        FD_LANE(K, K2, 0, Artist, Album, kSemi, kBold, tok::saverRowE, true, Plain),
        FD_LANE(K, K3, 0, Art, None, kSemi, kSemi, tok::saverTileK3, false, Plain),
        FD_LANX(K, K4, 0, Title, Time, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, tok::motion_saverK4Stop),
        FD_LANE(K, K5, 0, Album, None, kSemi, kSemi, tok::saverLarge, true, Plain),
        FD_LANE(K, K6, 0, Art, None, kSemi, kSemi, tok::saverTileK6, false, Plain),
        FD_LANX(P, P1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverP1Shift, tok::motion_saverP1Entry, 0, 0, true),
        FD_LANX(P, P2, 0, Album, None, kSemi, kSemi, tok::saverSmall, true, Plain, 0, 0, 0, tok::motion_saverP2Stop),
        FD_LANE(P, P3, 0, Title, None, kSemi, kSemi, tok::saverLargeCjk, true, Plain),
        FD_LANE(P, P4, 0, Art, None, kSemi, kSemi, tok::saverTileP4, false, Plain),
        FD_LANE(P, P5, 0, Artist, None, kBold, kBold, tok::saverS5Size, false, Plain),
        FD_LANX(R, R1, 0, Album, None, kSemi, kSemi, tok::saverR1Size, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverR1Shift, tok::motion_saverR1Entry),
        FD_LANX(R, R2, 0, Title, Time, kSemi, kSemi, tok::saverLargeCjk, true, Plain, 0, 0, 0, tok::motion_saverR2Stop),
        FD_LANE(R, R3, 0, Artist, None, kSemi, kSemi, tok::saverR3Size, true, Plain),
        FD_LANE(R, R4, 0, Art, None, kSemi, kSemi, tok::saverTileR4, false, Plain),
        FD_LANX(J, J1, -45, Title, None, kSemi, kSemi, tok::saverB1Size, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverA1Shift, tok::motion_saverA1Entry),
        FD_LANE(J, J2, -45, Artist, Album, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANE(J, J3, -45, Artist, None, kSemi, kSemi, tok::saverLarge, true, Plain),
        FD_LANE(J, J4, -45, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANE(J, J5, -45, Title, Time, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(J, J6, 45, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANX(L, L1, -45, Time, Album, kSemi, kBold, tok::saverGiantDigits, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverA1Shift, tok::motion_saverA1Entry),
        FD_LANE(L, L2, -45, Artist, Title, kReg, kReg, tok::saverRow, true, Plain),
        FD_LANE(L, L3, -45, Album, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(L, L4, -45, Title, None, kSemi, kSemi, tok::saverLarge, true, Plain),
        FD_LANE(L, L5, 45, Art, None, kSemi, kSemi, tok::saverTileS, false, Plain),
        FD_LANX(M, M1, 0, Time, Album, kSemi, kBold, tok::saverGiantDigits, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverE1Shift, tok::motion_saverE1Entry),
        FD_LANE(M, M2, 0, Title, None, kBold, kBold, tok::saverRowE, true, Plain),
        FD_LANE(M, M3, 0, Artist, None, kBold, kBold, tok::saverLargeBlack, true, Plain),
        FD_LANE(M, M4, 0, Album, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(M, M5, 0, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANE(M, M6, 0, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANX(N, N1, 0, Artist, None, kSemi, kSemi, tok::saverGiant, true, Ease, 0, 0, 0, 0, 0, 0, 0,
                tok::saverE1Shift, tok::motion_saverE1Entry),
        FD_LANE(N, N2, 0, Album, None, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(N, N3, 0, Title, Time, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(N, N4, 0, Art, None, kSemi, kSemi, tok::saverTileM, false, Plain),
        FD_LANE(N, N5, 90, Title, None, kBold, kBold, tok::saverRowE, true, Plain),
        FD_LANE(N, N6, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANX(Q, Q1, 0, Time, Album, kSemi, kBold, tok::saverGiantDigits, true, Slide, 0, 0, 0, 0, 0, 0, 0,
                tok::saverP1Shift, tok::motion_saverP1Entry),
        FD_LANE(Q, Q2, 0, Artist, None, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(Q, Q3, 0, Title, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(Q, Q4, 0, Art, None, kSemi, kSemi, tok::saverTileL, false, Plain),
        FD_LANE(Q, Q5, 90, Album, Title, kReg, kReg, tok::saverRowE, true, Plain),
        FD_LANE(Q, Q6, 90, Artist, None, kSemi, kSemi, tok::saverSmall, false, Plain),
        FD_LANE(Q, Q7, 0, Art, None, kSemi, kSemi, tok::saverTileL, false, Plain),
    };
    return s;
}

const char* Saver::name(int scene)
{
    static const char* const n[] = {"A", "B", "D", "E", "F", "H", "S1", "K", "P", "R", "J", "L", "M", "N", "Q"};
    static_assert(sizeof(n) / sizeof(n[0]) == kScenes, "a name per scene");
    return scene >= 0 && scene < kScenes ? n[scene] : "";
}

void Saver::show(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (shown_)
        return;
    shown_ = true;
    fade_.run(now, fade_.at(now), kOne, ms(tok::motion_saverFade), Curve::Linear);
    rng_.seed(seed_);
    ground_ = shaded(src_.lock(), std::move(ground_));
    latched_ = src_;
    full_ = true;
    start_at_ = cut_due_ = key_until_ = -1;
    after_change_ = false;
    begin(draw(false), now + ms(tok::motion_saverWordDelay), true);
    latch_due_ = false;
    mark_++;
    for (Lane& l : lanes_)
        want(l, now);
}

void Saver::hide(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    shown_ = false;
    cut_due_ = key_until_ = -1;
    fade_.run(now, fade_.at(now), 0, ms(tok::motion_saver), Curve::Decel);
}

void Saver::land()
{
    Scope scope(Fit::Kept, "saver");
    shown_ = false;
    fade_.set(0);
    release();
}

void Saver::release()
{
    if (!ground_ && window_.empty() && lanes_.empty())
        return;
    ground_.reset();
    latched_.reset();
    lanes_.clear();
    drop_window();
    start_at_ = cut_due_ = key_until_ = -1;
    full_ = true;
}

void Saver::drop_window()
{
    for (const Held& h : window_)
        if (!h.ready)
            fonts_.drop_direct(h.face, h.px, (int)h.gid, h.angle);
    std::vector<Held>().swap(window_);
}

void Saver::set_track(const std::string& title, const std::string& artist, const std::string& album, bool bluetooth)
{
    Scope scope(Fit::Kept, "saver");
    want_title_ = title;
    want_artist_ = artist;
    want_album_ = album;
    want_bluetooth_ = bluetooth;
    if (shown_ && !lanes_.empty() && bluetooth == bluetooth_)
        return;
    if (title == title_ && artist == artist_ && album == album_ && bluetooth == bluetooth_)
        return;
    bool t = title != title_, a = artist != artist_, b = album != album_;
    auto one = [&](Src x) {
        return (t && (x == Src::Title || x == Src::First)) || (a && x == Src::Artist) || (b && x == Src::Album);
    };
    auto uses = [&](const Spec& s) { return one(s.src) || one(s.src2); };
    title_ = title;
    artist_ = artist;
    album_ = album;
    bluetooth_ = bluetooth;
    for (Lane& l : lanes_)
        if (uses(*l.spec)) {
            lay(l);
            l.skip = l.skip || (l.spec->src != Src::Art && l.t.g.empty());
        }
    full_ = true;
}

std::string Saver::time_text() const
{
    int64_t p = pos_ ? pos_() : -1;
    return p < 0 ? std::string() : format_time(p);
}

void Saver::lay(Lane& l)
{
    const Spec& sp = *l.spec;
    l.time.clear();
    l.period = l.count = 0;
    l.ahead.clear();
    if (sp.src == Src::Art) {
        int s = px(sp.size);
        l.t = Text{};
        l.t.ink1 = s;
        l.t.top = -(sp.tall ? px(sp.tall) : s);
        return;
    }
    bool timed = sp.src == Src::Time || sp.src2 == Src::Time;
    std::string tm = timed ? time_text() : std::string();
    int pen64 = compose(sp, tm, l.t);
    if (!l.t.g.empty() && sp.repeat) {
        int adv64 = pen64 + (sp.gap ? to64(sp.gap) : fonts_.width64(l.t.st, " "));
        l.period = std::max({1, (adv64 + 32) >> 6, sp.period ? px(sp.period) : 0});
        if (sp.stop > sp.in) {
            int64_t run = (int64_t)(sp.stop - sp.in) * std::abs((int64_t)to_px(sp.speed)) >> kFxBits;
            l.count = (int)(run / ((int64_t)l.period * kOne)) + 1;
        }
    }
    if (tm.empty())
        return;
    l.time = tm;
    Text next;
    compose(sp, format_time((pos_() / 1000 + 1) * 1000), next);
    l.ahead = std::move(next.g);
}

int Saver::compose(const Spec& sp, const std::string& time, Text& t)
{
    t = Text{};
    t.st = Role{sp.size, sp.w, Case::Upper, kOne, tok::tracking}.style();
    auto text = [&](Src s) {
        return s == Src::Title    ? title_
               : s == Src::Artist ? artist_
               : s == Src::Album  ? album_
               : s == Src::Time   ? time
               : s == Src::First  ? first_char(title_)
                                  : std::string();
    };
    int pen64 = 0;
    bool any = false;
    for (int part = 0; part < 2; part++) {
        Src src = part ? sp.src2 : sp.src;
        std::string s = text(src);
        if (s.empty())
            continue;
        TextStyle st = t.st;
        st.weight = part ? sp.w2 : sp.w;
        GlyphRun run = fonts_.run(st, s, Dir::Auto);
        if (part && sp.join) {
            pen64 = to64(sp.join);
        } else if (!t.s.empty()) {
            int space64 = fonts_.width64(st, " ");
            pen64 += sp.even ? std::max(space64, (to64(sp.period) - pen64 - run.width64) / 2) : space64;
        }
        if (!t.s.empty())
            t.s += " ";
        t.s += s;
        bool time = src == Src::Time;
        int cell64 = time ? fonts_.width64(st, "0") : 0, at64 = 0;
        for (const GlyphRun::G& rg : run.g) {
            int x64 = rg.x64;
            if (time) {
                char ch[2] = {s[std::min<size_t>(rg.byte, s.size() - 1)], 0};
                bool digit = ch[0] >= '0' && ch[0] <= '9';
                int own64 = fonts_.width64(st, ch);
                x64 = at64 + (digit ? (cell64 - own64) / 2 : 0);
                at64 += digit ? cell64 : own64;
            }
            G g{rg.face, rg.gid, (pen64 + x64 + rg.dx64 + 32) >> 6, rg.dy64 >> 6, {}};
            if (!fonts_.glyph_box(g.face, t.st.px, (int)g.gid, g.box))
                g.box = {};
            if (!g.box.empty()) {
                int x0 = g.ox + g.box.x0, x1 = g.ox + g.box.x1, y0 = g.oy + g.box.y0, y1 = g.oy + g.box.y1;
                t.ink0 = any ? std::min(t.ink0, x0) : x0;
                t.ink1 = any ? std::max(t.ink1, x1) : x1;
                t.top = any ? std::min(t.top, y0) : y0;
                t.bottom = any ? std::max(t.bottom, y1) : y1;
                any = true;
            }
            t.g.push_back(g);
        }
        pen64 += time ? at64 : run.width64;
    }
    if (!any)
        t.g.clear();
    return pen64;
}

void Saver::place(Lane& l)
{
    const Text& t = l.t;
    const Spec& sp = *l.spec;
    int angle = sp.angle;
    int64_t dx, dy;
    dir_of(angle, dx, dy);
    int64_t nx = -dy, ny = dx, c = to_px(sp.across), W = (int64_t)kPortraitW << 16, H = (int64_t)kPortraitH << 16;
    int64_t ox = angle == 0 ? 0 : angle == 90 ? W - c : W / 2 + (c * nx >> 16);
    int64_t oy = angle == 0 ? c - (sp.top ? (int64_t)t.top * kOne : 0) : angle == 90 ? H : H / 2 + (c * ny >> 16);
    struct UV {
        int64_t u, v;
    };
    std::vector<UV> poly;
    for (auto [x, y] : {std::pair<int64_t, int64_t>{0, 0}, {W, 0}, {W, H}, {0, H}})
        poly.push_back({((x - ox) * dx + (y - oy) * dy) >> 16, ((x - ox) * nx + (y - oy) * ny) >> 16});
    auto clip = [&](int64_t lim, bool below) {
        std::vector<UV> out;
        for (size_t i = 0; i < poly.size(); i++) {
            UV a = poly[i], b = poly[(i + 1) % poly.size()];
            bool ia = below ? a.v <= lim : a.v >= lim, ib = below ? b.v <= lim : b.v >= lim;
            if (ia)
                out.push_back(a);
            if (ia != ib)
                out.push_back({a.u + (b.u - a.u) * (lim - a.v) / (b.v - a.v), lim});
        }
        poly = std::move(out);
    };
    clip((int64_t)t.top * kOne, false);
    clip((int64_t)t.bottom * kOne, true);
    if (poly.empty()) {
        l.skip = true;
        return;
    }
    l.umin = l.umax = poly[0].u;
    for (const UV& p : poly) {
        l.umin = std::min(l.umin, p.u);
        l.umax = std::max(l.umax, p.u);
    }
    int s = sp.speed >= 0 ? 1 : -1;
    int lead0 = sp.join ? std::min(t.ink0, 0) : t.ink0;
    int64_t u = sp.tail ? to_px(sp.trail) - (int64_t)(s > 0 ? t.ink0 : t.ink1) * kOne - s * (int64_t)to_px(sp.shift)
                : s > 0 ? l.umin - ((int64_t)t.ink1 * kOne)
                        : l.umax - ((int64_t)lead0 * kOne);
    l.rest = {rnd(ox + (u * dx >> 16)), rnd(oy + (u * dy >> 16))};
    l.u0 = ((((int64_t)l.rest.x * kOne) - ox) * dx + (((int64_t)l.rest.y * kOne) - oy) * dy) >> 16;
    l.dir = angle == 0 ? Pt{s, 0} : angle == 90 ? Pt{0, -s} : angle > 0 ? Pt{s, s} : Pt{s, -s};
}

void Saver::take_strings()
{
    title_ = want_title_;
    artist_ = want_artist_;
    album_ = want_album_;
    bluetooth_ = want_bluetooth_;
}

void Saver::begin(int scene, int64_t at, bool first)
{
    take_strings();
    asked_at_ = -1;
    scene_ = scene;
    scene_at_ = at;
    gap_ = uniform(rng_, tok::motion_saverGapMin, tok::motion_saverGapMax);
    latch_due_ = true;
    lanes_.clear();
    for (const Spec& sp : specs())
        if (sp.scene == scene) {
            Lane l;
            l.spec = &sp;
            l.t0 = at + secs_ms(sp.in);
            l.out = scene_end();
            l.first = first;
            lay(l);
            l.skip = sp.src != Src::Art && l.t.g.empty();
            if (!l.skip)
                place(l);
            lanes_.push_back(std::move(l));
        }
}

int Saver::draw(bool other)
{
    if (pin_ >= 0)
        return std::exchange(pin_, -1);
    if (walk_) {
        int n = walk_at_;
        walk_at_ = (walk_at_ + 1) % kTemplates;
        return n;
    }
    if (!other)
        return std::uniform_int_distribution<int>(0, kTemplates - 1)(rng_);
    int n = std::uniform_int_distribution<int>(0, kTemplates - 2)(rng_);
    return n >= scene_ ? n + 1 : n;
}

int64_t Saver::scene_end() const { return scene_at_ + secs_ms(length(scene_)); }

int64_t Saver::out_at() const { return hold_at_ < 0 ? kNever : hold_at_ + ms(tok::motion_saverNpHold); }

int64_t Saver::next_at() const
{
    if (start_at_ >= 0)
        return hold_at_ < 0 ? kNever : out_at() + ms(tok::motion_saverNpOut) + black_;
    return scene_end() + ms(tok::motion_saverWhoosh) + gap_;
}

Saver::Stage Saver::stage(int64_t now) const
{
    if (start_at_ >= 0) {
        if (light_at_ < 0 || now < light_at_)
            return Stage::Cut;
        if (now < light_at_ + ms(tok::motion_saverNpIn))
            return Stage::In;
        if (now < out_at())
            return Stage::Hold;
        if (now < out_at() + ms(tok::motion_saverNpOut))
            return Stage::Out;
        if (now < next_at())
            return Stage::Black;
    }
    if (cut_due_ >= 0)
        return now < cut_due_ ? Stage::Whoosh : Stage::Cut;
    if (now < scene_at_)
        return Stage::Gap;
    if (now < scene_end())
        return Stage::Scene;
    if (now < scene_end() + ms(tok::motion_saverWhoosh))
        return Stage::Whoosh;
    return Stage::Gap;
}

void Saver::step(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!visible(now))
        return;
    if (key_until_ >= 0 && now >= key_until_)
        key_until_ = -1;
    if (cut_due_ >= 0 && now >= cut_due_)
        cut(std::exchange(cut_due_, -1));
    if (start_at_ >= 0) {
        if (hold_at_ >= 0 && lanes_.empty() && (now >= ask_from_ + kAskHoldMs || now >= next_at())) {
            after_change_ = false;
            begin(draw(false), next_at(), false);
            mark_++;
            for (Lane& l : lanes_)
                want(l, now);
        }
        if (!lanes_.empty() && now >= next_at())
            start_at_ = -1;
    }
    if (start_at_ < 0 && cut_due_ < 0)
        while (now >= scene_end() + ms(tok::motion_saverWhoosh)) {
            int next = draw(!std::exchange(after_change_, false));
            begin(next, scene_end() + ms(tok::motion_saverWhoosh) + gap_, false);
        }
    Stage st = stage(now);
    bool same = !src_.owner_before(latched_) && !latched_.owner_before(src_);
    bool fill = !ground_ && (st == Stage::Gap || st == Stage::Scene || st == Stage::Whoosh);
    if (!same && (fill || st == Stage::Black || (st == Stage::Scene && latch_due_))) {
        ground_ = shaded(src_.lock(), std::move(ground_));
        latched_ = src_;
        full_ = true;
    }
    if (st == Stage::Scene)
        latch_due_ = false;
    std::string tm;
    bool read = false;
    for (Lane& l : lanes_) {
        if (l.time.empty() || !lane_in(l, now))
            continue;
        if (!read) {
            tm = time_text();
            read = true;
        }
        if (!tm.empty() && tm != l.time) {
            int period = l.period, count = l.count;
            lay(l);
            if (period && l.period) {
                l.period = std::max(l.period, period);
                l.count = count;
            }
            time_lays_++;
        }
    }
}

void Saver::track_start(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    step(now);
    key_until_ = -1;
    if (cut_due_ >= 0) {
        full_ = true;
        return;
    }
    switch (stage(now)) {
    case Stage::Scene:
    case Stage::Whoosh:
    case Stage::Gap:
        cut(now);
        break;
    case Stage::Cut:
        ready_at_ = light_at_ = hold_at_ = -1;
        ask_from_ = now;
        break;
    case Stage::In:
        ask_from_ = now;
        break;
    case Stage::Hold:
        hold_at_ = now;
        ask_from_ = now;
        lanes_.clear();
        drop_window();
        break;
    case Stage::Out:
    case Stage::Black:
        light_at_ = hold_at_ = now - ms(tok::motion_saverNpContentIn) * np_parts(now).content / 256;
        ask_from_ = now;
        lanes_.clear();
        drop_window();
        ground_.reset();
        latched_.reset();
        break;
    }
    full_ = true;
}

void Saver::skip(int64_t now, int64_t window)
{
    Scope scope(Fit::Kept, "saver");
    if (!shown_)
        return;
    step(now);
    key_until_ = now + window;
    full_ = true;
    if (cut_due_ >= 0)
        return;
    switch (stage(now)) {
    case Stage::Scene:
        for (Lane& l : lanes_) {
            l.skip = l.skip || l.t0 >= now;
            l.out = std::min(l.out, now);
        }
        cut_due_ = now + ms(tok::motion_saverWhoosh);
        break;
    case Stage::Whoosh:
        cut_due_ = scene_end() + ms(tok::motion_saverWhoosh);
        break;
    case Stage::Gap:
        cut(now);
        break;
    default:
        break;
    }
}

void Saver::cut(int64_t now)
{
    start_at_ = ask_from_ = now;
    ready_at_ = light_at_ = hold_at_ = -1;
    black_ = ms(tok::motion_saverNpBlack);
    after_change_ = true;
    lanes_.clear();
    take_strings();
    drop_window();
    ground_.reset();
    latched_.reset();
}

void Saver::np_ready(int64_t now)
{
    if (start_at_ < 0 || ready_at_ >= 0 || (key_until_ >= 0 && now < key_until_))
        return;
    ready_at_ = now;
    light_at_ = hold_at_ = now;
}

bool Saver::np_shown(int64_t now) const
{
    Stage s = stage(now);
    return s == Stage::In || s == Stage::Hold || s == Stage::Out;
}

NpParts Saver::t16_parts(int64_t e)
{
    auto ramp = [e](int dur) { return dur > 0 ? 256 - (int)std::clamp<int64_t>(e * 256 / dur, 0, 256) : e > 0 ? 0 : 256; };
    int rise = ms(tok::motion_saverFadeTop);
    NpParts p;
    p.title = 0;
    p.back = p.status = ramp(ms(tok::motion_saverFadeBack));
    p.rings = ramp(ms(tok::motion_saverFadeRings));
    p.top = ramp(rise);
    p.content = ramp(ms(tok::motion_saverFade));
    fx k = rise > 0 ? (fx)(std::clamp<int64_t>(e, 0, rise) * kOne / rise) : kOne;
    p.top_dy = -fx_mul(tok::motion_saverFadeTopShift, curve(Curve::CubicOut, k));
    return p;
}

NpParts Saver::np_ramps(int64_t light_at, int64_t out_at, int64_t now)
{
    auto ramp = [](int64_t e, int64_t d) { return d <= 0 || e >= d ? 256 : e <= 0 ? 0 : (int)(e * 256 / d); };
    NpParts p;
    int64_t in = ms(tok::motion_saverNpIn);
    if (now < light_at + in) {
        int64_t e = now - light_at, b = ms(tok::motion_saverNpBackDelay), r = ms(tok::motion_saverNpRingsDelay);
        p.content = ramp(e, ms(tok::motion_saverNpContentIn));
        p.back = ramp(e - b, in - b);
        p.rings = ramp(e - r, in - r);
    } else if (now >= out_at) {
        int64_t e = now - out_at;
        p.content = p.back = 256 - ramp(e, ms(tok::motion_saverNpOut));
        p.rings = 256 - ramp(e, ms(tok::motion_saverNpRingsOut));
    }
    return p;
}

NpParts Saver::np_parts(int64_t now) const
{
    Stage s = stage(now);
    if (s != Stage::In && s != Stage::Hold && s != Stage::Out)
        return {0, 0, 0, 0};
    return np_ramps(light_at_, out_at(), now);
}

int64_t Saver::np_zoom() const
{
    if (start_at_ < 0)
        return -1;
    int64_t lead = ms(tok::motion_npWakeLight);
    return light_at_ >= 0 && light_at_ - lead > start_at_ ? light_at_ - lead : start_at_;
}

void Saver::shot_scene(int scene, int64_t first_ink)
{
    Scope scope(Fit::Kept, "saver");
    start_at_ = cut_due_ = key_until_ = -1;
    after_change_ = false;
    drop_window();
    begin(scene, first_ink, false);
    full_ = true;
}

void Saver::set_ground(const std::shared_ptr<const Backdrop>& b)
{
    Scope scope(Fit::Kept, "saver");
    if (src_set_ && !src_.owner_before(b) && !b.owner_before(src_))
        return;
    src_ = b;
    src_set_ = true;
}

std::unique_ptr<Image> Saver::shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse)
{
    if (!b)
        return nullptr;
    std::unique_ptr<Image> img = reuse ? std::move(reuse) : screen_frame();
    Canvas gc(Surface{img->mem.data()});
    gc.fill(kScreen, tok::color_bg);
    NowPlaying::shade(gc, *b);
    builds_++;
    return img;
}

bool Saver::entry(const Lane& l, fx& shift, int64_t& dur) const
{
    const Spec& sp = *l.spec;
    if (l.first && sp.scene == E && sp.look == Look::Ease) {
        shift = tok::motion_saverWordEntryShift;
        dur = ms(tok::motion_saverWordEntry);
        return true;
    }
    shift = sp.shift;
    dur = ms(sp.shift_t);
    return (sp.look == Look::Ease || sp.look == Look::Slide) && shift && dur > 0;
}

int64_t Saver::travel(const Lane& l, int64_t e) const
{
    if (e <= 0)
        return 0;
    int64_t eo = std::max<int64_t>(l.out - l.t0, 0);
    if (e > eo) {
        fx w = l.spec->scene == P ? tok::motion_saverPWhooshSpeed : tok::motion_saverWhooshSpeed;
        return travel(l, eo) + (e - eo) * to_px(w) / 1000;
    }
    int64_t d = e * std::abs(to_px(l.spec->speed)) / 1000;
    fx shift = 0;
    int64_t dur = 0;
    if (entry(l, shift, dur)) {
        fx u = (fx)std::min<int64_t>(e * kOne / dur, kOne);
        d += (int64_t)to_px(shift) * (l.spec->look == Look::Slide ? u : curve(Curve::PowOut17, u)) >> kFxBits;
    }
    return d;
}

int Saver::steps(const Lane& l, int64_t e) const { return (int)(travel(l, e) / step_len(l.spec->angle)); }

int64_t Saver::along(const Lane& l, int64_t at) const
{
    return l.u0 + (l.spec->speed >= 0 ? 1 : -1) * (int64_t)steps(l, at - l.t0) * step_len(l.spec->angle);
}

int64_t Saver::lane_on(const Lane& l) const { return l.spec->off ? scene_at_ + secs_ms(l.spec->on) : l.t0; }

bool Saver::lane_in(const Lane& l, int64_t now) const
{
    if (l.skip)
        return false;
    if (now < l.t0 || now < lane_on(l) || now < scene_at_ || now >= l.out + ms(tok::motion_saverWhoosh))
        return false;
    if (l.spec->off && now >= scene_at_ + secs_ms(l.spec->off))
        return false;
    if (l.period && !l.count)
        return true;
    int s = l.spec->speed >= 0 ? 1 : -1;
    int64_t u = along(l, now) - s * (int64_t)std::max(l.count - 1, 0) * l.period * kOne;
    return s > 0 ? u + ((int64_t)l.t.ink0 * kOne) < l.umax : u + ((int64_t)l.t.ink1 * kOne) > l.umin;
}

Saver::Pt Saver::pen_of(const Lane& l, int64_t now) const
{
    if (!lane_in(l, now))
        return {kNoPen, kNoPen};
    int k = steps(l, now - l.t0);
    return {l.rest.x + k * l.dir.x, l.rest.y + k * l.dir.y};
}

Saver::Pt Saver::pen(int i, int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    return has(i) ? pen_of(lanes_[(size_t)i], now) : Pt{kNoPen, kNoPen};
}

int64_t Saver::step_at(const Lane& l, int64_t now) const
{
    if (l.skip)
        return -1;
    if (now < l.t0)
        return l.t0;
    if (!lane_in(l, now))
        return -1;
    int64_t v = std::abs(to_px(l.spec->speed)), len = step_len(l.spec->angle);
    if (v <= 0)
        return -1;
    int64_t e = now - l.t0, eo = std::max<int64_t>(l.out - l.t0, 0), end = eo + ms(tok::motion_saverWhoosh);
    int k = steps(l, e);
    auto first_after = [&](int64_t lo, int64_t hi) -> int64_t {
        if (lo >= hi || steps(l, hi) <= k)
            return -1;
        while (hi - lo > 1) {
            int64_t mid = (lo + hi) / 2;
            (steps(l, mid) > k ? hi : lo) = mid;
        }
        return l.t0 + hi;
    };
    if (e >= eo)
        return first_after(e, end);
    fx shift = 0;
    int64_t dur = 0;
    bool in = entry(l, shift, dur);
    if (in && e < dur) {
        int64_t at = first_after(e, std::min(dur, eo));
        if (at >= 0)
            return at;
        if (dur >= eo)
            return first_after(eo, end);
    }
    int64_t settled = in ? travel(l, dur) - dur * v / 1000 : 0;
    int64_t at = std::max(e + 1, (1000 * ((k + 1) * len - settled) + v - 1) / v);
    return at <= eo ? l.t0 + at : first_after(eo, end);
}

int Saver::alpha(const Lane& l, int64_t now) const
{
    fx a = kOne;
    int64_t e = std::max<int64_t>(now - l.t0, 0);
    const Spec& sp = *l.spec;
    if (l.first && sp.scene == E && sp.look == Look::Ease && e < ms(tok::motion_saverWordFadeIn))
        a = (fx)(e * kOne / ms(tok::motion_saverWordFadeIn));
    if (sp.fade_t && e < ms(sp.fade_t))
        a = (fx)(e * kOne / ms(sp.fade_t));
    if (sp.look == Look::FadeIn && e < ms(tok::motion_saverTileIn))
        a = (fx)(e * kOne / ms(tok::motion_saverTileIn));
    int64_t w = now - l.out;
    if (w >= 0)
        a = fx_mul(a, (fx)std::max<int64_t>(0, kOne - w * kOne / ms(tok::motion_saverWhoosh)));
    return alpha256(a);
}

Saver::Pt Saver::origin(const Lane& l, Pt p, const G& g, int copy) const
{
    int u = g.ox - (l.spec->speed >= 0 ? 1 : -1) * copy * l.period, v = g.oy;
    switch (l.spec->angle) {
    case 0:
        return {p.x + u, p.y + v};
    case 90:
        return {p.x + v, p.y - u};
    case 45:
        return {p.x + rnd((int64_t)(u - v) * kR), p.y + rnd((int64_t)(u + v) * kR)};
    default:
        return {p.x + rnd((int64_t)(u + v) * kR), p.y + rnd((int64_t)(v - u) * kR)};
    }
}

Rect Saver::glyph_rect(const Lane& l, Pt p, const G& g, int copy) const
{
    Pt o = origin(l, p, g, copy);
    const Rect& b = g.box;
    if (l.spec->angle == 0)
        return {o.x + b.x0, o.y + b.y0, o.x + b.x1, o.y + b.y1};
    if (l.spec->angle == 90)
        return {o.x + b.y0, o.y - b.x1, o.x + b.y1, o.y - b.x0};
    int sy = l.spec->angle > 0 ? 1 : -1;
    Rect r{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
    for (auto [bx, by] : {std::pair<int, int>{b.x0, b.y0}, {b.x1, b.y0}, {b.x1, b.y1}, {b.x0, b.y1}}) {
        int x = rnd((int64_t)(bx - sy * by) * kR), y = rnd((int64_t)(sy * bx + by) * kR);
        r = {std::min(r.x0, x), std::min(r.y0, y), std::max(r.x1, x), std::max(r.y1, y)};
    }
    return {o.x + r.x0 - 1, o.y + r.y0 - 1, o.x + r.x1 + 1, o.y + r.y1 + 1};
}

void Saver::copies(const Lane& l, int64_t at, int& c0, int& c1) const
{
    c0 = c1 = 0;
    if (!l.period)
        return;
    int64_t pu = along(l, at), per = (int64_t)l.period * kOne;
    bool fwd = l.spec->speed >= 0;
    int64_t lo = fwd ? pu + ((int64_t)l.t.ink0 * kOne) - l.umax : l.umin - pu - ((int64_t)l.t.ink1 * kOne);
    int64_t hi = fwd ? pu + ((int64_t)l.t.ink1 * kOne) - l.umin : l.umax - pu - ((int64_t)l.t.ink0 * kOne);
    c0 = (int)std::max<int64_t>(0, lo / per);
    c1 = (int)std::max<int64_t>(c0, std::min<int64_t>(hi / per + 1, c0 + 255));
    if (l.count)
        c1 = std::min(c1, l.count - 1);
}

bool Saver::moved(const Lane& l, int64_t now) const
{
    return pen_of(l, now) != l.drawn || (l.drawn.x != kNoPen && alpha(l, now) != l.drawn_a) ||
           (!l.time.empty() && lane_in(l, now) && !time_text().empty() && time_text() != l.time);
}

Saver::Held* Saver::find(const Lane& l, const G& g)
{
    int angle = turned(l.spec->angle) ? l.spec->angle : 0, px = l.t.st.px;
    auto it = std::find_if(window_.begin(), window_.end(), [&](const Held& h) {
        return h.face == g.face && h.gid == g.gid && h.px == px && h.angle == angle;
    });
    return it == window_.end() ? nullptr : &*it;
}

const GlyphRaster* Saver::hold(const Lane& l, const G& g, bool sync)
{
    int angle = turned(l.spec->angle) ? l.spec->angle : 0, px = l.t.st.px;
    Held* h = find(l, g);
    if (!h) {
        window_.push_back({g.face, g.gid, px, angle, {}, false, mark_});
        h = &window_.back();
    }
    h->mark = mark_;
    if (!h->ready && fonts_.take_direct(g.face, px, (int)g.gid, h->r, angle))
        h->ready = true;
    if (!h->ready && sync) {
        fonts_.drop_direct(g.face, px, (int)g.gid, angle);
        h->r = fonts_.direct(g.face, px, (int)g.gid, angle);
        h->ready = true;
        sync_rasters_++;
    } else if (!h->ready) {
        fonts_.ask_direct(g.face, px, (int)g.gid, angle);
    }
    return h->ready ? &h->r : nullptr;
}

const GlyphRaster* Saver::held(const Lane& l, const G& g)
{
    Held* h = find(l, g);
    if (h && !h->ready && fonts_.take_direct(g.face, h->px, (int)g.gid, h->r, h->angle))
        h->ready = true;
    return h && h->ready ? &h->r : nullptr;
}

void Saver::want(Lane& l, int64_t now)
{
    if (l.skip)
        return;
    bool tile = l.spec->src == Src::Art;
    if (tile && l.tile && now >= lane_on(l) && !lane_in(l, now)) {
        l.tile.reset();
        std::vector<uint8_t>().swap(l.cover);
        l.skip = true;
        return;
    }
    if (now >= l.out)
        return;
    int64_t ahead = 2 * (int64_t)ms(tok::saver_aheadMs), next = step_at(l, now);
    if (next < now || next > now + kAskTickMs + ahead)
        next = now;
    fx shift = 0;
    int64_t dur = 0;
    bool late = entry(l, shift, dur) && now >= lane_on(l) - ahead && now < l.t0 + dur;
    const int64_t times[] = {now, now + ahead, next, next + ahead, l.t0 + dur};
    for (int k = 0; k < 5; k++) {
        if ((k == 2 || k == 3) && next == now)
            continue;
        if (k == 4 && !late)
            continue;
        int64_t at = times[k];
        if (at >= l.out || !lane_in(l, at))
            continue;
        if (tile) {
            if (!l.tile && !make_tile(l) && at == now)
                l.skip = true;
            continue;
        }
        Pt p = pen_of(l, at);
        int c0, c1;
        copies(l, at, c0, c1);
        for (int c = c0; c <= c1; c++)
            for (const std::vector<G>* v : {&l.t.g, &l.ahead})
                for (const G& g : *v)
                    if (!g.box.empty() && !glyph_rect(l, p, g, c).intersect(kScreen).empty())
                        hold(l, g, false);
    }
}

void Saver::ask(int64_t now)
{
    Scope scope(Fit::Kept, "saver");
    if (!visible(now))
        return;
    asked_at_ = now;
    mark_++;
    for (Lane& l : lanes_)
        want(l, now);
    prune(now);
}

bool Saver::make_tile(Lane& l)
{
    const Image* a = art_ ? art_() : nullptr;
    if (!a || a->w <= 0 || a->h <= 0)
        return false;
    l.tile = std::make_unique<Image>();
    int s = px(l.spec->size);
    tile_into(*a, s, l.spec->tall ? px(l.spec->tall) : s, turned(l.spec->angle) ? l.spec->angle : 0, *l.tile, l.cover);
    return true;
}

void Saver::prune(int64_t now)
{
    for (const Lane& l : lanes_)
        if (!l.skip && now >= l.out && now < l.out + ms(tok::motion_saverWhoosh))
            return;
    window_.erase(std::remove_if(window_.begin(), window_.end(),
                                 [&](const Held& h) {
                                     if (h.mark == mark_)
                                         return false;
                                     if (!h.ready)
                                         fonts_.drop_direct(h.face, h.px, (int)h.gid, h.angle);
                                     return true;
                                 }),
                  window_.end());
}

size_t Saver::window_bytes() const
{
    size_t n = 0;
    for (const Held& h : window_)
        n += h.r.cov.capacity();
    return n;
}

size_t Saver::tile_bytes() const
{
    size_t n = 0;
    for (const Lane& l : lanes_)
        if (l.tile)
            n += l.tile->mem.size() * sizeof(Pix) + l.cover.size();
    return n;
}

Rect Saver::band(int i) const
{
    Scope scope(Fit::Kept, "saver");
    if (!has(i))
        return {};
    const Lane& l = lanes_[(size_t)i];
    if (l.skip)
        return {};
    if (l.spec->angle != 0)
        return kScreen;
    return Rect{0, l.rest.y + l.t.top, kPortraitW, l.rest.y + l.t.bottom}.intersect(kScreen);
}

bool Saver::changed(int64_t now) const
{
    Stage st = stage(now);
    return full_ || st != drawn_stage_ || scene_ != drawn_scene_ || scene_at_ != drawn_scene_at_ || st == Stage::In ||
           st == Stage::Out || st == Stage::Whoosh;
}

bool Saver::stale(int64_t now, bool pan) const
{
    Scope scope(Fit::Kept, "saver");
    if (changed(now))
        return true;
    if (!pan)
        return false;
    for (const Lane& l : lanes_)
        if (moved(l, now))
            return true;
    return false;
}

Rect Saver::damage(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    if (changed(now))
        return kScreen;
    Rect d;
    for (size_t i = 0; i < lanes_.size(); i++) {
        if (!moved(lanes_[i], now))
            continue;
        if (lanes_[i].spec->angle != 0)
            return kScreen;
        d = d.unite(band((int)i));
    }
    return d.empty() ? Rect{} : Rect{0, d.y0, kPortraitW, d.y1};
}

int64_t Saver::wake_at(int64_t now) const
{
    Scope scope(Fit::Kept, "saver");
    int64_t w = event_at(now);
    auto take = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    bool timed = false;
    for (const Lane& l : lanes_) {
        take(step_at(l, now));
        timed = timed || (!l.time.empty() && lane_in(l, now));
    }
    int64_t p = timed && pos_ ? pos_() : -1;
    if (p >= 0)
        take(now + 1000 - p % 1000);
    return w;
}

int64_t Saver::event_at(int64_t now) const
{
    int64_t w = -1;
    auto take = [&](int64_t t) {
        if (t > now && (w < 0 || t < w))
            w = t;
    };
    take(cut_due_);
    take(key_until_);
    if (start_at_ >= 0) {
        take(light_at_);
        if (light_at_ >= 0)
            take(light_at_ + ms(tok::motion_saverNpIn));
        if (hold_at_ >= 0) {
            take(out_at());
            take(out_at() + ms(tok::motion_saverNpOut));
            take(next_at());
            take(ask_from_ + kAskHoldMs);
        }
    } else {
        take(scene_at_);
        take(scene_end());
        take(scene_end() + ms(tok::motion_saverWhoosh));
    }
    int64_t ahead = 2 * (int64_t)ms(tok::saver_aheadMs);
    for (const Lane& l : lanes_) {
        if (!l.skip && now < lane_on(l))
            take(lane_on(l) - ahead);
        if (!l.skip && l.spec->off) {
            take(lane_on(l));
            take(scene_at_ + secs_ms(l.spec->off));
        }
    }
    return w;
}

void Saver::draw_ground(Canvas& c, Rect r, int64_t now)
{
    Stage st = stage(now);
    bool scene = st == Stage::Scene || st == Stage::Whoosh || st == Stage::Gap;
    if (ground_ && scene)
        c.blit(*ground_, 0, 0);
    else
        c.fill(r, scene ? tok::color_bg : tok::color_black);
}

bool Saver::draw_lane(Canvas& c, Lane& l, Pt p, Rect r, int64_t now)
{
    int a = alpha(l, now);
    if (l.spec->src == Src::Art) {
        if (!l.tile)
            return true;
        int s = px(l.spec->size), h = rnd((int64_t)s * kR);
        if (l.spec->angle == 0)
            c.blit(*l.tile, p.x, p.y - l.tile->h, a);
        else
            c.blit_cov(*l.tile, l.cover.data(), p.x + (l.spec->angle > 0 ? h : 0) - l.tile->w / 2,
                       p.y - (l.spec->angle > 0 ? 0 : h) - l.tile->h / 2, a);
        return true;
    }
    int c0, c1;
    copies(l, now, c0, c1);
    auto in_r = [&](const G& g, int k) { return !g.box.empty() && !glyph_rect(l, p, g, k).intersect(r).empty(); };
    auto put = [&](const G& g, int k, const GlyphRaster* gr) {
        Pt o = origin(l, p, g, k);
        if (gr->spans)
            c.spans(gr->cov.data(), gr->h, o.x + gr->xoff, o.y + gr->yoff, kWhite, a);
        else if (l.spec->angle == 90)
            c.coverage_turn(gr->cov.data(), gr->w, gr->h, o.x + gr->yoff, o.y - gr->xoff - gr->w, kWhite, a);
        else
            c.coverage(gr->cov.data(), gr->w, gr->h, o.x + gr->xoff, o.y + gr->yoff, kWhite, a);
    };
    size_t n = l.t.g.size();
    bool fwd = l.spec->speed >= 0;
    if (now >= l.out) {
        for (int k = c0; k <= c1; k++)
            for (size_t j = 0; j < n; j++) {
                const G& g = l.t.g[fwd ? n - 1 - j : j];
                if (!in_r(g, k))
                    continue;
                const GlyphRaster* gr = held(l, g);
                if (!gr)
                    break;
                if (gr->w > 0)
                    put(g, k, gr);
            }
        return true;
    }
    for (int k = c0; k <= c1; k++)
        for (const G& g : l.t.g) {
            if (!in_r(g, k))
                continue;
            const GlyphRaster* gr = hold(l, g, true);
            if (gr && gr->w > 0)
                put(g, k, gr);
        }
    return true;
}

void Saver::drew(int64_t now)
{
    full_ = false;
    drawn_stage_ = stage(now);
    drawn_scene_ = scene_;
    drawn_scene_at_ = scene_at_;
}

void Saver::render(Canvas& c, int64_t now, Rect r)
{
    Scope scope(Fit::Kept, "saver");
    r = r.intersect(kScreen);
    if (r.empty())
        return;
    step(now);
    auto inside = [&](Rect b) { return b.empty() || (b.y0 >= r.y0 && b.y1 <= r.y1); };
    Rect keep = c.clip();
    c.set_clip(r);
    draw_ground(c, r, now);
    bool fresh = asked_at_ != now;
    if (fresh)
        mark_++;
    for (bool tiles : {true, false})
        for (size_t i = 0; i < lanes_.size(); i++) {
            Lane& l = lanes_[i];
            if ((l.spec->src == Src::Art) != tiles)
                continue;
            if (fresh)
                want(l, now);
            Pt p = pen_of(l, now);
            Rect b = band((int)i);
            bool drawn = p.x == kNoPen || b.intersect(r).empty() || draw_lane(c, l, p, r, now);
            if (inside(b)) {
                l.drawn = drawn ? p : Pt{kNoPen, kNoPen};
                l.drawn_a = alpha(l, now);
            }
        }
    if (fresh)
        prune(now);
    c.set_clip(keep);
    if (r.y0 == 0 && r.y1 == kPortraitH)
        drew(now);
}

}
