#pragma once
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "../audio/src/stretch.h"
#include "../core/input.h"
#include "../core/press.h"
#include "../core/scroll.h"
#include "../core/tween.h"
#include "../gfx/backdrop.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/glyph.h"
#include "../gfx/shape.h"
#include "../gfx/wrap.h"
#include "../bt/bt.h"
#include "../lib/lrc.h"
#include "btstate.h"
#include "favorites.h"
#include "frame.h"
#include "list.h"
#include "player.h"
#include "roles.h"
#include "rows.h"
#include "scrollbar.h"
#include "size.h"
#include "tiles.h"
#include "webmodel.h"

namespace fd {

std::string format_time(int64_t ms);
constexpr int kSpeedSteps = 6;
constexpr uint16_t kSpeedPct[kSpeedSteps] = {75, 100, 125, 150, 175, 200};
static_assert(kSpeedPct[0] == fa::kStretchMin && kSpeedPct[kSpeedSteps - 1] == fa::kStretchMax,
              "the speed steps span the stretch range");
extern const char* const kSpeedFace[kSpeedSteps];
const char* speed_face(uint32_t pct);
bool speed_step(uint64_t pct);
Dir lyric_dir(const Lyrics& l, uint32_t* first = nullptr);
Dir lyric_line_dir(std::string_view line, Dir lyric);
std::unique_ptr<Image> screen_frame();

struct KeySeek {
    int dir = 0;
    int64_t pos = -1, dur = 0;
};

constexpr bool kQuadDim = board::kBackend == board::BackendKind::Gl;

struct NpParts {
    int content = 256, back = 256, rings = 256, status = 256, title = 256, top = 256;
    fx top_dy = 0;
    const Image* ground = nullptr;
    int ground_a = 0;
    bool bare = false;
};

struct NpLay {
    fx art, art_x, art_top, bar_gap, progress_y, time_y, text_x, text_right, from_y, artist_y, album_y, title_y;
    fx next_x, next_y, next_pitch, time_right, ring_y, ring_nav_y, ring_x[3], slot_y[4], slot_nav_y[4], slot_x0;
    fx lyric_x, lyric_top, lyric_bottom, lyric_nav_bottom, lyric_cap, seek_x0, seek_x1, seek_bottom;
    fx mark_dx, mark_dy, mark_x, mark_y, mark_clip;
    int next_count, next_nav_count, rest_count, rest_nav_count, mark_art;
    bool column, land, narrow;
};

constexpr NpLay np_form(bool bottom)
{
    const bool land = landscape();
    NpLay l{};
    l.art = land ? tok::npArtLand : bottom ? tok::npArtRow : tok::npArt;
    l.art_x = land ? tok::npArtXLand : tok::npArtX;
    l.art_top = land ? tok::npArtTopLand : tok::npArtTop;
    l.bar_gap = land ? tok::npProgressYLand - tok::npArtTopLand - tok::npArtLand : tok::npBarGap;
    l.progress_y = land ? tok::npProgressYLand : bottom ? tok::npProgressYRow : tok::npProgressY;
    l.time_y = land ? tok::npTimeBaselineLand : tok::npTimeBaseline;
    l.text_x = land ? tok::npTextXLand : tok::npTextX;
    l.text_right = land ? tok::canvasW - tok::edge : tok::npTextRight;
    l.from_y = land ? tok::npFromBaselineLand : tok::npFromBaseline;
    l.artist_y = land ? tok::npArtistYLand : tok::npArtistY;
    l.album_y = land ? tok::npAlbumYLand : tok::npAlbumY;
    l.title_y = land ? tok::npTitleYLand : bottom ? tok::npTitleYRow : tok::npTitleY;
    l.next_x = land ? tok::npTextXLand + tok::npNextIndentLand : tok::npTextX + tok::npNextIndent;
    l.next_y = land ? tok::npNextBaselineLand : l.title_y + tok::npNextDrop;
    l.next_pitch = land ? tok::npNextLinePitchLand : tok::npNextLinePitch;
    l.ring_y = land ? tok::npRingYLand : tok::npRingY;
    l.ring_nav_y = land ? tok::npRingYLand - tok::npRingY + tok::npRingNavY : tok::npRingNavY;
    l.column = kNpForms && !bottom;
    l.narrow = l.column && tok::npSlotEnd + tok::npRing / 2 > l.progress_y + kOne;
    l.land = land;
    l.ring_x[0] = l.column ? tok::npRingCx2 : land ? tok::npRingCx0Land : tok::npRingCx0;
    l.ring_x[1] = l.column ? tok::npRingCx2 : land ? tok::npRingCx1Land : tok::npRingCx1;
    l.ring_x[2] = land ? tok::npRingCx2Land : tok::npRingCx2;
    l.slot_x0 = tok::npRingCx2 - tok::npMarkHit / 2;
    l.lyric_x = land ? tok::npTextXLand : tok::edge;
    l.lyric_top = land ? tok::npLyricTopLand : tok::npTextTop;
    l.lyric_bottom = land ? tok::npLyricBottomLand : l.column ? l.ring_y + tok::npRing / 2 : tok::npLyricBottom;
    l.lyric_nav_bottom = l.column ? tok::canvasH - tok::navH : l.lyric_bottom;
    l.lyric_cap = land ? tok::canvasW - tok::scrollbar_width : tok::scrollbar_x;
    l.seek_x0 = land ? tok::npSeekBandX0Land : tok::npSeekBandX0;
    l.seek_x1 = land ? tok::npSeekBandX1Land : bottom ? tok::npSeekBandX1Row : tok::npSeekBandX1;
    l.seek_bottom = land ? tok::npSeekBandBottomLand : bottom ? tok::npSeekBandBottomRow : tok::npSeekBandBottom;
    l.mark_art = land || l.column ? 0 : 1;
    l.mark_dx = land       ? tok::canvasW - tok::edge - tok::npRing
                : l.column ? tok::npRingCx2 - tok::npRing / 2
                           : tok::tileLGutter;
    l.mark_dy = land ? tok::npNextBaselineLand : l.column ? tok::npSlotEnd + tok::npRing / 2 : 0;
    l.mark_x = l.mark_art * (l.art_x + l.art) + l.mark_dx + tok::npRing / 2;
    l.mark_y = l.mark_art * (l.art_top + l.art) + l.mark_dy - tok::npRing / 2;
    l.mark_clip = land || l.column ? l.mark_dx - tok::statusGap : tok::npTextRight;
    l.time_right = l.narrow ? l.mark_clip : tok::canvasW - tok::edge;
    fx top = l.art_top + tok::npRing / 2, nav_end = std::min(tok::npSlotEnd, l.ring_nav_y);
    for (int i = 0; i < 3; i++) {
        l.slot_y[i] = l.column ? top + (tok::npSlotEnd - top) * i / 3 : l.ring_y;
        l.slot_nav_y[i] = l.column ? top + (nav_end - top) * i / 3 : l.ring_nav_y;
    }
    l.slot_y[3] = l.column ? tok::npSlotEnd : l.mark_y;
    l.slot_nav_y[3] = l.column ? nav_end : l.mark_y;
    l.next_count = (land ? tok::npNextCountLand : l.column ? tok::npNextCountSide : tok::npNextCount) >> kFxBits;
    l.next_nav_count = (land ? tok::npNextCountLand : l.column ? tok::npNextNavCountSide : tok::npNextNavCount) >> kFxBits;
    auto rest = [&](int n, fx ring) {
        while (kNpForms && !land && !l.column && l.next_y + n * l.next_pitch <= ring + tok::npRing / 2)
            n++;
        return n;
    };
    l.rest_count = rest(l.next_count, l.ring_y);
    l.rest_nav_count = rest(l.next_nav_count, l.ring_nav_y);
    return l;
}

inline constexpr NpLay kNpForm[2] = {np_form(false), np_form(kNpForms)};

constexpr int kNpNextMost = std::max({kNpForm[0].next_count, kNpForm[1].rest_count, kNpForm[1].rest_nav_count});

inline const NpLay& np_lay() { return kNpForm[np_bottom()]; }

class NowPlaying {
public:
    enum class Act {
        None,
        Back,
        Queue,
        Favorite,
        LyricsSheet,
        Lyrics,
        Controls,
        SkipBack,
        SkipAhead,
        Speed,
        Artist,
        Album
    };
    enum Line { kLineTitle, kLineArtist, kLineAlbum };
    enum WakeBand { kWakeTop, kWakeText, kWakeArt, kWakeTimes, kWakeTitle, kWakeNext, kWakeRings, kWakeBands };
    enum NpPart {
        kPartStatus,
        kPartArtist,
        kPartAlbum,
        kPartArt,
        kPartBar,
        kPartTimeL,
        kPartTimeR,
        kPartTitle,
        kPartNext,
        kPartShuffle,
        kPartRings,
        kParts
    };

    NowPlaying(Fonts& f, TileCache& t, GlyphCache& g) : fonts_(f), tiles_(t), glyphs_(g)
    {
        press_[kMarkPress].scaled = true;
        size_t n = (size_t)(tok::nameLines >> kFxBits);
        glow_text_room(title_text_, n);
        for (Drop* d : {&drops_[0], &drops_[1], &drop_hold_, &kept_.drop, &slot_drop_})
            d->room(n);
    }
    void set_player(Player* p) { player_ = p; }
    void sync(int64_t now);
    void track_changed(int64_t now);
    void rows_changed();
    void from_changed();
    bool next_moved();
    void next_changed();
    enum Site : uint8_t {
        kSiteInvalidate,
        kSiteFullRedraw,
        kSiteNextChanged,
        kSiteSync,
        kSiteTrackChanged,
        kSiteTrackLyrics,
        kSiteRowsChanged,
        kSiteSlideCommit,
        kSiteArtIn,
        kSiteDrawText,
        kSiteDrawRow,
        kSiteLyricsMode,
        kSiteWrapPlain,
        kSiteLyricsChanged,
        kSiteLyricsRetimed,
        kSiteDrawPlain,
        kSiteBackdropSet,
        kSiteBackdropNone,
        kSiteMixTake,
        kSiteLyricsIdle,
        kSiteLyricsSlide,
        kSiteLyricsBackdrop,
        kSiteLyricsPress,
        kSiteGlowDraw,
        kSiteDrawStatus,
        kSiteStaleIdle,
        kSiteStaleStatus,
        kSiteStaleLyric,
        kSiteLandSlide,
        kSiteLandDrag,
        kSitePressDown,
        kSiteReleasePresses,
        kSiteTouched,
        kSiteUnidle,
        kSiteClearTitleFocus,
        kSiteResetFocus,
        kSiteToggleRing,
        kSiteToggleRingNext,
        kSiteLyricsDrag,
        kSiteLyricsUp,
        kSiteLyricsTap,
        kSiteEventUp,
        kSiteEventSlide,
        kSiteEventGlow,
        kSiteEventFocus,
        kSiteEventDrag,
        kSiteEventCut,
        kSiteEventTap,
        kSiteEndIdle,
        kSiteEndBackdrop,
        kSiteEndPress,
        kSiteEndGlow,
        kSiteEndSlide,
        kSiteTwinEnd,
        kSiteSetFolded,
        kSiteDropFolded,
        kSiteBackdropFrom,
        kSiteLandBackdrop,
        kSiteHand,
        kSiteHandNext,
        kSitePromoteNext,
        kSiteFadeHanded,
        kSiteDropNext,
        kSiteDropHanded,
        kSiteDropBackdrop,
        kSiteTrimHanded,
        kSiteTrimNext,
        kSiteCancelGlow,
        kSiteCancelSlide,
        kSiteShotText,
        kSiteShotView,
        kSiteSetNav,
        kSiteFavoriteChanged,
        kSiteStepBackdrop,
        kSiteStepEndIdle,
        kSiteStepEndBackdrop,
        kSiteStepEndPress,
        kSiteStepEndGlow,
        kSiteStepEndSlide,
        kSiteContentGlow,
        kSiteShotAlbum,
        kSitePadPlain,
        kSitePadTitle,
        kSitePadRing,
        kSiteLandKept,
        kSiteDropView,
        kSiteRestWhole,
        kSiteLyricsSheet,
        kSites
    };
    static constexpr const char* kSiteName[] = {"invalidate", "full_redraw", "next_changed", "sync", "track_changed",
                                                "track_lyrics", "rows_changed", "slide_commit", "art_in", "draw_text",
                                                "draw_row", "lyrics_mode", "wrap_plain", "lyrics_changed",
                                                "lyrics_retimed", "draw_plain", "backdrop_set", "backdrop_none",
                                                "mix_take", "lyrics_idle", "lyrics_slide", "lyrics_backdrop",
                                                "lyrics_press", "glow_draw", "draw_status", "stale_idle",
                                                "stale_status", "stale_lyric", "land_slide", "land_drag",
                                                "press_down", "release_presses", "touched", "unidle",
                                                "clear_title_focus", "reset_focus", "toggle_ring", "toggle_ring_next",
                                                "lyrics_drag", "lyrics_up", "lyrics_tap", "event_up", "event_slide",
                                                "event_glow", "event_focus", "event_drag", "event_cut", "event_tap",
                                                "end_idle", "end_backdrop", "end_press", "end_glow", "end_slide",
                                                "twin_end", "set_folded", "drop_folded", "backdrop_from",
                                                "land_backdrop", "hand", "hand_next", "promote_next", "fade_handed",
                                                "drop_next", "drop_handed", "drop_backdrop", "trim_handed", "trim_next",
                                                "cancel_glow", "cancel_slide", "shot_text", "shot_view", "set_nav",
                                                "favorite_changed", "step_backdrop", "step_end_idle",
                                                "step_end_backdrop", "step_end_press", "step_end_glow",
                                                "step_end_slide", "content_glow", "shot_album",
                                                "pad_plain", "pad_title", "pad_ring", "land_kept", "drop_view",
                                                "rest_whole", "lyrics_sheet"};
    static_assert(std::size(kSiteName) == kSites);
    void invalidate(const char* site, bool full = false)
    {
        note_by(site, full);
        mark(full ? kSiteFullRedraw : kSiteInvalidate);
    }
    std::string sites_line() const;
    const std::string& sites_taken() const { return sites_taken_; }
    void shot_sites(bool on) { sites_shot_ = on; }
    uint32_t marks() const { return marks_; }
    uint32_t site_compares() const { return compares_; }
    int64_t render_ground() const { return ground_; }
    bool dirty() const { return dirty_; }

    void render(Canvas& c, int64_t now, bool hide_focus, bool backdrop = true,
                uint32_t under = palette(dark_scheme()).bg, NpParts parts = {}, Rect band = kScreen);
    enum class OpsMode : uint8_t { Shown, Covered, Bare, Held, Ground };
    void step(int64_t now);
    void cover_ahead(int64_t now, bool entering);
    bool near_stale() const;
    void covers_seen();
    void covers_drop();
    void set_covers_ahead(bool on) { covers_ahead_ = on; }
    void set_rest_whole(bool whole);
    bool cover_owed() const;
    void cover_ready(const std::string& id, const std::string& ref);
    int art_slots(uint16_t* layer, uint32_t* ver, int cap) const;
    static constexpr int kStages = 4, kStageSaver = 3;
    static constexpr int64_t kSheetHoldMs = 500, kSheetRushMs = 400, kSheetLeadFrames = 2,
                             kSheetLayFrames = 6;
    enum class LyrGate : uint8_t { Ask, Pose, Wait, Force };
    static constexpr int kSheets = 3, kLyrSheets = 2 * kSheets, kLyrLines = 26, kViewOps = 12, kTailOps = 3;
    static constexpr int kLyrOps = 8 + 1 + 1 + 4;
    static constexpr int kColumnLines = 20, kLyrQuads = kColumnLines + 7 + 6 * 7, kLyrQuadAt = 302 + 2 * Frame::kOps;
    int lyric_quads() const { return (int)lyr_draws_.size(); }
    void lyric_tick(LyrGate gate, uint32_t whole, bool warm, bool ahead, bool owed, int64_t tick, int64_t now);
    void lyric_still() { sheet_more_ = false; }
    bool sheet_laid(int64_t now) const { return sheet_laid_at_ == now; }
    bool lyric_waits() const { return !lyr_spare_; }
    bool column_waits(int64_t now) const { return lyr_wait_at_ >= 0 && now - lyr_wait_at_ < kSheetHoldMs; }
    bool line_owed() const { return lyr_wait_at_ >= 0 || lyr_short_; }
    bool sheet_more() const { return sheet_more_; }
    uint32_t sheet_ver() const { return sheet_ver_; }
    bool lyric_slow() const { return lyr_spare_ && words_moving(kWordsRestMs, true); }
    void set_lyric_late(bool on) { lyr_late_ = on; }
    bool lyric_late() const { return lyr_late_ && held_view_.on; }
    void lyric_behind(int64_t now);
    bool lines_step(int64_t now);
    int lyric_sheets(uint16_t* id, int cap) const;
    int lyric_owed(uint16_t* id, int cap) const;
    int lyric_keys(uint16_t* id, uint32_t* ver, int cap) const;
    Rect plain_seen() const { return plain_.src; }
    bool lyric_short() const
    {
        return lyr_short_ || (plain_shown() && plain_text() && !(plain_.live && plain_.full));
    }
    bool lyric_whole() const;
    void lyric_cut() { lyr_raster_ = true; }
    void lyric_wake();
    void lyric_in(bool on, bool unseen, bool cuts, bool lit, int64_t now);
    void lyric_leave(int64_t now);
    void lyric_trim(uint32_t whole);
    bool rest_key(uint16_t& layer, uint32_t& ver) const;
    bool sheet_rects(uint16_t id, const Rect*& out, int& n) const;
    void stage(int i, std::shared_ptr<const Image> g) { stage_[i] = std::move(g); }
    bool stage_layer(int i, uint16_t& layer, uint32_t& ver) const;
    void status_step(int64_t now, bool first = false);
    uint32_t status_ver() const { return kept_.status ? kept_.status_ver : status_ver_; }
    int status_alpha() const { return status_a_; }
    void set_scrimmed(bool on) { scrimmed_ = on; }
    bool interacting(int64_t now) const;
    bool by_ops() const { return kQuadDim || !lyrics_shown(); }
    int text_ahead() const { return kept_.text >= 0 ? text_slot_ : ahead_ ? text_slot_ ^ 1 : -1; }
    int text_slot() const { return text_slot_; }
    void set_keep(bool on);
    bool kept_text() const { return kept_.text >= 0; }
    bool kept() const { return kept_.text >= 0 || kept_.status; }
    bool kept_moves() const
    {
        return kept_.text >= 0 && (kept_.drop.art != text_art() || kept_.drop.side != drop_ref(screen_text()).side);
    }
    void land_kept(bool text, bool status);
    uint32_t rest_bd_ver() const { return rest_bd_ver_; }
    bool np_retained(const Op& o, RetainedOps& out) const;
    int np_refused(const Op& o) const;
    Rect glow_box() const;
    int press_boxes(Rect* out, int64_t now) const;
    Rect glow_ink_box() const;
    static constexpr int kTextBoxH = std::max(
        902, std_px(fx_div(fx_int(902), fx_int(3)) + std::max(0, kNpNextMost - 3) * kNpForm[0].next_pitch +
                         (kNpNextMost > 3 ? kNpForm[0].next_pitch / 2 : 0)));
    static constexpr int kGlowBoxH =
        std::max(178, std_px(fx_div(fx_int(178), fx_int(3)))) +
        ((tok::nameLines >> kFxBits) - 1) * face_rows(std_text_px(tok::type_npViewTitle_size));
    static constexpr int kGlowPad = 24;
    int mix_recipe(uint32_t ver, uint16_t* layer, uint32_t* lver, int* a, uint32_t& fill) const
    {
        if (mix_rec_.pending || mix_rec_.at != ver || !bd_frame(kBdFrames - 1))
            return 0;
        for (int k = 0; k < mix_rec_.n; k++) {
            layer[k] = mix_rec_.layer[k];
            lver[k] = mix_rec_.ver[k];
            a[k] = mix_rec_.a[k];
        }
        fill = mix_rec_.fill;
        return mix_rec_.n;
    }
    uint32_t ops_gen() const { return ops_gen_; }
    bool np_damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const;
    bool np_gap(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const;
    int np_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const;
    int np_gap_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const;
    Rect status_rect() const;
    Rect back_rect() const;
    int cover_on() const;
    const Image* ground_shown() const;
    int ground_dim() const { return bd_ && bd_drawn_.a >= 256 && bd_drawn_.old_a <= 0 ? bd_drawn_.dim : -1; }
    bool ground_plain(uint16_t& layer, uint32_t& ver) const;
    bool ground_half(uint16_t& layer, uint32_t& ver) const;
    int kept_art() const { return art_keep_ >= 0 && cover_ver_[art_keep_] == art_keep_ver_ ? art_keep_ : -1; }
    void set_keep_cover(bool on);
    void land_cover();
    Rect status_box() const;
    void ops(Frame& f, OpsMode m, uint16_t first, int alpha = 256, bool glow = true, bool lines = true,
             bool strip = true) const;
    void lyric_ops(Frame& f, uint16_t first, Rect in = kScreen, int alpha = 256) const;
    void strip_op(Frame& f, uint16_t id, Rect in, int alpha) const;
    void set_apart(bool on) { apart_ = on; }
    bool apart() const { return apart_; }
    void set_strip_apart(bool on) { strip_apart_ = on; }
    bool strip_apart() const { return strip_apart_; }
    bool strip_turned(int64_t now) const;
    void skip_lines(bool on) { skip_lines_ = on; }
    void skip_strip(bool on) { skip_strip_ = on; }
    bool slides_alone(int64_t now) const;
    bool np_layer(uint16_t id, LayerRef& r) const;
    bool np_extent(uint16_t id, PaintedExt& e) const;
    bool np_extent_at(uint16_t id, uint32_t v, PaintedExt& e) const;
    static constexpr int kHeldLayers = 5, kFadeKeys = 6;
    static_assert(kFadeKeys >= 4 + 2, "a key for two sheets of each size, the rest layer and the status");
    int fade_keys(uint16_t* id, uint32_t* ver, int cap) const;
    void hold_view(bool glow, bool land);
    void drop_view();
    void see_view();
    void see_held();
    bool view_seen() const { return seen_view_.on; }
    bool glow_seen() const { return title_glow_.key() == seen_view_.glow_key; }
    int seen_layers(uint16_t* layer, PaintedExt* ext, int cap) const;
    const std::vector<Op>& seen_ops() const { return seen_view_.ops; }
    bool take_view();
    void forget_view();
    bool view_held() const { return held_view_.on; }
    int held_layers(uint16_t* layer, uint32_t* ver, int cap) const;
    bool held_other(uint16_t layer, uint32_t ver) const;
    Painted np_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a);
    void np_kept(uint16_t id, uint32_t v);
    int column_top() const;
    void wake_bands(Rect* out) const;
    void part_rects(Rect* out) const;
    bool cover_shown() const;
    bool hold_drop();
    bool unhold_drop();
    bool drop_held() const { return drop_held_; }
    bool drop_ready() const
    {
        return drop_held_ && drop_hold_.drop >= 0 && &drop_ref(screen_text()) == &drop_hold_;
    }
    void cut_rows(std::vector<Rect>& out) const;
    void lay_lyrics(Canvas& c, int64_t now);
    Rect art_rect() const;
    int art_row_y() const;
    void set_art_hole(bool on) { art_hole_ = on; }
    size_t fit_held_bytes() const
    {
        size_t n = 0;
        for (const Image& f : fit_)
            n += mem::block(f.mem.capacity() * sizeof(Image::T));
        return n;
    }
    void hold_art()
    {
        art_track_ = shown_.track;
        art_from_ = -1;
    }
    void hold_fade();
    void land_fade(bool touched);
    void skip_fade();
    void drop_fade();
    uint64_t content_key(bool lines = true) const;
    bool render_awake(Canvas& c, int64_t now, Rect band);
    void twin_begin();
    bool twin_band(Canvas& c, int64_t now, Rect band);
    void twin_end();
    Rect lyric_band() const;
    struct PageKey {
        static constexpr int kApart = 3;
        uint32_t track = 0xFFFFFFFFu;
        int view = -1;
        bool strip_apart = false;
        uint64_t ticks = 0, ring = 0, status = 0, art = 0, line = 0, look = 0, slide = 0;
        uint64_t words = 0;
        int64_t words_pos = 0;
        size_t rows = 0;
        int thumb = 0;
        bool operator==(const PageKey& o) const
        {
            return track == o.track && view == o.view && ticks == o.ticks && ring == o.ring && status == o.status &&
                   art == o.art && line == o.line && look == o.look && slide == o.slide && words == o.words &&
                   rows == o.rows && thumb == o.thumb && strip_apart == o.strip_apart;
        }
    };
    struct PageMoving {
        bool ring[3] = {};
        bool idle = false, look = false, line = false, art = false;
        bool any() const { return ring[0] || ring[1] || ring[2] || idle || look || line || art; }
    };
    PageMoving page_moving(int64_t t) const;
    PageKey page_key(int64_t t, const PageKey* at = nullptr) const;
    int page_band(const PageKey& a, const PageKey& b, Rect (&out)[3]);
    int64_t page_due(int64_t pos, int64_t seen_at, int64_t now) const
    {
        int64_t land_end = drag_.land_at + (tok::motion_npSlideLand >> kFxBits);
        if (page_moving(now).any() || (!lyrics_shown() && drag_.land_at >= 0 && drag_.landed_at < 0 && now < land_end))
            return now;
        bool words = words_moving();
        if (apart_ && (words || lyr_moving(now) || lyr_wait_at_ >= 0 || lyr_short_))
            return now;
        if (words)
            return now + kWordsPageMs;
        if (rows_left())
            return now;
        int64_t line = plain_cpu() ? plain_fade_.due_at(now) : lyric_due(pos, seen_at, now), tick = ticks_due(now);
        if (tick >= 0)
            tick = std::max(tick + 8, now + 16);
        int64_t due = line < 0 ? tick : tick < 0 ? line : std::min(line, tick), hold = -1;
        if (drag_.target != kNone && shown_.track == drag_.target && drag_.shown_at >= 0)
            hold = std::max(drag_.up_at + (tok::motion_npSlideTextDelay >> kFxBits), drag_.shown_at);
        else if (drag_.target != kNone && drag_.landed_at >= 0)
            hold = drag_.landed_at + drag_.cap;
        return hold <= now ? due : due < 0 ? hold : std::min(due, hold);
    }
    static constexpr int64_t kStillPassNs = 1000000;
    void rows_ahead();
    void land(int64_t now);
    bool tick_due(int64_t now) const { return ticking() && now >= next_tick_; }
    void tick_now() { next_tick_ = -1; }
    bool focus_stale(int64_t now) const { return focus_at(now) != focus_drawn_; }
    bool ring_owed(int64_t now) const { return !by_ops() && focus_stale(now); }
    void hold_lines(bool on, int64_t now);
    void render_ticks(Canvas& c, int64_t now, int oy);
    void render_status(Canvas& c, int64_t now);
    static void icons(std::vector<Icon>& out);
    void warm(const std::string& artist, const std::string& album, const std::string& title,
              const std::vector<std::string>& next, std::vector<WarmText>& out) const;
    void warm_shown(std::vector<WarmText>& out) const;
    static void warm_lyrics(const Lyrics& l, Dir d, int line, bool shown, std::vector<WarmText>& out);
    void set_backdrop(std::shared_ptr<BdImage> img, int64_t now, bool cut = false, int64_t at = -1, bool late = false);
    void set_folded(const BdImage* of, std::shared_ptr<const Image> f)
    {
        if (!bd_ || bd_.get() != of || bd_->folded == f || !bd_->plain ||
            (f && (f->w != bd_->plain->w || f->h != bd_->plain->h)))
            return;
        bd_->folded = std::move(f);
        bd_->gen++;
        mark(kSiteSetFolded);
    }
    void drop_folded()
    {
        bd_prev_fold_.reset();
        if (!bd_ || !bd_->folded)
            return;
        bd_->folded.reset();
        bd_->gen++;
        mark(kSiteDropFolded);
    }
    void backdrop_from(int64_t at)
    {
        mix_flush(band_.now);
        if (bd_ || mix_ || bd_prev_)
            bd_fade_at_ = at;
        bd_deferred_ = false;
        mark(kSiteBackdropFrom);
    }
    void backdrop_done(int64_t at)
    {
        backdrop_from(at);
        if (handed_from_ >= 0)
            handed_from_ = at;
    }
    bool backdrop_seen() const { return bd_seen_; }
    void backdrop_unseen(int64_t now)
    {
        bd_seen_ = false;
        status_step(now, true);
    }
    bool backdrop_waits() const { return bd_ && !bd_seen_ && !handed_ && !next_ && !mix_ && !bd_prev_; }
    void land_backdrop(int64_t now)
    {
        mix_flush(band_.now);
        if (!backdrop_waits())
            return;
        bd_seen_ = true;
        bd_fade_at_ = now;
        bd_deferred_ = false;
        mark(kSiteLandBackdrop);
    }
    void hand(std::shared_ptr<const Image> g, uint64_t key, bool blur, int64_t from)
    {
        mix_flush(band_.now);
        handed_ = std::move(g);
        strip_forget();
        bd_gen_++;
        handed_key_ = key;
        handed_blur_ = blur;
        handed_from_ = from;
        handed_out_ = -1;
        mark(kSiteHand);
    }
    void hand_next(std::shared_ptr<const Image> g, uint64_t key, int64_t at)
    {
        mix_flush(band_.now);
        next_ = std::move(g);
        strip_forget();
        next_key_ = key;
        next_at_ = at;
        next_out_ = false;
        mark(kSiteHandNext);
    }
    void promote_next()
    {
        mix_flush(band_.now);
        if (!next_ || next_out_) {
            drop_next();
            return;
        }
        handed_ = std::move(next_);
        bd_gen_++;
        handed_key_ = next_key_;
        handed_blur_ = false;
        handed_from_ = -1;
        handed_out_ = -1;
        mark(kSitePromoteNext);
    }
    void fade_handed(int64_t at)
    {
        mix_flush(band_.now);
        if (!handed_ || handed_out_ >= 0)
            return;
        handed_out_ = at;
        next_out_ = next_ != nullptr;
        mark(kSiteFadeHanded);
    }
    void drop_next()
    {
        mix_flush(band_.now);
        if (next_)
            mark(kSiteDropNext);
        next_.reset();
    }
    void drop_handed()
    {
        if (!handed_ && !next_)
            return;
        mix_flush(band_.now);
        if (handed_ || next_) {
            mark(kSiteDropHanded);
            bd_gen_++;
        }
        handed_.reset();
        next_.reset();
    }
    bool handed() const { return handed_ != nullptr; }
    uint64_t handed_key() const { return handed_ ? handed_key_ : 0; }
    uint64_t next_key() const { return next_ ? next_key_ : 0; }
    int64_t next_at() const { return next_ ? next_at_ : -1; }
    const Image* next_image() const { return next_.get(); }
    bool handed_blur() const { return handed_blur_; }
    const Image* handed_image() const { return handed_.get(); }
    static void shade(Canvas& c, const fd::Backdrop& b, Rect clip = kScreen);
    static const int* backdrop_shade();
    SideSlots side_slots() const;
    static const int* backdrop_folded();
    static std::shared_ptr<BdImage> test_image(std::shared_ptr<const fd::Backdrop> x, uint64_t key = 0,
                                               bool fold = false);
    std::shared_ptr<const BdImage> backdrop_ref() const { return bd_; }
    void drop_backdrop()
    {
        band_ = MixBand{};
        bd_.reset();
        bd_gen_++;
        bd_prev_.reset();
        bd_prev_fold_.reset();
        mix_.reset();
        handed_.reset();
        next_.reset();
        bd_fade_at_ = -1;
        bd_deferred_ = false;
        mark(kSiteDropBackdrop);
    }
    bool trim_due(int64_t now) const
    {
        int64_t fade = tok::motion_backdropFade >> kFxBits;
        return (next_ && handed_ && !bd_ && !next_out_ && now - next_at_ >= fade) ||
               (handed_ && handed_out_ >= 0 && now - handed_out_ >= fade);
    }
    void trim_backdrop(int64_t now)
    {
        if (bd_hold_ >= 0)
            return;
        if (band_.f && trim_due(now))
            mix_flush(now);
        if (next_ && handed_ && !bd_ && !next_out_ && now - next_at_ >= (tok::motion_backdropFade >> kFxBits)) {
            handed_ = std::move(next_);
            handed_key_ = next_key_;
            handed_blur_ = false;
            handed_from_ = -1;
            handed_out_ = -1;
            mark(kSiteTrimHanded);
        }
        if (handed_ && handed_out_ >= 0 && now - handed_out_ >= (tok::motion_backdropFade >> kFxBits)) {
            if (next_out_)
                next_.reset();
            handed_ = std::move(next_);
            handed_key_ = next_key_;
            handed_blur_ = false;
            handed_from_ = handed_ ? next_at_ : -1;
            handed_out_ = -1;
            next_out_ = false;
            mark(kSiteTrimNext);
        }
        if (backdrop_fading(now))
            return;
        if (bd_)
            handed_.reset();
        if (!mix_ && !bd_prev_)
            return;
        mix_.reset();
        bd_prev_.reset();
        bd_prev_fold_.reset();
        bd_fade_at_ = -1;
    }
    int test_backdrop_frames() const { return !!mix_ + !!bd_prev_; }
    std::array<int, 4> test_bd(int64_t now) const
    {
        Backdrop b = backdrop(now);
        return {b.a, b.old_a, b.dim, b.hand};
    }
    bool test_hand_timed() const { return handed_from_ >= 0 || handed_out_ >= 0; }
    const std::string& test_from() const { return shown_.from; }
    BackdropProgram test_program(int64_t now) const { return backdrop_program(backdrop(now)); }
    const Image* backdrop_old() const { return bd_prev_.get(); }
    const Image* shot_mix() const { return mix_.get(); }
    std::string shot_ticks_left(int64_t now) const { return ticks_at(now).left; }
    std::string shot_ticks_rem(int64_t now) const { return ticks_at(now).rem; }
    int shot_ticks_fill(int64_t now) const { return ticks_at(now).fill; }
    PlayState shot_status_play() const { return status_play(); }
#ifndef FD_ALSA
    void shot_land_next() { land_next_ = true; }
    int shot_sheets();
#endif
    bool has_backdrop() const { return bd_ || mix_ || bd_prev_; }
    const BdImage* backdrop_image() const { return band_.f ? band_.img.get() : bd_.get(); }
    std::shared_ptr<BdImage> backdrop_shared() const { return band_.f ? band_.img : bd_; }
    const BdImage* test_shown() const { return bd_.get(); }
    void set_mix_bands(bool on) { mix_bands_ = on; }
    void set_fold_room(std::function<bool()> room) { fold_room_ = std::move(room); }
    void set_freed(std::function<void()> f) { freed_ = std::move(f); }
    void set_strip_under(std::function<bool(int64_t, const Image*&, uint32_t&)> f) { strip_under_ = std::move(f); }
    bool prev_fold_held() const { return bd_prev_fold_ != nullptr; }
    bool mix_band_due() const { return band_.f != nullptr; }
    int64_t mix_band_t1() const { return band_.t1; }
    int mix_band_row() const { return band_.f ? band_.row : -1; }
    void mix_band(int64_t now);
    void mix_flush(int64_t now);
    static constexpr int kFrameSpans = 4;
    int frame_spans(std::pair<const void*, size_t>* out, uint64_t& sig) const
    {
        int n = 0;
        sig = bd_ ? (bd_->key * 1000003u) ^ bd_->gen ^ 1 : 1;
        auto add = [&](const Image* img) {
            if (!img || img->mem.empty())
                return;
            out[n] = {img->mem.data(), img->mem.size() * sizeof(img->mem[0])};
            sig = (sig * 1000003u) ^ (uint64_t)(uintptr_t)out[n].first ^ ((uint64_t)out[n].second << 32);
            n++;
        };
        const Image* was = mix_ ? mix_.get() : bd_prev_.get();
        if (bd_) {
            add(bd_->plain.get());
            add(bd_->folded.get());
        }
        add(was);
        if (!was)
            add(handed_.get());
        if (!bd_)
            add(next_.get());
        return n;
    }
    const NpParts& drawn_parts() const { return parts_; }
    void draw_backdrop(Canvas& c, int64_t now, Rect r, Rect skip = {});
    bool backdrop_dimmed(int64_t now) const { return backdrop(now).dim > 0; }
    int64_t backdrop_at() const { return bd_fade_at_; }
    int backdrop_ms() const { return bd_ms_; }
    bool backdrop_runs(int64_t now) const { return bd_hold_ < 0 && backdrop_fading(now); }
    bool backdrop_held() const { return bd_hold_ >= 0; }
    void hold_backdrop(int64_t now)
    {
        if (bd_hold_ < 0 && backdrop_fading(now))
            bd_hold_ = bd_now(now);
    }
    void free_backdrop(int64_t now)
    {
        int64_t at = std::exchange(bd_hold_, -1);
        if (at < 0)
            return;
        for (int64_t* t : {&bd_fade_at_, &handed_from_, &handed_out_, &next_at_})
            if (*t >= 0)
                *t = *t >= at ? std::max(*t, now) : *t + now - at;
        if (band_.f) {
            if (band_.at >= 0)
                band_.at += now - band_.t1;
            band_.t1 = band_.now = now;
        }
    }
    bool backdrop_deferred() const { return bd_deferred_; }
    bool backdrop_stale(int64_t now) const;
    bool backdrop_fading(int64_t now) const
    {
        now = bd_now(now);
        int64_t fade = tok::motion_backdropFade >> kFxBits;
        return ((bd_ || mix_ || bd_prev_) && bd_fade_at_ >= 0 && now - bd_fade_at_ < bd_ms_) ||
               (handed_ && !bd_ && handed_from_ >= 0 && now - handed_from_ < fade) ||
               (handed_ && handed_out_ >= 0 && now - handed_out_ < fade) ||
               (next_ && handed_ && !bd_ && now - next_at_ < fade);
    }
    Rect update(Canvas& c, int64_t now);
    static constexpr int kDueBands = 2;
    int due_bands(int64_t now, Rect* out) const;
    void update_band(Canvas& c, int64_t now, uint32_t under, NpParts parts, Rect band);
    bool stale(int64_t now);
    bool in_motion(int64_t now) const;
    int64_t motion_end(int64_t now) const;
    bool animating(int64_t now, bool backdrop = true) const;
    bool moving(int64_t now, bool backdrop = true) const;
    bool press_moving(int64_t now) const { return pressing(now) || title_glow_.moving(now); }
    bool idle_moving(int64_t now) const { return !idle_fade_.done(now); }
    void set_hide(bool on, int64_t now);
    void hide_hold(bool on, int64_t now);
    int source_lines() const { return more_songs() ? np_lay().rest_count : np_lay().next_count; }
    bool more_shown(int64_t now) const { return alpha256(more_alpha(now)) > 0; }
    bool idle_fades_alone(int64_t now) const;
    bool art_due() const { return art_track_ != kNone && art_drawn_; }
    bool art_ramping(int64_t now) const
    {
        return art_track_ != kNone && art_track_ == shown_.track && !variant_ && art_from_ >= 0 &&
               now - art_from_ < (tok::motion_t7Fade >> kFxBits);
    }
    bool line_due() const { return line_moved() && !lines_still(); }
    bool line_sliding(int64_t now) const { return slide_at_ >= 0 && now - slide_at_ < slide_d_; }
    int page_line() const { return lyrics_shown() ? lyric_index() : kNoLyrics; }
    int64_t sung_ms() const;
    uint64_t page_sung() const { return words_seen(sung_ms_).key; }
    uint32_t page_backdrop() const { return bd_gen_; }
    bool page_strip_stale(int64_t now) const { return strip_stale(now); }
    bool lyr_moving(int64_t now) const
    {
        return line_sliding(now) ||
               (plain_shown() && (plain_scroll_.moving() || (plain_drag_ && touch_down_))) || edge_owed(now);
    }
    bool plain_dragging() const { return plain_drag_ && touch_down_; }
    bool edge_dragging() const { return plain_dragging() && plain_edge_.on(); }
    bool lyric_parted() const { return lyr_in_ > LyrIn::Hold; }
    bool lyr_changing(int64_t now) const
    {
        return lyr_moving(now) || lyr_in_ > LyrIn::Hold || plain_fade_.fading(now) || words_moving(kWordsRestMs);
    }
    bool words_moving(int64_t ahead = 0, bool letters = false) const;
    bool line_soon(int64_t now, int64_t ahead) const
    {
        int64_t due = line_due(player_ ? player_->position_ms() : 0, now, now);
        return due >= 0 && due - now < ahead;
    }
    void follow_song(int64_t now);
    void set_seen(int64_t ms) { seen_ms_ = ms; }
    bool dim_moving(int64_t now) const
    {
        int64_t t = dim_back_ < 0 ? now : 2 * dim_back_ - now;
        return dim_.dur > 0 && t >= dim_.start && !dim_.done(t);
    }
    bool ticking() const;
    int64_t wake_at(int64_t pos, int64_t seen_at, int64_t now) const;
    int64_t slide_due(int64_t pos, int64_t seen_at, int64_t now) const;
    Act event(const Event& e, int64_t now);
    Act pad(PadKey k, int64_t now);
    int ring_focus() const { return title_focus_ ? -1 : ring_; }
    void ring_center(int i, fx& x, fx& y) const;
    bool idle() const { return idle_; }
    void mark_times() { seek_dirty_ = true; }
    void cancel_touch()
    {
        for (Press& p : press_)
            p.drop();
        if (title_glow_.off())
            mark(kSiteCancelGlow);
        if (plain_drag_)
            mark(kSiteLyricsUp);
        touch_down_ = plain_down_ = plain_drag_ = plain_caught_ = false;
        plain_scroll_.end_drag();
        seek_dirty_ = seek_dirty_ || seeking_;
        seeking_ = false;
        if (drag_.live || drag_.d != 0 || slide_busy())
            mark(kSiteCancelSlide);
        if (drag_.target != kNone)
            drag_.touch = drag_.armed = drag_.live = drag_.locked = false;
        else
            drag_ = Slide{};
    }
    void set_slide_ok(bool on) { slide_ok_ = on; }
    void set_bottom_band(bool on) { bottom_band_ = on; }
    bool slide_live() const { return drag_.live; }
    bool slide_touch() const { return drag_.touch; }
    uint32_t slide_start() const { return drag_.start; }
    fx slide_offset(int64_t now) const;
    bool slide_commit(int dir, int64_t cap);
    uint32_t slide_target() const { return drag_.target; }
    PrevTo slide_prev_to() const { return drag_.prev_to; }
    bool slide_busy() const { return drag_.up || drag_.land_at >= 0 || drag_.target != kNone; }
    bool slide_held(int64_t now) const;
    void slide_step(int64_t now);
    bool seeking() const { return seeking_; }
    bool touching() const { return touch_down_; }
    bool seek_band_hit(const Event& e) const;
    int64_t seek_target() const;
    void shuffle_key(int64_t now);
    void repeat_key(int64_t now);
    const char* repeat_word() const;
    const char* shuffle_word() const;
    const char* fav_verb() const;
    void touched(int64_t now);
    void unidle(int64_t now);
    void set_battery(const BatteryLook* battery) { battery_ = battery; }
    void set_bluetooth(const bool* glyph) { bt_glyph_ = glyph; }
    void set_link(const bool* glyph) { link_glyph_ = glyph; }
    void set_wifi(const int* level) { wifi_glyph_ = level; }
    void set_key_seek(const KeySeek* k) { key_seek_ = k; }
    void key_seek_moved() { seek_dirty_ = true; }
    void set_clock(const std::string* clock, const bool* percent, const int* volume = nullptr)
    {
        clock_ = clock;
        percent_ = percent;
        volume_ = volume;
    }
    StatusLook status_look() const;
    void set_art(const PhoneArt* a) { art_ = a; }
    void art_moved() { art_gen_++; }
    void set_hearts(const Hearts* h) { hearts_ = h; }
    void set_service_heart(const int* state, const std::string* path)
    {
        svc_heart_ = state;
        svc_path_ = path;
    }
    void set_lyrics(const Lyrics* l) { lyrics_ = l; }
    void set_lyric_dir(Dir d, bool hidden)
    {
        (lyr_live_ ? live_dir_ : lyr_dir_) = d;
        (lyr_live_ ? live_hidden_ : lyr_hidden_) = hidden;
    }
    void keep_lyrics(Lyrics& l);
    void set_wrap_clock(std::function<int64_t()> c) { wrap_clock_ = std::move(c); }
    bool plain_wrapped() const { return lyrics_ && plain_track_ == lyrics_->track && plain_next_ >= plain_count(); }
    void set_lyrics_mode(bool on);
    bool lyrics_mode() const { return lyrics_mode_; }
    bool lyrics_shown() const { return lyrics_mode_ && !variant_; }
    void set_dim(bool on, int64_t now, int ms = 0, Curve c = Curve::Linear)
    {
        if (ms > 0)
            dim_.run(now, dim_at(now), on ? kOne : 0, ms, c);
        else
            dim_.set(on ? kOne : 0);
        dim_back_ = -1;
    }
    void shift_dim(int64_t by) { dim_.start += by; }
    void mirror_dim(int64_t now)
    {
        if (dim_back_ >= 0)
            dim_.start += 2 * (now - dim_back_);
        dim_back_ = dim_back_ < 0 ? now : -1;
    }
    void hold_dim(int64_t now)
    {
        dim_.set(dim_at(now));
        dim_back_ = -1;
    }
    fx test_dim(int64_t now) const { return dim_at(now); }
    fx test_idle_alpha(int64_t now) const { return idle_alpha(now); }
    int64_t test_next_tick() const { return next_tick_; }
    bool test_pressed(int i) const { return press_[i].held(); }
    void lyrics_changed();
    void lyrics_retimed();
    Scroll& plain_scroll() { return plain_scroll_; }
    const Scroll& plain_scroll() const { return plain_scroll_; }
    pos64 plain_offset() const { return plain_scroll_.pos(); }
    ThumbFade& thumb_fade() { return plain_fade_; }
    const ThumbFade& thumb_fade() const { return plain_fade_; }
    int wraps() const { return wraps_; }
    int lyric_shown() const { return lyrics_shown() ? line_shown_ : kNoLyrics; }
    const std::string& lyric_text() const;
    bool mark_shown() const { return !variant_ && !lyrics_mode_ && mark_; }
    bool mark_hit(fx x, fx y, int64_t now) const;
    bool art_hit(fx x, fx y) const;
    void mark_tap(fx& x, fx& y) const;
    void art_tap(fx& x, fx& y) const;
    void set_mark_live(bool on) { mark_live_ = on; }
    void shot_text(const std::string& title, const std::string& next, bool set_next)
    {
        if (!title.empty())
            shown_.title = title;
        if (set_next) {
            shown_.next = next;
            shown_.later.fill(next);
        }
        mark(kSiteShotText);
    }
    bool shows(uint32_t key) const { return !variant_ && shown_.key == key; }
    Heart heart() const
    {
        if (remote_track(shown_.track))
            return svc_heart() == 1 ? Heart::Favorite : Heart::None;
        return hearts_ ? hearts_->of(shown_.track) : Heart::None;
    }
    bool heart_shown() const
    {
        return (variant_ && !web_src_) || (shown_.track != kNone && (!remote_track(shown_.track) || svc_heart() >= 0));
    }
    uint32_t shown_track() const { return variant_ && !web_src_ ? kNone : shown_.track; }
    const std::string& shown_next() const { return shown_.next; }
    const std::string& shown_later(int i) const { return shown_.later[(size_t)i]; }
    void shot_lyric_line(int line) { shot_line_ = line; }
    void shot_album(const std::string& album)
    {
        shown_.album_title = album;
        mark(kSiteShotAlbum);
    }
    bool shot_album_cut() const;
    void shot_view(const std::string& artist, uint32_t dur)
    {
        if (!artist.empty())
            shown_.artist = artist;
        if (dur)
            shown_.dur = dur;
        mark(kSiteShotView);
    }
    void set_nav(bool on)
    {
        if (pend_on_)
            drop_pend();
        if (on != nav_)
            mark(kSiteSetNav);
        nav_ = on;
    }
    bool nav() const { return nav_; }
    bool nav_pending() const { return pend_on_; }
    void set_nav_pend(bool on, int64_t now);
    void drop_pend();
    void nav_land();
    uint16_t rest_layer() const;
    struct PendLook {
        NowPlaying& np;
        explicit PendLook(NowPlaying& n) : np(n) { np.pend_swap(); }
        ~PendLook() { np.pend_swap(); }
        PendLook(const PendLook&) = delete;
        PendLook& operator=(const PendLook&) = delete;
    };
    std::string shown_path() const { return variant_ ? std::string() : shown_.path; }
    std::string shown_service() const { return variant_ ? std::string() : shown_.service; }
    std::string shown_art() const { return variant_ ? std::string() : shown_.art; }
    const std::string& shown_title() const { return shown_.title; }
    void favorite_changed() { mark(kSiteFavoriteChanged); }
    void phone_changed()
    {
        fit_ring();
        invalidate("phone_changed");
    }
    void web_changed()
    {
        fit_ring();
        invalidate("web_changed");
    }
    void set_phone(const BtPhone* p, BtSend* send)
    {
        phone_ = p;
        send_ = send;
    }
    void set_phone_track(bool on) { phone_track_ = on; }
    void set_switching(bool on) { switching_ = on; }
    void set_browser(const std::string* line) { browser_ = line; }
    void set_air(const std::string* word) { air_ = word; }
    void set_phone_from(const std::string* line) { phone_from_ = line; }
    void set_web(const WebNow* w, WebSend* send)
    {
        web_ = w;
        web_send_ = send;
    }
    void set_web_track(bool on) { web_track_ = on; }
    bool want_variant() const { return (phone_ && phone_track_) || (web_ && web_track_); }
    bool variant_due() const { return want_variant() != variant_ || (variant_ && web_src_ != web_track_); }
    bool variant() const { return variant_; }
    bool web_shown() const { return variant_ && web_src_ && web_; }
    void set_variant(bool v, int64_t now);
    void reset_focus(int64_t now);
    bool knob_shown(int64_t now) const;
    int64_t knob_end() const;
    int focus_at(int64_t now) const { return knob_shown(now) && !title_focus_ && ring_shown(ring_) ? ring_ : -1; }
    void knob_on(int64_t now) { knob_at_ = now; }
    void clear_title_focus();
    bool title_focused() const { return title_focus_; }
    bool title_pressed() const;
    bool backdrop_pressed() const;
    bool line_area(int line, fx& x0, fx& y0, fx& x1, fx& y1) const;
    int line_at(fx x, fx y) const;
    int pressed_line() const { return touch_down_ ? line_ : (int)kLineTitle; }
    void set_lines(bool artist, bool album)
    {
        lines_[0] = artist;
        lines_[1] = album;
    }
    bool mark_pressed() const { return touch_down_ && mark_down_ && !reveal_ && !seeking_ && mark_live_ && mark_shown(); }
    void hold_presses(int64_t now)
    {
        for (Press& p : press_)
            p.hold(now);
    }
    bool presses_rest(int64_t now) const
    {
        if (touch_down_)
            return false;
        for (const Press& p : press_)
            if (!p.rest(now))
                return false;
        return true;
    }
    void settle_presses()
    {
        for (Press& p : press_) {
            p.reset();
            p.draw(0);
        }
    }
    const Press& press(int i) const { return press_[i]; }
    int64_t press_due(int64_t now) const;
    static constexpr int kBackPress = 3;
    static constexpr int kMarkPress = 4;
#if FD_DEVCTL
    int ring_at(fx x, fx y) const { return ring_hit(x, y); }
    bool book_shown() const { return book_rings(); }
    bool phone_rings() const { return phone_shown(); }
    bool ring_area(int i, fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        const NpLay& l = np_lay();
        const fx* r = l.ring_x;
        if (i < 0 || i > 2 || !ring_shown(i))
            return false;
        if (l.column) {
            x0 = l.slot_x0;
            x1 = tok::canvasW;
            y0 = slot_edge(i);
            y1 = slot_edge(i + 1);
            return x0 < x1 && y0 < y1;
        }
        fx lo = r[0] - (r[1] - r[0]) / 2, hi = r[2] + (r[2] - r[1]) / 2, a = (r[0] + r[1]) / 2, b = (r[1] + r[2]) / 2;
        x0 = i == 0 ? lo : i == 1 ? a : b;
        x1 = i == 0 ? a : i == 1 ? b : hi;
        y0 = title_bottom();
        y1 = 2 * ring_y() - next_base(std::max(next_lines() - 1, 0));
        if (bottom_band_)
            y1 = std::min(y1, tok::canvasH - tok::gesture_bottom);
        return x0 < x1 && y0 < y1;
    }
    bool mark_area(int64_t now, fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        if (!mark_live_ || !(slide_held(now) ? held_mark_ : mark_shown()))
            return false;
        if (np_lay().column) {
            x0 = np_lay().slot_x0;
            x1 = tok::canvasW;
            y0 = slot_edge(3);
            y1 = slot_edge(4);
            return x0 < x1 && y0 < y1;
        }
        fx half = tok::npMarkHit / 2, my = np_lay().mark_y + np_lay().mark_art * art_du();
        x0 = std::max(np_lay().mark_x - half, np_lay().art_x + np_lay().art);
        x1 = std::min(np_lay().mark_x + half, tok::canvasW);
        y0 = my - half;
        y1 = my + half;
        return x0 < x1;
    }
    void art_area(fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        x0 = np_lay().art_x;
        x1 = x0 + np_lay().art;
        y0 = np_lay().art_top + art_du();
        y1 = y0 + np_lay().art;
    }
    void title_area(fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        x0 = np_lay().text_x;
        x1 = tok::canvasW - tok::edge;
        y0 = np_lay().title_y - fx_mul(tok::capHeight, tok::type_npViewTitle_size) + title_du();
        y1 = title_bottom();
    }
    bool seek_area(fx& x0, fx& y0, fx& x1, fx& y1) const
    {
        if (lyrics_shown() || (variant_ && !web_src_) || !player_ || shown_.track == kNone || shown_.dur == 0)
            return false;
        x0 = np_lay().seek_x0;
        x1 = np_lay().seek_x1;
        y0 = np_lay().progress_y + art_du();
        y1 = np_lay().seek_bottom + title_du();
        return true;
    }
#endif
    static constexpr Role kArtistRole{tok::type_npViewArtist_size, weight_of(tok::type_npViewArtist_style),
                                      case_of(tok::type_npViewArtist_case), tok::type_npViewArtist_alpha, tok::tracking};
    static constexpr Role kAlbumRole{tok::type_npViewAlbum_size, weight_of(tok::type_npViewAlbum_style),
                                     case_of(tok::type_npViewAlbum_case), tok::type_npViewAlbum_alpha, tok::tracking};
    static constexpr Role kTitleRole{tok::type_npViewTitle_size, weight_of(tok::type_npViewTitle_style),
                                     case_of(tok::type_npViewTitle_case), tok::type_npViewTitle_alpha, tok::tracking};
    static constexpr Role kNextRole{tok::type_npViewNext_size, weight_of(tok::type_npViewNext_style),
                                    case_of(tok::type_npViewNext_case), tok::type_npViewNext_alpha, tok::tracking};
    static constexpr Role kTimeRole{tok::type_npViewTime_size, weight_of(tok::type_npViewTime_style),
                                    case_of(tok::type_npViewTime_case), tok::type_npViewTime_alpha, tok::tracking};

    static constexpr int kNoLyrics = -2;
    struct ColumnRow {
        int line, y0, y1;
        fx top, h, a_old, a_new;
        bool form_change;
        int side;
    };
    bool sliding() const { return slide_at_ >= 0; }
    int64_t slide_at() const { return slide_at_; }
    int slide_ms() const { return slide_at_ >= 0 ? slide_d_ : 0; }
    void end_slide() { slide_at_ = -1; }
    const std::vector<ColumnRow>& column_rows() const { return col_rows_; }
    struct RowDraw {
        int line, x64, width64, base;
        Rect clip;
        bool plain;
        int px, up, down, y0, y1;
    };
    const std::vector<RowDraw>& row_draws() const { return row_draws_; }
    struct Form {
        int line;
        bool big;
        fx rest, top;
        int rows;
        fx pitch, alpha;
        Rect clip;
        uint8_t role = 0;
    };
    struct FormKey {
        const void *lyrics = nullptr, *size = nullptr, *lay = nullptr;
        uint32_t track = 0, rev = 0;
        int line = kNoLyrics, wraps = 0;
        fx end = 0, room = 0;
        Dir dir = Dir::Ltr;

        bool operator==(const FormKey& o) const
        {
            return lyrics == o.lyrics && size == o.size && lay == o.lay && track == o.track && rev == o.rev &&
                   line == o.line && wraps == o.wraps && end == o.end && room == o.room && dir == o.dir;
        }
    };
    fx column_bottom() const { return col_bottom_; }
    struct Shown {
        uint32_t track = 0xFFFFFFFFu;
        uint32_t album = 0xFFFFFFFFu;
        uint32_t dur = 0;
        uint32_t key = 0;
        std::string artist, album_title, title, next, from, img, path, service, art;
        std::array<std::string, std::max(kNpNextMost - 1, 1)> later;
        bool book = false, stretch = false, alone = false;
        bool operator==(const Shown& o) const
        {
            return track == o.track && album == o.album && dur == o.dur && key == o.key && artist == o.artist &&
                   album_title == o.album_title && title == o.title && next == o.next && later == o.later &&
                   from == o.from && img == o.img && path == o.path && service == o.service && art == o.art &&
                   book == o.book && stretch == o.stretch && alone == o.alone;
        }
    };
    Rect text_box(const Shown& s) const;
    Rect text_ink_box(const Shown& s) const;
    void next_ahead(bool on);

private:
    void mark(Site s)
    {
        dirty_ = true;
        sites_[s >> 6] |= 1ull << (s & 63);
        marks_++;
    }
    void unmark()
    {
        dirty_ = false;
        sites_ = {};
        by_n_ = 0;
    }
    struct MarkKeep {
        bool dirty = false;
        std::array<uint64_t, 2> sites{};
    };
    MarkKeep hold_marks()
    {
        MarkKeep k{dirty_, sites_};
        dirty_ = false;
        sites_ = {};
        return k;
    }
    void put_marks(const MarkKeep& k)
    {
        dirty_ = k.dirty;
        sites_ = k.sites;
    }
    void note_by(const char* site, bool full);
    void take_sites();
    void fade_line(int64_t now);
    struct Slide {
        bool touch = false, armed = false, locked = false, live = false, up = false, cut = false;
        fx d = 0, from = 0;
        uint32_t start = kNone, next = kNone, prev = kNone, target = kNone;
        PrevTo prev_to = PrevTo::ByTime;
        int dir = 0;
        int64_t up_at = -1, land_at = -1, landed_at = -1, shown_at = -1, cap = 0;
    };
    struct Backdrop {
        int a = 0, old_a = 0, dim = 0, hand = 0;
        bool operator==(const Backdrop& o) const
        {
            return a == o.a && old_a == o.old_a && dim == o.dim && hand == o.hand;
        }
    };
    Shown current(bool ahead = false) const;
    struct Drop;
    const Drop& drop_ref(const Shown& t) const;
    static int bt_glyph_px(int side) { return std::min(px(tok::npBtGlyph), side); }
    const Drop& screen_drop() const;
    int drop_of(const Shown& t, Drop& d) const;
    int art_dy() const;
    int text_art() const;
    fx art_du() const;
    int art_side() const;
    int art_row_side() const;
    int art_cut() const { return np_art_px() - art_side(); }
    int under_dy() const { return art_dy() - art_cut(); }
    int title_dy() const;
    int title_add() const;
    int title_split(fx times) const;
    int next_split() const;
    fx cut_du() const;
    fx title_du() const;
    const Image* fit_art(int slot, const Image* src, int side, uint64_t gen);
    void draw_lines(Canvas& c, const TextStyle& st, const std::string& s, const TextBlock& b, int x64, int base, int gap,
                    int a, Rect clip, bool cull = false);
    size_t title_glow_text(const Shown& t, const Drop& d, int dy);
    bool glow_cut(const Drop& d) const;
    static int glow_head(int line) { return line == kLineTitle ? 3 : line; }
    static const Role& glow_role(int line)
    {
        return line == kLineArtist ? kArtistRole : line == kLineAlbum ? kAlbumRole : kTitleRole;
    }
    const Shown& screen_text() const { return slide_held(slide_now_) ? held_ : shown_; }
    fx ring_y() const { return nav_ ? np_lay().ring_nav_y : np_lay().ring_y; }
    fx lyric_end() const { return nav_ ? np_lay().lyric_nav_bottom : np_lay().lyric_bottom; }
    fx lyric_room() const { return np_lay().column ? lyric_end() : tok::npLyricBottom; }
    fx slot_y(int i) const { return nav_ ? np_lay().slot_nav_y[i] : np_lay().slot_y[i]; }
    fx slot_edge(int i) const
    {
        if (i <= 0)
            return np_lay().art_top;
        if (i >= 4 && !np_lay().narrow)
            return slot_y(3) + (slot_y(3) - slot_y(2)) / 2;
        if (i >= 4)
            return bottom_band_ ? tok::canvasH - tok::gesture_bottom : tok::canvasH;
        return (slot_y(i - 1) + slot_y(i)) / 2;
    }
    int slots_on(const Shown& t) const;
    bool slot_took(fx x, fx y) const { return np_lay().column && (mark_down_ || ring_hit(x, y) >= 0); }
    int next_lines() const { return nav_ ? np_lay().next_nav_count : np_lay().next_count; }
    bool more_songs() const { return hide_ && kNpForms && !np_lay().column; }
    int laid_lines() const
    {
        return !more_songs() || variant_ ? next_lines() : nav_ ? np_lay().rest_nav_count : np_lay().rest_count;
    }
    fx more_alpha(int64_t now) const { return more_songs() ? std::max<fx>(0, kOne - 2 * hide_alpha(now)) : 0; }
    fx next_base(int i) const { return np_lay().next_y + i * np_lay().next_pitch; }
    fx title_bottom() const;
    void note_next();
    void slide_lock();
    void slide_aim();
    void covers(int64_t now);
    void draw_cover(Canvas& c, uint32_t track, int x, int y, int side, int a, bool shown);
    int art_in(int64_t now);
    void draw_times(Canvas& c, int64_t now, int oy = 0);
    void times_drawn(int64_t now);
    bool held_times(int64_t now, int64_t& pos, int64_t& dur) const;
    bool buffering_shown() const
    {
        return !variant_ && !seeking_ && !key_seeking() && player_ && player_->buffering() &&
               player_->playing();
    }
    bool air_shown() const { return !variant_ && air_ && !air_->empty() && player_ && player_->station(); }
    enum class Nout : uint8_t { None, Output, Plug };
    Nout nout_shown() const
    {
        if (seeking_ || key_seeking() || web_shown() || !player_)
            return Nout::None;
        if (player_->no_output())
            return Nout::Output;
        bool plays = phone_shown() ? phone_->playing() : player_->playing();
        return plays && player_->line_open() ? Nout::Plug : Nout::None;
    }
    Nout nout_at(int64_t now) const { return slide_held(now) ? held_nout_ : nout_shown(); }
    Rect bar_rect() const;
    struct RestLook;
    void draw_rings(Canvas& c, int64_t now, bool hide_focus, const RestLook* rest = nullptr);
    struct StatusSeen;
    void draw_status_bar(Canvas& c, int64_t now, const StatusSeen* st = nullptr);
    PlayState status_play() const;
    void toggle_ring(int i, int64_t now);
    bool phone_shown() const { return variant_ && !web_src_ && phone_; }
    bool art_blank() const { return web_shown() && shown_.track == kNone; }
    void web_send(WebCmd cmd, uint32_t seek_ms, bool on, int64_t now);
    int ring_hit(fx x, fx y) const;
    void press_down(fx x, fx y, int64_t now);
    void release_presses(bool tap, int64_t now);
    bool pressing(int64_t now) const;
    bool press_running(int64_t now) const;
    Act lyrics_event(const Event& e, int64_t now);
    fx idle_alpha(int64_t now) const { return idle_fade_.at(now); }
    fx hide_alpha(int64_t now) const
    {
        return hide_ ? std::clamp<fx>(fx_div(idle_alpha(now) - tok::motion_idleAlpha, kOne - tok::motion_idleAlpha), 0, kOne)
                     : kOne;
    }
    bool hidden(int64_t now) const { return alpha256(hide_alpha(now)) == 0; }
    int svc_heart() const
    {
        return svc_heart_ && svc_path_ && !svc_path_->empty() && shown_.path == *svc_path_ ? *svc_heart_ : -1;
    }
    bool book_rings() const { return !variant_ && shown_.book; }
    bool air_alone() const { return !variant_ && shown_.alone; }
    bool ring_shown(int i) const
    {
        if (np_lay().column && lyrics_shown())
            return false;
        if (book_rings())
            return i != 1 || shown_.stretch;
        if (air_alone() && i < 2)
            return false;
        if (phone_shown() && i)
            return i == 1 ? phone_->has_shuffle : phone_->has_repeat;
        return i < (heart_shown() ? 3 : 2);
    }
    void fit_ring()
    {
        if ((book_rings() || variant_) && !ring_shown(ring_))
            ring_ = 0;
    }
    void draw_face(Canvas& c, const char* text, int cx, int cy, int a);
    void draw_text(Canvas& c, const TextStyle& st, const std::string& s, int x64, int base, int a, Rect clip);
    void draw_row(Canvas& c, int line, const GlyphRun& r, int x64, int base, int a, Rect clip, int cap, int y0, int y1);
    struct WordSeg {
        uint16_t row = 0, word = 0;
        int x0 = 0, x1 = 0;
        int32_t at = 0, each = 1, rise_at = 0, move = 1;
    };
    struct WordGlow {
        uint16_t row = 0;
        int x0 = 0, x1 = 0;
        int32_t at = 0, each = 1, rise_at = 0, move = 1, out = 0;
        fx top = 0;
    };
    struct WordPlan {
        std::vector<WordSeg> segs;
        std::vector<WordGlow> glows;
    };
    struct WordTime {
        int64_t at = 0, run = 1;
        int32_t each = 1, move = 1, out = 0;
        fx held = 0;
    };
    struct WordSpan {
        int x0, x1, a;
        fx dy;
    };
    struct RowInk {
        std::vector<uint8_t> m;
        int x = 0, w = 0, up = 0, h = 0;
        bool whole = false;
    };
    struct GlowInk {
        Coverage m;
        int x = 0, y = 0;
        bool made = false;
    };
    struct WordInk {
        int line = kNoLyrics, form = 0;
        std::vector<RowInk> rows;
        std::vector<GlowInk> glows;
    };
    fx rest_alpha() const;
    void row_spans(const Form& f, size_t row, const GlyphRun& r, Rect clip, std::vector<WordSpan>& out) const;
    void draw_words(Canvas& c, const Form& f, size_t row, const GlyphRun& r, int x64, int base, Rect clip, int cap,
                    int y0, int y1);
    int64_t seen_ahead() const;
    int lyric_index() const;
    int64_t line_due(int64_t pos, int64_t seen_at, int64_t now) const;
    int64_t lyric_due(int64_t pos, int64_t seen_at, int64_t now) const;
    struct WordsSeen {
        uint64_t key = 0;
        int64_t next = INT64_MAX, next_letter = INT64_MAX;
        bool moving = false, letters = false;
    };
    WordsSeen words_seen(int64_t pos) const;
    bool words_laid() const;
    bool words_whole() const;
    static constexpr int64_t kWordsRestMs = 500, kWordsPageMs = 12;
    bool words_moved() const;
    Rect words_rect(int64_t from, int64_t to);
    int64_t slide_len(int line) const;
    void step_lyrics(int64_t now);
    bool line_moved() const
    {
        return lyrics_shown() && shown_.track == line_track_ && lyr_wait_at_ < 0 && lyric_index() != line_shown_;
    }
    void draw_mark(Canvas& c, int cx, int cy, fx press, fx level);
    bool has_lyrics() const;
    bool plain_shown() const { return lyrics_shown() && line_shown_ == kNoLyrics && has_lyrics(); }
    bool plain_text() const { return has_lyrics() && lyrics_->lines.empty(); }
    bool plain_cpu() const { return !kQuadDim && lyrics_shown() && lyric_index() == kNoLyrics && plain_text(); }
    bool rows_left() const { return plain_cpu() && !plain_wrapped(); }
    bool plain_on() const
    {
        return !plain_lines_.empty() &&
               (plain_held_ ||
                (lyrics_shown() && (plain_.live || (plain_text() && plain_track_ == lyrics_->track))));
    }
    uint32_t plain_ver() const { return 1 + (uint32_t)plain_lines_.size(); }
    static int plain_right(const GlyphRun& r)
    {
        int right = px(tok::canvasW - tok::edge);
        return std::max(right, std::min(px(tok::scrollbar_x), right + ((r.ink_right64 + 63) >> 6)));
    }
    bool plain_extent(PaintedExt& e) const;
    Rect plain_damage(uint32_t v0, uint32_t v1) const;
    Painted plain_content(uint32_t v, Canvas& c, int ox, int oy, int a);
    void plain_step(bool waits, int64_t now);
    bool thumb_step(int64_t now, Rect& r);
    fx lyrics_bottom(fx pitch) const;
    enum class LyrView : uint8_t { None, Column, Plain };
    size_t plain_count() const
    {
        return lyrics_->plain.empty() ? 0 : lyrics_->plain.size() + lyrics_->credit.on();
    }
    pos64 plain_top(size_t row) const;
    fx plain_mid(size_t row) const;
    int plain_alpha(size_t row) const;
    pos64 plain_limit() const;
    size_t plain_reach() const;
    void draw_lyrics(Canvas& c, int64_t now);
    LyrView lyric_layout(int64_t now);
    LyrView lyric_view(int64_t now);
    void lyric_reset();
    void lyric_step(int64_t now);
    void lyric_lay(int64_t now);
    FormKey form_key() const;
    bool forms_kept() const;
    void words_lay(int64_t now);
    void lyric_draws(int64_t now);
    bool lyric_ready(int from, int to, int64_t now);
    void lyric_in_end();
    void lyric_fades(int64_t now);
    bool lyric_stale() const;
    static constexpr int kLyrRoles = 3, kWraps = 2 + kLyrRoles;
    static constexpr int kRowTurns = 1, kRoleClearDu = 4;
    static constexpr size_t kRoleRows = 2, kTellRows = 3, kCreditRows = 2;
    static constexpr int64_t kWordLeadMs = 80, kWordLeastMs = 120, kWordSpreadMs = 1600;
    static constexpr int64_t kLetterLeastMs = 260, kLetterMostMs = 600, kLetterStepMs = 50, kSmallStepMs = 100;
    static constexpr int64_t kHeldFromMs = 700, kHeldFullMs = 900, kGlowLeadMs = 200, kGlowOutMs = 700;
    static constexpr int64_t kBackOutMs = 300;
    static constexpr int kGlowCells = 4, kGlowCut = 2, kInkOver64 = 64;
    static constexpr fx kWordRise = kOne * 22 / 10, kGlowGrow = kOne * 65 / 100;
    static constexpr fx kGlowTop = kOne * 3 / 4, kGlowSmall = kOne * 6 / 10;
    static constexpr fx kWordRest = kOne * 45 / 100;
    static int wrap_form(bool big, uint8_t role) { return role ? 1 + role : big; }
    static uint8_t role_of(LrcRoleKind k) { return (uint8_t)(1 + (int)k); }
    const std::vector<GlyphRun>& wrapped(int i, int form);
    std::vector<GlyphRun> credit_runs();
    int lyric_count(bool big) const { return (int)lyrics_->lines.size() + (!big && lyrics_->credit.on()); }
    bool credit_at(int i) const { return i >= 0 && lyrics_ && i == (int)lyrics_->lines.size(); }
    bool lyric_blank(int i) const { return !credit_at(i) && lyrics_->lines[(size_t)i].text.empty(); }
    const LrcRole* lyric_role_at(int i, uint8_t role) const;
    const std::vector<LrcWord>* form_words(int i, int form) const;
    static int64_t words_end(const std::vector<LrcWord>& words);
    WordTime word_time(int line, int form, size_t i, int letters) const;
    const WordPlan* word_plan(int line, int form) const;
    static int word_rise(int form);
    static fx word_dy(int64_t t, int64_t at, int32_t move, int form);
    static std::pair<int64_t, int64_t> seg_span(const WordSeg& s);
    static fx glow_level(const WordGlow& g, int64_t t);
    static int glow_grow(int form, int cut);
    static int glow_reach(int form, int cut);
    bool back_rides(int line) const;
    fx back_alpha(int line) const;
    void word_segs(int line, int form, const std::string& text, WordPlan& out);
    WordInk& word_ink(int line, int form);
    bool cover_row(RowInk& m, const GlyphRun& r);
    std::pair<int, int> glow_span(const GlyphRun& r, const WordGlow& g) const;
    static void blur_ink(Coverage& out, const RowInk& m, int x0, int x1, int form, int cut);
    const RowInk& row_mask(WordInk& w, size_t row, const GlyphRun& r);
    const GlowInk& glow_mask(WordInk& w, size_t i);
    void ink_span(Canvas& c, const RowInk& m, const WordSpan& s, int base);
    void draw_glows(Canvas& c);
    void words_ahead();
    struct LyricBlock {
        int line;
        bool big;
        fx top;
        int rows;
        fx pitch, alpha;
        bool blank = false;
        uint8_t role = 0;
    };
    fx lyric_blocks(int line, std::vector<LyricBlock>& out);
    void pair_blocks(std::vector<LyricBlock>& a, const std::vector<LyricBlock>& b);
    struct ColumnDraw {
        const LyricBlock* fa;
        const LyricBlock* fb;
        fx top, h;
        int side = 0;
        bool cut = false;
    };
    static constexpr int kSheetWraps = 4, kSheetCutRows = 4, kSheetLines = 3;
    static constexpr uint8_t kEdgeRow = 1 + kLyrRoles;
    struct LyrDraw {
        uint16_t layer = 0;
        uint32_t ver = 0;
        int line = 0, x = 0, y = 0, a = 0, scale = 1;
        fx part = 0;
        bool big = false;
        uint8_t lit = 0;
        Rect src, clip;
    };
    struct SheetRow {
        GlyphRun run;
        int x64 = 0, base = 0, x1 = 0;
    };
    struct SheetEntry {
        int line = 0;
        uint8_t kind = 0;
        bool whole = true;
        int row = 0, rows = 0, base = 0, y0 = 0, y1 = 0;
    };
    struct GlowCell {
        int line = 0, form = 0, row = 0, x0 = 0, x1 = 0, x = 0, y = 0;
        size_t at = 0;
        Rect box;
        GlyphRun run;
        Coverage ink;
    };
    struct Sheet {
        std::vector<SheetRow> rows;
        std::vector<SheetEntry> entries;
        std::vector<GlowCell> cells;
        std::vector<Rect> rects;
        uint32_t ver = 0, text = 0;
        int w = 0, h = 0, next = 0;
        bool last = false;
    };
    struct SheetText {
        uint32_t track = kNone, lyrics = kNone, rev = 0;
        Dir dir = Dir::Ltr;
        const SizeTable* size = nullptr;
        std::string title, next;
        bool operator==(const SheetText& o) const
        {
            return track == o.track && lyrics == o.lyrics && rev == o.rev && dir == o.dir && size == o.size &&
                   title == o.title && next == o.next;
        }
    };
    const Sheet* sheet_at(uint16_t id) const;
    int sheet_of(int line, bool big, int* entry = nullptr) const;
    int sheet_on(int line, bool big, int* entry = nullptr) const;
    bool sheet_whole(int line, bool big) const;
    bool sheets_spare(int64_t now, int64_t tick) const;
    int64_t sheet_lead(int64_t tick) const;
    void sheet_marks();
    bool sheets_want(bool big, int lo, int hi, bool ahead, bool force, int64_t now);
    bool timed() const;
    void sheet_text();
    bool sheet_add(Sheet& s, int line, uint8_t kind, const std::vector<GlyphRun>& runs, size_t n, fx pitch, fx mid,
                   bool rtl);
    bool sheet_roles(Sheet& s, int line, int& rows);
    void sheet_glows(Sheet& s, int line);
    bool line_done(int line, bool big) const;
    bool sheet_ready(int line, bool big, int64_t now);
    int sheet_slot(bool big, int lo, int hi) const;
    bool sheet_build(bool big, int from, int lo, int hi, bool cut, bool force, int64_t now);
    bool sheet_extent(uint16_t id, PaintedExt& e) const;
    template <class F> Painted ink_layer(F&& rows);
    Painted sheet_content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a);
    bool row_ink(Canvas& c, const GlyphRun& r, int x64, int base, int a, Rect clip);
    void column_layout(int from, int to, fx p);
    static int form_pen(fx rest, fx top, fx y);
    static fx form_mid(fx pitch, bool big);
    void paint_column(Canvas& c);
    void wrap_plain();
    struct PlainRow {
        int line, base, y0, y1;
        Rect clip;
        bool edge;
    };
    struct EdgeRow {
        int line = -1;
        Rect r;
        bool operator==(const EdgeRow& o) const { return line == o.line && r.y0 == o.r.y0 && r.y1 == o.r.y1; }
    };
    struct PlainEdge {
        EdgeRow at[2], key[2];
        int a = 0, slot = -1;
        uint32_t ver = 0, gen = 0;
        int64_t seen = 0, ask_at = 0;
        bool cut = false;
        Tween fade;

        bool on() const { return at[0].line >= 0 || at[1].line >= 0; }
    };
    struct PlainView {
        Rect src, clip;
        int y = 0, x1 = 0, head = 0;
        uint32_t gen = 0;
        bool full = false, live = false, cold = false;
        PlainEdge edge;
    };
    std::pair<int, int> run_ink(const GlyphRun& r);
    std::pair<int, int> tight_ink(const GlyphRun& r);
    void top_ink(GlyphRun& r);
    void plain_layout(int64_t now);
    bool edge_step(int64_t now);
    bool edge_held() const;
    bool edge_whole() const { return edge_held() && lyr_whole_[plain_.edge.slot] == plain_.edge.ver; }
    bool edge_ready() const { return !plain_.edge.on() || plain_.edge.a >= 256 || edge_whole(); }
    void edge_sheet(int64_t now);
    void edge_draws();
    bool edge_owed(int64_t now) const;
    void paint_plain(Canvas& c, const Rect* part = nullptr);
    Backdrop backdrop(int64_t now) const;
    void paint_backdrop(Canvas& c, const Backdrop& b, Rect r);
    void log_form(const char* form);
    BackdropProgram backdrop_program(const Backdrop& b) const;
    bool fold_cross(const Backdrop& b, const Image* was) const;
    Backdrop backdrop_step(int64_t now);
    bool x888_shade(const Backdrop& b) const;
    struct Ticks {
        std::string left, rem;
        int fill = 0, y = 0, w = 0;
        bool on = false, wide = false;
        bool operator==(const Ticks& o) const
        {
            return left == o.left && rem == o.rem && fill == o.fill && y == o.y && w == o.w && on == o.on &&
                   wide == o.wide;
        }
    };
    Ticks ticks_at(int64_t now) const;
    void ticks_clock(int64_t now, int64_t& pos, int64_t& dur) const;
    int64_t ticks_due(int64_t now) const;
    int64_t tick_after(int64_t now);
    Ticks ticks_of(int64_t pos, int64_t dur, bool buffering, Nout nout) const;
    void paint_ticks(Canvas& c, const Ticks& k, int oy);
    int rem_x64(const Ticks& k);
    int ticks_damage(const Ticks& a, const Ticks& b, Rect* out);
    void ticks_slots(const Ticks& k);
    Rect ticks_rect() const;
    Rect ticks_band() const;
    int strip_low() const;
    bool ticks_owed(int64_t now) const;
    bool page_moved(int64_t now, bool backdrop) const;
    bool page_runs(int64_t now, bool backdrop) const;
    bool moved(int64_t now, bool backdrop) const { return page_moved(now, backdrop) || strip_stale(now); }
    std::string text_key() const;
    const Image* bd_frame(int i) const;
    static uint16_t bd_layer(int i);
    int bd_index(const void* px) const;
    std::shared_ptr<const Image> bd_ptr(int i) const;
    std::shared_ptr<const Image> rest_bd() const;
    void mix_record(const Backdrop& cur);
    int ring_of(const std::shared_ptr<const Image>& g) const;

    Fonts& fonts_;
    TileCache& tiles_;
    GlyphCache& glyphs_;
    Player* player_ = nullptr;
    NpParts parts_;
    Shown shown_, held_;
    int64_t held_pos_ = 0;
    bool held_buf_ = false, held_mark_ = false;
    Nout held_nout_ = Nout::None, nout_drawn_ = Nout::None;
    bool nav_ = false;
    uint32_t next_rev_ = 0, next_remote_ = 0;
    int next_repeat_ = -1;
    int ring_ = 0;
    bool title_focus_ = false;
    int64_t knob_at_ = -1;
    bool idle_ = false, knob_on_ = false;
    int64_t input_at_ = 0;
    Tween idle_fade_;
    bool hide_ = false, reveal_ = false;
    const BatteryLook* battery_ = nullptr;
    BatteryLook battery_drawn_;
    const bool* bt_glyph_ = nullptr;
    bool bt_drawn_ = false;
    const bool* link_glyph_ = nullptr;
    bool link_drawn_ = false;
    const int* wifi_glyph_ = nullptr;
    int wifi_drawn_ = -1;
    const KeySeek* key_seek_ = nullptr;
    bool key_seeking() const { return key_seek_ && key_seek_->dir && (!variant_ || web_src_); }
    const std::string* clock_ = nullptr;
    const bool* percent_ = nullptr;
    const int* volume_ = nullptr;
    int volume_drawn_ = -1;
    std::string clock_drawn_;
    bool percent_drawn_ = false;
    PlayState play_drawn_ = PlayState::None;
    struct StatusSeen : StatusLook {
        int heart = -2;
        bool dark = false;
        bool operator==(const StatusSeen& o) const
        {
            return StatusLook::operator==(o) && heart == o.heart && dark == o.dark;
        }
    } status_seen_;
    StatusSeen status_live(int64_t now) const;
    uint32_t strip_own(int64_t at) const;
    uint32_t strip_mean(const std::shared_ptr<const Image>& img) const;
    uint32_t strip_avg(const Image& img) const;
    uint32_t strip_under_mean(const Image* img, uint32_t gen) const;
    bool strip_dark(int64_t now) const;
    void status_seen_drawn();
    bool dark_drawn_ = false, scrimmed_ = false;
    struct StripMean {
        std::weak_ptr<const Image> of;
        uint32_t rgb = 0;
    };
    mutable StripMean strip_means_[4];
    mutable int strip_mean_at_ = 0;
    std::function<bool(int64_t, const Image*&, uint32_t&)> strip_under_;
    struct StripUnder {
        const Image* of = nullptr;
        uint32_t gen = 0, rgb = 0;
    };
    mutable StripUnder strip_under_rgb_;
    void strip_forget()
    {
        for (StripMean& m : strip_means_)
            m.of.reset();
        strip_under_rgb_ = {};
    }
    int strip_x0_ = -1;
    void strip_from(int x0)
    {
        if (x0 != strip_x0_)
            strip_forget();
        strip_x0_ = x0;
    }
    uint32_t mix_strip_ = 0;
    mutable uint32_t strip_for_ = 0xFFFFFFFFu;
    mutable bool strip_dark_ = false;
    bool strip_stale(int64_t now) const
    {
        if (strip_dark(now) != dark_drawn_)
            return true;
        return (battery_ && *battery_ != battery_drawn_) || (bt_glyph_ && *bt_glyph_ != bt_drawn_) || (wifi_glyph_ && *wifi_glyph_ != wifi_drawn_) ||
               (link_glyph_ && *link_glyph_ != link_drawn_) ||
               (clock_ && *clock_ != clock_drawn_) || (percent_ && *percent_ != percent_drawn_) ||
               (volume_ && *volume_ != volume_drawn_) || status_play() != play_drawn_;
    }
    bool rings_stale() const
    {
        return (svc_heart_ && svc_heart() != heart_drawn_) || (phone_shown() && status_play() != play_drawn_);
    }
    bool status_stale(int64_t now) const { return strip_stale(now) || rings_stale(); }
    const BtPhone* phone_ = nullptr;
    const std::string* browser_ = nullptr;
    const std::string* air_ = nullptr;
    const WebNow* web_ = nullptr;
    WebSend* web_send_ = nullptr;
    const std::string* phone_from_ = nullptr;
    const PhoneArt* art_ = nullptr;
    uint32_t art_gen_ = 0;
    const Hearts* hearts_ = nullptr;
    const int* svc_heart_ = nullptr;
    const std::string* svc_path_ = nullptr;
    int heart_drawn_ = -1, focus_drawn_ = -1;
    void show(Shown n);
    bool lines_still() const { return lines_held_ || lyr_live_; }

    const Lyrics *lyrics_ = nullptr, *lyr_live_ = nullptr;
    Lyrics lyr_kept_;
    int shot_line_ = kNoLyrics;
    Dir lyr_dir_ = Dir::Ltr, live_dir_ = Dir::Ltr;
    bool lyr_hidden_ = false, live_hidden_ = false;
    int line_shown_ = kNoLyrics, slide_from_ = kNoLyrics, slide_d_ = 0;
    bool lyrics_mode_ = false;
    Scroll plain_scroll_{ScrollKind::List};
    Velocity plain_vel_;
    EdgeDrag plain_edge_;
    ThumbMap plain_map() const;
    bool plain_down_ = false, plain_drag_ = false, plain_caught_ = false;
    DragStart plain_start_;
    Thumb plain_bar_, plain_thumb_;
    ThumbFade plain_fade_;
    std::vector<GlyphRun> plain_lines_;
    size_t plain_next_ = 0, plain_from_ = SIZE_MAX;
    int64_t plain_ns_ = 0;
    std::function<int64_t()> wrap_clock_;
    uint32_t plain_track_ = kNone;
    const SizeTable* plain_size_ = nullptr;
    std::vector<std::vector<GlyphRun>> wrap_[kWraps];
    std::vector<uint8_t> wrap_done_[kWraps];
    std::vector<WordPlan> segs_[kWraps];
    std::vector<WordInk> inks_;
    std::vector<LetterBox> letters_;
    std::vector<uint8_t> mix_ink_;
    int64_t words_pos_ = 0;
    uint64_t words_key_ = 0;
    static constexpr int64_t kSongAheadMs = 100, kSongJumpMs = 250, kSongTurnMs = 1000;
    int64_t sung_ms_ = 0, seen_ms_ = 0;
    int64_t song_ms_ = 0, song_part_ = 0, song_pos_ = 0, song_at_ = 0;
    int64_t song_lead_ = 0, song_least_ = 0, song_turn_ = 0;
    uint32_t song_track_ = kNone;
    bool song_runs_ = false;
    int forms_line_ = kNoLyrics;
    FormKey forms_key_;
    uint32_t wrap_track_ = kNone, wrap_shown_ = kNone;
    const SizeTable* wrap_size_ = nullptr;
    int wraps_ = 0;
    std::string wrap_next_, wrap_title_;
    uint32_t line_track_ = kNone;
    bool mark_ = false, mark_live_ = true;
    int64_t slide_at_ = -1;
    uint32_t slide_track_ = kNone, slide_crc_ = 0;
    std::vector<LyricBlock> col_a_, col_b_;
    std::vector<ColumnDraw> col_draws_;
    std::vector<ColumnRow> col_rows_;
    std::vector<RowDraw> row_draws_;
    std::vector<Form> forms_;
    std::vector<PlainRow> plain_rows_;
    PlainView plain_;
    bool plain_held_ = false;
    uint32_t plain_whole_ = 0;
    Sheet sheets_[2][kSheets];
    SheetText sheet_text_;
    uint32_t sheet_ver_ = 0, sheet_gen_ = 1, lyrics_rev_ = 0;
    uint8_t sheet_used_[2] = {};
    int64_t sheet_ask_at_[2] = {-1, -1}, sheet_laid_at_ = -1, sheet_turn_ = 0;
    bool sheet_full_ = false, sheet_more_ = false, lyr_spare_ = false, lyr_due_ = false;
    int sheet_lo_[2] = {}, sheet_hi_[2] = {kNoLyrics, kNoLyrics};
    std::vector<LyrDraw> lyr_draws_;
    std::vector<WordSpan> spans_;
    LyrGate lyr_gate_ = LyrGate::Ask;
    enum class LyrIn : uint8_t { None, Hold, Out, Fade };
    LyrIn lyr_in_ = LyrIn::None;
    int lyr_in_a_ = 256;
    int64_t lyr_in_at_ = -1;
    uint32_t lyr_whole_[kLyrSheets] = {}, lyr_text_ = 0;
    int lyr_line_ = kNoLyrics;
    uint32_t lyr_track_ = kNone;
    bool lyr_short_ = false, lyr_wait_old_ = false, lyr_raster_ = false, lyr_late_ = false;
    int64_t lyr_wait_at_ = -1;
    fx col_bottom_ = 0;
    BtSend* send_ = nullptr;
    bool phone_track_ = false, switching_ = false, web_track_ = false, web_src_ = false;
    bool variant_ = false;
    bool dirty_ = true;
    std::array<uint64_t, 2> sites_{};
    const char* by_[4] = {};
    bool by_full_[4] = {};
    uint8_t by_n_ = 0;
    bool sites_shot_ = false;
    std::string sites_taken_, sites_logged_;
    uint32_t marks_ = 0, compares_ = 0;
    int64_t fade_logged_[4] = {-1, -1, -1, -1};
    int64_t ground_ = -1;
    int64_t next_tick_ = -1, tick_pos_ = -1, tick_pos_at_ = -1;
    bool lines_held_ = false, apart_ = false, skip_lines_ = false, strip_apart_ = false, skip_strip_ = false;
    bool touch_down_ = false, mark_down_ = false, lines_[2] = {};
    int line_ = kLineTitle;
    uint32_t press_track_ = kNone;
    fx touch_x_ = 0, touch_y_ = 0;
    Press press_[5];
    PressGlow title_glow_;
    std::vector<GlowText> title_text_;
    const Image* art_drawn_ = nullptr;
    int art_a_ = 256;
    bool art_hole_ = false, art_wait_ = false;
    uint32_t art_track_ = kNone;
    int64_t art_from_ = -1;
    bool seeking_ = false, seek_dirty_ = false;
    std::shared_ptr<BdImage> bd_;
    std::shared_ptr<const Image> bd_prev_, bd_prev_fold_;
    std::function<bool()> fold_room_;
    std::function<void()> freed_;
    std::unique_ptr<Image> mix_;
    std::shared_ptr<const Image> handed_, next_;
    std::shared_ptr<const Image> stage_[kStages];
    uint64_t handed_key_ = 0, next_key_ = 0;
    int64_t next_at_ = -1;
    bool handed_blur_ = false, next_out_ = false;
    int64_t handed_from_ = -1, handed_out_ = -1;
    Backdrop bd_drawn_;
    struct MixBand {
        std::shared_ptr<BdImage> img;
        std::unique_ptr<Image> f, g;
        Backdrop cur;
        int64_t t1 = -1, at = -1, now = -1;
        int row = 0, dim = 0;
    } band_;
    bool mix_bands_ = false;
    int64_t bd_now(int64_t now) const { return bd_hold_ >= 0 ? bd_hold_ : band_.f ? band_.t1 : now; }
    void mix_take(int64_t now);
    void paint_band(int y1);
    const char* bd_form_ = nullptr;
    int64_t bd_fade_at_ = -1, bd_hold_ = -1;
    int bd_ms_ = tok::motion_backdropFade >> kFxBits;
    bool bd_deferred_ = false, land_next_ = false, bd_seen_ = true;
    Tween dim_;
    int64_t dim_back_ = -1;
    fx dim_at(int64_t now) const { return dim_.at(dim_back_ < 0 ? now : 2 * dim_back_ - now); }
    uint32_t seek_track_ = 0xFFFFFFFFu;
    fx seek_x_ = 0;
    Slide drag_;
    bool slide_ok_ = true, bottom_band_ = true;
    struct TwinKeep {
        Tween fade;
        NpParts parts;
        bool dirty = false, rest_owed = false, seek = false, bt = false, link = false, percent = false, lyr = false,
             dark = false;
        std::array<uint64_t, 2> sites{};
        const char* by[4] = {};
        bool by_full[4] = {};
        uint8_t by_n = 0;
        int64_t tick = -1, plain_ns = 0, slide_at = -1, art_from = -1;
        BatteryLook battery;
        int wifi = -1, volume = -1, heart = -1, line_shown = kNoLyrics, slide_from = kNoLyrics;
        int slide_d = 0, wraps = 0, art_a = 256;
        std::string clock, wrap_next, wrap_title;
        PlayState play = PlayState::None;
        const Image* art = nullptr;
        ThumbFade plain_fade;
        Slide drag;
        uint32_t line_track = kNone, slide_track = kNone, slide_crc = 0, wrap_track = kNone, wrap_shown = kNone;
        uint32_t plain_track = kNone, art_track = kNone;
        std::vector<RowDraw> rows;
        std::vector<LyricBlock> col_a, col_b;
        std::vector<ColumnDraw> col_draws;
        std::vector<ColumnRow> col_rows;
        std::vector<Form> forms;
        std::vector<PlainRow> plain_rows;
        PlainView plain;
        fx col_bottom = 0;
        std::vector<std::vector<GlyphRun>> wrap[kWraps];
        std::vector<uint8_t> wrap_done[kWraps];
        std::vector<WordPlan> segs[kWraps];
        int64_t words_pos = 0;
        uint64_t words_key = 0;
        int forms_line = kNoLyrics;
        const SizeTable* wrap_size = nullptr;
        const SizeTable* plain_size = nullptr;
        std::vector<GlyphRun> plain_lines;
        size_t plain_next = 0, plain_from = SIZE_MAX;
        Scroll plain_scroll{ScrollKind::List};
        Thumb plain_bar, plain_thumb;
    };
    std::unique_ptr<TwinKeep> twin_;
    static constexpr int kBdFrames = 7;
    Ticks ticks_;
    std::string text_key_;
    struct Cover {
        const Image* img = nullptr;
        const Image* tile = nullptr;
        std::shared_ptr<const Image> soft;
        int x = 0, w = 0;
        uint32_t track = kNone;
        uint64_t rev = 0;
        size_t queued = 0;
        uint32_t art = 0;
        bool drawn = false, shown = false, ask = false, wait = false;
    };
    bool cover_due(const Cover& c) const;
    bool near_ahead() const;
    uint32_t near_[2] = {};
    bool near_on_ = false;
    const Image* cover_img(int j) const;
    struct RingLook {
        fx look = 0, ra = kOne;
        bool focus = false, lit = false, one = false;
        const char* name = nullptr;
        bool shown = false, text = false;
    };
    struct RestLook {
        fx back = 0, mark = 0;
        bool mark_on = false, glyph = false, column = false;
        fx mark_a = kOne;
        int mark_q = 256, more_q = 0;
        int n = 0, size = 0, ring_y = 0, art_y = 0, side = 0, slot[4] = {};
        RingLook ring[3];
    };
    RestLook rest_look(int64_t now);
    int rest_damage(const RestLook& a, const RestLook& b, Rect* out) const;
    struct Drop {
        std::string artist, album, title, from, next;
        std::array<std::string, std::max(kNpNextMost - 1, 1)> later;
        int flags = -1, drop = 0, lift = 0, down = 0, art = 0, side = 0, title_dy = 0, next_n = 0, next_gap = 0,
            cut = 0, split = 0, next_split = 0, next_dy = 0, more_at = kNpNextMost, more_cut = 0, more_gap = 0,
            more_top = 0;
        bool album_cut = false, over = false;
        uint32_t laid = 0;
        TextBlock head[4];
        int base[4] = {}, gap[4] = {};
        TextBlock next_b[kNpNextMost];
        int next_y[kNpNextMost] = {};
        void room(size_t n)
        {
            for (TextBlock& b : head)
                block_room(b, n);
            for (TextBlock& b : next_b)
                block_room(b, n);
        }
    };
    struct HeldView {
        bool on = false, variant = false, land = false, seen = false, blank = false;
        int text_slot = 0, cover = -1, glow_key = -1, n = 0, cover_x = 0;
        uint32_t cover_ver = 0, cover_track = kNone;
        int64_t at = 0;
        Shown shown;
        Ticks ticks;
        StatusSeen status;
        RestLook rest;
        Drop drop;
        uint16_t id[kHeldLayers] = {};
        PaintedExt ext[kHeldLayers];
        std::vector<Op> ops;
        std::vector<uint8_t> faded;
    } held_view_, seen_view_;
    void fill_view(HeldView& h, bool glow) const;
    int kept_cover() const;
    const HeldView* held_at(uint16_t id, uint32_t v) const;
    int rest_boxes(Rect* out) const;
    void rest_add(const Rect* parts, int n);
    void pend_step(int64_t now);
    void pend_swap();
    struct NavLook {
        bool nav = false, slot = false;
        RestLook rest;
        DamageLog log;
        uint32_t ver = 0, mark = 0;
        std::string text_key, slot_key[2];
        int text_slot = 0;
        uint32_t text_ver[2] = {};
    };
    NavLook pend_;
    bool pend_on_ = false, rest_slot_ = false;
    uint32_t rest_next_ = 1, text_next_[2] = {1, 1};
    void ring_states(bool* on, const char** names, bool* text) const;
    std::string shown_key() const;
    std::string drop_key(const Shown& t) const;
    template <class F> static void drop_each(const Drop& d, F put);
    static std::string drop_word(const Drop& d);
    RestLook rest_look_;
    DamageLog rest_log_, ticks_log_;
    uint32_t rest_mark_ = 0, ticks_mark_ = 0;
    Rect ticks_slot_[2];
    std::string slot_key_[2];
    bool looked_ = false, ahead_ = false, glow_moved_ = false, quad_dim_ = kQuadDim;
    int glow_key_ = -1, status_a_ = 256;
    static constexpr int kCovers = 3;
    Cover cover_[kCovers];
    Image fit_[kCovers + 2];
    uint64_t fit_key_[kCovers + 2] = {};
    int fit_shown_ = 0;
    bool text_held_ = false, mark_on_ = false, covers_ahead_ = false;
    const Image* bd_px_[kBdFrames] = {};
    mutable std::weak_ptr<const Image> bd_ring_[kBdFrames - 1];
    mutable uint32_t bd_ring_ver_[kBdFrames - 1] = {};
    mutable Drop drops_[2];
    Drop drop_hold_;
    bool drop_held_ = false;
    const Drop& drop_rec(const Shown& t) const;
    const Image* rest_bd_px_ = nullptr;
    uint32_t rest_bd_ver_ = 0, rest_whole_ver_ = 0;
    bool rest_gated_ = false, shade_ok_ = true;
    bool rest_ok() const { return !rest_gated_ || rest_whole_ver_ == rest_bd_ver_; }
    struct MixRec {
        uint16_t layer[3] = {};
        uint32_t ver[3] = {};
        int a[3] = {};
        int n = 0;
        uint32_t fill = 0, at = 0;
        bool pending = false;
    } mix_rec_;
    uint32_t mix_gen_ = 0, mix_seen_ = 0, bd_gen_ = 0;
    uint32_t bd_ver_[kBdFrames] = {}, cover_ver_[kCovers] = {1, 1, 1}, ticks_ver_ = 1, glow_ver_ = 1, rest_ver_ = 1,
                                      status_ver_ = 1;
    uint32_t text_ver_[2] = {1, 1}, shade_ver_ = 1, shade_bd_ = 0, shade_rest_ = 0;
    uint32_t ops_gen_ = 0;
    int shade_k_ = -1;
    int text_slot_ = 0;
    bool rest_owed_ = true;
    int64_t rest_at_ = 0, slide_now_ = 0;
    struct Kept {
        int text = -1;
        bool status = false;
        uint32_t status_ver = 0;
        Shown shown;
        StatusSeen seen;
        Drop drop;
        Rect box;
    } kept_;
    struct NextText {
        int text = -1;
        uint64_t at[6] = {};
        Shown shown;
        Drop drop;
        Rect box;
    } text_ahead_;
    struct TextAt {
        uint32_t v = 0;
        int up = 0, down = 0;
        Rect box;
    } text_at_[2];
    DamageLog text_log_[2];
    int art_keep_ = -1;
    uint32_t art_keep_ver_ = 0;
    bool keep_cover_ = false;
    void text_bump(int slot, const std::string& k, const Rect& box, const Drop& d);
    Rect text_box(const Shown& s, const Drop& d) const;
    Rect text_ink_box(const Shown& s, const Drop& d) const;
    Rect mark_box() const;
    Rect more_box(const Drop& d) const;
    Shown slot_text_;
    Drop slot_drop_;
    Rect slot_box_;
    bool keep_ = false;
};

void now_source(NowPlaying::Shown& s, const WebNow* web, const BtPhone* phone, const std::string* browser,
                const Player* player, bool ahead = false, int lines = np_lay().next_count);

constexpr int np_strip_lines() { return kNpNextMost; }

constexpr int np_strip_parts() { return (board::kGlUpSpans > 0 ? 12 : 9) + np_strip_lines(); }

constexpr int np_strip_rows()
{
    int ring = std_px(tok::npRing), w = ring + 2 * ring_halo(ring);
    int one = (std_to_px(tok::npRepeatOneR) + kOne - 1) >> kFxBits;
    int side = w - w / 2 + std::max(w / 2, one + std_px(tok::npRepeatOne) / 2);
    int next = face_rows(std::max(std_text_px(NowPlaying::kNextRole.size), std_text_px(role::npCount.size)));
    int from = face_rows(std_text_px(role::sectionLabel.size)), art = std_px(std::max(kNpForm[0].art, kNpForm[1].art));
    int rows = from + art + w + 2 * side + np_strip_lines() * next;
    int glow = std_px(tok::pressGlowDilate) + std_px(tok::pressGlow);
    int title = face_rows(std_text_px(NowPlaying::kTitleRole.size)) + 2 * glow;
    int plane = face_rows(std_text_px(NowPlaying::kArtistRole.size)) +
                face_rows(std_text_px(NowPlaying::kAlbumRole.size)) + w + title;
    int t7 = plane + np_strip_parts();
    int t8 = std_px(tok::npBarHeight) + 2 * face_rows(std_text_px(NowPlaying::kTimeRole.size)) +
             (board::kGlUpSpans > 0 ? plane + np_strip_parts() : np_strip_parts() - 1);
    return rows + std::max(t7, t8);
}

struct NpSrc : FrameSources {
    NowPlaying* np = nullptr;
    bool layer(uint16_t id, LayerRef& r) const override { return np && np->np_layer(id, r); }
    bool retained(const Op& o, RetainedOps& out) const override { return np && np->np_retained(o, out); }
    bool rects(uint16_t id, const Rect*& out, int& n) const override { return np && np->sheet_rects(id, out, n); }
    bool extent(uint16_t id, PaintedExt& e) const override { return np && np->np_extent(id, e); }
    bool extent_at(uint16_t id, uint32_t v, PaintedExt& e) const override { return np && np->np_extent_at(id, v, e); }
    bool damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const override
    {
        return np && (np->np_damage(id, v0, v1, r) || (kQuadDim && np->np_gap(id, v0, v1, r)));
    }
    int damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const override
    {
        if (!np)
            return -1;
        int n = np->np_bands(id, v0, v1, out, cap);
        return n >= 0 || !kQuadDim ? n : np->np_gap_bands(id, v0, v1, out, cap);
    }
    Painted content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const override
    {
        return np ? np->np_content(id, v, c, ox, oy, a) : Painted::Gone;
    }
    void kept(uint16_t id, uint32_t v) const override
    {
        if (np)
            np->np_kept(id, v);
    }
};

}
