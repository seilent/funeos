#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../audio/src/beat.h"
#include "../core/memledger.h"
#include "../core/tween.h"
#include "../gfx/backdrop.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/paneltiles.h"
#include "../lib/memres.h"
#include "../gfx/shape.h"
#include "../lib/art.h"
#include "frame.h"
#include "mvlook.h"
#include "nowplaying.h"
#include "stripplaces.h"

namespace fd {

class Fiber;

constexpr int kMvTextSide = 720, kMvSide = std::min(kPortraitW, kPortraitH);
constexpr bool kMvCapped = kMvSide > kMvTextSide;

struct MvFitOn {
    int fit_x = 0, fit_y = 0;
    void fit_at(int x, int y)
    {
        fit_x = x;
        fit_y = y;
    }
};

struct MvFitOff {
    static constexpr int fit_x = 0, fit_y = 0;
    void fit_at(int, int) {}
};

using MvFitAt = std::conditional_t<kMvCapped, MvFitOn, MvFitOff>;

class Saver {
public:
    enum Layer { Word, Title, Label, Fourth, kLayers };
    enum Scene { A, B, D, E, F, H, S1, K, P, R, J, L, M, N, Q };
    static constexpr int kTemplates = Q + 1;
    enum class Src : uint8_t { None, Title, Artist, Album, Time, First, Art };
    enum class Stage { Scene, Whoosh, Gap, Cut, In, Hold, Out, Black };
    enum class Look : uint8_t { Plain, Ease, Slide };
    struct Pt {
        int x = 0, y = 0;
        bool operator==(const Pt& o) const { return x == o.x && y == o.y; }
        bool operator!=(const Pt& o) const { return !(*this == o); }
    };
    struct Spec {
        int scene, angle;
        Src src, src2;
        Weight w, w2;
        fx size, speed, in, across, whoosh;
        bool repeat;
        Look look;
        fx on = 0, off = 0, tall = 0;
        int pieces = 0;
        fx join = 0, period = 0, gap = 0, shift = 0, shift_t = 0, fade_t = 0, trail = 0;
        bool top = false, tail = false, even = false;
        fx split = 0, roll = 0;
        bool nominal = false, cells = false, fixed = false, cap = false, spaced = false;
        const char* id = "";
        fx high = -1, marked = 0;
        const Spec *low = nullptr, *full = nullptr;
        bool trails = false;
        uint8_t rungs[4] = {};
        const Spec* sizes = nullptr;
        bool yields = false;
        const Spec* downs = nullptr;
    };
    struct Quad {
        Pt p[4];
        int glyph = 0, copy = 0, part = 0;
    };
    struct Blocker {
        int lane = -1;
    };
    struct Break {
        int copy = 0, add = 0;
    };
    struct CopySeg {
        int copy = -1;
        int64_t a = 0, b = 0;
    };
    struct Spans {
        double u0 = 0, u1 = 0, v0 = 0, v1 = 0, ox = 0, oy = 0;
        std::vector<CopySeg> all, each;
    };
    struct Cross {
        int x = -1, m = -1;
        double ry0 = 0, ry1 = 0, rk0 = 0, rk1 = 0;
        int64_t ax = -1, am = -1;
        bool kept = false;
    };
    static const std::vector<Spec>& specs();
    static const char* name(int scene);
    static constexpr int kNoPen = -(1 << 30);
    static const Spec kNoSpec;
    static const std::string kNoText;
    static constexpr int64_t kAskHoldMs = 3000, kHoldCapMs = 500, kOutPrepMs = 100;
    static constexpr int64_t kLayLeadMs = 500, kAskLeadMs = 1000;
    static constexpr int64_t kAskTickMs = 1000, kAskRestMs = 100;
    static constexpr int64_t kHeldTickMs = 16;
    static constexpr int64_t kWordSlackMs = 250;
    static constexpr int64_t kGridMs = 16;
    static constexpr int kCrossFrames = 15;
    static constexpr int kT16Floor = 12;
    static constexpr int64_t kPairSteps = 400000;
    static constexpr double kSmallPart = 0.5;
    static constexpr int64_t kSkipSteps = 40000, kGapSteps = 60000;
    static constexpr fx kSideStep = 5 * kOne, kSideMost = 60 * kOne;
    static constexpr int64_t kTrailTimeMs = 1000, kFinerSteps = 120000;
    static constexpr int kFinerRounds = 5;
    static constexpr int64_t kLookSteps = 64, kLookToil = 8192, kSearchMs = 2000, kSliceMovingNs = 4000000,
                             kSliceStillNs = 12000000;
    static constexpr int64_t kTileLeadMs = 500;
    static constexpr size_t kVerdictToil = 256, kCopyToil = 256, kLetterToil = 64, kFaceToil = 1024,
                            kInkToil = 2048;
    static constexpr int kChains = 7;
    static constexpr int64_t secs_ms(fx s) { return ((int64_t)s * 1000 + kHalf) >> kFxBits; }
    static constexpr int kPhases = board::kSaverPhases;
    static constexpr int64_t kLeadMs = 1500, kPageAheadMs = 1000, kMvWholeMs = 1200, kMvJoinMs = 3000;
    static constexpr int64_t kMvSliceNs = 2000000, kMvNearNs = 4000000, kMvFreshNs = 300000, kMvNearMs = 500;
    static constexpr size_t kWarmQueued = 128;
    static_assert(kPhases > 0 && Fonts::kPhaseSteps % kPhases == 0, "a lane phase is a whole font phase step");

    explicit Saver(Fonts& f);
    ~Saver();
    void show(int64_t now, int64_t at);
    void go(int64_t now);
    void warm(int64_t at);
    void drop_warm(int64_t now);
    bool has_lead() const { return lead_ || search_; }
    const char* lead_gone() const
    {
        int64_t from = -1;
        if (search_)
            return search_holds() ? nullptr : "text";
        return lead_ ? lead_off(*lead_, lead_->at, from) : nullptr;
    }
    void drop_lead(const char* why = "lead");
    void set_sliced(bool on) { sliced_ = on; }
    bool sliced() const { return sliced_; }
    bool laying() const { return mv_layer_ != nullptr; }
    bool searching() const;
    bool drifts(int64_t now) const;
    void reap_open();
    void reap_run();
    void reap_close();
    bool start_moves() const;
    void search(int64_t now, bool moving);
    size_t lead_bytes() const;
    void say_warm(bool scene);
    void hide(int64_t now);
    void unhide(int64_t now);
    bool lit(int64_t now) const;
    int64_t hide_at() const { return hide_at_; }
    void land();
    void land_lanes(int64_t now);
    void release();
    void release_lanes(int64_t now);
    void release_ground();
    void drop_ground();
    std::shared_ptr<const Image> take_ground();
    std::shared_ptr<const Image> take_own();
    void own_ground(std::unique_ptr<Image> g);
    int ground_a(int64_t now) const;
    uint32_t ground_under(int64_t now) const;
    int pair_f(int64_t now) const;
    int first_f(int64_t now) const;
    void pair_a(int64_t now, int& a1, int& a2, int f = -1) const;
    bool paired() const { return (ground_ || whole_) && frame_; }
    bool ramped() const { return ramp_from_ && frame_; }
    const Image* ramp_image() const { return ramped() ? ramp_from_.get() : nullptr; }
    uint32_t ramp_gen() const { return ramp_gen_; }
    uint32_t ground_gen() const { return gen_; }
    uint32_t frame_gen() const { return frame_gen_; }
    int64_t leg_from(int64_t now) const;
    bool ground_moving(int64_t now) const;
    bool turning(int64_t now) const;
    bool lay_wanted(int64_t now) const;
    void set_lay_room(bool ok) { lay_room_ = ok; }
    bool shown() const { return shown_; }
    int64_t shown_at() const { return shown_at_; }
    int64_t first_at() const { return ar_.first_at; }
    fx from_scale() const { return from_scale_; }
    fx from_page() const { return from_page_; }
    int64_t from_at() const { return from_at_; }
    bool visible(int64_t now) const { return shown_ || !fade_.done(now); }
    bool moving(int64_t now) const { return !fade_.done(now); }
    fx progress(int64_t now) const { return fade_.at(now); }
    void set_track(const std::string& title, const std::string& artist, const std::string& album, bool bluetooth);
    bool bluetooth() const { return ar_.bluetooth; }
    const std::string& title() const { return ar_.title; }
    const std::string& artist() const { return ar_.artist; }
    const std::string& album() const { return ar_.album; }
    void set_position(std::function<int64_t()> f) { pos_ = std::move(f); }
    struct Words {
        struct Role {
            LrcRoleKind kind = LrcRoleKind::Translit;
            uint32_t at = 0, len = 0, w0 = 0, w1 = 0;
        };
        std::string text;
        std::vector<uint32_t> at;
        std::vector<int64_t> ms;
        std::vector<int32_t> end;
        std::vector<uint32_t> wat;
        std::vector<LrcWord> words;
        std::vector<uint32_t> rat;
        std::vector<Role> roles;
        std::string rtext;
        std::vector<LrcWord> rwords;
        int64_t dur = 0;
        int lines() const { return at.empty() ? 0 : (int)at.size() - 1; }
        std::string_view line(int i) const
        {
            return std::string_view(text).substr(at[(size_t)i], at[(size_t)i + 1] - at[(size_t)i]);
        }
        std::string_view role(int r) const
        {
            return std::string_view(rtext).substr(roles[(size_t)r].at, roles[(size_t)r].len);
        }
    };
    void set_words(std::shared_ptr<const Words> w) { want_words_ = std::move(w); }
    const Words* wanted_words() const { return want_words_.get(); }
    void set_position_at(std::function<int64_t(int64_t at)> f) { pos_at_ = std::move(f); }
    void set_running(std::function<bool()> f) { run_ = std::move(f); }
    void set_seeking(std::function<bool()> f) { seeking_ = std::move(f); }
    enum class Cover : uint8_t { Ready, Wait, None, Failed };
    struct Art {
        std::shared_ptr<const Image> full;
        const Image* thumb = nullptr;
        bool pending = false;
        Cover cover = Cover::Wait;
        uint64_t id = 0;
    };
    void set_art(std::function<Art()> f) { art_ = std::move(f); }
    void set_art_gen(uint32_t g) { art_gen_ = g; }
    void ask_art()
    {
        if (art_)
            art_();
    }
    uint32_t slot_waits() const { return slot_waits_; }
    uint32_t thumb_draws() const { return thumb_draws_; }
    uint32_t swaps() const { return swaps_; }
    uint64_t swap_want(int64_t now, size_t& bytes) const;
    bool slot_wanted(int64_t now) const;
    void set_swap_room(uint64_t id) { swap_room_ = id; }
    static size_t cut_bytes(int side, int w, int h, int angle, Pt dir, bool slot);
    static bool cut(const Image& src, int w, int h, int angle, Pt dir, bool slot, Image* tile,
                    std::vector<uint8_t>* cover, SpanTile* span, const std::function<bool()>& go,
                    int phases = kPhases);
    bool strips_only() const { return strips_on() && !collide_; }
    static constexpr uint16_t kMvGround = 382, kMvCardOld = kMvGround + 1, kMvCard = kMvCardOld + 1,
                              kMvEdge = kMvCard + 1, kMvLeak = kMvEdge + 1, kMvGrain = kMvLeak + 1,
                              kMvRule = kMvGrain + 1, kMvShot = kMvRule + 1, kMvLine = kMvShot + 1,
                              kMvSlots = kMvSlotMax, kMvBlur = kMvLine + kMvSlots, kMvMask = kMvBlur + 2,
                              kMvWord = kMvMask + 1, kMvGrey = kMvWord + 1, kMvPage = kMvGrey + 1,
                              kMvPages = kMvPageMax, kMvSpot = kMvPage + kMvPages, kMvGreyBlur = kMvSpot + 1,
                              kMvHalf = kMvGreyBlur + 2, kMvHalves = 2, kMvWide = kMvHalf + kMvHalves,
                              kMvEnd = kMvWide + kMvSlots;
    static_assert(kMvEnd == kMvGround + 42, "the mv layer ids end at 423");
    static constexpr int kMvTail = 3, kMvMore = 12, kMvGroundMost = 12;
    static constexpr int kMvLevels = (tok::mvBlurLevels >> kFxBits) > 2 ? tok::mvBlurLevels >> kFxBits : 2;
    static constexpr double kMvArcSag = 0.0635, kMvRuby = 0.23;
    enum class MvKind : uint8_t { Vert, Lead, Big, Small };
    struct MvLine {
        int64_t ms = 0, show = 0, hold = 0, sung = 0, reveal = 0, last = 0, still_to = INT64_MIN;
        int main = -1, sub = -1, tr = -1, ruby = -1, pair = -1, low = 0, units = 0, whole64 = 0;
        Rect home, mirror;
        MvKind kind = MvKind::Small;
        bool chorus = false, entry = false, gap = false, blank = true, cut = false, half = false, shot = false,
             bare = false, hard = false;
        int64_t carded = -1;
        MvRole role = MvRole::Count;
        int run = 0, index = -1, span = -1, part_first = -1, part_last = -1;
        uint8_t layout = 0, deck = kMvNone, part = 0, parts = 1, piece = 0, row = kMvNone;
    };
    struct MvCue {
        uint16_t ev = 0;
        int64_t from = 0, to = 0, fade = 0;
        int line = -1, run = 0, page = -1;
    };
    struct MvSpan {
        int64_t a = 0, b = 0;
    };
    struct MvBlock {
        int64_t ms = 0;
        int line = -1;
        MvKind kind = MvKind::Small;
        bool hard = false, chorus = false;
    };
    struct MvPlan {
        const MvLook* look = &mv_look(MvStyle::Classic);
        std::shared_ptr<const Words> words;
        std::vector<MvLine> lines;
        std::vector<int> of, twin;
        std::vector<std::vector<int>> runs;
        std::vector<MvCue> cues;
        std::vector<uint32_t> ev_at, ev_cue;
        std::vector<int64_t> ev_to;
        uint32_t cue_at(size_t e) const { return e < ev_at.size() ? ev_at[e] : 0; }
        uint32_t live_at(size_t e, int64_t pos) const
        {
            return (uint32_t)(std::upper_bound(ev_to.begin() + cue_at(e), ev_to.begin() + cue_at(e + 1), pos) -
                              ev_to.begin());
        }
        std::vector<MvSpan> gaps;
        std::vector<int64_t> sections;
        std::vector<uint8_t> chorus, role_cut;
        std::vector<MvBlock> blocks;
        int64_t median = 0, end = 0, titles_end = 0, titles_at = -1, page_open = 0;
        int first = -1, last = -1;
        bool dense = false, kana = false, west = false;
        fx spot = 0;
    };
    enum class MvShot : uint8_t {
        Intro, Pan, Tilt, Hold, Entry, Half, Gap, Outro, Floor, Face, Count
    };
    struct MvPose {
        fx scale = kOne, sx = 0, sy = 0, ax = 0, ay = 0, roll = 0;
    };
    struct MvWalk {
        std::vector<std::pair<int, int>> subjects, thirds;
        std::vector<double> reach;
        int64_t landed = -1;
        std::vector<int64_t> card;
        int64_t centre = 0, fill = 0, ends[2] = {0, 0};
        int found = 0;
    };
    enum class MvScene : uint8_t { Intro, White, Entry, Half, Gap, Outro, Floor, Face };
    enum class MvSnap : uint8_t { None, Line, Gap, Free };
    struct MvBeat {
        int64_t from = 0;
        fa::BeatGrid grid;
    };
    using MvBeats = std::vector<MvBeat>;
    struct MvGo {
        double z = 0, from = 1, tau = 0, rate = 0, vx = 0, vy = 0, tx = 0, ty = 0, ttau = 0, roll = 0, lean = 0,
               ltau = 0, out = 0, oz = 1, oy = 0, px = 0, py = 0;
        bool main = false;
    };
    struct MvTake {
        int64_t at = 0, end = 0;
        MvScene kind = MvScene::White;
        bool chorus = false;
        int move = 0, sign = 0, dir = 0;
        double sx = 0, sy = 0;
        int sec = -1, block = -1;
        int fell = 0;
        int64_t card = -1, least = -1;
        double ax = 0, ay = 0;
        bool anchored = false;
        double z = 0, tx = 0, ty = 0;
        bool to = false, drift = false, steady = false;
        double sr = 0, tr = 0;
        int64_t fit = 0;
        uint8_t row = kMvNone, mv = kMvNone;
        bool close = false;
        double step = 0;
        MvGo go;
        MvSnap beat = MvSnap::None;
        int64_t until = 0;
    };
    struct MvPhrase {
        uint32_t b = 0, e = 0;
        int32_t x0 = 0, x1 = 0;
    };
    static MvPlan mv_plan(const Words& w, std::vector<int32_t>& wide64, const std::vector<int32_t>& wide0,
                          const std::vector<std::vector<MvPhrase>>& phrases, const std::vector<int>& pitch,
                          const MvLook& look);
    static void mv_deal(MvPlan& p, const Words& w, const std::vector<int32_t>& wide64, bool held);
    static bool mv_split(MvPlan& p, const MvPlan& t, const Words& w, std::vector<int32_t>& wide64,
                         const std::vector<int32_t>& wide0, const std::vector<std::vector<MvPhrase>>& phrases,
                         const std::vector<int>& pitch);
    struct MvText {
        std::string_view text;
        const LrcWord* words = nullptr;
        size_t n = 0;
    };
    static MvText mv_text(const Words& w, int line);
    static MvText mv_role_text(const Words& w, int role);
    static MvText mv_sub(const Words& w, const MvLine& l);
    static void mv_group(const Words& w, MvPlan& p, int& extra);
    static bool mv_kana(const Words& w, const std::vector<MvLine>& lines);
    static void mv_runs(const Words& w, MvPlan& p);
    static void mv_decks(MvPlan& p, const std::vector<char>& up);
    static void mv_cues(MvPlan& p);
    static MvKind mv_kind(MvForm f);
    static int64_t mv_out(const MvPlan& p, int i);
    static bool mv_glitch(const MvPlan& p, int i);
    static int mv_line_at(const MvPlan& p, int64_t pos);
    struct MvExpo {
        int gain = 256, lift = 0;
    };
    static int64_t mv_on_beat(const MvBeats& b, MvSnap how, int64_t at, int64_t until);
    static MvExpo mv_expo(const MvPlan& p, const MvBeats& b, int64_t pos, int calm = 256);
    static int mv_shot_mix(const MvPlan& p, const MvBeats& b, int64_t pos, int64_t& pivot, int64_t* next = nullptr,
                           int64_t* end = nullptr);
    static int mv_open(const MvPlan& p, int64_t open, int64_t pos, int64_t landed = -1, int in = 256, int on = 256);
    static int64_t mv_card_lift(const MvPlan& p, int64_t open, int64_t landed, int64_t* lead = nullptr);
    int mv_card_in(int64_t now) const;
    int mv_card_on(int64_t now) const;
    int64_t mv_card_open(const MvPlan* p) const;
    int mv_calm(int64_t now) const;
    static void mv_box(std::vector<uint8_t>& p, int w, int h, int r);
    static std::vector<MvTake> mv_shots(const MvPlan& p, const MvWalk& w, int64_t card_open,
                                        std::vector<int8_t>& pins, const MvBeats& beats = {});
    static std::pair<int64_t, bool> mv_shot_at(const MvPlan& p, const MvSpan& s);
    static int64_t mv_gap_at(const MvPlan& p, const MvSpan& s);
    static int64_t mv_gap_until(const MvPlan& p, const MvSpan& s);
    static std::vector<std::pair<char, int64_t>> mv_events(const MvPlan& p, const MvBeats& b);
    static MvPose mv_pose(const MvPlan& p, const std::vector<MvTake>& shots, int64_t pos);
    static Xform mv_frame(const MvPose& ps, Frame* f, int side);
    static void mv_unview(const MvPose& ps, double qx, double qy, double& px, double& py);
    static void mv_toview(const MvPose& ps, double px, double py, double& qx, double& qy);
    static bool mv_reach(const std::vector<char>& busy, int h, int mid);
    static std::vector<fx> mv_sizes(bool big, size_t& nbig, size_t& cols, fx g);
    struct MvTry {
        fx z = 0, g = kOne;
        bool capped = false, column = false, near = false;
    };
    static std::vector<MvTry> mv_ladder(const MvLook& look, const MvLayout& lay, MvKind kind, bool latin, int set,
                                        bool lgc);
    struct MvReach {
        int l = 0, t = 0, r = 0, b = 0, dl = 0, dt = 0, dr = 0, db = 0;
        bool held = false;
    };
    static MvReach mv_travel(const MvLayout& lay, int p, int w, int h, int64_t moved, int lp = 0, int lw = 0,
                             int lo = 0, int ox = -1, int oy = -1, int least = 0);
    struct MvHome {
        MvTry at, r0;
        MvReach r;
        Rect box, lim;
        int w = 0, h = 0, em = 0, ex = 0, pitch = 0, rows = 0, ox = 0, oy = 0, d = 0;
        uint8_t layout = 0;
    };
    static int mv_tall(const MvLook& look, const MvLine& l, const Words& w, int32_t wide64,
                       const std::vector<int>& pitch, int* low, MvHome* f, const MvTry* at, bool r0_walk = false);
    static bool mv_home_fit(const MvLook& look, const MvLine& l, const Words& w, int32_t wide64,
                            const std::vector<int>& pitch, const MvTry* at, MvHome& f, bool r0_walk = false);
    static void mv_range(const MvReach& r, const Rect& took, const Rect& lim, int* lo, int* hi);
    static void mv_side_rank(int64_t miss, int64_t face, int64_t over, int64_t* rank);
    static Rect mv_face_box(double qx, double qy);
    static Rect mv_subject_cell(double qx, double qy);
    static bool mv_apart(const std::vector<int>& subj, int x0, int x1);
    static void mv_spot(const MvLook& look, const MvLine& l, const MvHome& f, bool mirror, int k, int n, int* at,
                        int* lo, int* hi);
    static void mv_home(const MvLook& look, MvLine& l, const Words& w, int32_t wide64, const std::vector<int>& pitch);
    static void mv_blocks(const MvLook& look, std::vector<MvLine>& lines, const Words& w,
                          const std::vector<int32_t>& wide64, const std::vector<int>& pitch);
    static std::vector<uint32_t> mv_score(const std::vector<uint32_t>& map);
    static std::array<std::pair<int, int>, 2> mv_area(const std::vector<uint32_t>& map, int peak);
    static MvWalk mv_walk(const MvMap& map, fx cg);
    static std::vector<uint32_t> mv_view(const std::vector<uint32_t>& map, const MvPose& ps);
    static void mv_stagger(const MvText& t, const MvLine& l, const std::vector<uint32_t>& bytes, bool dense,
                           std::vector<int64_t>& at, int64_t median = 0);
    void set_mv(bool on, bool known, int64_t now);
    void set_mv_style(MvStyle s) { mv_style_ = s; }
    MvStyle mv_style() const { return mv_style_; }
    bool mv() const { return mv_on_; }
    bool mv_leaves() const { return mv_down_; }
    int mv_dark(int64_t now) const { return mv_on_ ? alpha256(dark_.at(now)) : 0; }
    int dim(int64_t now) const { return mv_on_ ? 0 : alpha256(dim_.at(now)); }
    bool going() const { return go_at_ >= 0; }
    void mv_ground(std::shared_ptr<const Image> g, uint64_t key, const MvMap& map, int64_t now);
    const Image* mv_ground_image() const { return mv_g_.get(); }
    std::weak_ptr<const Image> mv_ground_ref() const { return mv_g_; }
    uint64_t mv_ground_key() const { return mv_key_; }
    int mv_ground_a(int64_t now) const;
    void mv_dip(int64_t now);
    const MvPlan* mv_planned() const { return mv_plan_.get(); }
    const MvWalk& mv_walked() const { return mv_walk_; }
    const std::vector<MvTake>& mv_live_takes() const { return mv_takes(mv_plan_); }
    const MvBeats& mv_live_beats() const { return mv_beats(mv_plan_); }
    void beat_hop(const fa::BeatHop& h);
    void beat_tick(uint32_t track, int64_t now);
    struct MvPick {
        uint32_t ink = 0, halo = 0;
        int halo_a = 0, white_a = 0;
        bool dark = false;
        double L = 0, H = 0, C = 0, lo = 0, hi = 0, contrast = 0, ring0 = 0, ring1 = 0, white0 = 0, white1 = 0;
    };
    struct MvGround {
        uint32_t rgb = 0;
        MvPick up, low;
        bool lamp = true;
    };
    struct MvMove {
        uint8_t layout = kMvNone;
        int dx = 0, dy = 0;
        MvPick pick;
    };
    struct MvLaid {
        int phrase = -1, px = 0, rows = 0;
        bool vert = false, cut = false;
        Rect ink;
        MvKind kind = MvKind::Small;
        int lead = 0;
        MvPick pick;
        std::vector<Rect> rules;
        std::vector<std::pair<int8_t, int8_t>> sides;
        int track = 0, units = 0;
        bool grouped = false, widen = false;
        Rect glyphs;
        int64_t leave = -1, lag = 0;
        uint32_t ground = 0;
        int turned = 0;
        std::vector<Rect> subs;
        Rect main;
        int ink0 = 0, ink1 = 0;
    };
    MvLaid mv_laid(int slot) const;
    int64_t mv_pos(int64_t now) const;
    MvLaid mv_card_laid() const;
    static uint32_t mv_ink(const MvLayout& lay, const MvPick& p);
    uint32_t mv_lamp_ink(bool dark) const;
    long mv_style_kb(int w, int h, MvStyle s) const;
    void mv_mix_step(int64_t now, int a = 256);
    uint16_t mv_ground_ops(Frame& f, int64_t now, uint16_t op, uint16_t end, int a = 256) const;
    uint16_t mv_open_ops(Frame& f, int64_t now, uint16_t op, uint16_t end) const;
    void mv_ops(Frame& f, int64_t now, int a, uint16_t op, uint16_t end, int tail, int from = 0) const;
    void mv_lift_ops(Frame& f, int from, int n, int w, int grey, bool ground) const;
    void mv_rest_ops(Frame& f, int64_t now, int64_t t0, uint16_t op) const;
    void mv_probe(int64_t now, int tail);
    bool mv_owes(int64_t now) const;
    void mv_sheet(const Frame& in, Frame& out, int64_t now, uint16_t layer);
    bool mv_layer(uint16_t id, LayerRef& r) const;
    static int mv_w();
    static int mv_h();
    using StripBuffers = std::vector<StripPlaces::Buffer>;
    struct StripSlice {
        int id = -1, buffer = 0, w = 0, h = 0, y0 = 0, stride = 0;
        Rect at;
        bool turned = false, edge = false, later = false;
        const uint8_t* cov = nullptr;
        const Pix* px = nullptr;
    };
    void set_strips(StripBuffers in);
    bool strips_on() const { return !strips_in_.empty(); }
    void strips_open();
    void strips_step(int64_t now, uint32_t done);
    bool strips_rest(int64_t now, int64_t next) const;
    void strips_lost(int buffer);
    void strips_shut(int buffer, bool shut);
    bool strips_owed() const;
    bool strip_next(StripSlice& s, int64_t now, bool later) const;
    void strip_sent(int id, int y1);
    bool strip_copying(int& id, int& buffer, Rect& at) const;
    void strip_whole(int id, int64_t now);
    void strips_shown(uint32_t seq);
    void scene_ops(Frame& f, int64_t now, uint16_t first, uint16_t end, uint16_t layer, int fade = 256);
    bool lane_quads(uint16_t id, RetainedOps& out) const;
    bool lane_paint(uint16_t id, Canvas& c);
    bool ground_waits() const { return waits_; }
    uint32_t ground_due() const { return waits_ ? wait_gen_ : 0; }
    uint32_t ground_was() const { return waits_ && was_ ? was_gen_ : 0; }
    void ground_in(int64_t now, bool rise = false);
    void fade_hold(int64_t now);
    void fade_later(int64_t d)
    {
        fade_.start += d;
        hide_at_ += hide_at_ >= 0 ? d : 0;
    }
    int ground_slot(uint32_t gen) const { return slots_[1] == gen; }
    const Image* slot_image(int slot, uint32_t& gen) const;
#ifndef FD_ALSA
    struct SceneRow {
        size_t held = 0, send = 0, first = 0;
        int pieces = 0, quads = 0, frame = 0, lost = 0, late = 0, with = -1;
        int64_t at = 0;
        std::string sample;
        const char* lane = "";
        std::vector<const char*> half, forced;
    };
    struct SceneLost {
        int scene = 0, next = -1;
        int64_t at = 0;
        const char* lane = "";
        int px = 0, w = 0, h = 0;
        std::string sample;
    };
    struct SceneCensus {
        SceneRow of[kTemplates], all, pair;
        int worst = 0, scenes = 0, worded = 0, pairs = 0;
        size_t room = 0, clean = 0;
        std::vector<SceneLost> lost;
    };
    static std::string scene_census(Fonts& fonts, const StripBuffers& buffers, int64_t tick,
                                    SceneCensus& out);
#endif
    void set_seed(uint32_t s) { seed_ = s; }
    void set_freed(std::function<void()> f) { freed_ = std::move(f); }
    void set_charge(std::shared_ptr<std::atomic<uint32_t>> c) { charge_ = std::move(c); }
    void set_room(std::function<void()> f) { room_ = std::move(f); }
    uint32_t seed() const { return seed_; }
    void track_start(int64_t now, bool local = false);
    void skip(int64_t now, int64_t window);
    bool cut_pending() const { return cut_due_ >= 0; }
    int64_t key_until() const { return key_until_; }
    int64_t skip_delay(int64_t now) const { return skip_end_ > now ? skip_end_ - now : 0; }
    void np_ready(int64_t now);
    bool np_shown(int64_t now) const;
    enum class Leg : uint8_t { Content, Back, Rings, Next, Lines };
    NpParts np_parts(int64_t now) const;
    static NpParts t16_parts(int64_t e);
    static fx t16_scale(int64_t e);
    static fx t16_page(int64_t e);
    static int leg(Leg g, int64_t e);
    static int64_t legs_ms();
    static int64_t legs_first();
    static int64_t lit_for(int content);
    static NpParts wake_parts(int64_t e);
    static int64_t draw_gap(std::mt19937& rng);
    int64_t np_zoom() const;
    int64_t black_end(int64_t now, int& skips);
    void set_ground(const std::shared_ptr<const Backdrop>& b);
    void set_ground_shaded(const std::shared_ptr<const Image>& f);
    void set_ground_frame(const std::shared_ptr<const Image>& f);
    void pin_next(int scene) { pin_ = scene; }
    void set_walk(bool on)
    {
        walk_ = on;
        walk_at_ = 0;
    }
    void set_collide(bool on, std::function<void(const char*, bool)> say = {},
                     std::function<const char*()> ground = {});
    bool collide() const { return collide_ != nullptr; }
    void step(int64_t now);
    void ask(int64_t now);
    void render(Canvas& c, int64_t now, Rect r = kScreen);
    void drew(int64_t now);
    void set_half(bool on) { half_ = on; }
    Rect damage(int64_t now) const;
    bool stale(int64_t now, bool pan = true) const;
    bool gate(int64_t now) const;
    bool half() const { return half_; }
    bool changing(int64_t now) const;
    bool drifting(int64_t now) const;
    int64_t wake_at(int64_t now) const;
    int64_t wait_at(int64_t now) const;
    int64_t event_at(int64_t now) const;
    int64_t drift_at(int64_t now) const;
    void invalidate() { full_ = true; }
    static constexpr bool kKeeps = !kQuadDim && !board::kFbFlip && PanelTiles::kCols <= 64;
    const PanelTiles* sent() const { return kept_ && kept_->part ? &kept_->sent : nullptr; }
    void redrawn()
    {
        if (kept_)
            kept_->on = kept_->part = false;
    }
    Stage stage(int64_t now) const;
    int scene() const { return ar_.scene; }
    int64_t scene_at() const { return ar_.scene_at; }
    int64_t scene_end() const;
    int64_t whoosh_end() const;
    int64_t next_at() const;
    bool lay_waits(int64_t now, int64_t lead = kLayLeadMs) const;
    int64_t start_at() const { return start_at_; }
    int64_t light_at() const { return light_at_; }
    int64_t out_at() const;
    void shot_scene(int scene, int64_t first_ink);
    void shot_tiles(int64_t until) { tile_hold_ = until; }
    int lanes() const { return (int)ar_.lanes.size(); }
    bool has(int i) const { return i >= 0 && i < (int)ar_.lanes.size(); }
    int64_t ask_from() const { return ask_from_; }
    const Spec& lane_spec(int i) const { return has(i) ? *ar_.lanes[(size_t)i].spec : kNoSpec; }
    bool lane_live(int i, int64_t now) const { return has(i) && lane_in(ar_.lanes[(size_t)i], now); }
    const std::string& lane_text(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.s : kNoText; }
    int period(int i) const { return has(i) ? ar_.lanes[(size_t)i].period : 0; }
    int count(int i) const { return has(i) ? ar_.lanes[(size_t)i].count : 0; }
    Rect ink(int i) const
    {
        return has(i) ? Rect{ar_.lanes[(size_t)i].t.ink0, ar_.lanes[(size_t)i].t.top, ar_.lanes[(size_t)i].t.ink1,
                             ar_.lanes[(size_t)i].t.bottom}
                      : Rect{};
    }
    int ink_top64(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.top64 : 0; }
    int ink_bottom64(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.bottom64 : 0; }
    int ink0_64(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.ink0_64 : 0; }
    int ink1_64(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.ink1_64 : 0; }
    int64_t lane_out(int i) const { return has(i) ? ar_.lanes[(size_t)i].out : -1; }
    int64_t lane_t0(int i) const { return has(i) ? ar_.lanes[(size_t)i].t0 - ar_.scene_at : 0; }
    int64_t lane_hold(int i) const;
    int64_t lane_latest(int i) const { return has(i) ? latest(ar_.lanes[(size_t)i]) - ar_.scene_at : 0; }
    int64_t lane_across(int i) const { return has(i) ? ar_.lanes[(size_t)i].across : 0; }
    bool lane_cjk(int i) const;
    TextStyle lane_style(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.st : TextStyle{}; }
    void copy_range(int i, int64_t now, int& c0, int& c1) const;
    bool lane_spans(int y, int k, std::vector<std::pair<int64_t, int64_t>>& ys,
                    std::vector<std::pair<int64_t, int64_t>>& ks) const;
    int copy_glyphs(int i, int c, int& g0, int& g1) const;
    void glyph_quads(int i, int64_t now, std::vector<Quad>& out) const;
    int cross_left() const { return ar_.cross_left; }
    const std::vector<Cross>& crosses() const { return ar_.crosses; }
    int pieces(int i) const;
    int pack_passes() const { return ar_.pack_passes; }
    Break lane_break(int i) const;
    bool lane_boundary(int i, int at, bool word) const
    {
        return has(i) && boundary(ar_.lanes[(size_t)i], ar_.lanes[(size_t)i].t.g, ar_.lanes[(size_t)i].t.cut, at, word);
    }
    int64_t copy_off(int i, int c) const { return has(i) ? lane_copy_off(ar_.lanes[(size_t)i], c) : 0; }
    bool lane_spans(int y, int k, Spans& out) const;
    bool try_break(int i, int copy, int add);
    void undo_break(int i);
    bool hold_capped(int i) const { return has(i) && ar_.lanes[(size_t)i].capped; }
    bool lane_unfit(int i) const { return has(i) && ar_.lanes[(size_t)i].unfit; }
    int64_t lane_bound(int i) const { return has(i) ? bound(ar_.lanes[(size_t)i]) : -1; }
    bool words() const { return ar_.worded && !ar_.lanes.empty(); }
    int lane_word(int i, int part) const
    {
        return has(i) && part >= 0 && part < 2 ? ar_.lanes[(size_t)i].w[part].line : -1;
    }
    uint32_t word_shapes() const { return ar_.word_shapes; }
    size_t lane_bytes(int i) const;
    size_t words_bytes() const;
    int lane_glyphs(int i) const { return has(i) ? (int)ar_.lanes[(size_t)i].t.g.size() : 0; }
    uint32_t lane_glyph_cp(int i, int g) const;
    int lane_cut(int i) const { return has(i) ? ar_.lanes[(size_t)i].t.cut : 0; }
    Rect lane_glyph_box(int i, int g) const;
    int pieces_drawn(int i) const;
    void set_trim(bool on) { trim_ = on; }
    void set_cjk(bool on) { cjk_ = on; }
    static bool time_lane(const Spec& sp) { return sp.src == Src::Time && sp.src2 == Src::None; }
    void seams_to(Saver& o) const
    {
        o.trim_ = trim_;
        o.cjk_ = cjk_;
    }
    void render_lane(Canvas& c, int i, int64_t now, Rect r);
    int lane_alpha(int i, int64_t now) const { return has(i) ? alpha(ar_.lanes[(size_t)i], now) : 0; }
    Pt pen(int i, int64_t now) const;
    Pt drawn_pen(int i) const { return has(i) ? ar_.lanes[(size_t)i].drawn : Pt{kNoPen, kNoPen}; }
    Pt fine_pen(int i, int64_t now) const { return has(i) ? fine_of(ar_.lanes[(size_t)i], now) : Pt{kNoPen, kNoPen}; }
    int phase(int i, int64_t now) const;
    int phase_code(int i, int j) const;
    bool tile_ready(int i) const { return has(i) && tile_of(ar_.lanes[(size_t)i]); }
    const Image* tile_image(int i, int phase, const uint8_t** cov) const;
    size_t lane_tile_bytes(int i) const;
    struct RasterView {
        uint64_t key = 0;
        const GlyphRaster* r = nullptr;
    };
    void raster_views(std::vector<RasterView>& out) const;
    uint32_t tile_syncs() const { return tile_sync_; }
    uint32_t tile_lates() const { return tile_late_; }
    uint32_t tile_caps() const { return tile_caps_; }
    uint32_t tile_nofits() const { return tile_nofits_; }
    uint32_t tile_noarts() const { return tile_noarts_; }
    uint32_t tile_behinds() const { return tile_behinds_; }
    static uint32_t tile_drops() { return tile_drops_.load(); }
    bool phases_ready(int i, int64_t at);
    int pen(Layer l, int64_t now) const { return pen((int)l, now).x; }
    int drawn_pen(Layer l) const { return drawn_pen((int)l).x; }
    Rect band(int i) const;
    Rect band(Layer l) const { return band((int)l); }
    size_t window_bytes() const;
    size_t tile_bytes() const;
    void mem_regions(std::vector<MemRegion>& out) const;
    uint32_t sync_rasters() const { return sync_rasters_; }
    uint32_t cell_misses() const { return cell_misses_; }
    uint32_t ground_builds() const { return builds_; }
    uint32_t time_lays() const { return time_lays_; }
    uint32_t occupy_calls() const { return occupy_calls_; }
    uint32_t occupy_copies() const { return occupy_copies_; }
    int grounds() const { return !!ground_ + !!whole_ + !!frame_; }
    size_t spare_bytes() const { return spare_ ? spare_->mem.size() * sizeof(Pix) : 0; }
    template <class T> bool latched(const std::shared_ptr<const T>& b) const
    {
        return (ground_ || whole_) && b && !latched_.owner_before(b) && !b.owner_before(latched_);
    }
    bool latched_frame(const std::shared_ptr<const Image>& f) const
    {
        return frame_ && f && !frame_.owner_before(f) && !f.owner_before(frame_);
    }
    const Image* laid_frame() const { return frame_.get(); }
    const std::shared_ptr<const Image>& frame_ref() const { return frame_; }
    uint32_t early_ground(const std::shared_ptr<const Image>& g);
    void mv_halves(const std::shared_ptr<const Image>& soon);
    uint32_t mv_half_ver() const { return mv_g_ || mv_soon_ ? mv_half_ver_ : 0; }
    void mv_ground_in(bool in) { mv_in_ = in; }
    bool mv_ground_shown() const { return mv_g_ && mv_in_; }
    void mv_swap_end(int64_t now);
    bool runs(int64_t now) const;
    const Image* laid_ground() const { return ground_ ? ground_.get() : whole_ ? whole_.get() : frame_.get(); }
    bool holds() const
    {
        return ground_ || whole_ || frame_ || mv_g_ || !window_.empty() || tile_bytes() || mv_bytes();
    }
    size_t mv_bytes() const;
    size_t mv_text_bytes() const;
    static size_t mv_section_of(const MvPlan& p, int64_t ms);
    static int64_t mv_section_end(const MvPlan& p, const MvBeats& b, size_t j);
    uint32_t mv_drops() const { return mv_drop_; }
    uint32_t mv_fx_drops() const { return mv_fx_drop_; }
    int mv_ops_peak() const { return mv_ops_peak_; }
    int mv_ops_least() const { return mv_ops_least_; }
    uint32_t mv_ground_gen() const { return mv_gen_; }

private:
    struct G {
        uint16_t face = 0;
        uint32_t gid = 0;
        int ox = 0, oy = 0;
        Rect box;
        uint32_t byte = 0;
    };
    struct Text {
        std::string s;
        TextStyle st;
        std::vector<G> g;
        int ink0 = 0, ink1 = 0, top = 0, bottom = 0;
        int cut = 0, ink1a = 0, ink0b = 0, tm0 = 0, tm1 = 0;
        int top64 = 0, bottom64 = 0, cap64 = 0, foot[2] = {INT32_MAX, INT32_MAX}, foot64[2] = {INT32_MAX, INT32_MAX};
        int ink0_64 = 0, ink1_64 = 0;
        bool timed = false, two = false;
    };
    struct Span {
        uint32_t b0 = 0, b1 = UINT32_MAX;
    };
    struct Seg {
        int64_t a = 0, b = 0;
    };
    struct PairLog {
        int y = 0, k = 0;
        char kind = 0;
        double v = 0;
    };
    struct Need {
        int k = 0, kind = 0;
        double ry0 = 0, ry1 = 0, rk0 = 0, rk1 = 0, ryv0 = 0, ryv1 = 0, rkv0 = 0, rkv1 = 0;
        bool touch = false;
    };
    struct Box {
        double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
    };
    struct Knot {
        int64_t t = 0;
        double p = 0;
    };
    struct Ink {
        double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
        int64_t on = 0, off = 0;
        int copy = 0, g = -1;
    };
    struct Path {
        std::vector<Knot> run;
        std::vector<Ink> box, copy;
        std::vector<uint32_t> up, down;
        double v = 0, b0 = 0, b1 = 0;
        int64_t out = 0;
        int dir = 1;
        bool live = false;
    };
    struct Letter {
        int copy = 0, g = -1;
        std::vector<int64_t>* way = nullptr;
        int fresh = 0;
    };
    enum Judge { kMeet, kCross, kTouch, kJudges };
    struct Clash {
        Judge by = kMeet;
        int yc = 0, yg = -1, kc = 0, kg = -1;
        int64_t at = -1, t0 = 0;
        bool set() const { return at >= 0; }
        bool same(const Clash& o) const { return yc == o.yc && yg == o.yg && kc == o.kc && kg == o.kg; }
    };
    struct Clashes {
        static constexpr int kLanes = 8, kDeep = 3, kLeave = 4;
        Clash last[kLanes][kLanes][kJudges][kDeep];
        std::vector<int64_t> way[kLanes];
        std::vector<std::pair<int, Clash>> leave[kLanes];
    };
    struct Still {
        Path path;
        Clash of;
    };
    using Stills = std::array<Still, Clashes::kDeep>;
    struct Touch;
    struct Met {
        double hk = 1e18, kh = 1e18, sym = 1e18;
        int64_t at = -1;
        int low = -1;
        bool capped = false;
    };
    struct Bare {
        Rect box;
        int face = -1;
        uint32_t gid = 0;
        bool mark = false;
    };
    struct Cell {
        Box box;
        int own[10] = {};
        int cell = 0;
        bool ok = false;
    };
    struct Head {
        int64_t gen = -1;
        double w = 0, r0 = 0, r1 = 0;
    };
    struct Probe {
        bool capped = false, whoosh = false;
        double least = 1e18;
        int64_t least_at = -1;
    };
    struct Charge {
        std::shared_ptr<std::atomic<uint32_t>> c;
        uint32_t n = 0;

        Charge() = default;
        Charge(const Charge&) = delete;
        Charge& operator=(const Charge&) = delete;
        Charge(Charge&& o) noexcept : c(std::move(o.c)), n(std::exchange(o.n, 0)) {}
        Charge& operator=(Charge&& o) noexcept
        {
            if (this != &o) {
                set(0);
                c = std::move(o.c);
                n = std::exchange(o.n, 0);
            }
            return *this;
        }
        ~Charge() { set(0); }
        void bind(const std::shared_ptr<std::atomic<uint32_t>>& p)
        {
            set(0);
            c = p;
        }
        void set(size_t v)
        {
            uint32_t m = c ? (uint32_t)std::min<size_t>(v, UINT32_MAX) : 0;
            if (m > n)
                c->fetch_add(m - n, std::memory_order_relaxed);
            else if (m < n)
                c->fetch_sub(n - m, std::memory_order_relaxed);
            if constexpr (board::kMem.ledger)
                if (m != n)
                    mem::shift(c.get(), n, m);
            n = m;
        }
    };
    struct Rows {
        int xoff = 0, yoff = 0;
        std::vector<std::pair<int16_t, int16_t>> at;
    };
    struct Held {
        uint16_t face = 0;
        uint32_t gid = 0;
        int px = 0, angle = 0;
        GlyphRaster r;
        bool ready = false, posted = false;
        uint32_t mark = 0, asked = 0, took = 0;
        int phase = 0;
        Charge charge;
    };
    struct Later {
        uint16_t face = 0;
        uint32_t gid = 0;
        int px = 0, angle = 0, code = 0;
    };
    struct TileJob {
        std::shared_ptr<const Image> art;
        bool slot = false;
        size_t bytes = 0;
        int w = 0, h = 0, angle = 0;
        Pt dir;
        Image tile[kPhases];
        std::vector<uint8_t> cover[kPhases];
        SpanTile span[kPhases];
        Charge charge;
        bool settled = false;
        uint32_t no = 0;
        Image flat;
        std::atomic<bool> done{false}, built{false};
    };
    struct Drop {
        int n = 0;
        bool ink = false;
        int lo = 0, hi = 0, y0 = 0, y1 = 0, f0 = 0, f1 = 0, c1 = 0;
    };
    struct Verse {
        int line = -1;
        std::string s;
        bool shaped = false, led = false, laid = false, paired = false;
        GlyphRun run;
        std::vector<Rect> box;
        std::vector<int> cell;
        int cell_w64 = 0;
        Rect lead;
        int lead64 = 0;
        Drop drop;
    };
    struct Lane {
        const Spec* spec = nullptr;
        Text t;
        std::string time, ahead_time;
        std::vector<G> ahead;
        Pt rest, dir;
        int64_t t0 = 0, u0 = 0, umin = 0, umax = 0, out = 0;
        int period = 0, count = 0;
        bool skip = false, first = false, took = false, art_wait = false, gone = false, arranged = false;
        int64_t on_from = -1, asked_at = -1, waited_at = -1;
        uint32_t asked_gen = 0, lane_gen = 0, text_no = 0;
        int behind = -1;
        std::shared_ptr<TileJob> job, swap;
        Pt drawn{kNoPen, kNoPen}, drawn_f{kNoPen, kNoPen};
        int drawn_a = -1;
        Rect drawn_r;
        int64_t across = 0, ox = 0, oy = 0;
        bool half = false, two = false;
        int ahead_cut = 0, grow = 0;
        bool capped = false, unfit = false, probed = false, probe_hit = false, cross_cap = false, cap_told = false,
             behind_told = false;
        Span span[2];
        Blocker block;
        Verse w[2];
        bool pieced = false;
        int brk_copy = 0, brk_by = -1;
        int64_t brk_edge = 0, brk_start = 0;
        bool nofit = false, aside = false;
        int nofit_by = -1;
        uint8_t slots = 0, stuck = 0, rows = 0, bare = 0, small = 0, spent = 0, late = 0, fresh = 0, caps = 0, said = 0;
        int64_t walk = 0;
        int marks = 0, hidden = 0, sunk = 0;
        int64_t line = 0;
        bool missed = false;
        uint8_t rung = 0;
        const Spec* sized = nullptr;
    };
    struct Arranged {
        std::vector<Lane> lanes;
        std::vector<Cross> crosses;
        int cross_left = 0, pack_passes = 0;
        int64_t step_at = -1;
        std::string title, artist, album;
        bool bluetooth = false;
        std::shared_ptr<const Words> words;
        int start = -1;
        int64_t start_pos = -1;
        uint32_t word_shapes = 0;
        bool worded = false;
        std::mt19937 rng;
        int scene = E;
        uint32_t serial = 0;
        int64_t scene_at = 0, gap = 0, wdelay = 0;
        bool latch_due = false, gone = false;
        int64_t asked_at = -1, first_at = -1;
        int64_t read_p = -1, read_at = 0;
        bool read = false, read_run = false;
        bool finer = false, eased = false, tried = false;
        int over = 0;
        uint32_t late_caps = 0;
    };
    struct Lead {
        Arranged ar;
        int pin = -1, pin_from = -1, walk_at = 0;
        bool walk = false;
        uint8_t seams = 0;
        uint32_t seed = 0, faces = 0;
        int64_t at = -1;
    };
    struct Search;
    struct Enough {};
    void seek(int64_t at, std::function<void(Saver&)> f);
    void run(Search& q, int64_t ns);
    bool search_holds() const;
    void drop_search(const char* why);
    static void reap(std::unique_ptr<Search> q, const char* why, bool aside);
    void say_search(const Search& q, int64_t at) const;
    void seek_words(int64_t at);
    void warm_end();
    bool next_scene(bool other, int64_t at, int64_t now);
    bool take(int64_t at, int64_t now);
    void move_by(int64_t by);
    bool time_fits(const Arranged& a, int64_t at) const;
    static bool grows(int64_t p, int64_t len);
    void look() const;
    void pause() const;
    void toil(size_t n) const
    {
        toil_ += (int64_t)n;
        if (toil_ >= kLookToil)
            pause();
    }
    void spend(int64_t n) const
    {
        pair_steps_ += n;
        if (pair_steps_ >= look_at_)
            look();
    }
    const char* lead_off(const Lead& d, int64_t at, int64_t& from) const;
    uint8_t seams() const { return (uint8_t)(trim_ | cjk_ << 1); }
    static size_t bytes_of(const Lane& l);
    struct Hit {
        int a = -1, b = -1, pa = 0, pb = 0, side = -1;
        bool copies = false, ink = false, accent = false, small = false, met = false, key = false, unfit = false,
             design = false;
        int frames = 0;
        int64_t first = 0, at = 0, last = -1;
        double area = -1, cur = -1, w = 0, h = 0, x = 0, y = 0;
        Box box, ga, gb;
        char wa[320] = {}, wb[320] = {};
    };
    struct Collide {
        struct Run {
            size_t s = 0, e = 0;
            Box bb;
        };
        struct Mark {
            int hit = -1, lane = -1;
            Box box;
            bool ink = false, accent = false;
            Rect r;
        };
        struct Label {
            Rect r;
            bool shown = false;
            char text[96] = {};
        };
        struct Near {
            double least = -1;
            int64_t at = 0;
            bool wide = false;
        };
        static constexpr int kMarks = 128, kLabels = 4;
        static constexpr double kNearReach = 32;
        std::function<void(const char*, bool)> say;
        std::function<const char*()> ground;
        const char* laid = "bg";
        int64_t last = -1;
        int judged = 0, hit = 0, syncs = 0, missing = 0, wait = 0;
        std::vector<Hit> hits;
        std::vector<std::vector<Box>> box;
        std::vector<std::vector<Quad>> quad;
        std::vector<Box> kb, ia, ib, sa, sb;
        std::vector<Quad> kq;
        std::vector<Run> ga, gb;
        std::vector<Near> near;
        std::vector<uint8_t> rows;
        std::vector<size_t> order;
        Mark marks[kMarks];
        Label labels[kLabels];
        int nmarks = 0, lost = 0, nlabels = 0;
        int64_t drawn = -1;
    };
    void collide_judge(int64_t now);
    void collide_draw(Canvas& c, int64_t now);
    void collide_box(Canvas& c, int angle, int64_t ox, int64_t oy, const Box& b, double grow, uint32_t rgb, int a,
                     bool keep);
    Rect collide_bar(int side, const Box& b) const;
    void collide_frame();
    void collide_drawn(const Lane& l, int64_t now, std::vector<Box>& b, std::vector<Quad>& q);
    void collide_words(size_t i, const Quad& q, char* out, size_t n) const;
    void collide_flush();
    static void ink_map(const G& g, const Rows& r, const Box& b, double u0, double u1, double v0, double v1, int sx,
                        int sy, double& x0, double& x1, double& y0, double& y1, int& j0, int& j1);
    static bool ink_scan(const Rows& r, int j0, int j1, double x0, double x1);
    void lay(Lane& l);
    void lay_name(Lane& l);
    void reshape(Lane& l, int part);
    bool pair_cells(const GlyphRun& pv, const GlyphRun& pp, const GlyphRun& run, uint32_t base, std::vector<int>& cell,
                    int& w64);
    std::string src_text(const Lane& l, int part, const std::string& time) const;
    const std::string& src_ref(const Lane& l, int part) const;
    int compose(const Lane& l, const std::string& time, Text& t);
    void place(Lane& l);
    void begin(int scene, int64_t at, bool first, int64_t now);
    void lay_scene(int64_t now);
    void lay_again(int64_t now);
    void lay_round();
    void lay_finer();
    bool easy() const;
    bool ease();
    static bool sinks(const Lane& l);
    void rewind();
    void keep_best();
    static bool lost(const Lane& l);
    int unplaced() const;
    static const Spec* own_spec(const Lane& l);
    int giant_of(size_t y, bool row) const;
    bool smaller_lanes();
    static const Spec& full_spec(const Lane& l);
    static bool text_lost(const Arranged& a);
    bool overlaps() const;
    std::vector<int> downs_from() const;
    bool lay_down(int k, const std::vector<int>& from);
    int lay_safe();
    bool lay_yielding(bool best, int safe);
    bool takeable() const { return best_ && !safe_owed_; }
    int64_t pos_read() const { return ar_.read ? ar_.read_p : pos_ ? pos_() : -1; }
    void assign();
    int start_line(const Words& w, int64_t p) const;
    std::shared_ptr<const TextLayout> verse_lay(const Verse& w, const TextStyle& st);
    bool shape_word(Verse& w, const Spec& sp, int part, std::string s, int line);
    int ink_len(const Verse& w, const TextStyle& st, uint32_t b0, uint32_t b1);
    bool ink_run(const GlyphRun& r, int px);
    std::string initial(const std::string& s, const TextStyle& st);
    uint32_t break_at(const Verse& w, const TextStyle& st, uint32_t b0, uint32_t b1, bool head,
                      const std::function<bool(uint32_t)>& fits);
    void fit();
    bool piece_cut(Lane& l);
    int64_t second_at(const Lane& l) const;
    void again();
    void cull(Lane& l);
    void reword(int64_t now);
    void arrange(int64_t from);
    void pack(int64_t from);
    void walk(int64_t from);
    int64_t cap_top(const Lane& l) const;
    void ink_rel(const Lane& l, double& r0, double& r1) const;
    double pen_n(const Lane& l) const;
    double guard_room(const Lane& l, double b0, double b1, int dir) const;
    int64_t cross_move(int y, int64_t from, const std::function<int64_t()>& at);
    bool strip(const Lane& y, const Lane& k, double y0, double y1, double k0, double k1, Need& v) const;
    int64_t near_hold(int y, const std::vector<Need>& v, int64_t cap, bool& capped);
    void say_short(int64_t from);
    void say_caps(int64_t from) const;
    bool short_by(size_t i, size_t j, int64_t from) const;
    bool nofit(size_t i, int64_t from, int& by) const;
    bool keeps(size_t x, size_t z, int64_t ax, int64_t az, int64_t from) const;
    int64_t skip_wait(int64_t now, int64_t cap);
    void tile_wait(int y, int64_t now, bool whole = true);
    bool tile_due(const Lane& Y, int64_t now, bool& fresh) const;
    int64_t tile_at(size_t i, int64_t now) const;
    void tile_seek(int64_t now);
    bool tile_take(size_t y, int64_t now);
    void say_tile(const Lane& l, int64_t was, int64_t steps, int64_t ns, const char* how) const;
    void lay_times(int64_t now);
    void note_pair(int y, int k, char kind, double v);
    bool apart_ok(int y, const Need& n, Probe* pr) const;
    void path_of(const Lane& l, Path& p, bool bare = false, double small = 0, Letter* only = nullptr) const;
    void letter_path(int i, int copy, int g, bool bare, double small, Path& p);
    bool letters_meet(const Lane& y, const Path& py, const Lane& k, const Path& pk, bool along, int64_t a, int64_t b,
                      int64_t lo, int64_t& at);
    void keep_clash(int y, int k, const Clash& c);
    int64_t clash_path(int y, const Need& n, Still* still);
    int64_t clash_touch(int y, const Need& n);
    bool clash_again(int y, const Need& n, Still* still, int64_t& at);
    int leave_clash(int y);
    static void order(Path& p);
    std::shared_ptr<const Path> path_at(const Lane& l, bool bare = false, double small = 0) const;
    bool ink_of(const Lane& l, const std::vector<G>& v, size_t k, bool bare, double small, Box& b) const;
    double small_of(const Lane& l, int k) const;
    const Bare& bare_of(const Lane& l, size_t k) const;
    bool over_mark(const Lane& l, size_t k) const;
    void read_marks(Lane& l) const;
    int64_t slot_of(const Lane& l) const;
    Rect bare_box(const Lane& l, const std::vector<G>& v, size_t k) const;
    Rect small_box(const Lane& l, size_t k, bool bare, double small) const;
    bool out_wait(int y, bool& capped, bool say);
    int64_t whoosh_hold(int y, const std::vector<Need>& v, int64_t cap, bool& capped);
    bool tile_gap(int y, int k, int64_t from, bool& capped);
    bool self_gap(int y, const std::vector<Need>& v, bool& capped);
    Met pair_met(const Lane& y, const Path& py, const Path& pk, double under = -1e18) const;
    double cross_least(const Lane& y, const Path& py, const Lane& k, const Path& pk, double stop, int64_t& at,
                       bool& capped, int64_t lo = INT64_MIN) const;
    void schedule(int64_t from);
    bool hold(int y, std::vector<Need>& v, int64_t from, bool probe = false);
    template <class F> auto chained(int c, F&& f)
    {
        int64_t s = pair_steps_;
        auto r = f();
        chain_[c] += pair_steps_ - s;
        return r;
    }
    int64_t settle(int y, const std::vector<Need>& v, int64_t cap, bool glyphs, Probe* pr = nullptr,
                   std::unordered_map<uint64_t, bool>* seen = nullptr, bool least = false);
    Blocker blame(int y, const std::vector<Need>& v);
    bool touches_ok(int y, const Need& n, Probe* pr = nullptr) const;
    std::vector<int64_t> verdict_key(int y, const Need& nd, bool window = true) const;
    bool base_touch(int y, const Need& n, Probe* pr = nullptr) const;
    std::vector<Seg> touch_times(int y, const Need& n) const;
    bool touch_at(const Touch& c, const Box& p, const Quad& qp, const Box& q, const Quad& qq, bool& shared) const;
    bool inked(const Lane& l, const Quad& q, const Box& b, double u0, double u1, double v0, double v1, int sx,
               int sy) const;
    const Rows& rows_of(const Lane& l, const G& g) const;
    void spans_of(int y, const Need& n, std::vector<Seg>& ys, std::vector<Seg>& ks) const;
    static void clip_out(std::vector<Seg>& v, int64_t out);
    double cross_gap(bool touch = false) const;
    bool region(const Lane& a, const Lane& b, Need& v) const;
    void runs_of(const Lane& l, int c, double v0, double v1, std::vector<std::pair<double, double>>& out) const;
    void occupy(const Lane& l, double r0, double r1, double v0, double v1, double gap, std::vector<Seg>& out) const;
    bool copy_occupy(const Lane& l, int c, double r0, double r1, double v0, double v1, double gap,
                     std::vector<std::pair<double, double>>& runs, std::vector<Seg>& out) const;
    int64_t lane_copy_off(const Lane& l, int c) const;
    void lane_copy_range(const Lane& l, int64_t t, int& c0, int& c1) const;
    int64_t break_edge(const Lane& l, int copy) const;
    int64_t brk_add(const Lane& l) const;
    void carry_break(Lane& l, int copy, int64_t edge, int64_t start);
    void glyph_span(const Lane& l, int k, int& x0, int& x1) const;
    void window(const Lane& l, int64_t& a, int64_t& b) const;
    void extent(const Lane& l, int c, double& e0, double& e1) const;
    int64_t reach(const Lane& l, double target, bool strict, bool whoosh = false) const;
    int64_t bound(const Lane& l) const;
    int64_t hold_cap(const Lane& l, int64_t at) const;
    bool trails(const Lane& l) const;
    int64_t leave_at(const Lane& l) const;
    int64_t start_room(const Lane& l) const;
    int64_t latest(const Lane& l) const;
    int anchor() const;
    bool boundary(const Lane& l, const std::vector<G>& g, int cut, int at, bool word) const;
    void boxes(const Lane& l, int64_t t, int angle, int64_t ox, int64_t oy, std::vector<Box>& out,
               std::vector<Quad>& q, const Letter* only = nullptr) const;
    void quads_of(const Lane& l, int64_t now, std::vector<Quad>& out, const Letter* only = nullptr) const;
    void glyphs_of(const Lane& l, int c, const std::vector<G>& v, size_t& g0, size_t& g1) const;
    static constexpr int kStripPrice = 150, kStripLong = 4, kStripJobs = 2, kStripProbes = 4;
    static constexpr fx kStripTwice = 52 * kOne;
    static constexpr int64_t kStripAheadMs = 500, kStripEarlyMs = 400, kStripRestMs = 50;
    struct Strip {
        size_t g0 = 0, g1 = 0;
        Rect ink;
        int w = 0, h = 0;
    };
    struct StripSet {
        const std::vector<G>* g = nullptr;
        std::vector<Strip> of[2];
        std::vector<int> at[2];
        std::vector<uint8_t> on[2], kept;
    };
    struct StripLane {
        size_t lane = 0;
        StripSet text, time, next;
        bool half = false, last = false, twice = false;
    };
    struct StripSpan {
        int c0 = 0, c1 = -1;
        int64_t lo = 0, hi = 0;
    };
    static bool cut_strips(const std::vector<G>& g, size_t g0, size_t g1, int zoom, const StripBuffers& in,
                           std::vector<Strip>& out);
    bool lane_strips(StripLane& k, const StripBuffers& in) const;
    StripSpan strip_span(const Lane& l, int64_t a, int64_t b) const;
    int strip_copies(const Lane& l, const std::vector<G>& v, const Strip& p, const StripSpan& at) const;
    int strip_moment(const StripLane& k, StripSet& s, int64_t t);
    enum class StripOf : uint8_t { Text, Time, Tile, Mv };
    struct StripName {
        uint64_t what = 0;
        uint32_t serial = 0;
        uint16_t lane = 0, at = 0;
        StripOf of = StripOf::Text;
        bool small = false;
        bool operator==(const StripName& o) const
        {
            return what == o.what && serial == o.serial && lane == o.lane && at == o.at && of == o.of &&
                   small == o.small;
        }
    };
    struct StripGlyph {
        uint16_t face = 0;
        uint32_t gid = 0;
        int x = 0, y = 0;
    };
    struct StripJob {
        std::vector<StripGlyph> g;
        int px = 0, zoom = 0, w = 0, h = 0;
        std::vector<uint8_t> cov;
        Charge charge;
        std::atomic<bool> done{false};
    };
    struct StripPic {
        StripName name;
        uint32_t no = 0, mark = 0;
        std::shared_ptr<StripJob> job;
        std::shared_ptr<TileJob> tile;
        int w = 0, h = 0, place = -1, row = 0;
        bool posted = false, sent = false, whole = false, drawn = false;
        int64_t due = 0;
        std::shared_ptr<const void> keep;
        const uint8_t* cov = nullptr;
        const Pix* px = nullptr;
        int stride = 0;
        int64_t last = 0;
        int64_t next = 0, missed = -1;
        bool stays = false;
    };
    struct StripView {
        uint32_t serial = 0, no = 0;
        uint64_t time = 0, next = 0;
        bool cut = false, ok = false;
        StripLane k;
    };
    struct LaneOp {
        size_t lane = 0, from = 0;
        int n = 0;
        bool head = false;
    };
    static uint64_t strip_time(const std::string& s);
    uint64_t strips_name() const;
    static void strip_build(Fonts& fonts, StripJob& j);
    static std::pair<size_t, size_t> text_part(const Lane& l, const Text& t);
    void name_text(Lane& l, const Text& was);
    StripView& strip_view(Saver& s, std::vector<StripView>& views, size_t i);
    StripPic* strip_find(const StripName& n);
    const StripPic* strip_find(const StripName& n) const { return const_cast<Saver*>(this)->strip_find(n); }
    StripPic& strip_want(const StripName& n, int w, int h, int64_t due);
    void strip_glyphs(StripPic& p, const Strip& s, const std::vector<G>& g, int px, int zoom);
    int strips_want(Saver& s, std::vector<StripView>& views, int64_t t);
    void strip_leave(StripPic& p);
    void strips_drop();
    static StripName tile_name(const Lane& l);
    bool tile_in(const Lane& l) const;
    bool strip_quad(const Lane& l, Pt pen, const Rect& ink, const Rect& cut, int zoom, int64_t off, const StripPic& p,
                    int a, uint16_t layer, Op& q) const;
    void lane_draw(size_t i, Pt pen, int a, int64_t now, uint16_t layer, uint32_t& sum);
    void ground_keep();
    void ground_wait(uint32_t gen);
#ifndef FD_ALSA
    static constexpr int kSceneQuads = 6;
    static constexpr size_t kLostLines = 12;
    static constexpr int64_t kStripStepMs = 100, kStripWhooshMs = 50, kStripFreeMs = 50, kStripPairMs = 1000,
                             kStripTickMs = 17;
    struct StripPiece {
        int64_t from = 0, to = 0;
        int w = 0, h = 0, px = 0;
        bool tile = false;
        const char* lane = "";
    };
    struct StripScene {
        std::vector<StripPiece> v;
        int64_t end = 0, gone = 0;
    };
    struct StripEvent {
        int64_t at = 0;
        bool take = false;
        int of = 0;
        size_t i = 0;
        const StripPiece* p = nullptr;
        int64_t due = 0;
    };
    struct StripRun {
        StripPlaces places;
        int64_t tick = 1;
        std::vector<StripEvent> wait;
        std::vector<int> at[2];
        std::vector<std::pair<int64_t, size_t>> sent;
        size_t held = 0;
        int64_t when = 0;
        int n = 0, pieces = 0, lost = 0, late = 0;
    };
    std::string scene_strips(const StripBuffers& in, int64_t pos, const std::string& sample, StripScene& out,
                             SceneRow& r);
    static void strip_run(StripRun& r, const StripScene& a, const StripScene* b, int64_t lo, int64_t hi,
                          const std::function<void(const StripPiece&, int64_t)>& lost);
    static size_t strip_send(std::vector<std::pair<int64_t, size_t>> sent);
#endif
    int draw(bool other);
    int draw_on(std::mt19937& rng, bool other) const;
    void take_strings();
    void cut(int64_t now);
    void drop_window();
    std::string time_text() const;
    bool entry(const Lane& l, fx& shift, int64_t& dur) const;
    int64_t travel(const Lane& l, int64_t e) const;
    int steps(const Lane& l, int64_t e) const;
    int steps_now(const Lane& l, int64_t now) const;
    bool hiding() const { return !shown_ && hide_at_ >= 0; }
    int64_t along(const Lane& l, int64_t at) const;
    int64_t step_at(const Lane& l, int64_t now) const;
    int64_t lane_on(const Lane& l) const;
    int64_t lane_off(const Lane& l) const;
    bool on_path(const Lane& l, int64_t now) const;
    bool lane_in(const Lane& l, int64_t now) const;
    Pt pen_of(const Lane& l, int64_t now) const;
    Pt fine_of(const Lane& l, int64_t now) const;
    Pt pen_on(const Lane& l, int64_t now) const;
    Pt fine_on(const Lane& l, int64_t now) const;
    int code_of(const Lane& l, int j, bool& down) const;
    void ask_at(Lane& l, int64_t at);
    int alpha(const Lane& l, int64_t now) const;
    Pt origin(const Lane& l, Pt pen, const G& g, int copy) const;
    Rect glyph_rect(const Lane& l, Pt pen, const G& g, int copy) const;
    bool moved(const Lane& l, int64_t now) const;
    bool drifted(const Lane& l, int64_t now) const;
    static uint64_t held_key(uint16_t face, uint32_t gid, int px, int angle, int code);
    void reindex();
    Held* find(const Lane& l, const G& g, int code);
    const GlyphRaster* hold(const Lane& l, const G& g, bool sync, int code);
    const GlyphRaster* hold(const Later& k, bool sync, bool post = true, bool paid = false);
    const GlyphRaster* held(const Lane& l, const G& g, int code, bool again);
    void fetch(Held& h, bool again);
    void ask_phases(const Lane& l, int64_t at);
    void ask_whoosh(const Lane& l, int64_t a, int64_t b);
    void want_all(int64_t now);
    void want(Lane& l, int64_t now);
    void prune(int64_t now);
    void early_tiles(uint64_t id);
    Cover make_tile(Lane& l);
    std::shared_ptr<TileJob> post_tile(const Spec& sp, const Image& src, std::shared_ptr<const Image> full);
    bool held_for(size_t i) const;
    int art_shown(size_t i, int64_t now) const;
    void drop_tile(Lane& l);
    void settle_tiles(int64_t now);
    void clear_lanes();
    uint64_t swap_id(const Lane& l) const;
    bool swap_due(const Lane& l, int64_t now) const;
    static const TileJob* tile_of(const Lane& l);
    std::unique_ptr<Image> shaded(const std::shared_ptr<const Backdrop>& b, std::unique_ptr<Image> reuse);
    void lay();
    void lay_band(int64_t now);
    void grounded(int64_t now);
    struct Under {
        uint32_t fill = 0, id[2] = {};
        const void* px[2] = {};
        int a[2] = {}, dim = 0;
        bool operator==(const Under& o) const
        {
            return fill == o.fill && id[0] == o.id[0] && id[1] == o.id[1] && px[0] == o.px[0] && px[1] == o.px[1] &&
                   a[0] == o.a[0] && a[1] == o.a[1] && dim == o.dim;
        }
    };
    BackdropProgram ground_program(int64_t now, Under& u) const;
    struct LaneInk {
        enum Kind : uint8_t { Level, Upright, Spans, Pic, Edges, Slant };
        Kind kind = Level;
        bool down = false;
        int a = 0;
        Rect at;
        const uint8_t* cov = nullptr;
        const void* of = nullptr;
    };
    static constexpr int kBandRows = kKeeps ? 32 : kPortraitH;
    std::vector<LaneInk> inks_;
    std::vector<Rect> runs_, band_;
    BackdropProgram lay_ground(Canvas& c, Rect r, int64_t now);
    bool lane_inks(Lane& l, Pt pen, Rect r, int64_t now);
    void draw_inks(Canvas& c) const;
    bool changed(int64_t now) const;
    bool whooshing(int64_t now) const;
    struct MvGlyph {
        uint16_t face = 0;
        int16_t angle = 0;
        uint32_t gid = 0, byte = 0;
        int px = 0, ox = 0, oy = 0, run = 0, along = 0, mid = 0;
        int8_t sx = 0, sy = 0;
        int16_t step = 0, steps = 0;
        Rect box;
        uint8_t part = 0;
        int32_t anchor = -1;
        int64_t at = 0;
    };
    struct MvPack {
        size_t r0 = 0, r1 = 0;
        int dx = 0, dy = 0;
        Rect at;
    };
    struct MvAtlas {
        std::vector<MvGlyph> g;
        std::vector<GlyphRaster> r;
        std::vector<Rect> rules;
        std::vector<MvPack> packs;
        Rect ink, pill, deco, deco_at;
        std::vector<double> path;
        double path_w = 0, path_dash = 0, path_gap = 0;
        std::vector<Rect> curve_at, curve_box;
        int w = 0, h = 0, lw = 0, lh = 0, pad = 0, shade = 0, line = 0, cut = 0, ring = 0, dash = 0, gap = 0,
            corner = 0;
        bool star = false, hollow = false;
        int stroke = 1;
        int grid = 0, grid_band = 0, grid_dot = 0, grid_skip = 0, grid_ox = 0, grid_oy = 0, grid_peak = 0;
        bool grid_cols = false;
        Rect grid_core;
        double ring0 = 0, ring1 = 0, low0 = 0, low1 = 0;
        int rad[kMvLevels] = {};
        bool cells = true;
        std::vector<uint8_t> cov;
        CoverRuns runs;
        std::vector<Rect> cell[kMvLevels];
        std::vector<int> unit;
        std::vector<Rect> ubox, rbox, hcell, blocks;
        std::vector<std::vector<uint8_t>> fades;
        Rect whole[kMvLevels];
        std::atomic<bool> done{false};
    };
    struct MvPageRec {
        uint8_t page = 0, row = 0, rows = 0;
        int32_t step = 0, fixed = 0;
        int64_t from = 0, to = 0, show = 0, off = 0, least = 0;
    };
    struct MvPages {
        std::shared_ptr<const MvPlan> plan;
        const MvLook* look = nullptr;
        std::string key;
        int64_t due = INT64_MAX, open = -1;
        std::vector<MvPageRec> recs;
        std::vector<MvCue> cues;
    };
    struct MvTime {
        int64_t from = 0, show = 0, ms = 0, off = 0, out = 0;
        uint8_t layout = kMvNone;
    };
    struct MvSlot : MvFitAt {
        int phrase = -1;
        uint32_t gen = 0;
        std::vector<MvGlyph> g, mate;
        bool held = false;
        int x = 0, y = 0, px = 0, rows = 0, lead = 0, colx = 0, top = 0, track = 0, least = 0, mate_px = 0;
        MvKind kind = MvKind::Small;
        bool vert = false, cut = false, picked = false, grouped = false, widen = false, legible = false;
        MvPick pick, lower;
        Rect ink, glyphs, mate_at;
        int64_t reveal = 0, leave = -1, cut_e = 0, lag = 0, settle = 0, wait = 0, in_at = -1, in_pos = -1, lift = 0;
        uint32_t ground = 0;
        std::shared_ptr<const MvPlan> plan;
        bool posted = false, ready = false;
        std::shared_ptr<MvAtlas> job, wide;
        mutable bool use_wide = false;
        mutable int ops_peak = 0, ops_room = 0;
        int ink0 = 0, ink1 = 0;
        uint8_t layout = 0;
        int8_t bare = -1;
        bool on_card = false;
        bool mirror = false;
        fx grow = 0;
        std::vector<Rect> boxes, stars, hairs;
        std::vector<int64_t> box_at;
        uint32_t box_rgb = 0;
        uint8_t star = kMvNone;
        int page = -1;
        std::shared_ptr<const MvPages> pages;
        std::vector<MvGround> grounds;
        std::vector<MvMove> moves;
        int cursor = -1;
        std::vector<Rect> stops;
        int64_t type_ms = 0, in0 = 0;
        std::vector<uint8_t> inks;
        std::vector<MvSlot> turned;
        int8_t turn = 0, base = -1;
        mutable int8_t live = -1;
        fx prof = kOne, mate_g = kOne;
        bool block = false;
        int bdx = 0, bdy = 0;
        int64_t cover_off = -1, leave_ms = -1;
        bool fall = false, joined = false, mute = false, risen = false;
        int probed = 0;
        bool awaits() const { return joined && ready && in_at < 0 && leave < 0 && !mute; }
        uint32_t drawn = 0, covers = 0, cuts = 0, cover_by = 0;
        MvReach reach;
    };
    struct MvRules {
        std::shared_ptr<const MvPlan> plan;
        int phrase = -1, top = 0;
        Rect rule[2];
        int64_t from = -1, until = -1, at = 0;
        MvPick pick;
        bool picked = false, on = false;
        std::shared_ptr<const MvAtlas> job;
    };
    std::vector<MvRules> mv_rules_;
    struct MvCol {
        int a0 = 0, a1 = 0, ol = 0;
        bool ok = false;
    };
    std::unordered_map<uint64_t, MvCol> mv_cols_;
    std::unordered_map<uint32_t, std::pair<int, int>> mv_reach_;
    void mv_glyph_reach(Weight wt, bool serif, int cls, int p, int& up, int& dn);
    std::vector<uint8_t> mv_rule_cov_;
    CoverRuns mv_rule_runs_, mv_rule_row_;
    void mv_rule_ops(Frame& f, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end, int tail) const;
    struct MvPlanJob {
        std::shared_ptr<const Words> w;
        const MvLook* look = nullptr;
        std::vector<int32_t> wide64, wide0;
        std::vector<int> pitch;
        std::vector<std::vector<MvPhrase>> phrases;
        bool kana = false;
        MvPlan plan;
        MvWalk walk;
        uint32_t gen = 0;
        uint64_t ground = 0;
        std::vector<MvTake> shots;
        std::vector<int8_t> pins;
        std::atomic<bool> done{false};
    };
    struct MvBlur {
        std::weak_ptr<const Image> g;
        const MvLook* look = nullptr;
        uint64_t key = 0;
        uint32_t gen = 0;
        int w = 0, h = 0, stride = 0, r[2] = {}, gw = 0, gh = 0;
        bool mono = false, levels = false;
        std::vector<Pix> lv[2], grey, glv[2];
        std::atomic<bool> done{false}, stop{false};
    };
    std::shared_ptr<MvBlur> mv_blur_;
    struct MvSprites {
        const MvLook* look = nullptr;
        uint32_t gen = 0;
        int w = 0, h = 0;
        std::vector<uint8_t> cov;
        CoverRuns runs;
        std::vector<Rect> cell;
        std::vector<int> first;
        int sw = 0;
        std::vector<uint8_t> spot;
        CoverRuns spot_runs;
        std::atomic<bool> done{false};
        std::vector<int> big;
    };
    std::shared_ptr<MvSprites> mv_sprites_;
    uint32_t mv_blur_gen_ = 0;
    void mv_sprites_start(const MvLook& k);
    static void mv_sprite_cells(const MvLook& k, MvSprites& j);
    static void mv_sprites_build(MvSprites& j);
    void mv_sprite_ops(Frame& f, int64_t pos, const MvEvent& e, int a, uint16_t& op, uint16_t end, int tail) const;
    void mv_pin_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                    int tail) const;
    void mv_prism_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                      int tail) const;
    void mv_blur_start(const MvLook& k);
    static void mv_blur_build(MvBlur& j);
    struct MvPic {
        std::shared_ptr<const void> keep;
        const MvAtlas* atlas = nullptr;
        const uint8_t* cov = nullptr;
        const Pix* px = nullptr;
        int w = 0, h = 0, stride = 0;
        bool grey = false;
        const void* at() const { return cov ? (const void*)cov : (const void*)px; }
    };
    struct MvBand {
        Rect drawn, kept;
    };
    struct MvOwn {
        std::weak_ptr<const void> keep;
        const void* at = nullptr;
        uint32_t no = 0;
        std::vector<MvBand> bands;
    };
    static constexpr int kMvSweepMs = 50, kMvSweeps = (int)(kLeadMs / kMvSweepMs), kMvProbes = 3,
                         kMvJoinProbes = (tok::motion_mvSmallIn >> kFxBits) / (kMvProbes * kMvSweepMs) + 1;
    std::vector<MvOwn> mv_own_;
    std::unique_ptr<Frame> mv_probe_;
    static constexpr int64_t kMvStayMs = 100, kMvLeftMs = 400;
    int64_t mv_ran_ = 0, mv_ran_at_ = 0;
    uint32_t mv_ran_gen_ = 0;
    int mv_sweep_ = 0, mv_sweep_at_ = 0;
    bool mv_probing_ = false, mv_join_due_ = false;
    bool mv_blur_in() const;
    const MvSlot* mv_slot_of(uint16_t id) const;
    bool mv_pic(uint16_t id, MvPic& p) const;
    std::vector<MvBand> mv_cuts(const MvPic& p) const;
    const MvOwn& mv_own(const MvPic& p);
    StripPic& mv_piece(const MvPic& p, const MvOwn& own, size_t band, int64_t at);
    void mv_note(const Op& o, int64_t at);
    bool mv_later(const StripPic& p, int64_t now) const;
    void mv_marks();
    struct MvFx {
        int ew = 0, eh = 0, lw = 0, lh = 0, gw = 0, gh = 0;
        std::vector<uint8_t> edge, leak, grain;
        CoverRuns edge_runs, leak_runs, grain_runs;
        std::atomic<bool> done{false};
    };
    void mv_begin();
    void mv_from_black(int64_t now);
    void mv_rise(int64_t now);
    void mv_drop();
    void mv_late_line();
    void mv_drop_ground();
    void mv_unlay(int64_t pos, int64_t from = -1);
    void mv_uncover(MvSlot& m, int64_t pos);
    void mv_end_covered(const MvSlot& m, int64_t pos, uint32_t mask);
    void mv_text_drop();
    void mv_leave(int64_t now);
    void mv_jump(int64_t now, int64_t pos);
    bool mv_joins(const MvPlan& p, int phrase) const;
    int mv_join_a(const MvSlot& s, int64_t now) const;
    bool mv_sent(const MvSlot& s, int64_t now) const;
    void mv_join_step(int64_t now, int64_t pos, bool all);
    const MvSlot* mv_find(int phrase) const;
    void mv_card_swap(int64_t now, int64_t pos);
    int mv_card_fade(int64_t now) const;
    void mv_step(int64_t now);
    void mv_track(int64_t now);
    void mv_want(int64_t now);
    MvPose mv_now(int64_t now) const;
    struct MvRow {
        uint32_t b = 0;
        GlyphRun run;
    };
    struct MvTears {
        int tears = 0, ones = 0;
    };
    static MvTears mv_tears(std::string_view s, const std::vector<MvRow>& rows, bool words, bool split, bool bidi);
    bool mv_rows(const TextStyle& st, std::string_view s, int width, std::vector<MvRow>& out, bool words = false,
                 bool split = false, const std::function<int(const GlyphRun&, uint32_t)>& less = {},
                 uint32_t from = 0, std::optional<Dir> base = std::nullopt, std::string_view line = {},
                 bool keep = true, int west64 = 0, bool* rough = nullptr);
    GlyphRun mv_run(const TextStyle& st, std::string_view t, Dir d, int west64, std::string_view line = {});
    GlyphRun mv_dots(const TextStyle& st, std::string_view t, int width, std::string_view tail = {},
                     uint32_t* kept = nullptr, Dir d = Dir::Auto, int west64 = 0);
    struct MvFit {
        bool vert = false, capped = false, narrow = true, west = false, close = false, torn = false;
        int px = 0, at = -1, rows = 0, tears = 0, ones = 0;
        fx g = kOne;
        uint8_t layout = 0;
        int part_px[4] = {};
        uint32_t text[4] = {};
        bool cut[4] = {};
        int64_t wide64 = 0;
        bool spill = false;
        int scanned = 0, lack = 0, pin = -1;
        bool pin_rows = false;
        int most = 0;
        fx z = 0;
        uint32_t brk[3] = {};
        uint8_t brks = 0;
        int8_t tier = -1;
    };
    struct MvDisc {
        int x = 0, y = 0, d = 0, px = 0, over = 0;
        double peak = 0;
        Rect g[8] = {}, room;
        int n = 0;
        bool on = false, cols = false;
    };
    static void mv_even(MvDisc& o, int d, fx z);
    static double mv_pair(const MvLayout& lay, const MvDisc& d1, const MvDisc& d2, int& x, int& y, int sw, int sh);
    struct MvAsk {
        const MvFit* r0 = nullptr;
        int set = 0;
        bool scan = false, narrow = true;
        int only = -1;
        fx wz = 0;
        MvDisc* foot = nullptr;
        const MvDisc* next = nullptr;
        int pin = -1;
        bool pin_rows = false;
        int most = 0;
    };
    bool mv_lay(MvSlot& s, int phrase, int64_t lag = 0);
    void mv_pause(bool fresh = false) const;
    void mv_layer_start(int phrase, int64_t lag, MvSlot* to);
    MvSlot* mv_layer_run(int64_t pos, int64_t ns);
    void mv_layer_drop();
    void mv_rule_in(const MvRules* r, const MvLine& l, int phrase, MvKind kind);
    bool mv_lay_at(MvSlot& s, int phrase, int64_t lag, const MvAsk& a, MvFit& f);
    struct MvLab {
        std::vector<uint8_t> lab;
        int w = 0, h = 0, cell = 0;
        double hue[12][5] = {};
        std::atomic<bool> done{false};
    };
    struct MvRead {
        double first_h = 0, first_c = 0, first_share = 0, accent_h = 0, accent_c = 0, accent_share = 0;
        double rim_l = 0, rim_c = 0, rim_h = 0, panel_c = 0, panel_h = 0, page_c = 0, page_h = 0, page_l = 0;
        uint32_t rim = 0, page = 0;
        bool hue = false, moved = false, ok = false;
    };
    std::shared_ptr<MvLab> mv_lab_, mv_card_lab_, mv_lamp_lab_, mv_rim_lab_;
    bool mv_lamp_dark_ = true;
    MvRead mv_read_;
    uint32_t mv_tone_[kMvToneMax] = {};
    const MvLook* mv_tone_look_ = nullptr;
    mutable uint32_t mv_art_miss_ = 0;
    bool mv_read_seen_ = false;
    MvPose mv_old_pose_, mv_next_pose_, mv_shown_;
    int mv_last_mix_ = -1, mv_last_k_ = 256;
    int mv_turn_mix_ = -1, mv_turn_k_ = 256;
    MvExpo mv_last_e_;
    MvExpo mv_turn_e_;
    int64_t mv_old_pivot_ = -1, mv_old_landed_ = -1, mv_old_closed_ = -1, mv_old_open_ = -1, mv_old_end_ = -1,
            mv_old_lead_ = 0, mv_shown_lead_ = 0, mv_next_at_ = -1;
    uint32_t mv_old_gen_ = 0, mv_old_seeks_ = 0;
    bool mv_old_ok_ = false, mv_mixing_ = false, mv_froze_ = false;
    uint32_t mv_plan_gen_ = 0, mv_seeks_ = 0;
    bool mv_card_up(int64_t now, int64_t pos) const;
    bool mv_hidden(int64_t pos, int a) const;
    MvExpo mv_expo_at(int64_t now, int a) const;
    void mv_lab_start();
    static void mv_lab_build(MvLab& j, const Image& g);
    void mv_art_read(const MvLab& j);
    void mv_art_tones(const MvLook& k);
    uint32_t mv_art_rgb(uint32_t rgb, bool rim, const MvLook* look) const;
    double mv_gain(const Rect& r) const;
    MvPick mv_pick(const std::vector<Rect>& boxes, int phrase, const std::vector<MvPose>& poses,
                   const std::vector<MvExpo>* ex = nullptr, const uint32_t* on = nullptr, bool washed = false) const;
    static std::vector<Rect> mv_boxes(const MvSlot& s, int run);
    std::vector<MvPose> mv_path(const MvSlot& s, std::vector<MvExpo>* ex = nullptr) const;
    const std::vector<MvTake>& mv_takes(const std::shared_ptr<const MvPlan>& p) const;
    static void mv_expo_peaks(const MvPlan& p, const MvBeats& b, int64_t from, int64_t to, std::vector<int64_t>& out);
    bool mv_take_pick(MvSlot& s);
    bool mv_lay_card(MvSlot& s);
    bool mv_lay_credits(MvSlot& s);
    bool mv_lay_word(MvSlot& s, const MvCue& c);
    bool mv_lay_header(MvSlot& s, const MvLayout& lay);
    std::string mv_row_text(const MvTitleRow& r) const;
    bool mv_lay_rows(MvSlot& s, const MvLook& look, const MvTitleRow* rows, uint8_t n, int apart = 0,
                     const MvPage* pg = nullptr);
    bool mv_lay_page(MvSlot& s, const MvPageRec& r);
    std::shared_ptr<const MvPages> mv_pages(const std::shared_ptr<const MvPlan>& p, const std::string& key,
                                            int64_t pos, int64_t earliest);
    bool mv_page_set(int64_t now, int64_t pos);
    void mv_want_pages(int64_t now, int64_t pos);
    MvTime mv_time(const MvSlot& s) const;
    static int64_t mv_age(const MvSlot& s, const MvTime& tm, int64_t pos, int64_t now);
    void mv_bars_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, const MvLook& look, int ea, uint16_t& op,
                     uint16_t end, int tail) const;
    int mv_fill_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, const MvLook& look, int a, uint16_t& op,
                    uint16_t end, int tail) const;
    void mv_spot_ops(Frame& f, int64_t pos, const MvCue& c, const MvEvent& e, int a, uint16_t& op, uint16_t end,
                     int tail) const;
    bool mv_paging(int64_t pos) const;
    uint8_t mv_card_phase(int64_t pos) const;
    int64_t mv_card_ms() const;
    void mv_hold(MvSlot& s, bool sync);
    int64_t mv_raw(int64_t now) const;
    int64_t mv_lift() const;
    bool mv_moving(int64_t now) const;
    int mv_card_a(int64_t pos) const;
    int mv_card_of(const std::shared_ptr<const MvPlan>& p, int64_t pos, bool job) const;
    int64_t mv_off(int phrase) const;
    static int64_t mv_off_at(const MvPlan& p, int phrase);
    std::pair<int64_t, int64_t> mv_end_in(const std::shared_ptr<const MvPlan>& p, int phrase, int64_t lag) const;
    int64_t mv_off_in(const std::shared_ptr<const MvPlan>& p, int phrase, int64_t lag = 0) const;
    int64_t mv_out_in(const std::shared_ptr<const MvPlan>& p, int phrase, int64_t lag = 0) const;
    int64_t mv_cut_in(const std::shared_ptr<const MvPlan>& p, int phrase) const;
    int mv_take_of(const std::shared_ptr<const MvPlan>& p, int64_t ms) const;
    bool mv_same_shot(const std::shared_ptr<const MvPlan>& p, int a, int b) const;
    int64_t mv_rule_end(const MvRules& r) const;
    void mv_line_ops(Frame& f, const MvSlot& s, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end,
                     int tail) const;
    template <bool P>
    void mv_line_draw(Frame& f, const MvSlot& s, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end,
                      int tail) const;
    void mv_card_ops(Frame& f, int64_t pos, int64_t now, int a, uint16_t& op, uint16_t end, int tail) const;
    void mv_fx_ops(Frame& f, int64_t pos, int a, uint16_t& op, uint16_t end, uint8_t layers, int tail) const;
    void mv_cue_ops(Frame& f, int64_t pos, uint16_t ev, int a, uint16_t& op, uint16_t end, int tail) const;
    static void mv_fx_build(MvFx& j);
    Xform mv_rest() const;
    static void mv_build(MvAtlas& j);

    Fonts& fonts_;
    bool shown_ = false;
    int64_t hide_at_ = -1;
    Tween fade_;
    std::string want_title_, want_artist_, want_album_;
    bool want_bluetooth_ = false;
    Arranged ar_;
    std::unique_ptr<Lead> lead_;
    std::unique_ptr<Search> search_;
    struct Reap;
    struct MvLayer;
    std::unique_ptr<Reap> reap_;
    std::unique_ptr<MvLayer> mv_layer_;
    bool sliced_ = false;
    int64_t tile_lead_ = kTileLeadMs;
    Fiber* turn_ = nullptr;
    int64_t slice_end_ = 0, slice_from_ = 0, laid_steps_ = 0, first_steps_ = 0;
    std::unique_ptr<Arranged> best_;
    int rounds_ = 0;
    bool enough_ = false, rest_ = false, safe_owed_ = false;
    mutable int64_t look_at_ = INT64_MAX, toil_ = 0;
    int nofit_ = 0;
    int64_t judge_lo_ = INT64_MIN, judge_hi_ = INT64_MAX;
    bool rewalk_ = false, settled_ = false, closes_ = false;
    std::vector<PairLog> plog_;
    mutable uint32_t occupy_calls_ = 0, occupy_copies_ = 0;
    mutable int64_t pair_steps_ = 0, pair_cap_ = INT64_MAX;
    int64_t chain_[kChains] = {};
    mutable std::vector<std::pair<std::vector<int64_t>, std::shared_ptr<const Path>>> paths_;
    std::vector<Held> window_;
    std::unordered_map<uint64_t, uint32_t> index_;
    uint32_t mark_ = 0, sync_rasters_ = 0, cell_misses_ = 0, time_lays_ = 0, tile_sync_ = 0, tile_late_ = 0;
    std::vector<const G*> asks_;
    struct Whoosh {
        int64_t at = 0;
        const Lane* l = nullptr;
        const G* g = nullptr;
        uint32_t n = 0;
    };
    std::vector<Whoosh> whooshes_;
    std::vector<std::pair<int64_t, Later>> warm_;
    std::vector<Later> warm_keys_;
    std::vector<uint64_t> warm_ids_;
    int64_t warm_ns_ = 0;
    bool warm_open_ = false;
    static inline std::atomic<uint32_t> tile_drops_{0};
    std::function<int64_t()> pos_;
    std::function<int64_t(int64_t)> pos_at_;
    std::function<bool()> run_, seeking_;
    std::shared_ptr<const Words> want_words_;
    bool trim_ = true, cjk_ = true;
    mutable std::unordered_map<uint64_t, Rows> rows_;
    mutable std::unordered_map<uint64_t, Box> glyph_inks_, bodies_;
    mutable std::unordered_map<uint64_t, Cell> cells_;
    mutable std::unordered_map<uint64_t, Bare> bares_;
    mutable std::vector<std::pair<int64_t, double>> smalls_;
    mutable std::vector<Head> heads_;
    mutable std::map<std::vector<int64_t>, bool> verdicts_;
    std::unique_ptr<Clashes> clashes_;
    mutable Clash clash_;
    bool probe_ = false;
    uint32_t lay_gen_ = 0;
    std::function<Art()> art_;
    uint32_t slot_waits_ = 0, thumb_draws_ = 0, swaps_ = 0;
    uint64_t swap_room_ = 0;
    struct AskKey {
        int64_t scene = -1;
        uint32_t lay = 0, lane = 0, art = 0;
        size_t held = 0;

        bool operator==(const AskKey& o) const
        {
            return scene == o.scene && lay == o.lay && lane == o.lane && art == o.art && held == o.held;
        }
    };
    AskKey ask_key_;
    int64_t asked_whole_ = -kAskRestMs;
    bool ask_still(int64_t now) const;
    bool tile_asks(const Lane& l, int64_t now) const;
    int64_t tile_hold_ = -1;
    std::vector<std::pair<const Spec*, std::shared_ptr<TileJob>>> early_;
    int64_t early_at_ = -1;
    uint64_t early_id_ = 0;
    int early_scene_ = -1;
    uint32_t art_gen_ = 0, lane_gen_ = 0, tile_caps_ = 0, tile_nofits_ = 0, tile_noarts_ = 0, tile_behinds_ = 0;
    uint32_t seed_ = 1;
    int pin_ = -1, walk_at_ = 0;
    bool walk_ = false, warming_ = false, warmed_ = false;
    bool after_change_ = false;
    int64_t shown_at_ = -1, from_at_ = -1;
    fx from_scale_ = 0, from_page_ = 0;
    int black_skips_ = 0;
    bool black_due_ = false;
    int64_t start_at_ = -1, ask_from_ = -1, ready_at_ = -1, light_at_ = -1, hold_at_ = -1, black_ = 0;
    int64_t cut_due_ = -1, key_until_ = -1, skip_end_ = -1;
    bool keyed_ = false;
    Tween dark_, dim_;
    int64_t go_at_ = -1, mv_wait_at_ = -1, mv_black_at_ = -1;
    bool mv_known_ = true, mv_down_ = false, mv_old_g_ = false;
    int drawn_level_ = 0;
    void levels_drop();
    bool fading(int64_t now) const;
    void tiles_out(int64_t now, int64_t window);
    void leave_for_mv(int64_t now);
    std::weak_ptr<const Backdrop> src_;
    std::weak_ptr<const void> latched_;
    std::weak_ptr<const Image> fsrc_, wsrc_;
    bool src_set_ = false, by_frame_ = false, by_whole_ = false;
    std::unique_ptr<Image> ground_, spare_;
    std::shared_ptr<const Image> whole_, frame_, ramp_from_;
    uint32_t ramp_gen_ = 0, gen_ = 0, frame_gen_ = 0, pics_ = 0;
    std::shared_ptr<const Image> was_;
    uint32_t was_gen_ = 0, wait_gen_ = 0, slots_[2] = {};
    bool waits_ = false;
    StripBuffers strips_in_;
    std::unique_ptr<StripPlaces> places_;
    std::vector<StripPic> strips_;
    std::vector<StripView> views_, next_views_;
    std::vector<Op> lane_q_;
    std::vector<LaneOp> lane_ops_;
    uint16_t lane_first_ = 0;
    static constexpr int64_t kStripWaitMs = 1500;
    int64_t scene_now_ = -1, strips_late_ = 0, strips_at_ = -1;
    uint64_t strips_of_ = 0;
    uint32_t strips_mark_ = 0, strips_ok_ = 0, strips_go_ = 0;
    int strips_short_ = 0;
    static inline std::atomic<uint32_t> strip_names_{0};
    uint32_t builds_ = 0;
    enum class GLeg : uint8_t { None, Content, Landing };
    GLeg leg_ = GLeg::None;
    uint32_t under_ = 0;
    bool stepped_ = false, lay_room_ = false, sharp_ = false;
    int lay_n_ = -1;
    int64_t lay_at_ = -1, leg_at_ = -1, laid_at_ = -1;
    bool rise_ = false;
    std::shared_ptr<const Image> soon_;
    std::weak_ptr<const Image> soon_was_;
    uint32_t soon_gen_ = 0;
    int64_t land_ms() const;
    std::weak_ptr<const Backdrop> lay_of_;
    Stage drawn_stage_ = Stage::Scene;
    bool drawn_turn_ = false;
    struct Kept {
        PanelTiles was, now, sent;
        const void* at = nullptr;
        Under under;
        bool on = false, part = false;
    };
    std::unique_ptr<Kept> kept_;
    int drawn_scene_ = -1;
    int64_t drawn_scene_at_ = -1;
    bool half_ = false;
    bool full_ = true, ilude_ = false, ilude_scene_ = false;
    bool mv_on_ = false, mv_want_ = false, mv_laid_ = false, mv_fresh_ = false;
    std::shared_ptr<const Image> mv_g_;
    MvMap mv_map_;
    uint64_t mv_key_ = 0;
    uint32_t mv_gen_ = 0, mv_slot_gen_ = 0, mv_drew_gen_ = 0;
    mutable uint32_t mv_drop_ = 0, mv_fx_drop_ = 0;
    mutable int mv_ops_peak_ = 0, mv_ops_least_ = -1;
    mutable std::unique_ptr<Frame> mv_scratch_;
    mutable long mv_kb_ = -1;
    mutable int mv_kb_w_ = 0, mv_kb_h_ = 0;
    mutable MvStyle mv_kb_style_ = MvStyle::Classic;
    uint32_t mv_late_ = 0, mv_lost_ = 0;
    int64_t mv_late_ms_ = 0;
    mutable int mv_cut_said_ = 3;
    mutable bool mv_whole_said_ = false;
    mutable std::vector<Rect> mv_spans_;
    mutable std::vector<int> mv_span_runs_;
    mutable std::vector<int> mv_spread_, mv_span_dx_;
    mutable int mv_folded_ = -1;
    void mv_half_of(const std::shared_ptr<const Image>& g);
    int64_t mv_dip_from(int64_t now) const;
    std::shared_ptr<const Image> mv_soon_;
    std::weak_ptr<const Image> mv_half_was_;
    uint32_t mv_half_ver_ = 0;
    bool mv_in_ = true, mv_swap_ = false;
    int64_t mv_dip_at_ = -1, mv_up_at_ = -1, mv_drawn_ = INT64_MIN;
    int mv_drawn_calm_ = 256, mv_drawn_on_ = 256;
    int64_t mv_push_from_ = -1, mv_from_ = -1, mv_from_at_ = -1, mv_last_pos_ = -1, mv_last_now_ = -1, mv_card_at_ = -1,
            mv_card_ready_at_ = -1, mv_clk_pos_ = -1, mv_clk_at_ = -1, mv_clk_top_ = -1, mv_clk_step_ = 0,
            mv_last_raw_ = -1;
    bool mv_clk_run_ = false;
    int mv_clk_rate_ = 1024;
    int mv_card_was_ = 0;
    bool mv_await_ = false, mv_restyle_ = false;
    MvStyle mv_style_ = MvStyle::Classic, mv_card_style_ = MvStyle::Classic, mv_card_old_style_ = MvStyle::Classic;
    uint8_t mv_card_phase_ = 0;
    MvPose mv_last_, mv_turn_, mv_drew_pose_;
    MvWalk mv_walk_;
    struct MvTakes {
        std::shared_ptr<const MvPlan> plan;
        int64_t landed = -1, open = -1;
        uint32_t gen = 0;
        std::vector<MvTake> shots;
        bool shown = false;
        uint32_t stamp = 0;
        uint64_t ground = 0;
        std::vector<int8_t> pins;
        bool again = false;
        MvBeats beats;
        uint32_t beat = 0, late = 0;
    };
    struct MvTakesJob {
        std::shared_ptr<const MvPlan> plan;
        MvWalk walk;
        int64_t open = -1, ns = 0;
        uint32_t gen = 0;
        uint64_t ground = 0;
        std::vector<MvTake> shots;
        std::vector<int8_t> pins;
        MvBeats beats;
        uint32_t beat = 0;
        bool again = false;
        std::atomic<bool> done{false};
    };
    struct BeatJob {
        fa::BeatSong::Window w;
        bool moved = false;
        int64_t ns = 0;
        std::atomic<bool> done{false};
    };
    fa::BeatSong beat_songs_[2];
    std::shared_ptr<BeatJob> beat_job_;
    fa::BeatGrid beat_grid_;
    uint32_t beat_track_ = 0, beat_gen_ = 0;
    void beat_set(const fa::BeatGrid& g);
    const MvBeats& mv_beats(const std::shared_ptr<const MvPlan>& p) const;
    bool mv_takes_due(const MvTakes& e) const;
    MvTakes mv_takes_[2];
    std::shared_ptr<MvTakesJob> mv_takes_job_;
    uint32_t mv_takes_gen_ = 0;
    int64_t mv_turn_at_ = -1, mv_in_at_ = -1, mv_open_at_ = -1, mv_land_at_ = -1, mv_halt_at_ = -1,
            mv_drew_pos_ = -1, mv_drew_at_ = -1, mv_drew_gap_ = 0;
    std::shared_ptr<const Words> mv_words_;
    std::shared_ptr<MvPlanJob> mv_job_, mv_wide_;
    bool mv_wide_ran_ = false;
    std::shared_ptr<const MvPlan> mv_plan_;
    MvSlot mv_slot_[kMvSlots], mv_card_, mv_card_old_, mv_ahead_, mv_word_;
    MvSlot mv_page_[kMvPages];
    std::shared_ptr<const MvPages> mv_pages_;
    std::string mv_card_album_;
    int mv_word_cue_ = -1;
    struct MvMarks {
        uint32_t plan_gen = 0;
        int phrase = -1, upto = -1;
        uint32_t gen = 0, takes = 0;
        int64_t landed = -1, lag = 0, start = 0;
        std::vector<Rect> cells, faces;
    };
    MvMarks mv_marks_;
    struct MvSide {
        uint32_t plan_gen = 0;
        int first = -1;
        bool mirror = false;
    };
    MvSide mv_side_;
    std::shared_ptr<MvFx> mv_fx_;
    bool mv_fx_seen_ = false;
    std::string mv_card_key_;
    uint32_t mv_card_gen_ = 0;
    std::function<void()> freed_;
    std::function<void()> room_;
    std::shared_ptr<std::atomic<uint32_t>> charge_;
    std::unique_ptr<Collide> collide_;
};

}
