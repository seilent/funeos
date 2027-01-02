#pragma once
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

#include "../gfx/present.h"
#include "frame.h"

namespace fd {

#ifdef FD_GL
static_assert(board::kBackend == board::BackendKind::Gl, "an FD_GL board draws through the gl backend");
constexpr bool kStripAhead = board::kGlOwnCopy;
#else
static_assert(board::kBackend == board::BackendKind::Cpu, "a board without FD_GL draws through the cpu backend");
#endif

constexpr bool kPageOwn = board::kBackend == board::BackendKind::Gl;

constexpr uint16_t kTailToast = 80, kTailToastGlow = 81, kTailNpTicks = 82, kTailNpStatus = 83, kTailNpShade = 84,
                   kTailNpBdRest = 85, kTailNpRest1 = 86,
                   kTailGroupProbe = 94, kTailProbe = 95;
constexpr uint16_t kNpBd0 = 112, kNpBds = 6, kNpMix = 118, kNpArt0 = 119, kNpArts = 3, kNpRest = 122, kNpText0 = 123,
                   kNpGlow = 125, kNpVar = 127;
constexpr uint16_t kNpLyr0 = 430, kNpLyrs = 7, kPlainLayer = kNpLyr0 + kNpLyrs - 1;
constexpr uint16_t kPivHead = 96, kPivStripA = 97, kPivStripB = 98, kPivPaneC = 99, kPivPaneL = 100, kPivTwin = 101,
                   kPivStripC = 102, kPivStripD = 103, kPivHeadArrive = 104, kPivGround = 105, kPivArt = 106,
                   kPivStripE = 107, kPivStripF = 108;
constexpr uint16_t kMvSubs = 39, kMvPgPack = 56;
constexpr uint16_t kQpPage0 = 180, kQpPageIds = 8;
constexpr uint16_t kLayerMenu = 1, kLayerQp = 2, kLayerMark = 3, kLayerPanRing = 4, kLayerHomeMark = 5,
                   kLayerHomeRing = 6, kLayerQpCut = 7, kLayerPeek = 8, kLayerGlow = 9, kLayerTileGlow = 11,
                   kLayerMenu1 = 14, kLayerMark1 = 15, kLayerItem = 489, kLayerHomeHalo = 189,
                   kLayerHomeDisc = 190;
constexpr uint16_t kSysHead = 285, kSysLine = 286, kSysRow = 287, kSysLogo = 288, kSysGround = 290;
constexpr uint16_t kSetupPage = 347, kSetupPanel = 348;
constexpr uint16_t kSetupOpPage = 253 + Frame::kOps, kSetupOpScrim = kSetupOpPage + 1, kSetupOpPanel = kSetupOpPage + 2,
                   kSetupOpToastScrim = kSetupOpPage + 3, kSetupOpToast = kSetupOpPage + 4;
constexpr uint16_t kNavBand = 364, kNavGlyphs = 365;
constexpr uint16_t kWord0 = 313, kWordIds = 20;
constexpr uint16_t kLockSheet = 293, kLockPage = 294, kLockLyric0 = 295, kLockGround0 = 297, kLockGrounds = 2;
constexpr uint16_t kReadPage0 = 361, kReadPages = 3;
constexpr uint16_t kListInk = 437, kListArt = 438, kListArts = 2, kJumpLetter = kListArt + kListArts;
constexpr uint16_t kSaverText = 199, kSaverTexts = 6;

constexpr int kCellRows = 16, kPieceEdge = 2;
constexpr int cell_side(int ink) { return ink + 2 < kCellRows ? kCellRows : ink + 2; }

template <class T> struct CellPic {
    const T* px = nullptr;
    int w = 0, h = 0, stride = 0;
};

enum class Shown : uint8_t { None, Cpu, Gpu, Held };

enum class Land : uint8_t { None, End, Whole };

enum class Warm : uint8_t { Rest, Press, Move, Ahead, Under };
constexpr int kWarmOwners = (int)Warm::Under + 1;
constexpr Warm kWarmOrder[] = {Warm::Move, Warm::Press, Warm::Ahead, Warm::Rest, Warm::Under};

enum class WarmBy : uint8_t {
    HomeRest, RestPage, RestSwitch, Jump, Press, NpUnder, NpAhead, QpPages, Fan, BootLogo, Lock, PageArrive, PageDrag,
    OvPage, StyleRest, StyleMove, Read, JumpAhead, Nav, Lift, HomeSubs, MovePrep, WordRest, MoveWords, AlbumArt, Pull,
    PanPress, KbAhead, Picker, OvRows, NpLyr, NpStatus, UnderParts, Power, SaverText, Pane,
    PageLeave, SaverNp
};

struct FrameHooks {
    virtual ~FrameHooks() = default;
    virtual void cpu() {}
    virtual bool paint(Canvas&) { return false; }
    virtual int gpu(Presenter&) { return 1; }
    virtual bool begin(const Frame&, Presenter&) { return false; }
    virtual void bind(const Frame&, Presenter&) {}
    virtual int warm(uint16_t*, int) { return 0; }
    virtual int land(uint16_t*, int) { return 0; }
    virtual bool live_later() const { return false; }
    virtual void first(Presenter&, int64_t&) {}
    virtual bool owed(Presenter&, int64_t&) { return true; }
    virtual void after(Presenter&, int64_t&) {}
    virtual void posted(uint32_t) {}
    virtual int64_t tick_cap() const { return INT64_MAX; }
    virtual int due(uint16_t*, int) const { return 0; }
    virtual bool fills() const { return false; }
    virtual bool sized() const { return false; }
    virtual bool holds(WarmBy) const { return false; }
    virtual void fill(int64_t&) {}
};

struct WindowRows {
    const Pix* px = nullptr;
    const uint8_t* m = nullptr;
    int x0 = 0, w = 0, n = 0;
};

struct RestTick {
    int64_t now = 0, spare = 0;
    uint32_t landed = 0;
    bool pan = false, moving = false, press = false, pan_wait = false, home_hold = false, finger = false,
         np_touch = false, down = false, input = false, held = false, direct = false, drawing = false,
         rest_wait = false, page_wait = false, first = false, still = false, ground = false;
    const uint16_t* only = nullptr;
    int only_n = 0;
    static constexpr int kWaits = 9;
    int wait_n = 0;
    uint16_t wait[kWaits] = {};
};

struct AheadMark {
    int64_t used = 0;
    uint64_t sent = 0;
};

struct ShowOpts {
    bool commit = false;
    int whole_from = 101;
    Rect extra;
    bool cpu_run_uploads = true;
    bool cpu = false, land = false, sole = false, snap_only = false, timed = false, spare = false;
    bool late_warm = false, late_floor = false, follows = false, quiet = false, quiet_late = false, newest = false;
    bool roomy = false;
    bool lean = false;
    uint32_t probe = 0;
    uint64_t seq = 0;
    int64_t lead = -1, tick = -1;
    int slices = 1;
    const std::function<bool()>* stop = nullptr;
    Frame* plain = nullptr;
};

template <class P, class = void> inline constexpr bool kRowsOut = false;
template <class P>
inline constexpr bool kRowsOut<P, std::void_t<decltype(std::declval<P&>().rows_out())>> = board::kRowsOut;

template <class P, class = void> inline constexpr bool kTilesOut = false;
template <class P>
inline constexpr bool kTilesOut<P, std::void_t<decltype(std::declval<P&>().changed(std::declval<PanelTiles&>()))>> =
    true;

template <class P> void send_tiles([[maybe_unused]] P& p, [[maybe_unused]] const PanelTiles& t)
{
    if constexpr (kTilesOut<P>)
        p.changed(t);
}

class CpuBackend {
public:
    static constexpr bool kWarm = false;
    static constexpr bool kArtKeep = true;
    static constexpr bool kPanWarp = board::kMipPan && std::is_same_v<LiveF, X888>;

    CpuBackend()
    {
        sc_.quad.px.reserve((size_t)kPortraitW * kPortraitH);
        sc_.quad.m.reserve((size_t)kPortraitW * kPortraitH);
    }

    static constexpr bool lands() { return false; }
    static constexpr bool cpu_run() { return true; }
    static constexpr bool gpu_on() { return false; }
    static constexpr int depth_on(const char*) { return 1; }
    static constexpr bool holds_twins() { return false; }
    static constexpr bool composes_ground() { return false; }
    static constexpr bool paints_covers() { return false; }
    static constexpr bool reads_bands() { return false; }
    static constexpr bool draws_blocks() { return true; }
    static constexpr bool moves_tiles() { return false; }
    static constexpr bool page_over() { return false; }
    static constexpr int up_rows() { return 0; }
    static constexpr bool scales_levels() { return false; }
    static bool drop_secret(uint16_t, uint32_t) { return true; }
    static constexpr bool warm_miss(uint16_t) { return false; }
    static constexpr bool land_skip(Presenter&, Land&) { return false; }
    static constexpr bool left_out() { return false; }
    static constexpr bool leaned() { return false; }
    static void screen(const Presenter*) {}
    static constexpr bool gpu_off() { return false; }
    static constexpr bool ground_made(bool) { return true; }
    static constexpr bool gpu_ready() { return true; }

    static constexpr void warm(Warm, const uint16_t*, int) {}
    void warm_layers(WarmBy by, Warm owner, const FrameSources* src, const uint16_t* ids, int n);
    static constexpr void drop_layers(const uint16_t*, int) {}
    static constexpr void unqueue() {}
    static constexpr void ahead_open(const uint16_t*, int, bool, bool = true) {}
    void rest_step(const RestTick& tick);
    void set_paint_ticks(int) {}
    bool warm_owed() const;
    bool warm_owed(WarmBy by) const;
    static constexpr int64_t rest_spent() { return 0; }
    bool layer_whole(uint16_t layer, uint32_t version, Rect rows = {}) const;
    bool layer_kept(uint16_t layer, uint32_t version) const;
    static constexpr bool layer_stands(uint16_t, Rect, uint32_t, uint32_t) { return false; }
    static constexpr bool cpu_draws() { return true; }
    bool layer_rows(uint16_t layer, uint32_t version, int y0, int y1) const;
    bool held_rows(uint16_t layer, uint32_t version, int y0, int y1, WindowRows& out) const;
    void show_rows(const FrameSources& src, uint16_t layer, int y0, int y1);
    void show_apart(const FrameSources& src, uint16_t layer);
    int rows_owed(uint16_t, uint32_t) const { return 0; }
    static constexpr uint32_t layer_held(uint16_t) { return 0; }
    static constexpr int pack_rows(uint16_t, uint32_t) { return 0; }
    static constexpr bool cells_open(uint16_t, const FrameSources&) { return false; }
    static constexpr bool cells_put(uint16_t, Rect, const InkArt*, size_t, bool) { return false; }
    template <class T>
    static constexpr int64_t cells_piece(uint16_t, Rect, bool, const CellPic<T>&, int, int&, bool = false)
    {
        return 0;
    }
    static constexpr bool cells_extent(uint16_t, PaintedExt&) { return false; }
    static constexpr bool cells_copied(uint16_t, Rect) { return false; }
    static constexpr bool cells_idle() { return true; }
    static constexpr bool cells_post(bool, const uint16_t* = nullptr, int = 0) { return false; }
    static constexpr void cells_hold(const FrameSources&, const uint16_t* = nullptr, int = 0) {}
    static constexpr void cells_drop() {}
    static constexpr int cells_texts() { return 0; }
    static constexpr int cells_widest(int w) { return w; }
    static constexpr int64_t cells_rest() { return 0; }
    static constexpr bool picture_waits() { return false; }
    static constexpr void tick(bool) {}
    static constexpr void cells_spent(int64_t) {}
    static constexpr bool lends_words() { return false; }
    static constexpr bool draws_saver() { return false; }
    static constexpr bool cpu_saver() { return true; }
    static constexpr bool cpu_frames() { return true; }
    static constexpr bool draws_over_mv() { return true; }
    static constexpr uint32_t directs() { return 0; }
    static constexpr void ahead_put(const FrameSources&, uint16_t, int64_t&, int64_t) {}
    static constexpr bool page_take(const Frame&, const FrameSources&, uint32_t) { return false; }
    static constexpr void page_free() {}
    static constexpr bool master_copy(const FrameSources&, uint16_t, uint32_t, bool = false) { return false; }
    static constexpr bool master_copy(const FrameSources&, uint16_t, uint32_t, Rect) { return false; }
    static constexpr void warm_slim(bool, bool) {}
    static constexpr void own_style(bool) {}
    static constexpr void own_leave(bool) {}
    static constexpr bool own_leaving() { return false; }
    static constexpr void copy_slim(uint16_t) {}
    static constexpr int64_t cells_most() { return 0; }
    static constexpr uint32_t cells_done() { return 0; }
    static constexpr uint32_t cells_last(uint16_t) { return 0; }
    static constexpr bool stand_stalled() { return false; }
    static constexpr bool piece_bound(uint16_t) { return false; }
    static constexpr bool copy_owed(uint16_t, uint32_t) { return false; }
    static constexpr int send_ticks(int64_t) { return 40; }
    static constexpr int copy_rows(uint16_t, Rect = {}) { return 0; }
    static constexpr int copy_in(uint16_t, Rect) { return 0; }
    static constexpr bool master_whole(const FrameSources&, uint16_t, uint32_t) { return true; }
    static constexpr bool master_copying(const FrameSources&, uint16_t, uint32_t) { return false; }
    static constexpr bool master_owed(const FrameSources&, uint16_t, uint32_t) { return false; }
    static constexpr void late_copies(const uint16_t*, int) {}
    static constexpr bool pin_view(uint16_t, uint32_t, const PaintedExt* = nullptr) { return false; }
    static constexpr void unpin_view() {}
    static constexpr bool rest_keep(uint16_t, uint32_t) { return false; }
    static constexpr bool pane_held(int, uint32_t, uint32_t) { return true; }
    static constexpr bool rest_warm() { return false; }
    static constexpr bool spans() { return false; }
    static constexpr int painted_key(uint16_t) { return 0; }
    static constexpr bool pair_even(uint16_t, uint32_t) { return true; }
    static constexpr void master_warm(const FrameSources&, uint16_t, uint32_t, int64_t&, bool = false) {}
    static constexpr void master_pieces(const FrameSources&, uint16_t, Rect, int64_t&) {}
    static constexpr bool pieces_rows(const FrameSources&, uint16_t, Rect) { return true; }
    static constexpr void span_keys(const uint16_t*, int, bool) {}
    static constexpr int64_t paint_unspent(const FrameSources&, const uint16_t*, int, bool) { return 0; }
    static constexpr AheadMark ahead_mark() { return {}; }
    static constexpr void paint_since(const FrameSources&, const uint16_t*, int, const AheadMark&,
                                      const uint16_t* = nullptr, const uint32_t* = nullptr, int = 0)
    {
    }
    static constexpr int64_t tick_budget() { return 0; }
    static constexpr int64_t spare_room() { return 0; }
    static constexpr bool window_fits(int64_t) { return false; }
    static constexpr void lyric_window(int64_t, bool = false) {}
    static constexpr void lyric_slow() {}
    static constexpr void lyric_wait() {}
    bool paint_whole(const FrameSources&, uint16_t layer, uint32_t version, Rect rows = {}) const
    {
        return layer_whole(layer, version, rows);
    }
    Frame& next() { return fr_[fi_ ^ 1]; }
    const Frame& next() const { return fr_[fi_ ^ 1]; }
    const Frame& base() const { return fr_[fi_]; }
    Rect diff(Frame& f, const FrameSources& src, Rect extra);
    Rect cpu(const Frame& f, const FrameSources& src, Presenter& p, FrameHooks& h, bool sole = false);
    void shown(Frame& f, bool commit, Rect drawn);
    void owe(Frame& f) const;
    void direct(Rect r)
    {
        draws_++;
        pend_ = pend_.unite(r);
        stray_ = stray_.unite(r);
        owed_ = {};
        due_ = false;
    }
    void full_redraw()
    {
        draws_++;
        pend_ = stray_ = kScreen;
        due_ = false;
        slices_ = 0;
    }
    Shown show(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FrameHooks& h, const ShowOpts& o);
    int warm_rows(const Frame& f, const FrameSources& src) { return frame_warm_rows(f, src, sc_); }
    int warm_show(const Frame& f, const FrameSources& src, Surface to);
    static size_t lock_saver_code();
    static constexpr bool after() { return false; }
    static constexpr bool holds_down() { return false; }
    void lost() {}
    void page_cpu(const char*) {}
    static constexpr bool page_direct() { return true; }
    void page_owed(const char*, const char*) {}
    FrameScratch& scratch() { return sc_; }
    const FrameScratch& scratch() const { return sc_; }
    void fade_reserve(size_t n) { sc_.fade_reserve(n); }
    bool ok() const { return ok_; }
    bool due() const { return due_; }
    static constexpr void drop_held() {}
    static constexpr bool book_waits() { return false; }
    static constexpr bool book_take() { return true; }
    static constexpr void book_over() {}
    static constexpr bool book_back() { return false; }
    static constexpr bool book_out() { return false; }
    static constexpr bool book_shorts() { return false; }
    static constexpr uint32_t book_short(const uint32_t*) { return 0; }
    static constexpr bool word_rooms() { return false; }
    static constexpr void word_room(int, int) {}
    static constexpr bool word_short(int, int, int) { return false; }
    static void take_screen(Presenter& p, Rect r, const Surface& to, int x0, int y0);
    static constexpr void scheme_hold() {}
    static constexpr bool scheme_holding() { return false; }
    static constexpr void scheme_end() {}
    void lend(FramePlane level, FramePlane composite, FramePlane menu = {})
    {
        if (sc_.lend(level, composite, menu))
            place();
    }
    void hold_windows(bool on);
    void spare_windows(uint16_t from, int n) { sc_.spare_windows(from, n); }
    bool spare_owes(size_t px, bool none) const { return sc_.spare_owes(px, none); }
    void spare_open(size_t px) { sc_.spare_open(px); }
    void spare_grow(size_t px, size_t part) { sc_.spare_grow(px, part); }
    bool copy_lacks(const Op& q, uint32_t ground, const FrameSources& src) const
    {
        return frame_copy_lacks(q, ground, src, sc_);
    }
    void copy_step(const Op& q, uint32_t ground, const FrameSources& src, int rows)
    {
        frame_copy_step(q, ground, src, sc_, rows);
    }
    void shows_own(bool on) { shows_own_ = on; }
    uint32_t draws() const { return draws_; }
    Frame& spare()
    {
        if (!loose_)
            return next();
        pend_ = kScreen;
        return fr_[fi_];
    }
    void differs(const Frame& f, const FrameSources& src, DamageList& out);
    static constexpr bool keeps()
    {
        return std::is_same_v<Presenter, RotPresenter> || std::is_same_v<Presenter, PresenterT<R565, Rows>>;
    }
    bool seed(const Frame& f, const FrameSources& src, uint16_t layer, uint32_t version, const Presenter& p);

private:
    struct WarmSet {
        WarmBy by = WarmBy::HomeRest;
        Warm owner = Warm::Rest;
        const FrameSources* src = nullptr;
        std::vector<uint16_t> ids;
    };
    static constexpr int kStills = 4;
    Rect slice(Frame& f, int n);
    template <class P> void tell(P& p, bool all, const DamageList& parts, uint32_t was);
    void place();
    void place(const WarmSet& s, uint16_t id);
    void shed_own();
    std::vector<WarmSet> sets_;
    std::vector<uint16_t> visited_;
    Frame fr_[2];
    int fi_ = 0;
    Rect pend_, owed_, own_;
    Rect stills_[kStills];
    int still_n_ = 0, slices_ = 0;
    uint32_t take_ = 0;
    FrameScratch sc_;
    int64_t band_ns_ = 0;
    uint32_t draws_ = 0;
    Rect stray_;
    bool ok_ = true, due_ = false, src_said_ = false, shows_own_ = false, loose_ = false;
};

#ifdef FD_GL
class GlBackend;
using Backend = GlBackend;
#else
using Backend = CpuBackend;
#endif

}

#ifdef FD_GL
#include "glbackend.h"
#endif
