#include "app.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "../core/clock.h"
#include "../core/log.h"
#include "../core/prof.h"
#include "../gfx/png.h"
#include "../lib/library.h"
#include "../lib/persist.h"
#include "../lib/tags.h"
#include "../lib/util.h"
#include "../svc/proto.h"
#include "accent.h"
#include "busydots.h"
#include "glroles.h"
#include "qppan.h"
#include "rowdesc.h"
#include "size.h"
#include "switchwords.h"

namespace fd {

std::atomic<uint32_t> g_snapshot_check_fails{0};

namespace {

constexpr int ms(fx t) { return t >> kFxBits; }
int to64(fx u) { return (to_px(u) + 512) >> 10; }
int px64(pos64 u) { return (int)((((u * ppu()) >> kFxBits) + kHalf) >> kFxBits); }
constexpr int64_t kSettled = 1 << 30;
constexpr int64_t kSleepFadeMs = 500;
constexpr int64_t kIdleWarnMs = 60000;
constexpr int64_t kDeleteRescanMs = 2000;
constexpr int64_t kSvcGuardMs = 1000;
constexpr int64_t kSvcAskMs = 60000;
constexpr int kVolUpPivot = -1;
constexpr const char* kOsName = "fune";

struct RowCase {
    PageId id;
    Case c;
    Weight w;
};

constexpr RowCase kRowCases[] = {{PageId::Artist, role::pivotActive.tcase, role::pivotActive.weight},
                                 {PageId::Eq, role::settingsItem.tcase, role::settingsItem.weight},
                                 {PageId::Wifi, role::settingsItem.tcase, role::settingsItem.weight},
                                 {PageId::Rescan, role::settingsItem.tcase, role::settingsItem.weight},
                                 {PageId::CompanionPair, role::settingsItem.tcase, role::settingsItem.weight},
                                 {PageId::List, role::listCollection.tcase, role::listCollection.weight},
                                 {PageId::Service, role::listPrimary.tcase, role::listPrimary.weight},
                                 {PageId::SvcLogin, role::listPrimary.tcase, role::listPrimary.weight}};

std::string printable(const std::string& s)
{
    std::string out;
    for (char ch : s)
        if ((unsigned char)ch >= 0x20 && ch != 0x7f)
            out += ch;
    return out;
}

int vol_dir(Ev k)
{
    bool up = k == Ev::VolUp || (k == Ev::KnobCw && board::kCwLouder) || (k == Ev::KnobCcw && !board::kCwLouder);
    return up ? 1 : -1;
}

Ev key_of(Ev k)
{
    switch (k) {
    case Ev::PrevHold:
    case Ev::PrevHoldEnd:
        return Ev::Prev;
    case Ev::NextHold:
    case Ev::NextHoldEnd:
        return Ev::Next;
    case Ev::PlayHold:
    case Ev::PlayHoldLong:
    case Ev::PlayDouble:
    case Ev::SelectDown:
    case Ev::SelectUp:
        return Ev::Play;
    case Ev::VolUpHold:
    case Ev::VolUpRelease:
        return Ev::VolUp;
    case Ev::VolDownHold:
    case Ev::VolDownRelease:
        return Ev::VolDown;
    case Ev::PowerHold:
    case Ev::PowerDouble:
    case Ev::PowerHoldShort:
    case Ev::PowerHoldShortEnd:
        return Ev::PowerTap;
    case Ev::RemoteRewEnd:
        return Ev::RemoteRew;
    case Ev::RemoteFfEnd:
        return Ev::RemoteFf;
    default:
        return k;
    }
}

bool pick_or_move(Ev k)
{
    return k == Ev::KnobCw || k == Ev::KnobCcw || k == Ev::KnobSelect || k == Ev::Play || k == Ev::Prev ||
           k == Ev::Next || k == Ev::PrevHold || k == Ev::NextHold;
}

KbPad kb_pad(PadKey k)
{
    switch (k) {
    case PadKey::Up:
        return KbPad::Up;
    case PadKey::Down:
        return KbPad::Down;
    case PadKey::Left:
        return KbPad::Left;
    case PadKey::Right:
        return KbPad::Right;
    case PadKey::Accept:
        return KbPad::Accept;
    case PadKey::Back:
        return KbPad::Back;
    case PadKey::Context:
        return KbPad::Context;
    default:
        return KbPad::Start;
    }
}

bool pad_only(const Event& e)
{
    return e.pad_kb && (e.pad == PadKey::Context || e.pad == PadKey::Start ||
                        (e.pad_rep && (e.pad == PadKey::Left || e.pad == PadKey::Right)));
}

bool pad_knob(Ev k) { return k == Ev::KnobCw || k == Ev::KnobCcw || k == Ev::KnobSelect || k == Ev::KnobDouble; }

bool press_end(Ev k)
{
    return k == Ev::PrevHoldEnd || k == Ev::NextHoldEnd || k == Ev::RemoteRewEnd || k == Ev::RemoteFfEnd ||
           k == Ev::VolUpRelease || k == Ev::VolDownRelease || k == Ev::SelectUp || k == Ev::PowerHoldShortEnd;
}

bool np_phase(Phase p) { return p == Phase::Np || p == Phase::NpEnter || p == Phase::NpExit; }

Fit page_fit(PageId id) { return id == PageId::Np ? Fit::Std : Fit::Page; }

Gesture::Edge edge_band(fx x)
{
    return x < std_u(tok::gesture_edge)                        ? Gesture::Edge::Left
           : x >= canvas_w() - std_u(tok::gesture_edgeRight) ? Gesture::Edge::Right
                                                             : Gesture::Edge::None;
}

std::string lower(std::string s)
{
    for (char& ch : s)
        ch = (char)std::tolower((unsigned char)ch);
    return s;
}

bool svc_dl_row(const SvcView& v) { return v.download && (v.downloads || v.queued || v.removing); }

std::vector<std::string> svc_sheet_verbs(const SvcView& v, bool phone)
{
    std::vector<std::string> out;
    if (!v.logging_out)
        out.push_back(v.signed_in == 1 ? "sign out" : "sign in");
    if (phone)
        out.push_back("sign in on phone");
    for (const SvcSettingView& st : v.settings)
        out.push_back(st.label);
    if (svc_dl_row(v))
        out.push_back("remove all");
    out.push_back("clear data");
    return out;
}

std::vector<std::string> svc_sheet_keys(const SvcView& v, bool phone)
{
    std::vector<std::string> out((v.logging_out ? 0 : 1) + (phone ? 1 : 0));
    for (const SvcSettingView& st : v.settings)
        out.push_back(st.key);
    if (svc_dl_row(v))
        out.push_back("");
    out.push_back("");
    return out;
}

std::vector<std::string> svc_sheet_cells(const SvcView& v, bool phone)
{
    std::vector<std::string> out((v.logging_out ? 0 : 1) + (phone ? 1 : 0));
    for (const SvcSettingView& st : v.settings)
        out.push_back(st.value >= 0 && st.value < (int)st.choices.size() ? st.choices[(size_t)st.value] : "");
    if (svc_dl_row(v))
        out.push_back("");
    out.push_back("");
    return out;
}

void svc_dl_items(uint32_t flags, std::vector<std::string>& out)
{
    namespace sp = svcproto;
    if (!(flags & (sp::rowDownloaded | sp::rowDownloading | sp::rowDownloadFailed)))
        out.push_back("download");
    if (flags & sp::rowDownloading)
        out.push_back("cancel download");
    if (flags & sp::rowDownloadFailed)
        out.push_back("retry download");
    if (flags & sp::rowDownloaded)
        out.push_back("remove download");
    if ((flags & sp::rowDownloaded) && (flags & sp::rowDownloadBelow) && !(flags & sp::rowDownloading))
        out.push_back("download again");
}

bool svc_dl_verb(const std::string& v)
{
    return v == "download" || v == "retry download" || v == "download again" || v == "cancel download" ||
           v == "remove download" || v == "remove";
}

const SvcSettingView* svc_setting(const SvcView& v, const std::string& key)
{
    for (const SvcSettingView& st : v.settings)
        if (st.key == key)
            return &st;
    return nullptr;
}

std::string half_db(int h)
{
    int n = h < 0 ? -h : h;
    return std::string(h < 0 ? "-" : "") + std::to_string(n / 2) + (n % 2 ? ".5" : ".0");
}

bool balance_parse(const std::string& s, int& halves)
{
    if (s.empty() || s.find_first_not_of("0123456789.-") != std::string::npos)
        return false;
    char* end = nullptr;
    double v = strtod(s.c_str(), &end);
    if (!end || *end || v > 0 || v < -(double)balance_limit() / 2)
        return false;
    halves = (int)std::lround(v * 2);
    return true;
}

constexpr HomeLay kHome = home_lay();

fx item_baseline(int i) { return kHome.first + i * kHome.pitch; }

constexpr bool kPanFront = board::kMipPan && std::is_same_v<LiveF, X888>;

fx progress(int64_t e, int dur) { return (fx)std::clamp<int64_t>(dur > 0 ? e * kOne / dur : kOne, 0, kOne); }

template <class B> Canvas layer_canvas(B& l)
{
    if constexpr (board::kMipPan)
        return Canvas(l);
    else
        return Canvas(l.surface());
}

template <class B> void layer_copy(B& to, const B& from)
{
    if constexpr (board::kMipPan)
        to.buf.pix = from.buf.pix;
    else
        to.pix = from.pix;
}

template <class B> uint8_t* mask_of(B& l)
{
    if constexpr (board::kMipPan)
        return l.mask.data();
    else
        return nullptr;
}

template <class B> size_t mask_size(const B& l)
{
    if constexpr (board::kMipPan)
        return l.mask.size();
    else
        return 0;
}

template <class B> void mask_alloc(B& l)
{
    if constexpr (board::kMipPan)
        l.mask.assign(l.buf.pix.size(), 0);
}

template <class B> void mask_drop(B& l)
{
    if constexpr (board::kMipPan)
        std::vector<uint8_t>().swap(l.mask);
}

static_assert(!board::kSaverGroundCut || !board::kMem.ledger, "the loan moves layer pixels into an image");

template <class B> auto& pix_of(B& l)
{
    if constexpr (board::kMipPan)
        return l.buf.pix;
    else
        return l.pix;
}

template <class A, class B> void pix_move(A& from, B& to)
{
    if constexpr (std::is_same_v<A, B>) {
        to.swap(from);
        A().swap(from);
    }
}

template <class B> bool mask_take(B& to, B& from, bool copy)
{
    if constexpr (board::kMipPan) {
        size_t n = (size_t)kPortraitW * kPortraitH;
        if (from.mask.size() != n || (copy && to.mask.size() != n))
            return false;
        if (copy)
            std::copy(to.mask.begin(), to.mask.end(), from.mask.begin());
        else
            std::fill(from.mask.begin(), from.mask.end(), (uint8_t)0);
        to.mask.swap(from.mask);
        std::vector<uint8_t>().swap(from.mask);
        return true;
    } else {
        return false;
    }
}

template <class B> void mask_back(B& from, B& to)
{
    if constexpr (board::kMipPan) {
        to.mask.swap(from.mask);
        std::vector<uint8_t>().swap(from.mask);
    }
}

template <class B, class Fn> void with_mask(B& l, Fn f)
{
    if constexpr (board::kMipPan)
        f(l.surface(), l.mask.data());
    else
        f(l.surface());
}

}

const char* phase_name(Phase p)
{
    switch (p) {
    case Phase::HomeEnter:
        return "home-enter";
    case Phase::Home:
        return "home";
    case Phase::HomeExit:
        return "home-exit";
    case Phase::PageEnter:
        return "page-in";
    case Phase::Page:
        return "page";
    case Phase::PageExit:
        return "page-out";
    case Phase::NpEnter:
        return "nowplaying-in";
    case Phase::Np:
        return "nowplaying";
    case Phase::NpExit:
        return "nowplaying-out";
    }
    return "?";
}

App::App(Fonts& fonts, TileCache& tiles)
    : fonts_(fonts), tiles_(tiles), hub_(fonts, tiles, glyphs_), search_hub_(fonts, tiles, glyphs_, HubSet::Search),
      np_(fonts, tiles, glyphs_),
      artist_(fonts, tiles, glyphs_), album_(fonts, tiles, glyphs_), albcol_(fonts, tiles, glyphs_),
      queue_(fonts, tiles, glyphs_), settings_(fonts),
      playlists_(fonts, tiles, glyphs_), list_page_(fonts, tiles, glyphs_), history_(fonts, tiles, glyphs_), eq_(fonts),
      saver_(fonts), lock_(fonts, tiles, glyphs_), qp_(fonts, tiles), bt_page_(fonts, glyphs_), usb_dac_page_(fonts),
      pair_page_(fonts, glyphs_), wifi_page_(fonts, glyphs_), stream_page_(fonts, tiles, glyphs_),
      apps_page_(fonts, tiles, glyphs_),
      svc_page_(fonts, tiles, glyphs_, SvcPage::Mode::Hub), svc_artist_(fonts, tiles, glyphs_, SvcPage::Mode::Artist),
      svc_album_(fonts, tiles, glyphs_, SvcPage::Mode::Album), svc_login_(fonts, tiles, glyphs_)
{
    hub_.set_genres(&genre_cache_);
    move_src_.app = this;
    saver_src_.app = this;
    over_src_.app = this;
#ifndef FD_ROT
    home_src_.app = this;
#endif
#ifdef FD_BOARD_A105
    gpu_src_.app = this;
#endif
    items_ = {
        {"music", "albums artists playlists songs genres"},
        {"bluetooth", "not connected"},
        {"playlists", kListsNone},
        {"history", "recent new"},
        {"apps", apps_sub_.c_str()},
        {"settings", "output library display power"},
    };
}

void App::start(int64_t now)
{
    now_ = now;
    last_input_ = now;
    input_by_ = "start";
    fonts_.input();
    set_content_bottom(nav_bottom());
    nav_.set_order(prefs().nav_order);
    np_.set_nav(prefs().nav_bar);
    fonts_.begin_frame(-1);
    {
        Scope scope(Fit::Std, "home");
        TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
        for (Item& it : items_) {
            it.name_w64 = fonts_.width64(ts, it.name);
            it.sub_w64 = fonts_.width64(ss, it.sub);
        }
        layer0_gen_++;
        Canvas warm(layer_[0].surface());
        for (Item& it : items_) {
            fonts_.draw(warm, ts, it.name, 0, 100, kWhite, 256);
            fonts_.draw(warm, ss, it.sub, 0, 100, kWhite, 256);
        }
        fonts_.draw(warm, role::watermark.style(), kOsName, 0, 100, kWhite, 256);
    }
    if constexpr (board::kMipPan) {
        mip_alloc(qp1_, qp_.panel(), true);
        mip_alloc(menu1_, kScreen, true);
    }
    hub_.start();
    hub_.set_scratch(layer_[0].surface(), content_.surface());
    search_hub_.start();
    search_hub_.set_scratch(layer_[0].surface(), content_.surface());
    search_worker_.start();
    jump_.set_glyphs(&glyphs_);
    artist_.set_scratch(layer_[0].surface(), content_.surface());
    history_.set_scratch(layer_[0].surface(), content_.surface());
    eq_.set_scratch(layer_[0].surface(), content_.surface());
    bt_page_.set_scratch(layer_[0].surface(), content_.surface());
    usb_dac_page_.set_scratch(layer_[0].surface(), content_.surface());
    wifi_page_.set_scratch(layer_[0].surface(), content_.surface());
    bt_page_.set_eq(&eqs_);
    usb_dac_page_.set_eq(&eqs_);
    settings_.set_scratch(layer_[0].surface(), content_.surface());
    svc_page_.set_scratch(layer_[0].surface(), content_.surface());
    svc_artist_.set_scratch(layer_[0].surface(), content_.surface());
    for (const RowCase& r : kRowCases) {
        if (r.id == PageId::Eq) {
            eq_.set_row_case(r.c);
            eq_.set_row_weight(r.w);
        } else if (Chrome* ch = chrome_of(r.id)) {
            ch->set_row_case(r.c);
            ch->set_row_weight(r.w);
        }
    }
    np_.set_battery(&battery_);
    np_.set_service_heart(&np_fav_.state, &np_fav_.path);
    np_.set_bluetooth(&bt_glyph_);
    np_.set_wifi(&wifi_glyph_);
    np_.set_key_seek(&seek_dir_);
    np_.set_clock(&status_clock_, &status_percent_, &status_volume_);
    np_.set_phone(&phone_view_, bt_present_ ? &tap_ : nullptr);
    np_.set_art(&art_);
    np_.set_lyrics(&lyrics_);
    lock_.set_phone_art(&art_, &phone_);
    saver_.set_position([this] { return saver_position(); });
    saver_.set_art([this] { return saver_art(); });
    artist_.start();
    album_.start();
    albcol_.start();
    queue_.start();
    settings_.start();
    playlists_.start();
    list_page_.start();
    history_.start();
    eq_.start();
    bt_page_.start();
    bt_page_.set_model(bt_, bt_present_, bt_lost_, now);
    usb_dac_page_.start();
    pair_page_.start();
    rescan_chrome_.measure(fonts_, "library", {});
    rescan_chrome_.set_header_look(tok::page_headerX, tok::page_settingsHeaderAlpha);
    wifi_page_.start();
    stream_page_.start();
    apps_page_.start();
    svc_page_.start();
    svc_artist_.start();
    svc_album_.start();
    svc_login_.start();
    pair_page_.set_model(bt_, bt_send_ != nullptr, bt_lost_, now);
    refresh_bt_sub(now);
    rebuild_quickplay();
    for (size_t i = 0; i < items_.size(); i++)
        items_[i].alpha.set(i == (size_t)focus_ ? tok::type_homeItem_alpha : tok::type_homeItem_alphaDim);
    home_limit();
    begin_home_enter(now, ms(tok::motion_homeEnterStagger));
    motion_begin(now);
    started_ = true;
}

void App::set_library(std::shared_ptr<const Snapshot> s, std::vector<uint32_t> newest,
                      std::shared_ptr<const Folders> folders, const AlbumMoves& moves,
                      std::shared_ptr<const SearchIndex> search, const CardView& card)
{
    pending_card_ = card;
    pending_search_ = std::move(search);
    pending_moves_.insert(pending_moves_.end(), moves.begin(), moves.end());
    pending_ = std::move(s);
    pending_newest_ = std::move(newest);
    pending_folders_ = std::move(folders);
}

void App::rebuild_quickplay()
{
    qp_.build(hub_.library(), marks_, newest_, recent(), qp_now());
    qp_dirty();
}

void App::qp_dirty()
{
    qp_gen_++;
    qp_changed_at_ = now_;
    peek_stale_ = pan_stale_ = true;
    front_dirty_ = true;
    peek_drawn_ = -1;
}

fx App::peek_alpha(int64_t now) const { return fx_mul(kHome.peek_alpha, peek_enter_.at(now)); }

void App::knob_focus(int64_t now, bool on) { knob_at_ = on ? now : -1; }

int App::ring_alpha(int64_t now) const
{
    return alpha256(fx_mul(np_track() || home_press_.held() ? tok::alpha_full : tok::alpha_mid, peek_enter_.at(now)));
}

namespace {

std::string update_title(const UptInfo& u)
{
    switch (u.sign) {
    case UptSign::Signed:
        return "update " + u.version;
    case UptSign::TestSigned:
        return "test signed " + u.version;
    case UptSign::Older:
        return "older " + u.version;
    case UptSign::Unsigned:
        break;
    }
    return u.why == "statement key" ? "unknown key firmware" : "unsigned firmware";
}

Rect home_ring_rect(fx off, bool halo = true)
{
    Scope scope(Fit::Std, "home");
    int d = px(tok::homeRingSize), cx = px(tok::homeRingX), cy = px(tok::homeRingY - off);
    int r = d / 2 + 1 + (halo ? px(tok::homeRingHalo) + px(tok::homeRingHaloSpread) : 0);
    return Rect{cx - r, cy - r, cx + r, cy + r};
}

int home_glow_reach() { return px(tok::homeGlowDilate) + px(tok::homeGlow); }

static_assert(tok::qpPeekScale >= kOne / 4 && tok::motion_quickplayScale >= kOne / 4,
              "pan scales under 0.25 need a second mip level");

constexpr int kMipBands = 6;
constexpr int kWarmGlyphs = 4;
constexpr int kPrebuildMs = kQuietMs;
constexpr int64_t kLeaveBandNs = 2000000;
constexpr size_t kLeaveOwes = 8;
constexpr int kLeaveRetries = 3;
#ifdef FD_BOARD_A105
constexpr int kGpuBandRows = 160;
constexpr int64_t kGpuAheadMs = 16;
#endif

struct Owed {
    Fonts& f;
    bool& flag;
    uint32_t from;
    Owed(Fonts& fonts, bool& owed) : f(fonts), flag(owed), from(fonts.owed_epoch()) {}
    ~Owed() { flag = f.owed_epoch() != from; }
};

struct FrameMark {
    Fonts& f;
    TileCache& t;
    Presenter& p;
    bool& on;
    bool outer;
    uint32_t fulls;
    FrameMark(Fonts& fonts, TileCache& tiles, Presenter& pr, bool& framing)
        : f(fonts), t(tiles), p(pr), on(framing), outer(!framing), fulls(pr.fulls())
    {
        if (outer) {
            on = true;
            f.next_frame();
            t.next_frame();
        }
    }
    ~FrameMark()
    {
        if (!outer)
            return;
        on = false;
        f.shown(p.fulls() != fulls);
        t.shown(p.fulls() != fulls);
    }
};

const char* guard_title(PageId id) { return id == PageId::UsbDac ? "usb dac" : "bluetooth"; }

const char* guard_line() { return board::kKeyPlay < 0 ? "hold 2 s to leave" : "hold play 2 s to leave"; }

const char* guard_hint() { return board::kKeyPlay < 0 ? "hold the title 2 s to leave" : "hold play 2 s to leave"; }

constexpr const char* kHoldLine = "hold";
constexpr const char* kHoldHint = "slide the switch to unlock";

void copy_surface(const Surface& src, const Surface& dst)
{
    constexpr bool rot = std::is_same_v<LiveL, Rot>;
    int rows = rot ? dst.w : dst.h, n = rot ? dst.h : dst.w;
    for (int r = 0; r < rows; r++)
        copy_px(dst.px + (size_t)r * dst.stride, src.px + (size_t)r * src.stride, n);
}

uint32_t surface_diff(const Surface& a, const Surface& b)
{
    uint32_t n = 0;
    for (int y = 0; y < kPortraitH; y++)
        for (int x = 0; x < kPortraitW; x++)
            n += a.at(x, y) != b.at(x, y);
    return n;
}

bool whole(Rect r)
{
    r = r.intersect(kScreen);
    return r.x0 == 0 && r.y0 == 0 && r.x1 == kPortraitW && r.y1 == kPortraitH;
}

}

bool App::home_entering(int64_t now) const
{
    for (const Item& it : items_)
        if (now < it.enter.end())
            return true;
    return false;
}

bool App::home_moving(int64_t now) const
{
    if (home_entering(now))
        return true;
    for (const Item& it : items_)
        if (now < it.alpha.end())
            return true;
    return false;
}

void App::sprite_menu(const PanForm& f, Sprite& out)
{
    if constexpr (board::kMipPan) {
        Surface s = layer_[1].surface();
        uint8_t* m = mask_of(layer_[1]);
        {
            prof::Scope pb(prof::MipBuild);
            mip_build(s, m, kScreen, tok::color_bg, menu1_);
            menu_level_ok_ = false;
#ifdef FD_BOARD_A105
            gpu_rows_[2] = gpu_rows_[3] = 0;
            gpu_focus_.clear();
#endif
        }
        MipLayer l{mip_view(s, m, kScreen, tok::color_bg), mip_view(menu1_)};
        Projection pr = menu_projection(kOne);
        prof::Scope ps(prof::MipSprite);
        mip_sprite(l, pr, f.menu, mip_pick(kScreen, pr, f.sw), mip_sc_, out);
    } else {
        with_mask(layer_[1], [&](const Surface& s, auto... m) {
            project_sprite(s, m..., kScreen, menu_projection(kOne), tok::color_bg, out);
        });
    }
}

void App::sprite_peek(const Surface& s, const PanForm& f, Sprite& out)
{
    if constexpr (board::kMipPan) {
        Rect panel = qp_.panel();
        {
            prof::Scope pb(prof::MipBuild);
            mip_build(s, nullptr, panel, tok::color_bg, qp1_);
            qpb_.ok = false;
        }
        MipLayer l{mip_view(s, nullptr, panel, tok::color_bg), mip_view(qp1_)};
        Projection pr = qp_projection(0);
        prof::Scope ps(prof::MipSprite);
        mip_sprite(l, pr, f.qp, mip_pick(panel, pr, f.sw), mip_sc_, out);
        peek_off_ = qp_.offset();
    } else {
        project_sprite(s, qp_.panel(), qp_projection(0), tok::color_bg, out);
    }
}

void App::render_menu_layer(int64_t now, int watermark_a, int64_t press_at)
{
    Scope scope(Fit::Std, "home");
    prof::Scope pl(prof::Layer1);
    Owed o(fonts_, menu_owed_);
    layer1_gen_++;
    Canvas c = layer_canvas(layer_[1]);
    c.set_clip(kScreen);
    std::vector<Rec> recs;
    home_recs(now, recs);
    render_home(c, now, recs, false, watermark_a, press_at);
#ifdef FD_BOARD_A105
    menu_master_ = true;
#endif
    menu_ink_ = watermark_rect();
    if (landscape())
        menu_ink_ = menu_ink_.unite(home_ring_rect(home_off()));
    for (const Rec& r : recs)
        menu_ink_ = menu_ink_.unite(r.r);
    menu_ink_ = menu_ink_.grow(2).intersect(kScreen);
}

void App::ensure_sprites(int64_t now)
{
    if (over_ != Over::None || lock_shown_ || pan_moving_ || pan_drag_ || (!peek_stale_ && !menu_stale_))
        return;
    fonts_.begin_frame(-1);
    if (qp_front_ && menu_stale_) {
        render_menu_layer(now, 0, now);
        sprite_menu(pan_form_, menu_sprite_);
        menu_stale_ = false;
    } else if (!qp_front_ && peek_stale_ && prefs().quickplay && !(landscape() && qp_.animating(now))) {
        {
            prof::Scope pl(prof::Layer1);
            menu_scratch();
            Canvas c = layer_canvas(layer_[1]);
            c.set_clip(kScreen);
            c.ground(kScreen, tok::color_bg);
            qp_.render(c, now, false, false);
        }
        sprite_peek(layer_[1].surface(), pan_form_, peek_sprite_);
#ifdef FD_BOARD_A105
        peek_gen_++;
#endif
        peek_stale_ = qp_.retrying();
    }
    fonts_.begin_frame(kGlyphCap);
}

void App::render_front(Canvas& c, int64_t now, bool hide_focus, int menu_a, bool presses)
{
    Scope scope(Fit::Std, "home");
    Rect clip = c.clip().intersect(kScreen);
    c.set_clip(clip);
    c.ground(clip, tok::color_bg);
    draw_sprite(c, menu_sprite_, menu_a < 0 ? alpha256(tok::motion_quickplayAlpha) : menu_a);
    front_ring(c, now);
    c.set_clip(clip);
    qp_.render_at(c, now, true, hide_focus, qp_.offset(), presses);
    c.set_clip(clip);
}

void App::front_cut(Canvas& c, int64_t now)
{
    if constexpr (board::kMipPan) {
        if (!lr_.l0.v || !pan_cut_on_)
            return;
        Rect rb = projected_bounds(lr_.l0.src, menu_projection(kOne)).intersect(c.clip());
        if (rb.empty())
            return;
        for (const QpRec& q : qp_.look_ahead(now, true, false)) {
            Rect r = q.r.intersect(rb);
            if (q.shown && !r.empty())
                c.ground(r, tok::color_bg);
        }
    }
}

void App::front_ring(Canvas& c, int64_t now)
{
    if constexpr (board::kMipPan) {
        pan_ring();
        if (!lr_.l0.v)
            return;
        Projection pm = menu_projection(kOne);
        Rect rb = projected_bounds(lr_.l0.src, pm).intersect(c.clip());
        if (!rb.empty())
            mip_menu(lr_, c.surface(), pm, mip_alpha<LiveF>(alpha256(peek_enter_.at(now))), pan_form_.menu, 0, mip_sc_,
                     rb, c.clip());
    }
}

bool App::pan_layers(bool front, int64_t now)
{
    Scope scope(Fit::Std, "home");
    if (landscape() || phase_ != Phase::Home || over_ != Over::None || pan_moving_ || pan_drag_ ||
        front == qp_front_ || (front && !prefs().quickplay))
        return false;
    if (board::kSaverGroundCut && saver_.visible(now) && !saver_.shown()) {
        land_saver(-1);
        full_redraw();
    }
    if (!qp_back())
        return false;
    pan_begun_ = now;
#ifdef FD_BOARD_A105
    pan_step_ = false;
    gpu_live_ = gpu_p_ && gpu_p_->gpu_up() && !gpu_pan_lag();
#endif
    knob_at_ = -1;
    hide_toast();
    if (home_scroll_.pos() != home_scroll_.target())
        menu_stale_ = true;
    home_scroll_.set(home_scroll_.target());
    home_drag_ = false;
    home_press_.drop();
    qp_.land();
    qp_.halt();
    if (front)
        qp_.ensure_visible(now, 0);
    fonts_.begin_frame(-1);
    render_menu_layer(now, alpha256(front ? role::watermark.alpha : 0), board::kMipPan ? -1 : now);
    const char* miss = qp_miss(front);
    if (!miss && qp_art_moved(now))
        miss = "art";
    qp_kept_ = !miss;
    if (miss) {
        if constexpr (board::kMipPan)
            log_info("funeos: pan qp layer fresh, %s\n", miss);
        qpb_.ok = false;
        qp_renders_++;
        prof::Scope pl(prof::Layer0);
        Canvas c = layer_canvas(qp_layer());
        c.set_clip(kScreen);
        c.ground(kScreen, tok::color_bg);
        qp_.render_at(c, now, front, false, qp_.offset(), !board::kMipPan);
    }
    fonts_.begin_frame(kGlyphCap);
    if constexpr (board::kMipPan) {
        pan_front_ = front;
        pan_moved_ = false;
        pan_tiles_.clear();
        for (const QpRec& q : miss ? qp_.recs() : qpb_recs_)
            if (q.shown)
                pan_tiles_.push_back(q.r);
        pan_built_ = pan_end_built_ = false;
        pan_focus_ = menu_moved_ && menu_level_ok_ && !menu_stale_ && !home_entering(now) && home_moving(now);
        pan_stale_ = qp_.animating(now) || (home_moving(now) && !pan_focus_);
        pan_ring();
        pan_press_pick(front, now);
    }
    return true;
}

void App::pan_ring()
{
    if constexpr (board::kMipPan) {
        Rect rr = home_ring_rect(home_off(), false);
        bool lit = np_track();
        if (ring_built_ && lit == ring_lit_ && rr.x0 == ring_at_.x0 && rr.y0 == ring_at_.y0 && rr.x1 == ring_at_.x1 &&
            rr.y1 == ring_at_.y1)
            return;
        ring_built_ = true;
        ring_lit_ = lit;
        ring_at_ = rr;
        lr_ = {};
#ifdef FD_BOARD_A105
        gpu_rows_[4] = 0;
#endif
        if (rr.intersect(kScreen).empty())
            return;
        if (ring_.buf.w != rr.x1 - rr.x0 || ring_.buf.h != rr.y1 - rr.y0)
            ring_ = Layer(rr.x1 - rr.x0, rr.y1 - rr.y0);
        Canvas rc(ring_);
        rc.ground(rc.surface().rect(), tok::color_bg);
        draw_home_ring(rc, alpha256(lit ? tok::alpha_full : tok::alpha_mid), 0, rr.x0, rr.y0);
        lr_.l0 = mip_view(ring_.surface(), ring_.mask.data(), rr.x0, rr.y0, tok::color_bg);
    }
}

void App::pan_press_pick(bool front, int64_t now)
{
    Scope scope(Fit::Std, "home");
    pan_press_ = PanPress{};
    const PressSlots& ps = front ? home_items_ : qp_.presses();
    int item = -1;
    for (const PressSlots::Slot* sl : {&ps.on, &ps.back})
        if (item < 0 && sl->item >= 0 &&
            (sl->p.held() || sl->p.moving(now) || sl->p.scale(now) != kOne))
            item = sl->item;
    if (item < 0 || (front && item >= (int)items_.size()) || (!front && item >= qp_.count()))
        return;
    Rect r;
    if (front) {
        home_recs(now, recs_);
        r = recs_[(size_t)item].r;
    } else {
        r = qp_.tile_rect(item, qp_.offset());
    }
    int reach = front ? home_glow_reach() : qp_.frame_reach();
    pan_press_ = {front ? 2 : 1, item, 0, 0, r.grow(1 + reach).intersect(kScreen), now, qp_.offset()};
}

void App::pan_press(int64_t now)
{
    Scope scope(Fit::Std, "home");
    PanPress& pp = pan_press_;
    if (!pp.layer || !press_return_on_ || pp.r.empty())
        return;
    const PressSlots& ps = pp.layer == 2 ? home_items_ : qp_.presses();
    int64_t key = ps.lit(pp.item, now);
    if (key == pp.drawn)
        return;
    prof::Scope sc(prof::PanPress);
    fonts_.begin_frame(-1);
    LayerBuf& l = pp.layer == 2 ? layer_[1] : qp_layer();
    int wa = alpha256(pan_front_ ? role::watermark.alpha : 0);
    const PressGlow* gs[2] = {&home_glow_, &home_back_glow_};
    int glow[2] = {-1, -1};
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto seal = [&] {
        uint64_t s = h;
        for (int v : {home_glow_.key(), home_back_glow_.key()})
            s = (s ^ (uint64_t)(uint32_t)v) * 1099511628211ull;
        return s | 1;
    };
    auto box_of = [&](int j) {
        int k = gs[j]->key();
        return k >= 0 && k < (int)items_.size() ? gs[j]->rect(recs_[(size_t)k].r).intersect(pp.r) : Rect{};
    };
    Rect box = pp.r;
    if (pp.layer == 2) {
        home_recs(pp.at, recs_);
        for (int v : {wa, px(watermark_baseline() - home_off()), (int)items_.size()})
            mix((uint64_t)(uint32_t)v);
        for (size_t i = 0; i < items_.size(); i++) {
            const Rec& rc = recs_[i];
            for (int v : {rc.x64, rc.base, rc.a, rc.v, rc.r.x0, rc.r.y0, rc.r.x1, rc.r.y1})
                mix((uint64_t)(uint32_t)v);
            mix(hash64(items_[i].name));
            mix(hash64(items_[i].sub));
        }
        for (int j = 0; j < 2; j++) {
            int k = gs[j]->key();
            if (k < 0 || k >= (int)items_.size() || (j && home_glow_.key() == k) ||
                recs_[(size_t)k].r.intersect(pp.r).empty())
                continue;
            fx gl = home_items_.lit(k, now);
            if (gl == 0 && (j || !home_lit_.on(k, pp.at)))
                continue;
            glow[j] = gs[j]->alpha_at(gl, pp.at);
        }
        if (pan_clip_on_ && pp.seen == seal() && pp.gen == layer1_gen_) {
            box = {};
            for (int j = 0; j < 2; j++) {
                if (glow[j] == pp.glow[j])
                    continue;
                Rect g = box_of(j), was = pp.boxes[j];
                if ((g.empty() && glow[j] >= 0) || g.x0 != was.x0 || g.y0 != was.y0 || g.x1 != was.x1 ||
                    g.y1 != was.y1) {
                    box = pp.r;
                    break;
                }
                box = box.unite(g);
            }
        }
    }
    layer1_gen_ += pp.layer == 2;
    bool owed = false;
    {
        Canvas c = layer_canvas(l);
        c.set_clip(box);
        if (pp.layer == 2) {
            Owed o(fonts_, owed);
            render_home(c, pp.at, recs_, false, wa, now, -1, true, -1, pp.r);
        } else {
            c.ground(pp.r, tok::color_bg);
            qp_.render_at(c, now, pan_front_, false, pp.off, true);
        }
    }
    fonts_.begin_frame(kGlyphCap);
    pp.drawn = key;
    if (!box.empty())
        pp.box = pp.gpu > 0 ? pp.box.unite(box) : box;
    pp.gpu = 2;
    if (pp.layer == 2) {
        pp.seen = owed ? 0 : seal();
        pp.gen = layer1_gen_;
        for (int j = 0; j < 2; j++) {
            pp.glow[j] = glow[j];
            pp.boxes[j] = box_of(j);
        }
    }
    if (box.empty())
        return;
    pp.painted += (int64_t)(box.x1 - box.x0) * (box.y1 - box.y0);
    if (pan_built_) {
        Surface s = l.surface();
        uint8_t* m = mask_of(l);
        if (pp.layer == 2) {
            mip_update(s, m, box, menu1_);
            mip_blocks(s, m, kScreen, tok::color_bg, box, menu0_);
            lm_.l1 = mip_view(menu1_);
        } else {
            mip_update(s, m, box, qp1_);
            mip_blocks(s, m, qp_.panel(), tok::color_bg, box, qp0_);
            lq_.l1 = mip_view(qp1_);
        }
    }
}

void App::pan_press_end()
{
    PanPress& pp = pan_press_;
    if (!pp.layer)
        return;
    bool rows = pp.drawn != 0;
#ifdef FD_BOARD_A105
    rows = rows || (pp.gpu > 0 && gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_);
    if (rows)
        gpu_rows_[pp.layer == 1 ? 0 : 2] = gpu_rows_[pp.layer == 1 ? 1 : 3] = 0;
#endif
    if (pp.drawn)
        pan_stale_ = true;
    if (rows) {
        if (pp.layer == 1)
            qpb_.ok = false;
        else
            menu_stale_ = true;
    }
    pan_press_ = PanPress{};
}

#ifndef FD_ALSA
void App::shot_pan_qp_at(int64_t at, bool presses)
{
    Scope scope(Fit::Std, "home");
    if constexpr (board::kMipPan) {
        if (!qp_back())
            return;
        fonts_.begin_frame(-1);
        {
            Canvas c = layer_canvas(qp_layer());
            c.set_clip(kScreen);
            c.ground(kScreen, tok::color_bg);
            qp_.render_at(c, at, pan_front_, false, pan_front_ ? qp_.visible_pos() : qp_.offset(), presses);
        }
        fonts_.begin_frame(kGlyphCap);
        Rect panel = qp_.panel();
        Surface qs = qp_layer().surface();
        uint8_t* qm = mask_of(qp_layer());
        mip_build(qs, qm, panel, tok::color_bg, qp1_);
        mip_blocks(qs, qm, panel, tok::color_bg, panel, qp0_);
        qp_band_ = -1;
        lq_ = {mip_view(qs, qm, panel, tok::color_bg, &qp0_), mip_view(qp1_)};
        qpb_.ok = false;
    }
}

void App::shot_pan_menu_at(int64_t at, int64_t press_at)
{
    Scope scope(Fit::Std, "home");
    if constexpr (board::kMipPan) {
        fonts_.begin_frame(-1);
        render_menu_layer(at, alpha256(pan_front_ ? role::watermark.alpha : 0), press_at);
        fonts_.begin_frame(kGlyphCap);
        Surface ms = layer_[1].surface();
        uint8_t* mm = mask_of(layer_[1]);
        mip_build(ms, mm, kScreen, tok::color_bg, menu1_);
        mip_blocks(ms, mm, kScreen, tok::color_bg, kScreen, menu0_);
        menu_band_ = menu1_.r.y1;
        menu_level_ok_ = false;
        lm_ = {mip_view(ms, mm, kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
    }
}

bool App::shot_pan_dump(bool front, int64_t now, const std::string& dir)
{
    Scope scope(Fit::Std, "home");
    if (!pan_layers(front, now))
        return false;
    std::string d = dir + (front ? "/in" : "/out");
    if (!mkdirs(d + "/frames"))
        return false;
    auto put = [&](const char* name, const void* data, size_t n) { return write_atomic(d + "/" + name, data, n); };
    auto pixels = [&](const char* name, LayerBuf& l) {
        Surface s = l.surface();
        return put(name, s.px, (size_t)kPortraitW * kPortraitH * sizeof(*s.px));
    };
    bool ok = qp_back() && pixels("qp.raw", qp_layer()) && pixels("menu.raw", layer_[1]);
    if (uint8_t* m = mask_of(qp_layer()))
        ok = ok && put("qp.mask", m, (size_t)kPortraitW * kPortraitH);
    if (uint8_t* m = mask_of(layer_[1]))
        ok = ok && put("menu.mask", m, (size_t)kPortraitW * kPortraitH);
    Rect panel = qp_.panel();
    Tween tw;
    tw.run(now, front ? 0 : kOne, front ? kOne : 0, ms(tok::motion_quickplay), Curve::EaseOut);
    Buffer out;
    const int kFrames = 26;
    struct Named {
        const char* name;
        bool project;
        PanForm f;
    };
    const MipForm kN = MipForm::Nearest, kB = MipForm::Bilinear;
    const Named forms[] = {{"today", true, {}},
                           {"nearest", false, {kN, kN, kMipSwitch, false}},
                           {"bilinear", false, {kB, kB, kMipSwitch, false}},
                           {"mixed", false, {kN, kB, kMipSwitch, false}},
                           {"nearest-s141", false, {kN, kN, kMipSwitchSqrt2, false}},
                           {"bilinear-s141", false, {kB, kB, kMipSwitchSqrt2, false}},
                           {"mixed-s141", false, {kN, kB, kMipSwitchSqrt2, false}}};
    const int kForms = board::kMipPan ? (int)(sizeof forms / sizeof forms[0]) : 1;
    PanForm live = pan_form_;
    auto dump_at = [&](int i, const Named* nf) {
        int64_t at = now + (i * 163 + 5) / 10;
        if (nf && nf->project) {
            pan_frame_project(at, tw.at(at), out.surface());
        } else {
            if (nf)
                pan_form_ = nf->f;
            pan_frame(at, tw.at(at), out.surface());
            pan_form_ = live;
        }
    };
    pan_moved_ = false;
    for (int i = 0; ok && i < kFrames; i++) {
        dump_at(i, nullptr);
        char name[32];
        snprintf(name, sizeof name, "/frames/f%04d.png", i);
        ok = write_png(d + name, out.surface());
    }
    for (int k = 0; ok && k < kForms; k++) {
        std::string fd = d + "/forms/" + forms[k].name;
        ok = mkdirs(fd);
        pan_moved_ = false;
        for (int i = 0; ok && i < kFrames; i++) {
            dump_at(i, &forms[k]);
            char name[32];
            snprintf(name, sizeof name, "/f%04d.png", i);
            ok = write_png(fd + name, out.surface());
        }
    }
    int64_t end = tw.end();
    auto end_sprite = [&](const Named* nf, Sprite& sp) {
        fonts_.begin_frame(-1);
        if (front)
            render_menu_layer(end, 0, end);
        else {
            layer1_gen_++;
            Canvas c = layer_canvas(layer_[1]);
            c.set_clip(kScreen);
            c.ground(kScreen, tok::color_bg);
            qp_.render(c, end, false, false);
        }
        fonts_.begin_frame(kGlyphCap);
        if (nf && nf->project) {
            with_mask(layer_[1], [&](const Surface& s, auto... m) {
                if (front)
                    project_sprite(s, m..., kScreen, menu_projection(kOne), tok::color_bg, sp);
                else
                    project_sprite(s, m..., panel, qp_projection(0), tok::color_bg, sp);
            });
        } else if (front) {
            sprite_menu(nf ? nf->f : live, sp);
        } else {
            sprite_peek(layer_[1].surface(), nf ? nf->f : live, sp);
        }
    };
    auto settled = [&](Sprite& sp) {
        Canvas c(out.surface());
        if (front) {
            std::swap(sp, menu_sprite_);
            render_front(c, end, false);
            std::swap(sp, menu_sprite_);
        } else {
            std::vector<Rec> recs;
            home_recs(end, recs);
            c.set_clip(kScreen);
            std::swap(sp, peek_sprite_);
            render_home(c, end, recs, true, alpha256(role::watermark.alpha), end);
            std::swap(sp, peek_sprite_);
        }
    };
    for (int k = 0; ok && k < kForms; k++) {
        Sprite fs;
        end_sprite(&forms[k], fs);
        settled(fs);
        ok = write_png(d + "/forms/" + forms[k].name + (front ? "/qp-front.png" : "/home.png"), out.surface());
    }
    Sprite sp;
    end_sprite(nullptr, sp);
    ok = ok && put("sprite.raw", sp.px.data(), sp.px.size() * sizeof(uint32_t));
    {
        Canvas c(out.surface());
        c.set_clip(kScreen);
        c.ground(kScreen, tok::color_bg);
        draw_sprite(c, sp, 256);
        ok = ok && write_png(d + "/sprite.png", out.surface());
    }
    char info[512];
    int n = snprintf(info, sizeof info,
                     "format=%s\nlayout=%s\nw=%d\nh=%d\ndirection=%s\nmasks=%d\npanel=%d %d %d %d\n"
                     "frames=%d\nframe_ms=16.3\nsprite=%d %d %d %d\n",
                     kPix16 ? "rgb565" : "x888", std::is_same_v<LiveL, Rot> ? "rot" : "rows", kPortraitW, kPortraitH,
                     front ? "in" : "out", board::kMipPan ? 1 : 0, panel.x0, panel.y0, panel.x1, panel.y1, kFrames,
                     sp.r.x0, sp.r.y0, sp.r.x1, sp.r.y1);
    ok = ok && put("info.txt", info, (size_t)n);
    return pan_layers(front, now) && ok;
}
#endif

void App::qp_focus(bool front, int64_t now)
{
    if (phase_ != Phase::Home || over_ != Over::None || front == qp_front_ || (front && !prefs().quickplay))
        return;
    knob_at_ = -1;
    home_drag_ = false;
    home_press_.drop();
    qp_.land();
    if (front)
        qp_.ensure_visible(now, 0);
    turns_++;
    qp_front_ = front;
    pan_.set(front ? kOne : 0);
    menu_stale_ = peek_stale_ = front_dirty_ = full_ = true;
    peek_drawn_ = -1;
}

void App::land_touch(const Event& in, int64_t now)
{
    land_qp_ = prefs().quickplay && peek_hit(in);
    if (land_qp_)
        home_scroll_.grab(in.ms);
    bool tile = false;
    {
        Scope scope(Fit::Std, "qp.front");
        Event e = scoped(in);
        tile = qp_.tile_at(e.x, e.y) >= 0;
    }
    if (land_qp_ ? tile : home_hit(in) >= 0)
        qp_focus(land_qp_, now);
}

void App::show_quickplay(bool front, int64_t now)
{
    if (landscape()) {
        qp_focus(front, now);
        return;
    }
    if (!pan_layers(front, now))
        return;
#ifndef FD_ALSA
    if (const char* d = getenv("FUNEOS_PAN_OUT"); d && *d && !shot_pan_dump(front, now, d))
        fprintf(stderr, "funeos: pan dump to %s failed\n", d);
#endif
    turns_++;
    qp_front_ = front;
    pan_moving_ = true;
    motion_begin(now);
    pan_window();
    pan_.run(now, front ? 0 : kOne, front ? kOne : 0, ms(tok::motion_quickplay), Curve::EaseOut);
}

void App::pan_begin(fx x, int64_t now)
{
    if (!pan_layers(!qp_front_, now))
        return;
    pan_x0_ = to_std(x);
    pan_drag_ = true;
    pan_drawn_ = -1;
    pan_.set(qp_front_ ? kOne : 0);
}

void App::pan_drag(fx x)
{
    int64_t dx = (int64_t)to_std(x) - pan_x0_;
    fx base = qp_front_ ? kOne : 0;
    pan_.set(std::clamp(base + (fx)(dx * kOne / tok::motion_quickplayMenuX), (fx)0, kOne));
}

void App::pan_land(int64_t now)
{
    pan_.set(qp_front_ ? kOne : 0);
    pan_until_ = now;
    if constexpr (board::kMipPan)
        pan_finishing_ = true;
    else
        pan_stop(now);
}

void App::pan_window()
{
    pan_from_ = motion_at_;
    pan_until_ = INT64_MAX;
}

void App::pan_stop(int64_t now)
{
    pan_moving_ = false;
    pan_until_ = std::min(pan_until_, now);
    motion_end(now);
    front_dirty_ = true;
    if (qp_front_) {
        menu_stale_ = true;
    } else {
        peek_stale_ = true;
        full_ = true;
        peek_drawn_ = -1;
    }
}

void App::pan_drop()
{
    pan_drag_ = false;
    pan_press_end();
    pan_.set(qp_front_ ? kOne : 0);
    front_dirty_ = full_ = true;
    peek_drawn_ = -1;
}

void App::pan_end(bool commit, int64_t now)
{
    if (!pan_drag_)
        return;
    pan_drag_ = false;
    if (commit)
        turns_++;
    pan_run(commit != qp_front_, now);
}

void App::pan_run(bool front, int64_t now)
{
    fx t = pan_.at(now), to = front ? kOne : 0;
    qp_front_ = front;
    bool was = pan_moving_;
    pan_moving_ = true;
    motion_begin(now);
    if (!was)
        pan_window();
    int64_t d = to > t ? to - t : t - to;
    pan_.run(now, t, to, (int)((int64_t)ms(tok::motion_quickplay) * d / kOne), Curve::EaseOut);
}

void App::pan_retarget(bool front, int64_t now)
{
    if (front == qp_front_)
        return;
    turns_++;
    pan_run(front, now);
}

const uint8_t* App::menu_mask() { return mask_of(layer_[1]); }

const uint8_t* App::qp_mask() { return qp_back() ? mask_of(qp_layer()) : nullptr; }

const uint8_t* App::shot_qp_mask() { return qp_back() ? mask_of(qp_layer()) : nullptr; }

Rect App::watermark_rect() const
{
    Scope scope(Fit::Std, "home");
    TextStyle ws = role::watermark.style();
    int wx = px(kHome.text_x), wb = px(watermark_baseline() - home_off());
    return {wx, wb - fonts_.ascent(ws.px), wx + (fonts_.width64(ws, kOsName) >> 6) + 2, wb + fonts_.descent(ws.px)};
}

int App::mark_alpha(fx t) const { return alpha256(fx_mul(role::watermark.alpha, kOne - t)); }

Rect App::pan_watermark(fx t)
{
    Scope scope(Fit::Std, "home");
    prof::Scope pl(prof::Layer1);
    pan_press_.gen += pan_press_.gen == layer1_gen_;
    layer1_gen_++;
    Canvas lc = layer_canvas(layer_[1]);
    TextStyle ws = role::watermark.style();
    int wb = px(watermark_baseline() - home_off());
    Rect wr = watermark_rect();
    lc.set_clip(wr);
    lc.ground(wr, tok::color_bg);
    fonts_.draw(lc, ws, kOsName, to64(kHome.text_x), wb, kWhite, mark_alpha(t));
    if constexpr (board::kMipPan) {
        if (pan_built_) {
            Surface ms = layer_[1].surface();
            uint8_t* mm = mask_of(layer_[1]);
            mip_update(ms, mm, wr, menu1_);
            mip_blocks(ms, mm, kScreen, tok::color_bg, wr, menu0_);
            lm_.l1 = mip_view(menu1_);
        }
    }
    return wr;
}

void App::level_start(MipLevel& lv, Rect src, bool coverage, int& done)
{
    if constexpr (board::kMipPan) {
        Rect t{src.x0 >> 1, src.y0 >> 1, (src.x1 + 1) >> 1, (src.y1 + 1) >> 1};
        if (lv.m.empty() == coverage || lv.ox != t.x0 || lv.oy != t.y0 || lv.w != t.x1 - t.x0 || lv.h != t.y1 - t.y0)
            mip_alloc(lv, src, coverage);
        lv.src = src;
        lv.r = t;
        lv.k = MipT<LiveF>::pack(tok::color_bg);
        lv.built = true;
        done = t.y0;
    }
}

bool App::level_bands(MipLevel& lv, int& done, const Surface& s, const uint8_t* m, MipBlocks* b0, bool all)
{
    if constexpr (board::kMipPan) {
        int rows = lv.r.y1;
        if (done >= rows)
            return true;
        prof::Scope pb(prof::MipBuild);
        int to = all ? rows : std::min(rows, done + (rows - lv.r.y0 + kMipBands - 1) / kMipBands);
        Rect band{lv.src.x0, std::max(lv.src.y0, 2 * done), lv.src.x1, std::min(lv.src.y1, 2 * to)};
        mip_update(s, m, band, lv);
        if (b0)
            mip_blocks(s, m, kScreen, tok::color_bg, band, *b0);
        done = to;
        return done >= rows;
    }
    return true;
}

void App::pan_levels()
{
    Scope scope(Fit::Std, "home");
    if constexpr (board::kMipPan) {
        prof::Scope pb(prof::MipBuild);
        Surface ms = layer_[1].surface(), qs = qp_layer().surface();
        uint8_t* mm = mask_of(layer_[1]);
        Rect panel = qp_.panel();
        uint8_t* qm = mask_of(qp_layer());
        qp_band_ = -1;
        if (qp_kept_) {
            lq_ = {mip_view(qs, qm, panel, tok::color_bg, &qp0_), mip_view(qp1_)};
        } else {
            mip_drop(qp1_);
            mip_blocks(qs, qm, panel, tok::color_bg, panel, qp0_);
            lq_ = {mip_view(qs, qm, panel, tok::color_bg, &qp0_), MipView{}};
            if (!pan_front_)
                level_start(qp1_, panel, true, qp_band_);
        }
        bool menu_kept = menu_level_ok_ && !menu_stale_ && !home_entering(now_);
        int moved = menu_kept && menu_moved_ ? menu_focus_levels(-1) : 0;
        log_info("funeos: pan levels to %s, menu %s, focus rects %d, qp %s\n", pan_front_ ? "front" : "back",
                 menu_kept ? "kept" : "built", moved, qp_kept_ ? "kept" : "fresh");
#ifdef FD_BOARD_A105
        if (!qp_kept_)
            gpu_rows_[0] = gpu_rows_[1] = 0;
        if (!menu_kept) {
            gpu_rows_[2] = gpu_rows_[3] = 0;
            gpu_focus_.clear();
        }
#endif
        if (menu_kept) {
            menu_band_ = menu1_.r.y1;
            lm_ = {mip_view(ms, mm, kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
        } else if (pan_front_) {
            menu_level_ok_ = false;
            level_start(menu1_, kScreen, true, menu_band_);
            if constexpr (kPanFront) {
                mip_blocks(ms, mm, kScreen, tok::color_bg, kScreen, menu0_);
                lm_ = {mip_view(ms, mm, kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
            } else {
                lm_ = {mip_view(ms, mm, kScreen, tok::color_bg), mip_view(menu1_)};
            }
        } else {
            mip_build(ms, mm, kScreen, tok::color_bg, menu1_);
            mip_blocks(ms, mm, kScreen, tok::color_bg, kScreen, menu0_);
            menu_band_ = menu1_.r.y1;
            menu_level_ok_ = !pan_stale_ && !pan_focus_;
            if (menu_level_ok_)
                menu_moved_ = 0;
            lm_ = {mip_view(ms, mm, kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
        }
    }
    pan_built_ = true;
}

int App::menu_focus_levels(int64_t render_at)
{
    Scope scope(Fit::Std, "home");
    if constexpr (board::kMipPan) {
        Surface ms = layer_[1].surface();
        uint8_t* mm = mask_of(layer_[1]);
        std::vector<Rec>& recs = recs_;
        home_recs(render_at < 0 ? now_ : render_at, recs);
        Rect rs[32];
        int n = 0;
        for (size_t i = 0; i < items_.size(); i++)
            if (menu_moved_ >> i & 1)
                rs[n++] = recs[i].r.grow(1).intersect(kScreen);
        if (render_at >= 0) {
            fonts_.begin_frame(-1);
            bool owed = false;
            {
                Owed o(fonts_, owed);
                layer1_gen_++;
                for (int k = 0; k < n; k++) {
                    Canvas c = layer_canvas(layer_[1]);
                    c.set_clip(rs[k]);
                    render_home(c, render_at, recs, false, 0, render_at);
                }
            }
            menu_owed_ = menu_owed_ || owed;
            fonts_.begin_frame(kGlyphCap);
        }
        for (int k = 0; k < n; k++) {
            mip_update(ms, mm, rs[k], menu1_);
            mip_blocks(ms, mm, kScreen, tok::color_bg, rs[k], menu0_);
        }
#ifdef FD_BOARD_A105
        auto half = [](Rect r) { return Rect{r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1}; };
        if (render_at >= 0 || !focus_ahead_) {
            gpu_focus_.clear();
            for (int s = 2; s < 4 && gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_; s++) {
                if (!gpu_rows_[s])
                    continue;
                if (s == 2 && !menu_master_) {
                    gpu_rows_[s] = 0;
                    continue;
                }
                for (int k = 0; k < n; k++)
                    gpu_focus_.push_back({s, s == 2 ? rs[k].grow(1) : half(rs[k]).grow(1)});
            }
        }
#endif
        lm_ = {mip_view(ms, mm, kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
        return n;
    }
    return 0;
}

void App::menu_bands(bool all)
{
    if constexpr (board::kMipPan) {
        if (menu_band_ >= menu1_.r.y1)
            return;
        Surface ms = layer_[1].surface();
        uint8_t* mm = mask_of(layer_[1]);
        bool done = level_bands(menu1_, menu_band_, ms, mm, kPanFront ? nullptr : &menu0_, all);
        lm_.l1 = mip_view(menu1_);
        if (done) {
            lm_.l0 = mip_view(ms, mm, kScreen, tok::color_bg, &menu0_);
            menu_level_ok_ = !pan_stale_ && !pan_focus_;
            if (menu_level_ok_)
                menu_moved_ = 0;
        }
    }
}

void App::qp_level(bool all)
{
    if constexpr (board::kMipPan) {
        Rect panel = qp_.panel();
        if (qp_band_ < 0) {
            if (all && !qp1_.built) {
                prof::Scope pb(prof::MipBuild);
                mip_build(qp_layer().surface(), mask_of(qp_layer()), panel, tok::color_bg, qp1_);
                lq_.l1 = mip_view(qp1_);
            }
            return;
        }
        if (qp_band_ >= qp1_.r.y1)
            return;
        if (level_bands(qp1_, qp_band_, qp_layer().surface(), mask_of(qp_layer()), nullptr, all))
            lq_.l1 = mip_view(qp1_);
    }
}

bool App::prebuild_due(int64_t now) const
{
    if (!board::kMipPan || landscape() || !prebuild_on_ || phase_ != Phase::Home || over_ != Over::None ||
        pan_moving_ || pan_drag_ || finger_ || off_ || saver_.shown() || lock_shown_ || !prefs().quickplay ||
        home_moving(now))
        return false;
    if (board::kSaverGroundCut && (saver_.visible(now) || exit_live() || (bd_src_ && bd_src_->lay_busy(nullptr))))
        return false;
    bool qp = (!qp_ready(!qp_front_) || (qpb_.ok && qpb_.rev != tiles_.rev())) && !qp_.scrolling();
    if (qp_front_)
        return (!menu_stale_ && !menu_level_ok_) || qp;
    return !peek_stale_ && (menu_stale_ || menu_moved_ || qp);
}

void App::fonts_ui(int64_t now)
{
    now = step_time(now);
    fonts_.set_ui(fonts_busy(), prebuild_due(now) || icon_at_ < icon_press_at_ || warm_idle_due());
}

int64_t App::prebuild_at() const { return std::max(last_input_, qp_changed_at_) + kPrebuildMs; }

void App::prebuild(int64_t now)
{
    if (qp_front_ ? !menu_stale_ && !menu_level_ok_ : menu_stale_ || menu_moved_)
        prebuild_menu(now);
    if (!qp_ready(!qp_front_) && !qp_.scrolling())
        prebuild_qp(now, !qp_front_);
}

const char* App::qp_miss(bool active) const
{
    if (!board::kMipPan || !prebuild_on_)
        return "off";
    if (!qpb_.ok)
        return "none";
    if (qpb_.active != active)
        return "active";
    if (qpb_.gen != qp_gen_)
        return "gen";
    QpView v = active ? qp_.pan_view() : qp_.view();
    if (qpb_.view.pos != v.pos)
        return "pos";
    if (qpb_.view.limit != v.limit)
        return "limit";
    if (active && qpb_.view.focus != v.focus)
        return "focus";
    if (qp_.scrolling())
        return "scroll";
    return nullptr;
}

void App::prebuild_qp(int64_t now, bool active)
{
    if constexpr (board::kMipPan) {
        if (!qp_back())
            return;
        int64_t a = prof::mono_ns();
        fonts_.begin_frame(-1);
        {
            prof::Scope pl(prof::Layer0);
            Canvas c = layer_canvas(qpl_);
            c.set_clip(kScreen);
            c.ground(kScreen, tok::color_bg);
            qp_.render_at(c, now, active, false, active ? qp_.visible_pos() : qp_.offset(), false);
        }
        fonts_.begin_frame(kGlyphCap);
        Rect panel = qp_.panel();
        Surface qs = qpl_.surface();
        uint8_t* qm = mask_of(qpl_);
        {
            prof::Scope pb(prof::MipBuild);
            mip_build(qs, qm, panel, tok::color_bg, qp1_);
            mip_blocks(qs, qm, panel, tok::color_bg, panel, qp0_);
        }
        qpb_ = {true, active, qp_gen_, active ? qp_.pan_view() : qp_.view()};
#ifdef FD_BOARD_A105
        gpu_rows_[0] = gpu_rows_[1] = 0;
        if (gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_) {
            gpu_fill(*gpu_p_, 0, mip_view(qs, qm, panel, tok::color_bg), INT_MAX, INT_MAX);
            gpu_fill(*gpu_p_, 1, mip_view(qp1_), INT_MAX, INT_MAX);
        }
#endif
        log_info("funeos: qp prebuild %.2f ms\n", (prof::mono_ns() - a) / 1e6);
    }
}

bool App::preload_quiet(int64_t now) const
{
    const PreloadFacts& f = pre_facts_;
    if (po_ || storage_ || pending_ || f.mtp || f.usb_audio || hub_.scanning())
        return false;
    if (off_ ? !f.cable
             : !page_settled() || over_moving_ || home_moving(now) || (phase_ == Phase::Page && !page_idle(top(), now)))
        return false;
    return !sys_ || !(sys_->exported() || sys_->card_changing() || sys_->card_run() || sys_->formatting() ||
                      sys_->card_checking() || sys_->update_checking());
}

bool App::preload_idle(int64_t now) const { return now - last_input_ >= kPreloadIdleMs && preload_quiet(now); }

void App::prebuild_menu(int64_t now)
{
    if constexpr (board::kMipPan) {
        fonts_.begin_frame(-1);
        render_menu_layer(now, 0, -1);
        fonts_.begin_frame(kGlyphCap);
        sprite_menu(pan_form_, menu_sprite_);
        if (qp_front_)
            front_dirty_ = true;
        {
            prof::Scope pb(prof::MipBuild);
            mip_blocks(layer_[1].surface(), mask_of(layer_[1]), kScreen, tok::color_bg, kScreen, menu0_);
        }
        menu_stale_ = false;
        menu_level_ok_ = true;
        menu_moved_ = 0;
#ifdef FD_BOARD_A105
        if (gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_) {
            int64_t a = prof::mono_ns();
            Surface ms = layer_[1].surface();
            MipView l0 = mip_view(ms, mask_of(layer_[1]), kScreen, tok::color_bg), l1 = mip_view(menu1_);
            gpu_fill(*gpu_p_, 2, l0, INT_MAX, INT_MAX);
            gpu_fill(*gpu_p_, 3, l1, INT_MAX, INT_MAX);
            log_info("funeos: gl menu textures %.2f ms\n", (prof::mono_ns() - a) / 1e6);
        }
#endif
    }
}

void App::start_icons()
{
    icons_.clear();
    PullDown::icons(icons_);
    VolumeHud::icons(icons_);
    NowPlaying::icons(icons_);
    NavBar::icons(icons_);
    {
        Scope scope(Fit::Std, "home");
        int home = px(tok::homeRingSize);
        icons_.push_back({nullptr, home, px(tok::homeRingStroke)});
        icons_.push_back({"play", home / 2});
    }
    back_ring_icons(icons_);
    status_icons(icons_);
    JumpGrid::icons(icons_);
    if (page_ppu() != tok::u) {
        Scope scope(Fit::Std, "np.strip");
        NavBar::icons(icons_);
        status_icons(icons_);
    }
    icon_press_at_ = icons_.size();
    std::vector<Icon> pressed;
    back_ring_press_icons(pressed);
    back_ring_press_icons(pressed, kNpBackRing);
    PullDown::press_icons(pressed);
    if (nav_on())
        NavBar::press_icons(pressed, prefs().nav_button);
    {
        Scope scope(Fit::Std, "home");
        int home = px(tok::homeRingSize), stroke = px(tok::homeRingStroke), in = home - 2 * stroke;
        int spread = px(tok::homeRingHaloSpread);
        pressed.push_back({nullptr, home + 2 * spread, stroke + 2 * spread});
        pressed.push_back({nullptr, home, stroke, kOne, px(tok::homeRingHalo), spread});
        if (in > 0)
            pressed.push_back({nullptr, in, in / 2});
    }
    icons_.insert(icons_.end(), pressed.begin(), pressed.end());
    icon_at_ = 0;
}

bool App::icon_due() const
{
    return icon_at_ < icons_.size() && !off_ && !animating(false) &&
           (icon_at_ < icon_press_at_ || (!fonts_.warm_queued() && warm_idle_.empty()));
}

void App::icon_step()
{
    bool queued = fonts_.warm_queued() || !warm_idle_.empty();
    while (icon_at_ < icons_.size() && (icon_at_ < icon_press_at_ || !queued))
        if (glyphs_.warm(icons_[icon_at_++]))
            return;
}

App::WarmStamp App::warm_stamp() const
{
    WarmStamp w;
    w.lib = hub_.library().get();
    w.gen = turn_gen_;
    w.favs = favs_ ? favs_->rev() : 0;
    if (player_) {
        w.queue = player_->queue_rev();
        w.track = player_->track();
        w.slot = player_->slot();
        w.playing = player_->playing();
    }
    w.size = prefs().size;
    return w;
}

void App::pan_frame_project(int64_t now, fx t, const Surface& dst)
{
    Scope scope(Fit::Std, "home");
    pan_watermark(t);
    Canvas c(dst);
    c.set_clip(kScreen);
    c.ground(kScreen, tok::color_bg);
    fx peek = peek_enter_.at(now);
    fx am = kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne);
    with_mask(layer_[1], [&](const Surface& s, auto... m) {
        project(s, m..., kScreen, c.surface(), kScreen, menu_projection(t), tok::color_bg, alpha256(am));
    });
    with_mask(qp_layer(), [&](const Surface& s, auto... m) {
        project(s, m..., qp_.panel(), c.surface(), kScreen, qp_projection(t), tok::color_bg,
                alpha256(fx_mul(kHome.peek_alpha + fx_mul(kOne - kHome.peek_alpha, t), peek)));
    });
}

void App::pan_frame(int64_t now, fx t, const Surface& dst)
{
    Scope scope(Fit::Std, "home");
#ifdef FD_ROT
    if constexpr (board::kMipPan) {
        if (!pan_built_)
            pan_levels();
        pan_press(now);
        pan_watermark(t);
        fx peek = peek_enter_.at(now);
        int aq = alpha256(fx_mul(kHome.peek_alpha + fx_mul(kOne - kHome.peek_alpha, t), peek));
        int am = alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne));
        Rect panel = qp_.panel();
        Projection pq = qp_projection(t), pm = menu_projection(t);
        int lq = mip_pick(panel, pq, pan_form_.sw), lm = mip_pick(kScreen, pm, pan_form_.sw);
        if (lq || qp_band_ >= 0)
            qp_level(lq > 0);
        menu_bands(lm > 0);
        auto form = [&](Rect r, const Projection& pr, Rect busy, MipForm f) {
            return pan_form_.near_move && !pan_tap_small(projected_bounds(r, pr), busy) ? MipForm::Nearest : f;
        };
        Rect qb = pq.scale > 0 ? projected_bounds(panel, pq).intersect(kScreen) : Rect{};
        MipForm fq = form(panel, pq, Rect{}, pan_form_.qp), fm = form(kScreen, pm, qb, pan_form_.menu);
        fx fade = fx_mul(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne), kOne - t);
        int ar = mip_alpha<LiveF>(alpha256(fx_mul(fade, peek)));
        if (t != (pan_front_ ? 0 : kOne))
            pan_moved_ = true;
        {
            prof::Scope pm5(prof::MipMenu);
            MipLayer ink = lm_;
            ink.l0.src = ink.l0.src.intersect(menu_ink_);
            mip_pan(lq_, ink, dst, pq, mip_alpha<LiveF>(aq), fq, lq, pm, mip_alpha<LiveF>(am), fm, lm, tok::color_bg,
                    mip_sc_, lr_, ar, !pan_front_ && pan_moved_);
        }
    } else {
        pan_frame_project(now, t, dst);
    }
#else
    pan_prep(now, t);
    Frame& f = home_fr_[home_fi_ ^ 1];
    pan_ops(f, now, t);
    pan_compose(f, dst);
#endif
}

void App::pan_finish(int64_t now)
{
    if constexpr (board::kMipPan) {
        pan_press_end();
        pan_stale_ = pan_stale_ || qp_.animating(now);
        bool front = qp_front_, rest = false;
        if (front && pan_focus_ && menu_moved_ && !pan_stale_ && !pan_end_built_) {
            if (home_moving(now))
                pan_stale_ = true;
            else
                rest = menu_focus_levels(now) > 0;
        }
        bool keep = !pan_stale_ && (front ? !menu_stale_ && !menu_moved_ && !menu_sprite_.px.empty()
                                          : !peek_stale_ && !peek_sprite_.px.empty() && qp_.offset() == peek_off_);
        if (!keep && (pan_stale_ || (pan_front_ && !front)) && !pan_end_built_) {
            fonts_.begin_frame(-1);
            if (front) {
                render_menu_layer(now, 0, now);
                Surface s = layer_[1].surface();
                uint8_t* m = mask_of(layer_[1]);
                prof::Scope pb(prof::MipBuild);
                mip_build(s, m, kScreen, tok::color_bg, menu1_);
                mip_blocks(s, m, kScreen, tok::color_bg, kScreen, menu0_);
#ifdef FD_BOARD_A105
                gpu_rows_[2] = gpu_rows_[3] = 0;
                gpu_focus_.clear();
#endif
                menu_band_ = menu1_.r.y1;
                menu_level_ok_ = !home_moving(now);
                if (menu_level_ok_)
                    menu_moved_ = 0;
                lm_ = {mip_view(s, m, kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
            } else {
                {
                    prof::Scope pl(prof::Layer1);
                    menu_scratch();
                    Canvas c = layer_canvas(layer_[1]);
                    c.set_clip(kScreen);
                    c.ground(kScreen, tok::color_bg);
                    qp_.render(c, now, false, false);
                }
                Surface s = layer_[1].surface();
                prof::Scope pb(prof::MipBuild);
                mip_build(s, nullptr, qp_.panel(), tok::color_bg, qp1_);
                qpb_.ok = false;
                qp_band_ = -1;
                lq_ = {mip_view(s, nullptr, qp_.panel(), tok::color_bg), mip_view(qp1_)};
            }
            fonts_.begin_frame(kGlyphCap);
            pan_end_built_ = true;
            return;
        }
        if (!keep && front) {
            if (!pan_end_built_)
                pan_watermark(kOne);
            menu_bands(true);
            if (rest) {
                menu_level_ok_ = true;
                menu_moved_ = 0;
            }
            Projection pr = menu_projection(kOne);
            prof::Scope ps(prof::MipSprite);
            mip_sprite(lm_, pr, pan_form_.menu, mip_pick(kScreen, pr, pan_form_.sw), mip_sc_, menu_sprite_);
            menu_stale_ = false;
        } else if (!keep) {
            Rect panel = qp_.panel();
            Projection pr = qp_projection(0);
            int lv = mip_pick(panel, pr, pan_form_.sw);
            if (lv)
                qp_level(true);
            MipLayer key = lq_;
            key.l0.m = key.l1.m = nullptr;
            prof::Scope ps(prof::MipSprite);
            mip_sprite(key, pr, pan_form_.qp, lv, mip_sc_, peek_sprite_);
#ifdef FD_BOARD_A105
            peek_gen_++;
#endif
            peek_stale_ = false;
            peek_off_ = qp_.offset();
        }
        pan_moving_ = pan_end_built_ = pan_finishing_ = false;
        pan_until_ = std::min(pan_until_, now);
        motion_end(now);
        front_dirty_ = full_ = true;
        peek_drawn_ = -1;
    }
}

void App::draw_pan(int64_t now, Presenter& p)
{
    Scope scope(Fit::Std, "home");
    int64_t pt = pan_now(now);
    fx t = pan_.at(pt);
    if constexpr (board::kMipPan) {
        if (!pan_built_) {
            pan_levels();
#ifdef FD_BOARD_A105
            if (gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_)
                pan_press(pt);
#endif
        }
        if (!pan_drag_ && pt >= pan_.end()) {
            pan_finish(now);
            return;
        }
    }
#ifdef FD_ROT
    p.begin_full();
    if constexpr (kPanFront) {
        pan_frame(pt, t, p.warp_target());
        p.present_warp();
    } else {
        pan_frame(pt, t, p.draw_target());
        p.present(kScreen);
    }
    bool held = false;
#else
#if defined(FD_BOARD_A105) && !defined(FD_ALSA)
    shot_pt_ = pt;
    shot_t_ = t;
#endif
    Frame& f = home_fr_[home_fi_ ^ 1];
    pan_ops(f, pt, t);
    struct Prep : FramePrep {
        App& a;
        int64_t pt;
        fx t;
        Prep(App& app, int64_t at, fx v) : a(app), pt(at), t(v) {}
        void cpu() override { a.pan_prep(pt, t); }
#ifdef FD_BOARD_A105
        int gpu(Presenter& pr) override { return a.gpu_pan_prep(pt, t, pr); }
#endif
    } prep(*this, pt, t);
    FrameShown sh = show_frame(f, home_src_, p, now, prep);
    bool held = sh == FrameShown::Held;
#ifdef FD_BOARD_A105
    if (sh == FrameShown::Gpu) {
        gpu_cmd_t_ = t;
        pan_press(pan_next(pt));
    }
    if (pan_step_ && !held)
        pan_step_n_++;
#endif
#endif
    pan_drawn_ = held ? -1 : t;
    drawn_at_ = now;
    peek_drawn_ = alpha256(peek_alpha(now));
    ring_drawn_ = ring_alpha(now);
    home_press_.look(now);
    home_items_.look(home_items_.on.item, now);
    home_items_.look(home_items_.back.item, now);
    qp_.presses_drawn(now);
    if (pan_drag_) {
        toast_drawn_ = toast_.visible(now);
        front_dirty_ = full_ = retry_ = watermark_owed_ = false;
    }
    if (pan_drag_ || pt < pan_.end())
        return;
    pan_stop(now);
}

void App::gpu_cpu_tick()
{
#ifdef FD_BOARD_A105
    if (!gpu_p_ || !gpu_p_->gpu_after())
        return;
    over_dirty_ = over_dirty_ || over_ != Over::None;
    lock_sheet_ = lock_under_ = true;
    saver_.invalidate();
    lock_.invalidate();
    full_redraw();
#endif
}

#ifdef FD_BOARD_A105
namespace {

int item_pad() { return 4 + home_glow_reach(); }

int item_layer_h(const Role& r) { return 2 * (text_px(r.size) + item_pad()); }

int item_pen_y(const Role& r) { return text_px(r.size) + item_pad(); }

}

std::vector<GpuSlotSize> App::gpu_slots(bool probe)
{
    Scope scope(Fit::Std, "home");
    auto size = [](Rect r, int sh) {
        int d = (1 << sh) - 1;
        return GpuSlotSize{((r.x1 + d) >> sh) - (r.x0 >> sh) + 2, ((r.y1 + d) >> sh) - (r.y0 >> sh) + 2};
    };
    Rect panel{0, 0, px(kHome.qp_w), kPortraitH};
    std::vector<GpuSlotSize> s((size_t)gl::Roles);
    static_assert(3 + 2 * (int)gl::Glow1 + gl::move_bufs() + (int)kGlInFlight <= (int)kGlSockBurst,
                  "the import burst and the frames in flight fit the socket buffers");
    for (const gl::MoveSlot& m : gl::kMoveSlots)
        s[(size_t)m.role - 1] = {m.w, m.h, false, m.bufs};
    s[gl::QpL0 - 1] = size(panel, 0);
    s[gl::QpL1 - 1] = size(panel, 1);
    s[gl::MenuL0 - 1] = size(kScreen, 0);
    s[gl::MenuL1 - 1] = size(kScreen, 1);
    s[gl::PanRing - 1] = size(home_ring_rect(0, false), 0);
    s[gl::Mark - 1] = {kPortraitW + 4 + kPortraitW / 2 + 4, 2 * role::watermark.style().px + 4};
    Rect rr = home_ring_rect(0);
    s[gl::HomeRing - 1] = {rr.x1 - rr.x0 + 2, rr.y1 - rr.y0 + 2};
    Rect pk = projected_bounds(panel, qp_projection(0)).intersect(kScreen);
    s[gl::Peek - 1] = {pk.x1 - pk.x0 + 4, pk.y1 - pk.y0 + 4};
    int h0 = item_layer_h(role::homeItem);
    for (int i = 0; i < gl::kItems; i++) {
        s[(size_t)(gl::Item0 + 2 * i - 1)] = {kPortraitW + 2, h0 + 2, false, 1};
        s[(size_t)(gl::Item0 + 2 * i)] = {kPortraitW + 2, item_layer_h(role::homeSubtitle) + 2};
    }
    s[gl::Toast - 1] = {kPortraitW + 2, Toast::height_max() + 2};
    s[gl::Glow0 - 1] = s[gl::Glow1 - 1] = {kPortraitW + 2, h0 + 2};
    if (probe)
        s.push_back(size(kScreen, 0));
    return s;
}

int App::shot_gpu_textures(int& bad, std::string* why) const
{
    int told = 0;
    const MipView* views[5] = {&lq_.l0, &lq_.l1, &lm_.l0, &lm_.l1, &lr_.l0};
    auto half = [](Rect r) { return Rect{r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1}; };
    Rect wm = watermark_rect(), wr[2] = {wm.grow(1), half(wm).grow(1)};
    Rect pr[2] = {pan_press_.box.grow(1), half(pan_press_.box).grow(1)};
    int n = 0;
    bad = 0;
    for (int s = 0; s < 5 && gpu_p_; s++) {
        if (!views[s]->v || gpu_rows_[s] < views[s]->r.y1 - views[s]->r.y0 + 2)
            continue;
        GlPanTex ref;
        gl_pan_texture(*views[s], true, ref);
        bool press = s < 4 && pan_press_.gpu > 0 && (pan_press_.layer == 2) == (s >= 2);
        for (int other = 0; other < 2; other++) {
            int stride = 0;
            Rect owed;
            uint32_t bv = 0;
            const uint32_t* px = gpu_p_->gpu_layer_now(s + 1, &stride, other != 0, &owed, &bv);
            if (!px) {
                bad++;
                continue;
            }
            n++;
            bad += !other && !owed.empty();
            int y0 = -1, y1 = -1, rows = 0, x0 = INT_MAX, x1 = -1;
            for (int y = 0; y < ref.h; y++) {
                int vy = views[s]->r.y0 - 1 + y;
                auto in = [&](Rect r) { return vy >= r.y0 && vy < r.y1; };
                bool focus = false;
                for (const auto& [fs, fr] : gpu_focus_)
                    focus = focus || (fs == s && in(fr));
                if ((press && in(pr[s & 1])) || (s >= 2 && s < 4 && in(wr[s & 1])) ||
                    (other && y >= owed.y0 && y < owed.y1) || focus)
                    continue;
                if (memcmp(px + (size_t)y * stride, ref.px.data() + (size_t)y * ref.w, (size_t)ref.w * 4) == 0)
                    continue;
                bad++;
                rows++;
                y0 = y0 < 0 ? vy : y0;
                y1 = vy;
                for (int i = 0; why && i < ref.w; i++)
                    if (px[(size_t)y * stride + i] != ref.px[(size_t)y * ref.w + i]) {
                        x0 = std::min(x0, views[s]->r.x0 - 1 + i);
                        x1 = std::max(x1, views[s]->r.x0 - 1 + i);
                    }
            }
            if (why && rows && told < 8) {
                told++;
                auto meets = [&](int a, int b) { return y0 < b && y1 >= a; };
                char line[260];
                snprintf(line, sizeof line,
                         "; slot %d buf %d ver %u buf ver %u owed %d to %d rows %d to %d (%d) cols %d to %d (press x0 "
                         "%d), press %d pending %d layer %d, hole %d, filled %d",
                         s + 1, other, s < 4 ? gpu_ver_[s] : 0u, bv, owed.y0, owed.y1, y0, y1, rows, x0, x1,
                         pr[s & 1].x0 + 1,
                         meets(pr[s & 1].y0, pr[s & 1].y1),
                         pan_press_.gpu, pan_press_.layer, s >= 2 && s < 4 && meets(wr[s & 1].y0, wr[s & 1].y1),
                         gpu_rows_[s]);
                *why += line;
            }
        }
    }
    return n;
}

int App::gpu_rest_rows(int s) const
{
    Rect r = s == 0 ? qp_.panel() : s == 1 ? qp1_.r : s == 2 ? kScreen : menu1_.r;
    return r.y1 - r.y0 + 2;
}

bool App::gpu_rest_ready(int s) const
{
    if (s < 2)
        return qp_ready(!qp_front_) && (s == 0 || qp1_.built);
    return menu_master_ && menu_level_ok_ && !menu_stale_ && !menu_moved_ && (s == 2 || menu1_.built);
}

bool App::gpu_rest_held(int s) const
{
    return gpu_rows_[s] >= gpu_rest_rows(s) && gpu_p_->gpu_held(s + 1, (uint32_t)s + 1, gpu_ver_[s]);
}

bool App::gpu_pan_lag() const
{
    if (!board::kMipPan || gpu_bad_ || !gpu_p_ || !gpu_p_->gpu_up() || phase_ != Phase::Home ||
        over_ != Over::None || pan_moving_ || pan_drag_ || off_)
        return false;
    for (int s = 0; s < 4; s++)
        if (gpu_rest_ready(s) && !gpu_rest_held(s))
            return true;
    return gpu_mark_ver_ != mark_ver_ || !gpu_mark_set_;
}

void App::gpu_ahead_owe()
{
    if (gpu_ahead_due_ || !gpu_lag())
        return;
    gpu_ahead_due_ = true;
    if (animating())
        gpu_ahead_at_ = std::max(gpu_ahead_at_, now_ + kGpuAheadMs);
}

int64_t App::gpu_ahead_wake() const
{
    int64_t w = gpu_ahead_due_ && gpu_lag() ? std::max(gpu_ahead_at_, now_ + 1) : -1;
    if (np_twin_lyr_ && phase_ == Phase::Np && np_twin_on_) {
        int64_t at = std::max(np_lyr_at_, now_ + 1);
        w = w < 0 ? at : std::min(w, at);
    }
    if (twin_glyph_bands_ && !twin_owed_bands_ && twin_ready()) {
        int64_t at = std::max(twin_retry_at_, now_ + 1);
        w = w < 0 ? at : std::min(w, at);
    }
    return w;
}

bool App::gpu_lag() const
{
    if (gpu_pan_lag() || np_rest_lag() || twin_lag() || np_page_lag())
        return true;
    if (!board::kMipPan || gpu_bad_ || !gpu_p_ || !gpu_p_->gpu_up() || phase_ != Phase::Home ||
        over_ != Over::None || pan_moving_ || pan_drag_ || off_)
        return false;
    if (!gpu_focus_.empty() || gpu_focus_due())
        return true;
#ifndef FD_ROT
    const Frame& f = home_fr_[home_fi_];
    if (qp_front_ || f.n == 0 || std::strcmp(f.label, "home") != 0 || (f.flags & kFrameFront))
        return false;
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (!home_src_.retained(f.ops[i], ro))
            continue;
        for (int k = 0; k < ro.n; k++)
            if (const GpuLayer* l = gpu_layer(ro.ops[k].layer); l && l->painted && !l->over && l->rows < l->t.h)
                return true;
    }
    for (size_t k = 0; k < items_.size() * 2 && k < 2 * gl::kItems; k++)
        if (!gpu_items_[k].painted || (!gpu_items_[k].over && gpu_items_[k].rows < gpu_items_[k].t.h))
            return true;
#endif
    return false;
}

bool App::gpu_focus_due() const
{
    return board::kMipPan && menu_moved_ && !focus_ahead_ && gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_ &&
           phase_ == Phase::Home && over_ == Over::None && !pan_moving_ && !pan_drag_ && !finger_ && !off_ &&
           !qp_front_ && !saver_.shown() && !lock_shown_ && menu_level_ok_ && !menu_stale_ && menu_master_ &&
           menu1_.built && gpu_rows_[2] >= gpu_rest_rows(2) && gpu_rows_[3] >= gpu_rest_rows(3) &&
           !home_moving(now_) && presses_rest(now_);
}

void App::gpu_focus_put(Presenter& p, int64_t budget)
{
    if (gpu_focus_.empty())
        return;
    Scope scope(Fit::Std, "home");
    Surface ms = layer_[1].surface();
    MipView views[2] = {mip_view(ms, mask_of(layer_[1]), kScreen, tok::color_bg, &menu0_), mip_view(menu1_)};
    while (!gpu_focus_.empty() && budget > 0) {
        auto& [s, r] = gpu_focus_.front();
        if (!gpu_rows_[s] || (s == 2 && !menu_master_) || r.empty()) {
            if (s == 2 && !menu_master_)
                gpu_rows_[s] = 0;
            gpu_focus_.erase(gpu_focus_.begin());
            continue;
        }
        int64_t row = (int64_t)(r.x1 - r.x0) * 2 * (int64_t)sizeof(uint32_t);
        int n = (int)std::min<int64_t>(r.y1 - r.y0, budget / row);
        if (n <= 0)
            return;
        Rect part{r.x0, r.y0, r.x1, r.y0 + n};
        uint64_t u = p.gpu_stats().upload;
        if (!gpu_put(p, s, views[s - 2], &part, 1, true)) {
            gpu_rows_[s] = 0;
            continue;
        }
        budget -= (int64_t)(p.gpu_stats().upload - u);
        r.y0 += n;
        if (r.empty())
            gpu_focus_.erase(gpu_focus_.begin());
    }
}

void App::gpu_ahead(Presenter& p)
{
    if (phase_ == Phase::Page) {
        twin_step(p);
        if (twin_rest_done_)
            np_page_step(p);
        return;
    }
    if (phase_ == Phase::Np) {
        bool retry = np_twin_owed_;
        if (retry || (np_twin_lyr_ && now_ >= np_lyr_at_)) {
            int budget = fonts_.budget();
            fonts_.begin_frame(-1);
            np_twin_step(now_, kScreen);
            fonts_.begin_frame(budget);
            if (retry)
                np_twin_owed_ = false;
        }
        uint64_t sent = p.gpu_stats().upload;
        np_twin_upload(p);
#ifndef FD_ROT
        int64_t left = gpu_rest_tick_ - gpu_ahead_used_ - (int64_t)(p.gpu_stats().upload - sent);
        if (left > 0 && np_home_stale()) {
            const Frame& f = home_fr_[home_fi_];
            int budget = fonts_.budget();
            fonts_.begin_frame(-1);
            gpu_home_layers(f, now_, false);
            fonts_.begin_frame(budget);
            gpu_uploads(f, home_src_, p, left);
        }
#endif
        return;
    }
    if (gpu_focus_due()) {
        menu_focus_levels(now_);
        focus_ahead_ = true;
    }
    if (menu_stale_ && !gpu_focus_.empty()) {
        gpu_rows_[2] = gpu_rows_[3] = 0;
        gpu_focus_.clear();
    }
    if (!gpu_focus_.empty() && (finger_ || !presses_rest(now_)))
        return;
    if (!gpu_focus_.empty()) {
        gpu_focus_put(p, animating() ? gpu_tick_ : gpu_rest_tick_ - gpu_ahead_used_);
        return;
    }
    for (int s = 0; s < 4; s++) {
        if (!gpu_rest_ready(s) || gpu_rest_held(s))
            continue;
        if (gpu_rows_[s] >= gpu_rest_rows(s))
            gpu_rows_[s] = 0;
        LayerBuf& l = s < 2 ? qpl_ : layer_[1];
        MipView v = s == 0   ? mip_view(l.surface(), mask_of(l), qp_.panel(), tok::color_bg)
                    : s == 2 ? mip_view(l.surface(), mask_of(l), kScreen, tok::color_bg)
                             : mip_view(s == 1 ? qp1_ : menu1_);
        gpu_fill(p, s, v, INT_MAX, kGpuBandRows);
        return;
    }
    uint32_t mark = gpu_ver_[5];
    if (!gpu_mark(p) || gpu_ver_[5] != mark)
        return;
#ifndef FD_ROT
    const Frame& f = home_fr_[home_fi_];
    if (!qp_front_ && f.n > 0 && std::strcmp(f.label, "home") == 0 && !(f.flags & kFrameFront)) {
        gpu_home_layers(f, now_, false);
        uint64_t sent = p.gpu_stats().upload;
        gpu_uploads(f, home_src_, p, gpu_tick_);
        if (p.gpu_stats().upload != sent)
            return;
    }
    np_home_step(p);
#endif
}

void App::menu_scratch()
{
    menu_master_ = false;
    layer1_gen_++;
}

int App::gpu_avail(int s) const
{
    const MipLevel& l = s == 1 ? qp1_ : menu1_;
    int band = s == 1 ? qp_band_ : menu_band_;
    if (s == 0 || s == 2 || (band < 0 && l.built) || band >= l.r.y1)
        return INT_MAX;
    return band < 0 ? 0 : band - l.r.y0 + 1;
}

bool App::gpu_fill(Presenter& p, int s, const MipView& v, int avail, int budget)
{
    if (!v.v)
        return false;
    int h = v.r.y1 - v.r.y0 + 2;
    int& done = gpu_rows_[s];
    if (done >= h)
        return true;
    if (s == 2 && !menu_master_)
        return false;
    if (done == 0) {
        gpu_tex_[s] = gl_pan_geom(v);
        GpuSlotSize want = gpu_size(s + 1);
        if (gpu_tex_[s].w != want.w || gpu_tex_[s].h != want.h) {
            fprintf(stderr, "funeos: gl pan level %d is %dx%d, its slot %dx%d\n", s, gpu_tex_[s].w, gpu_tex_[s].h,
                    want.w, want.h);
            gpu_bad_ = true;
            return false;
        }
    }
    int to = std::min({h, avail, budget >= h - done ? h : done + budget});
    if (to <= done)
        return false;
    Rect rows{v.r.x0 - 1, v.r.y0 - 1 + done, v.r.x1 + 1, v.r.y0 - 1 + to};
    prof::Scope pc(prof::Copy);
    GpuWrite w;
    if (!p.gpu_write(s + 1, (uint32_t)s + 1, gpu_ver_[s] + (done == 0), true, w))
        return false;
    gpu_ver_[s] += done == 0;
    int64_t up = gl_pan_write_rect(v, true, rows, w.px, 2, w.stride);
    if (s == 2 || s == 3)
        up += gl_pan_clear_rect(v, gpu_hole(s - 2).intersect(rows), w.px, 2, w.stride);
    p.gpu_wrote(s + 1, {0, done, rows.x1 - rows.x0, to}, to >= h, up);
    done = to;
    return done >= h;
}

bool App::gpu_put(Presenter& p, int s, const MipView& v, const Rect* rs, int n, bool both)
{
    GpuWrite w;
    if (!p.gpu_write(s + 1, (uint32_t)s + 1, gpu_ver_[s], both, w))
        return false;
    int ox = v.r.x0 - 1, oy = v.r.y0 - 1;
    Rect dirty, paid;
    int64_t up = 0;
    for (int j = 0; j < w.n; j++) {
        uint32_t* d = w.px[j];
        Rect due = w.owed[j].intersect({w.owed[j].x0, 0, w.owed[j].x1, gpu_rows_[s]});
        Rect owed{due.x0 + ox, due.y0 + oy, due.x1 + ox, due.y1 + oy}, all;
        bool inside = false;
        for (int k = 0; k < n && !due.empty(); k++)
            inside = inside ||
                     (rs[k].x0 <= owed.x0 && rs[k].y0 <= owed.y0 && rs[k].x1 >= owed.x1 && rs[k].y1 >= owed.y1);
        if (!due.empty() && !inside)
            up += gl_pan_write_rect(v, true, owed, &d, 1, w.stride);
        all = due.empty() ? Rect{} : owed;
        paid = paid.unite(due);
        for (int k = 0; k < n; k++) {
            up += gl_pan_write_rect(v, true, rs[k], &d, 1, w.stride);
            all = all.unite(rs[k]);
            dirty = dirty.unite(rs[k]);
        }
        if (s == 2 || s == 3)
            up += gl_pan_clear_rect(v, gpu_hole(s - 2).intersect(all), &d, 1, w.stride);
    }
    p.gpu_wrote(s + 1, {dirty.x0 - ox, dirty.y0 - oy, dirty.x1 - ox, dirty.y1 - oy},
                gpu_rows_[s] >= v.r.y1 - v.r.y0 + 2, up, &paid);
#ifndef FD_ALSA
    if (gpu_rows_[s] < v.r.y1 - v.r.y0 + 2)
        part_put_ = std::max(part_put_, up);
#endif
    return true;
}

bool App::gpu_flat(Presenter& p, int s, const MipView& v)
{
    GlPanTex& t = gpu_tex_[s];
    if (gpu_rows_[s])
        return true;
    t = gl_pan_geom(v);
    GpuSlotSize want = gpu_size(s + 1);
    if (t.w > want.w || t.h > want.h) {
        fprintf(stderr, "funeos: gl pan layer %d is %dx%d, its slot %dx%d\n", s, t.w, t.h, want.w, want.h);
        gpu_bad_ = true;
        return false;
    }
    t.w = want.w;
    t.h = want.h;
    t.sw = want.w;
    t.sh = want.h;
    prof::Scope pc(prof::Copy);
    GpuWrite w;
    if (!p.gpu_write(s + 1, (uint32_t)s + 1, gpu_ver_[s] + 1, true, w))
        return false;
    gpu_ver_[s]++;
    for (uint32_t* b : w.px)
        for (int y = 0; y < t.h; y++)
            std::fill_n(b + (size_t)y * w.stride, t.w, 0u);
    int64_t up = gl_pan_write_rect(v, true, v.r.grow(1), w.px, 2, w.stride);
    p.gpu_wrote(s + 1, {0, 0, t.w, t.h}, true, up + (int64_t)t.w * t.h * 2 * (int64_t)sizeof(uint32_t));
    gpu_rows_[s] = t.h;
    return true;
}

void App::up_probe(LayerBuf& b, int64_t render_ns, bool arrive)
{
    if (!up_probe_on_ || !gpu_p_ || !gpu_p_->gpu_up() || gpu_bad_)
        return;
    MipView v = mip_view(b.surface(), mask_of(b), kScreen, tok::color_bg);
    GlPanTex t = gl_pan_geom(v);
    GpuSlotSize want = gpu_size(kUpProbeSlot);
    if (!v.v || t.w != want.w || t.h != want.h)
        return;
    int64_t u0 = prof::mono_ns();
    GpuWrite w;
    if (!gpu_p_->gpu_write(kUpProbeSlot, kUpProbeSlot, up_ver_ + 1, false, w))
        return;
    up_ver_++;
    int64_t up = gl_pan_write_rect(v, true, v.r.grow(1), w.px, w.n, w.stride);
    gpu_p_->gpu_wrote(kUpProbeSlot, {0, 0, t.w, t.h}, false, up);
    static const char* const kKinds[] = {"t2", "t2n", "t4h", "t4n", "t3", "t4", "t3m", "t4m",
                                         "t7", "t8", "t3c", "t3a", "t4a", "t3z", "t4z", "none"};
    static_assert(sizeof kKinds / sizeof kKinds[0] == (size_t)MoveKind::None + 1, "a name per move kind");
    int kind = (int)move_.kind();
    std::vector<UpProbe>& ps = up_probe_[arrive][kind];
    ps.push_back({render_ns, prof::mono_ns() - u0, up});
    if (ps.size() > 256)
        ps.erase(ps.begin());
    auto p95 = [&](int64_t UpProbe::*f) {
        std::vector<int64_t> v95;
        for (const UpProbe& u : ps)
            v95.push_back(u.*f);
        std::sort(v95.begin(), v95.end());
        return v95[(v95.size() * 95 + 99) / 100 - 1] / 1e6;
    };
    std::vector<int64_t> sum;
    int64_t bytes = 0, ns = 0;
    for (const UpProbe& u : ps) {
        sum.push_back(u.render_ns + u.upload_ns);
        bytes += u.bytes;
        ns += u.upload_ns;
    }
    std::sort(sum.begin(), sum.end());
    const UpProbe& l = ps.back();
    log_info("funeos: upprobe %s %s %s %zu: render %.2f ms, upload %.2f ms, %lld bytes; p95 render %.2f, upload "
             "%.2f, sum %.2f ms; %lld bytes per ms\n",
             arrive ? "arrive" : "leave", kKinds[kind],
             move_.kind() == MoveKind::T8 ? "np" : mv_.from_home ? "home" : "page", ps.size(),
             l.render_ns / 1e6, l.upload_ns / 1e6, (long long)l.bytes, p95(&UpProbe::render_ns),
             p95(&UpProbe::upload_ns), sum[(sum.size() * 95 + 99) / 100 - 1] / 1e6,
             (long long)(ns > 0 ? bytes * 1000000 / ns : 0));
}

Rect App::gpu_hole(int level) const
{
    Rect wr = watermark_rect();
    return (level ? Rect{wr.x0 >> 1, wr.y0 >> 1, (wr.x1 + 1) >> 1, (wr.y1 + 1) >> 1} : wr).grow(1);
}

int App::mark_shift() const
{
    Scope scope(Fit::Std, "home");
    return px(watermark_baseline() - home_off()) - px(watermark_baseline());
}

bool App::mark_tex(MarkTex& mt)
{
    Scope scope(Fit::Std, "home");
    int dy = mark_shift();
    Rect wr = watermark_rect();
    wr = {wr.x0, wr.y0 - dy, wr.x1, wr.y1 - dy};
    mt.x0 = wr.x0 & ~1;
    mt.y0 = wr.y0 & ~1;
    int w = wr.x1 - mt.x0, h = wr.y1 - mt.y0;
    if (w <= 0 || h <= 0)
        return false;
    mt.px.assign((size_t)w * h, Pix{});
    mt.m.assign((size_t)w * h, 0);
    Surface s;
    s.px = mt.px.data();
    s.w = w;
    s.h = h;
    s.stride = w;
    Rect local{wr.x0 - mt.x0, wr.y0 - mt.y0, w, h};
    bool ok = true;
    {
        Canvas c(s, mt.m.data());
        c.set_clip(s.rect());
        c.ground(s.rect(), tok::color_bg);
        ok = fonts_.draw(c, role::watermark.style(), kOsName, to64(kHome.text_x) - 64 * mt.x0,
                         px(watermark_baseline()) - mt.y0, kWhite, 256);
    }
    mip_build(s, mt.m.data(), local, tok::color_bg, mt.l1);
    mt.v0 = mip_view(s, mt.m.data(), local, tok::color_bg);
    mt.v1 = mip_view(mt.l1);
    GlPanTex t0 = gl_pan_geom(mt.v0), t1 = gl_pan_geom(mt.v1);
    mt.src[0] = GlSrc{gl::Mark, 0, 0, t0.w, t0.h, t0.x0 + mt.x0, t0.y0 + mt.y0, 1, GlFmt::Premul};
    mt.src[1] = GlSrc{gl::Mark, t0.w, 0, t1.w, t1.h, t1.x0 + mt.x0, t1.y0 + mt.y0, 2, GlFmt::Premul};
    return ok;
}

int64_t App::mark_write(const MarkTex& mt, uint32_t* const* dst, int n, int stride)
{
    int64_t up = gl_pan_write_rect(mt.v0, true, mt.v0.r.grow(1), dst, n, stride);
    uint32_t* right[2] = {dst[0] + mt.src[1].tx, n > 1 ? dst[1] + mt.src[1].tx : nullptr};
    return up + gl_pan_write_rect(mt.v1, true, mt.v1.r.grow(1), right, n, stride);
}

bool App::gpu_mark(Presenter& p)
{
    Scope scope(Fit::Std, "home");
    Rect wr = watermark_rect();
    int dy = mark_shift();
    wr = {wr.x0, wr.y0 - dy, wr.x1, wr.y1 - dy};
    if (gpu_mark_set_ && gpu_mark_ver_ == mark_ver_ && wr.x0 == gpu_mark_r_.x0 && wr.y0 == gpu_mark_r_.y0 &&
        wr.x1 == gpu_mark_r_.x1 && wr.y1 == gpu_mark_r_.y1)
        return true;
    MarkTex mt;
    bool drawn = mark_tex(mt);
#ifndef FD_ALSA
    drawn = drawn && !std::exchange(shot_mark_miss_, false);
#endif
    if (mt.v0.r.empty()) {
        gpu_mark_[0] = gpu_mark_[1] = GlSrc{};
        gpu_mark_r_ = wr;
        gpu_mark_ver_ = mark_ver_;
        gpu_mark_set_ = true;
        return true;
    }
    GpuSlotSize want = gpu_size(gl::Mark);
    if (mt.src[1].tx + mt.src[1].w > want.w || std::max(mt.src[0].h, mt.src[1].h) > want.h) {
        fprintf(stderr, "funeos: gl pan watermark is %dx%d and %dx%d, its slot %dx%d\n", mt.src[0].w, mt.src[0].h,
                mt.src[1].w, mt.src[1].h, want.w, want.h);
        gpu_bad_ = true;
        return false;
    }
    prof::Scope pc(prof::Copy);
    GpuWrite w;
    if (!p.gpu_write(gl::Mark, gl::Mark, gpu_ver_[5] + 1, true, w))
        return false;
    gpu_ver_[5]++;
    for (uint32_t* d : w.px)
        for (int y = 0; y < want.h; y++)
            std::fill_n(d + (size_t)y * w.stride, want.w, 0u);
    int64_t up = mark_write(mt, w.px, 2, w.stride);
    p.gpu_wrote(gl::Mark, {0, 0, want.w, want.h}, true, up + (int64_t)want.w * want.h * 2 * (int64_t)sizeof(uint32_t));
    gpu_mark_[0] = mt.src[0];
    gpu_mark_[1] = mt.src[1];
    gpu_mark_r_ = wr;
    gpu_mark_ver_ = drawn ? mark_ver_ : mark_ver_ - 1;
    gpu_mark_set_ = true;
    return true;
}

App::GpuLayer* App::gpu_layer(uint16_t id)
{
    if (id >= kLayerItem && id < kLayerItem + 2 * gl::kItems)
        return &gpu_items_[id - kLayerItem];
    if (id == kLayerHomeRing)
        return &gpu_ring_;
    if (id == kLayerToast)
        return &gpu_toast_;
    if (id == kLayerPeek)
        return &gpu_peek_;
    if (id == kLayerGlow || id == kLayerGlow + 1)
        return &gpu_glow_[id - kLayerGlow];
    return nullptr;
}

const App::GpuLayer* App::gpu_layer(uint16_t id) const { return const_cast<App*>(this)->gpu_layer(id); }

App::GpuLayer* App::gpu_layer(const FrameSources* owner, uint16_t id)
{
    if (owner != &move_src_)
        return owner == &home_src_ ? gpu_layer(id) : nullptr;
    if (id >= kLayerMoveHome)
        return gpu_layer((uint16_t)(id - kLayerMoveHome));
    int role = move_role(id, move_.kind());
    return role ? &gpu_mv_[role - gl::MvB0] : nullptr;
}

const App::GpuLayer* App::gpu_layer(const FrameSources* owner, uint16_t id) const
{
    return const_cast<App*>(this)->gpu_layer(owner, id);
}

namespace {

int home_role(uint16_t id)
{
    if (id >= App::kLayerItem && id < App::kLayerItem + 2 * gl::kItems)
        return gl::Item0 + (id - App::kLayerItem);
    if (id == App::kLayerGlow || id == App::kLayerGlow + 1)
        return gl::Glow0 + (id - App::kLayerGlow);
    return id == App::kLayerHomeRing ? gl::HomeRing
           : id == App::kLayerToast  ? gl::Toast
           : id == App::kLayerPeek   ? gl::Peek
                                     : 0;
}

int64_t sprite_rows(const Sprite& sp, int y0, int y1, uint32_t* dst, int stride)
{
    int w = sp.r.x1 - sp.r.x0, h = sp.r.y1 - sp.r.y0;
    for (int j = y0; j < y1; j++) {
        uint32_t* row = dst + (size_t)j * stride;
        std::fill_n(row, w + 2, 0u);
        if (j < 1 || j > h)
            continue;
        const uint32_t* src = sp.px.data() + (size_t)(j - 1) * w;
        for (int i = 0; i < w; i++) {
            uint32_t v = src[i], m = v >> 24;
            uint32_t p = m << 24;
            for (int sh = 0; sh < 24; sh += 8)
                p |= ((v >> sh & 255) * m + 127) / 255 << sh;
            row[i + 1] = p;
        }
    }
    return (int64_t)(y1 - y0) * (w + 2) * (int64_t)sizeof(uint32_t);
}

}

void App::gpu_fit(GpuLayer& l, int role)
{
    GpuSlotSize want = gpu_size(role);
    l.over = l.t.w > want.w || l.t.h > want.h;
    if (l.t.w != l.gw || l.t.h != l.gh || l.t.x0 != l.gx || l.t.y0 != l.gy) {
        l.gen++;
        l.gw = l.t.w;
        l.gh = l.t.h;
        l.gx = l.t.x0;
        l.gy = l.t.y0;
    }
    if (l.over && !l.said) {
        l.said = true;
        fprintf(stderr, "funeos: gl slot overflow, role %d is %dx%d, its slot %dx%d\n", role, l.t.w, l.t.h, want.w,
                want.h);
    }
    l.ver++;
    l.rows = 0;
    l.painted = true;
}

bool App::gpu_paint(GpuLayer& l, int role, int w, int h)
{
    if (w <= 0 || h <= 0)
        return false;
    if (l.px.buf.w != w || l.px.buf.h != h)
        l.px = Layer(w, h);
    Canvas c(l.px);
    c.ground(l.px.surface().rect(), tok::color_bg);
    l.sprite = nullptr;
    l.v = mip_view(l.px.surface(), l.px.mask.data(), 0, 0, tok::color_bg);
    l.t = gl_pan_geom(l.v);
    l.at = l.v.r;
    gpu_fit(l, role);
    return true;
}

int App::layer_role(const FrameSources* owner, uint16_t id, MoveKind k) const
{
    if (owner == &move_src_ && id >= kLayerMoveHome)
        return home_role((uint16_t)(id - kLayerMoveHome));
    return owner == &move_src_ ? move_role(id, k) : owner == &home_src_ ? home_role(id) : 0;
}

uint16_t App::gpu_tag(const FrameSources* owner, uint16_t id, int role) const
{
    if (owner != &move_src_)
        return id;
    return id >= kLayerMoveHome ? (uint16_t)(id - kLayerMoveHome) : (uint16_t)role;
}

bool App::gpu_upload(Presenter& p, int role, uint16_t id, GpuLayer& l, int64_t& budget, bool both)
{
    if (!l.painted || l.over || role <= 0)
        return false;
    int h = l.t.h, lim = std::min(h, l.avail);
    if (l.rows >= h)
        return true;
    int64_t row = (int64_t)l.t.w * (int64_t)sizeof(uint32_t) * (both ? 2 : 1);
    if (budget < row || l.rows >= lim)
        return false;
    int n = (int)std::min<int64_t>(lim - l.rows, budget / row);
    GpuWrite w;
    if (!p.gpu_write(role, gpu_key(id, l), l.ver, both, w, role == gl::MvB1))
        return false;
    prof::Scope pc(prof::Copy);
    int64_t up = 0;
    if (l.sprite) {
        for (int j = 0; j < w.n; j++)
            up += sprite_rows(*l.sprite, l.rows, l.rows + n, w.px[j], w.stride);
    } else {
        Rect rows{l.v.r.x0 - 1, l.v.r.y0 - 1 + l.rows, l.v.r.x1 + 1, l.v.r.y0 - 1 + l.rows + n};
        up = gl_pan_write_rect(l.v, !l.opaque, rows, w.px, w.n, w.stride);
    }
    l.rows += n;
    GpuSlotSize slot = gpu_size(role);
    Rect paid = l.rows >= h ? Rect{0, 0, slot.w, slot.h} : Rect{0, l.rows - n, slot.w, l.rows};
    p.gpu_wrote(role, {0, l.rows - n, l.t.w, l.rows}, l.rows >= h, up, &paid);
    budget -= std::max<int64_t>(up, row);
    return l.rows >= h;
}

void App::gpu_uploads(const Frame& f, const FrameSources& src, Presenter& p, int64_t budget)
{
    uint16_t ids[RetainedOps::kMax * Frame::kOps];
    int n = 0;
    auto want = [&](uint16_t id) {
        const GpuLayer* l = gpu_layer(&src, id);
        if (l && l->painted && !l->over && l->rows < l->t.h && std::find(ids, ids + n, id) == ids + n)
            ids[n++] = id;
    };
    if (&src == &move_src_)
        gpu_move_bind(f, p);
    RetainedOps ro;
    for (int i = 0; i < f.n; i++) {
        ro.n = 0;
        if (src.retained(f.ops[i], ro)) {
            for (int k = 0; k < ro.n; k++)
                want(ro.ops[k].layer);
        } else if (&src == &move_src_ && f.ops[i].kind == OpKind::Quad) {
            want(f.ops[i].layer);
        }
    }
    if (&src == &move_src_ && move_.kind() == MoveKind::T8)
        want(move_arrive_id());
    MoveKind kind = move_.kind();
    for (int pass = 0; pass < 2 && budget > 0; pass++)
        for (int k = 0; k < n && budget > 0; k++) {
            GpuLayer* l = gpu_layer(&src, ids[k]);
            int role = layer_role(&src, ids[k], kind);
            uint16_t key = gpu_tag(&src, ids[k], role);
            bool fresh = !p.gpu_whole(role, gpu_key(key, *l));
            if (fresh == (pass == 0))
                gpu_upload(p, role, key, *l, budget);
        }
    if (&src == &move_src_ && !np_move(kind) && !leave_owed_.empty() && budget > 0) {
        GpuLayer& l = gpu_mv_[0];
        if (l.painted && l.stamp == twin_stamp() && l.rows >= l.t.h)
            gpu_put_rects(p, gl::MvB0, l, leave_owed_, budget, false);
    }
}

int App::gpu_pan_prep(int64_t now, fx t, Presenter& p)
{
    Scope scope(Fit::Std, "home");
    if (!board::kMipPan || gpu_bad_ || !p.gpu_up())
        return 0;
    if (gpu_run_.path != GpuPath::Gpu && !gpu_live_)
        return 0;
    uint64_t u0 = p.gpu_stats().upload;
    fx peek = peek_enter_.at(now);
    int aq = alpha256(fx_mul(tok::qpPeekAlpha + fx_mul(kOne - tok::qpPeekAlpha, t), peek));
    int am = alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne));
    int ar = lr_.l0.v ? alpha256(peek) : 0;
    Projection pq = qp_projection(t), pm = menu_projection(t);
    int lq = mip_pick(qp_.panel(), pq, pan_form_.sw), lm = mip_pick(kScreen, pm, pan_form_.sw);
    if (lq || qp_band_ >= 0)
        qp_level(lq > 0);
    menu_bands(lm > 0);
    int vq = lq > 0, vm = lm > 0;
    const MipView* views[4] = {&lq_.l0, &lq_.l1, &lm_.l0, &lm_.l1};
    for (int s : {vq, 2 + vm})
        if ((s < 2 ? aq : am) > 0 && !gpu_fill(p, s, *views[s], gpu_avail(s), INT_MAX))
            return gpu_bad_ ? 0 : -1;
    if (ar > 0 && !gpu_flat(p, 4, lr_.l0))
        return gpu_bad_ ? 0 : -1;
    auto half = [](Rect r) { return Rect{r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1}; };
    bool press = pan_press_.gpu > 0;
    Rect pr[2] = {pan_press_.box.grow(1), half(pan_press_.box).grow(1)};
    for (int s = 0; s < 4; s++) {
        bool at_press = press && (pan_press_.layer == 2) == (s >= 2);
        if (!at_press || !gpu_rows_[s])
            continue;
        prof::Scope pc(prof::Copy);
        if (!gpu_put(p, s, *views[s], &pr[s & 1], 1, gpu_rows_[s] < views[s]->r.y1 - views[s]->r.y0 + 2))
            return -1;
    }
    if (press)
        pan_press_.gpu--;
    if (pan_press_.gpu == 0 || pan_press_.layer != 2)
        gpu_focus_put(p, gpu_tick_ - (int64_t)(p.gpu_stats().upload - u0));
    for (int s = 0; s < 4; s++) {
        if (s == vq || s == 2 + vm)
            continue;
        int64_t left = backend_.tick_budget() - (int64_t)(p.gpu_stats().upload - u0);
        int64_t row = (int64_t)(views[s]->r.x1 - views[s]->r.x0 + 2) * (int64_t)sizeof(uint32_t);
        if (row > 0 && left >= row)
            gpu_fill(p, s, *views[s], gpu_avail(s), (int)std::min<int64_t>(kGpuBandRows, left / row));
    }
    if (!gpu_mark(p))
        return gpu_bad_ ? 0 : -1;
    return gpu_bad_ ? 0 : 1;
}
#endif

void App::play_tile(int64_t now)
{
    const QpTile* t = qp_.focused();
    if (t && t->section == kPlayingSection) {
        leave_freeze(now);
        if (!phone_track_ && player_ && !player_->empty() && !player_->will_play() && !dac_held())
            bar_transport(Ev::Play, now);
        open_now_playing(now);
        return;
    }
    std::vector<uint32_t> tracks;
    if (t && t->svc) {
        std::string origin;
        uint32_t row = recent_row(t->svc, origin);
        if (row == kNone)
            return;
        local_play([this, row, origin](int64_t at) {
            if (!player_->play({row}, 0, false, origin))
                log_info("funeos: nothing to play\n");
            poll_player(at);
            front_dirty_ = true;
        }, now);
        return;
    }
    if (!player_ || !t || !qp_.tracks(*t, tracks))
        return;
    local_play({std::move(tracks), 0, false, true, {}}, [this](bool ok, int64_t at) {
        if (!ok)
            log_info("funeos: nothing to play\n");
        poll_player(at);
        front_dirty_ = true;
    }, now);
}

void App::quickplay_event(const Event& in, int64_t now)
{
    if (pan_drag_ && (in.kind == Ev::KnobCw || in.kind == Ev::KnobCcw || in.kind == Ev::KnobSelect))
        return;
    if (quickplay_touch(in, now))
        play_tile(now);
}

bool App::quickplay_touch(const Event& in, int64_t now)
{
    Scope scope(Fit::Std, "qp.front");
    Event e = scoped(in);
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        qp_.move(e.kind == Ev::KnobCw ? 1 : -1, now);
        front_dirty_ = true;
        return false;
    case Ev::KnobSelect:
        return true;
    case Ev::TouchDown: {
        touch_menu_ = menu_peek_hit(in);
        touch_x_ = e.x;
        touch_y_ = e.y;
        if (!touch_menu_)
            qp_.event(e, now);
        front_dirty_ = true;
        return false;
    }
    case Ev::TouchMove:
        if (!touch_menu_)
            qp_.event(e, now);
        return false;
    case Ev::TouchUp: {
        front_dirty_ = true;
        if (touch_menu_) {
            touch_menu_ = false;
            int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
            int64_t slop = std_u(tok::touchSlop);
            if (dx * dx + dy * dy <= slop * slop)
                show_quickplay(false, now);
            return false;
        }
        return qp_.event(e, now) == Quickplay::Act::Play;
    }
    default:
        return false;
    }
}

void App::record_play()
{
    if (!marks_ || !player_ || !player_->playing())
        return;
    std::shared_ptr<const Snapshot> lib = player_->library();
    uint32_t t = player_->track();
    const TrackView* v = player_->remote().get(t);
    uint64_t id = 0, key = 0;
    if (v && v->kind == RemoteKind::Service && svc_path_key(v->service, v->path, key))
        id = svc_history_id(svc_track_path(v->service, key));
    else if (lib && t < lib->tracks())
        id = lib->track(t).id;
    else
        return;
    if (id == last_played_)
        return;
    last_played_ = id;
    marks_->played(id);
}

int64_t App::boot_now() const { return boot_ ? boot_() : clock_ms(CLOCK_BOOTTIME); }

bool App::svc_play_row(uint32_t key, SvcPlayRow& row) const
{
    int slot = player_->slot_of_key(key);
    TrackView v = slot < 0 ? TrackView() : player_->info(player_->track_at((uint32_t)slot));
    if (!v.valid || !v.remote || v.kind != RemoteKind::Service || !svc_path_key(v.service, v.path, row.key))
        return false;
    row.id = v.service;
    const std::string& origin = player_->queue().origin((uint32_t)player_->queue().row_of_key(key));
    std::string head = row.id + ":";
    row.context = origin.compare(0, head.size(), head) == 0 ? origin.substr(head.size()) : std::string();
    return true;
}

void App::svc_plays_send(bool quit)
{
    for (SvcPlay& p : svc_plays_.take()) {
        if (!svc_send_)
            continue;
        SvcEvent e;
        e.play = std::move(p.play);
        e.key = p.key;
        e.start_at = p.start_boot;
        e.start_ms = p.start_ms;
        e.end_at = p.end_boot;
        e.end_ms = p.end_ms;
        e.context = std::move(p.context);
        e.report = std::move(p.report);
        for (const SvcPlayMark& m : p.marks)
            e.actions.push_back({m.boot_ms, m.ms, m.start});
        svc_send_->play_event(p.id, e, quit);
    }
}

void App::svc_report(const std::string& id, uint32_t stream, const std::string& report)
{
    svc_plays_.report(id, stream, report);
}

void App::svc_quit()
{
    svc_plays_.close(boot_now());
    svc_plays_send(true);
}

void App::track_play()
{
    if (!player_)
        return;
    std::vector<PlayEdge> edges = player_->take_edges();
    std::shared_ptr<const Snapshot> lib = player_->library();
    uint32_t t = player_->track();
    const TrackView* v = player_->remote().get(t);
    uint64_t key = 0;
    if (v && (v->kind != RemoteKind::Service || !svc_path_key(v->service, v->path, key)))
        v = nullptr;
    PlaySample s;
    s.boot_ms = boot_now();
    s.key = player_->key();
    s.track = v ? svc_history_id(svc_track_path(v->service, key))
                : lib && t < lib->tracks() ? lib->track(t).id : 0;
    s.pos_ms = player_->position_ms();
    s.dur_ms = player_->duration_ms();
    s.playing = player_->playing();
    s.held = player_->position_held();
    s.local = !phone_.active;
    s.live = link_ && link_->live_peer(bt_.companion_phone);
    for (const PlayEdge& e : edges) {
        SvcPlayRow row;
        svc_plays_.edge(e, e.kind == PlayEdge::Started && svc_play_row(e.key, row) ? &row : nullptr);
    }
    svc_plays_.sample(s);
    svc_plays_send(false);
    if (!playlog_ && !cardlog_)
        return;
    for (const PlayEdge& e : edges)
        tracker_.edge(e);
    tracker_.sample(s);
    if (tracker_.need_text()) {
        PlayEntry& e = tracker_.text();
        if (v) {
            e.track = s.track;
            e.service = v->service;
            e.service_key = key;
        } else if (!s.track || !link_play_entry(*lib, t, e)) {
            e.track = 0;
        }
    }
    for (PlayEntry& e : tracker_.take()) {
        if (!e.service.empty()) {
            const RemoteRows& rr = player_->remote();
            const TrackView* at = rr.get(rr.find(hash64(svc_track_path(e.service, e.service_key))));
            if (!at) {
                log_info("funeos: play past the rule with its service row gone, not logged\n");
                continue;
            }
            if (!link_play_text(*at, e))
                e.track = 0;
        }
        if (!e.track) {
            log_info("funeos: play past the rule with no artist tag, not logged\n");
            continue;
        }
        Scrobble to = prefs().scrobble;
        PlayLog* log = to == Scrobble::Phone ? playlog_ : to == Scrobble::Card && cardlog_ ? &cardlog_->store() : nullptr;
        if (!log) {
            log_info("funeos: play past the rule, scrobble off\n");
            continue;
        }
        if (to == Scrobble::Card && e.live_seen) {
            log_info("funeos: play past the rule seen live by the phone app, not queued for the card\n");
            continue;
        }
        e.this_boot = true;
        int64_t wall = wall_ ? wall_() : (int64_t)time(nullptr);
        std::tm w{};
        time_t ws = (time_t)wall;
        localtime_r(&ws, &w);
        if (w.tm_year + 1900 >= (tok::settings_clockYearMin >> kFxBits)) {
            e.timed = true;
            e.start_local_s = wall - (s.boot_ms - e.boot_open) / 1000;
            e.has_zone = log->has_zone();
            e.zone_s = log->zone_s();
        }
        if (to == Scrobble::Card)
            e.card = base_of(card_dir_);
        uint32_t seq = log->append(e);
        log_info("funeos: %s %u: %s, %u of %u ms%s%s\n", to == Scrobble::Card ? "scrobbler log" : "play log", seq,
                 e.title.c_str(), e.played_ms, e.dur_ms, e.timed ? "" : ", no clock", e.live_seen ? ", live seen" : "");
    }
}

void App::card_log_tick(int64_t now)
{
    if (!cardlog_)
        return;
    CardState st;
    st.ready = card_mounted() && !storage_ && !(sys_ && (sys_->releasing() || sys_->card_changing())) &&
               (!player_ || player_->card_ready());
    st.key = base_of(card_dir_);
    st.mounts = sys_ ? sys_->mounts() : 0;
    cardlog_->tick(now, st);
}

bool App::clock_to(int64_t s, bool has_zone, int32_t zone)
{
    if (!set_clock_ || !set_clock_(s))
        return false;
    if (playlog_)
        playlog_->clock_set(s, boot_now(), has_zone, zone);
    if (cardlog_)
        cardlog_->store().clock_set(s, boot_now(), has_zone, zone);
    return true;
}

void App::begin_home_enter(int64_t now, int stagger)
{
    phase_ = Phase::HomeEnter;
    phase_start_ = now;
    int end = 0;
    for (size_t i = 0; i < items_.size(); i++) {
        items_[i].enter.run(now, 0, kOne, ms(tok::motion_homeEnter), Curve::Decel, (int)i * stagger);
        end = std::max(end, (int)i * stagger + ms(tok::motion_homeEnter));
    }
    peek_enter_.run(now, 0, kOne, ms(tok::motion_homeEnterPeek), Curve::Decel);
    qp_front_ = pan_moving_ = pan_drag_ = pan_finishing_ = false;
    pan_until_ = std::min(pan_until_, now);
    pan_.set(0);
    pan_press_end();
    phase_end_ = now + end;
    full_ = true;
}

void App::move_focus(int to, int64_t now, bool animate)
{
    to = std::clamp(to, 0, (int)items_.size() - 1);
    if (to == focus_)
        return;
    if (board::kMipPan && !qp_front_ && menu_level_ok_ && !menu_stale_ && items_.size() <= 32)
        menu_moved_ |= 1u << focus_ | 1u << to;
    else
        menu_stale_ = true;
    pan_stale_ = true;
    focus_ahead_ = false;
    int a = animate ? ms(tok::motion_focusAlpha) : 0;
    items_[focus_].alpha.retarget(now, tok::type_homeItem_alphaDim, a, Curve::Linear);
    items_[to].alpha.retarget(now, tok::type_homeItem_alpha, a, Curve::Linear);
    focus_ = to;
    focus_at_ = now;
    home_items_.focus(to, true, now);
    if (home_items_.key) {
        if (home_back_glow_.key() == to)
            home_back_glow_.clear();
        if (home_glow_.key() >= 0 && home_glow_.key() != to)
            std::swap(home_glow_, home_back_glow_);
        home_glow_.down(to, now);
    }
}

pos64 App::home_view() const
{
    return (pos64)kHome.mark_y - tok::homeWatermarkGap - kHome.first + kHome.pitch;
}

fx App::watermark_baseline() const
{
    return std::max(kHome.mark_y, item_baseline((int)items_.size() - 1) + tok::homeWatermarkGap);
}

void App::home_limit()
{
    pos64 limit = (pos64)items_.size() * kHome.pitch - home_view();
    home_scroll_.set_limit(limit < kOne ? 0 : limit);
}

pos64 App::home_want(int item) const
{
    pos64 top = (pos64)item * kHome.pitch, off = home_scroll_.target(), want = off;
    if (top < off)
        want = top;
    else if (top + kHome.pitch > off + home_view())
        want = top + kHome.pitch - home_view();
    return want;
}

void App::home_into(int64_t now)
{
    pos64 want = home_want(focus_);
    if (want != home_scroll_.target())
        home_scroll_.animate(now, want, ms(tok::motion_scroll), Curve::EaseIn);
}

void App::home_show(int item)
{
    pos64 want = home_want(item);
    if (want == home_scroll_.pos() && want == home_scroll_.target())
        return;
    home_scroll_.set(want);
    drawn_.clear();
    menu_stale_ = true;
}

void App::home_focus_after_scroll(int64_t now)
{
    pos64 off = home_scroll_.pos_in(), top = (pos64)focus_ * kHome.pitch;
    if (top >= off && top + kHome.pitch <= off + home_view())
        return;
    int first = (int)((off + kHome.pitch - 1) / kHome.pitch);
    int last = std::max(first, (int)((off + home_view()) / kHome.pitch) - 1);
    move_focus(top < off ? first : last, now, false);
}

void App::stream_model(const StreamModel& m, int64_t now)
{
    now = step_time(now);
    if (m == stream_m_)
        return;
    bool had = !stream_m_.rows.empty();
    stream_m_ = m;
    if (m.keys.id.empty())
        keys_done_.clear();
    {
        Scope scope(Fit::Std, "home");
        TextStyle hs = role::homeSubtitle.style();
        std::string sub = stream_home_sub(m.rows, to64(canvas_w()) - to64(kHome.text_x + tok::homeSubtitleX),
                                          [&](const std::string& x) { return fonts_.width64(hs, x.c_str()); });
        if (sub != stream_sub_) {
            stream_sub_ = sub;
            for (Item& it : items_)
                if (strcmp(it.name, "streaming") == 0) {
                    it.sub = stream_sub_.c_str();
                    it.sub_w64 = fonts_.width64(role::homeSubtitle.style(), it.sub);
                }
            menu_stale_ = pan_stale_ = true;
            full_ = true;
        }
    }
    stream_page_.set_rows(m.rows, now);
    bool kept = false;
    for (const StreamRow& r : m.rows)
        kept |= r.id == stream_target_;
    if (!kept && over_ == Over::Sheet && sheet_.stream && !over_closing_)
        close_overlay(now);
    if (!kept && over_ == Over::Dialog && dialog_ == DialogKind::SvcClear && !over_closing_)
        close_overlay(now);
    if (started_ && had != !m.rows.empty())
        settings_.set_info(settings_info(), now);
    stream_tick(now);
}

std::vector<AppsRow> App::apps_rows() const
{
    std::vector<AppsRow> rows = apps_m_.rows;
    for (AppsRow& r : rows) {
        if (!r.installed && !r.installing && apps_carded_.count(r.id)) {
            r.word = apps_progress_word(0, 0);
            r.installing = true;
        }
        if (!prefs().streaming && r.installed && r.pages && r.fits && !r.installing && r.word != "clearing" &&
            r.word != "removing" && r.word != "update pending")
            r.word = "streaming off";
    }
    return rows;
}

void App::apps_sub()
{
    Scope scope(Fit::Std, "home");
    TextStyle hs = role::homeSubtitle.style();
    std::string sub = apps_home_sub(apps_m_.rows, to64(canvas_w()) - to64(kHome.text_x + tok::homeSubtitleX),
                                    [&](const std::string& x) { return fonts_.width64(hs, x.c_str()); });
    if (sub == apps_sub_)
        return;
    apps_sub_ = sub;
    for (Item& it : items_)
        if (strcmp(it.name, "apps") == 0) {
            it.sub = apps_sub_.c_str();
            it.sub_w64 = fonts_.width64(hs, it.sub);
        }
    menu_stale_ = pan_stale_ = true;
    full_ = true;
}

void App::apps_model(const AppsModel& m, int64_t now)
{
    now = step_time(now);
    if (m == apps_m_)
        return;
    bool fresh = !m.asks.empty();
    for (const AppsAsk& a : apps_m_.asks)
        fresh = fresh && !(a.id == m.asks.front().id && a.sha == m.asks.front().sha);
    apps_m_ = m;
    apps_streaming_ = prefs().streaming;
    for (auto it = apps_carded_.begin(); it != apps_carded_.end();) {
        bool keep = false, gone = false;
        for (const AppsRow& r : m.rows) {
            keep = keep || (r.id == *it && (!r.installed || r.installing || r.update_pending));
            gone = gone || (r.installed && r.id == *it && r.removing);
        }
        it = keep && !gone ? std::next(it) : apps_carded_.erase(it);
    }
    bool asked = false;
    for (const AppsAsk& a : m.asks)
        asked = asked || (a.id == apps_asked_ && a.sha == apps_asked_sha_);
    if (!asked) {
        apps_asked_.clear();
        apps_asked_sha_.clear();
    }
    if (fresh && off_ && !storage_ && apps_waiting())
        wake(now);
    apps_page_.set_rows(apps_rows(), now);
    apps_sub();
    if (over_ == Over::Sheet && sheet_.apps && !over_closing_) {
        bool here = false;
        for (const AppsRow& r : m.rows)
            here = here || (r.installed && r.id == apps_target_);
        if (!here)
            close_overlay(now);
        return;
    }
    if (over_ != Over::Dialog || over_closing_)
        return;
    bool kept = false;
    for (const AppsRow& r : apps_m_.rows)
        kept = kept || (dialog_ == DialogKind::AppInstall ? !r.installed && r.file == apps_file_
                                                          : r.installed && r.id == apps_target_);
    bool mine =
        dialog_ == DialogKind::AppInstall || dialog_ == DialogKind::AppRemove || dialog_ == DialogKind::AppClear;
    if (!kept && mine)
        close_overlay(now);
}

void App::apps_done(const AppsDone& d, int64_t now)
{
    now = step_time(now);
    std::string name = d.name;
    for (const AppsRow& r : apps_m_.rows)
        if (r.id == d.id && !r.name.empty())
            name = r.name;
    if (d.link) {
        if (apps_carded_.erase(d.id)) {
            apps_page_.set_rows(apps_rows(), now);
            return;
        }
        toast_.show(now, name + " installed", "");
        return;
    }
    if (d.ok)
        return;
    if (apps_carded_.erase(d.id))
        apps_page_.set_rows(apps_rows(), now);
    std::string why = apps_error_word(d.word);
    if (!d.fit_word.empty())
        why = d.fit_word;
    else if (d.word == "fit")
        for (const AppsRow& r : apps_m_.rows)
            if (!r.installed && r.id == d.id && !r.fits)
                why = r.word;
    apps_errors_.push_back({name, why});
    apps_tick(now);
}

void App::apps_ask(const std::string& title, std::vector<std::string> leads, const std::string& yes,
                   const std::string& no, DialogKind k, bool focus_yes, int64_t now)
{
    std::vector<std::string> items, wraps, whole;
    int end = 0;
    bool kept = keep_dialog(
        no.empty() ? 1 : 2, wraps, {},
        [&] {
            TextStyle ms = sz().dialogItem.style();
            ms.tcase = Case::Mixed;
            int max64 = to64(canvas_w() - tok::edge) - to64(tok::edge);
            items.clear();
            wraps.clear();
            whole.clear();
            for (const std::string& l : leads) {
                std::vector<std::string> parts =
                    stream_split_clip(l, max64, [&](const std::string& x) { return fonts_.width64(ms, x.c_str()); });
                if (parts.empty())
                    continue;
                whole.push_back(l);
                items.push_back(parts[0]);
                wraps.push_back(parts.size() > 1 ? parts[1] : "");
            }
        },
        &end);
    if (end > px(surface_bottom())) {
        items = whole;
        wraps.assign(wraps.size(), "");
    }
    int lead = (int)items.size();
    items.push_back(yes);
    if (!no.empty())
        items.push_back(no);
    open_dialog(k, title.c_str(), items, focus_yes || no.empty() ? lead : lead + 1, now, lead, wraps, {}, kept);
    if (lead)
        menu_.cells({}, std::vector<bool>((size_t)lead, true), -1);
}

void App::apps_open(const AppsRow& r, int64_t now)
{
    if (r.installing)
        return;
    if (!r.fits) {
        toast_.show(now, r.name, r.word);
        return;
    }
    if (!r.installed) {
        apps_file_ = r.file;
        apps_target_ = r.id;
        apps_ask(r.update ? "update app?" : "install app?",
                 {r.name, apps_version_word(r.version) + ", " + size_mb_word(r.size)},
                 r.update ? "update app" : "install app", "cancel", DialogKind::AppInstall, true, now);
        return;
    }
    if (r.word == "stopped") {
        apps_target_ = r.id;
        apps_ask("app stopped", {r.name}, "close", "", DialogKind::AppStopped, true, now);
        return;
    }
    if (r.pages && !prefs().streaming) {
        toast_.show(now, "streaming is off", "settings > streaming");
        return;
    }
    if (r.pages) {
        svc_open(r.id, now);
        return;
    }
    log_info("funeos: apps: %s is a canvas app, nothing opens it yet\n", r.id.c_str());
}

void App::apps_tick(int64_t now)
{
    if (in_stack(PageId::Apps))
        apps_page_.prepare();
    else
        apps_page_.drop_icons();
    if (apps_streaming_ != prefs().streaming) {
        apps_streaming_ = prefs().streaming;
        apps_page_.set_rows(apps_rows(), now);
    }
    if (apps_ask_by_ >= 0) {
        bool open = over_ == Over::Dialog && dialog_ == DialogKind::AppAsk && !over_closing_;
        bool held = false;
        for (const AppsAsk& a : apps_m_.asks)
            held = held || (a.id == apps_ask_id_ && a.sha == apps_sha_);
        if (!open || !held || now >= apps_ask_by_) {
            log_info("funeos: apps: ask %s closed, %s\n", apps_ask_id_.c_str(),
                     !held ? "gone" : now >= apps_ask_by_ ? "deadline" : "dismissed");
            if (apps_send_ && held) {
                apps_send_->confirm(apps_ask_id_, apps_sha_, false);
                log_info("funeos: apps: ask %s answered no\n", apps_ask_id_.c_str());
            }
            apps_ask_id_.clear();
            apps_ask_by_ = -1;
            if (open)
                close_overlay(now);
        }
        return;
    }
    if (!apps_free())
        return;
    if (!apps_errors_.empty()) {
        std::vector<std::string> leads = std::move(apps_errors_.front());
        apps_errors_.erase(apps_errors_.begin());
        apps_ask("not installed", leads, "close", "", DialogKind::AppError, true, now);
        return;
    }
    if (!apps_waiting())
        return;
    const AppsAsk& a = apps_m_.asks.front();
    bool update = false;
    for (const AppsRow& r : apps_m_.rows)
        update = update || (r.installed && r.id == a.id);
    apps_ask_id_ = a.id;
    apps_sha_ = a.sha;
    apps_asked_ = a.id;
    apps_asked_sha_ = a.sha;
    apps_ask_by_ = a.until > 0 ? a.until : now + kSvcAskMs;
    log_info("funeos: apps: ask %s version %u opened, until %lld\n", a.id.c_str(), a.version,
             (long long)apps_ask_by_);
    apps_ask(update ? "update app?" : "install app?",
             {a.name, apps_version_word(a.version) + ", " + size_mb_word(a.size)},
             update ? "update app" : "install app", "cancel", DialogKind::AppAsk, true, now);
}

bool App::apps_waiting() const
{
    if (!apps_send_ || apps_ask_by_ >= 0 || apps_m_.asks.empty())
        return false;
    const AppsAsk& a = apps_m_.asks.front();
    return !(a.id == apps_asked_ && a.sha == apps_asked_sha_);
}

bool App::apps_free() const
{
    return started_ && !off_ && !storage_ && over_ == Over::None && page_settled();
}

void App::set_svc_send(SvcSend* s)
{
    svc_send_ = s;
    svc_page_.set_send(s);
    svc_artist_.set_send(s);
    svc_album_.set_send(s);
    svc_login_.set_send(s);
}

void App::set_svc_art(SvcArt* a)
{
    svc_art_ = a;
    tiles_.set_svc_art(a);
}

bool App::svc_cover_of(uint32_t track, std::string& id, std::string& ref) const
{
    if (!player_ || !prefs().streaming || !remote_track(track))
        return false;
    TrackView v = player_->info(track);
    if (!v.valid || v.kind != RemoteKind::Service || v.service.empty() || v.art.empty())
        return false;
    id = v.service;
    ref = v.art;
    return true;
}

void App::svc_art_ready(const std::string& id, const std::string& ref)
{
    if (np_.shown_service() == id && np_.shown_art() == ref)
        np_.invalidate();
    if (qp_.shows_art(id, ref))
        qp_dirty();
    for (SvcPage* pg : {&svc_page_, &svc_artist_, &svc_album_})
        if (pg->shows_art(id, ref))
            pg->invalidate();
}

const SvcView* App::svc_view(const std::string& id) const
{
    for (const SvcView& v : svc_views_)
        if (v.id == id)
            return &v;
    return nullptr;
}

void App::svc_model(const std::vector<SvcView>& v, int64_t now)
{
    now = step_time(now);
    if (v == svc_views_) {
        svc_phone_take(now);
        return;
    }
    for (const SvcView& n : v) {
        const SvcView* o = svc_view(n.id);
        if (!n.online || !o || o->online)
            continue;
        for (PageId p : {PageId::Service, PageId::SvcArtist, PageId::SvcAlbum})
            if (in_stack(p) && svc_on(p)->id() == n.id)
                svc_on(p)->retry_net();
    }
    svc_views_ = v;
    svc_phone_take(now);
    if (const SvcView* lv = svc_login_.id().empty() ? nullptr : svc_view(svc_login_.id()))
        svc_login_.set_login(lv->login, now);
    if (over_ == Over::Sheet && (sheet_.svc || sheet_.svc_value) && !over_closing_ && !svc_view(svc_target_)) {
        cancel_touch();
        close_overlay(now);
    }
    if (over_ == Over::Dialog && dialog_ == DialogKind::SvcRemove && !over_closing_ && !svc_view(svc_target_))
        close_overlay(now);
    if (phase_ == Phase::Page && top() == PageId::Settings)
        settings_.set_info(settings_info(), now);
}

void App::svc_page_reply(const SvcPageReply& r, int64_t now)
{
    now = step_time(now);
    if (svc_fetch_reply(r, now))
        return;
    for (SvcPage* pg : {&svc_page_, &svc_artist_, &svc_album_})
        if (pg->answer(r, now))
            return;
}

void App::svc_fav_tick()
{
    std::string id = np_.shown_service(), path = np_.shown_path();
    uint64_t key = 0;
    const SvcView* sv = svc_path_key(id, path, key) ? svc_view(id) : nullptr;
    bool on = sv && sv->favorites && prefs().streaming;
    if (!on)
        path.clear();
    if (path == np_fav_.path && on && np_fav_.signed_in < 0 && sv->signed_in == 1) {
        np_fav_.signed_in = sv->signed_in;
        np_fav_.account = sv->account;
    }
    if (path == np_fav_.path && (!on || (sv->signed_in == np_fav_.signed_in && sv->account == np_fav_.account)))
        return;
    np_fav_ = SvcFav();
    np_fav_.path = path;
    if (!on)
        return;
    np_fav_.id = id;
    np_fav_.key = key;
    np_fav_.signed_in = sv->signed_in;
    np_fav_.account = sv->account;
    if (sv->signed_in != 0 && svc_send_)
        np_fav_.get = svc_send_->favorite_get(np_fav_.id, key);
}

void App::svc_fav_reply(const SvcFavReply& r, int64_t now)
{
    now = step_time(now);
    if (r.get) {
        if (!r.ask || r.ask != np_fav_.get || r.id != np_fav_.id)
            return;
        np_fav_.get = 0;
        if (r.err != SvcFavErr::None)
            return;
        bool on = std::find(r.on.begin(), r.on.end(), np_fav_.key) != r.on.end();
        bool off = std::find(r.off.begin(), r.off.end(), np_fav_.key) != r.off.end();
        np_fav_.state = on ? 1 : off ? 0 : -1;
        return;
    }
    auto it = fav_writes_.find(r.ask);
    if (it == fav_writes_.end())
        return;
    SvcFavWrite w = it->second;
    fav_writes_.erase(it);
    bool drawn = w.id == np_fav_.id && w.path == np_fav_.path;
    if (r.err == SvcFavErr::None) {
        if (drawn && np_fav_.state != (w.on ? 1 : 0)) {
            np_fav_.state = w.on ? 1 : 0;
            np_.favorite_changed();
        }
        toast_.show(now, w.on ? "added to favorites" : "removed from favorites", w.title);
        for (SvcPage* pg : {&svc_page_, &svc_artist_, &svc_album_})
            pg->changed(r.id, r.changed);
        return;
    }
    toast_.show(now, r.err == SvcFavErr::NoNetwork   ? "no network"
                     : r.err == SvcFavErr::SignedOut ? "not signed in"
                     : r.err == SvcFavErr::NoCard    ? kCardUnavailable
                                                     : kFavsUnchanged,
                "");
    if (drawn && svc_send_)
        np_fav_.get = svc_send_->favorite_get(w.id, w.key);
}

void App::svc_act_reply(const SvcActReply& r, int64_t now)
{
    auto it = act_writes_.find(r.ask);
    if (it == act_writes_.end())
        return;
    SvcActWrite w = it->second;
    act_writes_.erase(it);
    if (r.err == SvcActErr::None) {
        toast_.show(now, w.verb == svcproto::val::VERB::download ? "added to downloads" : "removed from downloads",
                    w.title);
        for (SvcPage* pg : {&svc_page_, &svc_artist_, &svc_album_})
            pg->changed(r.id, r.changed);
        return;
    }
    toast_.show(now, r.err == SvcActErr::SignedOut ? "not signed in"
                     : r.err == SvcActErr::NoCard  ? kCardUnavailable
                     : r.err == SvcActErr::NoSpace ? "card full"
                     : r.err == SvcActErr::Full    ? "downloads full"
                                                   : kDownloadsUnchanged,
                "");
}

void App::svc_refresh(const SvcRefresh& r)
{
    for (SvcPage* pg : {&svc_page_, &svc_artist_, &svc_album_})
        pg->changed(r.id, r.nodes);
}

void App::svc_note(const SvcNote& n, int64_t now)
{
    if (n.kind == SvcNoteKind::Keys) {
        std::string c = std::to_string(n.n);
        const SvcView* v = svc_view(n.id);
        if (n.keys == SvcKeysImport::Saved)
            toast_.show(now, lower(v ? v->name : n.id), c + (n.n == 1 ? " key saved" : " keys saved"));
        else if (n.keys == SvcKeysImport::Bad)
            toast_.show(now, n.id + ".txt", "line " + c + " not read");
        else
            toast_.show(now, n.id + ".txt", "keys not saved");
        return;
    }
    if (n.kind == SvcNoteKind::PhoneLogin) {
        svc_take_ = n.id;
        svc_take_phone_ = n.phone;
        return;
    }
    if (n.why == SvcLogout::Dropped)
        svc_logout_toast(n.why, n.swap ? "" : "no card", now);
    else if (n.why == SvcLogout::Failed)
        svc_logout_toast(n.why, "", now);
}

bool App::svc_take_due() const { return !svc_take_.empty() && !storage_ && over_ != Over::Dialog && page_settled(); }

void App::svc_phone_take(int64_t now)
{
    const SvcView* v = svc_take_.empty() ? nullptr : svc_view(svc_take_);
    bool open = v && (v->login.status == SvcLoginStatus::Starting || v->login.status == SvcLoginStatus::Pending);
    if (!open || jump_blocked(PageId::SvcLogin)) {
        svc_take_.clear();
        return;
    }
    if (!svc_take_due())
        return;
    bool here = in_stack(PageId::SvcLogin), other = here && svc_login_.id() != v->id;
    SvcLoginShown o = svc_login_.shown(now);
    bool phone = v->login.status == SvcLoginStatus::Pending ? v->login.phone : svc_take_phone_;
    svc_take_.clear();
    if (other && (o == SvcLoginShown::Starting || o == SvcLoginShown::Pending))
        return;
    bool swap = other && phase_ == Phase::Page && top() == PageId::SvcLogin;
    if (!here || swap) {
        cancel_touch();
        if (over_ == Over::Volume)
            vol_.dismiss();
        else if (over_ == Over::PullDown)
            pull_.dismiss();
        guard_down_at_ = -1;
        if (kbd_.active())
            kbd_.close();
        adjust_close(true, now);
        close_value_sheet(true, true, now);
        close_row_sheet(true, now);
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
    }
    hide_saver(now, Hide::Land);
    if (swap)
        replace_page(PageId::SvcLogin, now);
    svc_login_.open(*v, now, phone, false);
    svc_login_.set_login(v->login, now);
    if (!here && phase_ == Phase::Home)
        leave_home(PageId::SvcLogin, now);
    else if (!here)
        push_page(PageId::SvcLogin, now);
}

void App::svc_act_send(const std::string& id, const std::string& node, uint64_t key, uint8_t verb,
                       const std::string& title, int64_t now)
{
    uint32_t a = svc_send_ ? svc_send_->action(id, node, key, verb) : 0;
    if (!a) {
        toast_.show(now, kDownloadsUnchanged, "");
        return;
    }
    act_writes_[a] = SvcActWrite{id, title, verb};
}

void App::svc_logout_toast(SvcLogout r, const std::string& word, int64_t now)
{
    if (r == SvcLogout::NoCard)
        toast_.show(now, kCardUnavailable, "");
    else if (r == SvcLogout::Stopped || r == SvcLogout::Refused || r == SvcLogout::Clearing ||
             r == SvcLogout::Dropped || r == SvcLogout::Failed)
        toast_.show(now, kSignOutNotDone, word);
}

bool App::svc_gone(const std::string& id) const
{
    const SvcView* v = svc_view(id);
    return !v || !prefs().streaming || (v->needs_card && !card_mounted());
}

bool App::svc_recent(const std::string& id) const
{
    const SvcView* v = svc_view(id);
    return v && v->signed_in != 0 && prefs().streaming && card_mounted();
}

SvcRecent App::recent() const
{
    SvcRecent r;
    r.rev = recent_sig();
    if (svc_hist_)
        r.view = [this](uint64_t id) -> const TrackView* {
            const TrackView* v = svc_hist_->view(id);
            return v && svc_recent(v->service) ? v : nullptr;
        };
    return r;
}

uint64_t App::recent_sig() const
{
    if (!svc_hist_)
        return 0;
    uint64_t h = svc_hist_->history_rev();
    for (const SvcView& v : svc_views_)
        if (svc_recent(v.id))
            h = hash64(v.id, h);
    return h;
}

uint64_t App::qp_now_key() const
{
    return player_ && !player_->empty() ? (uint64_t)player_->key() << 2 | (player_->will_play() ? 0 : 2) | 1 : 0;
}

QpNow App::qp_now() const
{
    QpNow n;
    n.key = qp_now_key();
    if (!n.key)
        return n;
    n.on = true;
    n.paused = !player_->will_play();
    uint32_t t = player_->track();
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (const TrackView* v = player_->remote().get(t)) {
        n.title = v->title;
        if (v->kind == RemoteKind::Service) {
            n.service = v->service;
            n.art = v->art;
        }
    } else if (lib && t < lib->tracks()) {
        n.track = t;
        n.title = lib->str(lib->track(t).title);
    }
    return n;
}

bool App::qp_stale() const
{
    return marks_ && (marks_->rev() != qp_.built_rev() || recent_sig() != qp_.built_svc() ||
                      qp_now_key() != qp_.built_now());
}

uint32_t App::recent_row(uint64_t id, std::string& origin)
{
    const TrackView* v = svc_hist_ ? svc_hist_->view(id) : nullptr;
    if (!player_ || !v || !svc_recent(v->service))
        return kNone;
    origin = v->service + ":history";
    uint32_t row = player_->remote().add(RemoteKind::Service, *v);
    if (row != kNone)
        player_->remote_changed();
    return row;
}

void App::svc_sheet_tick(int64_t now)
{
    const SvcView* v = svc_view(svc_target_);
    if (!v)
        return;
    if (sheet_.svc_value) {
        const SvcSettingView* st = svc_setting(*v, svc_key_);
        if (!st || st->choices != sheet_verbs_) {
            cancel_touch();
            close_overlay(now);
        }
        return;
    }
    bool phone = svc_sheet_phone(*v);
    std::vector<std::string> verbs = svc_sheet_verbs(*v, phone);
    if (verbs == sheet_verbs_ && svc_sheet_cells(*v, phone) == svc_values_)
        return;
    std::vector<std::string> keys = svc_sheet_keys(*v, phone);
    int f = menu_.focus(), at = -1;
    bool shown = f >= 0 && f < (int)sheet_verbs_.size() && f < (int)svc_keys_.size();
    for (size_t i = 0; shown && at < 0 && i < verbs.size(); i++)
        if (keys[i] == svc_keys_[(size_t)f] && (!keys[i].empty() || verbs[i] == sheet_verbs_[(size_t)f]))
            at = (int)i;
    cancel_touch();
    if (sheet_verbs_.empty() || verbs[0] != sheet_verbs_[0] || (shown && at < 0)) {
        close_overlay(now);
        return;
    }
    svc_sheet_menu(*v, now);
    if (at >= 0)
        menu_.list().set_focus(at, 0, now, false);
    over_dirty_ = true;
}

void App::svc_tick(int64_t now)
{
    svc_fetch_tick(now);
    if (over_ == Over::Sheet && (sheet_.svc || sheet_.svc_value) && !over_closing_ && prefs().streaming)
        svc_sheet_tick(now);
    if (!prefs().streaming) {
        if (over_ == Over::Sheet && (sheet_.svc || sheet_.svc_value || sheet_.svc_row) && !over_closing_) {
            cancel_touch();
            close_overlay(now);
        }
        if (over_ == Over::Dialog && (dialog_ == DialogKind::SvcClear || dialog_ == DialogKind::SvcRemove) &&
            !over_closing_)
            close_overlay(now);
        if (over_ == Over::Keyboard && kbd_.request().target == KbTarget::SvcSearch && !over_closing_)
            close_keyboard(now);
        if (in_stack(PageId::Service) || in_stack(PageId::SvcArtist) || in_stack(PageId::SvcAlbum) ||
            in_stack(PageId::SvcLogin)) {
            if (phase_ == Phase::Page && over_ == Over::None)
                go_home(now);
            return;
        }
    }
    PageId t = top();
    SvcPage* sp = svc_on(t);
    const std::string* id = sp ? &sp->id() : t == PageId::SvcLogin ? &svc_login_.id() : nullptr;
    if (id && phase_ == Phase::Page && svc_gone(*id)) {
        if (over_ == Over::Keyboard && kbd_.request().target == KbTarget::SvcSearch && !over_closing_)
            close_keyboard(now);
        if (over_ == Over::Sheet && sheet_.svc_row && !over_closing_) {
            cancel_touch();
            close_overlay(now);
        }
        if (over_ == Over::None)
            pop_page(now);
        return;
    }
    bool page = phase_ == Phase::Page;
    if (in_stack(PageId::Service))
        svc_page_.tick(now, page && t == PageId::Service);
    if (in_stack(PageId::SvcArtist))
        svc_artist_.tick(now, page && t == PageId::SvcArtist);
    if (in_stack(PageId::SvcAlbum))
        svc_album_.tick(now, page && t == PageId::SvcAlbum);
    if (in_stack(PageId::SvcLogin) || (phase_ == Phase::PageExit && pending_page_ == PageId::SvcLogin)) {
        const SvcView* lv = svc_view(svc_login_.id());
        svc_login_.set_phone_ok(lv && lv->phone && link_ && link_->svc_phone());
        svc_login_.tick(now);
    }
}

void App::svc_open(const std::string& id, int64_t now)
{
    const SvcView* v = svc_view(id);
    if (!v || svc_gone(id) || phase_ != Phase::Page || over_ != Over::None)
        return;
    int key = svc_key(id);
    if (v->signed_in == 0) {
        push_row_ = -1;
        if (press_take(PageId::SvcLogin, key))
            svc_login_.ask_login();
        else
            svc_login_.open(*v, now);
        push_page(PageId::SvcLogin, now);
        return;
    }
    if (!press_take(PageId::Service, key))
        svc_page_.open_hub(*v, now, radio_possible());
    push_page(PageId::Service, now);
}

void App::replace_page(PageId id, int64_t now)
{
    push_page(id, now);
    replacing_ = phase_ == Phase::PageExit && pending_page_ == id && !popping_;
}

std::vector<uint32_t> App::svc_queue(const std::string& id, const std::vector<SvcRow>& rows)
{
    std::vector<TrackView> views;
    views.reserve(rows.size());
    for (const SvcRow& r : rows) {
        TrackView v;
        v.valid = v.remote = true;
        v.kind = RemoteKind::Service;
        v.service = id;
        v.path = svc_track_path(id, r.key);
        v.title = r.title;
        v.artist = r.artist.empty() ? r.subtitle : r.artist;
        v.art = r.art;
        v.artist_art = r.artist_art;
        views.push_back(std::move(v));
    }
    std::vector<uint32_t> q = player_->remote().add_batch(RemoteKind::Service, views);
    player_->remote_changed();
    return q;
}

void App::svc_play(SvcPage& pg, DetailPage::Act a, int64_t now)
{
    std::vector<SvcRow> rows;
    uint32_t start = 0;
    if (!player_ || !svc_view(pg.id()) || !pg.tracks(rows, start))
        return;
    std::vector<uint32_t> q = svc_queue(pg.id(), rows);
    std::string origin = pg.id() + ":" + pg.feed().node();
    if (a == DetailPage::Act::Add) {
        add_tracks(q, false, pg.title(), now, origin);
        return;
    }
    bool shuffle = a == DetailPage::Act::Shuffle;
    PageId from = top();
    size_t deep = depth();
    if (prefs().auto_np)
        leave_play(now);
    local_play([this, q, start, shuffle, from, deep, now, origin](int64_t at) {
        bool ok = shuffle ? player_->play_source(q, true, origin) : player_->play(q, start, false, origin);
        if (!ok)
            log_info("funeos: nothing to play\n");
        poll_player(at);
        auto_now_playing(ok, from, deep, now, at);
    }, now);
    leave_played();
}

SvcPage* App::svc_on(PageId id)
{
    return id == PageId::Service     ? &svc_page_
           : id == PageId::SvcArtist ? &svc_artist_
           : id == PageId::SvcAlbum  ? &svc_album_
                                     : nullptr;
}

void App::svc_row_verb(const std::string& verb, int64_t now)
{
    SvcPage* pg = svc_on(top());
    bool dl = svc_dl_verb(verb);
    if (!pg || pg->id() != svc_target_ ||
        (!dl && (!player_ || (verb != "play" && verb != "shuffle" && verb != "play next" &&
                              verb != "add to now playing"))))
        return;
    if (svc_gone(svc_target_)) {
        const SvcView* v = svc_view(svc_target_);
        if (v && v->needs_card && prefs().streaming)
            toast_.show(now, kCardUnavailable, "");
        return;
    }
    if (dl) {
        bool add = verb == "download" || verb == "retry download" || verb == "download again";
        svc_act_send(svc_target_, svc_row_.kind == SvcRowKind::Track ? std::string() : svc_row_.node, svc_row_.key,
                     add ? svcproto::val::VERB::download : svcproto::val::VERB::remove, sheet_.title, now);
        return;
    }
    if (svc_row_.kind != SvcRowKind::Track) {
        svc_fetch_ = SvcFetch{svc_target_, verb, sheet_.title, svc_target_ + ":" + svc_row_.node, SvcFeed()};
        svc_fetch_.feed.reset(svc_row_.node, false, true, svc_row_.flags & svcproto::rowLocal);
        svc_fetch_tick(now);
        return;
    }
    std::vector<SvcRow> rows;
    uint32_t start = 0;
    if (verb == "play" && pg->tracks_from(svc_item_, rows, start) && rows[start].key != svc_row_.key) {
        auto at = std::find_if(rows.begin(), rows.end(), [&](const SvcRow& r) { return r.key == svc_row_.key; });
        start = (uint32_t)(at - rows.begin());
    }
    if (verb != "play" || start >= rows.size()) {
        rows = {svc_row_};
        start = 0;
    }
    svc_row_play(svc_target_, rows, start, verb, sheet_.title, pg->id() + ":" + pg->feed().node(), now);
}

void App::svc_row_play(const std::string& id, const std::vector<SvcRow>& rows, uint32_t start, const std::string& verb,
                       const std::string& title, const std::string& origin, int64_t now)
{
    bool add = verb == "play next" || verb == "add to now playing", shuffle = verb == "shuffle";
    if (rows.empty() || (!add && !shuffle && verb != "play"))
        return;
    std::vector<uint32_t> q = svc_queue(id, rows);
    if (add) {
        add_tracks(q, verb == "play next", title, now, origin);
        return;
    }
    local_play([this, q, start, shuffle, origin](int64_t at) {
        if (!(shuffle ? player_->play_source(q, true, origin) : player_->play(q, start, false, origin)))
            log_info("funeos: nothing to play\n");
        poll_player(at);
    }, now);
}

bool App::radio_possible() const { return wifi_send_ && !storage_ && wifi_page_.model().saved_count > 0; }

void App::page_hold_tick(int64_t now)
{
    auto shown = [&](const std::string& id) {
        for (const StackEntry& e : stack_)
            if (SvcPage* s = svc_on(e.id))
                if (s->shown() && s->id() == id)
                    return true;
        return false;
    };
    for (auto it = page_ids_.begin(); it != page_ids_.end();) {
        if (shown(*it)) {
            ++it;
            continue;
        }
        if (svc_send_)
            svc_send_->pages_gone(*it);
        it = page_ids_.erase(it);
    }
    for (const StackEntry& e : stack_)
        if (SvcPage* s = svc_on(e.id))
            if (s->shown() && std::find(page_ids_.begin(), page_ids_.end(), s->id()) == page_ids_.end())
                page_ids_.push_back(s->id());
    if (!net_hold_)
        return;
    SvcPage* pg = nullptr;
    PageId on = PageId::Hub;
    for (auto it = stack_.rbegin(); it != stack_.rend() && !pg && it->id != PageId::Np; ++it) {
        pg = svc_on(it->id);
        on = it->id;
    }
    bool moved = pg && (on != page_gave_on_ || pg->pivot() != page_gave_pivot_);
    if (page_gave_ >= 0 && (last_input_ > page_gave_ || moved))
        page_gave_ = -1;
    bool hard = !prefs().streaming || off_ || storage_ || !radio_possible() || (pg && svc_gone(pg->id()));
    bool np = phase_ == Phase::NpEnter || phase_ == Phase::Np;
    bool fetch = pg && !svc_fetch_.id.empty() && svc_fetch_.id == pg->id() && !svc_fetch_.feed.local();
    bool want = pg && !hard && !np && (pg->wants_net() || fetch) && page_gave_ < 0;
    const SvcView* v = pg ? svc_view(pg->id()) : nullptr;
    bool online = v && v->online;
    if (want) {
        page_tail_ = -1;
        if (!page_held_ || online)
            page_up_at_ = now;
        if (!page_held_) {
            page_held_ = true;
            net_hold_(true);
        } else if (now >= page_up_at_ + kPageHoldGiveUpMs) {
            page_held_ = false;
            page_gave_ = now;
            page_gave_on_ = on;
            page_gave_pivot_ = pg->pivot();
            net_hold_(false);
        }
    } else if (page_held_ && !hard && page_tail_ < 0) {
        page_tail_ = now + kPageHoldTailMs;
    } else if (page_held_ && (hard || now >= page_tail_)) {
        page_held_ = false;
        page_tail_ = -1;
        net_hold_(false);
    }
    page_give_at_ = page_held_ && page_tail_ < 0 && !online ? page_up_at_ + kPageHoldGiveUpMs : -1;
}

bool App::svc_fetch_shown()
{
    for (PageId p : {PageId::Service, PageId::SvcArtist, PageId::SvcAlbum})
        if (in_stack(p) && svc_on(p)->id() == svc_fetch_.id)
            return true;
    return false;
}

void App::svc_fetch_tick(int64_t now)
{
    SvcFetch& f = svc_fetch_;
    if (f.id.empty())
        return;
    if (!svc_send_ || !prefs().streaming || !svc_view(f.id) || !svc_fetch_shown()) {
        f = SvcFetch();
        return;
    }
    for (uint32_t off : f.feed.wants(0, 0)) {
        uint32_t a = svc_send_->page_get(f.id, f.feed.node(), off, (uint16_t)kSvcWindow, f.feed.local());
        if (!a) {
            svc_fetch_fail(SvcPageErr::Refused, now);
            return;
        }
        f.feed.asked(off, a);
    }
}

bool App::svc_fetch_reply(const SvcPageReply& r, int64_t now)
{
    SvcFetch& f = svc_fetch_;
    if (f.id.empty() || r.id != f.id || !f.feed.waiting(r.ask))
        return false;
    if (!prefs().streaming || !svc_fetch_shown()) {
        f = SvcFetch();
        return true;
    }
    if (r.err != SvcPageErr::None || (r.rows.empty() && r.offset < std::min(r.total, SvcFeed::kAllMax))) {
        svc_fetch_fail(r.err == SvcPageErr::None ? SvcPageErr::Refused : r.err, now);
        return true;
    }
    f.feed.answer(r);
    uint32_t n = std::min(f.feed.total(), SvcFeed::kAllMax);
    for (uint32_t i = 0; i < n; i++)
        if (!f.feed.row(i))
            return true;
    std::vector<SvcRow> rows;
    for (uint32_t i = 0; i < n; i++)
        if (f.feed.row(i)->kind == SvcRowKind::Track)
            rows.push_back(*f.feed.row(i));
    SvcFetch done = std::move(f);
    f = SvcFetch();
    svc_row_play(done.id, rows, 0, done.verb, done.title, done.origin, now);
    return true;
}

void App::svc_fetch_fail(SvcPageErr e, int64_t now)
{
    std::string title = svc_fetch_.title;
    svc_fetch_ = SvcFetch();
    if (e == SvcPageErr::NoNetwork || e == SvcPageErr::NoCard)
        toast_.show(now, e == SvcPageErr::NoNetwork ? "no network" : kCardUnavailable, "");
    else
        toast_.show(now, kQueueUnchanged, title);
}

void App::svc_act(SvcPage& pg, DetailPage::Act a, int64_t now)
{
    switch (a) {
    case DetailPage::Act::None:
    case DetailPage::Act::Jump:
        return;
    case DetailPage::Act::Back:
        pop_page(now);
        return;
    case DetailPage::Act::Play:
    case DetailPage::Act::Add:
    case DetailPage::Act::Shuffle:
        svc_play(pg, a, now);
        return;
    case DetailPage::Act::Open: {
        const SvcView* v = svc_view(pg.id());
        if (pg.want() == SvcPage::Want::Search) {
            KbRequest r;
            r.target = KbTarget::SvcSearch;
            r.title = "search";
            r.initial = pg.query();
            r.min = 1;
            r.max = 64;
            open_keyboard(std::move(r), now);
        } else if (v && pg.want() == SvcPage::Want::Artist) {
            if (!press_take(PageId::SvcArtist, svc_key(pg.picked().node)))
                svc_artist_.open_detail(*v, pg.picked(), now);
            push_page(PageId::SvcArtist, now);
        } else if (v && pg.want() == SvcPage::Want::Album) {
            if (!press_take(PageId::SvcAlbum, svc_key(pg.picked().node)))
                svc_album_.open_detail(*v, pg.picked(), now);
            push_page(PageId::SvcAlbum, now);
        }
        return;
    }
    }
}

void App::svc_login_act(DetailPage::Act a, int64_t now)
{
    if (a == DetailPage::Act::Back) {
        pop_page(now);
        return;
    }
    const SvcView* v = svc_view(svc_login_.id());
    if (a != DetailPage::Act::Open || !v)
        return;
    svc_page_.open_hub(*v, now, radio_possible());
    replace_page(PageId::Service, now);
}

void App::open_svc_sheet(const std::string& id, int64_t now)
{
    const SvcView* v = svc_view(id);
    if (!v || !prefs().streaming || !page_settled() || over_ != Over::None)
        return;
    sheet_ = SheetTarget{};
    sheet_.svc = true;
    sheet_.title = v->name;
    svc_target_ = id;
    svc_sheet_menu(*v, now);
    begin_overlay(Over::Sheet, now);
}

bool App::svc_sheet_phone(const SvcView& v) const
{
    return !v.logging_out && v.signed_in != 1 && v.phone && link_ && link_->svc_phone();
}

void App::svc_sheet_menu(const SvcView& v, int64_t now)
{
    bool phone = svc_sheet_phone(v);
    sheet_verbs_ = svc_sheet_verbs(v, phone);
    svc_keys_ = svc_sheet_keys(v, phone);
    svc_values_ = svc_sheet_cells(v, phone);
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, false, -1, true);
    menu_.cells(svc_values_, std::vector<bool>(sheet_verbs_.size(), false), -1);
}

void App::svc_sheet_pick(int i, int64_t now)
{
    if (!prefs().streaming) {
        close_overlay(now);
        return;
    }
    const SvcView* v = svc_view(svc_target_);
    if (!v || i < 0 || i >= (int)sheet_verbs_.size())
        return;
    if (sheet_.svc_value) {
        if (svc_send_)
            svc_send_->set_pref(v->id, svc_key_, sheet_verbs_[(size_t)i]);
        close_overlay(now);
        return;
    }
    const std::string verb = sheet_verbs_[(size_t)i];
    const std::string key = i < (int)svc_keys_.size() ? svc_keys_[(size_t)i] : "";
    if (key.empty() && verb == "sign out") {
        SvcLogout r = svc_send_ ? svc_send_->logout(v->id) : SvcLogout::Off;
        close_overlay(now);
        svc_logout_toast(r, r == SvcLogout::Stopped ? "stopped" : r == SvcLogout::Refused ? "broken" : "clearing", now);
        return;
    }
    if (key.empty() && (verb == "sign in" || verb == "sign in on phone" || verb == "clear data" ||
                        verb == "remove all")) {
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
        if (verb == "clear data") {
            stream_target_ = v->id;
            svc_name_ask(DialogKind::SvcClear, "clear data?", v->name, "clear data", "keep data", now);
        } else if (verb == "remove all") {
            svc_name_ask(DialogKind::SvcRemove, "remove downloads?", v->name, "remove all", "keep all", now);
        } else {
            svc_login_.open(*v, now, verb == "sign in on phone" && svc_sheet_phone(*v));
            push_page(PageId::SvcLogin, now);
        }
        return;
    }
    const SvcSettingView* st = key.empty() ? nullptr : svc_setting(*v, key);
    if (!st) {
        close_overlay(now);
        return;
    }
    svc_key_ = st->key;
    sheet_.svc = false;
    sheet_.svc_value = true;
    sheet_.title = lower(st->label);
    sheet_verbs_ = st->choices;
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now);
    menu_.value(st->value, st->value, false, now);
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
}

void App::svc_name_ask(DialogKind kind, const char* title, const std::string& name, const char* yes, const char* no,
                       int64_t now)
{
    std::vector<std::string> lines, wraps;
    bool kept = keep_dialog(
        2, wraps, {},
        [&] {
            TextStyle ms = sz().dialogItem.style();
            ms.tcase = Case::Mixed;
            lines = stream_split_clip(name, to64(canvas_w() - tok::edge) - to64(tok::edge),
                                      [&](const std::string& x) { return fonts_.width64(ms, x.c_str()); });
            wraps.assign(lines.empty() ? 0 : 1, lines.size() > 1 ? lines[1] : "");
        },
        nullptr);
    if (lines.empty()) {
        open_dialog(kind, title, {yes, no}, 1, now);
        return;
    }
    open_dialog(kind, title, {lines[0], yes, no}, 2, now, 1, wraps, {}, kept);
}

void App::keys_answer(bool yes)
{
    if (!keys_on_.id.empty()) {
        if (stream_send_)
            stream_send_->keys_confirm(keys_on_.id, yes);
        keys_done_ = keys_on_.id;
    }
    keys_on_ = StreamKeys();
    keys_at_ = -1;
}

void App::keys_tick(int64_t now)
{
    if (keys_at_ >= 0) {
        if (!keys_open() || over_closing_) {
            keys_answer(false);
        } else if (stream_m_.keys != keys_on_) {
            keys_on_ = StreamKeys();
            keys_at_ = -1;
            close_overlay(now);
        } else if (now - keys_at_ >= kSvcAskMs) {
            keys_answer(false);
            close_overlay(now);
        }
        return;
    }
    const StreamKeys& k = stream_m_.keys;
    if (k.id.empty() || k.id == keys_done_ || !started_ || off_ || storage_ || over_ != Over::None || !page_settled() ||
        !stream_send_)
        return;
    std::vector<std::string> name, wraps, subs;
    bool kept = keep_dialog(
        2, wraps, subs,
        [&] {
            TextStyle ms = sz().dialogItem.style(), cs = sz().listCount.style();
            ms.tcase = Case::Mixed;
            int max64 = to64(canvas_w() - tok::edge) - to64(tok::edge);
            name = stream_split(k.name, max64, [&](const std::string& x) { return fonts_.width64(ms, x.c_str()); });
            std::string sub;
            for (const std::string& f : k.fields)
                sub += (sub.empty() ? "" : ", ") + f;
            if (fonts_.width64(cs, sub.c_str()) > max64)
                sub = std::to_string(k.fields.size()) + " keys";
            wraps.assign(name.empty() ? 0 : 1, name.size() > 1 ? name[1] : "");
            subs.assign(name.empty() ? 0 : 1, sub);
        },
        nullptr);
    for (auto s = keys_sessions_.begin(); s != keys_sessions_.end();) {
        if (now - s->second >= kSvcAskMs || (link_ && !link_->linked(s->first)))
            s = keys_sessions_.erase(s);
        else
            ++s;
    }
    auto it = keys_sessions_.find(k.session);
    if (name.empty() || (it != keys_sessions_.end() && now - it->second < kSvcAskMs)) {
        stream_send_->keys_confirm(k.id, false);
        keys_done_ = k.id;
        return;
    }
    keys_sessions_[k.session] = now;
    keys_on_ = k;
    keys_at_ = now;
    keys_drop_ = false;
    keys_touch_ = touch_live_;
    stream_send_->keys_shown(k.id);
    open_dialog(DialogKind::SvcKeys, "replace keys?", {name[0], "replace keys", "keep current"}, 2, now, 1, wraps, subs,
                kept);
}

bool App::keys_guard(const Event& e, int64_t now)
{
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (e.kind == Ev::TouchDown)
        touch_live_ = true;
    else if (e.kind == Ev::TouchUp)
        touch_live_ = false;
    if (keys_drop_ && touch) {
        if (e.kind == Ev::TouchUp)
            keys_drop_ = false;
        return true;
    }
    if (e.kind == Ev::TouchUp && keys_touch_) {
        keys_touch_ = false;
        return false;
    }
    if (!(touch || e.kind == Ev::SelectDown || e.kind == Ev::SelectUp) || !keys_held(now))
        return false;
    if (e.kind == Ev::TouchDown)
        keys_drop_ = true;
    return true;
}

bool App::keys_held(int64_t now) const { return keys_at_ >= 0 && keys_open() && now - keys_at_ < kSvcGuardMs; }

void App::stream_tick(int64_t now)
{
    keys_tick(now);
    bool on = !stream_m_.rows.empty() && prefs().streaming;
    if (on == stream_)
        return;
    if (!on && in_stack(PageId::Stream)) {
        bool mine =
            (over_ == Over::Sheet && sheet_.stream) || (over_ == Over::Dialog && dialog_ == DialogKind::SvcClear);
        if (mine && !over_closing_)
            close_overlay(now);
        if (phase_ != Phase::Page || top() != PageId::Stream || over_ != Over::None)
            return;
        pop_page(now);
    }
    if (started_ && (phase_ == Phase::HomeEnter || phase_ == Phase::HomeExit))
        return;
    stream_ = on;
    Scope scope(Fit::Std, "home");
    if (on) {
        Item it{"streaming", stream_sub_.c_str()};
        it.name_w64 = fonts_.width64(role::homeItem.style(), it.name);
        it.sub_w64 = fonts_.width64(role::homeSubtitle.style(), it.sub);
        it.enter.set(kOne);
        it.alpha.set(tok::type_homeItem_alphaDim);
        items_.insert(items_.begin() + 1, it);
        if (focus_ >= 1)
            focus_++;
    } else {
        if (focus_ >= 1)
            focus_--;
        items_.erase(items_.begin() + 1);
        items_[focus_].alpha.set(tok::type_homeItem_alpha);
    }
    home_items_.reset();
    home_press_.drop();
    touch_item_ = -1;
    home_drag_ = false;
    home_limit();
    home_scroll_.set(home_scroll_.pos());
    home_into(now);
    drawn_.clear();
    full_ = true;
    menu_stale_ = true;
}

void App::select(int64_t now)
{
    if (phase_ != Phase::Home && phase_ != Phase::HomeEnter)
        return;
    PageId id = PageId::Hub;
    if (!item_page(focus_, id)) {
        log_info("funeos: %s has no page yet\n", items_[focus_].name);
        return;
    }
    if (!press_take(id, focus_))
        item_open(id, now);
    leave_home(id, now, true);
}

void App::item_open(PageId id, int64_t now)
{
    if (id == PageId::Settings) {
        settings_.open(prefs(), settings_info(), now);
    } else if (id == PageId::Playlists) {
        playlists_.open(hub_.library(), shown_lists_, player_, now);
    } else if (id == PageId::History) {
        history_.open(hub_.library(), marks_, newest_, now, recent());
    } else if (id == PageId::Bt) {
        bt_page_.open(bt_.role == BtRole::Headphones ? BtPage::Headphones : BtPage::Phone, now);
        bt_page_.set_codec(codec_value());
        bt_page_.set_audio(prefs().bt_audio);
    } else if (id == PageId::Stream) {
        stream_page_.open(now);
    } else if (id == PageId::Apps) {
        apps_page_.open(now);
    }
    if (id == PageId::Hub && hub_.lists_stale(player_))
        hub_.sync_lists(player_);
    if (id == PageId::Hub)
        hub_.open_first(now);
}

void App::leave_home(PageId id, int64_t now, bool word)
{
    turns_++;
    pending_page_ = id;
    phase_ = Phase::HomeExit;
    const char* hw = header_word(id);
    bool t2 = word && hw && strcmp(hw, items_[focus_].name) == 0;
    mv_ = MoveCtx{};
    mv_.from_home = true;
    mv_.to = id;
    mv_.item = t2 ? focus_ : -1;
    move_start(t2 ? MoveKind::T2 : MoveKind::T2n, now);
}

void App::back(int64_t now)
{
    if (phase_ == Phase::Np)
        np_back(now);
    else if (phase_ == Phase::Page && over_ == Over::None && !(hub_page(top()) && hub_at(top()).up(now)) &&
             !(top() == PageId::Service && svc_page_.up(now)))
        pop_page(now);
}

const char* App::page_name() const
{
    if (stack_.empty())
        return "home";
    switch (top()) {
    case PageId::Hub:
        return "hub";
    case PageId::Artist:
        return "artist";
    case PageId::Album:
        return "album";
    case PageId::AlbumCol:
        return "albcol";
    case PageId::Np:
        return "nowplaying";
    case PageId::Queue:
        return "queue";
    case PageId::Settings:
        return "settings";
    case PageId::Playlists:
        return "playlists";
    case PageId::History:
        return "history";
    case PageId::Eq:
        return "eq";
    case PageId::Bt:
        return "bluetooth";
    case PageId::List:
        return "playlist";
    case PageId::CompanionPair:
        return "pairphone";
    case PageId::Wifi:
        return "wifi";
    case PageId::Search:
        return "search";
    case PageId::UsbDac:
        return "usbdac";
    case PageId::Stream:
        return "stream";
    case PageId::Apps:
        return "apps";
    case PageId::Rescan:
        return "rescan";
    case PageId::Service:
        return "service";
    case PageId::SvcArtist:
        return "svcartist";
    case PageId::SvcAlbum:
        return "svcalbum";
    case PageId::SvcLogin:
        return "svclogin";
    }
    return "?";
}

void App::render_page(PageId id, Canvas& c, int64_t now, bool bare, bool hide_focus, bool covered)
{
    Scope scope(page_fit(id), "render_page");
    pivot_book(id, now);
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        hub_at(id).render(c, now, bare, hide_focus, covered);
        break;
    case PageId::Artist:
        artist_.render(c, now, bare, hide_focus, covered);
        break;
    case PageId::Album:
        album_.render(c, now, bare, hide_focus, covered);
        break;
    case PageId::AlbumCol:
        albcol_.render(c, now, bare, hide_focus);
        break;
    case PageId::Np:
        np_.render(c, now, hide_focus);
        break;
    case PageId::Queue:
        queue_.render(c, now, bare, hide_focus, covered);
        break;
    case PageId::Settings:
        settings_.render(c, now, bare, hide_focus);
        break;
    case PageId::Playlists:
        playlists_.render(c, now, bare, hide_focus, covered);
        break;
    case PageId::History:
        history_.render(c, now, bare, hide_focus, covered);
        break;
    case PageId::Eq:
        eq_.render(c, now, bare, hide_focus);
        break;
    case PageId::Bt:
        bt_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::UsbDac:
        usb_dac_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::List:
        list_page_.render(c, now, bare, hide_focus, covered);
        break;
    case PageId::CompanionPair:
        pair_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::Wifi:
        wifi_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::Stream:
        stream_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::Apps:
        apps_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::Rescan:
        render_rescan(c, now, bare);
        break;
    case PageId::Service:
        svc_page_.render(c, now, bare, hide_focus);
        break;
    case PageId::SvcArtist:
        svc_artist_.render(c, now, bare, hide_focus);
        break;
    case PageId::SvcAlbum:
        svc_album_.render(c, now, bare, hide_focus);
        break;
    case PageId::SvcLogin:
        svc_login_.render(c, now, bare, hide_focus);
        break;
    }
}

Rect App::update_page(PageId id, Canvas& c, int64_t now)
{
    Scope scope(page_fit(id), "update_page");
    pivot_book(id, now);
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        hub_at(id).step(now);
        return hub_at(id).update(c, now);
    case PageId::Artist:
        artist_.step(now);
        return artist_.update(c, now);
    case PageId::Album:
        album_.step(now);
        return album_.update(c, now);
    case PageId::AlbumCol:
        albcol_.step(now);
        return albcol_.update(c, now);
    case PageId::Np:
        return np_.update(c, now);
    case PageId::Queue:
        queue_.step(now);
        return queue_.update(c, now);
    case PageId::Settings:
        settings_.step(now);
        return settings_.update(c, now);
    case PageId::Playlists:
        playlists_.step(now);
        return playlists_.update(c, now);
    case PageId::History:
        history_.step(now);
        return history_.update(c, now);
    case PageId::Eq:
        eq_.step(now);
        return eq_.update(c, now);
    case PageId::Bt:
        bt_page_.step(now);
        return bt_page_.update(c, now);
    case PageId::UsbDac:
        usb_dac_page_.step(now);
        return usb_dac_page_.update(c, now);
    case PageId::List:
        list_page_.step(now);
        return list_page_.update(c, now);
    case PageId::CompanionPair:
        return pair_page_.update(c, now);
    case PageId::Wifi:
        wifi_page_.step(now);
        return wifi_page_.update(c, now);
    case PageId::Stream:
        stream_page_.step(now);
        return stream_page_.update(c, now);
    case PageId::Apps:
        apps_page_.step(now);
        return apps_page_.update(c, now);
    case PageId::Rescan:
        return update_rescan(c, now);
    case PageId::Service:
        svc_page_.step(now);
        return svc_page_.update(c, now);
    case PageId::SvcArtist:
        svc_artist_.step(now);
        return svc_artist_.update(c, now);
    case PageId::SvcAlbum:
        svc_album_.step(now);
        return svc_album_.update(c, now);
    case PageId::SvcLogin:
        return svc_login_.update(c, now);
    }
    return {};
}

void App::release_thumbs(int64_t now)
{
    if (ThumbFade* f = top_fade())
        f->release(now);
    menu_.thumb_fade().release(now);
    jump_.thumb_fade().release(now);
}

void App::show_page_thumb(int64_t now)
{
    if (ThumbFade* f = top_fade())
        f->show(now);
}

const ThumbFade* App::page_fade(PageId id) const
{
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        return &hub_at(id).thumb_fade();
    case PageId::Artist:
        return &artist_.thumb_fade();
    case PageId::Album:
        return &album_.thumb_fade();
    case PageId::AlbumCol:
        return &albcol_.thumb_fade();
    case PageId::Np:
        return &np_.thumb_fade();
    case PageId::Queue:
        return &queue_.thumb_fade();
    case PageId::Settings:
        return &settings_.thumb_fade();
    case PageId::Playlists:
        return &playlists_.thumb_fade();
    case PageId::History:
        return &history_.thumb_fade();
    case PageId::Eq:
        return &eq_.thumb_fade();
    case PageId::Bt:
        return &bt_page_.thumb_fade();
    case PageId::UsbDac:
        return &usb_dac_page_.thumb_fade();
    case PageId::List:
        return &list_page_.thumb_fade();
    case PageId::Wifi:
        return &wifi_page_.thumb_fade();
    case PageId::Stream:
        return &stream_page_.thumb_fade();
    case PageId::Apps:
        return &apps_page_.thumb_fade();
    case PageId::Service:
        return &svc_page_.thumb_fade();
    case PageId::SvcArtist:
        return &svc_artist_.thumb_fade();
    case PageId::SvcAlbum:
        return &svc_album_.thumb_fade();
    case PageId::SvcLogin:
        return &svc_login_.thumb_fade();
    case PageId::CompanionPair:
    case PageId::Rescan:
        return nullptr;
    }
    return nullptr;
}

bool App::page_animating(PageId id, int64_t now, bool pan) const
{
    if (const ThumbFade* f = page_fade(id); f && f->fading(now))
        return true;
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        return hub_at(id).animating(now);
    case PageId::Artist:
        return artist_.animating(now);
    case PageId::Album:
        return album_.animating(now);
    case PageId::AlbumCol:
        return albcol_.animating(now);
    case PageId::Np:
        return np_.animating(now);
    case PageId::Queue:
        return queue_.animating(now);
    case PageId::Settings:
        return settings_.stale(now);
    case PageId::Playlists:
        return playlists_.animating(now);
    case PageId::History:
        return history_.animating(now);
    case PageId::Eq:
        return eq_.animating(now);
    case PageId::Bt:
        return bt_page_.stale(now);
    case PageId::UsbDac:
        return usb_dac_page_.stale(now);
    case PageId::List:
        return list_page_.animating(now);
    case PageId::CompanionPair:
        return pair_page_.animating(now);
    case PageId::Wifi:
        return wifi_page_.animating(now);
    case PageId::Stream:
        return stream_page_.animating(now);
    case PageId::Apps:
        return apps_page_.animating(now);
    case PageId::Rescan:
        return rescan_due(now, pan);
    case PageId::Service:
        return svc_page_.animating(now);
    case PageId::SvcArtist:
        return svc_artist_.animating(now);
    case PageId::SvcAlbum:
        return svc_album_.animating(now);
    case PageId::SvcLogin:
        return svc_login_.animating(now);
    }
    return false;
}

bool App::page_idle(PageId id, int64_t now) const
{
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        return hub_at(id).idle(now);
    case PageId::Artist:
        return artist_.idle(now);
    case PageId::Album:
        return album_.idle(now);
    case PageId::AlbumCol:
        return albcol_.idle(now);
    case PageId::Np:
        return true;
    case PageId::Queue:
        return queue_.idle(now);
    case PageId::Settings:
        return settings_.idle(now);
    case PageId::Playlists:
        return playlists_.idle(now);
    case PageId::History:
        return history_.idle(now);
    case PageId::Eq:
        return eq_.idle(now);
    case PageId::Bt:
        return bt_page_.idle(now);
    case PageId::UsbDac:
        return usb_dac_page_.idle(now);
    case PageId::List:
        return list_page_.idle(now);
    case PageId::CompanionPair:
        return pair_page_.idle(now);
    case PageId::Wifi:
        return wifi_page_.idle(now);
    case PageId::Stream:
        return stream_page_.idle(now);
    case PageId::Apps:
        return apps_page_.idle(now);
    case PageId::Rescan:
        return !rescan_touch_;
    case PageId::Service:
        return svc_page_.idle(now);
    case PageId::SvcArtist:
        return svc_artist_.idle(now);
    case PageId::SvcAlbum:
        return svc_album_.idle(now);
    case PageId::SvcLogin:
        return svc_login_.idle(now);
    }
    return true;
}

bool App::page_still(PageId id, int64_t now) const { return page_held(id, now, nullptr); }

bool App::page_held(PageId id, int64_t now, HeldRows* out) const
{
    if (!presses_rest(now))
        return false;
    auto check = [&] {
        switch (id) {
        case PageId::Hub:
        case PageId::Search:
            return hub_at(id).still(now);
        case PageId::Artist:
            return artist_.still(now);
        case PageId::Album:
            return album_.still(now);
        case PageId::AlbumCol:
            return albcol_.still(now);
        case PageId::Queue:
            return queue_.held(now, out);
        case PageId::Settings:
            return settings_.still(now);
        case PageId::Playlists:
            return playlists_.held(now, out);
        case PageId::History:
            return history_.held(now, out);
        case PageId::Eq:
            return eq_.held(now, out);
        case PageId::Bt:
            return bt_page_.held(now, out);
        case PageId::UsbDac:
            return usb_dac_page_.held(now, out);
        case PageId::List:
            return list_page_.held(now, out);
        case PageId::Wifi:
            return wifi_page_.held(now, out);
        case PageId::Stream:
            return stream_page_.still(now);
        case PageId::Apps:
            return apps_page_.still(now);
        default:
            return page_idle(id, now);
        }
    };
    if (!out)
        return check();
    Scope scope(page_fit(id), "held");
    return check();
}

void App::push_page(PageId id, int64_t now)
{
    int row = push_row_;
    push_row_ = -1;
    if ((phase_ != Phase::Page && phase_ != Phase::Np) || over_ != Over::None)
        return;
    turns_++;
    kbd_.close();
    cancel_touch();
    hide_toast();
    strip_.drop();
    PageId from = top();
    MoveCtx req;
    req.from = from;
    req.to = id;
    MoveKind k = push_kind(from, id, req, now);
    land_pages();
    hold_presses(now);
    if (phase_ == Phase::Np && var_at_ >= 0)
        land_np_fade();
    pending_page_ = id;
    turn_from_ = from;
    popping_ = false;
    push_row_ = row;
    pending_entry_ = stack_entry_for(id, from);
    albcol_entry(pending_entry_, req);
    push_row_ = -1;
    phase_ = Phase::PageExit;
    mv_ = std::move(req);
    move_start(k, now);
}

MoveKind App::push_kind(PageId from, PageId to, MoveCtx& req, int64_t now)
{
    if (MoveKind k = albcol_push_kind(from, to, req, now); k != MoveKind::None)
        return k;
    if (to != PageId::Album || !hub_page(from) || hub_at(from).pivot() != hub_at(from).album_pivot())
        return MoveKind::T3;
    uint32_t album = kNone;
    fx press = kOne;
    Scope scope(page_fit(from), "move");
    if (!hub_at(from).grid_tile(req.tile_rect, album, press, now))
        return MoveKind::T3;
    int side = req.tile_rect.x1 - req.tile_rect.x0;
    int cx = req.tile_rect.x0 + side / 2, cy = (req.tile_rect.y0 + req.tile_rect.y1) / 2;
    side = fx_round(fx_mul(fx_int(side), press));
    req.tile_rect = Rect{cx - side / 2, cy - side / 2, cx - side / 2 + side, cy - side / 2 + side};
    move_tile_art(req);
    return MoveKind::T3m;
}

MoveKind App::pop_kind(PageId from, PageId to, const StackEntry& e)
{
    if (MoveKind k = albcol_pop_kind(from, to, e); k != MoveKind::None)
        return k;
    const Chrome* ch = page_chrome(to);
    if (album_header(from) && e.from && e.src == to && ch && e.pivot == ch->active() && e.word == "albums")
        return MoveKind::T4m;
    return MoveKind::T4;
}

void App::pop_page(int64_t now, bool morph)
{
    if (stack_.empty())
        return;
    turns_++;
    kbd_.close();
    if (over_ == Over::Keyboard) {
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
    }
    adjust_close(false, now);
    close_value_sheet(false, true, now);
    pd_value_ = SettingsPage::Key::None;
    if (EqPane* q = sheet_.choice ? band_pane() : nullptr)
        q->keep_pick();
    close_row_sheet(true, now);
    row_return_ = {};
    page_leave(top(), now);
    eq_.confirm();
    bt_page_.eq_pane().confirm();
    usb_dac_page_.eq_pane().confirm();
    cancel_touch();
    hide_toast();
    land_pages();
    hold_presses(now);
    popping_ = true;
    device_pop_ = input_depth_ == 0;
    phase_ = Phase::PageExit;
    mv_ = MoveCtx{};
    mv_.from = top();
    MoveKind k = MoveKind::T4;
    if (stack_.size() == 1) {
        mv_.to_home = true;
        int item = morph ? home_word(header_word(top())) : -1;
        if (item >= 0)
            home_show(item);
        mv_.item = item;
        mv_.turn = morph && item < 0 && !retargeting_;
        k = item >= 0 ? MoveKind::T4h : MoveKind::T4n;
    } else {
        PageId under = stack_[stack_.size() - 2].id;
        mv_.to = under;
        k = pop_kind(top(), under, stack_.back());
    }
    move_start(k, now);
    if (k == MoveKind::T4 && mv_.to == PageId::Np)
        move_.np_pop(ms(tok::motion_npContentDelay));
}

void App::page_leave(PageId id, int64_t now)
{
    if (id == PageId::Settings)
        settings_.confirm(now);
    if (id == PageId::CompanionPair) {
        pair_page_.close();
        pair_due_ = false;
        pair_np_ = -1;
    }
    if (id == PageId::SvcLogin)
        svc_login_.leave();
}

void App::leave_tiles(PageId id)
{
    if (id == PageId::Hub || id == PageId::Search)
        hub_at(id).leave_tiles();
    else if (id == PageId::Artist)
        artist_.leave_tiles();
    else if (id == PageId::AlbumCol)
        albcol_.leave_tiles();
}

void App::leave_pages(size_t from, size_t to, int64_t now)
{
    for (size_t i = from; i < to; i++) {
        page_leave(stack_[i].id, now);
        leave_tiles(stack_[i].id);
        if (stack_[i].id == PageId::Eq)
            eq_.confirm();
        if (stack_[i].id == PageId::Bt)
            bt_page_.eq_pane().confirm();
        if (stack_[i].id == PageId::UsbDac)
            usb_dac_page_.eq_pane().confirm();
    }
}

void App::home_under(int64_t now)
{
    for (Item& it : items_)
        it.enter.set(kOne);
    peek_enter_.set(kOne);
    qp_front_ = pan_moving_ = pan_drag_ = pan_finishing_ = false;
    pan_until_ = std::min(pan_until_, now);
    pan_.set(0);
    pan_press_end();
    drawn_.clear();
    menu_stale_ = peek_stale_ = true;
}

void App::land_pages()
{
    pdrag_ = false;
    hub_.land();
    search_hub_.land();
    artist_.land();
    history_.land();
    eq_.land();
    bt_page_.land();
    usb_dac_page_.land();
    pair_page_.land();
    wifi_page_.land();
    svc_page_.land();
    svc_artist_.land();
    settings_.land();
}

void App::settle_phase()
{
    phase_ = stack_.empty() ? Phase::Home : top() == PageId::Np ? Phase::Np : Phase::Page;
    if (phase_ == Phase::Np)
        np_.touched(now_);
    motion_end(now_);
    full_redraw();
}

void App::stack_root(PageId id) { stack_.assign(1, StackEntry{id}); }

StackEntry App::stack_entry_for(PageId id, PageId src)
{
    StackEntry e{id};
    if (!stack_.empty() && top() == src) {
        e.from = true;
        e.src = src;
        const Chrome* c = pivot_page(src) ? page_chrome(src) : nullptr;
        if (c && c->active() >= 0 && c->active() < c->pivots()) {
            e.pivot = c->active();
            e.word = c->name(e.pivot);
        }
        TextStyle st;
        fx x = 0, y = 0, look = kOne;
        if (push_row_ >= 0 && row_word(src, push_row_, e.row_word, st, x, y, look))
            e.row = push_row_;
        else
            e.row_word.clear();
    }
    return e;
}

void App::stack_push(PageId id, PageId src) { stack_.push_back(stack_entry_for(id, src)); }

void App::stack_pop() { stack_.pop_back(); }

void App::stack_erase(size_t from, size_t to)
{
    if (from < to && to < stack_.size())
        stack_[to] = StackEntry{stack_[to].id};
    stack_.erase(stack_.begin() + from, stack_.begin() + to);
}

void App::stack_remove(PageId id)
{
    for (size_t i = 1; i < stack_.size(); i++)
        if (stack_[i - 1].id == id)
            stack_[i] = StackEntry{stack_[i].id};
    stack_.erase(std::remove_if(stack_.begin(), stack_.end(), [id](const StackEntry& s) { return s.id == id; }),
                 stack_.end());
}

void App::exit_stack()
{
    if (phase_ == Phase::HomeExit) {
        retry_ = false;
        stack_root(pending_page_);
    } else if (popping_) {
        stack_pop();
        device_pop_ = false;
    } else if (replacing_) {
        stack_pop();
        stack_.push_back(StackEntry{pending_page_});
    } else if (!stack_.empty() && pending_entry_.id == pending_page_ && pending_entry_.from &&
               top() == pending_entry_.src) {
        stack_.push_back(pending_entry_);
    } else {
        stack_.push_back(StackEntry{pending_page_});
    }
    replacing_ = false;
}

void App::turn_land(int64_t now)
{
    now_ = now;
    if (move_.live() && (phase_ == Phase::HomeExit || phase_ == Phase::PageExit))
        move_swap(now);
    else if (phase_ == Phase::HomeExit || phase_ == Phase::PageExit)
        exit_stack();
    move_stop();
    if (np_moving())
        np_end();
    if (stack_.empty()) {
        for (Item& it : items_)
            it.enter.set(kOne);
        peek_enter_.set(kOne);
    }
    settle_phase();
    if (nav_on())
        nav_settle(now);
    land_glyphs_ = true;
}

void App::np_end()
{
    std::vector<uint8_t>().swap(np_alpha_);
    np_.hold_lines(false, now_);
    np_ring_ = Layer(0, 0);
    np_ticks_ = Layer(0, 0);
    np_status_ = Layer(0, 0);
    if (phase_ == Phase::NpEnter) {
        np_.land_backdrop(now_);
        if (player_ && !player_->empty() && !off_ && !art_ask_ns_)
            ask_art();
        if (std::exchange(np_owed_, false))
            np_changed(now_);
        if (pair_np_ >= 0) {
            stack_erase(std::min(stack_.size(), (size_t)pair_np_), stack_.size());
            if (stack_.empty())
                home_under(now_);
            if (!in_stack(PageId::Hub))
                hub_.folder_root(now_);
            pair_np_ = -1;
        }
        if (np_keep_ >= 0 && (size_t)np_keep_ < stack_.size() && stack_[(size_t)np_keep_].id == PageId::Np) {
            stack_erase((size_t)np_keep_ + 1, stack_.size());
#ifdef FD_BOARD_A105
            np_under_ = Layer(0, 0);
#endif
        } else {
            stack_push(PageId::Np, turn_from_);
        }
        np_keep_ = -1;
    }
}

void App::turn_reverse(int64_t now)
{
    page_leave(pending_page_, now);
    replacing_ = false;
    reset_presses();
    nav_leave_ = nav_next_set();
    move_.reverse(now);
    move_leave();
    phase_ = mv_.from_home ? Phase::HomeEnter : Phase::PageEnter;
    phase_start_ = now;
    phase_end_ = move_.end_at();
    note_shown(now);
    motion_begin(now);
    full_ = page_full_ = true;
}

void App::hub_ring(int64_t now)
{
    Kind k;
    uint32_t idx;
    if (hub_at(top()).target(k, idx) && k == Kind::Artist)
        hub_play(now);
    else
        hub_select(now);
}

void App::hub_select(int64_t now)
{
    Kind k;
    uint32_t idx;
    Hub& hub = hub_at(top());
    std::shared_ptr<const Snapshot> lib = hub.library();
    if (!lib || hub.enter(now))
        return;
    if (!hub.target(k, idx)) {
        if (hub.on_now_playing())
            open_now_playing(now);
        else
            hub_play(now);
        return;
    }
    if (k == Kind::Song) {
        hub_play(now);
    } else if (k == Kind::Artist) {
        if (!press_take(PageId::Artist, (int)idx))
            artist_.open(lib, idx, now);
        push_row_ = hub.pane().focus_row();
        push_page(PageId::Artist, now);
    } else {
        if (!press_take(PageId::Album, (int)idx))
            album_.open(lib, idx, player_, now);
        push_row_ = hub.pane().focus_row();
        push_page(PageId::Album, now);
    }
}

void App::set_favorites(Favorites* f)
{
    favs_ = f;
    np_.set_favorites(f);
    playlists_.set_favorites(f);
    hub_.set_favorites(f, now_);
    if (f && hub_.library())
        f->set_library(hub_.library());
}

void App::want_lyrics()
{
    uint32_t t = player_ ? player_->track() : kNone;
    if (t == lyrics_.track)
        return;
    if (marks_)
        marks_->flush();
    lyr_save_at_ = -1;
    lyrics_ = Lyrics();
    lyrics_.track = t;
    lyr_dir_ = Dir::Ltr;
    lyr_hidden_ = false;
    np_.set_lyric_dir(lyr_dir_, lyr_hidden_);
    np_.lyrics_changed();
    if (t == kNone)
        return;
    if (remote_track(t)) {
        TrackView v = player_->info(t);
        if (!v.valid || v.kind != RemoteKind::Service || !lyrics_src_ || !lyrics_src_->running())
            return;
        lyrics_.path = v.path;
        lyrics_.pending = true;
        lyrics_src_->fetch_lyrics(v);
        return;
    }
    lyrics_.path = lrc_path(player_->path());
    if (lyrics_src_ && lyrics_src_->running()) {
        lyrics_.pending = true;
        lyrics_src_->fetch_lyrics(lyrics_.path, player_->library(), t);
        return;
    }
    std::vector<uint8_t> raw;
    std::shared_ptr<const Snapshot> lib = player_->library();
    lyrics_.span = lib && t < lib->tracks() && lib->track(t).sub;
    lyrics_.unread = storage_ || (sys_ && !sys_->mounted());
    if (!lyrics_.unread && read_file(lyrics_.path, raw, kLrcCap))
        lyrics_.src = lrc_parse(raw.data(), raw.size(), &lyrics_.plain);
    lyrics_text();
    lyrics_loaded();
    np_.lyrics_changed();
}

void App::lyrics_text()
{
    uint32_t first = 0;
    lyr_dir_ = lyric_dir(lyrics_, &first);
    lyr_hidden_ = first && !fonts_.covers(first);
    lyr_texts_++;
    np_.set_lyric_dir(lyr_dir_, lyr_hidden_);
}

void App::card_back()
{
    tiles_.reload();
    if (cover_asked_ && bd_src_)
        bd_src_->cover(CoverAsk{});
    cover_img_.reset();
    cover_tile_ = nullptr;
    cover_img_id_ = cover_img_key_ = cover_key_ = cover_asked_ = cover_fail_ = cover_held_ = 0;
    if (ground_asked_ && bd_src_)
        bd_src_->ground(GroundAsk{});
    ground_for_ = ground_asked_ = ground_fail_ = ground_held_ = 0;
    drop_art_ask();
    lyrics_.track = kNone;
    bd_want_ = 0;
    bd_crc_ = 0;
    bd_dirty_ = true;
    art_ready();
    want_lyrics();
}

std::string App::card_status() const
{
    if (!sys_ || sys_->mounted() || sys_->exported() || sys_->formatting() || sys_->card_changing())
        return "";
    return sys_->card_out() ? "no card" : "card error";
}

void App::card_gone(int64_t now)
{
    albcol_drop();
    auto music = [](PageId p) {
        return p == PageId::Artist || p == PageId::Album || p == PageId::AlbumCol || p == PageId::List ||
               p == PageId::Search;
    };
    if (stack_.empty() || !music(top())) {
        gone_pop_ = false;
        return;
    }
    if (phase_ != Phase::Page || over_ != Over::None || !page_settled())
        return;
    gone_pop_ = false;
    size_t i = stack_.size() - 1;
    while (i > 0 && music(stack_[i - 1].id))
        i--;
    if (i > 0) {
        pd_page(stack_[i - 1].id, now);
        return;
    }
    stack_erase(0, stack_.size() - 1);
    pop_page(now, false);
}

void App::lyrics_loaded()
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    bool in = lib && lyrics_.track < lib->tracks();
    lyrics_.offset_ms = in ? lyric_live(lib->track(lyrics_.track).id) : 0;
    lyrics_.lines = lyrics_shift(lyrics_.src, lyrics_.offset_ms);
    if (lyrics_.span && in) {
        const LibTrack& tr = lib->track(lyrics_.track);
        lyrics_.lines = lyrics_span(lyrics_.lines, tr.begin_ms, tr.end_ms);
        lyrics_.timed = lyrics_.offset_ms ? !lyrics_span(lyrics_shift(lyrics_.src, 0), tr.begin_ms, tr.end_ms).empty()
                                          : !lyrics_.lines.empty();
    } else {
        lyrics_.timed = !lyrics_.lines.empty();
    }
    lyrics_.crc = lyrics_crc(lyrics_.lines, lyrics_.plain);
    if (lyr_hand_track_ == lyrics_.track && !lyrics_any())
        lyr_hand_track_ = kNone;
}

int32_t App::lyric_offset(uint64_t id) const { return marks_ ? marks_->lyric_offset(id) : 0; }

int32_t App::lyric_live(uint64_t id) const
{
    return sheet_.lyrics && lyr_field_.editing() && lyr_field_.id() == id ? lyr_field_.value() : lyric_offset(id);
}

uint64_t App::lyrics_id() const
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    return lib && lyrics_.track < lib->tracks() ? lib->track(lyrics_.track).id : 0;
}

void App::set_lyric_offset(uint32_t t, int32_t ms, bool link, int64_t now)
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    if (!marks_ || !lib || t >= lib->tracks())
        return;
    uint64_t id = lib->track(t).id;
    bool shown = sheet_.lyrics && lyr_field_.id() == id, draft = shown && lyr_field_.editing();
    if (shown) {
        lyr_field_.set_external(ms);
        over_dirty_ = true;
    }
    bool changed = marks_->set_lyric_offset(id, ms, !link);
    if (!changed && !draft)
        return;
    if (changed && link)
        lyr_save_at_ = now + kLyrOffsetSaveMs;
    if (changed && link_)
        link_->lyrics_offset_set(id);
    if (lyrics_.track == t)
        lyrics_offset_changed();
}

void App::open_lyrics_sheet(int64_t now)
{
    uint64_t id = lyrics_id();
    if (phase_ != Phase::Np || over_ != Over::None || storage_ || off_)
        return;
    if (var_at_ >= 0)
        land_np_fade();
    if (!np_.lyrics_shown() || !lyrics_read() || lyr_hidden_ || lyrics_.src.empty() || !id)
        return;
    sheet_ = SheetTarget{};
    sheet_.lyrics = true;
    sheet_.title = "lyrics";
    lyr_field_.open(id, lyric_offset(id));
    np_.cancel_touch();
    np_.clear_title_focus();
    begin_rows({}, now);
}

bool App::lyrics_sheet_ok() const
{
    return phase_ == Phase::Np && np_.lyrics_shown() && !phone_.active && player_ &&
           lyrics_.track == player_->track() && lyrics_id() == lyr_field_.id() && !lyr_hidden_ &&
           (lyrics_.pending || !lyrics_.src.empty());
}

void App::lyrics_step(int d, bool coarse, int64_t now)
{
    np_.touched(now);
    int32_t was = lyr_field_.value();
    if (lyr_field_.step(d, coarse) != was)
        lyrics_offset_changed();
}

void App::open_lyrics_keyboard(int64_t now)
{
    KbRequest r;
    r.target = KbTarget::LyricsOffset;
    r.kind = KbKind::Number;
    r.title = "offset";
    r.initial = lyr_field_.entry();
    r.min = 1;
    r.max = 6;
    r.extras = "-";
    r.unit = "ms";
    r.validate = [](const std::string& s) {
        int32_t v = 0;
        return lyr_offset_parse(s, v) ? std::string() : std::string("-60000 to +60000 ms");
    };
    open_keyboard(std::move(r), now);
}

void App::np_under_sheet(int64_t now)
{
    if ((over_ != Over::Sheet && over_ != Over::Adjust) || !sheet_.lyrics || over_moving_ || phase_ != Phase::Np || !np_.stale(now))
        return;
    fonts_.begin_frame(-1);
    layer0_gen_++;
    Canvas c(layer_[0].surface());
    render_page(PageId::Np, c, now, false, false, over_ == Over::Sheet);
    fonts_.begin_frame(kGlyphCap);
    over_dirty_ = true;
}

void App::lyrics_offset_changed()
{
    if (lyrics_.track == kNone || lyrics_.pending)
        return;
    std::vector<LrcLine> was = std::move(lyrics_.lines);
    lyrics_loaded();
    bool same = was.size() == lyrics_.lines.size() &&
                std::equal(was.begin(), was.end(), lyrics_.lines.begin(),
                           [](const LrcLine& a, const LrcLine& b) { return a.text == b.text; });
    if (same)
        np_.lyrics_retimed();
    else
        np_.lyrics_changed();
}

#ifndef FD_ALSA
void App::shot_lyrics(Lyrics l, bool mode)
{
    l.track = player_ ? player_->track() : kNone;
    l.src = std::move(l.lines);
    lyrics_ = std::move(l);
    lyrics_text();
    lyrics_loaded();
    np_.lyrics_changed();
    np_.set_lyrics_mode(mode);
    np_.set_dim(np_.lyrics_shown(), 0);
    set_lyrics_want(mode, now_);
    lyr_hand_track_ = mode && !lyrics_timed() ? lyrics_.track : kNone;
    cover_land_ = mode;
}

void App::shot_plain_middle()
{
    Scroll& s = np_.plain_scroll();
    pos64 p = sz().npAlbumPitch;
    s.set(s.limit() / 2 / p * p);
    np_.invalidate();
}

void App::shot_plain_end()
{
    Scroll& s = np_.plain_scroll();
    s.set(s.limit());
    np_.invalidate();
}
#endif

bool App::lyrics_key() const
{
    return phase_ == Phase::Np && !np_.variant() && (over_ == Over::None || over_ == Over::Volume) && !storage_ && !off_;
}

bool App::lyrics_read() const
{
    return !phone_.active && player_ && lyrics_.track != kNone && lyrics_.track == player_->track() && !lyrics_.pending;
}

bool App::lyrics_timed() const
{
    return lyrics_read() && lyrics_.timed && !lyr_hidden_;
}

bool App::lyrics_any() const
{
    return lyrics_read() && (lyrics_.timed || !lyrics_.plain.empty()) && !lyr_hidden_;
}

bool App::lyrics_hold() const
{
    return phase_ == Phase::Np && np_.lyrics_shown() && player_ && player_->playing();
}

void App::set_lyrics_want(bool on, int64_t now)
{
    lyr_want_hold_ = -1;
    if (prefs().lyrics_mode == on)
        return;
    Prefs p = prefs();
    p.lyrics_mode = on;
    apply_prefs(p, now);
    settings_.set_prefs(p, now);
}

void App::lyrics_fade(int64_t now, bool key)
{
    if (key) {
        np_.touched(now);
        np_.cancel_touch();
        np_.clear_title_focus();
    }
    fonts_.begin_frame(-1);
    layer0_gen_++;
    np_content(layer_[0], var_alpha_, now);
    np_.set_lyrics_mode(!np_.lyrics_mode());
    np_.set_dim(np_.lyrics_shown(), now, ms(tok::motion_variantFade), Curve::Decel);
    menu_scratch();
    np_content(layer_[1], np_alpha_, now);
    fonts_.begin_frame(kGlyphCap);
    var_in_ = false;
    var_at_ = now;
    lyr_fade_ = true;
    lyr_back_at_ = -1;
}

bool App::lyrics_follow_due() const
{
    return phase_ == Phase::Np && !np_.variant() && lyr_hand_track_ == kNone && lyrics_read() && var_at_ < 0 &&
           lyrics_hold_at_ < 0 && over_ == Over::None && !storage_ && (saver_.shown() || !saver_.visible(now_)) &&
           np_.lyrics_mode() != lyrics_target();
}

void App::lyrics_follow(int64_t now)
{
    lyr_art_wait_ = false;
    if (lyr_hand_track_ != kNone && (np_.variant() || !player_ || player_->track() != lyr_hand_track_))
        lyr_hand_track_ = kNone;
    bool art = true;
    if (phase_ == Phase::Np && np_.lyrics_shown() && player_)
        art = tiles_.track(player_->track(), std_px(kNpArt)) || !tiles_.pending();
    if (!lyrics_follow_due())
        return;
    if (off_ || saver_.shown() || lock_shown_) {
        np_.set_lyrics_mode(!np_.lyrics_mode());
        np_.set_dim(np_.lyrics_shown(), 0);
        return;
    }
    if (np_.touching())
        return;
    lyr_art_wait_ = !art;
    if (art)
        lyrics_fade(now, false);
}

void App::reverse_lyrics(int64_t now)
{
    lyr_hand_track_ = kNone;
    np_.touched(now);
    np_.cancel_touch();
    np_.clear_title_focus();
    np_.set_lyrics_mode(!np_.lyrics_mode());
    np_.mirror_dim(now);
    if (lyr_back_at_ < 0) {
        lyr_back_at_ = now;
    } else {
        var_at_ += 2 * (now - lyr_back_at_);
        lyr_back_at_ = -1;
    }
}

bool App::lyrics_toggle_key(int64_t now, bool hold)
{
    if (!lyrics_key())
        return false;
    if (var_at_ >= 0 && (!lyr_fade_ || (!np_.lyrics_mode() && !lyrics_any())))
        land_np_fade();
    if (over_ == Over::Volume) {
        vol_.dismiss();
        over_ = Over::None;
        full_redraw();
    }
    uint32_t hand = lyr_hand_track_;
    bool want = !prefs().lyrics_mode, toast = false;
    if (var_at_ >= 0) {
        reverse_lyrics(now);
        want = np_.lyrics_mode();
        if (want)
            lyr_hand_track_ = lyrics_timed() ? kNone : lyrics_.track;
    } else if (np_.lyrics_mode()) {
        lyrics_fade(now, true);
        lyr_hand_track_ = kNone;
        want = false;
    } else if (lyrics_any()) {
        lyrics_fade(now, true);
        lyr_hand_track_ = lyrics_timed() ? kNone : lyrics_.track;
        want = true;
    } else {
        toast_.show(now, want ? "lyrics mode on" : "lyrics mode off", "");
        toast = true;
    }
    if (!hold) {
        set_lyrics_want(want, now);
        return true;
    }
    lyr_hold_hand_ = hand;
    lyr_hold_toast_ = toast;
    lyr_want_hold_ = want;
    return true;
}

void App::np_back(int64_t now)
{
    if (phase_ != Phase::Np || over_ != Over::None)
        return;
    if (var_at_ >= 0) {
        if (lyr_fade_ && np_.lyrics_mode()) {
            lyrics_hold_at_ = -1;
            reverse_lyrics(now);
            set_lyrics_want(false, now);
            return;
        }
        land_np_fade();
    }
    if (np_.lyrics_shown()) {
        lyrics_hold_at_ = -1;
        lyr_hand_track_ = kNone;
        lyrics_fade(now, true);
        set_lyrics_want(false, now);
        return;
    }
    close_now_playing(now);
}

void App::land_np_fade()
{
    if (var_at_ >= 0) {
        np_.set_dim(np_.lyrics_shown(), 0);
        full_redraw();
    }
    end_np_fade();
}

void App::end_np_fade()
{
    var_at_ = -1;
    lyr_fade_ = false;
    lyr_back_at_ = -1;
    std::vector<uint8_t>().swap(var_alpha_);
    if (phase_ == Phase::Np)
        std::vector<uint8_t>().swap(np_alpha_);
}

void App::undo_lyrics()
{
    lyr_hand_track_ = lyr_hold_hand_;
    if (lyr_hold_toast_) {
        if (toast_.artist().compare(0, 11, "lyrics mode") == 0)
            toast_.hide();
    } else {
        np_.set_lyrics_mode(!np_.lyrics_mode());
        np_.set_dim(np_.lyrics_shown(), 0);
        end_np_fade();
    }
    full_redraw();
}

int64_t App::saver_line_due() const
{
    if (!player_ || phone_.active || !player_->playing() || player_->position_held() || lyrics_.track != player_->track() ||
        lyrics_.pending || lyr_hidden_ || lyrics_.lines.empty())
        return -1;
    return lrc_due(lyrics_.lines, pos_seen_, pos_seen_at_, now_);
}

void App::link_update_ready(int64_t now)
{
    now = step_time(now);
    toast_.show(now, "firmware ready", "settings > about > update firmware");
}

void App::link_lyrics_changed(uint64_t id)
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    if (!lib || lyrics_.track >= lib->tracks() || lib->track(lyrics_.track).id != id)
        return;
    lyrics_.track = kNone;
    want_lyrics();
}

void App::svc_lyrics_ready(const std::string& path)
{
    if (lyrics_.path != path || !remote_track(lyrics_.track))
        return;
    lyrics_.track = kNone;
    want_lyrics();
}

const Lyrics* App::link_lyrics(uint64_t id) const
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    if (phone_.active || !lib || lyrics_.pending || lyrics_.unread || lyrics_.track != player_->track() ||
        lyrics_.track >= lib->tracks() || lib->track(lyrics_.track).id != id)
        return nullptr;
    return &lyrics_;
}

bool App::file_read(FileRead& fr)
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint64_t id = lib && lyrics_.track < lib->tracks() ? lib->track(lyrics_.track).id : 0;
    if (lyrics_.path.empty() || fr.path != lyrics_.path || (fr.track && fr.track != id))
        return false;
    if (remote_track(lyrics_.track) && fr.lines.empty() && !fr.sink && svc_send_) {
        TrackView v = player_->info(lyrics_.track);
        uint64_t key = 0;
        if (v.valid && v.kind == RemoteKind::Service && svc_path_key(v.service, v.path, key))
            svc_send_->lyrics_get(v.service, key);
    }
    lyrics_.src = std::move(fr.lines);
    lyrics_.plain = std::move(fr.plain);
    lyrics_.span = fr.span;
    lyrics_.pending = false;
    lyrics_text();
    lyrics_loaded();
    np_.lyrics_changed();
    return true;
}

void App::svc_favorite(int64_t now)
{
    if (!svc_send_ || np_fav_.state < 0 || np_.shown_path() != np_fav_.path)
        return;
    for (const auto& w : fav_writes_)
        if (w.second.id == np_fav_.id && w.second.key == np_fav_.key)
            return;
    const SvcView* sv = svc_view(np_fav_.id);
    if (sv && sv->needs_card && !card_mounted()) {
        toast_.show(now, kCardUnavailable, "");
        return;
    }
    bool on = np_fav_.state != 1;
    uint32_t a = svc_send_->favorite_set(np_fav_.id, np_fav_.key, on);
    if (a)
        fav_writes_[a] = SvcFavWrite{np_fav_.id, np_fav_.path, np_.shown_title(), np_fav_.key, on};
}

void App::toggle_favorite(int64_t now)
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = np_.shown_track();
    if (remote_track(t)) {
        svc_favorite(now);
        return;
    }
    if (!favs_ || !lib || t >= lib->tracks())
        return;
    bool on = false;
    if (!storage_ && (!sys_ || sys_->mounted()) && favs_->failed()) {
        toast_.show(now, kFavsUnreadable, "");
        favs_->retry();
        return;
    }
    if (storage_ || (sys_ && !sys_->mounted()) || !favs_->toggle(t, on)) {
        toast_.show(now, kCardUnavailable, "");
        return;
    }
    np_.favorite_changed();
    toast_.show(now, on ? "added to favorites" : "removed from favorites", lib->str(lib->track(t).title));
}

void App::add_tracks(const std::vector<uint32_t>& tracks, bool next, const std::string& source, int64_t now,
                     const std::string& origin)
{
    svc_fetch_ = SvcFetch();
    int n = player_ ? player_->add(tracks, next, origin) : 0;
    if (n <= 0)
        return;
    poll_player(now);
    toast_.show(now, n == 1 ? "song added to now playing" : "songs added to now playing", source);
}

void App::open_queue(int64_t now)
{
    if (phase_ != Phase::Np || over_ != Over::None || !player_)
        return;
    queue_.open(hub_.library(), player_, now);
    push_page(PageId::Queue, now);
}

void App::run_queue_verb(const std::string& verb, uint32_t slot, int64_t now)
{
    svc_fetch_ = SvcFetch();
    if (!player_)
        return;
    ListView& l = queue_.pane();
    if (verb == "remove") {
        player_->remove_at(slot);
    } else if (verb == "play next") {
        uint32_t cur = player_->slot();
        if (player_->play_next_at(slot))
            l.set_focus((int)(slot < cur ? cur : cur + 1), 0, now, true);
    } else if (verb == "move up" || verb == "move down") {
        int d = verb == "move up" ? -1 : 1;
        if (player_->move_at(slot, d))
            l.set_focus((int)slot + d, 0, now, true);
    }
    queue_.sync(now);
    l.ensure_visible(now);
    poll_player(now);
}

void App::detail_act(DetailPage& pg, DetailPage::Act a, int64_t now)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    std::vector<uint32_t> tracks;
    uint32_t start = 0;
    switch (a) {
    case DetailPage::Act::None:
        return;
    case DetailPage::Act::Back:
        pop_page(now);
        return;
    case DetailPage::Act::Jump:
        open_jump(now);
        return;
    case DetailPage::Act::Open:
        if (&pg == &stream_page_) {
            if (const StreamRow* r = stream_page_.picked()) {
                push_row_ = stream_page_.pane().focus_row();
                svc_open(r->id, now);
                push_row_ = -1;
            }
            return;
        }
        if (&pg == &apps_page_) {
            if (const AppsRow* r = apps_page_.picked()) {
                AppsRow row = *r;
                push_row_ = apps_page_.pane().focus_row();
                apps_open(row, now);
                push_row_ = -1;
            }
            return;
        }
        if (lib && pg.target() < lib->albums()) {
            if (!press_take(PageId::Album, (int)pg.target()))
                album_.open(lib, pg.target(), player_, now);
            push_row_ = pg.pane().focus_row();
            push_page(PageId::Album, now);
        }
        return;
    case DetailPage::Act::Play: {
        uint64_t sid = 0;
        if (&pg == &history_ && history_.svc_target(sid)) {
            std::string origin;
            uint32_t row = recent_row(sid, origin);
            if (row == kNone)
                return;
            PageId from = top();
            size_t deep = depth();
            if (prefs().auto_np)
                leave_play(now);
            local_play([this, row, origin, from, deep, now](int64_t at) {
                bool ok = player_->play({row}, 0, false, origin);
                if (!ok)
                    log_info("funeos: nothing to play\n");
                poll_player(at);
                auto_now_playing(ok, from, deep, now, at);
            }, now);
            leave_played();
            return;
        }
        if (!player_ || !pg.selection(tracks, start))
            return;
        if (&pg == &queue_) {
            uint32_t key = player_->key_at(start);
            if (player_->card_ready())
                player_->supersede();
            local_play([this, key](int64_t at) {
                player_->play_entry(key);
                poll_player(at);
                queue_.sync(at);
            }, now);
            return;
        }
        bool whole = (&pg == &artist_ && artist_.on_rings()) || &pg == &playlists_ || &pg == &history_;
        std::string origin = list_origin(pg);
        PageId from = top();
        size_t deep = depth();
        if (prefs().auto_np)
            leave_play(now);
        local_play({tracks, start, false, whole, origin}, [this, from, deep, now](bool ok, int64_t at) {
            if (!ok)
                log_info("funeos: nothing to play\n");
            poll_player(at);
            auto_now_playing(ok, from, deep, now, at);
        }, now);
        leave_played();
        return;
    }
    case DetailPage::Act::Shuffle:
        if (player_ && pg.selection(tracks, start)) {
            std::string origin = list_origin(pg);
            PageId from = top();
            size_t deep = depth();
            if (prefs().auto_np)
                leave_play(now);
            local_play({tracks, 0, true, true, origin}, [this, from, deep, now](bool ok, int64_t at) {
                poll_player(at);
                auto_now_playing(ok, from, deep, now, at);
            }, now);
            leave_played();
        }
        return;
    case DetailPage::Act::Add:
        if (artist_.all_tracks(tracks) && lib && artist_.artist() < lib->artists())
            add_tracks(tracks, false, lib->str(lib->artist(artist_.artist()).name), now);
        return;
    }
}

std::string App::list_origin(const DetailPage& pg) const
{
    if (&pg == &list_page_)
        return list_page_.source();
    const Playlist* p = &pg == &playlists_ ? playlists_.focused() : nullptr;
    return p ? p->source : std::string();
}

bool App::peek_hit(const Event& in) const
{
    Scope scope(Fit::Std, "qp.peek");
    Event e = scoped(in);
    fx peek_bottom = kHome.peek_y + fx_mul(tok::canvasH, kHome.peek_scale);
    return e.x < kHome.peek_x + fx_mul(kHome.qp_w, kHome.peek_scale) && e.y >= kHome.peek_y && e.y < peek_bottom;
}

bool App::menu_peek_hit(const Event& in) const
{
    Scope scope(Fit::Std, "qp.menu");
    Event e = scoped(in);
    Rect b = xform_bounds(Xform::of(menu_projection(kOne)), kScreen);
    auto u = [](int v) { return fx_div(fx_int(v), tok::u); };
    return e.x >= std::max(kHome.qp_w, u(b.x0)) && e.x < u(b.x1) && e.y >= u(b.y0) && e.y < u(b.y1);
}

int App::home_hit(const Event& in) const
{
    if (peek_hit(in))
        return -2;
    Scope scope(Fit::Std, "home.hit");
    Event e = scoped(in);
    fx x = e.x, y = e.y, off = home_off();
    if (x < kHome.bar_x && y < kHome.ring_hit_bottom - off)
        return -3;
    if (x < kHome.bar_x)
        return -1;
    for (size_t i = 0; i < items_.size(); i++) {
        fx top = item_baseline((int)i) - tok::homeBarTop - off;
        if (y >= top && y < top + kHome.pitch)
            return (int)i;
    }
    return -1;
}

void App::snapshot_page(int64_t now, bool hide_focus, bool covered, bool chrome)
{
    snapshots_++;
    snap_hide_ = hide_focus;
    snap_covered_ = covered;
    snap_chrome_ = chrome;
    Owed o(fonts_, snap_owed_);
    snapshot_state(now);
    prof::Scope pl(prof::Layer0);
    layer0_gen_++;
    render_snapshot(layer_[0].surface(), now, hide_focus, covered, chrome);
}

void App::snapshot_state(int64_t now)
{
    land_pages();
    hold_presses(now);
    if (stack_.empty())
        ensure_sprites(now);
}

void App::render_snapshot(const Surface& dst, int64_t now, bool hide_focus, bool covered, bool chrome, bool under,
                          Rect band)
{
    fonts_.begin_frame(-1);
    Canvas c(dst);
    c.set_bound(band);
    if (po_) {
        render_power(c);
        return;
    }
    if (boot_logo_shown()) {
        c.blit(boot_preview_, 0, 0);
        return;
    }
    if (lock_shown_ && !under && !saver_.shown()) {
        lock_.render(c, now);
        lock_.invalidate();
        return;
    }
    if (kbd_.active()) {
        kbd_.render(c, fonts_, hide_focus);
        return;
    }
    if (saver_.shown() && !under) {
        saver_.render(c, now);
        saver_.invalidate();
        return;
    }
    if (storage_) {
        render_storage(c);
        return;
    }
    if (!stack_.empty()) {
        render_page(top(), c, now, false, hide_focus, covered);
    } else if (qp_front_) {
        render_front(c, now, hide_focus);
    } else {
        std::vector<Rec> recs;
        home_recs(now, recs);
        c.set_clip(kScreen);
        render_home(c, now, recs, true, alpha256(role::watermark.alpha), now);
    }
    if (chrome && bar_here())
        draw_nav(c, now);
}

void App::shot_snapshot(const Surface& dst, int64_t now, bool hide, bool covered)
{
    render_snapshot(dst, now, hide, covered, true);
    fonts_.begin_frame(kGlyphCap);
}

void App::snapshot_lift_end(int64_t now)
{
    EqPane* q = eq_pane();
    if (q && lift_ == &q->list().scroll())
        q->land_rows();
    Scroll held = *lift_;
    lift_->drop(now, 0, Curve::EaseIn);
    snapshot_page(now, snap_hide_, snap_covered_);
    fonts_.begin_frame(kGlyphCap);
    *lift_ = held;
}

int App::lift_page_dy() const
{
    return lift_ && !lift_band_.empty() ? std::max(0, px64(lift_->pos()) - px64(lift_->base())) : 0;
}

void App::begin_overlay(Over k, int64_t now)
{
    albcol_drop();
    land_np_fade();
    strip_.drop();
    cancel_touch();
    press_clear();
    reset_presses();
    ensure_sprites(now);
    over_ = k;
    guard_down_at_ = -1;
    over_nav_ = nav_here() && !lock_shown_;
    fx bottom = surface_bottom();
    menu_.set_frame(px(tok::statusTop + tok::statusHeight), px(bottom));
    kbd_.set_bottom(bottom, ppu());
    if (k == Over::Jump)
        jump_.set_bottom(bottom, ppu());
    over_closing_ = false;
    hold_drawn_ = false;
    if (toast_place(now) == Toast::Top)
        toast_.to_top(now);
    over_moving_ = true;
    over_start_ = now;
    motion_begin(now);
    rise_seq_ = motion_seq_;
    rise_end_ = -1;
    rise_tag_ = system_depth_ > 0 && input_depth_ == 0 && !own_open_;
    back_ms_ = -1;
    jump_pick_ = -1;
    over_dirty_ = true;
    lift_open_ = k == Over::Sheet && (sheet_.value || sheet_.choice || sheet_.eq);
    bool large = board::kKeptSheet && size_large();
    bool kept = large && lift_open_, capped = false;
    int room = 0;
    if (kept) {
        EqPane* q = eq_pane();
        if (top() == PageId::Settings && settings_.row_count() > 0) {
            room = fx_floor(to_px(bottom - tok::page_contentTop - settings_.row_height(settings_.focus_row()) - tok::gutter));
            capped = true;
        } else if (q) {
            room = fx_floor(to_px(bottom - q->list().top() - q->list().pitch() - tok::gutter));
            capped = true;
        }
    }
    if (large && k == Over::Dialog &&
        Menu::dialog_end(fonts_, (int)menu_.items().size(), menu_.wraps(), menu_.subs()) > px(bottom))
        kept = true;
    menu_.set_kept(kept, capped, room);
    lifting_ = lift_owed_ = false;
    lift_band_ = {};
    snapshot_page(now, k == Over::Dialog || k == Over::Guard,
                  k == Over::Sheet || k == Over::Dialog || k == Over::Guard || k == Over::Keyboard);
}

void App::lift_opener(int64_t now)
{
    lift_open_ = false;
    if (phase_ != Phase::Page)
        return;
    {
        prof::Scope pl(prof::Layer1);
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc = layer_canvas(layer_[1]);
        layer_bounds_ = menu_.render(lc, fonts_, now, false);
        fonts_.begin_frame(kGlyphCap);
    }
    over_dirty_ = false;
    fx y = fx_div(fx_int(menu_.bottom_px() - menu_.panel_h()), ppu()) - tok::gutter;
    EqPane* q = eq_pane();
    Scroll* s = nullptr;
    if (top() == PageId::Settings && settings_.lift_focus(y, now, menu_.kept()))
        s = &settings_.scroll();
    else if (q && q->list().lift_focus(y, now, menu_.kept()))
        s = &q->list().scroll();
    if (!s)
        return;
    if (lift_ && lift_ != s)
        lift_->drop(now, ms(tok::motion_scroll), Curve::EaseIn);
    lift_ = s;
    lifting_ = true;
    over_start_ = now + ms(tok::motion_scroll);
}

bool App::keep_dialog(int verbs, const std::vector<std::string>& wraps, const std::vector<std::string>& subs,
                      const std::function<void()>& build, int* end)
{
    build();
    int bottom = px(surface_bottom()), at = Menu::dialog_end(fonts_, (int)wraps.size() + verbs, wraps, subs);
    bool kept = board::kKeptSheet && size_large() && at > bottom;
    if (kept) {
        Scope scope(Fit::Kept, "dialog");
        build();
        at = Menu::dialog_end(fonts_, (int)wraps.size() + verbs, wraps, subs);
    }
    if (end)
        *end = at;
    return kept;
}

void App::open_dialog(DialogKind k, const char* title, std::vector<std::string> items, int focus, int64_t now, int lead,
                      std::vector<std::string> wraps, std::vector<std::string> subs, bool kept)
{
    land_saver();
    saver_touch_ = false;
    dialog_ = k;
    dialog_items_ = std::move(items);
    menu_.open(Menu::Dialog, title, dialog_items_, now, false, lead ? 0 : -1, false, lead);
    menu_.lead_parts(std::move(wraps), std::move(subs));
    menu_.list().set_focus(focus, 0, now, false);
    begin_overlay(Over::Dialog, now);
    if (kept && !menu_.kept())
        menu_.set_kept(true, false, 0);
}

void App::open_power(int64_t now)
{
    if (board::kHosted || !page_settled() || over_ != Over::None)
        return;
    std::vector<std::string> items = {"screen off", "suspend", "power off"};
    if (!board::kSleep || !sleep_facts_.flag)
        items.erase(items.begin() + 1);
    if (sys_ && sys_->usb_offered())
        items.push_back("usb storage");
#ifdef FD_BOARD_A105
    if (boot_target_ && !(sys_ && (sys_->exported() || sys_->formatting())))
        items.push_back("reboot");
#endif
    open_dialog(DialogKind::Power, "power", items, 0, now);
}

bool App::open_leave(UsbLeave why, int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return false;
    leave_why_ = why;
    open_dialog(DialogKind::Leave, "storage", {"leave storage", "keep storage"}, 1, now);
    return true;
}

void App::power_off_item(int64_t now)
{
    if (!sys_) {
        fprintf(stderr, "funeos: power off needs the sys layer\n");
        return;
    }
    PowerOff r = sys_->power_off(false);
    if (r == PowerOff::NeedConfirm)
        open_leave(UsbLeave::PowerOff, now);
    else if (r == PowerOff::Refused && sys_->formatting())
        toast_.show(now, "formatting", "");
}

void App::enter_power_off(bool update, int64_t now)
{
    po_update_ = update;
    if (po_)
        return;
    now_ = now;
    kbd_.close();
    adjust_close(true, now);
    close_value_sheet(true, true, now);
    close_row_sheet(true, now);
    row_return_ = {};
    if (over_ == Over::PullDown)
        pull_.dismiss();
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    land_saver();
    cancel_touch();
    po_ = true;
    full_redraw();
}

void App::leave_power_off()
{
    po_ = false;
    if (over_ == Over::Volume)
        over_ = Over::None;
    full_redraw();
    po_queue_.insert(po_queue_.end(), po_held_.begin(), po_held_.end());
    po_held_.clear();
}

void App::power_sync(int64_t now)
{
    bool want = sys_ && (sys_->power_pending() || sys_->poweroff_wanted());
    if (want && !po_)
        enter_power_off(sys_->recovery_wanted(), now);
    else if (!want && po_)
        leave_power_off();
}

void App::open_eq_delete(int64_t now)
{
    EqPane* q = eq_pane();
    eq_delete_ = q ? eqs_.preset_path(q->output()) : "";
    if (!eq_delete_.empty())
        open_dialog(DialogKind::EqDelete, "delete preset?", {"delete preset", "keep preset"}, 1, now);
}

void App::eq_export(int64_t now)
{
    EqPane* q = eq_pane();
    if (q && !eqs_.preset_path(q->output()).empty() && card_writable(now))
        eqs_.export_preset(q->output());
}

void App::open_eq_rename(int64_t now)
{
    EqPane* q = eq_pane();
    eq_rename_ = q ? eqs_.preset_path(q->output()) : "";
    if (eq_rename_.empty())
        return;
    KbRequest r;
    r.target = KbTarget::EqRename;
    r.title = "rename preset";
    r.initial = eqs_.preset_name(eq_rename_);
    r.min = 1;
    r.validate = [this, path = eq_rename_](const std::string& s) { return eqs_.rename_refusal(path, s); };
    open_keyboard(std::move(r), now);
}

void App::open_eq_value(int64_t now)
{
    EqPane* q = eq_pane();
    int v = 0;
    if (q)
        q->sync(now);
    if (!q || q->output() != eq_value_out_ || !q->value_of(eq_value_, v))
        return;
    EqField f = eq_value_.kind == EqPane::ERow::Sub ? eq_value_.field : EqField::Gain;
    bool preamp = eq_value_.kind == EqPane::ERow::Preamp;
    KbRequest r;
    r.target = KbTarget::EqValue;
    r.kind = KbKind::Number;
    r.title = eq_value_.kind == EqPane::ERow::Gain ? "gain" : eq_value_.title;
    r.initial = eq_entry_text(f, v);
    r.min = 1;
    r.max = 8;
    r.extras = f == EqField::Gain ? "-." : f == EqField::Q ? "." : "";
    r.decimals = f == EqField::Gain ? 1 : f == EqField::Q ? 2 : 0;
    r.unit = f == EqField::Freq ? "hz" : f == EqField::Gain ? "db" : "";
    r.validate = [f, preamp](const std::string& s) {
        int x = 0;
        return eq_parse(f, preamp, s, x) ? std::string() : eq_range_text(f, preamp);
    };
    open_keyboard(std::move(r), now);
}

void App::open_clock_keyboard(SettingsPage::Key k, int64_t now)
{
    if (top() != PageId::Settings || settings_.field() != SettingsPage::Key::None)
        return;
    std::vector<SettingsPage::Item> g = settings_.group(SettingsPage::Key::DateTime);
    auto it = std::find_if(g.begin(), g.end(), [k](const SettingsPage::Item& i) { return i.key == k; });
    if (it == g.end())
        return;
    settings_value_ = k;
    KbRequest r;
    r.target = KbTarget::ClockField;
    r.kind = KbKind::Number;
    r.title = it->title;
    r.hint = it->value;
    r.min = 1;
    r.max = k == SettingsPage::Key::Year ? 4 : 2;
    r.validate = [this, k](const std::string& s) {
        return settings_.clock_refusal(k, s, wall_ ? wall_() : (int64_t)time(nullptr));
    };
    open_keyboard(std::move(r), now);
}

bool App::confirm_dialog() const
{
    if (over_ != Over::Dialog)
        return false;
    switch (dialog_) {
    case DialogKind::DeleteSong:
    case DialogKind::Delete:
    case DialogKind::Format:
    case DialogKind::Check:
    case DialogKind::EqDelete:
    case DialogKind::Discard:
    case DialogKind::BootLogo:
    case DialogKind::Rebuild:
    case DialogKind::AppRemove:
    case DialogKind::AppClear:
        return true;
    default:
        return false;
    }
}

void App::dialog_cancel(int64_t now)
{
    discard_slot_ = -1;
    if (dialog_ == DialogKind::Keep)
        keep_pick_ = 3;
    if (dialog_ == DialogKind::BootLogo)
        boot_end(false, now);
    if (dialog_ == DialogKind::Usb && sys_)
        sys_->keep_playing();
    if (dialog_ == DialogKind::PairCode)
        pair_answer(false);
    if (dialog_ == DialogKind::SvcKeys)
        keys_answer(false);
}

void App::dialog_dismiss(int64_t now)
{
    dialog_cancel(now);
    close_overlay(now);
}

void App::dialog_accept(int64_t now)
{
    int i = menu_.focus();
    std::string item = i >= 0 && i < (int)dialog_items_.size() ? dialog_items_[(size_t)i] : "";
    int slot = discard_slot_;
    discard_slot_ = -1;
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    full_redraw();
    if (dialog_ == DialogKind::Keep) {
        keep_pick_ = item == "close player" ? 1 : item == "keep in background" ? 2 : 3;
        return;
    }
    if (dialog_ == DialogKind::PairAsk) {
        if (item == "pair phone app")
            pair_start(pair_ask_ring_, now);
        return;
    }
    if (dialog_ == DialogKind::BootLogo) {
        boot_end(item == "keep", now);
        return;
    }
    if (dialog_ == DialogKind::Rebuild) {
        if (item == "rebuild")
            open_rebuild(now);
        return;
    }
    if (dialog_ == DialogKind::AppInstall) {
        if ((item == "install app" || item == "update app") && apps_send_ && !apps_file_.empty()) {
            std::string why = apps_send_->install(apps_file_);
            if (why.empty()) {
                apps_carded_.insert(apps_target_);
                apps_page_.set_rows(apps_rows(), now);
            } else if (why != "fit") {
                std::string name = apps_target_;
                for (const AppsRow& r : apps_m_.rows)
                    if (r.id == apps_target_ && !r.installed)
                        name = r.name;
                apps_errors_.push_back({name, apps_error_word(why)});
            }
        }
        apps_file_.clear();
        return;
    }
    if (dialog_ == DialogKind::AppAsk) {
        bool yes = item == "install app" || item == "update app";
        if (apps_send_ && !apps_ask_id_.empty()) {
            apps_send_->confirm(apps_ask_id_, apps_sha_, yes);
            log_info("funeos: apps: ask %s answered %s\n", apps_ask_id_.c_str(), yes ? "yes" : "no");
            log_info("funeos: apps: ask %s closed, answer\n", apps_ask_id_.c_str());
        }
        apps_ask_id_.clear();
        apps_ask_by_ = -1;
        return;
    }
    if (dialog_ == DialogKind::AppRemove) {
        if (item == "remove app" && apps_send_ && !apps_target_.empty())
            apps_send_->remove(apps_target_);
        return;
    }
    if (dialog_ == DialogKind::AppClear) {
        if (item == "clear data" && stream_send_ && !apps_target_.empty()) {
            stream_send_->clear(apps_target_);
            if (bd_src_)
                bd_src_->clear_svc(apps_target_);
            svc_asked_.clear();
        }
        return;
    }
    if (dialog_ == DialogKind::AppError || dialog_ == DialogKind::AppStopped)
        return;
    if (dialog_ == DialogKind::SvcClear) {
        if (item == "clear data" && stream_send_ && prefs().streaming) {
            stream_send_->clear(stream_target_);
            if (bd_src_)
                bd_src_->clear_svc(stream_target_);
            svc_asked_.clear();
        }
        return;
    }
    if (dialog_ == DialogKind::SvcKeys) {
        keys_answer(item == "replace keys");
        return;
    }
    if (dialog_ == DialogKind::SvcRemove) {
        const SvcView* v = svc_view(svc_target_);
        if (item == "remove all" && v && prefs().streaming)
            svc_act_send(v->id, "downloads", 0, svcproto::val::VERB::remove, v->name, now);
        return;
    }
    if (item == "screen off") {
        screen_off(now);
    } else if (item == "suspend") {
        if (!sleep_facts_.ride && bt_link_holds()) {
            toast_.show(now, "bluetooth connected", "disconnect to suspend");
        } else if (!sleep_facts_.ride && bt_holds_sleep()) {
            toast_.show(now, "bluetooth playing", "pause to suspend");
        } else if (route_holds_sleep()) {
            toast_.show(now, "headphones in", "unplug to suspend");
        } else if (board::kSleep && sleep_facts_.flag) {
            screen_off(now);
            menu_sleep_ = off_;
        }
    } else if (item == "power off") {
        power_off_item(now);
#ifdef FD_BOARD_A105
    } else if (item == "reboot" && dialog_ == DialogKind::Power) {
        open_reboot_sheet(now);
    } else if (item == "boot android" && dialog_ == DialogKind::BootAndroid) {
        boot_pick(BootTarget::Android, "boot android", now);
#endif
    } else if (item == "discard") {
        kbd_.close();
        if (slot >= 0)
            bar_act(slot, now);
    } else if (item == "usb storage") {
        kbd_.close();
        if (sys_)
            sys_->usb_storage(dialog_ == DialogKind::Usb);
    } else if (item == "mtp") {
        if (sys_)
            sys_->usb_mtp(dialog_ == DialogKind::Usb);
    } else if (item == "usb audio") {
        kbd_.close();
        if (usb_mode_to(UsbMode::Audio, now)) {
            if (sys_)
                sys_->usb_audio_answer();
        } else if (over_ == Over::Guard && guard_go_ == GuardGo::UsbDac) {
            guard_go_ = GuardGo::UsbAnswer;
        }
    } else if (item == "update firmware") {
        if (sys_ && sys_->update_run()) {
            upd_confirmed_ = true;
        } else {
            fprintf(stderr, "funeos: update refused\n");
            upd_hold_ = false;
        }
    } else if (item == "delete preset") {
        if (eqs_.delete_preset(eq_delete_, now))
            eq_changed(now);
    } else if (item == "import settings") {
        if (card_writable(now) && !eqs_.read_backup(backup_pick_))
            toast_.show(now, kCardUnavailable, "");
    } else if (item == "delete playlist") {
        if (card_writable(now) && pled_.drop(sheet_.source)) {
            if (player_)
                player_->clear_origin(sheet_.source);
            show_lists(now);
        }
    } else if (item == "delete song") {
        delete_song(now);
    } else if (item == "check card") {
        if (!check_stale()) {
            bool was = player_ && player_->will_play();
            sys_->check_card();
            if (was && player_ && !player_->will_play()) {
                if (sys_->card_changing())
                    check_play_ = true;
                else
                    player_->resume();
            }
        } else if (sys_ && sys_->card_out()) {
            show_note(SdNote::CardOut, now);
        }
    } else if (item == "format card") {
        if (!format_stale()) {
            if (player_)
                player_->pause();
            sys_->format();
        } else if (sys_ && sys_->card_out()) {
            show_note(SdNote::CardOut, now);
        }
#ifdef FD_BOARD_A105
    } else if (item == "erase and restore") {
        if (restore_ && !restore_())
            toast_.show(now, "battery under " + std::to_string(update_battery_min()) + "%", "charge or plug in first");
#endif
    } else if (item == "pair" || item == "pair phone" || item == "keep unpaired") {
        pair_answer(item != "keep unpaired");
    } else if (item == "cancel") {
        if (sys_)
            sys_->keep_playing();
    } else if (item == "leave storage") {
        if (sys_) {
            if (leave_why_ == UsbLeave::PowerOff) {
                if (sys_->power_off(true) == PowerOff::Refused)
                    show_note(SdNote::ExportFailed, now);
            } else if (sys_->leave_storage(leave_why_)) {
                if (leave_why_ == UsbLeave::Audio) {
                    pending_usb_dac_ = true;
                    usb_dac_leave_ = false;
                } else if (leave_why_ == UsbLeave::Dock) {
                    Prefs p = prefs();
                    p.usb_mode = UsbMode::Dock;
                    apply_prefs(p, now);
                    settings_.set_prefs(p, now);
                }
            }
        }
    }
}

void App::show_note(SdNote n, int64_t now)
{
    static const char* kNote[][2] = {{"storage busy", "close what uses the card"},
                                     {"no card", "insert an sd card"},
                                     {"card error", "the card did not mount"},
                                     {"eject on the host first", "the card stays in storage"},
                                     {"storage failed", "the card stays on the player"},
                                     {"formatted", ""},
                                     {"formatting failed", ""},
                                     {"card read only", "check it on a computer"},
                                     {"card has errors", "check it on a computer"},
                                     {"card checked", "no errors"},
                                     {"card not checked", "check it on a computer"},
                                     {"card repaired", "no errors"}};
    if (n == SdNote::RepairBattery) {
        toast_.show(now, "battery under " + std::to_string(update_battery_min()) + "%", "charge or plug in first");
        return;
    }
    if (n == SdNote::MtpUnavailable) {
        toast_.show(now, "usb", "mtp unavailable");
        return;
    }
    int k = (int)n;
    toast_.show(now, kNote[k][0], kNote[k][1]);
}

void App::sys_event(const SysEvent& e, int64_t now)
{
    System sys(*this);
    now_ = now;
    power_sync(now);
    if (po_ && (e.type == SysEvent::Toast || e.type == SysEvent::LowBattery || e.type == SysEvent::UpdateFailed)) {
        po_held_.push_back(e);
        return;
    }
    switch (e.type) {
    case SysEvent::Toast:
        if (e.note == SdNote::Formatted) {
            if (player_)
                player_->clear();
            if (marks_)
                marks_->clear();
            lyrics_offset_changed();
        }
        show_note(e.note, now);
        break;
    case SysEvent::LowBattery:
        toast_.show(now, "low battery", std::to_string(e.capacity) + "%");
        break;
    case SysEvent::UsbDialog:
        usb_pending_ = true;
        usb_settle_at_ = -1;
        break;
    case SysEvent::UsbDialogClose:
        usb_pending_ = false;
        if (usb_dialog_open())
            close_overlay(now);
        if (guard_go_ == GuardGo::UsbAnswer)
            guard_go_ = GuardGo::UsbDac;
        break;
    case SysEvent::ConfirmClose:
        if (confirm_open())
            close_overlay(now);
        break;
    case SysEvent::UpdateReady:
        update_pending_ = true;
        upd_info_ = e.upt;
        break;
    case SysEvent::UpdateFailed: {
        upd_hold_ = false;
        if (board::kUpdateKind == board::UpdateKind::A105Ab && e.update == UpdateNote::Result)
            toast_.show(now, e.upt.title.empty() ? "update failed" : e.upt.title, e.upt.other);
        else if (e.update == UpdateNote::Other)
            toast_.show(now, "update failed", "remove " + e.upt.other);
        else if (e.update == UpdateNote::Missing)
            toast_.show(now, "no update", std::string("put ") + board::kUpdateFile + " on the card");
        else if (e.update == UpdateNote::Bad)
            toast_.show(now, "update failed", std::string(board::kUpdateFile) + " did not check");
        else
            toast_.show(now, "battery under " + std::to_string(update_battery_min()) + "%", "charge or plug in first");
        break;
    }
    }
}

void App::apply_lists(int64_t now)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (lists_ && (!lib || lists_->stamp != lib->head().paths_stamp)) {
        lists_.reset();
        shown_lists_.reset();
        playlists_.set_playlists(nullptr, now);
        hub_.set_playlists(nullptr, now);
    }
    if (!pending_lists_ || pending_ || !(off_ || storage_ || page_settled()))
        return;
    std::shared_ptr<const PlaylistSet> p = std::move(pending_lists_);
    if (!lib || p->stamp != lib->head().paths_stamp)
        return;
    lists_ = std::move(p);
    show_lists(now);
}

const char* App::home_sub(const char* name) const
{
    for (const Item& it : items_)
        if (strcmp(it.name, name) == 0)
            return it.sub;
    return "";
}

void App::lists_sub()
{
    Scope scope(Fit::Std, "home");
    for (Item& it : items_)
        if (strcmp(it.name, "playlists") == 0) {
            it.sub = idx_wait_ ? "" : lists_sub_.c_str();
            it.sub_w64 = fonts_.width64(role::homeSubtitle.style(), it.sub);
        }
    if (faces_warmed_)
        warm_home();
    menu_stale_ = pan_stale_ = true;
    full_ = true;
}

void App::show_lists(int64_t now)
{
    pled_rev_ = pled_.rev();
    shown_lists_ = pled_.merge(lists_);
    if (shown_lists_) {
        size_t n = shown_lists_->lists.size();
        lists_sub_ = n ? std::to_string(n) + (n == 1 ? " playlist" : " playlists") : kListsNone;
        lists_sub();
    }
    hub_.set_playlists(shown_lists_, now);
    if (in_stack(PageId::Playlists))
        playlists_.set_playlists(shown_lists_, now);
    if (in_stack(PageId::List)) {
        list_favs_rev_ = favs_ ? favs_->rev() : 0;
        list_page_.refresh(shown_list(list_page_.source()), now);
    }
}

const Playlist* App::shown_list(const std::string& source) const
{
    if (favs_ && source == favs_->list().source)
        return &favs_->list();
    if (shown_lists_)
        for (const Playlist& p : shown_lists_->lists)
            if (p.source == source)
                return &p;
    return nullptr;
}

bool App::saver_armed() const { return !saver_block(); }

const char* App::saver_block() const
{
    bool charge = prefs().saver_mode == SaverMode::Charge;
    bool usb_wait = !board::kHosted && prefs().usb_mode == UsbMode::Prompt && (usb_pending_ || now_ < usb_settle_at_);
    if (!player_)
        return "player";
    if (!player_->playing() && !phone_.active)
        return "not playing";
    if (prefs().saver_mode == SaverMode::Off)
        return "mode off";
    if (charge && !(sys_ ? sys_->powered() : host_powered_))
        return "not powered";
    if (charge && usb_wait)
        return "usb prompt";
    if (off_after_s() != 0 && last_input_ + (int64_t)off_after_s() * 1000 <= saver_from() + saver_after_ms_)
        return "screen off first";
    if (off_)
        return "screen off";
    if (po_)
        return "power off";
    if (over_ != Over::None)
        return "overlay";
    if (phase_ != Phase::Np)
        return "not now playing";
    if (np_.lyrics_shown())
        return "lyrics view";
    if (storage_)
        return "storage";
    if (saver_.visible(now_))
        return "saver shown";
    if (kbd_.active())
        return "keyboard";
    if (lyrics_hold())
        return "lyrics hold";
    if (code_end(now_) >= 0)
        return "code window";
    if (lock_shown_)
        return "lock";
    if (holds_ != 0)
        return "hold";
    if (seek_dir_ != 0)
        return "seek";
    if (finger_)
        return "finger";
    return nullptr;
}

bool App::np_return_armed() const
{
    bool home = phase_ == Phase::Home && !pan_moving_ && !pan_drag_ && !home_moving(now_);
    bool page = phase_ == Phase::Page && page_idle(top(), now_) && top() != PageId::Rescan &&
                top() != PageId::CompanionPair && !(top() == PageId::Settings && settings_.editing()) &&
                !(top() == PageId::Eq && eq_.editing()) &&
                !(top() == PageId::Bt && (bt_page_.bond_pending() || bt_page_.eq_pane().editing()));
    return (home || page) && np_return_at_ <= last_input_ && np_target() && !in_stack(PageId::UsbDac) && !off_ &&
           !po_ && over_ == Over::None && !over_moving_ && !storage_ && !lock_shown_ && !kbd_.active() &&
           !boot_logo_shown() && !saver_.visible(now_) && !screen_hold(now_) && !usb_pending_ && !update_pending_ &&
           bt_.window == BtWindow::None && holds_ == 0 && seek_dir_ == 0 && !finger_;
}

int64_t App::code_end(int64_t now) const
{
    int64_t end = -1;
    if ((bt_.window == BtWindow::Receiver || bt_.window == BtWindow::Companion) && bt_seconds(bt_, now) > 0)
        end = bt_.window_end;
    if (phase_ == Phase::Page && top() == PageId::SvcLogin && svc_login_.shown(now) == SvcLoginShown::Pending)
        end = std::max(end, svc_login_.login().expires_at);
    return end;
}

bool App::screen_hold(int64_t now) const { return lyrics_hold() || code_end(now) >= 0; }

void App::saver_text()
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track() : kNone;
    std::string title, artist, album;
    if (phone_track_) {
        title = phone_view_.title;
        artist = phone_view_.artist;
        album = phone_view_.album;
    } else if (lib && t < lib->tracks()) {
        const LibTrack& tr = lib->track(t);
        title = lib->str(tr.title);
        artist = lib->str(tr.artist);
        album = tr.album < lib->albums() ? lib->str(lib->album(tr.album).title) : "";
    } else if (remote_track(t)) {
        TrackView v = player_->info(t);
        title = v.title;
        artist = v.artist;
        album = v.album;
    }
#ifndef FD_ALSA
    if (!shot_saver_title_.empty())
        title = shot_saver_title_;
    if (!shot_saver_artist_.empty())
        artist = shot_saver_artist_;
    if (!shot_saver_album_.empty())
        album = shot_saver_album_;
#endif
    saver_.set_track(title, artist, album, phone_track_);
    bool on = false;
    SaverLyrKey key{lyrics_.crc, t, lyrics_.offset_ms, lyr_texts_, on, lyr_hidden_};
    if (!(key == saver_lyr_key_)) {
        saver_lyr_key_ = key;
        std::vector<LrcLine> base;
        if (on) {
            base = lyrics_shift(lyrics_.src, 0);
            if (lyrics_.span && lib && t < lib->tracks())
                base = lyrics_span(base, lib->track(t).begin_ms, lib->track(t).end_ms);
        }
        saver_.set_lyrics(base, lyrics_crc(base, lyrics_.plain), lyr_dir_, lyr_hidden_, on, lyrics_.offset_ms, now_);
    }
    if (player_)
        saver_.set_play(pos_seen_, pos_seen_at_,
                        player_->playing() && !player_->position_held() && !player_->buffering(), now_);
    if (saver_.shown() && saver_.scene_at() != saver_logged_at_) {
        saver_logged_at_ = saver_.scene_at();
        log_info("funeos: saver scene %s at %lld\n", Saver::name(saver_.scene()), (long long)saver_logged_at_);
        saver_run_line(now_);
    }
}

std::string App::clock_text() const
{
    std::tm w{};
    time_t s = (time_t)(wall_ ? wall_() : (int64_t)time(nullptr));
    localtime_r(&s, &w);
    if (prefs().clock == ClockMode::Off || w.tm_year + 1900 < (tok::settings_clockYearMin >> kFxBits))
        return "";
    int h = prefs().clock == ClockMode::H12 ? (w.tm_hour + 11) % 12 + 1 : w.tm_hour;
    return std::to_string(h) + ":" + (w.tm_min < 10 ? "0" : "") + std::to_string(w.tm_min);
}

int64_t App::saver_position() const
{
    if (phone_track_)
        return phone_view_.position_at > 0 ? phone_view_.position_ms(now_) : -1;
    return player_ && !player_->empty() ? player_->position_ms() : -1;
}

const Image* App::saver_art()
{
    if (phone_track_)
        return art_.matches(phone_view_) ? &art_.np : nullptr;
    return player_ ? tiles_.track(player_->track(), std_px(kNpArt)) : nullptr;
}

void App::saver_np(int64_t now)
{
    if (saver_.light_at() < 0)
        np_restart_ = false;
    if (saver_.start_at() < 0 || (saver_.light_at() >= 0 && !np_restart_))
        return;
    bool art = phone_track_ ? phone_view_.img.empty() || art_.matches(phone_view_) : saver_art() != nullptr;
    if (!art && !phone_track_ && player_ && !remote_track(player_->track())) {
        const Image* tile = nullptr;
        uint64_t key = 0;
        art = tiles_.cover(player_->track(), std_px(kNpArt), false, tile, key) == CoverTile::None;
    }
    bool zoom = std::strcmp(tok::motion_npWakeZoom, "zoom") == 0;
    if (np_restart_) {
        if (zoom && (art || now >= saver_.np_zoom() + Saver::legs_first())) {
            np_mask(true);
            np_source(now, true, tok::color_black, true);
        }
        np_restart_ = zoom && !np_whole();
        return;
    }
    if (np_src_at_ != saver_.start_at())
        np_src_ = 0;
    if (art && zoom && !np_whole() && !move_.live() && saver_.key_until() <= now)
        np_source(now, false, tok::color_black, true);
    if ((art && !np_hold_.on && (np_whole() || !zoom)) || now >= saver_.ask_from() + kHoldCapMs)
        saver_.np_ready(now);
}

bool App::saver_np_stale(int64_t now) const
{
    return saver_.np_shown(now) && (np_.dirty() || np_.animating(now) || np_zooming(now));
}

bool App::np_zooming(int64_t now) const
{
    int64_t at = std::max(saver_.np_zoom(), saver_.from_scale() > 0 ? saver_.from_at() : (int64_t)-1);
    return at >= 0 && now < at + ms(tok::motion_npWake) && np_whole() && np_src_at_ == saver_.start_at() &&
           !move_.live() && over_ != Over::Volume && std::strcmp(tok::motion_npWakeZoom, "zoom") == 0;
}

bool App::saver_line(int64_t now)
{
    std::string line = saver_.lyric_line(now);
    np_.set_saver_line(line, !line.empty() && lyric_line_dir(line, saver_.lyric_dir()) == Dir::Rtl);
    return !line.empty();
}

bool App::np_whole() const { return np_src_ >= std::max(1, tok::motion_npSlices >> kFxBits); }

void App::np_source(int64_t now, bool all, uint32_t ground, bool line, bool status)
{
    int n = std::max(1, tok::motion_npSlices >> kFxBits);
    int k = all ? n : std::min(n, np_src_ + std::max(1, tok::motion_npPace >> kFxBits));
    NpParts q;
    q.status = status ? 256 : 0;
    np_src_status_ = status;
    if (line && saver_.lyric_scene()) {
        if (np_src_ == 0)
            saver_line(now);
        q.next = 256;
    }
    np_src_ground_ = ground;
    fonts_.begin_frame(-1);
    uint32_t was = content_gen_;
    int y0 = kPortraitH * np_src_ / n;
    if (np_src_ < k) {
        content_gen_++;
#ifdef FD_BOARD_A105
        content_ver_++;
#endif
    }
    for (; np_src_ < k; np_src_++, np_src_slices_++) {
        Canvas c = layer_canvas(content_);
        Rect band{0, kPortraitH * np_src_ / n, kPortraitW, kPortraitH * (np_src_ + 1) / n};
        np_.render(c, now, false, false, ground, q, band);
    }
    if (content_gen_ != was) {
        LayerRef g;
        g.s = content_.surface();
        g.mask = mask_of(content_);
        g.gen = content_gen_;
        groups_land(backend_.scratch(), g, was, y0, kPortraitH * k / n);
    }
    fonts_.begin_frame(kGlyphCap);
    np_src_at_ = saver_.start_at();
}

void App::vol_behind(int64_t now)
{
    if (!np_behind()) {
        behind_ = -1;
        behind_again_ = false;
        return;
    }
    if (move_.live())
        return;
    int64_t sec = np_sec();
    bool due = np_.redraw_due(now) || sec != behind_sec_;
    if (np_.in_motion(now)) {
        if (behind_ > 0)
            behind_ = 0;
        behind_again_ = false;
        return;
    }
    if (behind_ < 0 && !due)
        return;
    behind_sec_ = sec;
    if (behind_ < 0 && !np_.stale(now)) {
        fonts_.begin_frame(-1);
        Canvas c(layer_[0].surface());
        Rect r = np_.update(c, now);
        fonts_.begin_frame(kGlyphCap);
        if (!r.empty()) {
            layer0_gen_++;
            behind_rows_ += (uint32_t)(r.y1 - r.y0);
            behind_passes_++;
            over_dirty_ = true;
            return;
        }
    }
    if (behind_ < 0)
        behind_ = 0;
    else if (due && behind_ > 0)
        behind_again_ = true;
    int n = std::max(1, tok::motion_npSlices >> kFxBits);
    int k = std::min(n, behind_ + std::max(1, tok::motion_npPace >> kFxBits));
    np_src_ = 0;
    if (behind_ < k) {
        content_gen_++;
#ifdef FD_BOARD_A105
        content_ver_++;
#endif
    }
    fonts_.begin_frame(-1);
    for (; behind_ < k; behind_++) {
        Canvas c = layer_canvas(content_);
        Rect band{0, kPortraitH * behind_ / n, kPortraitW, kPortraitH * (behind_ + 1) / n};
        np_.render(c, now, false, true, tok::color_bg, {}, band);
        behind_rows_ += (uint32_t)(band.y1 - band.y0);
    }
    fonts_.begin_frame(kGlyphCap);
    if (behind_ < n)
        return;
    layer0_gen_++;
    layer_copy(layer_[0], content_);
    behind_passes_++;
    behind_ = behind_again_ ? 0 : -1;
    behind_again_ = false;
    over_dirty_ = true;
}

void App::vol_prep(int64_t now)
{
    if (adj_hud_.shown())
        adj_hud_.step(fonts_, glyphs_);
    if (!player_)
        return;
    const int64_t key[] = {player_->percent(),
                           player_->volume(),
                           player_->volume_step_pct(),
                           (int64_t)player_->track() | (int64_t)player_->remote_rev() << 32,
                           phone_track_,
                           fonts_.faces_ready(),
                           (int64_t)(uintptr_t)player_->library().get()};
    bool moved = !std::equal(std::begin(key), std::end(key), vol_key_);
    auto near = [&] {
        std::copy(std::begin(key), std::end(key), vol_key_);
        vol_.set_near(player_->percent_after(-1), player_->percent_after(1), player_->percent_after(-2),
                      player_->percent_after(2));
    };
    if (vol_.visible(now)) {
        vol_owed_ = true;
        if (moved)
            near();
        vol_.step(fonts_, glyphs_, now);
        return;
    }
    vol_owed_ = vol_owed_ || moved;
    if (!(vol_owed_ || vol_retry_) || off_ || over_ == Over::Volume || !page_settled() || animating(false))
        return;
    vol_owed_ = false;
    near();
    std::string artist, title;
    track_text(artist, title);
    int pct = player_->percent();
    bool faces = fonts_.faces_ready();
    vol_.set_step(player_->volume_step_pct());
    vol_retry_ = !vol_.prepared(pct, artist, title, faces);
    if (!vol_retry_)
        return;
    vol_.prepare(fonts_, glyphs_, pct, phone_track_ ? phone_view_.playing() : player_->playing(), artist, title, now);
    vol_retry_ = !vol_.prepared(pct, artist, title, faces);
}

void App::hud_page(Frame& f, const char* label)
{
    uint16_t first = op_ids(OpFamily::Hud).first;
    f.reset(tok::color_black, label, phase_ == Phase::Home ? -1 : (int)phase_, (int)over_, 0);
    if (Op* o = f.add(OpKind::Quad, first)) {
        o->layer = first;
        o->version = layer0_gen_;
        o->src = kScreen;
    }
}

bool App::vol_track(int64_t now)
{
    if (!player_)
        return false;
    std::string artist, title;
    track_text(artist, title);
    return vol_.set_track(phone_track_ ? phone_view_.playing() : player_->playing(), artist, title, now);
}

static_assert(2 + std::max<int>(VolumeHud::kParts, AdjustHud::kAdjParts) <= op_ids(OpFamily::Hud).count,
              "the overlay parts fit the hud op ids");

void App::vol_frame(Frame& f, int64_t now, bool track)
{
    if (track)
        vol_track(now);
    vol_.tilt_frame(now);
    vol_.step(fonts_, glyphs_, now);
    hud_page(f, "vol");
    vol_.ops(f, now, op_ids(OpFamily::Hud).first);
    vol_.drawn(now);
}

void App::adjust_frame(Frame& f, int64_t now)
{
    adj_hud_.step(fonts_, glyphs_);
    hud_page(f, "adjust");
    adj_hud_.ops(f, now, op_ids(OpFamily::Hud).first);
}

bool App::HudSrc::layer(uint16_t id, LayerRef& r) const
{
    uint16_t first = op_ids(OpFamily::Hud).first;
    if (id == first) {
        r.s = const_cast<App*>(app)->layer_[0].surface();
        r.fmt = LayerFmt::Opaque;
        r.key = tok::color_black;
        r.gen = app->layer0_gen_;
        return true;
    }
    Rect at;
    const uint8_t* mask = nullptr;
    int i = id - first - 2;
    bool got = id >= first + 2 && (adjust ? app->adj_hud_.part(i, r.s, mask, at) : app->vol_.part(i, r.s, mask, at));
    if (!got)
        return false;
    r.mask = mask;
    r.fmt = LayerFmt::Cover;
    r.ox = at.x0;
    r.oy = at.y0;
    r.gen = adjust ? app->adj_hud_.part_version(i) : app->vol_.part_version(i);
    return true;
}

fx App::wake_scale(int band, int64_t now) const
{
    if (std::strcmp(tok::motion_npWakeZoom, "zoom") != 0)
        return kOne;
    bool title = band == NowPlaying::kWakeTitle || band == NowPlaying::kWakeNext;
    bool page = !title && band != NowPlaying::kWakeArt;
    if (wake_.t0 >= 0 && wake_.stage == Saver::Stage::Out) {
        int64_t d = ms(tok::motion_saverFade), e = now - wake_.t0;
        fx k = e <= 0 ? 0 : d <= 0 || e >= d ? kOne : (fx)(e * kOne / d);
        fx s0 = page ? wake_.from_page : wake_.from_scale;
        return s0 - fx_mul(s0 - kOne, k);
    }
    bool waking = wake_.t0 >= 0;
    bool from = !title && (waking ? wake_.from_at >= 0 : saver_.from_scale() > 0);
    int64_t at = from ? (waking ? wake_.from_at : saver_.from_at()) : waking ? wake_.zoom_at : saver_.np_zoom();
    if (at < 0)
        return kOne;
    int64_t d = ms(tok::motion_npWake);
    fx p = now <= at ? 0 : now - at >= d ? kOne : (fx)((now - at) * kOne / d);
    fx s0 = from && page ? (waking ? wake_.from_page : saver_.from_page())
            : from       ? (waking ? wake_.from_scale : saver_.from_scale())
            : title      ? tok::motion_npWakeTitleScale
                         : tok::motion_npWakeScale;
    return s0 - fx_mul(s0 - kOne, curve(Curve::EaseOut, p));
}

int App::wake_alpha(int band, int64_t now) const
{
    Saver::Leg g = band == NowPlaying::kWakeTop     ? Saver::Leg::Back
                   : band == NowPlaying::kWakeRings ? Saver::Leg::Rings
                   : band == NowPlaying::kWakeNext  ? Saver::Leg::Next
                   : band == NowPlaying::kWakeText  ? Saver::Leg::Lines
                                                    : Saver::Leg::Content;
    if (wake_.t0 < 0) {
        Saver::Stage s = saver_.stage(now);
        return s == Saver::Stage::In || s == Saver::Stage::Hold ? Saver::leg(g, now - saver_.np_zoom()) : 0;
    }
    if (wake_.stage == Saver::Stage::In || wake_.stage == Saver::Stage::Hold)
        return Saver::leg(g, now - wake_.zoom_at);
    if (wake_.stage == Saver::Stage::Out) {
        int64_t d = ms(tok::motion_saverFade), up = d > 0 ? (now - wake_.t0) * 256 / d : 256;
        bool title = band == NowPlaying::kWakeTitle || band == NowPlaying::kWakeNext;
        int from = g == Saver::Leg::Back ? wake_.from.back
                   : g == Saver::Leg::Rings ? wake_.from.rings
                   : title                  ? wake_.from.title
                                            : wake_.from.content;
        return (int)std::min<int64_t>(256, from + std::max<int64_t>(up, 0));
    }
    return Saver::leg(g, now - wake_.t0);
}

int64_t App::wake_end() const
{
    int64_t zoom = std::max<int64_t>(ms(tok::motion_npWake), Saver::legs_ms());
    if (wake_.t0 < 0)
        return -1;
    if (wake_.stage == Saver::Stage::In || wake_.stage == Saver::Stage::Hold)
        return std::max(wake_.zoom_at + zoom, wake_.from_at >= 0 ? wake_.from_at + ms(tok::motion_npWake) : -1);
    if (wake_.stage == Saver::Stage::Out)
        return wake_.t0 + ms(tok::motion_saverFade);
    return wake_.t0 + zoom;
}

void App::wake_land()
{
    wake_.t0 = -1;
    np_src_ = 0;
    wake_ground_end(now_);
    full_redraw();
}

void App::wake_ground_end(int64_t now)
{
    bool kept = wake_ground_ && saver_.laid_ground();
    bool blur = saver_.laid_frame() && saver_.laid_frame() != qp_loan_.get();
    int64_t from = kept ? saver_.leg_from(now) : -1;
    bool deferred = np_.backdrop_deferred();
    if (deferred)
        np_.backdrop_from(now);
    if (board::kSaverGroundCut && kept && !np_.backdrop_ref()) {
        std::shared_ptr<const Image> g = wake_sharp_ ? wake_sharp_ : saver_.take_ground();
        uint64_t key = wake_sharp_ ? lay_key_ : ground_laid_;
        bool loan = g && g.get() == qp_loan_.get();
        if (!loan || a1_ || lay_key_ == want_photo()) {
            np_.hand(g, key, blur && !wake_sharp_, from);
            if (gone_at_ >= 0)
                np_.fade_handed(gone_at_);
            loan_shown_ = loan_shown_ || loan;
        }
    } else if (from >= 0 && !deferred) {
        np_.backdrop_from(from);
    }
    if constexpr (board::kSaverGroundCut) {
        std::shared_ptr<const Image> n = new_photo();
        if (a1_ && n && np_.handed() && n.get() != np_.handed_image()) {
            np_.hand_next(n, want_photo(), now);
            a1_ = false;
        } else if (n && !np_.backdrop_ref() && !np_.handed()) {
            np_.hand(n, want_photo(), false, now);
            a1_ = false;
        }
        loan_shown_ = loan_shown_ || (n && n == qp_loan_);
        a1_shown_ = a1_shown_ || (n && n == a1_frame_);
        wake_sharp_.reset();
        wait_wake_ = false;
    }
    saver_.release_ground();
    wake_ground_ = t16_bd_ = false;
}

bool App::wake_input(const Event& e)
{
    if (wake_.t0 < 0)
        return false;
    if (saver_touch_ && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp))
        return false;
    if (press_end(e.kind) || e.pressed() <= wake_.t0)
        return false;
    wake_land();
    return true;
}

bool App::exit_input(const Event& e)
{
    if (!saver_.shown() && saver_.moving(now_) && e.src == Src::Board && e.kind != Ev::TouchMove &&
        e.kind != Ev::TouchUp && !press_end(e.kind) && e.pressed() > saver_.hide_at()) {
        land_saver();
        full_redraw();
    }
    Saver::Stage s = wake_.stage;
    bool held = s == Saver::Stage::In || s == Saver::Stage::Hold || s == Saver::Stage::Out;
    bool eat = !held && e.kind == Ev::TouchDown && e.pressed() < wake_.t0 + ms(tok::input_saverWakeEatMs);
    if (!wake_input(e))
        return false;
    saver_touch_ = saver_touch_ || eat;
    return eat;
}

void App::np_mask(bool on)
{
    if constexpr (!board::kMoveMaskResident) {
        if (on && mask_size(content_) == 0 && !mask_lend()) {
            mask_alloc(content_);
            content_gen_++;
        } else if (!on && !move_.live() && mask_size(content_) != 0) {
            content_mask_drop();
        }
    }
}

bool App::mask_lend()
{
    bool live = saver_.start_at() >= 0 || a1_ || exit_live();
    if (!board::kSaverGroundCut || lent_mask_ || !live || !qp_cold() || !mask_take(content_, qpl_, false))
        return false;
    content_gen_++;
    lent_mask_ = mask_of(content_);
    np_src_ = 0;
    qpb_.ok = false;
    return true;
}

void App::mask_home()
{
    if (!lent_mask_)
        return;
    if (mask_of(content_) == lent_mask_) {
        mask_back(content_, qpl_);
        content_gen_++;
    }
    lent_mask_ = nullptr;
    np_src_ = 0;
}

void App::content_mask_drop()
{
    if (lent_mask_)
        mask_home();
    else
        mask_drop(content_);
    content_gen_++;
}

void App::saver_run_line(int64_t now)
{
    if (saver_run_at_ < 0)
        return;
    uint32_t us = fonts_.ahead_us() - saver_us0_, sync = saver_.sync_rasters() - saver_sync0_,
             tsync = saver_.tile_syncs() - saver_tsync0_, late = saver_.tile_lates() - saver_late0_,
             held = fonts_.ahead_held() - saver_held0_;
    int64_t span = std::max<int64_t>(1, now - saver_run_at_);
    log_info("funeos: saver run %lld ms: worker %u ms, %lld ms/s, sync rasters %u, ui thread tile builds %u, late "
             "tile draws %u, worker asks held %u\n",
             (long long)span, us / 1000, (long long)((int64_t)us / span), sync, tsync, late, held);
    saver_run_mark(now);
}

void App::saver_run_mark(int64_t now)
{
    saver_run_at_ = now;
    saver_us0_ = fonts_.ahead_us();
    saver_sync0_ = saver_.sync_rasters();
    saver_tsync0_ = saver_.tile_syncs();
    saver_late0_ = saver_.tile_lates();
    saver_held0_ = fonts_.ahead_held();
}

bool App::np_mask_due(int64_t now) const
{
    Saver::Stage s = saver_.stage(now);
    bool ilude = saver_.start_at() >= 0 && (s == Saver::Stage::Cut || s == Saver::Stage::In ||
                                            s == Saver::Stage::Hold || s == Saver::Stage::Out);
    return t16_at_ >= 0 || t16_prep_at_ >= 0 || wake_.t0 >= 0 || ilude;
}

uint64_t App::t16_key() const
{
    return (uint64_t)(player_ ? player_->track() : kNone) << 1 | (phone_track_ ? 1 : 0);
}

void App::t16_times(int64_t now)
{
    Rect parts[NowPlaying::kParts];
    np_.part_rects(parts);
    Rect band = parts[NowPlaying::kPartBar].unite(parts[NowPlaying::kPartTimeL]).unite(parts[NowPlaying::kPartTimeR]);
    NpParts q;
    q.back = 0;
    fonts_.begin_frame(-1);
    content_gen_++;
#ifdef FD_BOARD_A105
    content_ver_++;
#endif
    Canvas c = layer_canvas(content_);
    np_.render(c, now, false, false, tok::color_bg, q, band);
    fonts_.begin_frame(kGlyphCap);
}

void App::t16_layer(int64_t now)
{
    np_mask(true);
    t16_layers_++;
    NpParts q;
    q.back = 0;
    fonts_.begin_frame(-1);
    content_gen_++;
#ifdef FD_BOARD_A105
    content_ver_++;
#endif
    Canvas c = layer_canvas(content_);
    np_.render(c, now, false, false, tok::color_bg, q);
    fonts_.begin_frame(kGlyphCap);
    np_src_ = 0;
    np_src_ground_ = tok::color_bg;
    np_ring_render();
    t16_backdrop(now);
}

void App::t16_backdrop(int64_t now)
{
    t16_bd_ = false;
    if (!saver_blur_ground() || ground_fail_ == ground_photo())
        return;
    menu_scratch();
    Canvas b = layer_canvas(layer_[1]);
    np_.draw_backdrop(b, now, kScreen);
    t16_bd_ = true;
    t16_bd_img_ = np_.backdrop_image();
    t16_bd_gen_ = layer1_gen_;
}

bool App::t16_bd_live() const
{
    return t16_bd_ && t16_bd_gen_ == layer1_gen_ && (t16_at_ < 0 || t16_bd_img_ == np_.backdrop_image());
}

void App::np_out_prep(int64_t now)
{
    if (np_out_at_ != saver_.out_at()) {
        np_out_kept_ = np_whole() && np_src_at_ == saver_.start_at();
        np_mask(true);
        np_src_ = 0;
        np_out_at_ = saver_.out_at();
        np_ring_render();
    }
    if (!np_whole())
        np_source(now, false, tok::color_black, true);
}

void App::np_out_layer(int64_t now)
{
    if (np_out_at_ == saver_.out_at() && np_whole())
        return;
    np_mask(true);
    if (np_out_at_ != saver_.out_at()) {
        np_src_ = 0;
        np_ring_render();
    }
    np_source(now, true, tok::color_black, true);
    np_out_at_ = saver_.out_at();
}

namespace {

Xform zoom_xf(fx scale, fx cx, fx cy)
{
    Xform xf = Xform::at(cx - fx_mul(scale, cx), cy - fx_mul(scale, cy));
    xf.scale = scale;
    return xf;
}

}

void App::np_zoom_ops(Frame& f, const NpParts& q, int64_t e)
{
    fx scale = Saver::t16_scale(e), lead = Saver::t16_page(e);
    Rect ar = np_.art_rect();
    fx ax = fx_int(ar.x0 + ar.x1) / 2, ay = fx_int(ar.y0 + ar.y1) / 2;
    Xform art = zoom_xf(scale, fx_int(kPortraitW / 2), ay), page = zoom_xf(lead, ax, ay + to_px(tok::npT16PageDrop));
    if (q.back > 0 && !mv_.np_ring.empty())
        if (Op* o = f.add(OpKind::Quad, kSaverOpRing)) {
            o->layer = kSvRing;
            o->src = mv_.np_ring;
            o->xf = zoom_xf(lead, to_px(tok::npT16BackX), to_px(tok::npT16BackY));
            o->rgb = kWhite;
            o->a = q.back;
            o->rest = lead == kOne && q.back >= 256;
        }
    Rect parts[NowPlaying::kParts];
    np_.part_rects(parts);
    for (int i = 0; i < NowPlaying::kParts; i++) {
        int by = i == NowPlaying::kPartStatus                                ? q.status
                 : i == NowPlaying::kPartTitle || i == NowPlaying::kPartNext   ? q.title
                 : i == NowPlaying::kPartArtist || i == NowPlaying::kPartAlbum ? q.top
                                                                               : 256;
        bool rings = i == NowPlaying::kPartShuffle || i == NowPlaying::kPartRings;
        int a = rings ? q.rings : q.content * by >> 8;
        if (a <= 0 || parts[i].empty())
            continue;
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(kSaverOpPart + i))) {
            o->layer = kSvNp;
            o->src = parts[i];
            o->xf = i == NowPlaying::kPartArt || i == NowPlaying::kPartBar ? art : page;
            o->a = a;
            o->part = true;
            o->join = i == NowPlaying::kPartArt;
        }
    }
}

Xform App::wake_xf(int band, int64_t now) const
{
    if (band == NowPlaying::kWakeTitle || band == NowPlaying::kWakeNext)
        return zoom_xf(wake_scale(band, now), fx_int(px(tok::npWakeTitleX)),
                       fx_int(px(tok::npTitleY + tok::npWakeTitleDrop)));
    Rect ar = np_.art_rect();
    fx ax = fx_int(ar.x0 + ar.x1) / 2, ay = fx_int(ar.y0 + ar.y1) / 2;
    if (band == NowPlaying::kWakeArt)
        return zoom_xf(wake_scale(band, now), fx_int(kPortraitW / 2), ay);
    bool back = wake_.t0 >= 0 ? wake_.stage == Saver::Stage::Out || wake_.from_at >= 0 : saver_.from_scale() > 0;
    fx s = wake_scale(band, back ? now : now + ms(tok::motion_npZoomLead));
    if (band == NowPlaying::kWakeTop)
        return back ? zoom_xf(s, to_px(tok::npT16BackX), to_px(tok::npT16BackY))
                    : zoom_xf(s, to_px(tok::npWakeBackX), to_px(tok::npWakeBackY));
    return back ? zoom_xf(s, ax, ay + to_px(tok::npT16PageDrop))
                : zoom_xf(s, fx_int(kPortraitW / 2), ay + to_px(tok::npWakePageDrop));
}

void App::wake_ops(Frame& f, int64_t now)
{
    Rect bands[NowPlaying::kWakeBands];
    np_.wake_bands(bands);
    for (int b = 0; b < NowPlaying::kWakeBands; b++) {
        int a = wake_alpha(b, now);
        if (a <= 0 || bands[b].empty())
            continue;
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(kSaverOpBand + b))) {
            o->layer = kSvNp;
            o->src = bands[b];
            o->xf = wake_xf(b, now);
            o->a = a;
            o->part = true;
            o->join = b == NowPlaying::kWakeArt;
        }
    }
}

void App::saver_ground_ops(Frame& f, int64_t now, int fv)
{
    if (!saver_.laid_ground())
        return;
    bool pair = saver_.paired(), sharp = (fv >= 0 && !pair) || saver_.ramped();
    int a1 = 0, a2 = 0;
    saver_.pair_a(now, a1, a2, fv);
    if (a1 > 0)
        if (Op* o = f.add(OpKind::Quad, sharp ? kSaverOpBackdrop : kSaverOpGround)) {
            o->layer = sharp ? kSvBackdrop : kSvGround;
            o->src = kScreen;
            o->a = a1;
        }
    if ((pair || sharp) && a2 > 0)
        if (Op* o = f.add(OpKind::Quad, kSaverOpFrame)) {
            o->layer = kSvFrame;
            o->src = kScreen;
            o->a = a2;
        }
}

void App::wake_ground_ops(Frame& f, int64_t now)
{
    if (!wake_ground_ || saver_.ground_a(now) <= 0)
        return;
    if (!wake_.blur || (!saver_.paired() && !t16_bd_ && !wake_sharp_)) {
        saver_ground_ops(f, now);
        return;
    }
    int fv = std::clamp(std::min(wake_.ground_f, 256 - wake_alpha(NowPlaying::kWakeArt, now)), 0, 256);
    saver_ground_ops(f, now, fv);
}

void App::saver_tail(Frame& f, int64_t now)
{
    if (!toast_.visible(now))
        return;
    if (Op* o = f.add(OpKind::Paint, kSaverOpToast)) {
        o->src = toast_.rect();
        o->bounds = toast_.rect();
        o->clip = kNoClip;
    }
}

void App::saver_show(Frame& f, Presenter& p, int64_t now, int64_t at)
{
    saver_src_.at = at;
    toast_drawn_ = toast_.visible(now);
#ifdef FD_ROT
    p.begin_full();
    {
        Canvas c(p.draw_target());
        FrameScratch sc;
        frame_draw(f, c, saver_src_, sc);
    }
    p.present(kScreen);
#else
#ifdef FD_BOARD_A105
    if (gpu_p_ == &p && saver_gpu_ == 0) {
        gpu_src_.owner = &saver_src_;
        GlSrc s;
        bool any = false;
        for (int i = 0; i < f.n && !any; i++)
            any = f.ops[i].kind == OpKind::Quad && gpu_src_.source(f.ops[i], s);
        saver_gpu_ = any ? 1 : 2;
    }
    if (saver_gpu_ == 2) {
        if (gpu_p_ == &p && !gpu_bad_ && p.gpu_up())
            gpu_count(GpuTry::Slot);
        cpu_begin(f, p);
        cpu_draw(f, saver_src_, p, now);
        p.present(kScreen);
        return;
    }
#endif
    FramePrep none;
    if (show_frame(f, saver_src_, p, now, none) == FrameShown::Cpu)
        p.present(kScreen);
#endif
}

bool App::SaverSrc::layer(uint16_t id, LayerRef& r) const
{
    auto image = [&r](const Image* g) {
        if (!g || g->w != kPortraitW || g->h != kPortraitH)
            return false;
        Pix* px = const_cast<Pix*>(g->mem.data());
        if constexpr (std::is_same_v<LiveL, Rot>)
            r.s = Surface{px, g->h, g->w, g->h};
        else
            r.s = Surface{px, g->w, g->w, g->h};
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Opaque;
        return true;
    };
    switch (id) {
    case kSvNp:
        r.s = app->content_.surface();
        r.mask = mask_of(app->content_);
        r.key = app->np_src_ground_;
        r.fmt = LayerFmt::Masked;
        r.gen = app->content_gen_;
        return r.mask && mask_size(app->content_) != 0;
    case kSvRing:
        if (app->mv_.np_ring.empty() || app->np_ring_.buf.pix.empty())
            return false;
        r.s = app->np_ring_.surface();
        r.mask = app->np_ring_.mask.data();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Cover;
        r.ox = app->mv_.np_ring.x0;
        r.oy = app->mv_.np_ring.y0;
        return true;
    case kSvGround:
        r.gen = app->saver_.ground_gen();
        return image(app->saver_.laid_ground());
    case kSvFrame:
        r.gen = app->saver_.ground_gen();
        return image(app->saver_.laid_frame());
    case kSvSaver:
        r.s = app->layer_[1].surface();
        r.mask = mask_of(app->layer_[1]);
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Masked;
        return r.mask != nullptr;
    case kSvBackdrop:
        if constexpr (board::kSaverGroundCut) {
            const Image* g = app->wake_sharp_ ? app->wake_sharp_.get() : app->saver_.ramp_image();
            if (g && image(g)) {
                r.gen = g == app->wake_sharp_.get() ? app->sharp_gen_ : app->saver_.ramp_gen() | 0x80000000u;
                return true;
            }
        }
        if (!app->t16_bd_live())
            return false;
        r.s = app->layer_[1].surface();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Opaque;
        r.gen = app->t16_bd_gen_;
        return true;
    case kSvPage:
        r.s = app->layer_[0].surface();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Opaque;
#ifndef FD_BOARD_A105
        r.gen = app->layer0_gen_;
#endif
        return true;
    default:
        break;
    }
    if (id >= kSvTile && id < kSvTile + kSvTiles) {
        const uint8_t* cov = nullptr;
        int n = id - kSvTile;
        const Image* t = app->saver_.tile_image(n / Saver::kPhases, n % Saver::kPhases, &cov);
        if (!t)
            return false;
        r.s = Surface{const_cast<Pix*>(t->mem.data()), std::is_same_v<LiveL, Rot> ? t->h : t->w, t->w, t->h};
        bool upright = app->saver_.lane_spec(n / Saver::kPhases).angle == 0;
        r.mask = cov;
        r.key = tok::color_bg;
        r.fmt = !cov ? LayerFmt::Opaque : upright ? LayerFmt::Edges : LayerFmt::Masked;
        return true;
    }
    return false;
}

bool App::SaverSrc::paint(const Op& o, Canvas& c) const
{
    if (o.id == kSaverOpToast) {
        app->toast_.draw(c, app->fonts_, at);
        return true;
    }
    return false;
}

void App::saver_np_draw(Canvas& c, const Frame& f, int64_t now)
{
    saver_src_.at = now;
#ifdef FD_ROT
    FrameScratch sc;
    frame_draw(f, c, saver_src_, sc);
#else
    frame_draw(f, c, saver_src_, frame_sc_);
#endif
}

bool App::draw_wake(int64_t now, Presenter& p)
{
    if (wake_.t0 < 0)
        return false;
    if (phase_ != Phase::Np || move_.live() || lock_shown_ || now >= wake_end()) {
        wake_land();
        np_mask(false);
        return false;
    }
    Saver::Stage s = wake_.stage;
    bool held = s == Saver::Stage::In || s == Saver::Stage::Hold || s == Saver::Stage::Out;
    np_mask(true);
    if (!np_whole())
        np_source(now, held || now >= wake_.t0 + Saver::legs_first(), tok::color_bg);
    Frame& f = saver_fr_;
    f.reset(tok::color_bg, "wake", (int)phase_, (int)over_, kFrameFull);
    f.damage = kScreen;
    wake_ground_ops(f, now);
    wake_ops(f, now);
    saver_tail(f, now);
    saver_show(f, p, now, now);
    return true;
}

bool App::saver_np_ops(Frame& f, int64_t now)
{
    Saver::Stage st = saver_.stage(now);
    bool out = st == Saver::Stage::Out, black = st == Saver::Stage::Black;
    if (!black && (!saver_.np_shown(now) || (!out && !np_zooming(now) && !np_rest(now))))
        return false;
    f.reset(saver_.laid_ground() ? tok::color_bg : tok::color_black, black ? "saver-black" : "saver-np", (int)phase_,
            (int)over_, kFrameFull);
    f.damage = kScreen;
    if (out)
        np_out_layer(now);
    saver_ground_ops(f, now);
    if (out)
        np_zoom_ops(f, saver_.np_parts(now), now - saver_.out_at());
    else if (!black)
        wake_ops(f, now);
    return true;
}

bool App::np_rest(int64_t now)
{
    int64_t z = saver_.np_zoom();
    if (move_.live() || over_ == Over::Volume || std::strcmp(tok::motion_npWakeZoom, "zoom") != 0 || z < 0 ||
        now < std::max(z, saver_.from_scale() > 0 ? saver_.from_at() : (int64_t)-1) + ms(tok::motion_npWake))
        return false;
    np_mask(true);
    if (!np_whole() || np_src_at_ != saver_.start_at() || !np_src_status_ || mask_size(content_) == 0 ||
        np_.dirty() || np_.animating(now)) {
        np_src_ = 0;
        np_source(now, true, tok::color_black, true, true);
    }
    return true;
}

bool App::saver_np_frame(int64_t now, Presenter& p)
{
    saver_.step(now);
    Frame& f = saver_fr_;
    if ((saver_.stage(now) == Saver::Stage::Black && !saver_.stale(now, false)) || !saver_np_ops(f, now))
        return false;
    saver_tail(f, now);
    saver_show(f, p, now, now);
    saver_.drew(now);
    return true;
}

void App::np_changed(int64_t now)
{
    if (np_frozen()) {
        np_owed_ = true;
        return;
    }
    if (!np_sync_change()) {
        np_.track_changed(now);
        return;
    }
    np_.sync(now);
    if (now < wake_.t0 + ms(tok::motion_npWakeContentDelay))
        np_src_ = 0;
}

bool App::np_sync_change() const { return wake_.t0 >= 0 || (over_ == Over::Volume && phase_ == Phase::Np); }

void App::show_saver(int64_t now, uint32_t seed)
{
    ground_tick(now, true);
    cancel_touch();
    reset_presses();
    strip_.drop();
    snapshot_page(now, false, false, false);
    fonts_.begin_frame(kGlyphCap);
    saver_text();
    saver_ground_feed(true);
    saver_.set_seed(seed);
    t16_at_ = t16_staged(now) ? now : -1;
    t16_photo_ = ground_photo() != 0;
    saver_.show(now);
    if (t16_at_ >= 0 && t16_prep_at_ >= 0 && t16_prep_key_ == t16_key())
        t16_times(now);
    else if (t16_at_ >= 0)
        t16_layer(now);
    t16_prep_at_ = -1;
    np_restart_ = false;
    saver_run_mark(now);
#ifdef FD_BOARD_A105
    saver_gpu_ = 0;
#endif
}

bool App::t16_staged(int64_t now) const
{
    return phase_ == Phase::Np && var_at_ < 0 && !np_.backdrop_fading(now) && !np_.backdrop_dimmed(now) &&
           std::strcmp(tok::motion_saverFadeForm, "staged") == 0;
}

void App::draw_t16(int64_t now, Presenter& p)
{
    int64_t at = p.show_at(now), e = at - t16_at_;
    NpParts parts = Saver::t16_parts(e);
    bool blur = saver_blur_t16(parts);
    if (t16_bd_ && !t16_bd_live())
        t16_backdrop(now);
    Frame& f = saver_fr_;
    f.reset(tok::color_bg, "t16", (int)phase_, (int)over_, kFrameFull);
    f.damage = kScreen;
    if (blur) {
        if (Op* o = f.add(t16_bd_ ? OpKind::Quad : OpKind::Fill, kSaverOpBackdrop)) {
            o->layer = t16_bd_ ? kSvBackdrop : 0;
            o->src = o->bounds = kScreen;
            o->rgb = tok::color_bg;
        }
        if (parts.ground_a > 0)
            if (Op* o = f.add(parts.ground ? OpKind::Quad : OpKind::Fill, kSaverOpFrame)) {
                o->layer = parts.ground ? kSvFrame : 0;
                o->src = o->bounds = kScreen;
                o->rgb = tok::color_bg;
                o->a = parts.ground_a;
            }
    } else if (saver_.laid_ground()) {
        int a = t16_photo_ ? 256 : 256 - parts.content;
        if (a > 0)
            if (Op* o = f.add(OpKind::Quad, kSaverOpGround)) {
                o->layer = kSvGround;
                o->src = kScreen;
                o->a = a;
            }
    }
    np_zoom_ops(f, parts, e);
    saver_tail(f, now);
    saver_show(f, p, now, at);
}

void App::hide_saver(int64_t now, Hide h)
{
    if (wake_.t0 >= 0)
        wake_land();
    if (!saver_.shown())
        return;
    saver_cover_show(now);
    int64_t t16 = t16_at_;
    bool bd_live = t16_bd_ && t16_bd_gen_ == layer1_gen_;
    t16_at_ = -1;
    t16_bd_ = np_restart_ = false;
    saver_run_line(now);
    saver_run_at_ = -1;
    np_.unidle(now);
    if (h == Hide::Wake && (phase_ != Phase::Np || lock_shown_ || np_.lyrics_mode()))
        h = Hide::Fade;
    Wake w;
    if (h == Hide::Wake) {
        w.t0 = w.zoom_at = now;
        w.stage = saver_.stage(now);
        w.light_at = saver_.light_at();
        w.out_at = saver_.out_at();
        if (t16 >= 0) {
            np_src_ = 0;
            w.stage = Saver::Stage::Out;
            w.from = Saver::t16_parts(now - t16);
            w.from_scale = Saver::t16_scale(now - t16);
            w.from_page = Saver::t16_page(now - t16);
            w.zoom_at = -1;
        } else if (w.stage == Saver::Stage::In || w.stage == Saver::Stage::Hold) {
            w.zoom_at = saver_.np_zoom();
            if (saver_.from_scale() > 0) {
                w.from_scale = saver_.from_scale();
                w.from_page = saver_.from_page();
                w.from_at = saver_.from_at();
            }
            if (np_out_kept_ && np_out_at_ == saver_.out_at() && np_src_at_ == saver_.start_at())
                np_src_ = std::max(1, tok::motion_npSlices >> kFxBits);
            bool kept = np_whole() && np_src_at_ == saver_.start_at();
            int64_t end = std::max(w.zoom_at + std::max<int64_t>(ms(tok::motion_npWake), Saver::legs_ms()),
                                   w.from_at >= 0 ? w.from_at + ms(tok::motion_npWake) : (int64_t)-1);
            if (!kept || (w.stage == Saver::Stage::Hold && now >= end))
                h = Hide::Land;
            if (board::kSaverGroundCut && h == Hide::Land && ground_laid_ && saver_.laid_ground() &&
                !np_.backdrop_ref() && !np_.handed()) {
                const Image* l = saver_.laid_ground();
                bool loan = l == qp_loan_.get();
                int64_t from = saver_.leg_from(now);
                np_.hand(saver_.take_ground(), ground_laid_, false, from);
                loan_shown_ = loan_shown_ || loan;
            }
        } else {
            np_src_ = 0;
            if (w.stage == Saver::Stage::Out) {
                w.from = saver_.np_parts(now);
                w.from_scale = Saver::t16_scale(now - saver_.out_at());
                w.from_page = Saver::t16_page(now - saver_.out_at());
                w.zoom_at = -1;
            }
        }
        if (h == Hide::Wake) {
            bool blur = saver_blur_ground() && ground_fail_ != ground_photo();
            wake_ground_ = board::kSaverGroundCut ? ground_laid_ != 0 && saver_.laid_ground()
                                                  : ground_photo() && saver_ground_latched();
            bool sharp = board::kSaverGroundCut && prefs().saver_blur && wake_ground_ && qp_loan_ && lay_key_ &&
                         lay_key_ == ground_laid_ && saver_.laid_frame() && saver_.laid_frame() != qp_loan_.get();
            w.blur = (!board::kSaverGroundCut && blur && wake_ground_ && saver_.laid_frame()) || sharp;
            wake_sharp_ = sharp ? qp_loan_ : nullptr;
            sharp_gen_ += sharp;
            if (t16 >= 0)
                w.ground_f = 256 - Saver::t16_parts(now - t16).content;
            else if (saver_.paired() || saver_.ramped())
                w.ground_f = saver_.pair_f(now);
            if (w.blur && !saver_.paired() && !wake_sharp_ && bd_live)
                t16_bd_ = true;
            else if (w.blur && !saver_.paired() && !wake_sharp_)
                t16_backdrop(now);
        }
    }
    if (h == Hide::Fade) {
        saver_.hide(now);
        saver_cover_drop();
        np_src_ = 0;
    } else {
        land_saver(h == Hide::Wake && wake_ground_ ? now : -1);
        if (h == Hide::Wake)
            wake_ = w;
    }
    log_info("funeos: saver hide icons %zu of %zu, warm idle %zu, warm queued %d, font copy %d\n", icon_at_,
             icons_.size(), warm_idle_.size(), fonts_.warm_queued(), fonts_.copying());
    if (pair_due_)
        pair_lit_ = now;
    if (h == Hide::Fade)
        snapshot_page(now, false, false, false);
    if (h == Hide::Land) {
        np_src_ = 0;
        full_redraw();
    }
    fonts_.begin_frame(kGlyphCap);
}

void App::saver_cover_drop()
{
    if (cover_shown_ && !bd_want_ && !cover_view()) {
        np_.drop_backdrop();
        cover_shown_ = 0;
    }
}

void App::saver_cover_show(int64_t now)
{
    if (saver_.shown() && cover_want_ && cover_view() && cover_img_ && cover_img_id_ == cover_want_ &&
        cover_shown_ != cover_want_)
        show_cover(cover_img_, cover_want_, now);
}

void App::land_saver(int64_t keep)
{
    if (keep < 0 && wake_.t0 >= 0)
        wake_land();
    saver_cover_show(now_);
    bool was = saver_.visible(now_);
    if (was)
        np_.unidle(now_);
    if (keep >= 0) {
        saver_.land_lanes(keep);
    } else {
        int64_t from = saver_.leg_from(now_);
        if (from >= 0 && ground_photo() && saver_ground_latched())
            np_.backdrop_from(from);
        saver_.land();
        wake_ground_ = false;
    }
    if (was)
        saver_cover_drop();
    if (keep < 0)
        saver_restore();
}

void App::saver_start(int64_t now, bool local)
{
    if constexpr (board::kSaverGroundCut) {
        copy_cancel();
        if (local) {
            start_seq_++;
            start_had_ = ground_laid_ ? ground_laid_ : lay_key_;
            Saver::Stage st = saver_.stage(now);
            bool scene = st == Saver::Stage::Scene || st == Saver::Stage::Whoosh || st == Saver::Stage::Gap;
            if (saver_.shown() && scene && !saver_.cut_pending() && saver_.laid_ground() != saver_.laid_frame())
                cut_own_ = saver_.take_own();
        }
    }
    saver_.track_start(now, board::kSaverGroundCut && local);
    if (saver_.start_at() >= 0 && saver_.light_at() < 0)
        np_src_ = 0;
    if (saver_.start_at() >= 0 && saver_.light_at() >= 0 && saver_.from_at() == now) {
        np_src_ = 0;
        np_restart_ = true;
    }
    if constexpr (board::kSaverGroundCut) {
        if (saver_.start_at() >= 0 || saver_.cut_pending()) {
            saver_drop();
            cover_drop();
            saver_ask_at_ = now + Saver::kAskHoldMs;
            if (!local || !saver_.laid_ground())
                ground_laid_ = 0;
        } else if (!saver_.shown() && (wake_.t0 >= 0 || np_.handed())) {
            np_.promote_next();
            a1_ = true;
            wait_wake_ = local && start_waits_wake(now);
            if (!lent_mask_ && mask_size(content_) != 0 && qp_cold() && mask_take(content_, qpl_, true)) {
                lent_mask_ = mask_of(content_);
                qpb_.ok = false;
            }
            saver_ask_at_ = now + Saver::kAskHoldMs;
        } else if (saver_.shown()) {
            saver_restore();
        }
    }
}

void App::saver_drop()
{
    bool cover = cover_img_ && np_.backdrop_ref() == cover_img_;
    np_.drop_backdrop();
    if (cover) {
        cover_shown_ = 0;
        cover_drop();
    }
    saver_dropped_ = true;
}

void App::saver_restore()
{
    if (saver_ask_at_ <= now_)
        saver_ask_at_ = -1;
    if (!std::exchange(saver_dropped_, false))
        return;
    bd_ask_ = true;
    cover_shown_ = 0;
}

uint64_t App::ground_photo() const
{
    const std::shared_ptr<const Backdrop>& b = np_.backdrop_ref();
    return b && bd_shown_ && b != cover_img_ ? bd_shown_ ^ (uint64_t)bd_shown_crc_ << 32 : 0;
}

bool App::saver_blur_ground() const { return prefs().saver_blur && ground_photo(); }

uint64_t App::shown_photo() const
{
    uint64_t g = ground_photo();
    return g ? g : lay_key_;
}

bool App::loan_consumer() const
{
    if (saver_.shown() || exit_live())
        return true;
    if (phase_ != Phase::Np && phase_ != Phase::NpEnter)
        return false;
    const Image* h = np_.handed_image();
    return a1_ || np_.next_image() || (h && (h == qp_loan_.get() || h == a1_frame_.get()));
}

bool App::start_waits_wake(int64_t now) const
{
    bool scene = wake_.stage == Saver::Stage::Scene || wake_.stage == Saver::Stage::Whoosh ||
                 wake_.stage == Saver::Stage::Gap;
    return wake_.t0 >= 0 && wake_.blur && scene;
}

bool App::photo_held(uint64_t id) const
{
    return id && (lay_key_ == id || a1_key_ == id || np_.handed_key() == id ||
                  (ground_laid_ == id && saver_.laid_ground() && saver_.laid_ground() != qp_loan_.get()));
}

bool App::lay_wanted() const { return want_photo() && !phone_track() && lay_none_ != want_photo(); }

std::shared_ptr<Image> App::loan_new()
{
    auto img = std::make_shared<Image>();
    img->w = kPortraitW;
    img->h = kPortraitH;
    if (qp_loan_)
        pix_move(qp_loan_->mem, img->mem);
    else
        pix_move(pix_of(qpl_), img->mem);
    qp_loan_ = img;
    qpb_.ok = false;
    lay_key_ = loan_cover_ = 0;
    loan_shown_ = false;
    return img;
}

std::shared_ptr<const Image> App::new_photo() const
{
    uint64_t want = want_photo();
    if (want && a1_key_ == want && a1_frame_)
        return a1_frame_;
    if (want && lay_key_ == want && qp_loan_)
        return qp_loan_;
    return nullptr;
}

bool App::qp_cold() const { return qp_stale() || qp_miss(!qp_front_) != nullptr; }

const void* App::qp_pix_data()
{
    return qp_loan_ ? (const void*)qp_loan_->mem.data() : (const void*)pix_of(qpl_).data();
}

const void* App::content_mask_data() { return mask_of(content_); }

bool App::qp_back()
{
    if constexpr (!board::kSaverGroundCut) {
        return true;
    } else {
        bool live = exit_live();
        bool np = phase_ == Phase::Np || phase_ == Phase::NpEnter || phase_ == Phase::NpExit;
        const Image* l = qp_loan_.get();
        if (l && !np && (np_.handed_image() == l || np_.next_image() == l))
            np_.drop_handed();
        if (l && !live && !saver_.visible(now_) && (saver_.laid_frame() == l || saver_.ramp_image() == l))
            saver_.release_ground();
        if (!live)
            wake_sharp_.reset();
        if (qp_loan_) {
            if (copy_src_ == qp_loan_ || copy_dst_ == qp_loan_ || qp_loan_.use_count() > 1 ||
                (bd_src_ && bd_src_->lay_busy(l)))
                return false;
            pix_move(qp_loan_->mem, pix_of(qpl_));
            qp_loan_.reset();
            lay_key_ = loan_cover_ = 0;
            loan_shown_ = false;
            qpb_.ok = false;
        }
        if (lent_mask_ && phase_ == Phase::Home && !move_.live() && !saver_.visible(now_) && !np_mask_due(now_))
            mask_home();
        return !lent_mask_;
    }
}

void App::copy_cancel()
{
    if (copy_dst_ && copy_dst_ == qp_loan_)
        lay_key_ = 0;
    copy_own_.reset();
    copy_src_.reset();
    copy_bd_.reset();
    copy_dst_.reset();
    copy_band_ = -1;
    copy_key_ = 0;
}

void App::copy_tick(int64_t now)
{
    int n = std::max(1, tok::motion_npSlices >> kFxBits);
    size_t px = (size_t)kPortraitW * kPortraitH;
    if (copy_dst_ && copy_bd_ && copy_band_ >= 0) {
        size_t a = px * copy_band_ / n, b = px * (copy_band_ + 1) / n;
        if (copy_bd_->mem.size() == px)
            std::copy(copy_bd_->mem.data() + a, copy_bd_->mem.data() + b, copy_dst_->mem.data() + a);
        else
            std::fill(copy_dst_->mem.data() + a, copy_dst_->mem.data() + b, LiveF::pack(tok::color_bg));
        if (++copy_band_ < n)
            return;
        uint64_t key = copy_key_;
        copy_cancel();
        lay_key_ = key;
        return;
    }
    if (copy_own_ && copy_src_ && copy_band_ >= 0) {
        size_t a = px * copy_band_ / n, b = px * (copy_band_ + 1) / n;
        std::copy(copy_src_->mem.data() + a, copy_src_->mem.data() + b, copy_own_->mem.data() + a);
        if (++copy_band_ < n)
            return;
        std::unique_ptr<Image> own = std::move(copy_own_);
        uint64_t key = copy_key_;
        copy_cancel();
        if (saver_.laid_frame() != qp_loan_.get())
            return;
        saver_.own_ground(std::move(own));
        ground_laid_ = key;
        lay_key_ = 0;
        qp_back();
        return;
    }
    bool due = !prefs().saver_blur && qp_loan_ && lay_key_ && saver_.shown() &&
               saver_.laid_frame() == qp_loan_.get() && saver_ask_at_ <= now && now >= photo_at_;
    if (!due || copy_own_)
        return;
    if (!cover_room(now, "ground copy", lay_key_, (long)((px * sizeof(Pix)) >> 10), nullptr)) {
        photo_ms_ = std::min(photo_ms_ * 2, kAheadBackoffMs);
        photo_at_ = now + photo_ms_;
        return;
    }
    photo_ms_ = kAheadReadMs;
    copy_own_ = screen_frame();
    copy_src_ = qp_loan_;
    copy_key_ = lay_key_;
    copy_band_ = 0;
}

void App::lay_take(LayDone& d, int64_t now)
{
    uint64_t id = d.key ^ (uint64_t)d.crc << 32;
    bool loan = d.dst && d.dst == qp_loan_;
    if (d.dst.get() == lay_dst_)
        lay_dst_ = nullptr;
    if (!want_photo() && id && id == cover_lay_want()) {
        if (d.ok && loan) {
            loan_cover_ = id;
            ground_laid_ = 0;
            photo_ms_ = kAheadReadMs;
        } else if (d.held) {
            photo_ms_ = std::min(photo_ms_ * 2, kAheadBackoffMs);
            photo_at_ = now + photo_ms_;
        } else if (!d.ok && !d.cancelled) {
            cover_lay_none_ = id;
        }
        return;
    }
    if (!d.ok) {
        if (!d.held && !d.cancelled && id == want_photo())
            lay_none_ = id;
        if (d.held) {
            photo_ms_ = std::min(photo_ms_ * 2, kAheadBackoffMs);
            photo_at_ = now + photo_ms_;
        }
        return;
    }
    if (id != want_photo()) {
        if (!loan && d.dst == a1_frame_ && a1_key_ != want_photo())
            a1_key_ = 0;
        return;
    }
    photo_ms_ = kAheadReadMs;
    if (loan) {
        lay_key_ = id;
    } else {
        a1_frame_ = d.dst;
        a1_key_ = id;
    }
    std::shared_ptr<const Image> img = d.dst;
    if (exit_live())
        return;
    if (saver_.shown()) {
        ground_laid_ = id;
        return;
    }
    if (phase_ == Phase::Np && a1_ && np_.handed()) {
        np_.hand_next(img, id, now);
        a1_ = false;
    } else if (phase_ == Phase::Np && !np_.backdrop_ref() && !np_.handed()) {
        np_.hand(img, id, false, now);
        a1_ = false;
    } else if (!loan) {
        a1_frame_.reset();
        a1_key_ = 0;
        return;
    } else {
        return;
    }
    loan_shown_ = loan_shown_ || loan;
    a1_shown_ = a1_shown_ || !loan;
}

void App::lay_ask(int64_t now)
{
    uint64_t want = want_photo(), cover = want ? 0 : cover_lay_want();
    bool consumer = loan_consumer();
    if (lay_dst_ && (!consumer || lay_for_ != (want ? want : cover))) {
        bd_src_->lay(LayAsk{});
        return;
    }
    if (cover) {
        cover_lay(now, cover);
        return;
    }
    if (lay_dst_ || !want || !consumer || bd_hold_ || phone_track() || lay_none_ == want || wait_wake_ ||
        photo_held(want) || copy_dst_ || copy_own_ || now < photo_at_ || (np_.backdrop_ref() && ground_current()))
        return;
    bool free = qp_loan_ ? qp_loan_.use_count() == 1 && !bd_src_->lay_busy(qp_loan_.get())
                         : pix_of(qpl_).size() == (size_t)kPortraitW * kPortraitH;
    std::shared_ptr<Image> dst;
    if (free) {
        if (!cover_room(now, "lay", want, lay_need_kb(), nullptr)) {
            photo_ms_ = std::min(photo_ms_ * 2, kAheadBackoffMs);
            photo_at_ = now + photo_ms_;
            return;
        }
        dst = loan_new();
    } else if (a1_) {
        bool reuse = a1_frame_ && a1_frame_.use_count() == 1 && a1_key_ != want;
        long frame = (long)(((size_t)kPortraitW * kPortraitH * sizeof(Pix)) >> 10);
        long need = reuse ? lay_need_kb() : lay_need_kb() + frame;
        if (!cover_room(now, "lay", want, need, nullptr)) {
            photo_ms_ = std::min(photo_ms_ * 2, kAheadBackoffMs);
            photo_at_ = now + photo_ms_;
            return;
        }
        if (!reuse)
            a1_frame_ = std::shared_ptr<Image>(screen_frame());
        a1_key_ = 0;
        a1_shown_ = false;
        dst = a1_frame_;
    } else {
        return;
    }
    LayAsk a;
    a.key = bd_want_;
    a.crc = bd_crc_;
    a.dst = dst;
    a.shade = NowPlaying::backdrop_shade();
    a.bg = tok::color_bg;
    a.need = lay_need_kb();
    lay_dst_ = dst.get();
    lay_for_ = want;
    bd_src_->lay(std::move(a));
}

uint64_t App::cover_lay_want()
{
    if (!board::kSaverGroundCut || !saver_.shown() || saver_ask_at_ <= now_ || bd_want_ || !player_ ||
        phone_track() || np_.backdrop_ref() || (saver_.start_at() < 0 && !saver_.cut_pending()))
        return 0;
    const Image* tile = nullptr;
    uint64_t key = 0;
    if (tiles_.cover(player_->track(), std_px(tok::npArt), true, tile, key) != CoverTile::Ready)
        return 0;
    if (tile != cover_tile_ || key != cover_key_) {
        cover_tile_ = tile;
        cover_key_ = key;
        uint64_t c = crc32(tile->mem.data(), tile->mem.size() * sizeof(Pix));
        cover_pic_ = c << 32 | (uint32_t)tile->w << 16 | (uint32_t)tile->h;
    }
    return cover_pic_;
}

void App::cover_lay(int64_t now, uint64_t id)
{
    if (lay_dst_ || loan_cover_ == id || cover_lay_none_ == id || bd_hold_ || copy_dst_ || copy_own_ ||
        now < photo_at_)
        return;
    const Image* t = cover_tile_;
    size_t n = (size_t)t->w * t->h, px = (size_t)kPortraitW * kPortraitH;
    bool free = qp_loan_ ? qp_loan_.use_count() == 1 && !bd_src_->lay_busy(qp_loan_.get()) : pix_of(qpl_).size() == px;
    if (!free || t->w <= 0 || t->h <= 0 || t->mem.size() != n || n > px)
        return;
    if (!cover_room(now, "lay", id, lay_cover_kb(), nullptr)) {
        photo_ms_ = std::min(photo_ms_ * 2, kAheadBackoffMs);
        photo_at_ = now + photo_ms_;
        return;
    }
    if (cover_lay_want() != id || cover_tile_ != t)
        return;
    std::shared_ptr<Image> dst = loan_new();
    std::copy(t->mem.begin(), t->mem.end(), dst->mem.end() - (std::ptrdiff_t)n);
    LayAsk a;
    a.key = id;
    a.dst = dst;
    a.shade = NowPlaying::backdrop_shade();
    a.bg = tok::color_bg;
    a.need = lay_cover_kb();
    a.tw = t->w;
    a.th = t->h;
    lay_dst_ = dst.get();
    lay_for_ = id;
    bd_src_->lay(std::move(a));
    LayDone d;
    while (bd_src_->take_lay(d)) {
        lay_take(d, now);
        d = LayDone{};
    }
}

void App::lay_tick(int64_t now)
{
    bool cut = saver_.cut_pending();
    if (cut_was_ && !cut)
        photo_at_ = 0;
    cut_was_ = cut;
    if (lay_none_ && lay_none_ != want_photo())
        lay_none_ = 0;
    if (cover_lay_none_ && cover_lay_none_ != cover_lay_want())
        cover_lay_none_ = 0;
    if (start_seq_ != start_done_ && !bd_hold_) {
        start_done_ = start_seq_;
        uint64_t want = want_photo();
        const Image* own = cut_own_ ? cut_own_.get() : saver_.cut_pending() ? saver_.laid_ground() : nullptr;
        bool loan = !qp_loan_ || (qp_loan_.use_count() == 1 && !bd_src_->lay_busy(qp_loan_.get()));
        if (saver_.shown() && !a1_ && want && want == start_had_ && lay_key_ != want && own &&
            own != saver_.laid_frame() && loan) {
            std::shared_ptr<Image> dst = loan_new();
            std::copy(own->mem.begin(), own->mem.end(), dst->mem.begin());
            lay_key_ = want;
            ground_laid_ = want;
        }
        cut_own_.reset();
    }
    LayDone d;
    while (bd_src_->take_lay(d)) {
        lay_take(d, now);
        d = LayDone{};
    }
    lay_ask(now);
    if (qp_loan_ && loan_shown_ && qp_loan_.use_count() == 1 && !loan_consumer()) {
        lay_key_ = 0;
        loan_shown_ = false;
    }
    if (a1_ && !exit_live()) {
        uint64_t want = want_photo();
        bool np = phase_ == Phase::Np || phase_ == Phase::NpEnter;
        if (!np || !np_.handed() || !want || np_.handed_key() == want || (np_.backdrop_ref() && ground_current()))
            a1_ = false;
    }
    if (a1_frame_ && (a1_shown_ || !a1_) && a1_frame_.use_count() == 1 && lay_dst_ != a1_frame_.get()) {
        a1_frame_.reset();
        a1_key_ = 0;
        a1_shown_ = false;
    }
}

bool App::ground_soon(int64_t now) const
{
    bool charge = prefs().saver_mode == SaverMode::Charge;
    return player_ && (player_->playing() || phone_.active) && prefs().saver_mode != SaverMode::Off &&
           (!charge || (sys_ && sys_->powered())) && !off_ && !po_ && !storage_ && !lock_shown_ &&
           phase_ == Phase::Np && now >= saver_from() + saver_after_ms_ - kSaverGroundLeadMs;
}

void App::ground_tick(int64_t now, bool show)
{
    if (!bd_src_)
        return;
    bool at_show = saver_.shown() || show, live = at_show || prefs().saver_mode != SaverMode::Off;
    bool on = board::kSaverGroundCut ? prefs().saver_blur && shown_photo() : saver_blur_ground();
    uint64_t id = !on || !live ? 0 : board::kSaverGroundCut ? shown_photo() : ground_photo();
    bool kept = board::kSaverGroundCut && (np_.handed() || (exit_live() && wake_ground_ && saver_.laid_ground()));
    bool cut = !id && (saver_dropped_ || kept) && !np_.backdrop_ref() && prefs().saver_blur && prefs().artist_photo &&
               live;
    if (id != ground_for_) {
        if (!cut) {
            ground_for_ = id;
            ground_held_ = ground_fail_ = 0;
            ground_wait_ms_ = kAheadReadMs;
        }
        if (ground_asked_) {
            ground_asked_ = 0;
            bd_src_->ground(GroundAsk{});
        }
    }
    if (ground_id_ != id) {
        ground_keep_.reset();
        ground_ref_.reset();
        ground_id_ = 0;
    }
    if (!id)
        return;
    bool soon = ground_soon(now);
    if (board::kSaverGroundCut && ground_keep_ && (saver_.latched_frame(ground_keep_) || (!at_show && !soon)))
        ground_keep_.reset();
    if (ground_held_ && (now - ground_held_at_ >= ground_wait_ms_ ||
                         (board::kSaverGroundCut && ground_held_lead_ && at_show)))
        ground_held_ = 0;
    bool have = ground_id_ && !ground_ref_.expired();
    if (!have && id != ground_asked_ && id != ground_fail_ && !ground_held_ && (at_show || soon) &&
        (!board::kSaverGroundCut || saver_ask_at_ <= now)) {
        long need = ground_need_kb(kPortraitW, kPortraitH, true);
        if (!cover_room(now, "ground", id, need, nullptr)) {
            ground_held_ = id;
            ground_held_at_ = now;
            ground_held_lead_ = !at_show;
            ground_wait_ms_ = std::min(ground_wait_ms_ * 2, kAheadBackoffMs);
        } else {
            GroundAsk a;
            a.id = id;
            a.src = board::kSaverGroundCut ? nullptr : np_.backdrop_ref();
            a.shade = NowPlaying::backdrop_shade();
            a.bg = tok::color_bg;
            a.need = need;
            if constexpr (board::kBackdropRows) {
                bool want = id == want_photo();
                a.key = want ? bd_want_ : bd_shown_;
                a.crc = want ? bd_crc_ : bd_shown_crc_;
            }
            ground_asked_ = id;
            bd_src_->ground(std::move(a));
        }
    }
    GroundDone d;
    if (!ground_asked_ || !bd_src_->take_ground(d) || !d.id || d.id != ground_asked_)
        return;
    ground_asked_ = 0;
    if (d.id != id || (board::kSaverGroundCut && !at_show && !soon))
        return;
    if (d.ok) {
        ground_keep_ = std::move(d.frame);
        ground_ref_ = ground_keep_;
        ground_id_ = d.id;
    } else if (d.held) {
        ground_held_ = d.id;
        ground_held_at_ = now;
        ground_held_lead_ = !at_show;
        ground_wait_ms_ = std::min(ground_wait_ms_ * 2, kAheadBackoffMs);
    } else {
        ground_fail_ = d.id;
    }
}

void App::saver_ground_feed(bool show)
{
    if constexpr (board::kSaverGroundCut) {
        Saver::Stage st = saver_.stage(now_);
        bool ilude = saver_.start_at() >= 0 && st != Saver::Stage::Black && st != Saver::Stage::Scene &&
                     st != Saver::Stage::Whoosh && st != Saver::Stage::Gap;
        uint64_t sh = shown_photo(), want = want_photo();
        std::shared_ptr<const Image> f =
            prefs().saver_blur && sh && ground_id_ == sh && ground_fail_ != sh ? ground_ref_.lock() : nullptr;
        if (f && !ilude) {
            if (!(t16_at_ >= 0 && saver_.moving(now_) && !saver_.latched_frame(f)))
                saver_.set_ground_frame(f);
            return;
        }
        if (qp_loan_ && want && lay_key_ == want && !copy_own_ && !bd_hold_ && !phone_track()) {
            saver_.set_ground_frame(qp_loan_);
            loan_shown_ = true;
            return;
        }
        if (qp_loan_ && loan_cover_ && loan_cover_ == cover_lay_want()) {
            saver_.set_ground_frame(qp_loan_);
            return;
        }
        if (want && !phone_track() && ground_laid_ == want && saver_.laid_ground() && cover_img_ &&
            np_.backdrop_ref() == cover_img_)
            return;
        if (saver_dropped_ && !np_.backdrop_ref())
            return;
    }
    bool stale = saver_.start_at() >= 0 && !ground_current();
    if (!saver_blur_ground() || ground_fail_ == ground_photo()) {
        saver_photo(stale);
        return;
    }
    std::shared_ptr<const Image> f = !stale && ground_id_ == ground_photo() ? ground_ref_.lock() : nullptr;
    if (!board::kSaverGroundCut && saver_.start_at() >= 0 && !saver_.laid_frame() &&
        (!f || saver_.stage(now_) != Saver::Stage::Black))
        saver_photo(stale);
    else if (f && !(t16_at_ >= 0 && saver_.moving(now_) && !saver_.latched_frame(f)))
        saver_.set_ground_frame(f);
    else if (!f && (show || stale))
        saver_.set_ground_frame(nullptr);
}

bool App::ground_current() const
{
    const std::shared_ptr<const Backdrop>& b = np_.backdrop_ref();
    if (!b || bd_hold_ || !player_ || bd_track_ != player_->track())
        return false;
    if (b == cover_img_)
        return cover_shown_ && cover_shown_ == cover_want_;
    return bd_shown_ == bd_want_ && bd_shown_crc_ == bd_crc_;
}

bool App::saver_ground_latched() const
{
    std::shared_ptr<const Image> f = ground_id_ && ground_id_ == ground_photo() ? ground_ref_.lock() : nullptr;
    return saver_.latched(np_.backdrop_ref()) || (f && saver_.latched_frame(f));
}

bool App::saver_blur_t16(NpParts& parts) const
{
    if (!saver_blur_ground() || ground_fail_ == ground_photo())
        return false;
    parts.ground_a = 256 - parts.content;
    parts.ground = saver_.laid_frame();
    return true;
}

bool App::saver_event(const Event& e, int64_t now)
{
    if (saver_touch_ && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp)) {
        if (e.kind == Ev::TouchUp)
            saver_touch_ = false;
        return true;
    }
    if (saver_.shown() && over_ == Over::Volume && e.kind == Ev::TouchDown) {
        vol_.dismiss();
        over_ = Over::None;
        full_redraw();
    }
    if (!saver_.shown() || over_ != Over::None)
        return false;
    switch (e.kind) {
    case Ev::TouchDown:
        saver_touch_ = true;
        hide_saver(now, Hide::Wake);
        return true;
    case Ev::KnobCw:
    case Ev::KnobCcw:
    case Ev::VolUp:
    case Ev::VolDown:
        if ((board::kPrevNextVol && phase_ != Phase::Np && (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw)) ||
            (*board::kInputPad && (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw))) {
            hide_saver(now, Hide::Fade);
            return true;
        }
        if (player_)
            player_->step_volume(vol_dir(e.kind), now);
        open_volume(now);
        return true;
    case Ev::Prev:
    case Ev::Next:
        return saver_skip(e, now);
    case Ev::PlayDouble:
        hide_saver(now, phase_ == Phase::Np ? Hide::Wake : Hide::Land);
        return phase_ == Phase::Np;
    case Ev::PowerTap:
    case Ev::PowerHold:
    case Ev::PowerHoldShort:
        hide_saver(now, Hide::Fade);
        return false;
    case Ev::Play:
    case Ev::PlayHold:
    case Ev::PrevHoldEnd:
    case Ev::NextHoldEnd:
    case Ev::RemoteRew:
    case Ev::RemoteFf:
    case Ev::RemoteRewEnd:
    case Ev::RemoteFfEnd:
        hide_saver(now, Hide::Wake);
        return false;
    default:
        hide_saver(now, Hide::Wake);
        return true;
    }
}

bool App::saver_skip(const Event& e, int64_t now)
{
    bool phone = phone_key(e), local = !phone && !dac_held();
    if (phone || local) {
        saver_.skip(now, ms(tok::motion_saverKeyWindow));
        if constexpr (board::kSaverGroundCut) {
            saver_drop();
            saver_ask_at_ = now + ms(tok::motion_saverWhoosh) + Saver::kAskHoldMs;
        }
    }
    if (local)
        transport(e, now);
    return true;
}

void App::saver_frame(Canvas& c, int64_t now, Rect r)
{
    if (!saver_.np_shown(now)) {
        saver_.render(c, now, r);
        return;
    }
    saver_.step(now);
    if (saver_np_ops(saver_fr_, now)) {
        saver_np_draw(c, saver_fr_, now);
    } else {
        saver_line(now);
        NpParts q = saver_.np_parts(now);
        q.ground = saver_.laid_ground();
        q.ground_a = q.ground ? saver_.ground_a(now) : 0;
        np_.render(c, now, false, false, q.ground ? tok::color_bg : tok::color_black, q);
    }
    saver_.drew(now);
}

void App::draw_saver(int64_t now, Presenter& p)
{
    gpu_cpu_tick();
    if (t16_at_ >= 0 && now - t16_at_ >= ms(tok::motion_saverFade)) {
        t16_at_ = -1;
        t16_bd_ = false;
        np_mask(false);
    }
    if (saver_.moving(now)) {
        if (saver_.shown() && t16_at_ >= 0) {
            draw_t16(now, p);
            return;
        }
        {
            prof::Scope pl(prof::Layer1);
            fonts_.begin_frame(-1);
            menu_scratch();
            Canvas lc = layer_canvas(layer_[1]);
            saver_frame(lc, now, kScreen);
            saver_.invalidate();
            fonts_.begin_frame(kGlyphCap);
        }
        if constexpr (board::kMipPan)
            if (saver_.shown()) {
                Frame& f = saver_fr_;
                f.reset(tok::color_bg, "t16page", (int)phase_, (int)over_, kFrameFull);
                f.damage = kScreen;
                if (Op* o = f.add(OpKind::Quad, kSaverOpPage)) {
                    o->layer = kSvPage;
                    o->src = kScreen;
                    o->xf = zoom_xf(Saver::t16_scale(p.show_at(now) - saver_.shown_at()), fx_int(kPortraitW / 2),
                                    fx_int(kPortraitH / 2));
                    o->blend = Blend::Copy;
                    o->rgb = tok::color_bg;
                    o->part = true;
                }
                if (Op* o = f.add(OpKind::Quad, kSaverOpLayer)) {
                    o->layer = kSvSaver;
                    o->src = kScreen;
                    o->a = alpha256(saver_.progress(now));
                }
                saver_tail(f, now);
                saver_show(f, p, now, now);
                return;
            }
        p.begin_full();
        Surface dst = p.draw_target();
        scrim(layer_[0].surface(), dst, tok::color_bg, 0);
        blend_shifted(layer_[1].surface(), dst, kScreen, 0, alpha256(saver_.progress(now)));
        toast_drawn_ = toast_.visible(now);
        if (toast_drawn_) {
            Canvas c(dst);
            toast_.draw(c, fonts_, now);
        }
        p.present(kScreen);
        if (!saver_.shown() && !saver_.moving(now)) {
            saver_.release();
            full_redraw();
        }
        return;
    }
    if (saver_np_frame(now, p))
        return;
    if (!np_mask_due(now))
        np_mask(false);
    bool toast = toast_.moving(now) || toast_drawn_ != toast_.visible(now);
    Rect r = toast || saver_np_stale(now) ? kScreen : saver_.damage(now);
    if (r.empty())
        return;
    if (r.y0 == 0 && r.y1 == kPortraitH)
        p.begin_full();
    else
        p.begin_cover(r);
    Canvas c(p.draw_target());
    saver_frame(c, now, r);
    toast_drawn_ = toast_.visible(now);
    if (toast_drawn_) {
        c.set_clip(r);
        toast_.draw(c, fonts_, now);
    }
    p.present(r);
}

void App::lock_show(int64_t now)
{
    if (over_ == Over::Keyboard) {
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
    }
    lock_armed_ = false;
    lock_shown_ = lock_sheet_ = lock_under_ = true;
    lock_text();
    lock_.set_ground(np_.backdrop_ref());
    lock_.show(now);
    lock_sig_ = lock_sig();
    lock_gen_ = lock_gen();
}

void App::lock_hide()
{
    lock_shown_ = false;
    lock_armed_ = true;
    lock_.rest();
    saver_cover_drop();
}

void App::lock_end()
{
    lock_shown_ = lock_armed_ = false;
    lock_.rest();
    menu_stale_ = peek_stale_ = true;
    saver_cover_drop();
    full_redraw();
}

void App::lock_text()
{
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track() : kNone;
    if (phone_track_) {
        lock_.set_track(kNone, phone_view_.title, phone_view_.artist, "from " + phone_view_.name, true);
    } else if (lib && t < lib->tracks()) {
        const LibTrack& tr = lib->track(t);
        lock_.set_track(t, lib->str(tr.title), lib->str(tr.artist),
                        tr.album < lib->albums() ? lib->str(lib->album(tr.album).title) : "", false);
    } else if (remote_track(t)) {
        TrackView v = player_->info(t);
        lock_.set_track(kNone, v.title, v.artist, v.album, false);
    } else {
        lock_.set_track(kNone, "", "", "", false);
    }
    std::string line;
    if (!phone_track_ && lib && t == lyrics_.track && !lyrics_.pending && !lyr_hidden_ && !lyrics_.lines.empty()) {
        int i = lrc_at(lyrics_.lines, player_->position_ms());
        if (i >= 0)
            line = lyrics_.lines[(size_t)i].text;
    }
    lock_.set_lyric(line, lyric_line_dir(line, lyr_dir_), lyr_dir_ == Dir::Rtl, now_);
    lock_.set_clock(clock_text());
}

uint64_t App::lock_sig() const
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix((uint64_t)phase_);
    mix(qp_front_);
    for (const StackEntry& e : stack_)
        mix((uint64_t)e.id + 1);
    return h;
}

uint64_t App::lock_gen() const
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(full_gen_);
    mix(player_ ? player_->track() : kNone);
    mix(np_.lyrics_shown());
    mix(phone_track_ ? (uint64_t)lock_.text_gen() + 1 : 0);
    return h;
}

void App::lock_check()
{
    uint64_t s = lock_sig(), g = lock_gen();
    if (s != lock_sig_)
        lock_sheet_ = lock_under_ = true;
    if (g != lock_gen_)
        lock_under_ = true;
    lock_sig_ = s;
    lock_gen_ = g;
}

bool App::lock_keeps() const
{
    if (over_ == Over::Guard)
        return true;
    if (over_ != Over::Dialog)
        return false;
    switch (dialog_) {
    case DialogKind::Power:
    case DialogKind::Usb:
    case DialogKind::Leave:
    case DialogKind::Update:
    case DialogKind::PairCode:
    case DialogKind::ImportSettings:
    case DialogKind::SvcKeys:
    case DialogKind::AppAsk:
#ifdef FD_BOARD_A105
    case DialogKind::BootAndroid:
#endif
        return true;
    default:
        return false;
    }
}

void App::lock_drop(int64_t now)
{
    if (over_ == Over::PullDown) {
        pull_.dismiss();
    } else if (over_ == Over::Adjust) {
        adj_ = Adj::None;
        adj_hud_.drop();
    } else if (over_ == Over::Jump) {
        jump_.stop_scroll();
    } else if (over_ == Over::Dialog) {
        dialog_cancel(now);
    }
    over_ = Over::None;
    over_moving_ = over_closing_ = rise_tag_ = false;
    full_redraw();
    motion_end(now);
}

void App::render_page_under(int64_t now)
{
    snapshot_state(now);
    {
        prof::Scope pl(prof::Layer0);
        layer0_gen_++;
        render_snapshot(layer_[0].surface(), now, false, false, true, true);
    }
    fonts_.begin_frame(kGlyphCap);
    lock_under_ = false;
    lock_unders_++;
    lock_sig_ = lock_sig();
    lock_gen_ = lock_gen();
}

void App::lock_layers(int64_t now)
{
    if (lock_seq_ != frame_seq_)
        lock_sheet_ = lock_under_ = true;
    lock_seq_ = frame_seq_;
    if (turning()) {
        turn_land(now);
        lock_sheet_ = lock_under_ = true;
    }
    lock_check();
    if (lock_sheet_) {
        prof::Scope pl(prof::Layer1);
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc(layer_[1].surface());
        lock_.render(lc, now);
        fonts_.begin_frame(kGlyphCap);
        lock_sheet_ = false;
        lock_sheets_++;
    }
    if (lock_under_)
        render_page_under(now);
}

void App::lock_touch(const Event& in, int64_t now)
{
    Scope scope(Fit::Kept, "lock");
    Event e = scoped(in);
    if (e.kind == Ev::TouchDown)
        lock_.down(e.px_y, e.x, e.y, e.ms, now);
    else if (e.kind == Ev::TouchMove)
        lock_.move(e.px_y, e.y, e.ms);
    else
        lock_.up(e.px_y, e.x, e.y, e.ms, now);
}

bool App::lock_event(const Event& e, int64_t now)
{
    if (!lock_shown_)
        return false;
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (touch && lock_.dragging()) {
        swipe_watched_ = true;
        lock_touch(e, now);
        return true;
    }
    if (lock_keeps() || (touch && over_ == Over::Volume))
        return false;
    if (e.kind == Ev::TouchDown && over_ != Over::None)
        lock_drop(now);
    int hb = hold_bit(e.kind);
    bool hold_end = e.kind == Ev::PrevHoldEnd || e.kind == Ev::NextHoldEnd || e.kind == Ev::RemoteRewEnd ||
                    e.kind == Ev::RemoteFfEnd;
    if (saver_event(e, now)) {
        if (hb && !hold_end)
            holds_ &= ~hb;
        return true;
    }
    if (touch) {
        swipe_watched_ = true;
        if (e.kind == Ev::TouchDown) {
            if (saver_.visible(now))
                land_saver();
            lock_layers(now);
            lock_touch(e, now);
        }
        return true;
    }
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        if (board::kPrevNextVol && phase_ != Phase::Np)
            return true;
        [[fallthrough]];
    case Ev::VolUp:
    case Ev::VolDown:
        if (player_) {
            player_->step_volume(vol_dir(e.kind), now);
            vol_.anchor(player_->percent());
        }
        open_volume(now);
        return true;
    case Ev::Play:
    case Ev::Prev:
    case Ev::Next:
        if (!phone_key(e) && !dac_held())
            transport(e, now);
        return true;
    case Ev::PrevHold:
    case Ev::NextHold:
    case Ev::RemoteRew:
    case Ev::RemoteFf:
        if (!phone_key(e))
            seek_hold(e, now);
        return true;
    case Ev::PrevHoldEnd:
    case Ev::NextHoldEnd:
    case Ev::RemoteRewEnd:
    case Ev::RemoteFfEnd:
        end_hold(hb);
        return true;
    case Ev::PowerTap:
        screen_off(now);
        return true;
    case Ev::PowerHold:
        open_power(now);
        return true;
    default:
        return true;
    }
}

bool App::lock_due() const
{
    if (lock_sheet_ || lock_under_ || lock_seq_ != frame_seq_ || lock_sig() != lock_sig_ || lock_gen() != lock_gen_)
        return true;
    if ((!lock_.dragging() && (lock_.moving(now_) || lock_.committing())) ||
        lock_.offset(now_) != lock_.drawn_offset() || lock_.sheet_alpha(now_) != lock_.drawn_alpha() ||
        !lock_.damage(now_).empty())
        return true;
    return toast_.moving(now_) || toast_drawn_ != toast_.visible(now_);
}

void App::draw_lock(int64_t now, Presenter& p)
{
    gpu_cpu_tick();
    if (lock_seq_ + 1 != frame_seq_ || turning())
        lock_sheet_ = lock_under_ = true;
    lock_seq_ = frame_seq_;
    if (turning())
        turn_land(now);
    lock_check();
    int64_t at = p.show_at(now);
    int off = lock_.offset(at);
    bool shifted = off > 0 || lock_.drawn_offset() > 0 || (lock_.moving(at) && !lock_.dragging());
    Rect r;
    if (lock_sheet_) {
        r = kScreen;
        prof::Scope pl(prof::Layer1);
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc(layer_[1].surface());
        lock_.render(lc, now);
        fonts_.begin_frame(kGlyphCap);
        lock_sheet_ = false;
        lock_sheets_++;
    } else {
        r = lock_.damage(now);
        if (!r.empty()) {
            prof::Scope pl(prof::Layer1);
            fonts_.begin_frame(-1);
            menu_scratch();
            Canvas lc(layer_[1].surface());
            lock_.render(lc, now, r);
            fonts_.begin_frame(kGlyphCap);
        }
    }
    if (shifted) {
        if (lock_under_)
            render_page_under(now);
        p.begin_full();
        Surface dst = p.draw_target();
        int a = lock_.sheet_alpha(at);
        if (a < 256)
            blend_band(layer_[0].surface(), dst, kScreen, 0, 256);
        blend_shifted(layer_[1].surface(), dst, kScreen, -off, a);
        if (off > 0 && a >= 256)
            blend_band(layer_[0].surface(), dst, {0, kPortraitH - off, kPortraitW, kPortraitH}, 0, 256);
        toast_drawn_ = toast_.visible(now);
        if (toast_drawn_) {
            Canvas c(dst);
            toast_.draw(c, fonts_, now);
        }
        p.present(kScreen);
        lock_.set_drawn_offset(off, a);
        if (!lock_.moving(at) && lock_.committing() && off >= kPortraitH)
            lock_end();
        else if (!lock_.moving(at) && off == 0)
            lock_.rest();
        return;
    }
    if (toast_.moving(now) || toast_drawn_ != toast_.visible(now))
        r = kScreen;
    if (r.empty()) {
        if (lock_under_)
            render_page_under(now);
        return;
    }
    if (whole(r))
        p.begin_full();
    else
        p.begin_cover(r);
    Surface dst = p.draw_target();
    blend_band(layer_[1].surface(), dst, r, 0, 256);
    toast_drawn_ = toast_.visible(now);
    if (toast_drawn_) {
        Canvas c(dst);
        c.set_clip(r);
        toast_.draw(c, fonts_, now);
    }
    p.present(r);
}

void App::set_prefs(PrefStore* p)
{
    prefs_ = p;
    boot_started_ = false;
    bt_.role = prefs().bt_role;
    player_prefs(prefs());
    set_accent_hue(prefs().accent_hue);
    set_accent_off(prefs().accent_off);
    eqs_.load(prefs().eq, prefs().eq_graphic, prefs().eq_preset, prefs().eq_on);
    eq_card_ = card_mounted();
    eqs_.relist(eq_card_);
    apply_eq();
    nav_.set_order(prefs().nav_order);
    np_.set_nav(prefs().nav_bar);
    if (started_ && nav_bottom() != content_bottom())
        nav_layout();
}

void App::cap_jack(int64_t now)
{
    if (!player_ || !eqs_.listed_once())
        return;
    auto gone = [&](int s) { return eqs_.on(s) && (eqs_.graphic(s) ? eqs_.preset_missing(s) : eqs_.missing(s)); };
    int slot = gone(0) ? 0 : eq_correction_slot(0);
    if (eqs_.rev() != eq_gone_rev_) {
        eq_gone_rev_ = eqs_.rev();
        eq_gone_ = gone(slot);
    }
    if (!eq_gone_) {
        if (!eq_capped_key_.empty())
            eq_capped_key_.clear();
        return;
    }
    if (!player_->dac_playing())
        return;
    const std::string& pick = eqs_.graphic(slot) ? eqs_.preset(slot) : eqs_.key(slot);
    if (eq_capped_key_ == pick)
        return;
    eq_capped_key_ = pick;
    int safe = snap_volume(fa::kSafeVolume, 0);
    if (player_->volume() <= safe || player_->hosted_volume())
        return;
    player_->lower_volume_now(safe, now);
    toast_.show(now, kEqNotFound, kVolumeLowered);
    printf("funeos: headphones eq %s missing, volume lowered to %d\n", pick.c_str(), player_->volume());
}

void App::apply_eq()
{
    eq_gone_rev_ = UINT32_MAX;
    auto pending = [&](int s) {
        const std::string& key = eqs_.key(s);
        return eqs_.on(s) && !eqs_.listed_once() &&
               (eqs_.graphic(s) ? eqs_.preset(s).find('/') != std::string::npos : key != "off" && key != "custom");
    };
    for (int o = 0; o < kEqOutputs && player_; o++) {
        int c = eq_correction_slot(o);
        bool unlisted = pending(o) || pending(c);
        if (o == 0 && unlisted && !eq_sent_[0] && !eq_wait_over_ && !eq_waiting_) {
            eq_waiting_ = true;
            eq_wait_at_ = -1;
            player_->wait_dac_eq(true);
        } else if (o == 0 && !unlisted && eq_waiting_) {
            eq_waiting_ = false;
            if (!(eqs_.on(0) && eqs_.active(0)) && !(eqs_.on(c) && eqs_.active(c)))
                player_->wait_dac_eq(false);
        }
        if (unlisted)
            continue;
        const EqProfileI* p = eqs_.on(o) ? eqs_.active(o) : nullptr;
        const EqProfileI* q = eqs_.on(c) ? eqs_.active(c) : nullptr;
        bool peaks = (p && !eqs_.graphic(o)) || (q && !eqs_.graphic(c));
        auto same = [](bool on, const EqProfileI* x, const EqProfileI& was) { return on == (x != nullptr) && (!x || eq_same_sound(*x, was)); };
        if (eq_sent_[o] ? same(eq_sent_on_[o], p, eq_sent_p_[o]) && same(eq_sent_c_on_[o], q, eq_sent_c_[o]) &&
                              eq_sent_peaks_[o] == peaks
                        : !p && !q)
            continue;
        if (o == 0 && (!p || !q))
            cap_jack(now_);
        eq_sent_[o] = true;
        eq_sent_on_[o] = p != nullptr;
        eq_sent_c_on_[o] = q != nullptr;
        if (p)
            eq_sent_p_[o] = *p;
        if (q)
            eq_sent_c_[o] = *q;
        eq_sent_peaks_[o] = peaks;
        player_->set_eq(o, p, q, peaks);
    }
    eq_peaks();
}

void App::eq_changed(int64_t now)
{
    Prefs p = prefs();
    for (int o = 0; o < kEqOutputs; o++) {
        p.eq[o] = eqs_.key(o);
        p.eq_graphic[o] = eqs_.graphic(o);
        p.eq_preset[o] = eqs_.preset(o);
        p.eq_on[o] = eqs_.on(o);
    }
    if (p != prefs()) {
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
    }
    apply_eq();
}

void App::apply_prefs(const Prefs& in, int64_t now)
{
    Prefs p = in;
    if (p.usb_mode == UsbMode::Audio)
        p.usb_mode = prefs().usb_mode;
    p.bt_pick = prefs().bt_pick;
    if (!jack_detect_ && p.output_priority == OutputPriority::Newest)
        p.output_priority = prefs().output_priority;
    bool was = prefs().companion, feedback = prefs().usb_feedback, charge = prefs().charge_limit;
    bool debug = prefs().usb_debug;
    int speed = prefs().charge_speed;
    NavOrder nav_order = prefs().nav_order;
    NavButton nav_button = prefs().nav_button;
    int boot = prefs().boot_logo;
    if (p.output_priority == OutputPriority::Newest && prefs().output_priority != OutputPriority::Newest)
        newest_jack_ = !bt_sending_ && !bt_holding_;
    if (p != prefs())
        prefs_rev_++;
    if (prefs_)
        prefs_->set(p, now);
    else
        local_prefs_ = p;
    if (p.bt_pick && (p.output_priority != OutputPriority::Headphones || !p.bt_audio))
        pick_to(false, now);
    if (p.companion != was) {
        bind_.clear();
        printf("funeos: settings companion %s\n", p.companion ? "on" : "off");
        if (!p.companion && link_)
            link_->bye(proto::val::BYE_REASON::companionOff, now);
        if (bt_send_) {
            BtCommand c;
            c.type = BtCommand::Companion;
            c.n = p.companion ? 1 : 0;
            c.path = bt_path(p.companion_phone);
            bt_send_->post(c);
        }
    }
    if (p.usb_feedback != feedback && sys_)
        sys_->set_usb_feedback(p.usb_feedback);
    if (p.charge_limit != charge && sys_)
        sys_->set_charge_limit(p.charge_limit);
    if (p.usb_debug != debug)
        usb_debug_changed(p.usb_debug);
    if (p.charge_speed != speed && sys_)
        sys_->set_charge_speed(p.charge_speed);
    apply_boot_logo(boot, p.boot_logo);
    post_output();
    player_prefs(p);
    if (p.accent_hue != accent_hue() || p.accent_off != accent_off()) {
        set_accent_hue(p.accent_hue);
        set_accent_off(p.accent_off);
        turn_gen_++;
        menu_stale_ = pan_stale_ = true;
        qp_dirty();
        full_redraw();
    }
    nav_.set_order(p.nav_order);
    np_.set_nav(p.nav_bar);
    if (!p.nav_bar)
        strip_.drop();
    if (nav_bottom() != content_bottom())
        nav_layout();
    if (p.nav_order != nav_order || p.nav_button != nav_button)
        full_redraw();
}

void App::pick_to(bool on, int64_t now)
{
    if (board::kHosted || on == prefs().bt_pick)
        return;
    Prefs p = prefs();
    p.bt_pick = on;
    log_info("funeos: settings btPick %s\n", on ? "on" : "off");
    if (prefs_)
        prefs_->set(p, now);
    else
        local_prefs_ = p;
    settings_.set_prefs(p, now);
    post_output();
}

bool App::usb_mode_to(UsbMode m, int64_t now)
{
    if (m == UsbMode::Audio)
        return board::kUsbDac && enter_usb_dac(now);
    Prefs p = prefs();
    if (usb_dac_on()) {
        if (m != p.usb_mode) {
            p.usb_mode = m;
            apply_prefs(p, now);
            settings_.set_prefs(p, now);
        }
        leave_usb_dac(now);
        return true;
    }
    if (m == p.usb_mode) {
        if (sys_)
            sys_->set_usb_mode(m);
        return true;
    }
    if (sys_ && m != UsbMode::Storage && m != UsbMode::Prompt && sys_->exported())
        return open_leave(UsbLeave::Dock, now);
    if (sys_ && !sys_->set_usb_mode(m))
        return true;
    p.usb_mode = m;
    apply_prefs(p, now);
    settings_.set_prefs(p, now);
    return true;
}

bool App::usb_debug_to(bool on, int64_t now)
{
    Prefs p = prefs();
    if (on == p.usb_debug)
        return true;
    if (sys_ && !sys_->usb_debug_ok()) {
        log_info("funeos: settings usbDebug %s refused while the card is exported\n", on ? "on" : "off");
        settings_.set_prefs(p, now);
        return false;
    }
    log_info("funeos: settings usbDebug %s\n", on ? "on" : "off");
    p.usb_debug = on;
    apply_prefs(p, now);
    settings_.set_prefs(p, now);
    return true;
}

void App::usb_debug_changed(bool on)
{
    uint64_t seq = prefs_ ? prefs_->flush() : 0;
    debug_seq_ = 0;
    if (on || !seq || !persist_) {
        if (sys_)
            sys_->set_usb_debug(on);
        return;
    }
    debug_seq_ = seq;
}

void App::debug_tick(int64_t now)
{
    if (!debug_seq_ || !persist_ || debug_seq_ >= persist_->done_below())
        return;
    bool failed = !persist_->take_failed({debug_seq_}).empty();
    debug_seq_ = 0;
    if (failed) {
        fprintf(stderr, "funeos: usb debug off not saved\n");
        Prefs p = prefs();
        p.usb_debug = true;
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
        return;
    }
    if (sys_ && !prefs().usb_debug)
        sys_->set_usb_debug(false);
}

bool App::usb_audio_refused() const { return !usb_dac_on() && in_stack(PageId::Bt) && exit_gated(PageId::Bt); }

bool App::usb_dac_scope() const
{
    if (sys_ && sys_->dock_file())
        return false;
    if (in_stack(PageId::UsbDac))
        return true;
    if (phase_ == Phase::HomeExit && pending_page_ == PageId::UsbDac)
        return true;
    return phase_ == Phase::PageExit && !popping_ && pending_page_ == PageId::UsbDac;
}

bool App::usb_dac_on() const
{
    if (pending_usb_dac_)
        return true;
    if (usb_dac_leave_ || (phase_ == Phase::PageExit && popping_ && top() == PageId::UsbDac))
        return false;
    return usb_dac_scope();
}

bool App::audio_off() const { return bt_.role == BtRole::Headphones && !prefs().bt_audio; }

bool App::route_in(JackState s) const { return !jack_detect_ || s == JackState::In; }

bool App::bt_wired() const
{
    if (audio_off())
        return true;
    if (usb_dac_on() || usb_dac_.feeding)
        return prefs().usb_output != UsbOutput::Bluetooth;
    bool in = route_in(jack_) || route_in(jack_settled_);
    bool pick = pick_stands(prefs(), jack_detect_) || (!pick_path_.empty() && (!pick_gone_ || bt_sending_ || bt_holding_));
    if (jack_first(in, pick))
        return true;
    return prefs().output_priority == OutputPriority::Newest && in && newest_jack_;
}

bool App::jack_first(bool in, bool pick) const
{
    if (!in || pick || audio_off() || prefs().output_priority != OutputPriority::Headphones)
        return false;
    return !((usb_dac_on() || usb_dac_.feeding) && prefs().usb_output == UsbOutput::Bluetooth);
}

bool App::output_effective() const
{
    if (audio_off())
        return true;
    bool pick = pick_stands(prefs(), jack_detect_) || (!pick_path_.empty() && !pick_gone_);
    return jack_first(route_in(jack_settled_), pick);
}

void App::media_key(const Event& e, int64_t now)
{
    System sys(*this);
    now = step_time(now);
    cancel_exit();
    if (!screen_on() && !off_key(e.kind)) {
        note_off_input(now);
        return;
    }
    if (over_ == Over::Guard) {
        if (guard_page_ == PageId::UsbDac)
            return;
        if (phone_.active)
            bt_post(BtCommand::Player, "", e.kind == Ev::MediaPause ? "Pause" : "Play");
        else if (e.kind == Ev::MediaPlay && !phone_.playing())
            bt_page_.play_key();
        return;
    }
    if (!player_ || dac_held())
        return;
    if (e.kind == Ev::MediaPause)
        player_->pause();
    else if (card_queue_ok())
        player_->resume();
}

bool App::enter_usb_dac(int64_t now)
{
    if (usb_dac_on() || (phase_ == Phase::PageExit && popping_ && top() == PageId::UsbDac))
        return true;
    if (sys_ && sys_->dock_file())
        return false;
    if (in_stack(PageId::Bt) && gate_shut(PageId::Bt)) {
        refuse_usb_dac(now);
        return false;
    }
    if (sys_ && sys_->exported())
        return open_leave(UsbLeave::Audio, now);
    pending_usb_dac_ = true;
    usb_dac_leave_ = false;
    usb_dac_take(now);
    return true;
}

void App::usb_dac_take(int64_t now)
{
    if (!pending_usb_dac_ || storage_ || over_ != Over::None || !page_settled())
        return;
    pending_usb_dac_ = false;
    if (in_stack(PageId::UsbDac))
        return;
    bool bt = in_stack(PageId::Bt);
    if (bt && gate_shut(PageId::Bt)) {
        refuse_usb_dac(now);
        return;
    }
    svc_fetch_ = SvcFetch();
    usb_dac_page_.open(now);
    usb_dac_rows();
    usb_dac_page_.set_state(usb_dac_, -1, now);
    hide_saver(now, Hide::Land);
    if (phase_ == Phase::Home)
        leave_home(PageId::UsbDac, now);
    else
        push_page(PageId::UsbDac, now);
    if (bt)
        leave_mode_page(PageId::Bt);
}

void App::refuse_usb_dac(int64_t now) { guard_leave(PageId::Bt, GuardGo::UsbDac, now); }

void App::leave_usb_dac(int64_t now)
{
    pending_usb_dac_ = false;
    usb_dac_leave_ = in_stack(PageId::UsbDac) || usb_dac_scope();
    if (usb_dac_leave_ && phase_ == Phase::Page && top() == PageId::UsbDac) {
        usb_dac_leave_ = false;
        mode_leave(now);
    }
}

void App::usb_dac_edge(int64_t now)
{
    if (over_ == Over::Guard && !exit_gated(guard_page_))
        close_guard(now, false);
    if (input_depth_ == 0 && sys_ && sys_->dock_file() && in_stack(PageId::UsbDac) && !usb_dac_leave_ &&
        !(phase_ == Phase::PageExit && popping_ && top() == PageId::UsbDac))
        leave_usb_dac(now);
    bool s = usb_dac_scope();
    if (s == usb_dac_sent_)
        return;
    usb_dac_sent_ = s;
    usb_dac_rise_ = s ? now : -1;
    prefs_rev_++;
    log_info("funeos: usb dac scope %s\n", s ? "in" : "out");
    if (sys_)
        sys_->set_usb_mode(s ? UsbMode::Audio : prefs().usb_mode);
}

void App::usb_dac_rows()
{
    bool gain = board::kHasFullScale && player_ && player_->has_full_scale();
    const BtDevice* d = bt_connected(bt_);
    bool headset = d && bt_.role == BtRole::Headphones;
    int key = (((gain ? 1 + (int)prefs().output_gain : 0) * 2 + (prefs().usb_feedback ? 1 : 0)) * 2 +
               (int)prefs().usb_output) * 2 + (headset ? 1 : 0);
    if (key == usb_dac_rows_key_)
        return;
    usb_dac_rows_key_ = key;
    std::vector<UsbDacPage::SRow> r;
    using K = SettingsPage::Key;
    if (gain)
        r.push_back({UsbDacPage::Act::Gain, "gain", gain_word(prefs().output_gain), row_desc(K::Gain, bt_.role).words});
    if (board::kUacFeedback)
        r.push_back({UsbDacPage::Act::Feedback, "usb dac feedback", prefs().usb_feedback ? "on" : "off",
                     row_desc(K::UsbFeedback, bt_.role).words});
    if (kUsbBtOutput)
        r.push_back({UsbDacPage::Act::Output, "output", usb_output_word(prefs(), headset),
                     row_desc(K::UsbOutput, bt_.role).words});
    usb_dac_page_.set_rows(r);
}

void App::open_usb_dac_sheet(SettingsPage::Key k, int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return;
    settings_.set_prefs(prefs(), now);
    settings_.set_info(settings_info(), now);
    if (!settings_.begin_key_pick(k, now))
        return;
    show_value_sheet(now, k == SettingsPage::Key::Gain           ? "gain"
                          : k == SettingsPage::Key::UsbFeedback ? "usb dac feedback"
                                                                : "output");
}

void App::usb_dac_act(UsbDacPage::Act a, int64_t now)
{
    switch (a) {
    case UsbDacPage::Act::None:
        return;
    case UsbDacPage::Act::Back:
        user_back(now);
        return;
    case UsbDacPage::Act::EqChanged:
        eq_changed(now);
        return;
    case UsbDacPage::Act::EqDelete:
        open_eq_delete(now);
        return;
    case UsbDacPage::Act::EqRename:
        open_eq_rename(now);
        return;
    case UsbDacPage::Act::EqBand:
        eq_sheet_act(EqPane::Act::Band, now);
        return;
    case UsbDacPage::Act::EqBandAdded:
        eq_sheet_act(EqPane::Act::BandAdded, now);
        return;
    case UsbDacPage::Act::EqImport:
        eq_sheet_act(EqPane::Act::Import, now);
        return;
    case UsbDacPage::Act::EqPick:
        eq_sheet_act(EqPane::Act::Pick, now);
        return;
    case UsbDacPage::Act::EqExport:
        eq_export(now);
        return;
    case UsbDacPage::Act::Gain:
        open_usb_dac_sheet(SettingsPage::Key::Gain, now);
        return;
    case UsbDacPage::Act::Feedback:
        open_usb_dac_sheet(SettingsPage::Key::UsbFeedback, now);
        return;
    case UsbDacPage::Act::Output:
        open_usb_dac_sheet(SettingsPage::Key::UsbOutput, now);
        return;
    }
}

SettingsInfo App::settings_info() const
{
    SettingsInfo i;
    if (sys_) {
        i.sys = true;
        i.usb_offered = sys_->usb_offered();
        i.dock_file = sys_->dock_file();
        i.card_out = sys_->card_out();
        i.updating = sys_->update_checking() || upd_wait_;
        i.formattable = sys_->formattable();
        i.card_checkable = sys_->card_checkable();
        i.card_checking = sys_->card_checking();
        i.usb_debug_held = sys_->usb_debug_held();
    }
    i.usb_dac = usb_dac_on();
    i.jack_detect = jack_detect_;
    i.sleep = sleep_facts_.flag;
    std::shared_ptr<const Snapshot> lib = hub_.library();
    i.songs = lib ? (int)lib->tracks() : 0;
    i.scanning = hub_.scanning();
    if (player_) {
        fa::OutFormat f;
        bool dop = false;
        if (player_->output(i.pcm_rate, f, dop))
            i.pcm_format = dop ? "DOP" : f == fa::OutFormat::S16 ? "S16_LE" : f == fa::OutFormat::S24 ? "S24_LE" : "S32_LE";
    }
    i.eq = eqs_.on(eq_output()) ? eqs_.profile_text(eq_output()) : "off";
    i.ear_eq = eqs_.on(eq_correction_slot(eq_output())) ? eqs_.profile_text(eq_correction_slot(eq_output())) : "off";
    i.bt_role = bt_.role;
    const BtDevice* d = bt_connected(bt_);
    i.headset = d && bt_.role == BtRole::Headphones;
    i.codec_pending = codec_pending();
    i.full_scale = player_ && player_->has_full_scale();
    i.nos = player_ ? player_->has_nos() : board::kNosFilter >= 0;
    i.led = led_ok_;
    i.charge = charge_ok_;
    i.speed = speed_ok_;
    i.version = version_;
    i.binary = binary_;
#ifdef FD_BOARD_A105
    i.gpu_off = shot_gpu_off_ || (gpu_p_ && gpu_p_->gpu_off());
#endif
    i.root = root_;
    i.wall = wall_ ? wall_() : (int64_t)time(nullptr);
    i.kbd_test = dev_kbd_;
    i.streaming = !stream_m_.rows.empty();
    i.wifi_saved = wifi_send_ ? wifi_page_.model().saved_count : -1;
    i.card = !storage_ && card_mounted();
    i.backups = !eqs_.backups().empty();
    i.boot_busy = boot_listing_ || boot_converting_;
#ifdef FD_BOARD_A105
    i.restorable = (bool)restore_;
#endif
    i.sleep_left = sleep_at_ > now_ ? (int)((sleep_at_ - now_ + 59999) / 60000) : 0;
    for (const SvcView& v : svc_views_)
        i.services.push_back({v.id, v.name.empty() ? v.id : v.name,
                              v.signed_in != 1 ? "not signed in" : v.account.empty() ? "signed in" : v.account});
    return i;
}

bool App::codec_pending() const
{
    if (bt_.role == BtRole::Receiver || prefs().bt_codec_headphones == BtCodec::Auto)
        return false;
    std::string want = lower(codec_word(prefs().bt_codec_headphones));
    for (const BtPcm& c : bt_.pcms)
        if (c.transport == "A2DP-source" && c.opened && lower(c.codec).rfind(want, 0) != 0)
            return true;
    return false;
}

std::string App::codec_value() const
{
    BtCodec c = bt_.role == BtRole::Receiver ? prefs().bt_codec : prefs().bt_codec_headphones;
    return std::string(codec_word(c)) + (codec_pending() ? " (pending)" : "");
}

void App::open_audio_sheet(int64_t now)
{
    if (!page_settled() || over_ != Over::None || bt_.role != BtRole::Headphones)
        return;
    settings_.set_prefs(prefs(), now);
    settings_.set_info(settings_info(), now);
    if (!settings_.begin_key_pick(SettingsPage::Key::BtAudio, now))
        return;
    show_value_sheet(now, "bluetooth");
}

void App::open_codec_sheet(int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return;
    settings_.set_prefs(prefs(), now);
    settings_.set_info(settings_info(), now);
    if (!settings_.begin_key_pick(SettingsPage::Key::BtCodec, now))
        return;
    show_value_sheet(now, "codec");
}

LedState App::led_state() const
{
    LedState s;
    s.level = prefs().led;
    s.playing = player_ && player_->playing();
    s.dsd = player_ && player_->dsd_source();
    s.rate = player_ ? player_->track_rate() : 0;
    s.phone = phone_.active && phone_.playing();
    for (const BtPcm& p : bt_.pcms) {
        if (!p.opened)
            continue;
        if (p.transport == "A2DP-source")
            s.bt_codec = p.codec;
        else if (p.transport == "A2DP-sink")
            s.phone_rate = p.rate;
    }
    return s;
}

void App::settings_act(SettingsPage::Act a, int64_t now)
{
    switch (a) {
    case SettingsPage::Act::None:
        return;
    case SettingsPage::Act::Back:
        if (boot_converting_ && bd_src_)
            bd_src_->boot_stop();
        pop_page(now);
        return;
    case SettingsPage::Act::Changed:
        apply_prefs(settings_.prefs(), now);
        return;
    case SettingsPage::Act::Size:
        apply_prefs(settings_.prefs(), now);
        restart_ = true;
        return;
    case SettingsPage::Act::Rescan:
        open_rescan(now);
        return;
    case SettingsPage::Act::UsbStorage:
        if (sys_)
            sys_->usb_storage(false);
        return;
    case SettingsPage::Act::ExportSettings:
        export_settings(now);
        return;
    case SettingsPage::Act::ImportSettings:
        open_backup_sheet(now);
        return;
    case SettingsPage::Act::UsbMode:
        usb_mode_to(settings_.usb_draft(), now);
        return;
    case SettingsPage::Act::UsbDebug:
        usb_debug_to(settings_.debug_draft(), now);
        return;
    case SettingsPage::Act::Eq:
    case SettingsPage::Act::EarEq:
        eqs_.relist(card_mounted());
        if (!press_take(PageId::Eq, (int)(a == SettingsPage::Act::EarEq ? SettingsPage::Key::EarEq
                                                                          : SettingsPage::Key::Eq)))
            eq_.open(&eqs_, eq_output(), now, a == SettingsPage::Act::EarEq);
        push_row_ = settings_.focus_row();
        push_page(PageId::Eq, now);
        return;
    case SettingsPage::Act::Codec: {
        Prefs p = prefs();
        BtCommand c;
        c.type = BtCommand::Codec;
        c.role = bt_.role;
        c.codec = settings_.codec_draft();
        (c.role == BtRole::Receiver ? p.bt_codec : p.bt_codec_headphones) = c.codec;
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
        if (bt_present_)
            bt_send_->post(c);
        return;
    }
    case SettingsPage::Act::FullScale: {
        Prefs p = prefs();
        p.output_gain = settings_.gain_draft();
        gain_raise(p, prefs());
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
        return;
    }
    case SettingsPage::Act::Sleep:
        start_sleep(settings_.sleep_draft(), now);
        return;
    case SettingsPage::Act::CheckCard:
        if (!sys_ || !sys_->card_checkable())
            return;
        format_mounted_ = sys_->mounted();
        format_card_ = sys_->card_id();
        open_dialog(DialogKind::Check, "check micro sd card?", {"check card", "keep card"}, 1, now);
        return;
    case SettingsPage::Act::Format:
        if (!sys_ || !sys_->formattable())
            return;
        format_mounted_ = sys_->mounted();
        format_card_ = sys_->card_id();
        open_dialog(DialogKind::Format, format_mounted_ ? "format micro sd card?" : "the card did not mount",
                    {"format card", "keep card"}, 1, now);
        return;
    case SettingsPage::Act::CompanionPair:
        if (phase_ != Phase::Page || over_ != Over::None)
            return;
        pair_window(false, now);
        return;
    case SettingsPage::Act::Service: {
        open_svc_sheet(settings_.service(), now);
        return;
    }
#ifdef FD_BOARD_A105
    case SettingsPage::Act::RestoreAndroid:
        if (!restore_)
            return;
        open_dialog(DialogKind::Restore, "erases funeos data", {"erase and restore", "cancel"}, 1, now);
        return;
#endif
    case SettingsPage::Act::Wifi:
        if (phase_ != Phase::Page || over_ != Over::None || !wifi_send_)
            return;
        if (press_take(PageId::Wifi, (int)SettingsPage::Key::Wifi))
            wifi_page_.scan();
        else
            wifi_page_.open(now);
        push_row_ = settings_.focus_row();
        push_page(PageId::Wifi, now);
        return;
    case SettingsPage::Act::KeyboardTest: {
        KbRequest r;
        r.title = "keyboard test";
        r.min = 1;
        open_keyboard(std::move(r), now);
        return;
    }
    case SettingsPage::Act::Update:
        if (upd_wait_ || (sys_ && sys_->update_checking()))
            return;
        upd_hold_ = true;
        if (upd_art_) {
            upd_art_on_ = true;
            upd_mark_ = upd_art_->set_update_hold(true);
            upd_wait_ = true;
        } else if (sys_ && !sys_->update_check()) {
            upd_hold_ = false;
        }
        settings_.set_info(settings_info(), now);
        return;
    case SettingsPage::Act::Clock:
        apply_clock(now);
        return;
    case SettingsPage::Act::ValueSheet:
        open_value_sheet(now);
        return;
    case SettingsPage::Act::RowSheet:
        open_row_sheet(settings_.focus_key(), SettingsPage::Key::None, now);
        return;
    case SettingsPage::Act::BootPicture:
        if (!boot_listing_ && !boot_converting_)
            boot_post(BootJob::List);
        settings_.set_info(settings_info(), now);
        return;
    case SettingsPage::Act::ThroughPick:
        open_through_sheet(now);
        return;
    case SettingsPage::Act::Jack:
        pick_to(false, now);
        return;
    }
}

void App::settings_apply(int64_t now)
{
    if (settings_.prefs() != prefs())
        apply_prefs(settings_.prefs(), now);
}

void App::open_through_sheet(int64_t now)
{
    if (top() != PageId::Settings)
        return;
    sheet_ = SheetTarget{};
    sheet_.playlists = true;
    sheet_.title = "playlist";
    std::vector<RowItem> items = row_group();
    int m = through_mark(items);
    begin_rows(m >= 0 ? items[(size_t)m] : RowItem{}, now);
}

int App::through_mark(const std::vector<RowItem>& items) const
{
    std::string want = marks_ ? m3u_fold(marks_->through()) : std::string();
    for (size_t i = 0; i < items.size() && !want.empty(); i++)
        if (!items[i].line && m3u_fold(items[i].path) == want)
            return (int)i;
    return -1;
}

ThroughList App::through_list() const
{
    ThroughList l;
    if (!marks_ || marks_->through().empty())
        return l;
    l.source = marks_->through();
    std::string want = m3u_fold(l.source);
    std::shared_ptr<const Snapshot> lib = hub_.library();
    l.state = ThroughList::Wait;
    if (!lib || !player_ || player_->library() != lib)
        return l;
    if (favs_ && m3u_fold(favs_->list().source) == want) {
        if (favs_->ready()) {
            l.state = ThroughList::Ready;
            l.source = favs_->list().source;
            l.tracks = favs_->list().tracks;
        }
        return l;
    }
    if (!shown_lists_ || shown_lists_->stamp != lib->head().paths_stamp)
        return l;
    l.state = ThroughList::Gone;
    for (const Playlist& p : shown_lists_->lists)
        if (m3u_fold(p.source) == want) {
            l.state = ThroughList::Ready;
            l.source = p.source;
            l.tracks = p.tracks;
        }
    return l;
}

void App::open_value_sheet(int64_t now)
{
    if (!page_settled() || over_ != Over::None || !settings_.begin_pick(now))
        return;
    show_value_sheet(now);
}

void App::show_value_sheet(int64_t now, const std::string& title)
{
    sheet_ = SheetTarget{};
    sheet_.value = true;
    sheet_.title = title.empty() ? lower(settings_.title_of(settings_.edit_key())) : title;
    value_menu(-1, now);
    begin_overlay(Over::Sheet, now);
}

void App::value_menu(int keep, int64_t now)
{
    SettingsPage::Values v = settings_.values(settings_.edit_key());
    if (keep < 0)
        sheet_.mark = v.mark;
    int left = settings_.edit_key() == SettingsPage::Key::Sleep ? settings_info().sleep_left : 0;
    sheet_verbs_.clear();
    if (left > 0)
        sheet_verbs_.push_back(std::to_string(left) + " min left");
    sheet_.lead = (int)sheet_verbs_.size();
    sheet_verbs_.insert(sheet_verbs_.end(), v.words.begin(), v.words.end());
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, false, -1, false, sheet_.lead);
    int mark = sheet_.mark < 0 ? -1 : sheet_.lead + sheet_.mark;
    menu_.value(sheet_.lead + (keep >= 0 ? keep : v.focus), mark, v.wrap, now);
    if (settings_.edit_key() == SettingsPage::Key::Accent) {
        std::vector<uint32_t> colors;
        for (const std::string& w : v.words)
            colors.push_back(w == "off" ? kWhite : accent_for(atoi(w.c_str())));
        menu_.swatches(std::move(colors));
    }
}

void App::value_step(int d, bool hold, int64_t now)
{
    if (!menu_.step(d, now, hold))
        return;
    over_dirty_ = true;
    if (!hold && settings_.pick_step(menu_.focus() - sheet_.lead, now))
        settings_apply(now);
}

void App::value_pick(int64_t now)
{
    bool draft = settings_.row_kind(settings_.edit_key()) == SettingsPage::RowKind::Draft;
    SettingsPage::Act a = settings_.pick(menu_.focus() - sheet_.lead, now);
    close_value_sheet(false, draft, now);
    settings_act(a, now);
}

void App::value_tick(int64_t now)
{
    if (!sheet_.value)
        return;
    if (!settings_.editing()) {
        close_value_sheet(false, false, now);
        return;
    }
    if (settings_.edit_key() != SettingsPage::Key::Sleep)
        return;
    int left = settings_info().sleep_left;
    std::string want = left > 0 ? std::to_string(left) + " min left" : "";
    if (want == (sheet_.lead ? sheet_verbs_[0] : ""))
        return;
    value_menu(menu_.focus() - sheet_.lead, now);
    over_dirty_ = true;
}

void App::close_value_sheet(bool revert, bool instant, int64_t now)
{
    if (!sheet_.value)
        return;
    sheet_.value = false;
    settings_.end_pick(revert, now);
    settings_apply(now);
    if (over_ != Over::Sheet)
        return;
    if (instant) {
        if (lift_)
            lift_->drop(now, 0, Curve::EaseIn);
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
    } else {
        close_overlay(now);
    }
}

std::vector<std::string> App::sheet_values() const
{
    std::vector<std::string> out;
    if (rows_open() && !sheet_.type && !sheet_.choice)
        for (const RowItem& it : row_items_)
            out.push_back(it.value);
    return out;
}

std::vector<App::RowItem> App::row_group()
{
    std::vector<RowItem> out;
    if (sheet_.lyrics) {
        out.push_back({SettingsPage::Key::None, EqField::Type, "OFFSET", lyr_field_.text()});
        return out;
    }
    if (sheet_.row) {
        for (const SettingsPage::Item& i : settings_.group(sheet_.row_key))
            out.push_back({i.key, EqField::Type, i.title, i.value, "", i.line, i.mixed});
        return out;
    }
    if (sheet_.pictures) {
        for (const std::string& n : boot_names_)
            out.push_back({SettingsPage::Key::None, EqField::Type, n, "", n, false, true});
        if (boot_names_.empty())
            out.push_back({SettingsPage::Key::None, EqField::Type, "no pictures", "", "", true});
        return out;
    }
    if (sheet_.playlists) {
        std::shared_ptr<const Snapshot> lib = hub_.library();
        if (!card_mounted())
            out.push_back({SettingsPage::Key::None, EqField::Type, "no card", "", "", true});
        else if ((favs_ && !favs_->ready()) || !lib || !shown_lists_ || shown_lists_->stamp != lib->head().paths_stamp)
            out.push_back({SettingsPage::Key::None, EqField::Type, "loading", "", "", true});
        else {
            if (favs_)
                out.push_back({SettingsPage::Key::None, EqField::Type, favs_->list().name, "", favs_->list().source,
                               false, true});
            for (const Playlist& p : shown_lists_->lists)
                out.push_back({SettingsPage::Key::None, EqField::Type, p.name, "", p.source, false, true});
        }
        return out;
    }
#ifdef FD_BOARD_A105
    if (reboot_sheet_) {
        for (const char* t : {"reboot", "android", "recovery", "fastboot"})
            out.push_back({SettingsPage::Key::None, EqField::Type, t, "", t, false, false});
        return out;
    }
#endif
    if (sheet_.backups) {
        for (const EqBackup& b : eqs_.backups())
            out.push_back({SettingsPage::Key::None, EqField::Type, b.name.substr(backup_prefix_len(b.name)), "", b.name,
                           false, true});
        return out;
    }
    EqPane* q = band_pane();
    if (!q)
        return out;
    if (sheet_.band)
        for (const EqPane::ERow& r : q->band_items(sheet_.band_no))
            out.push_back({SettingsPage::Key::None, r.field, r.title, r.value});
    if (sheet_.import)
        for (const EqImport& m : eqs_.import_list(eqs_.graphic(q->output())))
            out.push_back({SettingsPage::Key::None, EqField::Type, m.name, eqs_.importing() == m.path ? "importing" : "",
                           m.path, false, true});
    return out;
}

int App::row_edit(const std::vector<RowItem>& items)
{
    if (sheet_.lyrics)
        return lyr_field_.editing() && !items.empty() ? 0 : -1;
    EqPane* q = sheet_.band ? band_pane() : nullptr;
    const EqPane::ERow* f = q ? q->field() : nullptr;
    for (size_t i = 0; i < items.size(); i++) {
        if (items[i].line)
            continue;
        if (sheet_.row && settings_.field() != SettingsPage::Key::None && items[i].key == settings_.field())
            return (int)i;
        if (f && items[i].field == f->field)
            return (int)i;
    }
    return -1;
}

void App::begin_rows(const RowItem& focus, int64_t now)
{
    row_lp_ = -1;
    row_items_ = row_group();
    row_menu(focus, now);
    begin_overlay(Over::Sheet, now);
}

void App::open_row_sheet(SettingsPage::Key opener, SettingsPage::Key focus, int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return;
    sheet_ = SheetTarget{};
    sheet_.row = true;
    sheet_.row_key = opener;
    sheet_.title = lower(settings_.title_of(opener));
    begin_rows({focus}, now);
}

#ifdef FD_BOARD_A105
void App::open_reboot_sheet(int64_t now)
{
    if (!page_settled() || over_ != Over::None || !boot_target_)
        return;
    sheet_ = SheetTarget{};
    reboot_sheet_ = true;
    sheet_.title = "reboot";
    RowItem focus;
    focus.path = "reboot";
    begin_rows(focus, now);
}

void App::boot_pick(BootTarget t, const std::string& label, int64_t now)
{
    if (!boot_target_)
        return;
    if (sys_ && sys_->formatting()) {
        toast_.show(now, "formatting", "");
        return;
    }
    if (sys_ && sys_->exported()) {
        toast_.show(now, "usb storage on", "leave usb storage first");
        return;
    }
    std::string why = boot_target_(t);
    if (why.empty())
        toast_.show(now, "restarting", "");
    else
        toast_.show(now, label + " failed", why);
}
#endif

void App::open_band_sheet(int band, int out, EqField focus, int64_t now)
{
    EqPane* q = eq_pane();
    if (!page_settled() || over_ != Over::None || !q || q->output() != out || !q->has_band(band))
        return;
    sheet_ = SheetTarget{};
    sheet_.band = true;
    sheet_.band_no = band;
    sheet_.band_out = out;
    sheet_.title = std::to_string(band + 1);
    begin_rows({SettingsPage::Key::None, focus}, now);
}

void App::open_import_sheet(int64_t now)
{
    EqPane* q = eq_pane();
    if (!page_settled() || over_ != Over::None || !q || !eqs_.importable(eqs_.graphic(q->output())))
        return;
    sheet_ = SheetTarget{};
    sheet_.import = true;
    sheet_.band_out = q->output();
    sheet_.title = "import";
    begin_rows({}, now);
}

void App::eq_sheet_act(EqPane::Act a, int64_t now)
{
    EqPane* q = eq_pane();
    if (!q)
        return;
    if (a == EqPane::Act::BandAdded)
        eq_changed(now);
    if (a == EqPane::Act::Pick)
        open_choice_sheet(now);
    else if (a == EqPane::Act::Import)
        open_import_sheet(now);
    else
        open_band_sheet(q->focus_band(), q->output(), EqField::Type, now);
}

void App::row_menu(const RowItem& focus, int64_t now)
{
    std::vector<std::string> values;
    std::vector<bool> mixed;
    sheet_verbs_.clear();
    int lines = 0, at = -1;
    for (size_t i = 0; i < row_items_.size(); i++) {
        const RowItem& it = row_items_[i];
        sheet_verbs_.push_back(it.title);
        values.push_back(it.value);
        mixed.push_back(it.mixed);
        lines += it.line;
        if (!it.line && it.same(focus))
            at = (int)i;
    }
    bool ro = lines == (int)row_items_.size();
    sheet_.lead = ro ? 0 : lines;
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, ro, -1, false, sheet_.lead);
    menu_.cells(std::move(values), std::move(mixed), row_edit(row_items_));
    if (sheet_.playlists)
        menu_.mark(through_mark(row_items_));
    if (at >= 0)
        menu_.list().set_focus(at, 0, now, false);
}

void App::row_tick(int64_t now)
{
    if (!rows_open() || over_ != Over::Sheet || over_closing_)
        return;
    if (sheet_.lyrics && !lyrics_sheet_ok()) {
        close_row_sheet(false, now);
        return;
    }
    if (sheet_.band || sheet_.import || sheet_.choice) {
        EqPane* q = band_pane();
        if (!q || (sheet_.band && !q->has_band(sheet_.band_no))) {
            bool band = sheet_.band;
            close_row_sheet(false, now);
            if (band)
                eq_changed(now);
            return;
        }
        if (sheet_.type || sheet_.choice)
            return;
    }
    std::vector<RowItem> items = row_group();
    if (items.empty()) {
        close_row_sheet(false, now);
        return;
    }
    int f = menu_.focus();
    RowItem k = f >= 0 && f < (int)row_items_.size() && !row_items_[(size_t)f].line ? row_items_[(size_t)f] : RowItem{};
    if (items == row_items_ && row_edit(items) == menu_.edit())
        return;
    int m = sheet_.playlists && k.path.empty() ? through_mark(items) : -1;
    if (m >= 0)
        k = items[(size_t)m];
    row_items_ = std::move(items);
    row_menu(k, now);
    over_dirty_ = true;
}

void App::close_row_sheet(bool instant, int64_t now)
{
    if (!rows_open())
        return;
    settings_.end_field();
    EqPane* q = sheet_.band || sheet_.choice ? band_pane() : nullptr;
    if (q && (sheet_.choice ? q->end_pick(now) : q->end_field(now)))
        eq_changed(now);
    bool draft = sheet_.lyrics && lyr_field_.editing();
    sheet_.row = sheet_.band = sheet_.import = sheet_.type = sheet_.choice = sheet_.backups = sheet_.lyrics =
        sheet_.pictures = sheet_.playlists = false;
#ifdef FD_BOARD_A105
    reboot_sheet_ = false;
#endif
    if (draft) {
        lyr_field_.drop();
        lyrics_offset_changed();
    }
    row_lp_ = -1;
    if (over_ != Over::Sheet)
        return;
    if (instant) {
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
    } else {
        close_overlay(now);
    }
}

EqPane* App::band_pane()
{
    EqPane* q = (sheet_.band || sheet_.import || sheet_.choice) ? eq_pane() : nullptr;
    return q && q->output() == sheet_.band_out ? q : nullptr;
}

bool App::row_field()
{
    if (sheet_.lyrics)
        return lyr_field_.editing();
    if (sheet_.row)
        return settings_.field() != SettingsPage::Key::None;
    EqPane* q = sheet_.band && !sheet_.type ? band_pane() : nullptr;
    return q && q->field();
}

void App::row_drop(int64_t now)
{
    if (sheet_.lyrics && lyr_field_.editing()) {
        lyr_field_.drop();
        lyrics_offset_changed();
    }
    settings_.end_field();
    EqPane* q = sheet_.band ? band_pane() : nullptr;
    if (q && q->end_field(now))
        eq_changed(now);
    row_tick(now);
}

void App::row_accept(int64_t now)
{
    if (sheet_.type) {
        type_close(true, true, now);
        return;
    }
    if (sheet_.choice) {
        choice_close(true, now);
        return;
    }
    if (sheet_.lyrics) {
        if (!lyrics_sheet_ok()) {
            close_row_sheet(false, now);
            return;
        }
        np_.touched(now);
        if (!lyr_field_.editing()) {
            lyr_field_.begin();
        } else {
            int32_t v = lyr_field_.value();
            lyr_field_.commit();
            set_lyric_offset(lyrics_.track, v, false, now);
        }
        row_tick(now);
        return;
    }
    EqPane* q = band_pane();
    if (row_field()) {
        if (sheet_.row)
            settings_act(settings_.apply_field(), now);
        else if (q)
            q->apply_field();
        row_tick(now);
        return;
    }
    int i = menu_.focus();
    if (i < 0 || i >= (int)row_items_.size() || row_items_[(size_t)i].line)
        return;
    RowItem it = row_items_[(size_t)i];
#ifdef FD_BOARD_A105
    if (reboot_sheet_) {
        close_row_sheet(false, now);
        if (it.title == "android")
            reboot_ask_ = true;
        else if (it.title == "recovery")
            boot_pick(BootTarget::Recovery, it.title, now);
        else if (it.title == "fastboot")
            boot_pick(BootTarget::Fastboot, it.title, now);
        else
            boot_pick(BootTarget::Reboot, it.title, now);
        return;
    }
#endif
    if (sheet_.backups) {
        close_row_sheet(false, now);
        backup_ask_ = it.path;
        return;
    }
    if (sheet_.pictures) {
        close_row_sheet(false, now);
        boot_post(BootJob::Convert, it.path);
        settings_.set_info(settings_info(), now);
        return;
    }
    if (sheet_.playlists) {
        close_row_sheet(false, now);
        if (marks_)
            marks_->set_through(it.path);
        Prefs p = prefs();
        p.play_through = PlayThrough::Playlist;
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
        if (player_)
            player_->through_changed();
        return;
    }
    if (sheet_.import) {
        close_row_sheet(false, now);
        if (q && eqs_.import(q->output(), it.path, now))
            q->sync(now);
        return;
    }
    if (sheet_.band) {
        if (it.field == EqField::Type)
            open_type_sheet(now);
        else if (q)
            q->begin_field({EqPane::ERow::Sub, sheet_.band_no, it.field, it.title, it.value});
        row_tick(now);
        return;
    }
    if (it.key == SettingsPage::Key::Update) {
        if (!settings_info().updating)
            settings_act(SettingsPage::Act::Update, now);
    } else {
        settings_.begin_field(it.key);
    }
    row_tick(now);
}

void App::row_step(int d, int64_t now)
{
    if (sheet_.type || sheet_.choice) {
        type_step(d, nav_rep_ != 0, now);
        return;
    }
    if (row_field()) {
        if (sheet_.lyrics) {
            lyrics_step(-d, false, now);
        } else if (sheet_.row) {
            settings_.field_step(-d);
        } else if (EqPane* q = band_pane(); q && q->field_step(-d, false, now)) {
            eq_changed(now);
        }
        row_tick(now);
    } else if (menu_.step(d, now, nav_rep_ != 0)) {
        over_dirty_ = true;
    }
}


void App::row_coarse(int d, int64_t now)
{
    if (sheet_.lyrics)
        lyrics_step(d, true, now);
    else if (EqPane* q = band_pane(); q && q->field_step(d, true, now))
        eq_changed(now);
    row_tick(now);
}

void App::row_tap(int i, int64_t now)
{
    menu_.list().set_focus(i, 0, now, false);
    if (sheet_.row)
        settings_act(settings_.apply_field(), now);
    else if (EqPane* q = band_pane())
        q->apply_field();
    row_tick(now);
}

bool App::row_typed(int i) const
{
    if (!rows_open() || sheet_.import || sheet_.backups || sheet_.pictures || sheet_.playlists || sheet_.type ||
        sheet_.choice || i < 0 || i >= (int)row_items_.size() || row_items_[(size_t)i].line)
        return false;
    const RowItem& it = row_items_[(size_t)i];
    if (sheet_.lyrics)
        return true;
    if (sheet_.band)
        return it.field != EqField::Type;
    return it.key >= SettingsPage::Key::Year && it.key <= SettingsPage::Key::Minute;
}

void App::row_keyboard(int i, int64_t now)
{
    if (!row_typed(i))
        return;
    RowItem it = row_items_[(size_t)i];
    if (sheet_.lyrics) {
        uint64_t id = lyr_field_.id();
        uint32_t index = lyrics_.track;
        close_row_sheet(true, now);
        row_return_ = {3};
        row_return_.track = id;
        row_return_.index = index;
        open_lyrics_keyboard(now);
        return;
    }
    if (sheet_.row) {
        close_row_sheet(true, now);
        row_return_ = {1, it.key};
        open_clock_keyboard(it.key, now);
        return;
    }
    int band = sheet_.band_no, out = sheet_.band_out;
    close_row_sheet(true, now);
    row_return_ = {2, SettingsPage::Key::None, band, out, it.field};
    eq_value_ = {EqPane::ERow::Sub, band, it.field, it.title, it.value};
    eq_value_out_ = out;
    open_eq_value(now);
}

void App::row_back(int64_t now)
{
    if (sheet_.type)
        type_close(false, true, now);
    else if (sheet_.choice)
        choice_close(false, now);
    else if (row_field())
        row_drop(now);
    else
        close_row_sheet(false, now);
}

void App::open_type_sheet(int64_t now)
{
    EqPane* q = band_pane();
    if (!q || !q->begin_field({EqPane::ERow::Sub, sheet_.band_no, EqField::Type, "type", ""}))
        return;
    sheet_.type = true;
    sheet_.title = "type";
    sheet_verbs_.clear();
    for (fa::BandType b : {fa::BandType::Off, fa::BandType::Peak, fa::BandType::LowShelf, fa::BandType::HighShelf})
        sheet_verbs_.push_back(eq_type_text(b, false));
    int cur = q->type_of(sheet_.band_no);
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now);
    menu_.value(cur < 0 ? 1 : cur, cur, true, now);
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::type_step(int d, bool hold, int64_t now)
{
    if (!menu_.step(d, now, hold))
        return;
    over_dirty_ = true;
    EqPane* q = band_pane();
    if (!hold && q && (sheet_.choice ? q->pick_set(menu_.focus(), now) : q->field_set(menu_.focus(), now)))
        eq_changed(now);
}

void App::type_close(bool keep, bool motion, int64_t now)
{
    EqPane* q = band_pane();
    sheet_.type = false;
    bool changed = false;
    if (q && keep) {
        changed = q->field_set(menu_.focus(), now);
        q->apply_field();
    } else if (q) {
        changed = q->end_field(now);
    }
    if (changed)
        eq_changed(now);
    if (!q || !q->has_band(sheet_.band_no)) {
        close_row_sheet(false, now);
        return;
    }
    sheet_.title = std::to_string(sheet_.band_no + 1);
    row_items_ = row_group();
    row_menu({SettingsPage::Key::None, EqField::Type}, now);
    over_dirty_ = true;
    if (motion) {
        over_closing_ = false;
        over_moving_ = true;
        over_start_ = now;
        motion_begin(now);
    }
}

void App::open_choice_sheet(int64_t now)
{
    EqPane* q = eq_pane();
    if (!page_settled() || over_ != Over::None || !q || !q->begin_pick())
        return;
    sheet_ = SheetTarget{};
    sheet_.choice = true;
    sheet_.band_out = q->output();
    sheet_.title = q->pick_title();
    int cur = -1;
    std::vector<bool> mixed;
    sheet_verbs_ = q->pick_words(cur, mixed);
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now);
    menu_.value(cur < 0 ? 0 : cur, cur, true, now);
    menu_.cells({}, std::move(mixed), -1);
    begin_overlay(Over::Sheet, now);
}

void App::choice_close(bool keep, int64_t now)
{
    EqPane* q = band_pane();
    bool moved = false;
    if (q && keep) {
        if (q->pick_set(menu_.focus(), now))
            eq_changed(now);
        moved = q->keep_pick();
    }
    close_row_sheet(false, now);
    if (moved && over_ == Over::Sheet && over_closing_ && !lift_owed_) {
        snapshot_page(now, snap_hide_, snap_covered_, snap_chrome_);
        fonts_.begin_frame(kGlyphCap);
    }
}

bool App::clock_busy() const
{
    return ((over_ == Over::Sheet || over_ == Over::Adjust) && sheet_.row && sheet_.row_key == SettingsPage::Key::DateTime) ||
           row_return_.kind == 1 || (kbd_.active() && kbd_.request().target == KbTarget::ClockField);
}

void App::start_sleep(int minutes, int64_t now)
{
    sleep_at_ = minutes > 0 ? now + (int64_t)minutes * 60000 : -1;
    sleep_off_at_ = -1;
    settings_.set_info(settings_info(), now);
}

void App::apply_clock(int64_t now)
{
    std::tm t = settings_.clock_apply(wall_ ? wall_() : (int64_t)time(nullptr));
    time_t s = mktime(&t);
    if (s == (time_t)-1 || (set_clock_ && !clock_to((int64_t)s, false, 0)))
        fprintf(stderr, "funeos: set clock failed\n");
    settings_.set_info(settings_info(), now);
}

void App::render_form(Canvas& c, const char* header, const char* line)
{
    c.set_clip(kScreen);
    page_ground(c, kScreen);
    Rect band{0, 0, kPortraitW, std_px(tok::headerBand)};
    c.set_clip(band);
    fonts_.draw(c, role::hubHeader.std_style(), header, (std_to_px(tok::hubEdge) + 512) >> 10,
                std_px(tok::headerXHeightBottom), kWhite, alpha256(role::hubHeader.alpha));
    c.set_clip(kScreen);
    fonts_.draw(c, role::listCount.style(), line, to64(tok::hubEdge), px(tok::queueCountBaseline), kWhite,
                alpha256(role::listCount.alpha));
}

void App::render_power(Canvas& c)
{
    render_form(c, po_update_ ? "update" : "power", po_update_ ? "starting update" : "powering off");
}

void App::render_storage(Canvas& c)
{
    bool card = storage_form_ == StoreForm::Formatting || storage_form_ == StoreForm::WorkingCard ||
                storage_form_ == StoreForm::Mounting;
    std::string line = storage_form_ == StoreForm::Mounting     ? mount_line()
                       : storage_form_ == StoreForm::Usb        ? "the host has the card"
                       : storage_form_ == StoreForm::Formatting ? "formatting"
                                                                : "working";
    render_form(c, card ? "card" : "usb", line.c_str());
    if (storage_form_ == StoreForm::Mounting) {
        draw_mount_band(c, now_, true);
        return;
    }
    if (storage_form_ != StoreForm::Usb)
        return;
    TextStyle is = sz().settingsItem.style();
    int top = px(tok::contentTop), pitch = px(sz().settingsPitch);
    int base = top + (pitch - fonts_.ascent(is.px) - fonts_.descent(is.px)) / 2 + fonts_.ascent(is.px);
    fonts_.draw(c, is, "leave storage", to64(tok::hubEdge), base, kWhite, alpha256(sz().settingsItem.alpha));
}

std::string App::mount_line() const
{
    return sys_ && sys_->card_run_record().trigger == RunTrigger::CheckCard ? "checking sd card" : "mounting sd card";
}

BandStep App::mount_step() const
{
    SdRun r = sys_ ? sys_->card_run_record() : SdRun{};
    if (r.step == RunStep::Repair)
        return {r.known ? "checking " + std::to_string(r.k) + " of " + std::to_string(r.n) : "checking"};
    if (r.step == RunStep::Scanning || (run_count_ && r.id == run_id_ && r.step == RunStep::Index))
        return {count_label((uint32_t)hub_.found(), "song", "songs"), true};
    return {"mounting"};
}

int App::mount_fill() const
{
    SdRun r = sys_ ? sys_->card_run_record() : SdRun{};
    if (r.step != RunStep::Repair || !r.known || !r.total)
        return -1;
    Rect b = mount_bar(tok::contentTop);
    uint64_t w = (uint64_t)(b.x1 - b.x0);
    return (int)std::min(w * std::min(r.done, r.total) / r.total, w * 99 / 100);
}

Rect App::mount_bar(fx top) const
{
    return {px(tok::hubEdge), px(top), px(canvas_w() - tok::hubEdge), px(top + tok::npProgressThick)};
}

Rect App::mount_text_box(fx top) const
{
    TextStyle ts = role::listCount.style();
    int base = px(top + tok::npTimeDrop);
    return {0, base - fonts_.ascent(ts.px), kPortraitW, base + fonts_.descent(ts.px) + 1};
}

namespace {

constexpr uint16_t kOpBandGround = 1, kOpBandTrack = 2, kOpBandFill = 3, kOpBandDots = 4, kBandStrip = 1, kBandDots = 2;

int gradient_a(int y);

}

Rect App::draw_band(BusyBand& b, Canvas& c, int64_t now, int fill, const BandStep& s, fx top, bool whole)
{
    Rect bar = mount_bar(top), box = mount_text_box(top);
    bool text = band_text_due(b, now, s);
    if (text) {
        b.step = s;
        b.text_at = now + ms(tok::motion_progress);
    }
    if (whole || text)
        busy_surface(c, box);
    Frame& f = band_fr_;
    f.reset(tok::color_bg, "band", (int)phase_, (int)over_, 0);
    if (!c.keyed())
        if (Op* o = f.add(OpKind::Strip, kOpBandGround)) {
            o->layer = kBandStrip;
            o->src = bar;
        }
    if (fill >= 0) {
        if (Op* o = f.add(OpKind::Fill, kOpBandTrack)) {
            o->src = bar;
            o->rgb = kWhite;
            o->a = alpha256(tok::alpha_low);
        }
        if (Op* o = f.add(OpKind::Fill, kOpBandFill)) {
            o->src = {bar.x0, bar.y0, bar.x0 + fill, bar.y1};
            o->rgb = accent();
        }
        b.next = now + ms(tok::motion_progress);
    } else {
        if (b.t0 < 0)
            b.t0 = now;
        band_src_.n = busy_dot_rects(bar, now - b.t0, band_src_.dots);
        if (Op* o = f.add(OpKind::Fill, kOpBandDots)) {
            o->layer = kBandDots;
            o->src = bar;
            o->rgb = accent();
        }
    }
    b.fill = fill;
    band_src_.y0 = bar.y0;
    c.set_clip(bar);
    FrameScratch sc;
    frame_draw(f, c, band_src_, sc);
    Rect d = bar;
    if (whole || text) {
        c.set_clip(box);
        fonts_.draw(c, role::listCount.style(), b.step.text.c_str(), to64(tok::hubEdge), px(top + tok::npTimeDrop),
                    kWhite, alpha256(role::listCount.alpha));
        d = d.unite(box);
    }
    c.set_clip(kScreen);
    return d;
}

bool App::BandSrc::rects(uint16_t id, const Rect*& out, int& count) const
{
    if (id != kBandDots)
        return false;
    out = dots;
    count = n;
    return true;
}

bool App::BandSrc::strip(uint16_t id, int row, uint32_t& rgb, int& a) const
{
    if (id != kBandStrip)
        return false;
    rgb = blend_px(tok::color_bg, accent(), gradient_a(y0 + row));
    a = 256;
    return true;
}

bool App::band_due(const BusyBand& b, int64_t now, int fill, const BandStep& s, bool pan) const
{
    if (band_text_due(b, now, s))
        return true;
    if (fill < 0)
        return pan || b.fill >= 0 || b.t0 < 0;
    if (fill == b.fill)
        return false;
    return now >= b.next || b.fill < 0;
}

bool App::band_text_due(const BusyBand& b, int64_t now, const BandStep& s)
{
    if (s.text == b.step.text)
        return false;
    return !(s.count && b.step.count) || now >= b.text_at;
}

Rect App::draw_mount_band(Canvas& c, int64_t now, bool whole)
{
    return draw_band(mount_band_, c, now, mount_fill(), mount_step(), tok::contentTop, whole);
}

bool App::mount_due(int64_t now, bool pan) const
{
    return mount_shown() && band_due(mount_band_, now, mount_fill(), mount_step(), pan);
}

uint32_t App::ask_rescan()
{
    if (!rescan_)
        return 0;
    fonts_.drop_warm();
    warm_idle_.clear();
    uint32_t n = rescan_();
    scan_req_ = std::max(scan_req_, n);
    return n;
}

void App::open_rescan(int64_t now)
{
    if (!card_mounted()) {
        show_note(sys_->card_out() ? SdNote::CardOut : SdNote::CardError, now);
        return;
    }
    uint32_t n = scan_done_ >= scan_req_ ? ask_rescan() : scan_req_;
    if (!n)
        return;
    rescan_n_ = n;
    if (!press_take(PageId::Rescan, (int)SettingsPage::Key::Rescan))
        rescan_band_ = BusyBand{};
    rescan_drawn_ = false;
    push_page(PageId::Rescan, now);
}

void App::rescan_tick(int64_t now)
{
    if (!rescan_n_ || scan_done_ < rescan_n_)
        return;
    if (phase_ != Phase::Page && phase_ != Phase::Np && phase_ != Phase::Home)
        return;
    bool pop = phase_ == Phase::Page && top() == PageId::Rescan && over_ == Over::None && !storage_ && !off_;
    if (pop && !rescan_drawn_)
        return;
    rescan_n_ = 0;
    bool failed = !scan_good_ && scan_status_ != ScanStatus::CardOut;
    if (in_stack(PageId::Rescan)) {
        if (pop) {
            pop_page(now);
        } else {
            bool shown = top() == PageId::Rescan;
            stack_remove(PageId::Rescan);
            if (shown) {
                settings_.set_info(settings_info(), now);
                full_redraw();
                if (over_ != Over::None) {
                    snapshot_page(now, over_ == Over::Dialog || over_ == Over::Guard,
                                  over_ == Over::Sheet || over_ == Over::Dialog || over_ == Over::Guard ||
                                      over_ == Over::Keyboard);
                    over_dirty_ = true;
                }
            }
        }
    }
    if (failed)
        toast_.show(now, "scan failed", "");
}

uint32_t App::ask_rebuild()
{
    if (!rebuild_)
        return 0;
    fonts_.drop_warm();
    warm_idle_.clear();
    uint32_t n = rebuild_();
    scan_req_ = std::max(scan_req_, n);
    return n;
}

bool App::rebuild_hold(int64_t now)
{
    if (phase_ != Phase::Page || top() != PageId::Settings || !page_settled() || over_ != Over::None ||
        settings_.editing() || settings_.focus_key() != SettingsPage::Key::Rescan)
        return false;
    if (!card_mounted()) {
        show_note(sys_->card_out() ? SdNote::CardOut : SdNote::CardError, now);
        return true;
    }
    format_mounted_ = card_mounted();
    format_card_ = sys_ ? sys_->card_id() : "";
    open_dialog(DialogKind::Rebuild, "read every file again?", {"rebuild", "cancel"}, 1, now);
    return true;
}

void App::open_rebuild(int64_t now)
{
    if (!card_mounted()) {
        show_note(sys_->card_out() ? SdNote::CardOut : SdNote::CardError, now);
        return;
    }
    uint32_t n = ask_rebuild();
    if (!n)
        return;
    rebuild_n_ = n;
    rebuild_ended_ = false;
    rebuild_card_ = sys_ ? sys_->card_id() : "";
    rescan_n_ = n;
    rescan_band_ = BusyBand{};
    rescan_drawn_ = false;
    push_page(PageId::Rescan, now);
}

void App::rebuild_tick(int64_t now)
{
    if (!rebuild_n_ || scan_done_ < rebuild_n_)
        return;
    if (!rebuild_ended_) {
        rebuild_ended_ = true;
        rebuild_end_ = scan_status_;
    }
    if (sys_ && sys_->card_changing())
        return;
    if (rebuild_end_ == ScanStatus::CardOut && card_mounted() && (!sys_ || sys_->card_id() == rebuild_card_))
        toast_.show(now, "scan failed", "");
    rebuild_n_ = 0;
}

void App::render_rescan(Canvas& c, int64_t now, bool bare)
{
    c.set_clip(kScreen);
    page_ground(c, kScreen);
    if (!bare)
        rescan_chrome_.draw(c, fonts_, now);
    fonts_.draw(c, role::listCount.style(), "scanning", to64(tok::hubEdge), px(tok::page_countBaseline), kWhite,
                alpha256(role::listCount.alpha));
    draw_band(rescan_band_, c, now, -1, rescan_step(), tok::page_contentTop, true);
    if (phase_ == Phase::Page)
        rescan_drawn_ = true;
}

Rect App::update_rescan(Canvas& c, int64_t now)
{
    if (!rescan_due(now))
        return {};
    return draw_band(rescan_band_, c, now, -1, rescan_step(), tok::page_contentTop, false);
}

void App::rescan_event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::TouchDown:
        rescan_touch_ = true;
        rescan_x_ = e.x;
        rescan_y_ = e.y;
        break;
    case Ev::TouchMove:
        if (rescan_touch_ && !touch_tap(rescan_x_, rescan_y_, e.x, e.y))
            rescan_touch_ = false;
        break;
    case Ev::TouchUp:
        if (rescan_touch_ && touch_tap(rescan_x_, rescan_y_, e.x, e.y) && rescan_chrome_.header_hit(rescan_x_, rescan_y_))
            user_back(now);
        rescan_touch_ = false;
        break;
    default:
        break;
    }
}

bool App::card_queue_ok() const { return player_ && player_->card_ready() && !(sys_ && sys_->card_run()); }

bool App::answer_wait() const
{
    if (!sys_ || !sys_->card_run())
        return false;
    SdRun r = sys_->card_run_record();
    return (r.trigger == RunTrigger::BootAdopt || r.trigger == RunTrigger::BootMount) && r.step != RunStep::Repair &&
           card_answer() == CardAnswer::Pending;
}

bool App::run_screen() const
{
    SdRun r = sys_->card_run_record();
    if (r.trigger != RunTrigger::BootAdopt && r.trigger != RunTrigger::BootMount)
        return true;
    return storage_ || r.step == RunStep::Repair || card_answer() == CardAnswer::No;
}

bool App::frame_held(int64_t now)
{
    if (first_draw_ < 0) {
        first_draw_ = now;
        if (sys_ && sys_->card_run())
            log_info("funeos: first drawable frame at %lld ms, run %u from %lld ms\n", (long long)now,
                     sys_->card_run_record().id, (long long)sys_->card_run_record().start);
    }
    if (gpu_force_)
        return false;
    if (held_at(now))
        return true;
    if (first_draw_ < 0 || !sys_ || !sys_->card_run())
        return false;
    SdRun r = sys_->card_run_record();
    if ((r.trigger != RunTrigger::BootAdopt && r.trigger != RunTrigger::BootMount) || r.id == boot_run_)
        return false;
    boot_run_ = r.id;
    CardAnswer a = card_answer();
    if (a == CardAnswer::Pending && r.step != RunStep::Repair)
        fprintf(stderr, "funeos: boot answer late after %lld ms\n", (long long)(now - first_draw_));
    else
        log_info("funeos: boot frame at %lld ms, answer %s, step %s\n", (long long)now,
                 a == CardAnswer::Yes ? "yes" : a == CardAnswer::No ? "no" : "pending", run_step_name(r.step));
    return false;
}

void App::card_run_tick()
{
    if (!sys_)
        return;
    SdRun r = sys_->card_run_record();
    if (!r.live || r.step == RunStep::Mount || r.step == RunStep::Repair)
        return;
    if (r.id != run_id_) {
        run_id_ = r.id;
        run_gen_ = card_gen_ ? card_gen_() : 0;
        run_want_ = mount_seq_ ? mount_seq_().want : 0;
        run_sent_ = -1;
        run_count_ = false;
    }
    CardStep s = CardStep::Done;
    if (mount_seq_) {
        MountSeq m = mount_seq_();
        if (m.gen != run_gen_ || m.done < run_want_ || m.unread || pending_ || lib_gen_ < run_gen_)
            s = CardStep::Index;
        else if (m.outcome == MountOutcome::None && m.scan_open)
            s = hub_.scanning() ? CardStep::Scanning : CardStep::Scan;
    }
    run_count_ = run_count_ || s == CardStep::Scanning;
    if ((int)s == run_sent_)
        return;
    run_sent_ = (int)s;
    sys_->set_card_step(r.id, s);
}

void App::storage_event(const Event& e, int64_t now)
{
    if (storage_form_ != StoreForm::Usb)
        return;
    fx top = tok::contentTop, bottom = tok::contentTop + sz().settingsPitch;
    switch (e.kind) {
    case Ev::KnobSelect:
        open_leave(UsbLeave::Manual, now);
        return;
    case Ev::TouchDown:
        storage_down_ = e.y >= top && e.y < bottom;
        touch_x_ = e.x;
        touch_y_ = e.y;
        return;
    case Ev::TouchUp:
        if (storage_down_ && touch_tap(touch_x_, touch_y_, e.x, e.y))
            open_leave(UsbLeave::Manual, now);
        storage_down_ = false;
        return;
    default:
        return;
    }
}

bool App::library_sheet(Kind k, uint32_t index, SheetTarget& t) const
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (!lib)
        return false;
    t.kind = k;
    t.index = index;
    t.tracks.clear();
    if (k == Kind::Song) {
        if (index >= lib->tracks())
            return false;
        t.tracks.push_back(index);
        t.title = lib->str(lib->track(index).title);
    } else if (k == Kind::Album) {
        if (index >= lib->albums())
            return false;
        const LibAlbum& a = lib->album(index);
        for (uint32_t i = 0; i < a.count; i++)
            t.tracks.push_back(lib->album_track(a.first + i));
        t.title = lib->str(a.title);
    } else {
        if (index >= lib->artists())
            return false;
        const LibArtist& a = lib->artist(index);
        for (uint32_t i = 0; i < a.count; i++)
            t.tracks.push_back(lib->artist_track(a.first + i));
        t.title = lib->str(a.name);
    }
    return true;
}

bool App::sheet_target(SheetTarget& t)
{
    t = SheetTarget{};
    sheet_verbs_.clear();
    if (phase_ == Phase::Home && qp_front_) {
        const QpTile* q = qp_.focused();
        if (!q || q->section == kPlayingSection || !marks_ || !library_sheet(q->kind, q->index, t))
            return false;
        t.qp = true;
        sheet_verbs_ = {q->section == 0 ? "unpin" : "pin to quickplay", "add to now playing"};
        return true;
    }
    if (phase_ == Phase::Np) {
        std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
        uint32_t track = np_.shown_track();
        if (!lib || track >= lib->tracks())
            return false;
        t.title = lib->str(lib->track(track).title);
        t.info = true;
        sheet_verbs_ = info_lines(*lib, track, sheet_path_row_);
        return true;
    }
    if (phase_ != Phase::Page)
        return false;
    if (top() == PageId::Eq || (top() == PageId::Bt && bt_page_.pivot() == BtPage::Eq) ||
        (top() == PageId::UsbDac && usb_dac_page_.pivot() == UsbDacPage::Eq))
        return eq_sheet(t);
    if (top() == PageId::UsbDac)
        return false;
    if (top() == PageId::Bt) {
        std::string name;
        if (!bt_page_.headset_target(sheet_bt_path_, name) && !bt_page_.phone_target(sheet_bt_path_, name))
            return false;
        t.title = name;
        t.bt = true;
        sheet_verbs_ = {"forget"};
        return true;
    }
    if (top() == PageId::Wifi) {
        t.wifi = true;
        return wifi_page_.sheet_target(t.title, sheet_verbs_);
    }
    if (top() == PageId::Apps) {
        const AppsRow* r = apps_page_.focused();
        if (!r || !r->installed)
            return false;
        t.apps = true;
        t.title = r->name;
        apps_target_ = r->id;
        if (r->removable)
            sheet_verbs_ = {"remove app", "clear data"};
        else
            sheet_verbs_ = {"clear data"};
        return true;
    }
    if (top() == PageId::Stream) {
        const StreamRow* r = stream_page_.focused();
        if (!r)
            return false;
        t.stream = true;
        t.title = r->name;
        stream_target_ = r->id;
        sheet_verbs_ = {"clear data"};
        return true;
    }
    if (top() == PageId::Queue) {
        int n = player_ ? (int)player_->slots() : 0;
        int i = queue_.pane().focus_row();
        if (i < 0 || i >= n)
            return false;
        int cur = (int)player_->slot();
        sheet_verbs_ = {"remove"};
        if (i != cur && i != cur + 1)
            sheet_verbs_.push_back("play next");
        if (i > 0)
            sheet_verbs_.push_back("move up");
        if (i < n - 1)
            sheet_verbs_.push_back("move down");
        std::shared_ptr<const Snapshot> lib = player_->library();
        if (lib && player_->track_at((uint32_t)i) < lib->tracks())
            sheet_verbs_.push_back("info");
        t.title = queue_.pane().slot(i).primary;
        t.queue = true;
        t.slot = (uint32_t)i;
        return true;
    }
    if (SvcPage* pg = svc_on(top())) {
        const SvcView* v = svc_view(pg->id());
        if (!v || !pg->sheet_row(svc_row_, svc_item_) || (svc_row_.kind == SvcRowKind::Node && !v->download))
            return false;
        t.svc_row = true;
        t.title = svc_row_.title;
        svc_target_ = pg->id();
        if (svc_row_.kind == SvcRowKind::Node) {
            sheet_verbs_ = {"remove"};
            return true;
        }
        sheet_verbs_ = {"play", "play next", "add to now playing"};
        if (svc_row_.kind != SvcRowKind::Track)
            sheet_verbs_.push_back("shuffle");
        if (v->download)
            svc_dl_items(svc_row_.flags, sheet_verbs_);
        return true;
    }
    if (top() == PageId::List) {
        uint32_t row, track;
        std::shared_ptr<const Snapshot> lib = hub_.library();
        if (!list_page_.row_target(row, track) || !lib || track >= lib->tracks())
            return false;
        int n = list_page_.rows();
        if (list_page_.writable()) {
            sheet_verbs_ = {"remove"};
            if (row > 0)
                sheet_verbs_.push_back("move up");
            if ((int)row < n - 1)
                sheet_verbs_.push_back("move down");
        }
        sheet_verbs_.push_back("info");
        t.title = lib->str(lib->track(track).title);
        t.entry = true;
        t.slot = row;
        t.index = track;
        t.source = list_page_.source();
        return true;
    }
    Kind k;
    uint32_t idx;
    Hub& hub = hub_at(top());
    if (top() == PageId::Hub && hub.pivot() == kListPivot)
        return list_sheet(hub.focused_list(), t);
    if (top() == PageId::Hub && (hub.pivot() == kGenrePivot || hub.on_folder())) {
        uint32_t start = 0;
        if (!hub.selection(t.tracks, start))
            return false;
        t.kind = Kind::Album;
        t.title = hub.pane().slot(hub.pane().focus_row()).primary;
        if (hub.pivot() == kGenrePivot)
            sheet_verbs_ = {"play", "add to now playing"};
        else
            sheet_verbs_ = {"play", "play next", "add to now playing", "shuffle"};
        sheet_verbs_.push_back("add to playlist");
        return true;
    }
    if (hub_page(top())) {
        if (!hub.target(k, idx) || !library_sheet(k, idx, t))
            return false;
        if (k == Kind::Song) {
            uint32_t start = 0;
            t.startable = hub.selection(t.tracks, start);
            t.start = start;
            t.library = t.startable && top() == PageId::Hub && hub.whole_songs();
        }
    } else if (top() == PageId::Artist) {
        if (artist_.row_target(k, idx)) {
            if (!library_sheet(k, idx, t))
                return false;
            if (k == Kind::Song) {
                artist_.selection(t.tracks, t.start);
                t.startable = true;
            }
        } else if (!library_sheet(Kind::Artist, artist_.artist(), t)) {
            return false;
        }
    } else if (top() == PageId::Playlists) {
        return list_sheet(playlists_.focused(), t);
    } else if (top() == PageId::History) {
        if (!history_.row_target(k, idx) || !library_sheet(k, idx, t))
            return false;
    } else if (top() == PageId::AlbumCol) {
        if (!albcol_.row_target(k, idx) || !library_sheet(k, idx, t))
            return false;
    } else if (top() == PageId::Album) {
        std::vector<uint32_t> rows;
        uint32_t start = 0;
        if (!album_.selection(rows, start) || !library_sheet(Kind::Song, rows[start], t))
            return false;
        t.tracks = rows;
        t.start = start;
        t.startable = true;
    } else {
        return false;
    }
    bool pinned = marks_ && marks_->pinned(t.kind, mark_key(*hub_.library(), t.kind, t.index));
    sheet_verbs_ = {"play", "play next", "add to now playing"};
    if (t.kind != Kind::Song)
        sheet_verbs_.push_back("shuffle");
    if (!t.tracks.empty())
        sheet_verbs_.push_back("add to playlist");
    if (marks_)
        sheet_verbs_.push_back(pinned ? "unpin from quickplay" : "pin to quickplay");
    if (t.kind == Kind::Song) {
        sheet_verbs_.push_back("info");
        if (top() != PageId::Album)
            sheet_verbs_.push_back("go to album");
        if (top() == PageId::Search)
            sheet_verbs_.push_back("go to artist");
        sheet_verbs_.push_back("delete");
    }
    return true;
}

bool App::art_sheet(SheetTarget& t)
{
    namespace m = proto::msg;
    t = SheetTarget{};
    sheet_verbs_.clear();
    art_names_.clear();
    art_mbids_.clear();
    if (!prefs().artist_photo || cover_shown_)
        return false;
    bool block = link_ && link_->can_ask(m::ART_BLOCK), pick = link_ && link_->can_ask(m::ART_PICK);
    if (bd_src_ && bd_shown_ && np_.backdrop_image()) {
        ArtistEntry e = bd_src_->backdrop_entry();
        if (svc_source(e.source) && e.key == bd_shown_ && e.crc == bd_shown_crc_ && e.crc && !trim(e.name).empty()) {
            std::string id = e.source.substr(4);
            const SvcView* v = svc_view(id);
            sheet_verbs_.push_back(v && !v->name.empty() ? v->name : id);
            t.lead = 1;
            sheet_verbs_.push_back("block image");
            if (pick) {
                sheet_verbs_.push_back("pick image");
                art_names_ = {e.name};
                art_mbids_ = {""};
            }
            t.art = true;
            t.title = e.name;
            art_entry_ = std::move(e);
            return true;
        }
    }
    if (!block && !pick)
        return false;
    std::vector<std::string> names, mbids;
    std::string tagged;
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t track = player_ ? player_->track() : kNone;
    if (phone_track_) {
        names = split_artists({phone_view_.artist}, "");
        tagged = phone_view_.artist;
    } else if (lib && track < lib->tracks()) {
        link_artists(*lib, track, names, mbids);
        tagged = lib->str(lib->track(track).artist);
    }
    if (bd_src_ && bd_shown_ && np_.backdrop_image()) {
        ArtistEntry e = bd_src_->backdrop_entry();
        if (e.key != bd_shown_ || e.crc != bd_shown_crc_ || !e.crc || trim(e.name).empty())
            return false;
        std::string name = e.name, mbid;
        bool tagged_mbid = false;
        for (size_t i = 0; i < names.size(); i++)
            if (artist_key(names[i]) == bd_shown_) {
                name = names[i];
                if (i < mbids.size())
                    mbid = mbids[i];
                tagged_mbid = !mbid.empty();
                break;
            }
        if (!e.source.empty()) {
            sheet_verbs_.push_back(e.credit.empty() ? e.source : e.source + ", " + e.credit);
            t.lead = 1;
        }
        if (block) {
            sheet_verbs_.push_back("block image");
            if (e.wrong && !tagged_mbid)
                sheet_verbs_.push_back("wrong artist");
        }
        if (pick) {
            sheet_verbs_.push_back("pick image");
            art_names_ = {name};
            art_mbids_ = {mbid};
        }
        t.art = true;
        t.title = e.name;
        art_entry_ = std::move(e);
        return true;
    }
    if (!pick || names.empty() || trim(tagged).empty())
        return false;
    art_names_ = names;
    art_mbids_ = mbids.size() == names.size() ? mbids : std::vector<std::string>(names.size());
    sheet_verbs_.push_back("pick image");
    t.art = true;
    t.title = trim(tagged);
    art_entry_ = ArtistEntry{};
    return true;
}

void App::art_ask(uint8_t type, uint8_t cmd, const std::string& name, const std::string& mbid, int64_t now)
{
    if (link_ && link_->ask_open()) {
        toast_.show(now, "phone busy", name);
        return;
    }
    bool sent = link_ && (type == proto::msg::ART_PICK ? link_->art_pick(name, mbid, now)
                                                       : link_->art_block(cmd, name, art_entry_.mbid, art_entry_.crc, now));
    if (!sent) {
        toast_.show(now, "phone app not linked", name);
        return;
    }
    art_ask_ = {type, cmd, name};
}

void App::open_artists(int64_t now)
{
    sheet_.art = false;
    sheet_.artists = true;
    sheet_verbs_ = art_names_;
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now);
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::link_ask_done(const LinkAnswer& a, int64_t now)
{
    now = step_time(now);
    namespace e = proto::err;
    std::string text = "phone did not answer", said = trim(cap_meta(a.body.str("text")));
    bool pick = a.type == proto::msg::ART_PICK;
    if (a.kind == LinkAnswer::Closed)
        text = "phone app not linked";
    else if (a.kind == LinkAnswer::Error && a.code == e::busy)
        text = "phone busy";
    else if (pick && a.kind == LinkAnswer::Reply)
        text = a.body.u("shown") ? "pick on phone" : "see phone notification";
    else if (pick && a.kind == LinkAnswer::Error && a.code == e::refused && !said.empty())
        text = said;
    else if (!pick && a.kind == LinkAnswer::Reply)
        text = art_ask_.cmd == proto::val::BLOCK_CMD::wrongArtist ? "marked wrong artist" : "image blocked";
    else if (!pick && a.kind == LinkAnswer::Error && a.code == e::staleRev)
        text = "photo changed";
    else if (!pick && a.kind == LinkAnswer::Error && a.code == e::notFound)
        text = "photo not on phone";
    else if (!pick && a.kind == LinkAnswer::Error && a.code == e::refused)
        text = "wrong artist not offered";
    toast_.show(now, text, art_ask_.name);
}

bool App::list_sheet(const Playlist* pl, SheetTarget& t)
{
    if (!pl)
        return false;
    t.kind = Kind::Album;
    t.tracks = pl->tracks;
    t.title = pl->name;
    t.source = pl->source;
    if (!pl->tracks.empty())
        sheet_verbs_ = {"play", "play next", "add to now playing", "shuffle"};
    sheet_verbs_.push_back("open playlist");
    if (writable_list(pl->source))
        sheet_verbs_.push_back("delete playlist");
    return true;
}

bool App::eq_sheet(SheetTarget& t)
{
    EqPane* q = eq_pane();
    if (!q || !q->value_row(eq_value_))
        return false;
    eq_value_out_ = q->output();
    t.eq = true;
    t.title = eq_value_.title;
    sheet_verbs_ = {"type value"};
    return true;
}

void App::open_sheet(int64_t now)
{
    const StreamRow* sr = page_settled() && top() == PageId::Stream ? stream_page_.focused() : nullptr;
    if (sr && svc_view(sr->id)) {
        open_svc_sheet(sr->id, now);
        return;
    }
    if (rebuild_hold(now))
        return;
    if (!page_settled() || over_ != Over::None || !sheet_target(sheet_))
        return;
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, sheet_.info, sheet_.info ? sheet_path_row_ : -1,
               sheet_.wifi || sheet_.stream || sheet_.apps);
    begin_overlay(Over::Sheet, now);
}

void App::run_sheet_verb(const std::string& verb, int64_t now)
{
    if (sheet_.art) {
        if (verb == "block image" && svc_source(art_entry_.source)) {
            if (bd_src_ && bd_src_->block_svc(art_entry_.name))
                toast_.show(now, "image blocked", art_entry_.name);
        } else if (verb == "pick image" && !art_names_.empty())
            art_ask(proto::msg::ART_PICK, 0, art_names_[0], art_mbids_[0], now);
        else if (verb == "block image" || verb == "wrong artist")
            art_ask(proto::msg::ART_BLOCK,
                    verb == "wrong artist" ? proto::val::BLOCK_CMD::wrongArtist : proto::val::BLOCK_CMD::blockImage,
                    art_entry_.name, "", now);
        return;
    }
    if (sheet_.wifi) {
        wifi_page_.sheet_verb(verb);
        return;
    }
    if (sheet_.svc_row) {
        svc_row_verb(verb, now);
        return;
    }
    if (verb == "forget") {
        if (const BtDevice* d = bt_device(bt_, sheet_bt_path_))
            eqs_.forget_headset(d->address, now);
        bt_post(BtCommand::Forget, sheet_bt_path_);
        return;
    }
    if (sheet_.entry) {
        run_entry_verb(verb, now);
        return;
    }
    if (sheet_.queue) {
        run_queue_verb(verb, sheet_.slot, now);
        return;
    }
    std::vector<uint32_t> one = sheet_.tracks;
    if (sheet_.startable && sheet_.kind == Kind::Song && sheet_.start < one.size())
        one = {one[sheet_.start]};
    std::string whole = sheet_.library ? std::string(kLibraryOrigin) : sheet_.source;
    if (verb == "play") {
        PlayReq r{sheet_.tracks, sheet_.start, false, !sheet_.startable, whole};
        if (player_)
            local_play(std::move(r), [this](bool ok, int64_t at) {
                if (ok)
                    poll_player(at);
            }, now);
    } else if (verb == "play next" || verb == "add to now playing") {
        add_tracks(one, verb == "play next", sheet_.title, now, sheet_.source);
    } else if (verb == "shuffle") {
        if (player_)
            local_play({sheet_.tracks, 0, true, true, whole}, [this](bool ok, int64_t at) {
                if (ok)
                    poll_player(at);
            }, now);
    } else if (marks_ && hub_.library()) {
        marks_->pin(sheet_.kind, mark_key(*hub_.library(), sheet_.kind, sheet_.index), verb == "pin to quickplay");
    }
}

bool App::pressed_item() const
{
    if (phase_ == Phase::Home)
        return qp_front_ && !touch_menu_ && qp_.pressed_tile();
    if (phase_ == Phase::Np)
        return np_.title_pressed();
    if (phase_ != Phase::Page)
        return false;
    switch (top()) {
    case PageId::Hub:
    case PageId::Search:
        return hub_at(top()).pressed_item();
    case PageId::Artist:
        return artist_.pressed_item();
    case PageId::Album:
        return album_.pressed_item();
    case PageId::AlbumCol:
        return albcol_.pressed_item();
    case PageId::Queue:
        return queue_.pressed_item();
    case PageId::Settings:
        return settings_.pressed_item();
    case PageId::Playlists:
        return playlists_.pressed_item();
    case PageId::History:
        return history_.pressed_item();
    case PageId::Eq:
        return eq_.pressed_item();
    case PageId::Bt:
        return bt_page_.pressed_item();
    case PageId::UsbDac:
        return usb_dac_page_.pressed_item();
    case PageId::List:
        return list_page_.pressed_item();
    case PageId::Wifi:
        return wifi_page_.pressed_item();
    case PageId::Stream:
        return stream_page_.pressed_item();
    case PageId::Apps:
        return apps_page_.pressed_item();
    case PageId::Service:
        return svc_page_.pressed_item();
    case PageId::SvcArtist:
        return svc_artist_.pressed_item();
    case PageId::SvcAlbum:
        return svc_album_.pressed_item();
    case PageId::SvcLogin:
        return false;
    case PageId::Np:
    case PageId::CompanionPair:
    case PageId::Rescan:
        return false;
    }
    return false;
}

void App::cancel_touch()
{
    take_touch();
    swipe_.cancel();
    pan_end(false, now_);
    if (lock_shown_ && lock_.committing() && !lock_.dragging())
        lock_end();
    else
        lock_.rest();
}

void App::volume_sync()
{
    if (over_ == Over::Volume && player_)
        vol_.anchor(player_->percent());
}

void App::touch_cut(int64_t now)
{
    cancel_touch();
    if (over_ == Over::Volume && vol_.owns()) {
        vol_.cancel(now);
        over_dirty_ = true;
    }
}

void App::take_touch(bool np)
{
    if (pdrag_) {
        pdrag_ = false;
        with_pivot_page(pdrag_id_, [](auto& pg) { pg.pivot_drop(); });
    }
    qp_.cancel();
    jump_.cancel_touch();
    hub_.cancel_touch();
    search_hub_.cancel_touch();
    artist_.cancel_touch();
    album_.cancel_touch();
    albcol_.cancel_touch();
    queue_.cancel_touch();
    settings_.cancel_touch();
    playlists_.cancel_touch();
    list_page_.cancel_touch();
    history_.cancel_touch();
    eq_.cancel_touch();
    bt_page_.cancel_touch();
    usb_dac_page_.cancel_touch();
    pair_page_.cancel_touch();
    wifi_page_.cancel_touch();
    stream_page_.cancel_touch();
    apps_page_.cancel_touch();
    rescan_touch_ = false;
    svc_page_.cancel_touch();
    svc_artist_.cancel_touch();
    svc_album_.cancel_touch();
    svc_login_.cancel_touch();
    if (np)
        np_.cancel_touch();
    kbd_.cancel_touch();
    home_press_.drop();
    home_items_.drop();
    home_lit_.up();
    home_glow_.clear();
    home_back_glow_.clear();
    if (home_drag_) {
        home_drag_ = false;
        home_scroll_.release(now_, 0);
    }
    if (touch_down_ && menu_.pressed() >= 0) {
        menu_.press(-1);
        over_dirty_ = true;
    }
    touch_down_ = touch_menu_ = lp_armed_ = exit_hold_ = toast_touch_ = false;
    menu_.set_held(false);
    release_thumbs(now_);
    toast_.reset();
    touch_item_ = -1;
    row_lp_ = -1;
    hdr_hold_at_ = -1;
    if (press_chrome_) {
        press_chrome_->drop();
        if (press_chrome_->pressed() == Chrome::kNoPress)
            press_clear();
    }
    if (bar_slot_ >= 0)
        nav_.press.cancel(now_);
    bar_touch_ = false;
    bar_slot_ = -1;
    held_tap_ = false;
}

void App::motion_begin(int64_t now, bool np)
{
    if (pan_drag_ && !pan_moving_)
        pan_drop();
    motion_at_ = ev_ms_ >= 0 ? ev_ms_ : now;
    motion_seq_++;
    turn_motion_ = turning() || over_motion() || panning();
    vol_due_ = false;
    take_touch(np);
    nav_rep_ = nav_rep_bit_ = 0;
    note_shown(motion_at_);
    if (!held_.empty())
        held_due_ = true;
}

void App::motion_end(int64_t now)
{
    note_shown(now);
    if (!held_.empty())
        held_due_ = true;
}

void App::note_shown(int64_t at)
{
    shown_[shown_n_] = {at, phase_, over_};
    shown_n_ = (shown_n_ + 1) % kShown;
}

App::Shown App::shown_at(int64_t t) const
{
    Shown s{t, phase_, over_};
    for (int i = 1; i <= kShown; i++) {
        const Shown& r = shown_[(shown_n_ + kShown - i) % kShown];
        if (r.at < 0)
            break;
        s = r;
        if (r.at <= t)
            break;
    }
    return s;
}

void App::hold_presses(int64_t now)
{
    home_press_.hold(now);
    home_items_.hold(now);
    qp_.hold_presses(now);
    np_.hold_presses(now);
    hub_.hold_presses(now);
    search_hub_.hold_presses(now);
    artist_.hold_presses(now);
    album_.hold_presses(now);
    albcol_.hold_presses(now);
    queue_.hold_presses(now);
    playlists_.hold_presses(now);
    list_page_.hold_presses(now);
    history_.hold_presses(now);
    apps_page_.hold_presses(now);
    bt_page_.hold_presses(now);
    pair_page_.hold_presses(now);
    wifi_page_.hold_presses(now);
    svc_page_.hold_presses(now);
    svc_artist_.hold_presses(now);
    svc_album_.hold_presses(now);
}

bool App::presses_rest(int64_t now) const
{
    return home_press_.rest(now) && home_items_.rest(now) && qp_.presses().rest(now) && np_.presses_rest(now) &&
           hub_.presses_rest(now) && search_hub_.presses_rest(now) && artist_.presses_rest(now) &&
           album_.presses_rest(now) && albcol_.presses_rest(now) && queue_.presses_rest(now) &&
           playlists_.presses_rest(now) && list_page_.presses_rest(now) && history_.presses_rest(now) &&
           stream_page_.presses_rest(now) && apps_page_.presses_rest(now) &&
           bt_page_.presses_rest(now) && pair_page_.presses_rest(now) && wifi_page_.presses_rest(now) &&
           svc_page_.presses_rest(now) && svc_artist_.presses_rest(now) && svc_album_.presses_rest(now);
}

int App::play_state() const { return !player_ || player_->empty() ? 0 : player_->playing() ? 1 : 2; }

void App::reset_presses()
{
    home_items_.reset();
    toast_.reset();
    qp_.reset_presses();
    jump_.reset_presses();
    hub_.reset_presses();
    search_hub_.reset_presses();
    artist_.reset_presses();
    album_.reset_presses();
    albcol_.reset_presses();
    queue_.reset_presses();
    playlists_.reset_presses();
    list_page_.reset_presses();
    history_.reset_presses();
    bt_page_.reset_presses();
    wifi_page_.reset_presses();
}

void App::select_edge(bool down, int64_t now)
{
    if (!down) {
        home_items_.key_up(now);
        qp_.key_up(now);
        jump_.key_up(now);
        hub_.key_up(now);
        search_hub_.key_up(now);
        artist_.key_up(now);
        album_.key_up(now);
        albcol_.key_up(now);
        queue_.key_up(now);
        playlists_.key_up(now);
        list_page_.key_up(now);
        history_.key_up(now);
        bt_page_.key_up(now);
        pair_page_.key_up(now);
        wifi_page_.key_up(now);
        settings_.key_up();
        eq_.eq_pane().key_up();
        usb_dac_page_.key_up();
        return;
    }
    if (off_ || storage_ || saver_.shown() || lock_shown_ || kbd_.active())
        return;
    if (over_ == Over::Jump && !over_moving_) {
        jump_.key_down(now);
        over_dirty_ = true;
        return;
    }
    if (over_ != Over::None)
        return;
    if (phase_ == Phase::Home && !pan_moving_) {
        if (qp_front_) {
            qp_.key_down(now);
            front_dirty_ = true;
        } else {
            home_items_.key_down(focus_, true, now);
            home_glow_.down(focus_, now);
        }
        return;
    }
    if (phase_ != Phase::Page)
        return;
    switch (top()) {
    case PageId::Hub:
    case PageId::Search:
        hub_at(top()).key_down(now);
        break;
    case PageId::Artist:
        artist_.key_down(now);
        break;
    case PageId::Album:
        album_.key_down(now);
        break;
    case PageId::AlbumCol:
        albcol_.key_down(now);
        break;
    case PageId::Queue:
        queue_.key_down(now);
        break;
    case PageId::Playlists:
        playlists_.key_down(now);
        break;
    case PageId::List:
        list_page_.key_down(now);
        break;
    case PageId::History:
        history_.key_down(now);
        break;
    case PageId::Bt:
        bt_page_.key_down(now);
        break;
    case PageId::CompanionPair:
        pair_page_.key_down(now);
        break;
    case PageId::Wifi:
        wifi_page_.key_down(now);
        break;
    case PageId::Settings:
        settings_.key_down(now);
        break;
    case PageId::Eq:
        eq_.eq_pane().key_down(now);
        break;
    case PageId::UsbDac:
        usb_dac_page_.key_down(now);
        break;
    default:
        break;
    }
}

void App::seek_hold(const Event& e, int64_t now)
{
    if (!player_ || player_->empty() || dac_held() || !card_queue_ok())
        return;
    seek_holds_ |= hold_bit(e.kind);
    seek_dir_ = e.kind == Ev::NextHold || e.kind == Ev::RemoteFf ? 1 : -1;
    seek_track_ = player_->track();
    seek_pos_ = player_->position_ms();
    seek_next_ = e.ms;
    seek_tick(now);
}

void App::seek_tick(int64_t now)
{
    if (seek_dir_ && (!player_ || player_->track() != seek_track_))
        seek_dir_ = 0;
    while (seek_dir_ && now >= seek_next_) {
        int64_t from = seek_pos_, dur = player_->duration_ms();
        if (seek_dir_ > 0 && dur <= 0) {
            seek_dir_ = 0;
            break;
        }
        int64_t to = std::max<int64_t>(0, from + seek_dir_ * ms(tok::seekTickStepMs));
        if (seek_dir_ > 0 && dur > 0)
            to = std::max(from, std::min(dur - ms(tok::seekEndMarginMs), to));
        if (to != from) {
            player_->seek_ms(to);
            np_.invalidate();
        }
        seek_pos_ = to;
        seek_next_ += ms(tok::seekTickMs);
    }
}

void App::long_press(int64_t now)
{
    lp_armed_ = false;
    if (row_lp_ >= 0) {
        int i = row_lp_;
        row_lp_ = -1;
        if (!off_ && over_ == Over::Sheet && !over_moving_ && row_typed(i)) {
            touch_down_ = false;
            row_keyboard(i, now);
        }
        return;
    }
    if (off_ || over_ != Over::None)
        return;
    reset_presses();
    if (phase_ == Phase::Np && np_.backdrop_pressed()) {
        if (!art_sheet(sheet_))
            return;
        cancel_touch();
        np_.clear_title_focus();
        menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, false, -1, false, sheet_.lead);
        begin_overlay(Over::Sheet, now);
        return;
    }
    if (!pressed_item())
        return;
    if (rebuild_hold(now)) {
        cancel_touch();
        return;
    }
    SheetTarget t;
    if (!sheet_target(t))
        return;
    cancel_touch();
    if (phase_ == Phase::Np)
        np_.clear_title_focus();
    open_sheet(now);
}

void App::open_jump(int64_t now)
{
    bool col = top() == PageId::AlbumCol;
    if (phase_ != Phase::Page || (!hub_page(top()) && !col) || over_ != Over::None)
        return;
    bool avail[kSectionCount];
    if (col)
        albcol_.sections(avail);
    else
        hub_at(top()).sections(avail);
    int section = col ? albcol_.focus_section() : hub_at(top()).focus_section();
    jump_.open(avail, section);
    begin_overlay(Over::Jump, now);
    if (prep_take(Over::Jump, col ? std::string() : jump_key(avail, section, surface_bottom()))) {
        jump_.track_thumb(now);
        jump_decos(now);
    }
}

void App::albcol_pick_letter(int section, int64_t now)
{
    if (top() == PageId::AlbumCol) {
        albcol_.jump(section, now);
    } else if (top() == PageId::Hub && hub_.pivot() == kAlbumPivot) {
        albcol_pending_ = section;
        return;
    } else {
        jump_pick_ = section;
        return;
    }
    snapshot_page(now, false, false);
}

void App::albcol_settle()
{
    if (albcol_pending_ >= 0)
        albcol_due_ = true;
}

void App::albcol_fire(int64_t now)
{
    if (!albcol_due_)
        return;
    int section = albcol_pending_;
    albcol_drop();
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (phase_ != Phase::Page || top() != PageId::Hub || over_ != Over::None || hub_.pivot() != kAlbumPivot || !lib)
        return;
    bool avail[kSectionCount];
    hub_.sections(avail);
    if (section < 0 || section >= kSectionCount || !avail[section])
        return;
    albcol_.open(lib, &hub_, section, now);
    push_page(PageId::AlbumCol, now);
}

bool App::albcol_drop()
{
    bool held = albcol_pending_ >= 0 || albcol_due_;
    albcol_pending_ = -1;
    albcol_due_ = false;
    return held;
}

void App::close_overlay(int64_t now)
{
    if (over_ == Over::None || over_closing_)
        return;
    if (over_ == Over::Jump)
        jump_.stop_scroll();
    if (menu_.glow_key() >= 0)
        over_dirty_ = true;
    menu_.drop_glow();
    back_ms_ = -1;
    if (over_motion() && now <= over_start_) {
        over_closing_ = true;
        overlay_settle(now);
        return;
    }
    if (over_motion() && now - over_start_ < overlay_dur()) {
        int64_t e = now - over_start_;
        fx t = progress(e, overlay_dur());
        if (over_ == Over::Dialog) {
            int hide = ms(tok::motion_dialogHide);
            back_o_ = curve(Curve::Pop, t);
            back_from_ = fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t));
            back_ms_ = back_o_ >= kOne ? hide
                       : back_o_ <= 0  ? 0
                                       : hide - (int)std::min<int64_t>(
                                                    hide, std::lround(-hide / 10.0 * std::log2((double)back_o_ / kOne)));
        }
    }
    if (over_ == Over::Jump) {
        jump_.lift();
        jump_decos(now);
        JumpLook l = over_moving_ ? jump_look(now - over_start_) : JumpLook{0, kOne, 0};
        jump_dy0_ = l.dy;
        jump_a0_ = l.alpha;
        jump_p0_ = l.page;
    } else if (over_ == Over::Keyboard) {
        kb_from_ = over_moving_ ? kb_look(now - over_start_) : PanelLook{0, kOne};
    } else if (over_ == Over::Sheet) {
        sheet_from_ = over_moving_ ? sheet_in(now - over_start_) : SheetLook{};
    }
    over_closing_ = true;
    over_moving_ = true;
    over_start_ = now;
    motion_begin(now);
    if (lift_) {
        lift_->drop(now, std::min(overlay_dur(), ms(tok::motion_scroll)), Curve::Decel);
        lifting_ = lift_owed_ = lift_->moving();
    }
    if (back_ms_ < 0 && (over_ == Over::Dialog || over_ == Over::Guard || (over_ == Over::Keyboard && !lift_owed_)))
        snapshot_page(now, false, false);
}

bool App::overlay_settle(int64_t now)
{
    over_moving_ = false;
    if (over_closing_) {
        bool jump = over_ == Over::Jump, kbd = over_ == Over::Keyboard;
        over_ = Over::None;
        over_closing_ = rise_tag_ = lift_owed_ = hold_drawn_ = false;
        lift_band_ = {};
        if (kbd && !kbd_.active() && kbd_.request().kind == KbKind::Password) {
            kbd_.wipe();
            layer1_gen_++;
            Canvas lc = layer_canvas(layer_[1]);
            lc.set_clip(kScreen);
            lc.fill(kScreen, tok::color_bgElevated);
        }
        if (jump)
            albcol_settle();
        else
            albcol_drop();
        int pick = std::exchange(jump_pick_, -1);
        if (jump && pick >= 0 && phase_ == Phase::Page && hub_page(top()))
            hub_at(top()).jump(pick, now);
        full_ = page_full_ = front_dirty_ = true;
        motion_end(now);
        return false;
    }
    motion_end(now);
    over_dirty_ = true;
    return true;
}

void App::overlay_land(int64_t now)
{
    if (lift_open_ && !over_closing_)
        lift_opener(now);
    if (lifting_ && lift_ && !over_closing_) {
        lift_->grab(now);
        lifting_ = false;
        snapshot_page(now, false, over_ == Over::Sheet);
        fonts_.begin_frame(kGlyphCap);
    }
    bool closing = over_closing_;
    overlay_settle(now);
    if (!closing)
        return;
    if (lift_) {
        lift_->drop(now, 0, Curve::EaseIn);
        lift_ = nullptr;
        lifting_ = false;
    }
    if (row_reopen(now) && over_motion())
        overlay_land(now);
}

bool App::row_reopen(int64_t now)
{
    if (!row_return_.kind || over_ != Over::None || kbd_.active() || !page_settled())
        return false;
    RowReturn r = row_return_;
    row_return_ = {};
    own_open_ = true;
    if (r.kind == 1 && phase_ == Phase::Page && top() == PageId::Settings)
        open_row_sheet(SettingsPage::Key::DateTime, r.key, now);
    if (r.kind == 2 && phase_ == Phase::Page)
        open_band_sheet(r.band, r.out, r.field, now);
    if (r.kind == 3 && r.track && lyrics_id() == r.track)
        open_lyrics_sheet(now);
    if (r.adjust && over_ == Over::Sheet && rows_open()) {
        row_accept(now);
        if (row_field())
            open_adjust(Adj::Field, now);
    }
    own_open_ = false;
    return over_ != Over::None;
}

void App::open_keyboard(KbRequest r, int64_t now)
{
    if (!page_settled() || over_ != Over::None || storage_)
        return;
    land_saver();
    saver_touch_ = false;
    begin_overlay(Over::Keyboard, now);
    kbd_.open(std::move(r));
}

bool App::secret(Rect& r) const
{
    bool under = (over_ == Over::Dialog || lock_shown_) && kbd_.active();
    if ((over_ != Over::Keyboard && !under) || !kbd_.secret(r))
        return false;
    if (over_moving_)
        r = kScreen;
    return over_moving_ || over_ == Over::Keyboard || (lock_shown_ && lock_.drawn_offset() > 0);
}

bool App::password_up() const
{
    return kbd_.request().kind == KbKind::Password && (kbd_.active() || over_ == Over::Keyboard);
}

bool App::pad_keyboard() const
{
    return over_ == Over::Keyboard && kbd_.active() && !over_closing_;
}

void App::resume_keyboard()
{
    if (over_ != Over::None || !kbd_.active() || pair_wait_ || !page_settled() || lock_shown_)
        return;
    over_ = Over::Keyboard;
    over_moving_ = over_closing_ = rise_tag_ = false;
    over_dirty_ = true;
    toast_drawn_ = false;
}

void App::close_keyboard(int64_t now)
{
    kbd_.close(true);
    close_overlay(now);
}

void App::keyboard_act(Keyboard::Act a, int64_t now)
{
    switch (a) {
    case Keyboard::Act::None:
        return;
    case Keyboard::Act::Redraw:
        over_dirty_ = true;
        return;
    case Keyboard::Act::Refused:
        toast_.show(now, kbd_.request().title, kbd_.refusal());
        over_dirty_ = true;
        return;
    case Keyboard::Act::Back:
        if (kbd_.request().target == KbTarget::Search) {
            search_due_ = -1;
            if (search_query_.empty())
                pop_page(now);
            else
                close_keyboard(now);
            return;
        }
        if (kbd_.edited()) {
            discard_slot_ = -1;
            open_dialog(DialogKind::Discard, "discard text?", {"discard", "keep"}, 1, now);
        } else {
            close_keyboard(now);
        }
        return;
    case Keyboard::Act::Done: {
        KbTarget target = kbd_.request().target;
        std::string text = kbd_.text(), title = kbd_.request().title;
        bool edited = kbd_.edited();
        if (target == KbTarget::SvcSearch) {
            close_keyboard(now);
            if (top() == PageId::Service)
                svc_page_.search(text, now);
            return;
        }
        if (target == KbTarget::Search) {
            search_query_ = text;
            search_due_ = -1;
            search_land_ = true;
            run_search(now);
            close_keyboard(now);
            return;
        }
        if (target == KbTarget::WifiSsid) {
            kbd_.close();
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            if (wifi_page_.typed(target, text) == WifiPage::Act::Security)
                open_wifi_security(now);
            return;
        }
        close_keyboard(now);
        if (target == KbTarget::DevEcho && kbd_.request().kind == KbKind::Text)
            toast_.show(now, title, text);
        if (target == KbTarget::WifiPassword)
            wifi_page_.typed(target, text);
        if (target == KbTarget::EqRename && eqs_.rename_preset(eq_rename_, text, now))
            eq_changed(now);
        if (target == KbTarget::EqValue && edited) {
            EqPane* q = eq_pane();
            EqField f = eq_value_.kind == EqPane::ERow::Sub ? eq_value_.field : EqField::Gain;
            int v = 0;
            if (q && q->output() == eq_value_out_ && eq_parse(f, eq_value_.kind == EqPane::ERow::Preamp, text, v) &&
                q->apply(eq_value_, v, now))
                eq_changed(now);
        }
        if (target == KbTarget::LyricsOffset && edited) {
            std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
            int32_t v = 0;
            uint32_t i = row_return_.index;
            if (lib && (i >= lib->tracks() || lib->track(i).id != row_return_.track))
                i = link_tracks(*lib, {row_return_.track})[0];
            if (lyr_offset_parse(text, v) && lib && i < lib->tracks())
                set_lyric_offset(i, v, false, now);
        }
        if (target == KbTarget::Balance && edited) {
            int h = 0, b = settings_.prefs().balance;
            if (balance_parse(text, h)) {
                if (title == "left db")
                    b = h < 0 ? -h : b > 0 ? 0 : b;
                else
                    b = h < 0 ? h : b < 0 ? 0 : b;
                if (settings_.set_balance(b, now))
                    settings_act(SettingsPage::Act::Changed, now);
            }
        }
        if (target == KbTarget::ClockField && settings_value_ != SettingsPage::Key::None) {
            settings_.clock_typed(settings_value_, atoi(text.c_str()));
            apply_clock(now);
        }
        return;
    }
    }
}

bool App::keyboard_pad(const Event& e, int64_t now)
{
    if (e.pad == PadKey::None)
        return false;
    if (!pad_keyboard())
        return pad_only(e);
    if (!e.pad_kb)
        return true;
    if (!over_moving_)
        keyboard_act(kbd_.pad(kb_pad(e.pad), e.pad_rep, now), now);
    return true;
}

bool App::pad_event(Event& e, int64_t now)
{
    PadKey k = e.pad;
    if (k == PadKey::None)
        return false;
    bool knob = pad_knob(e.kind), tab = k == PadKey::L1 || k == PadKey::R1;
    int d = k == PadKey::Right || k == PadKey::R1 || k == PadKey::R2 ? 1 : -1;
    if (saver_.shown() && over_ == Over::None) {
        if (knob)
            return false;
        hide_saver(now, Hide::Wake);
        return true;
    }
    if (over_ != Over::None) {
        if (over_ == Over::Jump && jump_.pad(k, now))
            return true;
        if (over_ == Over::Adjust && (k == PadKey::Left || k == PadKey::Right)) {
            tab_tap(d, d, e.ms, now);
            return true;
        }
        return !knob;
    }
    if (storage_)
        return !knob;
    if (np_phase(phase_) && phase_ != Phase::Np)
        return e.kind != Ev::KnobDouble;
    if (phase_ == Phase::Np) {
        if (e.kind == Ev::PadHold || e.kind == Ev::PadUp) {
            if (e.kind == Ev::PadHold || !e.pad_rep)
                pad_seek(d, e.kind == Ev::PadHold ? ms(tok::seekTickStepMs) : ms(tok::seekStepMs),
                         e.kind == Ev::PadHold && e.pad_rep);
            return true;
        }
        switch (k) {
        case PadKey::Up:
        case PadKey::Down:
        case PadKey::Left:
        case PadKey::Right:
        case PadKey::Accept:
            np_.set_slide_ok(!dac_held());
            switch (np_.pad(k, now)) {
            case NowPlaying::Act::Queue:
                open_queue(now);
                break;
            case NowPlaying::Act::Favorite:
                toggle_favorite(now);
                break;
            default:
                break;
            }
            return true;
        case PadKey::Context:
            transport({Ev::Play, e.ms, 0, 0, Src::Remote}, now);
            return true;
        case PadKey::Y:
            if (lyrics_any() || np_.lyrics_mode())
                lyrics_toggle_key(now, false);
            else
                open_queue(now);
            return true;
        case PadKey::Select:
            open_queue(now);
            return true;
        case PadKey::L1:
        case PadKey::R1:
            np_skip({k == PadKey::L1 ? Ev::Prev : Ev::Next, e.ms, 0, 0, Src::Remote}, now);
            return true;
        case PadKey::Start:
            np_back(now);
            return true;
        default:
            return !knob;
        }
    }
    if (k == PadKey::Start && (phase_ == Phase::Home || phase_ == Phase::Page)) {
        open_now_playing(now);
        return true;
    }
    if (k == PadKey::Context && (phase_ == Phase::Home || phase_ == Phase::Page)) {
        open_sheet(now);
        return true;
    }
    if (phase_ == Phase::Home && qp_front_) {
        if (k == PadKey::R1 || ((k == PadKey::Up || k == PadKey::Down || k == PadKey::Left || k == PadKey::Right) &&
                                !pan_drag_ && !qp_.pad(k, now))) {
            key_pan(false, now);
            return true;
        }
        front_dirty_ = true;
        return !knob || k == PadKey::Up || k == PadKey::Down;
    }
    if (phase_ == Phase::Home) {
        if (k == PadKey::Left || k == PadKey::L1 || k == PadKey::Select)
            key_pan(true, now);
        else if (k == PadKey::Y)
            shuffle_library(now);
        else if (e.kind == Ev::Pad && (k == PadKey::L2 || k == PadKey::R2)) {
            move_focus(d < 0 ? 0 : home_items_count() - 1, now);
            home_into(now);
            knob_focus(now, true);
        }
        return !knob;
    }
    if (phase_ != Phase::Page)
        return !knob;
    if (tab && top() == PageId::Settings && settings_.editing()) {
        settings_.confirm(now);
        tab_tap(d, d, e.ms, now);
        return true;
    }
    if ((k == PadKey::Left || k == PadKey::Right) && top() == PageId::Settings && settings_.editing()) {
        e.kind = k == PadKey::Right ? Ev::KnobCw : Ev::KnobCcw;
        e.pad = PadKey::None;
        return false;
    }
    return pad_page(e, now) || (!knob && !tab);
}

bool App::pad_page(const Event& e, int64_t now)
{
    PadKey k = e.pad;
    PageId id = top();
    int d = k == PadKey::R2 ? 1 : -1;
    if (k == PadKey::Up || k == PadKey::Down || k == PadKey::Left || k == PadKey::Right) {
        if (hub_page(id))
            return hub_at(id).pad(k, now);
        if (id == PageId::Artist)
            return artist_.pad(k, now);
        return k == PadKey::Left || k == PadKey::Right;
    }
    if (e.kind == Ev::Pad && (k == PadKey::L2 || k == PadKey::R2)) {
        ListView* l = id == PageId::Artist && artist_.on_rings() ? nullptr : list_view(id);
        if (l)
            l->page_by(d, now);
        return true;
    }
    if (k == PadKey::Select) {
        bool avail[kSectionCount] = {};
        if (id == PageId::Album || id == PageId::Artist) {
            if (player_ && page_settled()) {
                queue_.open(hub_.library(), player_, now);
                push_page(PageId::Queue, now);
            }
        } else if (hub_page(id) || id == PageId::AlbumCol) {
            if (hub_page(id))
                hub_at(id).sections(avail);
            else
                albcol_.sections(avail);
            if (std::find(avail, avail + kSectionCount, true) != avail + kSectionCount)
                open_jump(now);
        }
        return true;
    }
    if (k == PadKey::Y) {
        SheetTarget t;
        if (id == PageId::Album && page_settled() && library_sheet(Kind::Album, album_.album(), t))
            add_tracks(t.tracks, false, t.title, now, t.source);
        else if (id == PageId::Artist && artist_.on_rings())
            detail_act(artist_, DetailPage::Act::Shuffle, now);
        else
            pad_add(now);
        return true;
    }
    return false;
}

void App::pad_add(int64_t now)
{
    if (!page_settled() || !sheet_target(sheet_) ||
        std::find(sheet_verbs_.begin(), sheet_verbs_.end(), "add to now playing") == sheet_verbs_.end())
        return;
    run_sheet_verb("add to now playing", now);
}

void App::pad_seek(int dir, int64_t step, bool cont)
{
    if (!player_ || player_->empty() || dac_held() || !card_queue_ok())
        return;
    int64_t from = cont && pad_seek_track_ == player_->track() ? pad_seek_pos_ : player_->position_ms();
    int64_t dur = player_->duration_ms();
    if (dir > 0 && dur <= 0)
        return;
    int64_t to = std::max<int64_t>(0, from + dir * step);
    if (dir > 0)
        to = std::max(from, std::min(dur - ms(tok::seekEndMarginMs), to));
    if (to != from) {
        player_->seek_ms(to);
        np_.invalidate();
    }
    pad_seek_track_ = player_->track();
    pad_seek_pos_ = to;
}

void App::wifi_act(WifiPage::Act a, int64_t now)
{
    switch (a) {
    case WifiPage::Act::Back:
        pop_page(now);
        return;
    case WifiPage::Act::Info:
        open_wifi_info(now);
        return;
    case WifiPage::Act::Keyboard:
        open_keyboard(wifi_page_.keyboard(), now);
        return;
    case WifiPage::Act::Security:
        open_wifi_security(now);
        return;
    case WifiPage::Act::None:
        return;
    }
}

void App::open_wifi_info(int64_t now)
{
    bool shown = over_ == Over::Sheet;
    if (!shown && (!page_settled() || over_ != Over::None))
        return;
    sheet_ = SheetTarget{};
    sheet_.info = sheet_.wifi = true;
    wifi_page_.info(sheet_.title, sheet_verbs_, sheet_path_row_);
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, true, sheet_path_row_, true);
    if (!shown) {
        begin_overlay(Over::Sheet, now);
        return;
    }
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::open_wifi_security(int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return;
    sheet_ = SheetTarget{};
    sheet_.wifi = true;
    sheet_.title = wifi_shown(wifi_page_.typed_ssid());
    sheet_verbs_ = {"open", "password"};
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, false, -1, true);
    begin_overlay(Over::Sheet, now);
}

void App::accept_menu(int64_t now)
{
    if (over_ == Over::Dialog) {
        dialog_accept(now);
        return;
    }
    if (over_ == Over::Sheet && rows_open()) {
        row_accept(now);
        return;
    }
    if (over_ == Over::Sheet && sheet_.info)
        return;
    if (over_ == Over::Sheet && sheet_.value) {
        value_pick(now);
        return;
    }
    int i = menu_.focus();
    PageId to = PageId::Hub;
    uint32_t idx = kNone;
    if (sheet_push(i, to, idx)) {
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
        if (!press_take(to, (int)idx))
            sheet_open(to, idx, now);
        if (ListView* v = to == PageId::List && (top() == PageId::Playlists || hub_page(top())) ? list_view(top())
                                                                                              : nullptr)
            push_row_ = v->focus_row();
        push_page(to, now);
        return;
    }
    if (over_ == Over::Sheet && sheet_.pick) {
        run_pick(i, now);
    } else if (over_ == Over::Sheet && sheet_.go_artist) {
        close_overlay(now);
        return;
    } else if (over_ == Over::Sheet && sheet_.artists) {
        if (i >= 0 && i < (int)art_names_.size())
            art_ask(proto::msg::ART_PICK, 0, art_names_[(size_t)i], art_mbids_[(size_t)i], now);
    } else if (over_ == Over::Sheet && (sheet_.svc || sheet_.svc_value)) {
        bool chain = sheet_.svc && i > 0;
        svc_sheet_pick(i, now);
        if (chain || over_ != Over::Sheet || over_closing_)
            return;
    } else if (over_ == Over::Sheet && i >= 0 && i < (int)sheet_verbs_.size()) {
        const std::string& verb = sheet_verbs_[(size_t)i];
        if (verb == "add to playlist") {
            open_picker(now);
            return;
        }
        if (sheet_.art && verb == "pick image" && art_names_.size() > 1) {
            open_artists(now);
            return;
        }
        if (verb == "info") {
            if (sheet_.wifi)
                open_wifi_info(now);
            else
                open_info(now);
            return;
        }
        if (sheet_.wifi && (verb == "open" || verb == "password")) {
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            if (wifi_page_.security(verb == "open") == WifiPage::Act::Keyboard)
                open_keyboard(wifi_page_.keyboard(), now);
            return;
        }
        if (sheet_.eq && verb == "type value") {
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            open_eq_value(now);
            return;
        }
        if (verb == "go to artist") {
            open_track_artists(now);
            return;
        }
        if (verb == "go to album" || verb == "delete") {
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            if (verb == "delete") {
                delete_track_ = sheet_.index;
                open_dialog(DialogKind::DeleteSong, "delete song?", {sheet_.title, "delete song", "keep song"}, 2, now, 1);
            }
            return;
        }
        if (sheet_.apps && verb == "clear data" && !prefs().streaming) {
            close_overlay(now);
            toast_.show(now, "streaming is off", "settings > streaming");
            return;
        }
        if (sheet_.apps && (verb == "clear data" || verb == "remove app")) {
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            if (verb == "clear data") {
                apps_ask("clear data?", {sheet_.title}, "clear data", "keep data", DialogKind::AppClear, false, now);
                return;
            }
            std::string at = player_ && player_->playing() ? player_->path() : std::string();
            bool plays = false;
            for (const AppsRow& r : apps_m_.rows)
                plays = plays || (r.installed && r.id == apps_target_ && r.pages && at.rfind(r.id + ":", 0) == 0);
            std::vector<std::string> leads = {sheet_.title};
            if (plays)
                leads.push_back("playback stops");
            apps_ask("remove app?", leads, "remove app", "keep app", DialogKind::AppRemove, false, now);
            return;
        }
        if (sheet_.stream && verb == "clear data" && !prefs().streaming) {
            close_overlay(now);
            return;
        }
        if (sheet_.stream && verb == "clear data") {
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            svc_name_ask(DialogKind::SvcClear, "clear data?", sheet_.title, "clear data", "keep data", now);
            return;
        }
        if (verb == "open playlist" || verb == "delete playlist") {
            over_ = Over::None;
            over_moving_ = over_closing_ = false;
            full_redraw();
            if (verb == "delete playlist")
                open_dialog(DialogKind::Delete, "delete playlist?", {"delete playlist", "keep playlist"}, 1, now);
            return;
        }
        run_sheet_verb(verb, now);
        snapshot_page(now, false, true);
    }
    close_overlay(now);
}

void App::open_track_artists(int64_t now)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    uint32_t track = sheet_.index;
    if (!lib || track >= lib->tracks())
        return;
    go_artists_.clear();
    std::vector<std::string> names;
    for (uint32_t k = lib->track(track).artist_first; k < lib->track_artists_end(track); k++) {
        go_artists_.push_back(lib->track_artist(k));
        names.push_back(lib->str(lib->artist(lib->track_artist(k)).name));
    }
    if (go_artists_.size() < 2)
        return;
    sheet_.go_artist = true;
    sheet_verbs_ = names;
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now);
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::open_search(int64_t now)
{
    if (over_ == Over::Jump) {
        jump_.stop_scroll();
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
    }
    if (phase_ != Phase::Page || (!hub_page(top()) && top() != PageId::AlbumCol) || over_ != Over::None)
        return;
    search_kbd_ = true;
    if (top() == PageId::Search)
        return;
    run_search(now);
    search_hub_.open_first(now);
    push_page(PageId::Search, now);
}

void App::search_keyboard(int64_t now)
{
    search_kbd_ = false;
    KbRequest r = search_request();
    std::string word = search_open_word();
    std::string key = kb_key(r, toast_.visible(now), surface_bottom()) + '\x1f' + word;
    open_keyboard(std::move(r), now);
    if (!kbd_.active()) {
        prep1_ = {};
        return;
    }
    kbd_.set_word(word);
    prep_take(Over::Keyboard, key);
    search_typed_ = search_query_;
    search_due_ = now;
}

void App::run_search(int64_t now)
{
    std::shared_ptr<const SearchHits> h = search_hits(search_query_);
    search_hub_.set_search(hub_.library(), h, search_query_, now);
    if (h && search_land_) {
        search_land_ = false;
        int pv = search_hub_.hit_pivot();
        search_hub_.set_pivot(pv < 0 ? 0 : pv);
        search_hub_.pane().set_focus(0, 0, now, false);
        search_hub_.pane().scroll().set(0);
    }
}

size_t App::search_cache_bytes() const
{
    size_t n = 0;
    for (const auto& c : search_cache_)
        n += search_bytes(*c.second);
    return n;
}

std::shared_ptr<const SearchHits> App::search_hits(const std::string& query) const
{
    if (!search_index_ || !hub_.library())
        return nullptr;
    for (const auto& c : search_cache_)
        if (c.first == query)
            return c.second;
    search_worker_.submit(search_index_, hub_.library(), query);
    return nullptr;
}

std::string App::search_word(const SearchHits& h) const
{
    size_t n = h.songs.size();
    return n == 0 ? "no results" : n == 1 ? "1 song" : std::to_string(n) + " songs";
}

void App::search_poll(int64_t now)
{
    now = step_time(now);
    SearchJob j;
    while (search_worker_.take(j)) {
        if (j.index != search_index_ || !j.index->of(hub_.library())) {
            search_dropped_++;
            continue;
        }
        if (search_cache_.size() >= board::kMem.search)
            search_cache_.erase(search_cache_.begin());
        if constexpr (board::kMem.search_bytes > 0)
            trim_search(search_cache_, board::kMem.search_bytes, search_bytes(*j.hits));
        search_cache_.push_back({j.query, j.hits});
        if (j.query == search_query_ && !search_hub_.hits())
            run_search(now);
        if (over_ == Over::Keyboard && kbd_.active() && kbd_.request().target == KbTarget::Search && search_due_ < 0 &&
            !search_typed_.empty() && j.query == search_typed_ && kbd_.word() != search_word(*j.hits)) {
            kbd_.set_word(search_word(*j.hits));
            over_dirty_ = true;
        }
    }
}

void App::search_tick(int64_t now)
{
    search_poll(now);
    if (search_kbd_ && phase_ == Phase::Page && top() != PageId::Search)
        search_kbd_ = false;
    if (search_kbd_ && phase_ == Phase::Page && over_ == Over::None && !storage_) {
        own_open_ = true;
        search_keyboard(now);
        own_open_ = false;
    }
    if (over_ != Over::Keyboard || !kbd_.active() || kbd_.request().target != KbTarget::Search)
        return;
    if (kbd_.text() != search_typed_) {
        search_typed_ = kbd_.text();
        search_due_ = now + ms(tok::input_searchDebounceMs);
    }
    if (search_due_ < 0 || now < search_due_)
        return;
    search_due_ = -1;
    std::string word;
    if (!search_typed_.empty()) {
        std::shared_ptr<const SearchHits> h = search_hits(search_typed_);
        if (!h)
            return;
        word = search_word(*h);
    }
    if (word != kbd_.word()) {
        kbd_.set_word(word);
        over_dirty_ = true;
    }
}

void App::delete_song(int64_t now)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    uint32_t track = delete_track_;
    delete_track_ = kNone;
    PathRec rec;
    if (!persist_ || !lib || track >= lib->tracks() || !lib->path(track, rec))
        return;
    std::string title = lib->str(lib->track(track).title);
    if (lib->track(track).sub) {
        toast_.show(now, "song not deleted", "part of a cue image");
        return;
    }
    std::string path = root_ + "/" + rec.path;
    if (player_)
        player_->drop_track(track, path);
    deletes_.push_back({persist_->remove(path, dir_of(path)), title});
}

void App::delete_tick(int64_t now)
{
    if (!persist_ || deletes_.empty())
        return;
    uint64_t below = persist_->done_below();
    std::vector<uint64_t> seqs;
    for (const auto& d : deletes_)
        seqs.push_back(d.first);
    std::vector<uint64_t> failed = persist_->take_failed(seqs);
    for (auto it = deletes_.begin(); it != deletes_.end();) {
        if (std::find(failed.begin(), failed.end(), it->first) != failed.end()) {
            toast_.show(now, "song not deleted", it->second);
        } else if (it->first < below) {
            rescan_at_ = now + kDeleteRescanMs;
        } else {
            ++it;
            continue;
        }
        it = deletes_.erase(it);
    }
}

bool App::card_writable(int64_t now)
{
    if (!storage_ && card_mounted())
        return true;
    toast_.show(now, kCardUnavailable, "");
    return false;
}

std::vector<std::string> App::info_lines(const Snapshot& lib, uint32_t track, int& path_row)
{
    std::string path;
    std::vector<std::string> lines = track_info(lib, track, path);
    path_row = -1;
    if (path.empty())
        return lines;
    std::string shown;
    for (size_t at = 0, slash; at <= path.size(); at = slash + 1) {
        slash = std::min(path.find('/', at), path.size());
        shown += (shown.empty() ? "" : " / ") + path.substr(at, slash - at);
    }
    TextStyle is = sz().dialogItem.style();
    is.tcase = Case::Mixed;
    path_row = (int)lines.size();
    lines.push_back(fit_path(shown, to64(canvas_w() - tok::edge) - to64(tok::edge), "...",
                             [&](const std::string& x) { return fonts_.width64(is, x.c_str()); }));
    return lines;
}

void App::open_info(int64_t now)
{
    std::shared_ptr<const Snapshot> lib = sheet_.queue && player_ ? player_->library() : hub_.library();
    uint32_t track = sheet_.queue && player_ ? player_->track_at(sheet_.slot) : sheet_.index;
    if (!lib || track >= lib->tracks())
        return;
    sheet_.info = true;
    sheet_.title = lib->str(lib->track(track).title);
    sheet_verbs_ = info_lines(*lib, track, sheet_path_row_);
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now, true, sheet_path_row_);
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::open_picker(int64_t now)
{
    std::vector<std::string> items = {"new playlist"};
    pick_sources_ = {""};
    if (favs_) {
        items.push_back(favs_->list().name);
        pick_sources_.push_back(favs_->list().source);
    }
    if (shown_lists_)
        for (const Playlist& p : shown_lists_->lists)
            if (writable_list(p.source)) {
                items.push_back(p.name);
                pick_sources_.push_back(p.source);
            }
    sheet_.pick = true;
    sheet_verbs_ = items;
    menu_.open(Menu::Sheet, sheet_.title, sheet_verbs_, now);
    over_closing_ = false;
    over_moving_ = over_dirty_ = true;
    over_start_ = now;
    motion_begin(now);
}

void App::run_pick(int i, int64_t now)
{
    snapshot_page(now, false, true);
    if (i < 0 || i >= (int)pick_sources_.size() || sheet_.tracks.empty() || !card_writable(now))
        return;
    std::vector<uint32_t> tracks = sheet_.tracks;
    if (sheet_.startable && sheet_.kind == Kind::Song && sheet_.start < tracks.size())
        tracks = {tracks[sheet_.start]};
    const std::string& src = pick_sources_[(size_t)i];
    std::string name = sheet_verbs_[(size_t)i];
    int n = 0;
    if (src.empty()) {
        if (pled_.create(shown_lists_.get(), tracks, name) < 0)
            return;
    } else if (favs_ && src == favs_->list().source) {
        if (favs_->failed()) {
            toast_.show(now, kFavsUnreadable, "");
            favs_->retry();
            return;
        }
        if (!favs_->add(tracks, n)) {
            toast_.show(now, kCardUnavailable, "");
            return;
        }
    } else if (!pled_.open(src)) {
        toast_.show(now, "playlist not readable", name);
        return;
    } else if (pled_.add(src, tracks) < 0) {
        return;
    }
    show_lists(now);
    toast_.show(now, "added to " + name, sheet_.title);
}

void App::run_entry_verb(const std::string& verb, int64_t now)
{
    if (!card_writable(now))
        return;
    bool fav = favs_ && sheet_.source == favs_->list().source;
    int d = verb == "move up" ? -1 : verb == "move down" ? 1 : 0;
    if (verb != "remove" && !d)
        return;
    if (fav && !favs_->ready()) {
        toast_.show(now, favs_->failed() ? kFavsUnreadable : kCardUnavailable, "");
        if (favs_->failed())
            favs_->retry();
        return;
    }
    if (!fav && !pled_.open(sheet_.source)) {
        toast_.show(now, "playlist not readable", list_page_.name());
        return;
    }
    size_t row = sheet_.slot;
    uint32_t track = sheet_.index;
    long to = d ? (fav ? favs_->move_row(row, track, d) : pled_.move_row(sheet_.source, row, track, d))
                : ((fav ? favs_->remove_row(row, track) : pled_.remove_row(sheet_.source, row, track)) ? 0 : -1);
    if (to < 0)
        return;
    show_lists(now);
    ListView& l = list_page_.pane();
    if (d && list_page_.rows() > 0)
        l.set_focus(std::clamp((int)to, 0, list_page_.rows() - 1), 0, now, true);
    l.ensure_visible(now);
}

void App::overlay_event(const Event& e, int64_t now)
{
    if (over_ == Over::Adjust) {
        adjust_event(e, now);
        return;
    }
    if (over_ == Over::PullDown) {
        pulldown_event(e, now);
        return;
    }
    if (over_ == Over::Volume) {
        if (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw) {
            player_->step_volume(vol_dir(e.kind), now);
            vol_.anchor(player_->percent());
            open_volume(now);
        } else if (e.kind == Ev::KnobSelect) {
            vol_close(now);
        } else if (e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp) {
            vol_touch(e, now);
        }
        return;
    }
    if (over_moving_)
        return;
    if (over_ == Over::Keyboard) {
        keyboard_act(kbd_.event(e, now), now);
        return;
    }
    bool jump = over_ == Over::Jump;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw: {
        int d = e.kind == Ev::KnobCw ? 1 : -1;
        if (over_ == Over::Sheet && sheet_.value)
            value_step(d, nav_rep_ != 0, now);
        else if (over_ == Over::Sheet && rows_open())
            row_step(d, now);
        else if (jump ? jump_.step(d, now) : menu_.step(d, now)) {
            if (jump && !jump_.moving())
                deco_dirty_ = true;
            else
                over_dirty_ = true;
        }
        break;
    }
    case Ev::KnobSelect:
        if (!jump) {
            accept_menu(now);
        } else if (jump_.focus() == JumpGrid::kSearch) {
            open_search(now);
        } else {
            if (jump_.focus() >= 0)
                albcol_pick_letter(jump_.focus(), now);
            close_overlay(now);
        }
        break;
    case Ev::TouchDown:
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_at_ = e.pressed();
        touch_first_ = menu_.first();
        drag_top_ = jump ? jump_.offset() == 0 : menu_.form() == Menu::Dialog || menu_.at_top();
        drag_scrolled_ = false;
        drag_y_min_ = e.y;
        if (over_ == Over::Sheet && row_typed(menu_.hit(e.y))) {
            lp_armed_ = true;
            lp_at_ = e.ms;
            lp_x_ = e.x;
            lp_y_ = e.y;
            row_lp_ = menu_.hit(e.y);
        }
        if (jump) {
            int was = jump_.focus();
            jump_.press(e, now);
            deco_dirty_ = deco_dirty_ || jump_.focus() != was;
        } else {
            int was = menu_.pressed();
            menu_.press(menu_.hit(e.y));
            over_dirty_ = over_dirty_ || menu_.pressed() != was;
            if (over_ == Over::Sheet)
                sheet_prepare(menu_.pressed(), now);
        }
        break;
    case Ev::TouchMove:
        if (!jump && menu_.pressed() >= 0 && !touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            menu_.press(-1);
            over_dirty_ = true;
        }
        if (row_lp_ >= 0 && !touch_tap(lp_x_, lp_y_, e.x, e.y)) {
            lp_armed_ = false;
            row_lp_ = -1;
        }
        drag_y_min_ = std::min(drag_y_min_, e.y);
        if (jump && touch_down_) {
            pos64 off = jump_.offset();
            if (jump_.move_touch(e, now))
                over_dirty_ = true;
            drag_scrolled_ = drag_scrolled_ || jump_.offset() != off;
        }
        if (!jump && touch_down_ && !row_field() && menu_.scroll_to(touch_first_ + (int)((touch_y_ - e.y) / menu_.row_pitch()), now)) {
            over_dirty_ = true;
            drag_scrolled_ = true;
            menu_.set_held(true);
        }
        break;
    case Ev::TouchUp: {
        if (row_lp_ >= 0) {
            lp_armed_ = false;
            row_lp_ = -1;
        }
        if (!touch_down_)
            break;
        touch_down_ = false;
        menu_.set_held(false);
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        bool down = drag_top_ && !drag_scrolled_ && touch_y_ - drag_y_min_ <= std_u(tok::touchSlop) &&
                    swipe_down_of(dx, dy) == Swipe::Down;
        if (jump) {
            int h = jump_.release(e, now);
            if (h == -2 && down && jump_.offset() == 0) {
                jump_.stop_scroll();
                overlay_back(now);
                break;
            }
            if (h == JumpGrid::kSearch) {
                open_search(now);
                break;
            }
            if (h >= 0)
                albcol_pick_letter(h, now);
            if (h >= JumpGrid::kExit)
                close_overlay(now);
            break;
        }
        if (down) {
            overlay_back(now);
            break;
        }
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy > slop * slop)
            break;
        int i = menu_.hit(touch_y_);
        bool scrim = menu_.form() == Menu::Dialog ? !menu_.title_hit(touch_x_, touch_y_) && !menu_.lead_hit(touch_y_)
                                                  : touch_y_ < fx_div(fx_int(menu_.bottom_px() - menu_.panel_h()), ppu());
        if (row_field()) {
            if (i >= 0)
                row_tap(i, now);
            else if (scrim)
                row_drop(now);
        } else if (i >= 0) {
            if ((confirm_dialog() || rise_tag_) && (rise_end_ < 0 || touch_at_ <= rise_end_))
                break;
            menu_.list().set_focus(i, 0, now, false);
            accept_menu(now);
        } else if (scrim) {
            overlay_back(now);
        }
        break;
    }
    default:
        break;
    }
}

void App::vol_touch(const Event& e, int64_t now)
{
    VolumeHud::Pos at;
    at.track = player_->track();
    at.dur = player_->duration_ms();
    at.ms = player_->position_ms();
    at.on = !phone_track_ && !in_stack(PageId::UsbDac) && at.track != kNone && at.dur > 0;
    bool saver = e.kind == Ev::TouchDown && (saver_.shown() || lock_shown_);
    if (mini_ && e.kind == Ev::TouchDown && mini_close_hit(e)) {
        mini_down_ = true;
        mini_press_.down(now);
        over_dirty_ = true;
        return;
    }
    if (mini_ && mini_down_ && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp)) {
        bool in = mini_close_hit(e);
        if (!in || e.kind == Ev::TouchUp) {
            mini_down_ = false;
            if (in)
                mini_press_.reset();
            else
                mini_press_.cancel(now);
            over_dirty_ = true;
        }
        mini_close_ = mini_close_ || (in && e.kind == Ev::TouchUp);
        return;
    }
    vol_.set_step(player_->volume_step_pct());
    switch (saver ? VolumeHud::Act::Pass : vol_.event(e, now, player_->percent(), at)) {
    case VolumeHud::Act::Pass:
        if (mini_) {
            mini_hide_ = true;
            break;
        }
        vol_.dismiss();
        over_ = Over::None;
        full_redraw();
        event(e, now);
        break;
    case VolumeHud::Act::Plus:
        player_->step_volume(1, now);
        open_volume(now);
        break;
    case VolumeHud::Act::Minus:
        player_->step_volume(-1, now);
        open_volume(now);
        break;
    case VolumeHud::Act::Prev:
        bar_transport(Ev::Prev, now);
        over_dirty_ = true;
        break;
    case VolumeHud::Act::Ring:
        bar_transport(Ev::Play, now);
        over_dirty_ = true;
        break;
    case VolumeHud::Act::Next:
        bar_transport(Ev::Next, now);
        over_dirty_ = true;
        break;
    case VolumeHud::Act::Volume: {
        int was = player_->percent();
        player_->set_number(vol_.number(), now);
        vol_.took(player_->percent());
        if (player_->percent() != was)
            open_volume(now);
        else if (vol_.plate_moved())
            over_dirty_ = true;
        break;
    }
    case VolumeHud::Act::Seek:
        vol_seek();
        over_dirty_ = true;
        break;
    case VolumeHud::Act::Draw:
        over_dirty_ = true;
        break;
    case VolumeHud::Act::None:
        break;
    }
}

bool App::vol_drop(const Event& e)
{
    if (e.kind == Ev::TouchDown) {
        vol_.touch();
        return false;
    }
    if (vol_.owns() && over_ != Over::Volume)
        vol_.drop_touch();
    if (!vol_.drops())
        return false;
    if (e.kind == Ev::TouchUp)
        vol_.touch();
    return true;
}

void App::vol_close(int64_t now)
{
    if (vol_.seeking())
        vol_seek();
    vol_.hide(now);
    over_dirty_ = true;
}

void App::vol_seek()
{
    if (player_ && vol_.seek_moved() && player_->track() == vol_.seek_track())
        player_->seek_ms(vol_.seek_to());
}

void App::transport(const Event& e, int64_t now)
{
    if (!player_)
        return;
    if (!card_queue_ok() && !(e.kind == Ev::Play && player_->playing())) {
        if (!storage_)
            toast_.show(now, kCardUnavailable, "");
        return;
    }
    if (e.kind == Ev::Play)
        player_->toggle();
    else if (e.kind == Ev::Prev)
        player_->prev();
    else
        player_->next();
    poll_player(now);
    np_.invalidate();
    if (over_ == Over::Volume) {
        std::string artist, title;
        track_text(artist, title);
        vol_.set_track(phone_track_ ? phone_view_.playing() : player_->playing(), artist, title, now);
        over_dirty_ = true;
    }
}

int App::hold_bit(Ev k)
{
    switch (k) {
    case Ev::PrevHold:
    case Ev::PrevHoldEnd:
        return 1;
    case Ev::NextHold:
    case Ev::NextHoldEnd:
        return 2;
    case Ev::RemoteRew:
    case Ev::RemoteRewEnd:
        return 4;
    case Ev::RemoteFf:
    case Ev::RemoteFfEnd:
        return 8;
    default:
        return 0;
    }
}

bool App::off_key(Ev k) const
{
    if (*board::kHoldSwitch)
        return true;
    switch (k) {
    case Ev::Play:
    case Ev::MediaPlay:
    case Ev::MediaPause:
        return prefs().off_keys != OffKeys::None;
    case Ev::Prev:
    case Ev::Next:
    case Ev::PrevHold:
    case Ev::NextHold:
    case Ev::RemoteRew:
    case Ev::RemoteFf:
        return prefs().off_keys == OffKeys::All;
    default:
        return true;
    }
}

void App::idle_warning(int64_t now) { toast_.show(now, "idle shutdown", "powering off in 1 min"); }

void App::power_tick(int64_t now)
{
    if (sleep_off_at_ >= 0 && now >= sleep_off_at_ &&
        !(sys_ && (sys_->exported() || sys_->formatting() || sys_->card_changing() || sys_->card_run()))) {
        sleep_off_at_ = -1;
        auto_power_off("sleep timer");
    }
    if (sleep_at_ >= 0 && now >= sleep_at_) {
        sleep_at_ = -1;
        if (player_)
            player_->pause();
        if (!board::kHosted)
            sleep_off_at_ = now + kSleepFadeMs;
    }
    if ((player_ && player_->playing()) || phone_.active || idle_hold_ || con_hold_ || hub_.scanning() ||
        (sys_ && (sys_->formatting() || sys_->card_changing() || sys_->card_run())))
        idle_from_ = now;
    int64_t idle_ms = (int64_t)idle_after_min() * 60000;
    if (idle_ms <= 0 || sleep_off_at_ >= 0)
        return;
    int64_t start = idle_start();
    if (now - start >= idle_ms) {
        idle_from_ = now;
        auto_power_off("idle shutdown");
    } else if (now - start >= idle_ms - kIdleWarnMs && idle_warned_ != start) {
        idle_warned_ = start;
        idle_warning(now);
    }
}

const char* sleep_block_name(SleepBlock b)
{
    static const char* const names[] = {"none",     "board",    "flag",    "poweroff",  "latch",   "disabled",
                                        "healthy",  "screen",   "wait",    "playing",   "phone",   "btscope",
                                        "linkhold", "bluetooth", "link",   "storage",   "format",  "usbaudio",
                                        "update",   "cable",    "wifi",    "scan",      "fade",    "keyboard",
                                        "alarm",    "check",    "refill",  "route",     "input"};
    static_assert(sizeof names / sizeof *names == int(SleepBlock::Input) + 1, "sleep block names");
    return names[(int)b];
}

bool App::bt_link_holds() const
{
    const BtDevice* d = bt_connected(bt_, bt_scope());
    return (d && bt_.role == BtRole::Receiver) || (board::kSleep && link_ && link_->connected());
}

bool App::bt_holds_sleep() const
{
    bool streaming = bt_sending_ && player_ && player_->playing();
    return bt_link_holds() || (bt_.role == BtRole::Headphones && streaming && bt_connected(bt_, bt_scope()));
}

bool App::route_holds_sleep() const
{
    const SleepFacts& f = sleep_facts_;
    bool lpa = board::kLpaSleep && player_ && player_->playing() && f.lpa_on;
    return !board::kSleepWithRoute && !f.route_kept && !lpa && (f.route_up || f.jack_in);
}

int64_t App::sleep_alarm_ms(int64_t now, bool* timer) const
{
    int64_t at = -1;
    bool t = false;
    if (idle_after_min() > 0)
        at = idle_start() + (int64_t)idle_after_min() * 60000;
    if (sleep_at_ >= 0 && (at < 0 || sleep_at_ <= at)) {
        at = sleep_at_;
        t = true;
    }
    if (timer)
        *timer = t;
    return at < 0 ? -1 : std::max<int64_t>(0, at - now);
}

SleepBlock App::sleep_ready(int64_t now, bool menu) const
{
    const SleepFacts& f = sleep_facts_;
    if (!board::kSleep)
        return SleepBlock::Board;
    if (!f.flag)
        return SleepBlock::Flag;
    bool playing = player_ && player_->playing();
    bool lpa = board::kLpaSleep && playing && f.lpa_on;
    if (!menu && !lpa && prefs().when_idle != WhenIdle::Sleep)
        return SleepBlock::PowerOff;
    if (!menu && f.latched)
        return SleepBlock::Latch;
    if (f.disabled)
        return SleepBlock::Disabled;
    if (!f.healthy)
        return SleepBlock::Healthy;
    if (!off_)
        return SleepBlock::ScreenOn;
    if (!menu && now - std::max(off_at_, sleep_from_) < kSleepAfterMs)
        return SleepBlock::Wait;
    if (playing && !lpa)
        return SleepBlock::Playing;
    if (lpa && !f.lpa_ready)
        return SleepBlock::Refill;
    if (phone_.active)
        return SleepBlock::Phone;
    if (bt_scope() && bt_.role == BtRole::Receiver)
        return SleepBlock::BtScope;
    if (f.link_hold)
        return SleepBlock::LinkHold;
    if (con_active_)
        return SleepBlock::Bluetooth;
    if (f.ride) {
        if (link_ && link_->working(now))
            return SleepBlock::Link;
    } else if (bt_holds_sleep()) {
        return SleepBlock::Bluetooth;
    }
    if (storage_ || (sys_ && (sys_->exported() || sys_->card_changing() || sys_->card_run())))
        return SleepBlock::Storage;
    if (sys_ && sys_->formatting())
        return SleepBlock::Format;
    if (sys_ && sys_->card_checking())
        return SleepBlock::Check;
    if (f.usb_audio)
        return SleepBlock::UsbAudio;
    if (sys_ && sys_->update_checking())
        return SleepBlock::Update;
    if (route_holds_sleep())
        return SleepBlock::Route;
    if (f.cable)
        return SleepBlock::Cable;
    const WifiModel& w = wifi_page_.model();
    if (w.up || w.starting)
        return SleepBlock::Wifi;
    if (w.scan != WifiScan::Idle || hub_.scanning())
        return SleepBlock::Scan;
    if (sleep_off_at_ >= 0)
        return SleepBlock::Fade;
    if (over_ == Over::Keyboard)
        return SleepBlock::Keyboard;
    int64_t a = sleep_alarm_ms(now);
    if (a >= 0 && a < kSleepAlarmFloorMs)
        return SleepBlock::Alarm;
    if (f.input_at > now)
        return SleepBlock::Input;
    return SleepBlock::None;
}

bool App::sleep_log_due(SleepBlock b)
{
    if (b <= SleepBlock::Wait || b == SleepBlock::Input || sleep_logged_)
        return false;
    sleep_logged_ = true;
    return true;
}

void App::slept(int64_t d)
{
    if (sleep_at_ >= 0)
        sleep_at_ -= d;
    if (sleep_off_at_ >= 0)
        sleep_off_at_ -= d;
    idle_from_ -= d;
    last_input_ -= d;
    if (np_return_at_ >= 0)
        np_return_at_ -= d;
    battery_at_ = -1;
    status_minute_ = -1;
    if constexpr (board::kLpaSleep)
        slept_ms_ += d;
}

void App::sleep_woke(const SleepWake& w, bool cable, bool timer, int64_t now)
{
    if (w.end == SleepEnd::Aborted)
        sleep_from_ = now;
    if (w.end == SleepEnd::None || w.end == SleepEnd::Aborted || w.end == SleepEnd::Retry)
        return;
    slept(w.slept_ms);
    if (w.end == SleepEnd::Bt || w.end == SleepEnd::Jack || (w.play && w.end != SleepEnd::Rtc))
        return;
    if (w.end == SleepEnd::Other) {
        finger_ = false;
        wake(now);
    }
    else if (!cable)
        auto_power_off(timer ? "sleep timer" : "idle shutdown");
}

void App::auto_power_off(const char* why)
{
    kbd_.close(over_ == Over::Keyboard);
    if (over_ == Over::Keyboard)
        close_overlay(now_);
    log_info("funeos: %s, power off\n", why);
    if (sys_)
        sys_->power_off_now();
    else
        fprintf(stderr, "funeos: power off needs the sys layer\n");
}

void App::hub_play(int64_t now)
{
    std::vector<uint32_t> tracks;
    uint32_t start = 0;
    Hub& hub = hub_at(top());
    if (!player_ || !hub.selection(tracks, start))
        return;
    Kind k;
    uint32_t idx;
    bool whole = !hub.target(k, idx);
    const Playlist* list = hub.focused_list();
    std::string origin = list ? list->source : hub.whole_songs() ? kLibraryOrigin : std::string();
    PageId from = top();
    size_t deep = depth();
    if (prefs().auto_np)
        leave_play(now);
    local_play({tracks, start, false, whole, origin}, [this, from, deep, now](bool ok, int64_t at) {
        if (!ok)
            log_info("funeos: nothing to play\n");
        poll_player(at);
        auto_now_playing(ok, from, deep, now, at);
    }, now);
    leave_played();
}

void App::auto_now_playing(bool played, PageId page, size_t depth, int64_t since, int64_t now)
{
    if (!played || !prefs().auto_np)
        return;
    if (!holds()) {
        open_auto_np(page, depth, since, now);
        return;
    }
    auto_page_ = page;
    auto_depth_ = depth;
    auto_since_ = since;
    std::vector<WarmText> l;
    np_.warm_shown(l);
    hold_text(auto_hold_, std::move(l), now);
}

void App::open_auto_np(PageId page, size_t depth, int64_t since, int64_t now)
{
    if (phase_ == Phase::Page && over_ == Over::None && !off_ && !storage_ && top() == page && stack_.size() == depth &&
        last_input_ <= since)
        open_now_playing(now);
}

void App::shuffle_library(int64_t now, bool np)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (storage_ || !player_ || !lib || !lib->tracks())
        return;
    std::vector<uint32_t> tracks(lib->tracks());
    for (uint32_t i = 0; i < lib->tracks(); i++)
        tracks[i] = lib->song_order(i);
    if (np)
        leave_play(now);
    local_play({std::move(tracks), 0, true, true, kLibraryOrigin}, [this, np, now](bool ok, int64_t at) {
        if (ok)
            poll_player(at);
        if (ok && np && phase_ == Phase::Home && last_input_ <= now)
            open_now_playing(at);
    }, now);
    leave_played();
}

bool App::np_hold(const Event& e, int64_t now)
{
    if (!(np_phase(phase_) || np_phase(shown_at(e.pressed()).phase)) || storage_ ||
        (board::kKeyMap == board::KeyMap::Icons && e.kind != Ev::PlayHold))
        return false;
    switch (e.kind) {
    case Ev::PrevHold:
        np_.shuffle_key(now);
        return true;
    case Ev::NextHold:
        if (!np_.variant())
            toggle_favorite(now);
        return true;
    case Ev::PlayHold:
        if (over_ == Over::None || over_ == Over::Volume)
            np_.repeat_key(now);
        return true;
    default:
        return false;
    }
}

void App::end_hold(int hb)
{
    if (nav_rep_bit_ & hb)
        nav_rep_ = nav_rep_bit_ = 0;
    if (phone_holds_ & hb)
        bt_post(BtCommand::Player, "", "Play");
    phone_holds_ &= ~hb;
    if (!(seek_holds_ & hb))
        return;
    seek_holds_ &= ~hb;
    if (!seek_holds_)
        seek_dir_ = 0;
}

void App::overlay_back(int64_t now)
{
    if (over_ == Over::Adjust)
        adjust_back(now);
    else if (over_ == Over::PullDown)
        pull_.close(now);
    else if (over_ == Over::Volume)
        vol_close(now);
    else if (over_ == Over::Keyboard)
        keyboard_act(kbd_.event({Ev::KnobDouble, now}, now), now);
    else if (over_ == Over::Dialog)
        dialog_dismiss(now);
    else if (over_ == Over::Sheet && sheet_.value)
        close_value_sheet(true, false, now);
    else if (over_ == Over::Sheet && rows_open())
        row_back(now);
    else
        close_overlay(now);
}

void App::overlay_drop(int64_t now)
{
    if (over_ == Over::Dialog)
        dialog_dismiss(now);
    if (kbd_.active())
        kbd_.close();
    close_value_sheet(true, true, now);
    close_row_sheet(true, now);
    int pick = std::exchange(jump_pick_, -1);
    if (over_ == Over::Jump && pick >= 0 && phase_ == Phase::Page && hub_page(top()))
        hub_at(top()).jump(pick, now);
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    full_redraw();
}

void App::adjust_check(int64_t now)
{
    if (over_ == Over::Adjust || storage_ || off_ || !page_settled())
        return;
    if (over_ == Over::None && phase_ == Phase::Page && top() == PageId::Settings && settings_.editing() &&
        settings_.edit_key() == SettingsPage::Key::Balance) {
        open_adjust(Adj::Balance, now);
        return;
    }
    EqPane* q = over_ == Over::None && phase_ == Phase::Page ? eq_pane() : nullptr;
    if (q && q->editing()) {
        open_adjust(Adj::Eq, now);
        return;
    }
    if (over_ == Over::Sheet && !over_moving_ && rows_open() && !sheet_.type && !sheet_.choice && row_field())
        open_adjust(Adj::Field, now);
}

void App::open_adjust(Adj k, int64_t now)
{
    land_np_fade();
    strip_.drop();
    cancel_touch();
    reset_presses();
    ensure_sprites(now);
    toast_drawn_ = false;
    adj_ = k;
    adj_side_ = 0;
    adj_hit_ = adj_num_ = -1;
    adj_lp_at_ = -1;
    adj_down_ = false;
    over_ = Over::Adjust;
    over_closing_ = over_moving_ = false;
    over_start_ = now;
    motion_begin(now);
    snapshot_page(now, false, false);
    std::string l1, l2;
    std::vector<AdjustHud::Col> c = adjust_cols(l1, l2);
    adj_hud_.open(now, std::move(c), l1, l2);
    adj_rev_ = eqs_.rev();
    adj_levels_rev_ = eqs_.levels_rev();
    over_dirty_ = true;
}

std::vector<AdjustHud::Col> App::adjust_cols(std::string& line1, std::string& line2)
{
    std::vector<AdjustHud::Col> c;
    if (adj_ == Adj::Balance) {
        int b = settings_.prefs().balance, lim = balance_limit();
        c.push_back({half_db(b > 0 ? -b : 0), "left db", b > 0, b >= 0 && b < lim});
        c.push_back({half_db(b < 0 ? b : 0), "right db", b < 0, b <= 0 && b > -lim});
        line1 = "balance";
        line2 = settings_.value_of(SettingsPage::Key::Balance);
        return c;
    }
    if (adj_ == Adj::Eq) {
        EqPane* q = eq_pane();
        int i = q ? q->list().focus_row() : -1, v = 0;
        if (!q || i < 0 || i >= (int)q->rows().size())
            return c;
        const EqPane::ERow& r = q->rows()[(size_t)i];
        bool pre = r.kind == EqPane::ERow::Preamp;
        q->value_of(r, v);
        c.push_back({eq_entry_text(EqField::Gain, v), pre ? "preamp db" : "gain db", !eq_at_end(EqField::Gain, pre, v, 1),
                     !eq_at_end(EqField::Gain, pre, v, -1)});
        line1 = std::string(q->stage() ? "correction eq " : "eq ") + (q->output() % kEqOutputs ? "bluetooth" : "headphones");
        line2 = pre && !q->peak_line().empty() ? q->peak_line() : r.title + " " + r.value;
        return c;
    }
    if (sheet_.lyrics) {
        int32_t v = lyr_field_.value();
        c.push_back({lyr_field_.entry(), "offset ms", v < kLyrOffsetMax, v > -kLyrOffsetMax});
        line1 = "lyrics";
        line2 = lyr_field_.text();
        return c;
    }
    if (sheet_.row) {
        SettingsPage::Key k = settings_.field();
        for (const SettingsPage::Item& it : settings_.group(SettingsPage::Key::DateTime))
            if (it.key == k)
                c.push_back({it.value, it.title, true, true});
        line1 = "date/time";
        line2 = settings_.value_of(SettingsPage::Key::DateTime);
        return c;
    }
    EqPane* q = band_pane();
    const EqPane::ERow* f = q ? q->field() : nullptr;
    int v = 0;
    if (!f || !q->value_of(*f, v))
        return c;
    const char* label = f->field == EqField::Freq ? "frequency hz" : f->field == EqField::Gain ? "gain db" : "q";
    c.push_back({eq_entry_text(f->field, v), label, !eq_at_end(f->field, false, v, 1), !eq_at_end(f->field, false, v, -1)});
    line1 = "band " + std::to_string(f->band + 1);
    for (const EqPane::ERow& r : q->rows())
        if (r.kind == EqPane::ERow::Band && r.band == f->band)
            line2 = r.value;
    return c;
}

void App::adjust_refresh(int64_t now)
{
    if (adj_ == Adj::Field && rows_open()) {
        int f = menu_.focus();
        RowItem k = f >= 0 && f < (int)row_items_.size() && !row_items_[(size_t)f].line ? row_items_[(size_t)f] : RowItem{};
        std::vector<RowItem> items = row_group();
        if (!items.empty()) {
            row_items_ = std::move(items);
            row_menu(k, now);
        }
    }
    if (EqPane* q = adj_ == Adj::Eq ? eq_pane() : nullptr)
        q->sync(now);
    std::string l1, l2;
    std::vector<AdjustHud::Col> c = adjust_cols(l1, l2);
    adj_hud_.set(std::move(c), l2);
    adj_rev_ = eqs_.rev();
    adj_levels_rev_ = eqs_.levels_rev();
    over_dirty_ = true;
}

void App::adjust_step(int side, int d, bool coarse, int64_t now)
{
    if (adj_ == Adj::Balance) {
        if (settings_.step_value(side == 0 ? -d : d, now))
            settings_act(SettingsPage::Act::Changed, now);
        adj_side_ = side;
    } else if (adj_ == Adj::Eq) {
        EqPane* q = eq_pane();
        if (q && q->step_value(d, coarse, now))
            eq_changed(now);
    } else if (coarse) {
        row_coarse(d, now);
    } else {
        row_step(-d, now);
    }
    adjust_refresh(now);
}

void App::adjust_knob(int d, int64_t now)
{
    if (adj_ == Adj::Balance) {
        if (settings_.step_value(-d, now))
            settings_act(SettingsPage::Act::Changed, now);
        int b = settings_.prefs().balance;
        if (b)
            adj_side_ = b > 0 ? 0 : 1;
    } else if (adj_ == Adj::Eq) {
        EqPane* q = eq_pane();
        if (q && q->step_value(-d, false, now))
            eq_changed(now);
    } else {
        row_step(d, now);
    }
    adjust_refresh(now);
}

void App::adjust_accept(int64_t now)
{
    if (adj_hud_.closing())
        return;
    if (adj_ == Adj::Field) {
        row_accept(now);
        adjust_sheet(now);
        return;
    }
    if (adj_ == Adj::Balance) {
        settings_.confirm(now);
    } else if (EqPane* q = eq_pane()) {
        q->confirm();
    }
    adj_hud_.hide(now);
    over_dirty_ = true;
}

void App::adjust_back(int64_t now)
{
    if (adj_hud_.closing())
        return;
    if (adj_ == Adj::Field) {
        row_drop(now);
        adjust_sheet(now);
        return;
    }
    if (adj_ == Adj::Balance) {
        if (settings_.cancel(now))
            settings_act(SettingsPage::Act::Changed, now);
    } else if (EqPane* q = eq_pane(); q && q->editing()) {
        q->revert(now);
        eq_changed(now);
    }
    adj_hud_.hide(now);
    over_dirty_ = true;
}

void App::adjust_sheet(int64_t now)
{
    adj_ = Adj::None;
    adj_hud_.drop();
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    full_redraw();
    if (!rows_open())
        return;
    int f = menu_.focus();
    RowItem k = f >= 0 && f < (int)row_items_.size() && !row_items_[(size_t)f].line ? row_items_[(size_t)f] : RowItem{};
    std::vector<RowItem> items = row_group();
    if (items.empty() || (sheet_.lyrics && !lyrics_sheet_ok())) {
        over_ = Over::Sheet;
        close_row_sheet(true, now);
        return;
    }
    row_lp_ = -1;
    row_items_ = std::move(items);
    row_menu(k, now);
    begin_overlay(Over::Sheet, now);
}

void App::adjust_close(bool revert, int64_t now)
{
    if (over_ != Over::Adjust)
        return;
    Adj k = adj_;
    adj_ = Adj::None;
    adj_hud_.drop();
    adj_lp_at_ = -1;
    if (k == Adj::Field) {
        over_ = Over::Sheet;
        over_moving_ = over_closing_ = false;
        over_dirty_ = true;
        EqPane* q = sheet_.band ? band_pane() : nullptr;
        if (revert || sheet_.row || (sheet_.lyrics && !lyrics_sheet_ok())) {
            row_drop(now);
        } else if (sheet_.lyrics && lyr_field_.editing()) {
            int32_t v = lyr_field_.value();
            lyr_field_.commit();
            set_lyric_offset(lyrics_.track, v, false, now);
        } else if (q && q->field()) {
            q->apply_field();
        }
        return;
    }
    if (k == Adj::Balance) {
        if (!revert)
            settings_.confirm(now);
        else if (settings_.cancel(now))
            settings_act(SettingsPage::Act::Changed, now);
    } else if (EqPane* q = eq_pane(); q && q->editing()) {
        if (revert) {
            q->revert(now);
            eq_changed(now);
        } else {
            q->confirm();
        }
    }
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    full_redraw();
}

void App::adjust_tick(int64_t now)
{
    if (over_ != Over::Adjust || adj_hud_.closing())
        return;
    bool gone = false;
    if (adj_ == Adj::Field) {
        EqPane* q = sheet_.band ? band_pane() : nullptr;
        gone = !rows_open() || !row_field() || (sheet_.lyrics && !lyrics_sheet_ok()) || (sheet_.band && (!q || !q->field()));
    } else if (adj_ == Adj::Eq) {
        EqPane* q = eq_pane();
        gone = !q || !q->editing();
    } else if (adj_ == Adj::Balance) {
        gone = top() != PageId::Settings || !settings_.editing();
    }
    if (gone)
        adjust_close(true, now);
    if (adj_lp_at_ >= 0 && now - adj_lp_at_ >= ms(tok::input_keyHoldMs)) {
        adj_lp_at_ = -1;
        adj_down_ = false;
        adj_hit_ = -1;
        input_depth_++;
        adjust_typed(adj_num_, now);
        input_depth_--;
    }
}

bool App::adjust_coarse() const
{
    return over_ == Over::Adjust && !adj_hud_.closing() &&
           (adj_ == Adj::Eq || (adj_ == Adj::Field && (sheet_.band || sheet_.lyrics)));
}

void App::adjust_event(const Event& e, int64_t now)
{
    if (adj_hud_.closing())
        return;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        adjust_knob(e.kind == Ev::KnobCw ? 1 : -1, now);
        return;
    case Ev::KnobSelect:
        adjust_accept(now);
        return;
    case Ev::TouchDown:
        adj_down_ = true;
        adj_x_ = e.x;
        adj_y_ = e.y;
        adj_hit_ = adj_hud_.hit(e.x, e.y);
        adj_num_ = adj_hit_ == AdjustHud::None ? adj_hud_.number_at(e.x, e.y) : -1;
        adj_lp_at_ = adj_num_ >= 0 ? now : -1;
        return;
    case Ev::TouchMove:
        if (adj_down_ && !touch_tap(adj_x_, adj_y_, e.x, e.y)) {
            adj_hit_ = -1;
            adj_lp_at_ = -1;
        }
        return;
    case Ev::TouchUp: {
        bool down = adj_down_;
        int h = adj_hit_;
        adj_down_ = false;
        adj_hit_ = -1;
        adj_lp_at_ = -1;
        if (!down || !touch_tap(adj_x_, adj_y_, e.x, e.y))
            return;
        if (h == AdjustHud::Exit)
            adjust_accept(now);
        else if (h >= AdjustHud::Up0)
            adjust_step((h - AdjustHud::Up0) / 2, (h - AdjustHud::Up0) % 2 ? -1 : 1, false, now);
        return;
    }
    default:
        return;
    }
}

void App::adjust_typed(int side, int64_t now)
{
    if (over_ != Over::Adjust || adj_hud_.closing())
        return;
    Adj k = adj_;
    adj_ = Adj::None;
    adj_hud_.drop();
    if (k == Adj::Field) {
        int i = menu_.edit();
        if (sheet_.row)
            row_drop(now);
        else
            row_accept(now);
        over_ = Over::Sheet;
        over_moving_ = over_closing_ = false;
        row_keyboard(i, now);
        if (kbd_.active())
            row_return_.adjust = true;
        else
            close_row_sheet(true, now);
        return;
    }
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    full_redraw();
    if (k == Adj::Eq) {
        EqPane* q = eq_pane();
        int i = q ? q->list().focus_row() : -1;
        if (!q || i < 0 || i >= (int)q->rows().size())
            return;
        eq_value_ = q->rows()[(size_t)i];
        eq_value_out_ = q->output();
        open_eq_value(now);
        return;
    }
    adj_side_ = side == 1 ? 1 : side == 0 ? 0 : adj_side_;
    int b = settings_.prefs().balance, s = adj_side_;
    KbRequest r;
    r.target = KbTarget::Balance;
    r.kind = KbKind::Number;
    r.title = s ? "right db" : "left db";
    r.initial = half_db(s ? (b < 0 ? b : 0) : (b > 0 ? -b : 0));
    r.min = 1;
    r.max = 6;
    r.extras = "-.";
    r.decimals = 2;
    r.unit = "db";
    r.validate = [](const std::string& t) {
        int h = 0;
        return balance_parse(t, h) ? std::string() : std::string("-10 to 0 db");
    };
    open_keyboard(std::move(r), now);
}

void App::knob_back(int64_t now)
{
    if (albcol_drop())
        return;
    if (over_ != Over::None) {
        overlay_back(now);
        return;
    }
    if (storage_)
        return;
    if (phase_ == Phase::Np) {
        np_back(now);
        return;
    }
    if (phase_ == Phase::Home) {
        if (qp_front_)
            key_pan(false, now);
        return;
    }
    if (phase_ == Phase::Page)
        page_back(now);
}

void App::page_back(int64_t now)
{
    if (top() == PageId::Bt && bt_page_.back_key() != BtPage::Act::Back)
        return;
    if (top() == PageId::CompanionPair && pair_page_.back_key() != PairPage::Act::Back)
        return;
    if (hub_page(top()) && hub_at(top()).up(now))
        return;
    if (top() == PageId::Service && svc_page_.up(now))
        return;
    user_back(now);
}

bool App::exit_gated(PageId id) const
{
    switch (id) {
    case PageId::Bt:
        return bt_.role == BtRole::Receiver && bt_audio_peer(bt_) != nullptr;
    case PageId::UsbDac:
        return usb_dac_.configured;
    default:
        return false;
    }
}

EqPane* App::eq_pane()
{
    if (top() == PageId::Eq)
        return &eq_.eq_pane();
    if (top() == PageId::Bt && bt_page_.pivot() == BtPage::Eq)
        return &bt_page_.eq_pane();
    if (top() == PageId::UsbDac && usb_dac_page_.pivot() == UsbDacPage::Eq)
        return &usb_dac_page_.eq_pane();
    return nullptr;
}

void App::guard_toast(PageId id, int64_t now)
{
    toast_.show(now, guard_title(id), guard_hint());
}

void App::open_guard(PageId mode, GuardGo go, int64_t now)
{
    guard_page_ = mode;
    guard_go_ = go;
    exit_hold_ = false;
    hide_toast();
    land_saver();
    saver_touch_ = false;
    nav_rep_ = nav_rep_bit_ = 0;
    menu_.open(Menu::Dialog, guard_title(mode), {guard_line()}, now, true, 0);
    begin_overlay(Over::Guard, now);
}

void App::close_guard(int64_t now, bool motion)
{
    guard_down_at_ = -1;
    if (over_ != Over::Guard)
        return;
    if (motion) {
        close_overlay(now);
        return;
    }
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    full_redraw();
}

void App::guard_leave(PageId mode, GuardGo go, int64_t now)
{
    bool shown = phase_ == Phase::Page || phase_ == Phase::Np;
    if (shown && over_ == Over::None && !storage_ && (top() != mode || page_idle(mode, now))) {
        open_guard(mode, go, now);
        return;
    }
    guard_toast(mode, now);
}

void App::guard_event(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::PrevHoldEnd:
    case Ev::NextHoldEnd:
    case Ev::RemoteRewEnd:
    case Ev::RemoteFfEnd:
        end_hold(hold_bit(e.kind));
        return;
    case Ev::VolUpHold:
    case Ev::VolDownHold:
    case Ev::VolUpRelease:
    case Ev::VolDownRelease:
        vol_key(e, now);
        return;
    default:
        break;
    }
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (!touch && e.src != Src::Board) {
        phone_key(e);
        return;
    }
    if (e.kind == Ev::TouchDown)
        take_touch();
    if (!touch)
        guard_down_at_ = -1;
    if ((e.kind == Ev::VolUp || e.kind == Ev::VolDown) && e.nav) {
        int v = e.kind == Ev::VolDown;
        vol_tab_[v] = vol_guard_[v] = true;
        vol_held_[v] = false;
    }
    if (over_closing_)
        return;
    switch (e.kind) {
    case Ev::TouchDown:
        guard_down_at_ = now;
        guard_x_ = e.x;
        guard_y_ = e.y;
        return;
    case Ev::TouchMove:
        if (guard_down_at_ >= 0 && !touch_tap(guard_x_, guard_y_, e.x, e.y))
            guard_down_at_ = -1;
        return;
    case Ev::PlayHold:
        return;
    case Ev::VolUp:
    case Ev::VolDown: {
        int v = e.kind == Ev::VolDown;
        if (e.nav) {
            close_guard(now, true);
            return;
        }
        if (vol_tab_[v])
            return;
        close_guard(now, false);
        handle(e, now);
        return;
    }
    case Ev::PrevHold:
    case Ev::NextHold:
        if (!board::kPrevNextVol)
            break;
        close_guard(now, false);
        side_key(e, now);
        return;
    case Ev::PowerTap:
    case Ev::PowerHold:
        close_guard(now, false);
        handle(e, now);
        return;
    default:
        break;
    }
    close_guard(now, true);
}

bool App::guard_player_key(const Event& e, int64_t now)
{
    switch (e.kind) {
    case Ev::Play:
        if (!phone_key(e) && !dac_held())
            transport(e, now);
        return true;
    case Ev::Prev:
    case Ev::Next:
        np_skip(e, now);
        return true;
    case Ev::PrevHold:
    case Ev::NextHold:
        if (board::kKeyMap == board::KeyMap::Icons) {
            if (!phone_key(e))
                seek_hold(e, now);
        } else if (e.kind == Ev::PrevHold) {
            np_.shuffle_key(now);
        } else if (!np_.variant()) {
            toggle_favorite(now);
        }
        return true;
    case Ev::PlayHold:
        np_.repeat_key(now);
        return true;
    case Ev::VolUp:
    case Ev::VolDown:
    case Ev::KnobCw:
    case Ev::KnobCcw:
        if (player_)
            player_->step_volume(vol_dir(e.kind), now);
        return true;
    default:
        return false;
    }
}

void App::leave_held(int64_t now)
{
    if (over_ != Over::Guard || guard_go_ == GuardGo::Leave) {
        mode_leave(now);
        return;
    }
    PageId mode = guard_page_;
    GuardGo go = guard_go_;
    uint32_t turns = turns_;
    close_guard(now, false);
    guard_pass_ = mode;
    switch (go) {
    case GuardGo::Leave:
        break;
    case GuardGo::Home:
        go_home(now);
        break;
    case GuardGo::NowPlaying:
        go_np(now);
        break;
    case GuardGo::Bluetooth:
        open_bt_page(now);
        break;
    case GuardGo::Settings:
        open_settings_page(now);
        break;
    case GuardGo::Gain:
    case GuardGo::Sleep:
        open_settings_page(now);
        pd_value_ = go == GuardGo::Gain ? SettingsPage::Key::Gain : SettingsPage::Key::Sleep;
        break;
    case GuardGo::Search:
        open_search_page(now);
        break;
    case GuardGo::Wifi:
        open_wifi_page(now);
        break;
    case GuardGo::UsbDac:
        enter_usb_dac(now);
        break;
    case GuardGo::UsbAnswer:
        if (enter_usb_dac(now) && sys_)
            sys_->usb_audio_answer();
        break;
    }
    guard_pass_ = PageId::Hub;
    if (turns_ != turns && in_stack(mode) && !(phase_ == Phase::PageExit && popping_ && top() == mode))
        leave_mode_page(mode);
}

void App::leave_mode_page(PageId id)
{
    (id == PageId::Bt ? bt_page_.eq_pane() : usb_dac_page_.eq_pane()).confirm();
    stack_remove(id);
}

void App::user_back(int64_t now)
{
    if (guarded(top()) && exit_gated(top())) {
        guard_leave(top(), GuardGo::Leave, now);
        return;
    }
    pop_page(now);
}

void App::cancel_exit()
{
    exit_hold_ = false;
    hdr_hold_at_ = -1;
}

void App::mode_leave(int64_t now)
{
    if (over_ == Over::Volume)
        vol_.dismiss();
    else if (over_ == Over::PullDown)
        pull_.dismiss();
    else if (over_ == Over::Dialog)
        dialog_dismiss(now);
    guard_down_at_ = -1;
    if (kbd_.active())
        kbd_.close();
    adjust_close(true, now);
    close_value_sheet(true, true, now);
    close_row_sheet(true, now);
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    hide_saver(now, Hide::Land);
    full_redraw();
    pop_page(now);
}

void App::event(const Event& in, int64_t now)
{
    if (pad_only(in) && !pad_keyboard())
        return;
    Event e = scoped(in);
    if (!step_on_ && step_last_ < 0) {
        event_at(e, now);
        return;
    }
    int64_t t = step_time(now);
    Event f = e;
    f.ms += t - now;
    if (f.tap_at >= 0)
        f.tap_at += t - now;
    event_at(f, t);
    step_begin(t);
}

void App::event_at(const Event& e, int64_t now)
{
    if (e.kind == Ev::HoldLocked) {
        hold_locked(now);
        return;
    }
    fonts_.input();
    int64_t was = ev_ms_;
    ev_ms_ = e.ms;
    if (!held_replay_ && (e.kind == Ev::TouchDown || e.kind == Ev::TouchUp))
        finger_ = e.kind == Ev::TouchDown;
    if (!held_replay_ && e.kind == Ev::TouchDown) {
        lat_at_ = now;
        lat_seq_ = frame_seq_;
    }
    input_depth_++;
    if (over_dirty_ && over_motion() && !over_closing_)
        overlay_layer(now);
    if (!hold_event(e, now))
        run_event(e, now);
    input_depth_--;
    ev_ms_ = was;
}

void App::hold_locked(int64_t now)
{
    if (po_ || off_ || over_ == Over::Volume || over_ == Over::Jump || over_ == Over::PullDown)
        return;
    bool words = toast_.artist() == kHoldLine && toast_.title() == kHoldHint;
    if (words && toast_.showing(now))
        return;
    if ((over_ == Over::Dialog || over_ == Over::Guard) && !words && toast_.visible(now))
        hide_toast();
    toast_.show(now, kHoldLine, kHoldHint);
}

bool App::hold_toast_up(int64_t now) const
{
    return toast_.visible(now) && toast_.artist() == kHoldLine && toast_.title() == kHoldHint;
}

bool App::player_key(const Event& e) const
{
    if (e.src != Src::Board || e.kind == Ev::MediaPlay || e.kind == Ev::MediaPause)
        return true;
    if ((np_moving() || panning()) && (e.kind == Ev::VolUp || e.kind == Ev::VolDown || e.kind == Ev::VolUpHold ||
                                       e.kind == Ev::VolDownHold))
        return true;
    bool track = e.kind == Ev::Prev || e.kind == Ev::Next || e.kind == Ev::PrevHold || e.kind == Ev::NextHold ||
                 e.kind == Ev::PrevHoldEnd || e.kind == Ev::NextHoldEnd;
    Shown s = shown_at(e.pressed());
    bool np = np_phase(s.phase) && (s.over == Over::None || s.over == Over::Volume) && !storage_;
    if (!board::kHasNav)
        return track || e.kind == Ev::Play || (board::kKeyMap == board::KeyMap::Icons && e.kind == Ev::PowerDouble) ||
               (np && e.kind == Ev::PlayHold);
    if (!np)
        return false;
    switch (e.kind) {
    case Ev::PlayHold:
    case Ev::VolUp:
    case Ev::VolDown:
    case Ev::VolUpHold:
    case Ev::VolDownHold:
    case Ev::VolUpRelease:
    case Ev::VolDownRelease:
        return true;
    case Ev::Play:
    case Ev::SelectDown:
    case Ev::SelectUp:
        return !board::kPrevNextVol || s.phase == Phase::Np;
    case Ev::KnobCw:
    case Ev::KnobCcw:
        return board::kPrevNextVol;
    default:
        return track;
    }
}

bool App::header_word(fx x, fx y) const
{
    if (top() == PageId::Album)
        return album_.header_hit(x, y);
    if (top() == PageId::AlbumCol)
        return albcol_.header_hit(x, y);
    if (top() == PageId::SvcAlbum)
        return svc_album_.header_hit(x, y);
    const Chrome* c = header_chrome(top());
    return c && c->header_hit(x, y);
}

void App::press_event(const Event& e)
{
    if (e.kind == Ev::TouchDown) {
        if (!move_.live() || !mv_.leave_lit)
            press_clear();
        Chrome* c = phase_ == Phase::Page ? header_chrome(top()) : nullptr;
        bool head = c && c->header_hit(e.x, e.y);
        int pv = c ? c->pivot_hit(e.x, e.y) : -1;
        if (head && (top() == PageId::Bt || top() == PageId::UsbDac || top() == PageId::Wifi))
            pv = -1;
        if (!head && pv < 0)
            return;
        c->press(pv >= 0 ? pv : Chrome::kHeader);
        press_chrome_ = c;
        press_x_ = e.x;
        press_y_ = e.y;
    } else if (press_chrome_ && e.kind == Ev::TouchMove && !touch_tap(press_x_, press_y_, e.x, e.y)) {
        press_clear();
    } else if (press_chrome_ && e.kind == Ev::TouchUp) {
        press_chrome_->lift();
    }
}

void App::press_up(int64_t now)
{
    if (menu_.pressed() >= 0 && !over_closing_) {
        menu_.press(-1);
        over_dirty_ = true;
    }
    if (!press_chrome_)
        return;
    press_chrome_->lift();
    press_chrome_->settle();
    press_tick(now);
}

void App::press_tick(int64_t now)
{
    Chrome* c = press_chrome_;
    if (!c)
        return;
    int part = c->pressed();
    if (part == Chrome::kNoPress ||
        (c->lifted() && !(part == Chrome::kHeader ? move_.live() && mv_.leave_lit : c->lit(part, now))))
        press_clear();
}

void App::press_clear()
{
    if (!press_chrome_)
        return;
    press_chrome_->clear();
    press_chrome_ = nullptr;
}

bool App::back_target(fx x, fx y, int64_t now) const
{
    if (phase_ == Phase::NpExit && back_ring_hit(x, y, kNpBackRing))
        return true;
    if (phase_ == Phase::PageExit && ((top() == PageId::Np && back_ring_hit(x, y, kNpBackRing)) || header_word(x, y)))
        return true;
    bool band = bar_over() && y >= NavBar::top();
    if (over_ == Over::Sheet && over_motion() && !over_closing_ && !band) {
        int h = menu_.panel_h();
        fx p = sheet_in(now - over_start_).rise;
        if (y < fx_div(fx_int(menu_.bottom_px() - h + fx_round(fx_mul(kOne - p, fx_int(h)))), ppu()))
            return true;
    }
    if ((over_ == Over::Sheet || over_ == Over::Dialog) && !band && menu_.hit(y) < 0 &&
        (menu_.form() == Menu::Dialog ? !menu_.title_hit(x, y) && !menu_.lead_hit(y)
                                      : y < fx_div(fx_int(menu_.bottom_px() - menu_.panel_h()), ppu())))
        return true;
    if (!bar_here() || y < NavBar::top())
        return false;
    fx a[NavBar::kSlots];
    nav_alpha(now, a);
    return nav_.hit(x, y, a) == NavBar::Back;
}

bool App::reversible() const
{
    if (over_ != Over::None)
        return over_motion() && !over_closing_ && rise_seq_ == motion_seq_;
    return pending_page_ != PageId::UsbDac &&
           ((phase_ == Phase::PageExit && !popping_ && top() == turn_from_) || phase_ == Phase::HomeExit);
}

bool App::hold_starts(const Event& e, int64_t now) const
{
    if (((phase_ == Phase::PageExit && popping_) || phase_ == Phase::NpExit) && over_ == Over::None)
        return e.kind == Ev::TouchDown && back_target(e.x, e.y, now);
    if (pan_settling() && over_ == Over::None && !po_ && !held_at(now))
        return e.kind == Ev::SelectDown;
    if (!reversible())
        return false;
    bool band = edge_band(e.x) != Gesture::Edge::None && over_ != Over::Keyboard &&
                !(bar_over() && e.y >= NavBar::top());
    return e.kind == Ev::SelectDown || (e.kind == Ev::TouchDown && (back_target(e.x, e.y, now) || band));
}

bool App::hold_event(const Event& e, int64_t now)
{
    if (held_replay_)
        return false;
    drop_vol_due(e);
    if (e.kind == Ev::TouchDown && pan_drag_)
        pan_end(false, now);
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (held_drop_ && touch) {
        held_drop_ = e.kind == Ev::TouchMove;
        if (e.kind != Ev::TouchDown)
            return true;
    }
    if (held_tap_ && touch) {
        const Event& d = held_down_;
        if (e.kind == Ev::TouchMove && touch_tap(d.x, d.y, e.x, e.y))
            return false;
        held_tap_ = false;
        if (e.kind != Ev::TouchUp || !touch_tap(d.x, d.y, e.x, e.y))
            return false;
        cancel_touch();
        held_back(now);
        return true;
    }
    if (pan_finishing_ && panning() && !po_ && !player_key(e) && !continuation(e)) {
        if (press_end(e.kind) && !held_start(e))
            end_arrives(e, now);
        else
            held_.push_back({e});
        return true;
    }
    if (held_seg_ < 0 && pan_input(e, now))
        return true;
    if (held_seg_ < 0) {
        if (hold_starts(e, now)) {
            held_target_ = e.kind == Ev::TouchDown && back_target(e.x, e.y, now);
            held_band_ = e.kind == Ev::TouchDown && edge_band(e.x) != Gesture::Edge::None;
            held_seq_ = motion_seq_;
            held_dev_ = phase_ == Phase::PageExit && popping_ && device_pop_;
            held_seg_ = (int)held_.size();
            held_.push_back({e});
            return true;
        }
        if (held_.empty() || player_key(e) || !press_end(e.kind))
            return false;
        end_arrives(e, now);
        return true;
    }
    if (player_key(e))
        return false;
    const Event& d = held_[(size_t)held_seg_].e;
    if (continuation(e) || (d.kind == Ev::SelectDown && (e.kind == Ev::TouchMove || e.kind == Ev::TouchUp) &&
                            turn_motion_ && touch_seq_ != motion_seq_))
        return false;
    if (press_end(e.kind) && !held_start(e)) {
        end_arrives(e, now);
        return true;
    }
    bool keep = false;
    if (d.kind == Ev::SelectDown) {
        keep = e.src == Src::Board && (e.kind == Ev::SelectDown || e.kind == Ev::SelectUp);
    } else if (e.kind == Ev::TouchMove) {
        bool swiped = std::any_of(held_.begin() + held_seg_, held_.end(), [&d](const Held& h) {
            return h.then < 0 && h.e.kind == Ev::TouchMove && !touch_tap(d.x, d.y, h.e.x, h.e.y);
        });
        keep = touch_tap(d.x, d.y, e.x, e.y) || swiped ||
               (held_band_ && axis_of(e.x - d.x, e.y - d.y) == Axis::Horizontal);
    }
    if (keep) {
        held_.push_back({e});
        return true;
    }
    if (held_seq_ == motion_seq_ && (reversible() || (pan_settling() && now < pan_.end())) && hold_back(e)) {
        held_.clear();
        held_seg_ = -1;
        if (pan_settling())
            pan_retarget(false, now);
        else
            motion_reverse(now);
        return true;
    }
    if (e.kind == Ev::TouchUp && held_target_ && touch_tap(d.x, d.y, e.x, e.y)) {
        auto first = held_.begin() + held_seg_;
        held_.erase(std::remove_if(first, held_.end(), [](const Held& h) { return h.then < 0; }), held_.end());
        if (!held_dev_)
            held_.push_back({e, -1, true});
        held_seg_ = -1;
        replay(now);
        return true;
    }
    replay(now);
    if (pan_finishing_ && panning() && !player_key(e) && !continuation(e)) {
        held_.push_back({e});
        return true;
    }
    if (held_drop_ && touch) {
        held_drop_ = e.kind == Ev::TouchMove;
        return true;
    }
    return false;
}

bool App::pan_input(const Event& e, int64_t now)
{
    if (!pan_settling() || over_ != Over::None || off_ || po_ || held_at(now) || player_key(e) ||
        e.kind == Ev::TouchMove || e.kind == Ev::TouchUp || e.kind == Ev::SelectDown || press_end(e.kind) ||
        continuation(e))
        return false;
    if ((e.kind == Ev::KnobDouble || (board::kHasNav && e.kind == Ev::PlayDouble)) && now < pan_.end()) {
        pan_retarget(false, now);
        return true;
    }
    pan_land(now);
    if (!pan_moving_)
        return false;
    held_.push_back({e});
    return true;
}

bool App::held_start(const Event& e) const
{
    return std::any_of(held_.begin(), held_.end(), [&e](const Held& h) {
        return key_of(h.e.kind) == key_of(e.kind) && h.e.src == e.src && h.e.pressed() == e.pressed();
    });
}

bool App::hold_back(const Event& e) const
{
    const Event& d = held_[(size_t)held_seg_].e;
    if (d.kind == Ev::SelectDown)
        return e.kind == Ev::PlayDouble && e.src == Src::Board && e.pressed() >= motion_at_;
    if (e.kind != Ev::TouchUp)
        return false;
    if (held_target_ && touch_tap(d.x, d.y, e.x, e.y))
        return true;
    if (!held_band_)
        return false;
    Gesture g;
    Gesture::Edge edge = edge_band(d.x);
    g.arm(d.x, d.y, edge, false, false, d.ms);
    for (auto h = held_.begin() + held_seg_; h != held_.end(); ++h)
        if (h->then < 0 && h->e.kind == Ev::TouchMove)
            g.move(h->e.x, h->e.y, h->e.ms);
    return g.up(e.x, e.y, e.ms, e.bare_lift) == (edge == Gesture::Edge::Left ? Swipe::Right : Swipe::Left);
}

bool App::held_here() const
{
    if (storage_ || off_)
        return false;
    if (over_ != Over::None)
        return bar_kind() && !over_moving_;
    return phase_ == Phase::Page || phase_ == Phase::Np;
}

void App::held_back(int64_t now)
{
    now_ = now;
    if (!held_here())
        return;
    if (over_ != Over::None)
        overlay_back(now);
    else if (phase_ == Phase::Np)
        np_back(now);
    else
        page_back(now);
}

void App::end_arrives(const Event& e, int64_t now)
{
    now_ = now;
    switch (e.kind) {
    case Ev::VolUpRelease:
    case Ev::VolDownRelease: {
        int v = e.kind == Ev::VolDownRelease;
        if (vol_tab_[v] && vol_release(v))
            held_.push_back({e, 1});
        return;
    }
    case Ev::PowerHoldShortEnd:
        lyrics_hold_at_ = -1;
        if (lyr_want_hold_ >= 0)
            held_.push_back({e, (int8_t)(lyr_want_hold_ > 0)});
        return;
    case Ev::SelectUp:
        select_edge(false, now);
        return;
    default: {
        int hb = hold_bit(e.kind);
        if (holds_ & hb) {
            holds_ &= ~hb;
            end_hold(hb);
        }
        return;
    }
    }
}

void App::end_action(const Event& e, bool on, int64_t now)
{
    now_ = now;
    if (e.kind == Ev::PowerHoldShortEnd) {
        set_lyrics_want(on, now);
        return;
    }
    int v = e.kind == Ev::VolDownRelease;
    tab_tap(v ? -1 : 1, v ? -kVolUpPivot : kVolUpPivot, e.ms, now);
}

void App::drain(int64_t now)
{
    now = step_time(now);
    if (held_seg_ >= 0 && held_[(size_t)held_seg_].e.kind == Ev::TouchDown &&
        now - held_[(size_t)held_seg_].e.ms >= ms(tok::input_keyHoldMs))
        held_due_ = true;
    if (held_due_)
        replay(now);
}

void App::replay(int64_t now)
{
    if (over_motion())
        overlay_land(now);
    if (turning())
        turn_land(now);
    else if (pan_settling() && over_ == Over::None)
        pan_land(now);
    std::vector<Held> q;
    q.swap(held_);
    held_due_ = false;
    int seg = held_seg_;
    bool target = seg >= 0 && held_target_;
    held_seg_ = -1;
    held_replay_ = true;
    input_depth_++;
    bool raw = false, drop = false;
    size_t i = 0;
    for (; i < q.size(); i++) {
        if (pan_finishing_) {
            held_.insert(held_.end(), q.begin() + i, q.end());
            i = q.size();
            break;
        }
        const Held& h = q[i];
        if (h.back) {
            if (!held_here())
                continue;
            held_back(now);
            if (!held_here()) {
                i++;
                break;
            }
        } else if (h.then >= 0) {
            if (!continuation(h.e))
                end_action(h.e, h.then > 0, now);
        } else if (!target || (int)i < seg) {
            if (!pan_input(h.e, now))
                event(h.e, now);
        } else if (held_dev_) {
            drop = true;
        } else if (held_here()) {
            event(h.e, now);
            raw = true;
        }
    }
    input_depth_--;
    held_replay_ = false;
    held_drop_ = held_drop_ || drop;
    if (raw && held_here()) {
        held_tap_ = true;
        held_down_ = q[(size_t)seg].e;
    }
    if (i < q.size()) {
        held_.assign(q.begin() + i, q.end());
        if (seg >= (int)i)
            held_seg_ = seg - (int)i;
    }
}

void App::drop_vol_due(const Event& e)
{
    if (vol_due_ && !player_key(e) && !continuation(e) && drops_volume(e))
        vol_due_ = false;
}

bool App::drops_volume(const Event& e) const
{
    switch (e.kind) {
    case Ev::TouchMove:
    case Ev::TouchUp:
    case Ev::PlayHoldLong:
    case Ev::KnobCw:
    case Ev::KnobCcw:
    case Ev::VolUp:
    case Ev::VolDown:
    case Ev::VolUpHold:
    case Ev::VolDownHold:
        return false;
    case Ev::Prev:
    case Ev::Next:
    case Ev::PrevHold:
    case Ev::NextHold:
        return !board::kPrevNextVol;
    case Ev::SelectDown:
    case Ev::Play:
        return !board::kPrevNextVol || phase_ != Phase::NpEnter;
    default:
        return !press_end(e.kind);
    }
}

bool App::continuation(const Event& e) const
{
    if (!turn_motion_ || e.pressed() >= motion_at_)
        return false;
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
    case Ev::KnobSelect:
    case Ev::KnobDouble:
    case Ev::Prev:
    case Ev::Next:
    case Ev::PrevHold:
    case Ev::NextHold:
    case Ev::Play:
    case Ev::PlayHold:
    case Ev::PlayHoldLong:
    case Ev::PlayDouble:
    case Ev::PowerHoldShort:
    case Ev::VolUpRelease:
    case Ev::VolDownRelease:
        return true;
    default:
        return false;
    }
}

bool App::motion_input(const Event& e, int64_t now)
{
    bool touch = e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (e.kind == Ev::TouchDown) {
        touch_seq_ = motion_seq_;
        mv_.touch_part = -1;
    }
    if (player_key(e))
        return false;
    if (touch ? turn_motion_ && touch_seq_ != motion_seq_ : continuation(e)) {
        if (e.kind == Ev::TouchUp) {
            take_touch();
            saver_touch_ = false;
        }
        if (e.kind == Ev::VolUpRelease || e.kind == Ev::VolDownRelease)
            vol_release(e.kind == Ev::VolDownRelease);
        swipe_watched_ = swipe_watched_ || touch;
        hide_saver(now, Hide::Fade);
        return true;
    }
    bool closing = phase_ == Phase::NpExit || shown_at(e.pressed()).phase == Phase::NpExit;
    if (closing && e.kind == Ev::PowerDouble)
        return true;
    if (closing && (e.kind == Ev::KnobDouble || (board::kHasNav && e.kind == Ev::PlayDouble))) {
        if (turning())
            turn_land(now);
        held_back(now);
        return true;
    }
    if (off_ || held_at(now) || touch || press_end(e.kind))
        return false;
    if (overlay_unprompted() && !over_closing_ && pick_or_move(e.kind) && (rise_end_ < 0 || e.pressed() <= rise_end_)) {
        if (over_motion())
            overlay_land(now);
        hide_saver(now, Hide::Fade);
        return true;
    }
    if (!(over_motion() || turning()))
        return false;
    bool back = e.kind == Ev::KnobDouble || (board::kHasNav && e.kind == Ev::PlayDouble);
    if (reversible() && back && shown_at(e.pressed()).phase == phase_) {
        motion_reverse(now);
        return true;
    }
    if (back && over_ == Over::None && move_retargetable()) {
        move_retarget(now);
        return true;
    }
    if (e.kind == Ev::TouchDown && over_ == Over::None)
        move_touch_down(e);
    if (over_motion())
        overlay_land(now);
    if (turning())
        turn_land(now);
    resume_keyboard();
    if (e.kind == Ev::TouchDown)
        touch_seq_ = motion_seq_;
    return false;
}

void App::motion_reverse(int64_t now)
{
    if (over_ != Over::None)
        overlay_back(now);
    else
        turn_reverse(now);
}

void App::run_event(const Event& e, int64_t now)
{
    if (po_) {
        now_ = now;
        bool step = e.kind == Ev::VolUp || e.kind == Ev::VolDown ||
                    (over_ == Over::Volume && (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw));
        bool side = board::kPrevNextVol && (e.kind == Ev::Prev || e.kind == Ev::Next);
        if (player_ && step)
            player_->step_volume(vol_dir(e.kind), now);
        if (player_ && (step || side))
            open_volume(now);
        return;
    }
    if (keys_guard(e, now))
        return;
    if (held_at(now) && (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw || e.kind == Ev::KnobSelect ||
                         e.kind == Ev::KnobDouble || e.kind == Ev::TouchDown || e.kind == Ev::TouchMove ||
                         e.kind == Ev::TouchUp || e.kind == Ev::SelectDown || e.kind == Ev::SelectUp))
        return;
    if (e.kind == Ev::SelectDown || e.kind == Ev::SelectUp) {
        now_ = now;
        if (e.kind == Ev::SelectDown && motion_input(e, now))
            return;
        select_edge(e.kind == Ev::SelectDown, now);
        return;
    }
    note_off_input(now);
    if (e.kind == Ev::TouchUp)
        release_thumbs(now);
    resume_keyboard();
    Shown pressed_on = shown_at(e.pressed());
    bool on_bl1 = pressed_on.over == Over::Guard && (pressed_on.phase == Phase::Page || pressed_on.phase == Phase::Np);
    bool on_mode = (pressed_on.phase == Phase::Page || pressed_on.phase == Phase::PageEnter) && guarded(top());
    bool arm = e.kind == Ev::PlayHold && e.src == Src::Board && !continuation(e) &&
               (on_bl1 || (on_mode && !lock_shown_)) && (exit_ready() || page_moving()) &&
               (over_ == Over::None || over_ == Over::Volume || (over_ == Over::Guard && !over_closing_));
    bool tap = e.src == Src::Board && e.tap_at >= 0;
    if ((e.kind != Ev::PlayHoldLong || e.src != Src::Board) && !(tap && e.tap_at < exit_at_))
        exit_hold_ = false;
    if (hdr_hold_at_ >= 0 && !(tap && e.tap_at < hdr_hold_at_) &&
        !(e.kind == Ev::TouchMove && touch_tap(hdr_x_, hdr_y_, e.x, e.y)))
        hdr_hold_at_ = -1;
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (touch)
        swipe_seen_ = swipe_watched_ = false;
    if (e.kind == Ev::TouchUp)
        swipe_lift(e, now);
    handle(e, now);
    if (e.kind == Ev::TouchUp)
        press_up(now);
    if (arm && exit_ready()) {
        exit_hold_ = true;
        exit_over_ = over_;
        exit_at_ = e.ms;
    }
    bool header = top() == PageId::UsbDac ? usb_dac_page_.header_pressed() : bt_page_.header_pressed();
    if (e.kind == Ev::TouchDown && exit_ready() && over_ == Over::None && header) {
        hdr_hold_at_ = e.ms;
        hdr_x_ = e.x;
        hdr_y_ = e.y;
    }
    if (touch && !swipe_watched_)
        swipe_watch(e, now);
    adjust_check(now);
    bt_scope_edge(now);
    usb_dac_edge(now);
}

bool App::tab_context() const
{
    if (over_ != Over::None || vol_due_ || storage_ || saver_.shown() || held_at(now_))
        return false;
    return phase_ == Phase::Page && pivot_page(top());
}

void App::vol_key(const Event& e, int64_t now)
{
    int v = e.kind == Ev::VolDownHold || e.kind == Ev::VolDownRelease;
    if (!vol_tab_[v])
        return;
    if (e.kind == Ev::VolUpHold || e.kind == Ev::VolDownHold) {
        vol_held_[v] = true;
        if (over_ == Over::None && !storage_)
            open_volume(now);
        return;
    }
    if (vol_release(v))
        tab_tap(v ? -1 : 1, v ? -kVolUpPivot : kVolUpPivot, e.ms, now);
}

bool App::vol_release(int v)
{
    bool tap = !vol_held_[v] && !vol_guard_[v];
    vol_tab_[v] = vol_held_[v] = vol_guard_[v] = false;
    return tap;
}

bool App::tab_tap(int up, int pivot, int64_t at, int64_t now)
{
    if (adjust_coarse()) {
        adjust_step(adj_side_, up, true, now);
        return true;
    }
    if (!tab_context())
        return false;
    pivot_key({pivot < 0 ? Ev::Prev : Ev::Next, at}, now);
    return true;
}

void App::side_key(const Event& e, int64_t now)
{
    int d = e.kind == Ev::Next || e.kind == Ev::NextHold ? 1 : -1;
    if ((e.kind == Ev::Prev || e.kind == Ev::Next) && tab_tap(d, d, e.ms, now))
        return;
    bool menu = over_ != Over::None && over_ != Over::Volume && over_ != Over::PullDown;
    if (menu || (storage_ && !mount_shown()) || !player_)
        return;
    if (over_ == Over::PullDown)
        drop_pulldown();
    if (page_settled())
        open_volume(now);
}

bool App::nav_event(Event& e, int64_t now)
{
    if (mini_ && e.kind == Ev::KnobDouble) {
        if (over_ == Over::Volume && vol_.visible(now))
            vol_close(now);
        else
            mini_hide_ = true;
        return true;
    }
    if (e.kind == Ev::PivotPrev || e.kind == Ev::PivotNext) {
        int d = e.kind == Ev::PivotNext ? 1 : -1;
        tab_tap(d, d, e.ms, now);
        return true;
    }
    switch (e.kind) {
    case Ev::VolUpHold:
    case Ev::VolDownHold:
    case Ev::VolUpRelease:
    case Ev::VolDownRelease:
        vol_key(e, now);
        return true;
    default:
        break;
    }
    if (e.kind == Ev::VolUp || e.kind == Ev::VolDown) {
        int v = e.kind == Ev::VolDown;
        if (!e.nav)
            return vol_tab_[v];
        vol_tab_[v] = board::kHasNav && (tab_context() || adjust_coarse());
        vol_held_[v] = false;
        return vol_tab_[v];
    }
    if (!board::kHasNav || e.src != Src::Board)
        return false;
    bool np = np_phase(phase_) || (np_phase(shown_at(e.pressed()).phase) && player_key(e));
    if (np && (over_ == Over::None || over_ == Over::Volume) && !storage_) {
        if (e.kind != Ev::PowerDouble)
            return false;
        if (phase_ != Phase::Np)
            return true;
        hide_saver(now, Hide::Land);
        if (over_ == Over::Volume) {
            vol_.dismiss();
            over_ = Over::None;
            full_redraw();
        }
        np_back(now);
        return true;
    }
    if (board::kPrevNextVol && (e.kind == Ev::Prev || e.kind == Ev::Next || e.kind == Ev::PrevHold ||
                                 e.kind == Ev::NextHold)) {
        side_key(e, now);
        return true;
    }
    bool menu = over_ != Over::None && over_ != Over::Volume && over_ != Over::PullDown;
    bool acts = e.kind == Ev::Prev || e.kind == Ev::Next || e.kind == Ev::Play || e.kind == Ev::PlayDouble ||
                e.kind == Ev::PlayHold || e.kind == Ev::PrevHold || e.kind == Ev::NextHold ||
                e.kind == Ev::PowerDouble;
    if (!menu && !storage_ && saver_.shown() && acts) {
        hide_saver(now, e.kind == Ev::PowerDouble || e.kind == Ev::PlayDouble ? Hide::Land : Hide::Fade);
        if (e.kind == Ev::PlayHold)
            open_sheet(now);
        if (e.kind != Ev::PowerDouble)
            return true;
    } else if (!menu && !storage_ && (over_ == Over::Volume || over_ == Over::PullDown) && acts) {
        if (over_ == Over::Volume)
            vol_.dismiss();
        else
            pull_.dismiss();
        over_ = Over::None;
        full_redraw();
    }
    switch (e.kind) {
    case Ev::Prev:
        e.kind = Ev::KnobCcw;
        return false;
    case Ev::Next:
        e.kind = Ev::KnobCw;
        return false;
    case Ev::Play:
        e.kind = Ev::KnobSelect;
        return false;
    case Ev::PlayDouble:
        if (!menu && !storage_ && phase_ == Phase::Home && !qp_front_ && !pan_moving_ && !pan_pressed(e) &&
            strcmp(items_[focus_].name, "music") == 0) {
            shuffle_library(now);
            return true;
        }
        e.kind = Ev::KnobDouble;
        return false;
    case Ev::PlayHold:
        if (over_ == Over::Adjust) {
            adjust_typed(adj_side_, now);
            return true;
        }
        if (over_ == Over::Sheet && !over_moving_ && row_typed(menu_.focus())) {
            row_keyboard(menu_.focus(), now);
            return true;
        }
        if (!menu && mount_shown()) {
            if (over_ == Over::None)
                open_volume(now);
            return true;
        }
        if (menu || storage_)
            return true;
        if (phase_ == Phase::Home && !qp_front_)
            key_pan(true, now);
        else if (phase_ != Phase::Home || !pan_pressed(e))
            open_sheet(now);
        return true;
    case Ev::PrevHold:
    case Ev::NextHold:
        nav_rep_ = e.kind == Ev::NextHold ? 1 : -1;
        nav_rep_bit_ = hold_bit(e.kind);
        nav_rep_at_ = now + ms(tok::input_volumeRepeatMs);
        nav_rep_press_ = e.pressed();
        e.kind = nav_rep_ > 0 ? Ev::KnobCw : Ev::KnobCcw;
        return false;
    case Ev::PowerDouble:
        if (menu || storage_)
            return true;
        e.kind = Ev::PlayDouble;
        return false;
    default:
        return false;
    }
}

void App::handle(Event e, int64_t now)
{
    now_ = now;
    if (over_ == Over::Adjust && adj_hud_.closing()) {
        adj_ = Adj::None;
        adj_hud_.drop();
        over_ = Over::None;
        full_redraw();
    }
    bool nav_key = board::kHasNav && e.src == Src::Board;
    if (over_ == Over::PullDown && pull_.closing() &&
        (e.kind == Ev::VolUp || e.kind == Ev::VolDown || e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw ||
         e.kind == Ev::KnobDouble || (!nav_key && (e.kind == Ev::PlayHold || e.kind == Ev::PlayDouble))))
        drop_pulldown();
    if (board::kKeyMap == board::KeyMap::Icons && e.kind == Ev::PowerDouble)
        e.kind = Ev::Play;
    if (e.kind == Ev::PowerHoldShortEnd) {
        lyrics_hold_at_ = -1;
        if (lyr_want_hold_ >= 0)
            set_lyrics_want(lyr_want_hold_ > 0, now);
        return;
    }
    int hb = hold_bit(e.kind);
    bool hold_end = e.kind == Ev::PrevHoldEnd || e.kind == Ev::NextHoldEnd || e.kind == Ev::RemoteRewEnd ||
                    e.kind == Ev::RemoteFfEnd;
    if ((off_ && !off_key(e.kind)) || (hold_end && !(holds_ & hb)))
        return;
    if (e.kind == Ev::PlayHoldLong) {
        if (exit_hold_ && e.src == Src::Board && exit_ready() &&
            (over_ == exit_over_ || (exit_over_ == Over::Volume && over_ == Over::None)))
            leave_held(now);
        exit_hold_ = false;
        return;
    }
    if (hb)
        holds_ = hold_end ? holds_ & ~hb : holds_ | hb;
    bool turn = e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw || e.kind == Ev::VolUp || e.kind == Ev::VolDown;
    bool locked = off_ && turn && prefs().lock_knob;
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (e.kind == Ev::TouchDown)
        land_qp_ = qp_front_;
    if (!locked && !(off_ && touch)) {
        last_input_ = now;
        input_by_ = "event";
        input_kind_ = (int)e.kind;
        input_src_ = (int)e.src;
        sleep_off_at_ = -1;
    }
    if (touch && vol_drop(e))
        return;
    if (off_) {
        if (hold_end) {
            end_hold(hb);
            return;
        }
        if (phone_key(e))
            return;
        switch (e.kind) {
        case Ev::KnobCw:
        case Ev::KnobCcw:
        case Ev::VolUp:
        case Ev::VolDown:
            if (player_ && !locked)
                player_->step_volume(vol_dir(e.kind), now);
            break;
        case Ev::KnobSelect:
        case Ev::KnobDouble:
        case Ev::PowerTap:
            wake(now);
            break;
        case Ev::Play:
        case Ev::Prev:
        case Ev::Next:
            if (!in_stack(PageId::UsbDac))
                transport(e, now);
            break;
        default:
            break;
        }
        return;
    }
    if (lock_event(e, now))
        return;
    if (over_ == Over::Guard) {
        bool early = e.src == Src::Board && player_key(e) && shown_at(e.pressed()).over != Over::Guard;
        if (!early || !guard_player_key(e, now))
            guard_event(e, now);
        return;
    }
    if (boot_event(e, now))
        return;
    if (exit_input(e))
        return;
    bool landed = e.kind == Ev::TouchDown && turning();
    if (motion_input(e, now))
        return;
    move_touch(e);
    if (keyboard_pad(e, now))
        return;
    if (pad_event(e, now))
        return;
    if (nav_event(e, now))
        return;
    if ((e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw || e.kind == Ev::KnobSelect || e.kind == Ev::KnobDouble) &&
        keys_held(now))
        return;
    if (saver_event(e, now)) {
        if (hb && !hold_end)
            holds_ &= ~hb;
        return;
    }
    if (hold_end) {
        end_hold(hb);
        return;
    }
    if (e.kind == Ev::PowerHoldShort) {
        if (lyrics_toggle_key(now, true))
            lyrics_hold_at_ = e.ms;
        return;
    }
    if (e.kind == Ev::PowerHold && lyrics_hold_at_ >= 0) {
        bool same = e.ms - lyrics_hold_at_ == ms(tok::input_knobHoldLongMs) - ms(tok::input_knobHoldMs);
        lyrics_hold_at_ = -1;
        lyr_want_hold_ = -1;
        if (same && phase_ == Phase::Np)
            undo_lyrics();
    }
    bool step = e.src == Src::Board && (e.kind == Ev::Prev || e.kind == Ev::Next);
    if (step && adjust_coarse()) {
        adjust_step(adj_side_, e.kind == Ev::Next ? 1 : -1, true, now);
        return;
    }
    if (np_hold(e, now) || (step && pivot_key(e, now)) || phone_key(e))
        return;
    bool dac = dac_held();
    switch (e.kind) {
    case Ev::Play:
        if (!dac)
            transport(e, now);
        return;
    case Ev::Prev:
    case Ev::Next:
        np_skip(e, now);
        return;
    case Ev::PlayHold:
        if (over_ == Over::None && (!storage_ || mount_shown()))
            open_volume(now);
        return;
    case Ev::PlayDouble:
        if (over_ == Over::None && !storage_) {
            if (phase_ == Phase::Np)
                np_back(now);
            else if (phase_ == Phase::Page && top() == PageId::Queue)
                pop_page(now);
            else if (!dac)
                open_now_playing(now);
        }
        return;
    case Ev::PrevHold:
    case Ev::NextHold:
    case Ev::RemoteRew:
    case Ev::RemoteFf:
        seek_hold(e, now);
        return;
    case Ev::PowerTap:
        if (over_ == Over::PullDown)
            drop_pulldown();
        if (over_ == Over::None || over_ == Over::Volume)
            screen_off(now);
        return;
    case Ev::VolUp:
    case Ev::VolDown:
        if (!player_ || (storage_ && !mount_shown()) || (over_ != Over::None && over_ != Over::Volume) ||
            (!page_settled() && !held_at(now) && !np_moving() && !panning()))
            return;
        if (phase_ == Phase::Np) {
            np_.touched(now);
            np_.cancel_touch();
            np_.clear_title_focus();
        }
        player_->step_volume(e.kind == Ev::VolUp ? 1 : -1, now);
        vol_.anchor(player_->percent());
        open_volume(now);
        return;
    case Ev::KnobDouble:
        knob_back(now);
        return;
    default:
        break;
    }
    if (touch && bar_over() && bar_event(e, now))
        return;
    if (over_ != Over::None) {
        overlay_event(e, now);
        return;
    }
    if (!storage_ && pull_event(e, now))
        return;
    if (!storage_ && toast_event(e, now))
        return;
    if (e.kind == Ev::TouchDown) {
        lp_armed_ = true;
        lp_at_ = e.ms;
        lp_x_ = e.x;
        lp_y_ = e.y;
    } else if (e.kind == Ev::TouchUp || (e.kind == Ev::TouchMove && !touch_tap(lp_x_, lp_y_, e.x, e.y))) {
        lp_armed_ = false;
    }
    bool home = phase_ == Phase::Home || phase_ == Phase::HomeEnter;
    if (e.kind == Ev::PowerHold) {
        open_power(now);
        return;
    }
    if (storage_) {
        storage_event(e, now);
        return;
    }
    if (phase_ == Phase::Home && pan_moving_)
        return;
    if (touch)
        swipe_seen_ = true;
    if (touch && bar_event(e, now)) {
        lp_armed_ = false;
        return;
    }
    if (touch)
        press_event(e);
    bool land = landscape();
    if (phase_ == Phase::Home && land && e.kind == Ev::TouchDown)
        land_touch(e, now);
    if (phase_ == Phase::Home && (land && touch ? land_qp_ : qp_front_)) {
        quickplay_event(e, now);
        return;
    }
    if (np_phase(phase_) && (e.kind == Ev::KnobCw || e.kind == Ev::KnobCcw)) {
        np_.touched(now);
        np_.cancel_touch();
        np_.clear_title_focus();
        if (player_)
            player_->step_volume(vol_dir(e.kind), now);
        open_volume(now);
        return;
    }
    if (phase_ == Phase::Np && e.kind == Ev::KnobSelect)
        return;
    if (phase_ == Phase::Np) {
        np_.set_mark_live(var_at_ < 0);
        np_.set_slide_ok(!dac_held());
        switch (np_.event(e, now)) {
        case NowPlaying::Act::Back:
            np_back(now);
            break;
        case NowPlaying::Act::Queue:
            open_queue(now);
            break;
        case NowPlaying::Act::Favorite:
            toggle_favorite(now);
            break;
        case NowPlaying::Act::LyricsSheet:
            open_lyrics_sheet(now);
            break;
        case NowPlaying::Act::Lyrics:
            if (!np_.lyrics_mode() && lyrics_any())
                lyrics_toggle_key(now, false);
            break;
        case NowPlaying::Act::Controls:
            open_volume(now);
            break;
        case NowPlaying::Act::None:
            break;
        }
        return;
    }
    bool prep =
        phase_ == Phase::Page && e.kind == Ev::TouchDown && !stack_.empty() && (landed || page_idle(top(), now));
    if (phase_ == Phase::Page && e.kind == Ev::TouchDown &&
        (top() == PageId::Settings || top() == PageId::Playlists || top() == PageId::Stream))
        row_word_warm(top(), top() == PageId::Settings ? settings_.touch_row(e.y) : list_view(top())->row_at(e.y));
    if (phase_ == Phase::Page && e.kind == Ev::TouchUp && row_warm_seq_)
        row_warm_up_ = true;
    if (phase_ == Phase::Page && hub_page(top())) {
        switch (hub_at(top()).event(e, now)) {
        case Hub::Act::Back:
            back(now);
            break;
        case Hub::Act::Jump:
            open_jump(now);
            break;
        case Hub::Act::Select:
            hub_select(now);
            break;
        case Hub::Act::Ring:
            hub_ring(now);
            break;
        case Hub::Act::Query:
            search_keyboard(now);
            break;
        case Hub::Act::None:
            break;
        }
        if (e.kind == Ev::TouchDown && phase_ == Phase::Page && hub_page(top())) {
            if (hub_at(top()).letter_pressed())
                jump_prepare(now);
            else if (hub_at(top()).query_pressed())
                search_prepare(now);
        }
        if (e.kind == Ev::TouchUp)
            prep1_ = {};
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Artist) {
        detail_act(artist_, artist_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Album) {
        detail_act(album_, album_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::AlbumCol) {
        detail_act(albcol_, albcol_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Queue) {
        detail_act(queue_, queue_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Settings) {
        settings_act(settings_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::List) {
        detail_act(list_page_, list_page_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Playlists) {
        DetailPage::Act a = playlists_.event(e, now);
        if (a == DetailPage::Act::Play && playlists_.on_now_playing())
            open_now_playing(now);
        else
            detail_act(playlists_, a, now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::History) {
        detail_act(history_, history_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Stream) {
        detail_act(stream_page_, stream_page_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Apps) {
        detail_act(apps_page_, apps_page_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Rescan) {
        rescan_event(e, now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Service) {
        svc_act(svc_page_, svc_page_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::SvcArtist) {
        svc_act(svc_artist_, svc_artist_.event(e, now), now);
        if (prep)
            press_start(now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::SvcAlbum) {
        svc_act(svc_album_, svc_album_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::SvcLogin) {
        svc_login_act(svc_login_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Bt) {
        int was = bt_page_.pivot();
        BtPage::Act a = bt_page_.event(e, now);
        if (was != BtPage::Eq && bt_page_.pivot() == BtPage::Eq)
            eqs_.relist(card_mounted());
        switch (a) {
        case BtPage::Act::Back:
            user_back(now);
            break;
        case BtPage::Act::NowPlaying:
            open_now_playing(now);
            break;
        case BtPage::Act::NoPhone:
            bt_post(BtCommand::PhoneSelect, bt_.last_phone);
            break;
        case BtPage::Act::EqChanged:
            eq_changed(now);
            break;
        case BtPage::Act::EqDelete:
            open_eq_delete(now);
            break;
        case BtPage::Act::EqRename:
            open_eq_rename(now);
            break;
        case BtPage::Act::Codec:
            open_codec_sheet(now);
            break;
        case BtPage::Act::Bluetooth:
            open_audio_sheet(now);
            break;
        case BtPage::Act::EqBand:
            eq_sheet_act(EqPane::Act::Band, now);
            break;
        case BtPage::Act::EqBandAdded:
            eq_sheet_act(EqPane::Act::BandAdded, now);
            break;
        case BtPage::Act::EqImport:
            eq_sheet_act(EqPane::Act::Import, now);
            break;
        case BtPage::Act::EqPick:
            eq_sheet_act(EqPane::Act::Pick, now);
            break;
        case BtPage::Act::EqExport:
            eq_export(now);
            break;
        case BtPage::Act::None:
            break;
        }
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::UsbDac) {
        int was = usb_dac_page_.pivot();
        UsbDacPage::Act a = usb_dac_page_.event(e, now);
        if (was != UsbDacPage::Eq && usb_dac_page_.pivot() == UsbDacPage::Eq)
            eqs_.relist(card_mounted());
        usb_dac_act(a, now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::CompanionPair) {
        PairPage::Act a = pair_page_.event(e, now);
        if (a == PairPage::Act::Back)
            pop_page(now);
        else if (a == PairPage::Act::Open)
            pair_window(true, now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Wifi) {
        wifi_act(wifi_page_.event(e, now), now);
        return;
    }
    if (phase_ == Phase::Page && top() == PageId::Eq) {
        switch (eq_.event(e, now)) {
        case EqPage::Act::Back:
            pop_page(now);
            break;
        case EqPage::Act::Changed:
            eq_changed(now);
            break;
        case EqPage::Act::Delete:
            open_eq_delete(now);
            break;
        case EqPage::Act::Rename:
            open_eq_rename(now);
            break;
        case EqPage::Act::Band:
            eq_sheet_act(EqPane::Act::Band, now);
            break;
        case EqPage::Act::BandAdded:
            eq_sheet_act(EqPane::Act::BandAdded, now);
            break;
        case EqPage::Act::Import:
            eq_sheet_act(EqPane::Act::Import, now);
            break;
        case EqPage::Act::Pick:
            eq_sheet_act(EqPane::Act::Pick, now);
            break;
        case EqPage::Act::Export:
            eq_export(now);
            break;
        case EqPage::Act::None:
            break;
        }
        return;
    }
    if (phase_ != Phase::Home && phase_ != Phase::HomeEnter)
        return;
    switch (home_event(e, home, now)) {
    case HomeGo::Select:
        select(now);
        break;
    case HomeGo::Quickplay:
        show_quickplay(true, now);
        break;
    case HomeGo::Shuffle:
        shuffle_library(now, true);
        break;
    case HomeGo::None:
        break;
    }
}

App::HomeGo App::home_event(const Event& in, bool home, int64_t now)
{
    Scope scope(Fit::Std, "home.event");
    Event e = scoped(in);
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        if (home) {
            move_focus(focus_ + (e.kind == Ev::KnobCw ? 1 : -1), now);
            home_into(now);
            knob_focus(now, true);
        }
        break;
    case Ev::KnobSelect:
        return HomeGo::Select;
    case Ev::TouchMove:
        if (!touch_down_)
            break;
        home_vel_.add(e.ms, e.y);
        if (home_drag_) {
            home_scroll_.drag(e.y, home_vel_.per_s());
            home_focus_after_scroll(now);
            break;
        }
        if (!touch_tap(touch_x_, touch_y_, e.x, e.y)) {
            home_press_.cancel(now);
            home_items_.cancel(now);
            home_lit_.up();
            if (home && home_scroll_.limit() > 0 && axis_of(e.x - touch_x_, e.y - touch_y_) == Axis::Vertical) {
                home_drag_ = true;
                home_scroll_.begin(e.y);
            }
        }
        break;
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        bool caught = home_scroll_.grab(e.ms);
        home_drag_ = false;
        home_vel_.clear();
        home_vel_.add(e.ms, e.y);
        touch_item_ = home ? home_hit(e) : -1;
        knob_focus(now, false);
        if (caught && touch_item_ != -2)
            touch_item_ = -1;
        home_lit_.up();
        home_glow_.clear();
        home_back_glow_.clear();
        if (touch_item_ >= 0) {
            move_focus(touch_item_, now);
            home_items_.down(touch_item_, now);
            move_prepare(touch_item_, -1, now);
            home_lit_.down(touch_item_, items_[(size_t)touch_item_].alpha.end());
            home_glow_.down(touch_item_, now);
        }
        if (touch_item_ == -3)
            home_press_.down(now);
        break;
    }
    case Ev::TouchUp: {
        if (!touch_down_)
            break;
        touch_down_ = false;
        if (row_warm_seq_)
            row_warm_up_ = true;
        home_lit_.up();
        if (home_drag_) {
            home_drag_ = false;
            home_vel_.add(e.ms, e.y);
            home_scroll_.release(now, home_vel_.per_s());
            break;
        }
        int64_t dx = e.x - touch_x_, dy = e.y - touch_y_;
        int64_t slop = std_u(tok::touchSlop);
        if (dx * dx + dy * dy > slop * slop) {
            home_press_.cancel(now);
            home_items_.cancel(now);
            break;
        }
        home_press_.tap(now, phase_ == Phase::Home && touch_item_ == -3 && home_hit(e) == -3);
        home_items_.tap(now, home && touch_item_ >= 0 && home_hit(e) == touch_item_);
        if (touch_item_ >= 0)
            home_into(now);
        if (home && touch_item_ >= 0 && home_hit(e) == touch_item_)
            return HomeGo::Select;
        if (phase_ == Phase::Home && touch_item_ == -2 && home_hit(e) == -2)
            return HomeGo::Quickplay;
        if (phase_ == Phase::Home && touch_item_ == -3 && home_hit(e) == -3)
            return HomeGo::Shuffle;
        break;
    }
    default:
        log_info("funeos: event %d at %lld unmapped in this build\n", (int)e.kind, (long long)e.ms);
        break;
    }
    return HomeGo::None;
}

void App::remote_held(RemoteHeld& h) const
{
    for (uint32_t t : {np_.shown_track(), lyrics_.track, seek_track_, bd_track_, sheet_.index})
        if (remote_track(t))
            h.rows.insert(t);
    for (uint32_t t : sheet_.tracks)
        if (remote_track(t))
            h.rows.insert(t);
    if (!player_)
        return;
    if (sheet_.queue)
        h.keys.insert(player_->remote_key_at(sheet_.slot));
    if (link_served_rev_ == player_->queue_rev())
        h.keys.insert(link_served_.begin(), link_served_.end());
    if (!in_stack(PageId::Queue))
        return;
    const ListView& q = queue_.pane();
    for (int s = q.first_visible(); s >= 0 && s <= q.last_visible(); s++)
        h.keys.insert(player_->remote_key_at((uint32_t)s));
}

void App::link_queue_served(uint32_t from, uint32_t to)
{
    link_served_.clear();
    link_served_rev_ = player_ ? player_->queue_rev() : 0;
    for (uint32_t s = from; player_ && s < to && s < player_->slots(); s++)
        link_served_.push_back(player_->remote_key_at(s));
}

void App::set_player(Player* p)
{
    player_ = p;
    np_.set_player(p);
    hub_.set_player(p);
    search_hub_.set_player(p);
    artist_.set_player(p);
    list_page_.set_player(p);
    history_.set_player(p);
    if (p) {
        p->set_folders(hub_.folders());
        p->set_screen_off(off_);
        p->set_art_hold([w = std::weak_ptr<const App*>(self_)](bool on) {
            if (std::shared_ptr<const App*> a = w.lock())
                (*a)->tiles_.hold_decodes(on);
        });
        p->set_remote_holder([w = std::weak_ptr<const App*>(self_)](RemoteHeld& h) {
            if (std::shared_ptr<const App*> a = w.lock())
                (*a)->remote_held(h);
        });
        p->set_start_hold([w = std::weak_ptr<const App*>(self_)] {
            std::shared_ptr<const App*> a = w.lock();
            return a && ((*a)->receiver_hold() || (*a)->dac_held());
        });
        p->set_through_list([w = std::weak_ptr<const App*>(self_)] {
            std::shared_ptr<const App*> a = w.lock();
            return a ? (*a)->through_list() : ThroughList{};
        });
    }
    tiles_.set_remote([w = std::weak_ptr<const App*>(self_)](uint32_t t, std::string& id, std::string& ref) {
        std::shared_ptr<const App*> a = w.lock();
        return a && (*a)->svc_cover_of(t, id, ref);
    });
    if (prefs_)
        player_prefs(prefs());
}

void App::player_prefs(const Prefs& p)
{
    if (!player_)
        return;
    player_->set_volume_step(p.volume_step);
    player_->set_max_volume(p.max_volume);
    player_->set_balance(p.balance);
    player_->set_filter(p.filter);
    player_->set_full_scale((int)p.output_gain);
    player_->set_dsd_output(p.dsd_output);
    player_->set_replaygain(p.replaygain);
    player_->set_crossfade(p.crossfade_s);
    player_->set_crossfeed(p.crossfeed);
    player_->set_tube(p.tube);
    player_->set_width(p.width);
    player_->set_play_through(p.play_through);
}

bool App::local_audio() const { return held_play_ || (player_ && (player_->playing() || player_->building())); }

bool App::copy_hold() const { return local_audio() || phone_.active || usb_dac_on() || hub_.scanning(); }

void App::warm_list(std::vector<WarmText> l, Need n, bool hub)
{
    if (!fonts_.worker())
        return;
    std::deque<Warm>& q = n == Need::Warm ? warm_idle_ : warm_now_;
    for (WarmText& t : l)
        q.push_back({std::move(t), n, hub});
    while (n == Need::Warm && q.size() > kWarmIdleCap)
        q.pop_front();
}

void App::warm_track(uint32_t t, uint32_t ahead, Need n, bool toast)
{
    if (!player_ || t == kNone)
        return;
    TrackView v = player_->info(t);
    if (!v.valid)
        return;
    std::vector<WarmText> l;
    if (toast)
        Toast::warm(v.artist, v.title, l);
    PullDown::warm_track(v.artist, v.title, false, l);
    std::vector<std::string> next;
    for (uint32_t i = 0; ahead && i < (uint32_t)np_lay().next_count; i++) {
        uint32_t x = player_->upcoming_track(ahead + i);
        next.push_back(x == kNone ? std::string() : player_->info(x).title);
    }
    np_.warm(v.artist, v.album, v.title, next, l);
    Hub::warm_track(v.title, v.artist, l);
    VolumeHud::warm(v.artist, v.title, l);
    if (lock_on())
        LockPage::warm(v.title, v.artist, v.album, l);
    warm_list(std::move(l), n);
}

void App::warm_hub()
{
    if (!fonts_.worker())
        return;
    warm_idle_.erase(std::remove_if(warm_idle_.begin(), warm_idle_.end(), [](const Warm& w) { return w.hub; }),
                     warm_idle_.end());
    std::vector<WarmText> l, letters;
    hub_.warm_playing(l);
    warm_list(std::move(l), Need::Warm, true);
    for (int p : hub_.warm_order())
        warm_idle_.push_back({{}, Need::Warm, true, p});
    JumpGrid::warm(letters);
    warm_list(std::move(letters), Need::Warm, true);
}

void App::warm_home()
{
    Scope scope(Fit::Std, "home");
    std::vector<WarmText> l;
    for (const Item& it : items_)
        warm_add(l, role::homeSubtitle.style(), it.sub);
    warm_list(std::move(l), Need::Warm);
}

bool App::warm_due() const
{
    if (!fonts_.worker() || off_)
        return false;
    return (!preloaded_ && page_settled() && !animating()) || (preloaded_ && !faces_warmed_ && fonts_.faces_ready()) ||
           (faces_warmed_ && !on_hub_ && phase_ == Phase::Page && top() == PageId::Hub);
}

void App::warm_tick(int64_t now)
{
    if (!fonts_.worker())
        return;
    if (!preloaded_ && page_settled() && !animating()) {
        preloaded_ = true;
        fonts_.preload();
    }
    if (preloaded_ && !faces_warmed_ && fonts_.faces_ready()) {
        faces_warmed_ = true;
        if (player_ && !off_) {
            warm_cur_ = player_->track();
            warm_rev_ = player_->queue_rev();
            warm_next_ = player_->upcoming_track(1);
            warm_track(warm_cur_, 1, Need::Predicted, true);
            warm_track(warm_next_, 2, Need::Warm, true);
        }
        warm_hub();
        warm_home();
        on_hub_ = phase_ == Phase::Page && top() == PageId::Hub;
    }
    if (!faces_warmed_ || off_)
        return;
    bool hub = phase_ == Phase::Page && top() == PageId::Hub;
    if (hub && !on_hub_)
        warm_hub();
    on_hub_ = hub;
    if (phone_.active) {
        std::string k = phone_.title + '\n' + phone_.artist;
        if (k != warm_phone_) {
            warm_phone_ = k;
            std::vector<WarmText> l;
            BtPage::warm_phone(phone_, l);
            warm_list(std::move(l), Need::Predicted);
        }
    }
    if (!player_)
        return;
    uint32_t cur = player_->track();
    if (cur != warm_cur_ || player_->queue_rev() != warm_rev_) {
        if (cur != warm_cur_)
            warm_track(cur, 1, Need::Predicted, false);
        warm_cur_ = cur;
        warm_rev_ = player_->queue_rev();
        uint32_t next = player_->upcoming_track(1);
        if (next != warm_next_) {
            warm_next_ = next;
            warm_track(next, 2, Need::Warm, true);
        }
    }
    uint32_t b = player_->build_track();
    if (b != warm_build_) {
        warm_build_ = b;
        warm_track(b, 0, Need::Predicted, true);
    }
    if (over_ == Over::PullDown && !pull_.closing()) {
        std::string artist, title;
        track_text(artist, title);
        std::string k = artist + '\n' + title;
        if (k != warm_pd_) {
            warm_pd_ = k;
            std::vector<WarmText> l;
            PullDown::warm_track(artist, title, true, l);
            warm_list(std::move(l), Need::Predicted);
        }
    } else {
        warm_pd_.clear();
    }
    bool lyr = !phone_track_ && lyrics_.track == cur && !lyrics_.pending && !lyr_hidden_ && !lyrics_.lines.empty() &&
               ((phase_ == Phase::Np && np_.lyrics_shown()) || lock_shown_);
    if (lyr) {
        int line = lrc_at(lyrics_.lines, player_->position_ms());
        if (line != warm_line_ || lyrics_.track != warm_lyr_track_ || lyrics_.lines.size() != warm_lyr_n_) {
            warm_line_ = line;
            warm_lyr_track_ = lyrics_.track;
            warm_lyr_n_ = lyrics_.lines.size();
            std::vector<WarmText> l;
            NowPlaying::warm_lyrics(lyrics_, lyr_dir_, line, l);
            for (size_t k = (size_t)std::max(line, 0); lock_shown_ && k < lyrics_.lines.size() &&
                                                       k < (size_t)std::max(line, 0) + 3;
                 k++)
                LockPage::warm_lyric(lyrics_.lines[k].text, lyric_line_dir(lyrics_.lines[k].text, lyr_dir_), l);
            warm_list(std::move(l), Need::Predicted);
        }
    }
}

bool App::warm_idle_due() const
{
    return !warm_idle_.empty() && !off_ && !animating(false) && fonts_.faces_ready() && fonts_.queued() < kWarmBacklog;
}

void App::warm_pass(std::deque<Warm>& q, bool idle)
{
    if (q.empty() || !fonts_.faces_ready())
        return;
    auto clock = [this] { return warm_clock_ ? warm_clock_() : prof::mono_ns(); };
    int64_t t0 = clock(), d = 0;
    while (!q.empty() && d < kWarmPassNs && !(idle && fonts_.queued() >= kWarmBacklog)) {
        Warm w = std::move(q.front());
        q.pop_front();
        if (w.pivot >= 0) {
            std::vector<WarmText> l;
            hub_.warm_pivot(w.pivot, l);
            for (size_t i = l.size(); i-- > 0;)
                q.push_front({std::move(l[i]), w.need, true});
        } else if (w.t.run) {
            fonts_.warm(w.t.st, std::string_view(w.t.s), w.t.dir, w.need, w.t.bucket);
        } else {
            fonts_.warm(w.t.st, w.t.s.c_str(), w.need, w.t.bucket);
        }
        int64_t was = d;
        d = clock() - t0;
        warm_step_ns_ = std::max(warm_step_ns_, d - was);
    }
    warm_pass_ns_ = std::max(warm_pass_ns_, d);
}

bool App::text_ready(const std::vector<WarmText>& l)
{
    for (const WarmText& t : l)
        if (!(t.run ? fonts_.cached(t.st, std::string_view(t.s), t.dir, t.bucket) : fonts_.cached(t.st, t.s.c_str(), t.bucket)))
            return false;
    return true;
}

void App::hold_text(TextHold& h, std::vector<WarmText> text, int64_t now)
{
    h.on = true;
    h.text = std::move(text);
    if (hold_at_ < 0)
        hold_at_ = now;
    hold_posted_ = false;
}

void App::hold_np(int64_t now)
{
    std::vector<WarmText> l;
    np_.warm_shown(l);
    hold_text(np_hold_, std::move(l), now);
}

void App::post_holds()
{
    fonts_.unhold();
    hold_posted_ = true;
    for (TextHold* h : {&toast_hold_, &np_hold_, &pd_hold_, &auto_hold_})
        for (size_t i = 0; h->on && i < h->text.size(); i++) {
            const WarmText& t = h->text[i];
            bool ok = t.run ? fonts_.warm(t.st, std::string_view(t.s), t.dir, Need::Hold, t.bucket)
                            : fonts_.warm(t.st, t.s.c_str(), Need::Hold, t.bucket);
            hold_posted_ = ok && hold_posted_;
        }
    if (!hold_posted_)
        fonts_.preload();
}

void App::track_toast(int64_t now, const std::string& artist, const std::string& title)
{
    if (!holds()) {
        toast_.show(now, artist, title, true);
        return;
    }
    hold_artist_ = artist;
    hold_title_ = title;
    hold_shows_ = toast_.shows();
    std::vector<WarmText> l;
    Toast::warm(artist, title, l);
    hold_text(toast_hold_, std::move(l), now);
}

void App::hold_tick(int64_t now)
{
    if (hold_at_ < 0)
        return;
    bool cap = now >= hold_at_ + kHoldCapMs;
    if (pd_hold_.on && (cap || over_ != Over::PullDown)) {
        pd_hold_.on = false;
        hold_posted_ = false;
    }
    if (auto_hold_.on && (cap || last_input_ > auto_since_ || text_ready(auto_hold_.text))) {
        auto_hold_.on = false;
        hold_posted_ = false;
        open_auto_np(auto_page_, auto_depth_, auto_since_, now);
    }
    if (toast_hold_.on && toast_.shows() != hold_shows_) {
        toast_hold_.on = false;
        hold_posted_ = false;
    }
    if (toast_hold_.on && !auto_hold_.on && (cap || text_ready(toast_hold_.text))) {
        toast_hold_.on = false;
        hold_posted_ = false;
        if (!off_)
            toast_.show(now, hold_artist_, hold_title_, true);
    }
    if (np_hold_.on && (cap || text_ready(np_hold_.text))) {
        np_hold_.on = false;
        hold_posted_ = false;
        bool rows = np_rows_hold_ && player_ && player_->key() == np_rows_key_;
        np_rows_hold_ = false;
        if (np_frozen())
            np_owed_ = true;
        else if (rows)
            np_.rows_changed();
        else if (phase_ != Phase::Np || saver_.shown())
            np_.sync(now);
        else if (np_hold_next_)
            np_.next_changed();
        else
            np_changed(now);
        np_hold_next_ = false;
    }
    if (!toast_hold_.on && !np_hold_.on && !pd_hold_.on && !auto_hold_.on) {
        hold_at_ = -1;
        hold_posted_ = true;
        fonts_.unhold();
    } else if (!hold_posted_) {
        post_holds();
    }
}

void App::fonts_ready()
{
    art_ready();
    if (menu_owed_)
        menu_stale_ = pan_stale_ = true;
    if (snap_owed_ && lift_ && !lift_band_.empty()) {
        snapshot_lift_end(now_);
    } else if (snap_owed_ && over_ == Over::None && phase_ == Phase::NpEnter && leave_here()) {
        leave_whole(leave_.at);
    } else if (snap_owed_ && (over_ != Over::None || phase_ == Phase::NpEnter || phase_ == Phase::NpExit)) {
        snapshot_page(now_, snap_hide_, snap_covered_, snap_chrome_);
        fonts_.begin_frame(kGlyphCap);
    }
    if (move_.live() && mv_.leave_owed && !mv_.swapped)
        move_leave();
    if (move_.live() && mv_.arrive_owed && mv_.arrive_ok) {
        mv_.arrive_ok = false;
        mv_.slice = 0;
    }
    if (over_ != Over::None)
        over_dirty_ = true;
    vol_owed_ = vol_owed_ || over_ != Over::Volume;
    full_redraw();
}

void App::set_background(bool on, int64_t now)
{
    if (on == background_)
        return;
    background_ = on;
    if (board::kHosted)
        bt_scope_edge(now);
    if (on) {
        touch_cut(now);
        return;
    }
    menu_stale_ = peek_stale_ = true;
    over_dirty_ = over_dirty_ || over_ != Over::None;
    saver_.invalidate();
    lock_.invalidate();
    full_redraw();
}

void App::host_drop(int64_t now)
{
    if (over_ == Over::Dialog)
        dialog_cancel(now);
    keep_pick_ = 0;
    if (over_ == Over::Jump)
        jump_.stop_scroll();
    if (over_ == Over::Volume)
        vol_.dismiss();
    if (over_ == Over::PullDown)
        pull_.dismiss();
    kbd_.close();
    adjust_close(true, now);
    close_value_sheet(true, true, now);
    close_row_sheet(true, now);
    row_return_ = {};
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
}

void App::keep_prompt(const std::string& target, bool playing, int64_t now)
{
    host_drop(now);
    keep_title_ = target;
    open_dialog(DialogKind::Keep, keep_title_.c_str(), {"close player", "keep in background"}, playing ? 1 : 0, now);
    menu_.set_title_clip(true);
}

void App::keep_cancel(int64_t now)
{
    if (keep_up())
        dialog_dismiss(now);
}

void App::set_mini(bool on, int64_t now)
{
    if (on == mini_)
        return;
    mini_ = on;
    mini_hide_ = mini_close_ = mini_down_ = false;
    mini_press_.reset();
    mini_glow_.clear();
    if (over_ == Over::Volume || on)
        host_drop(now);
    full_redraw();
    if (on && toast_.placed() && !toast_.bottom())
        toast_.hide();
    if (on)
        open_volume(now);
}

bool App::mini_fade(int64_t now)
{
    if (!mini_ || over_ != Over::Volume || !vol_.visible(now))
        return false;
    vol_close(now);
    return true;
}

bool App::mini_close_hit(const Event& in) const
{
    Scope scope(Fit::Kept, "vol");
    Event e = scoped(in);
    fx cx = canvas_w() - tok::vol_exitX, h = tok::adjustExit / 2;
    return e.x >= cx - h && e.x <= cx + h && e.y >= tok::vol_exitY - h && e.y <= tok::vol_exitY + h;
}

void App::mini_caption(const Surface& dst, int64_t now)
{
    Scope scope(Fit::Kept, "vol");
    TextStyle es = role::volExit.style();
    int l = 0, r = 0;
    fonts_.ink64(es, "close", l, r);
    int x64 = ((to_px(canvas_w() - tok::vol_exitX) + 512) >> 10) - (l + r) / 2;
    int base = px(tok::vol_exitY) + fx_round(fx_mul(fx_int(es.px), tok::capHeight / 2));
    fx e = vol_.look(now).exit, lit = fx_mul(e, mini_press_.look(now));
    int a = (int)(((int64_t)fx_mul(e, tok::overlayLit) * 256) >> kFxBits);
    Canvas c(dst);
    if (PressGlow* g = mini_glow_.follow(0, lit, lit > 0))
        g->draw(c, fonts_, {{es, "close", x64, base}}, kScreen, {}, 0);
    fonts_.draw(c, es, "close", x64, base, kWhite, a);
}

void App::full_redraw()
{
    full_gen_++;
    full_ = page_full_ = front_dirty_ = true;
    hub_.invalidate();
    search_hub_.invalidate();
    np_.invalidate();
    artist_.invalidate();
    album_.invalidate();
    albcol_.invalidate();
    queue_.invalidate();
    settings_.invalidate();
    playlists_.invalidate();
    list_page_.invalidate();
    history_.invalidate();
    eq_.invalidate();
    bt_page_.invalidate();
    usb_dac_page_.invalidate();
}

void App::ask_art()
{
    if (np_.variant() || !tiles_.first(player_->track(), std_px(kNpArt))) {
        drop_art_ask();
        return;
    }
    art_ask_ns_ = prof::mono_ns();
    art_ask_track_ = player_->track();
    player_->hold_fill(kArtHoldMs);
}

void App::drop_art_ask()
{
    if (!art_ask_ns_)
        return;
    if (player_)
        player_->hold_fill(0);
    art_ask_ns_ = 0;
}

void App::first_art()
{
    if (!art_ask_ns_)
        return;
    if (player_)
        player_->hold_fill(0);
    log_info("funeos: art first in %.1f ms%s\n", (double)(prof::mono_ns() - art_ask_ns_) / 1e6,
             np_.shown_track() == art_ask_track_ ? ", after the in leg start" : "");
    art_ask_ns_ = 0;
}

void App::poll_player(int64_t now)
{
    if (!player_)
        return;
    if (play_then_ && dac_held())
        player_->veto(play_gen_);
    bool changed = player_->tick(now);
    bool playing = player_->playing();
    if (playing && !was_playing_)
        bt_want(false);
    was_playing_ = playing;
    uint32_t key = player_->track();
    bool keyed = key != start_key_, started = player_->starts() != starts_seen_, fire = keyed;
    start_key_ = key;
    starts_seen_ = player_->starts();
    if (keyed)
        start_cut_ = !started;
    else if (started)
        fire = !std::exchange(start_cut_, false);
    if (fire && !phone_track_)
        saver_start(now);
    if (player_->remote_rev() != np_rows_) {
        np_rows_ = player_->remote_rev();
        if (!changed && phase_ == Phase::Np && holds()) {
            if (!np_hold_.on || np_hold_next_) {
                np_rows_hold_ = true;
                np_rows_key_ = player_->key();
                np_hold_next_ = false;
            }
            hold_np(now);
        } else if (!changed && np_frozen()) {
            np_owed_ = true;
        } else if (!changed) {
            np_.rows_changed();
        }
    }
    if (!changed) {
        if ((np_hold_.on && (phase_ != Phase::Np || !(np_hold_next_ || np_rows_hold_))) || !np_.next_moved())
            return;
        if (phase_ == Phase::Np && holds()) {
            np_hold_next_ = true;
            hold_np(now);
        } else if (np_frozen()) {
            np_owed_ = true;
        } else {
            np_.next_changed();
        }
        return;
    }
    np_rows_hold_ = false;
    hub_.playing_changed();
    search_hub_.playing_changed();
    artist_.playing_changed();
    album_.playing_changed();
    albcol_.playing_changed();
    list_page_.playing_changed();
    history_.playing_changed();
    if (np_frozen()) {
        np_owed_ = true;
        return;
    }
    bool np = phase_ == Phase::Np;
    if ((np || saver_.shown()) && !off_)
        ask_art();
    if (np && holds()) {
        np_hold_next_ = false;
        hold_np(now);
    } else if (np && !saver_.shown()) {
        np_changed(now);
    } else {
        np_.sync(now);
    }
    if (np || off_ || (phase_ != Phase::Home && phase_ != Phase::Page) || player_->restore_only())
        return;
    TrackView v = player_->info(player_->track());
    if (!v.valid)
        return;
    track_toast(now, v.artist, v.title);
}

void App::wifi_model(const WifiModel& m, int64_t now)
{
    now = step_time(now);
    int was = wifi_page_.model().saved_count;
    wifi_page_.set_model(m, now);
    int g = m.connected ? wifi_level(m.signal) : -1;
    if (g != wifi_glyph_) {
        wifi_glyph_ = g;
        turn_gen_++;
        np_.invalidate();
        album_.invalidate();
    }
    if (m.saved_count != was)
        settings_.set_info(settings_info(), now);
    if (m.txt_seq != wifi_txt_) {
        wifi_txt_ = m.txt_seq;
        std::string n = std::to_string(m.txt_n);
        if (m.txt == WifiImport::Saved)
            toast_.show(now, "wi-fi", n + (m.txt_n == 1 ? " network saved" : " networks saved"));
        else if (m.txt == WifiImport::Bad)
            toast_.show(now, "wifi.txt", "line " + n + " not read");
        else
            toast_.show(now, "wifi.txt", "networks not saved");
    }
}

void App::tick(int64_t now)
{
    if (!step_on_ && step_last_ < 0) {
        step_skew_ = 0;
        tick_at(now);
        return;
    }
    int64_t t = step_time(now);
    step_skew_ = t - now;
    tick_at(t);
    step_begin(t);
}

void App::tick_at(int64_t now)
{
    System sys(*this);
    now_ = now;
#ifdef FD_BOARD_A105
    if (!pan_moving_ && !pan_drag_) {
        bool up = gpu_p_ && gpu_p_->gpu_up();
        if (!animating()) {
            gpu_run_.seq = 0;
            gpu_ahead_used_ = 0;
        } else if (!gpu_framed_) {
            gpu_ahead_used_ = 0;
        }
        bool lag = up && gpu_lag(), run = gpu_run_.path == GpuPath::Gpu && gpu_run_.seq != 0;
        if (log_info_on())
            np_rest_note(lag, run, now);
        if (lag && run) {
            gpu_ahead_at_ = std::max(gpu_ahead_at_, now + kGpuAheadMs);
        } else if (lag && now >= gpu_ahead_at_) {
            uint64_t sent = gpu_p_->gpu_stats().upload;
            gpu_ahead(*gpu_p_);
            gpu_ahead_used_ += (int64_t)(gpu_p_->gpu_stats().upload - sent);
            gpu_ahead_at_ = now + kGpuAheadMs;
            lag = gpu_lag();
        }
        gpu_ahead_due_ = lag;
        gpu_live_ = up && !gpu_pan_lag();
    }
#endif
    if (knob_at_ >= 0 && now - knob_at_ >= ms(tok::motion_idle))
        knob_focus(now, false);
    words_rest(now);
    if (finger_)
        edge_arm(now);
    prep_tick();
    if constexpr (board::kTilePrewarm)
        if (!prewarmed_ && hub_.library() && page_settled() && !animating(false) && now - last_input_ >= kQuietMs) {
            prewarmed_ = true;
            if (stack_.empty() || top() != PageId::Hub || hub_.pivot() != kAlbumPivot)
                hub_.prewarm(now);
        }
    power_sync(now);
    adjust_tick(now);
    vol_prep(now);
    albcol_fire(now);
    if (!po_ && !po_queue_.empty() && !toast_.visible(now)) {
        SysEvent e = po_queue_.front();
        po_queue_.erase(po_queue_.begin());
        sys_event(e, now);
    }
    stream_tick(now);
    apps_tick(now);
    svc_tick(now);
    if (pending_ && library_due(now)) {
        if (run_waits())
            close_card_overlays(now);
        apply_library(now);
    }
    if (!pending_ && pending_search_ && library_due(now))
        apply_search(now);
    apply_lists(now);
    card_run_tick();
    uint32_t g0 = layer0_gen_;
    leave_tick(now);
    leave_cols_tick(layer0_gen_ == g0);
    bool quiet = now - last_input_ >= kPrebuildMs;
    if (prebuild_due(now) && now >= prebuild_at())
        prebuild(now);
    else if (icon_due() && quiet && icon_at_ < icon_press_at_)
        icon_step();
    else if (warm_idle_due() && quiet) {
        fonts_.set_idle_ahead(true);
        warm_pass(warm_idle_, true);
    } else if (icon_due() && quiet)
        icon_step();
    fonts_.set_copy_hold(copy_hold());
    fonts_ui(now);
#ifndef FD_ALSA
    if (idle_hook_)
        idle_hook_();
#endif
    if constexpr (board::kArtPreload)
        tiles_.set_preload(preload_idle(now), hub_.top_album(), off_ ? 0 : kPreloadGapMs);
    if (jack_at_ >= 0 && now - jack_at_ >= kJackSettleMs)
        settle_jack();
    if (pick_gone_ && !bt_sending_ && !bt_holding_)
        pick_path_.clear();
    if (pick_path_.empty())
        pick_up_ = pick_gone_ = false;
    post_output();
    bt_page_.set_jack_first(!audio_off() && jack_detect_ && output_effective(), now);
    if (eq_waiting_ && eq_wait_at_ < 0) {
        eq_wait_at_ = now;
    } else if (eq_waiting_ && now - eq_wait_at_ >= kEqWaitMs && player_) {
        eq_waiting_ = false;
        eq_wait_over_ = true;
        if (!bt_sending_ && !player_->hosted_volume())
            player_->lower_volume_now(snap_volume(fa::kSafeVolume, 0), now);
        player_->wait_dac_eq(false);
        printf("funeos: headphones eq not listed after %lld ms, playing at volume %d\n", (long long)kEqWaitMs,
               player_->volume());
    }
    if (wifi_send_ && storage_ != wifi_blocked_) {
        wifi_blocked_ = storage_;
        WifiCommand b;
        b.type = WifiCommand::Block;
        b.n = storage_ ? 1 : 0;
        wifi_send_->post(b);
    }
    bool held = wifi_send_ && in_stack(PageId::Wifi) && !storage_;
    if (held != wifi_held_) {
        wifi_held_ = held;
        WifiCommand c;
        c.type = WifiCommand::Hold;
        c.n = held ? 1 : 0;
        wifi_send_->post(c);
    }
    page_hold_tick(now);
    if (!(sys_ && sys_->card_changing()) && ((format_open() && format_stale()) || (check_open() && check_stale()) ||
                                              (rebuild_open() && rebuild_stale())))
        close_overlay(now);
    if (over_ == Over::Sheet && (sheet_.art || sheet_.artists) && !prefs().artist_photo)
        close_overlay(now);
    now_ = now;
    if (nudge_ != Nudge::Idle) {
        nudge(now);
        if (nudge_ == Nudge::Idle)
            take_bt(bt_, now);
    }
    if (np_play_ && (play_then_ || held_play_) && over_ == Over::None)
        leave_take(true);
    poll_player(now);
    if (play_then_ && player_->outcome(play_gen_) != Commit::Wanted) {
        std::function<void(bool, int64_t)> f = std::move(play_then_);
        play_then_ = nullptr;
        play_done(player_->outcome(play_gen_), f, now);
    }
    cap_jack(now);
    eq_cap();
    eq_peaks();
    if (over_ == Over::Adjust && adj_ == Adj::Eq && !adj_hud_.closing() &&
        (eqs_.rev() != adj_rev_ || eqs_.levels_rev() != adj_levels_rev_))
        adjust_refresh(now);
    if (player_ && player_->position_ms() != pos_seen_) {
        pos_seen_ = player_->position_ms();
        pos_seen_at_ = now;
    }
    want_lyrics();
    backdrop_tick(now);
    ahead_tick(now);
    boot_poll(now);
    lyrics_follow(now);
    record_play();
    track_play();
    if (playlog_)
        playlog_->tick(now);
    card_log_tick(now);
    int st = play_state();
    if (st != play_state_) {
        play_state_ = st;
        np_.invalidate();
        album_.invalidate();
    }
    if (over_ == Over::Volume && player_ && vol_.playing() != (phone_track_ ? phone_view_.playing() : player_->playing()))
        over_dirty_ = true;
    seek_tick(now);
    if (over_ == Over::Keyboard && !off_ && kbd_.tick(now))
        over_dirty_ = true;
    search_tick(now);
    if ((phase_ == Phase::Np || phase_ == Phase::NpEnter || phase_ == Phase::NpExit) &&
        (over_ == Over::None || over_ == Over::Volume) && !storage_)
        nav_rep_ = nav_rep_bit_ = 0;
    if (nav_rep_ && !off_ && now >= nav_rep_at_) {
        nav_rep_at_ = std::max(nav_rep_at_ + ms(tok::input_volumeRepeatMs), now + 1);
        event({nav_rep_ > 0 ? Ev::KnobCw : Ev::KnobCcw, now, 0, 0, Src::Board, false, -1, false, nav_rep_press_}, now);
    }
    if (prefs_)
        prefs_->tick(now);
    eqs_.tick(now);
    delete_tick(now);
    debug_tick(now);
    if (rescan_at_ >= 0 && now >= rescan_at_) {
        rescan_at_ = -1;
        ask_rescan();
    }
    rescan_tick(now);
    rebuild_tick(now);
    if (lyr_save_at_ >= 0 && now >= lyr_save_at_) {
        lyr_save_at_ = -1;
        if (marks_)
            marks_->flush();
    }
    if (over_ == Over::PullDown) {
        PullDown::Info i = pulldown_info(now);
        const PullDown::Info& o = pull_.info();
        if (holds() && (i.artist != o.artist || i.title != o.title)) {
            std::vector<WarmText> l;
            PullDown::warm_track(i.artist, i.title, false, l);
            if ((hold_at_ >= 0 && now >= hold_at_ + kHoldCapMs) || text_ready(l)) {
                if (pd_hold_.on) {
                    pd_hold_.on = false;
                    hold_posted_ = false;
                }
            } else {
                std::string k = i.artist + '\n' + i.title;
                if (!pd_hold_.on || k != pd_held_) {
                    pd_held_ = k;
                    hold_text(pd_hold_, std::move(l), now);
                }
                i.artist = o.artist;
                i.title = o.title;
            }
        } else if (pd_hold_.on) {
            pd_hold_.on = false;
            hold_posted_ = false;
        }
        if (!(i == pull_.info()))
            pull_.set(i);
    }
    if (pd_value_ != SettingsPage::Key::None && phase_ == Phase::Page && top() == PageId::Settings && page_settled() &&
        over_ == Over::None) {
        SettingsPage::Key k = pd_value_;
        pd_value_ = SettingsPage::Key::None;
        own_open_ = true;
        if (settings_.focus_on(k, now))
            open_value_sheet(now);
        own_open_ = false;
    }
    if (!stack_.empty() && top() == PageId::Bt) {
        bt_page_.set_codec(codec_value());
        bt_page_.set_audio(prefs().bt_audio);
        if (over_ == Over::Sheet && sheet_.value)
            settings_.set_info(settings_info(), now);
    }
    if (in_stack(PageId::UsbDac)) {
        usb_dac_rows();
        usb_dac_page_.set_state(usb_dac_, usb_dac_rise_, now);
        if (over_ == Over::Sheet && sheet_.value)
            settings_.set_info(settings_info(), now);
    }
    if (pd_value_ != SettingsPage::Key::None && phase_ == Phase::Page && top() == PageId::UsbDac && page_settled() &&
        over_ == Over::None && usb_dac_page_.idle(now)) {
        SettingsPage::Key k = pd_value_;
        pd_value_ = SettingsPage::Key::None;
        own_open_ = true;
        if (usb_dac_page_.focus_on(UsbDacPage::Act::Gain))
            open_usb_dac_sheet(k, now);
        own_open_ = false;
    }
    std::vector<std::pair<std::string, std::string>> notes = eqs_.take_notes();
    for (const auto& n : notes)
        toast_.show(now, n.first, n.second);
    if (!notes.empty())
        eq_changed(now);
    if (eqs_.settle())
        apply_eq();
    uint32_t mounts = sys_ ? sys_->mounts() : 0;
    bool settled = !(sys_ && sys_->card_changing());
    if ((card_mounted() != eq_card_ || mounts != mounts_seen_) && settled) {
        eq_card_ = card_mounted();
        eqs_.relist(eq_card_);
    }
    if (mounts != mounts_seen_ && settled) {
        mounts_seen_ = mounts;
        back_wait_ = true;
        back_gen_ = card_gen_ ? card_gen_() : 0;
    }
    if (back_wait_ && !pending_ && lib_gen_ >= back_gen_ && settled) {
        back_wait_ = false;
        card_back();
    }
    std::string status = card_status();
    if (status != status_) {
        status_ = status;
        turn_gen_++;
        hub_.set_status(status);
        playlists_.set_status(status);
        history_.set_status(status);
        queue_.set_status(status);
        qp_.set_status(status);
        qp_dirty();
        gone_pop_ = !status.empty();
    }
    bool mounted = !sys_ || sys_->mounted();
    bool wait = sys_ && (sys_->mounted() || sys_->card_changing()) && !lib_ready_;
    if (wait != idx_wait_) {
        idx_wait_ = wait;
        qp_.set_waiting(wait);
        qp_dirty();
        lists_sub();
    }
    if (hub_.ready() != (mounted && lib_ready_) || queue_.ready() != mounted)
        turn_gen_++;
    hub_.set_ready(mounted && lib_ready_);
    history_.set_ready(mounted && lib_ready_);
    queue_.set_ready(mounted);
    list_page_.set_ready(mounted && lib_ready_);
    if (gone_pop_)
        card_gone(now);
    if (pair_due_)
        pair_leave(now);
    if (eqs_.poll()) {
        eqs_.settle();
        eq_changed(now);
    }
    EqBackupRead backup;
    if (eqs_.take_backup(backup))
        apply_backup(backup, now);
    if (backup_seq_ && persist_)
        for (const PersistMade& m : persist_->take_made({backup_seq_})) {
            backup_seq_ = 0;
            if (m.err) {
                std::pair<std::string, std::string> n = eq_card_note(m.err);
                toast_.show(now, n.first, n.second);
            } else {
                toast_.show(now, "settings exported", m.name);
                eqs_.relist(card_mounted());
            }
        }
    bool hold_now = screen_hold(now);
    if (screen_held_ && !hold_now) {
        last_input_ = now;
        input_by_ = "hold end";
    }
    screen_held_ = hold_now;
    bool powered = sys_ ? sys_->powered() : host_powered_;
    if (powered && !powered_was_)
        usb_settle_at_ = now + kUsbHostMs;
    if (saver_.shown() && prefs().saver_mode == SaverMode::Charge && !powered) {
        if (powered_was_)
            unplug_at_ = now;
        hide_saver(now, Hide::Fade);
    }
    powered_was_ = powered;
    ground_tick(now);
    if (saver_armed() && now - saver_from() >= saver_after_ms_ - kT16PrepMs && now - saver_from() < saver_after_ms_ &&
        t16_prep_at_ < 0 && t16_staged(now)) {
        t16_layer(now);
        t16_prep_at_ = now;
        t16_prep_key_ = t16_key();
    } else if (t16_prep_at_ >= 0 && !saver_.shown() &&
               (!saver_armed() || now - saver_from() < saver_after_ms_ - kT16PrepMs)) {
        t16_prep_at_ = -1;
        t16_bd_ = false;
        np_mask(false);
    }
    if (log_info_on()) {
        const char* why = phase_ == Phase::Np ? saver_block() : nullptr;
        if (why != saver_block_seen_ && why)
            log_info("funeos: saver held by %s\n", why);
        saver_block_seen_ = why;
        int64_t from = saver_from();
        if (phase_ == Phase::Np && from >= saver_from_seen_ + 1000) {
            log_info("funeos: saver idle from %lld by %s kind %d src %d\n", (long long)from,
                     np_return_at_ > last_input_ ? "np return" : input_by_, input_kind_, input_src_);
            saver_from_seen_ = from;
        }
    }
    if constexpr (board::kGlyphsAhead) {
        int64_t due = saver_from() + saver_after_ms_;
        if (saver_warm_ >= 0 && !saver_.visible(now) && (!saver_armed() || saver_warm_ != due)) {
            saver_.drop_warm(now);
            saver_warm_ = -1;
        }
        if (saver_armed() && saver_warm_ != due && now >= due - Saver::kLeadMs && now < due) {
            saver_warm_ = due;
            saver_text();
            saver_.set_seed((uint32_t)due);
            int64_t a = prof::mono_ns();
            size_t n = saver_.warm(due);
            log_info("funeos: saver warm %.2f ms, %zu keys\n", (prof::mono_ns() - a) / 1e6, n);
        }
    }
    if (saver_armed() && now - saver_from() >= saver_after_ms_)
        show_saver(now, (uint32_t)(board::kGlyphsAhead ? saver_from() + saver_after_ms_ : now));
    if (np_return_armed() && now - last_input_ >= np_return_ms_) {
        go_np(now);
        if (phase_ == Phase::NpEnter)
            np_return_at_ = now;
    }
    if ((int)prefs().saver_mode != saver_mode_seen_) {
        saver_mode_seen_ = (int)prefs().saver_mode;
        if (prefs().saver_mode == SaverMode::Off && saver_.shown())
            hide_saver(now, Hide::Fade);
    }
    if (saver_.shown())
        saver_text();
    if (saver_.visible(now)) {
        if (board::kSaverGroundCut ? !exit_live() : !saver_dropped_ || np_.backdrop_ref())
            saver_ground_feed();
        np_mask(np_mask_due(now));
        saver_np(now);
        if (saver_.stage(now) == Saver::Stage::Hold && now >= saver_.out_at() - kOutPrepMs)
            np_out_prep(now);
        if constexpr (board::kSaverGroundCut) {
            bool want = saver_.lay_wanted(now) && now >= lay_room_at_;
            bool room =
                want && cover_room(now, "ground", bd_want_, ground_need_kb(kPortraitW, kPortraitH, true), nullptr);
            if (want && !room) {
                lay_room_ms_ = std::min(lay_room_ms_ * 2, kAheadBackoffMs);
                lay_room_at_ = now + lay_room_ms_;
            } else if (room) {
                lay_room_ms_ = kAheadReadMs;
            }
            saver_.set_lay_room(room);
        }
        saver_.step(now);
        saver_.ask(now);
        if constexpr (board::kSaverGroundCut) {
            copy_tick(now);
            if (saver_ground_latched()) {
                ground_laid_ = ground_photo();
                bool latch = prefs().saver_blur && saver_.laid_frame() && ground_current() &&
                             lay_key_ != shown_photo() && (copy_dst_ || !qp_loan_ || qp_loan_.use_count() == 1);
                if (latch && !copy_dst_ && copy_band_ < 0 && (!bd_src_ || !bd_src_->lay_busy(qp_loan_.get()))) {
                    copy_bd_ = np_.backdrop_ref();
                    copy_key_ = shown_photo();
                    copy_dst_ = loan_new();
                    copy_band_ = 0;
                }
                if (saver_.shown() && !saver_.moving(now) && !copy_dst_)
                    saver_drop();
            }
        }
        if (saver_ask_at_ >= 0 && now >= saver_ask_at_)
            saver_restore();
    } else {
        saver_.release_lanes(now);
        if (board::kSaverGroundCut && (copy_dst_ || copy_own_))
            copy_cancel();
        if (wake_.t0 < 0) {
            saver_.release_ground();
            saver_restore();
        }
    }
    if (lock_shown_) {
        lock_text();
        lock_.set_ground(np_.backdrop_ref());
        lock_check();
    }
    if (status_shown())
        status_refresh(now);
    int64_t off_ms = (int64_t)off_after_s() * 1000;
    if (!off_ && !po_ && off_ms > 0 && now - screen_off_from() >= off_ms && !screen_hold(now))
        screen_off(now);
    if (phase_ == Phase::Page && top() == PageId::Settings)
        settings_.set_info(settings_info(), now);
    power_tick(now);
    value_tick(now);
    if (update_pending_ && over_ == Over::Sheet && sheet_.row && sheet_.row_key == SettingsPage::Key::About)
        close_row_sheet(true, now);
    row_tick(now);
    input_depth_++;
    if (lp_armed_ && now - lp_at_ >= ms(tok::input_keyHoldMs))
        long_press(lp_at_ + ms(tok::input_keyHoldMs));
    if (hdr_hold_at_ >= 0 && now - hdr_hold_at_ >= ms(tok::input_modeExitHoldMs)) {
        hdr_hold_at_ = -1;
        if (exit_ready() && over_ == Over::None) {
            if (press_chrome_)
                press_chrome_->lift();
            pop_page(now);
        }
    }
    press_tick(now);
    if (guard_down_at_ >= 0 && now - guard_down_at_ >= ms(tok::input_modeExitHoldMs)) {
        guard_down_at_ = -1;
        if (exit_ready() && over_ == Over::Guard && !over_closing_)
            leave_held(now);
    }
    input_depth_--;
    if (held_play_ && guard_.due(phone_.active, now)) {
        std::function<void(int64_t)> f = std::move(held_play_);
        held_play_ = nullptr;
        if (!dac_held()) {
            f(now);
        } else if (player_ && held_gen_) {
            player_->veto(held_gen_);
            poll_player(now);
        } else if (player_) {
            player_->play_entry(kNone);
            poll_player(now);
        }
    }
    if (!play_then_ && !held_play_)
        np_play_ = false;
    bt_stall(now);
    if (bt_.window != BtWindow::None)
        refresh_bt_sub(now);
    bt_scope_edge(now);
    usb_dac_edge(now);
    if (phone_track() != phone_track_)
        take_bt(bt_, now);
    fonts_.set_copy_hold(copy_hold());
    warm_tick(now);
    hold_tick(now);
    svc_fav_tick();
    warm_pass(warm_now_, false);
    fonts_ui(now);
}

void App::status_refresh(int64_t now)
{
    int64_t minute = (wall_ ? wall_() : (int64_t)time(nullptr)) / 60;
    if (minute != status_minute_ || prefs().clock != status_mode_) {
        status_minute_ = minute;
        status_mode_ = prefs().clock;
        status_clock_ = clock_text();
        turn_gen_++;
    }
    int vol = prefs().status_volume && player_ && over_ != Over::Volume ? player_->percent() : -1;
    if (prefs().battery_percent != status_percent_ || vol != status_volume_)
        turn_gen_++;
    status_percent_ = prefs().battery_percent;
    status_volume_ = vol;
    if (battery_src_ && (battery_at_ < 0 || now - battery_at_ >= kBatteryMs))
        set_battery(battery_src_(), now);
}

int64_t App::wake_at() const
{
    int64_t w = wake_step();
    return w < 0 ? w : w - step_skew_;
}

int64_t App::wake_step() const
{
    int64_t w = -1;
    auto take = [&](int64_t t) {
        if (t > now_ && (w < 0 || t < w))
            w = t;
    };
    if (player_ && player_->playing() && (!off_ || !player_->event_wakes()))
        take(now_ + ms(tok::motion_progress));
    if (player_)
        take(player_->due());
    if (prebuild_due(now_))
        take(prebuild_at());
    if (icon_due() || warm_idle_due() || ahead_wait_)
        take(std::max(now_ + 16, last_input_ + kPrebuildMs));
    if (ahead_due_ >= 0)
        take(ahead_due_);
    if (hold_at_ >= 0)
        take(hold_at_ + kHoldCapMs);
    if (page_tail_ >= 0)
        take(page_tail_);
    if (knob_at_ >= 0)
        take(knob_at_ + ms(tok::motion_idle));
    if (page_give_at_ >= 0)
        take(page_give_at_);
    if ((!warm_now_.empty() && fonts_.faces_ready()) || warm_due() ||
        (hold_at_ >= 0 && !hold_posted_ && fonts_.faces_ready()))
        take(now_ + 1);
    if (leave_rest()) {
        if (!leave_kept() || !leave_.whole || !leave_.owed.empty())
            take(now_ + 16);
        else if (!leave_.glyph_r.empty() && leave_.retries < kLeaveRetries)
            take(std::max(now_ + 16, leave_.retry_at));
    }
    if constexpr (board::kArtPreload)
        if (tiles_.preload_left() && preload_quiet(now_))
            take(last_input_ + kPreloadIdleMs);
#ifdef FD_BOARD_A105
    take(gpu_ahead_wake());
#endif
    take(tracker_.due(now_));
    if (first_draw_ >= 0 && held_at(now_))
        take(first_draw_ + kBootAnswerMs);
    if (playlog_)
        take(playlog_->due(now_));
    if (cardlog_)
        take(cardlog_->due(now_));
    if (seek_dir_)
        take(seek_next_);
    if (nav_rep_ && !off_)
        take(nav_rep_at_);
    if (!off_ && !po_ && off_after_s() > 0 && !screen_hold(now_))
        take(screen_off_from() + (int64_t)off_after_s() * 1000);
    if (!off_ && !po_)
        take(code_end(now_));
    if (saver_armed()) {
        if (t16_prep_at_ < 0 && t16_staged(now_))
            take(saver_from() + saver_after_ms_ - kT16PrepMs);
        if (board::kGlyphsAhead && saver_warm_ != saver_from() + saver_after_ms_)
            take(saver_from() + saver_after_ms_ - Saver::kLeadMs);
        take(saver_from() + saver_after_ms_);
    }
    if (np_return_armed())
        take(last_input_ + np_return_ms_);
    if (saver_blur_ground() && prefs().saver_mode != SaverMode::Off && !ground_asked_ &&
        ground_fail_ != ground_photo() && (ground_id_ != ground_photo() || ground_ref_.expired()))
        take(saver_from() + saver_after_ms_ - kSaverGroundLeadMs);
    if (usb_settle_at_ > now_ && prefs().saver_mode == SaverMode::Charge)
        take(usb_settle_at_);
    if (saver_.shown() && !off_) {
        if (over_ == Over::None && !saver_.stale(now_))
            take(saver_.wake_at(now_));
        else if (over_ != Over::None)
            take(saver_.event_at(now_));
        if (saver_.np_shown(now_))
            take(np_.wake_at(pos_seen_, pos_seen_at_, now_));
        if (saver_.stage(now_) == Saver::Stage::Hold) {
            int64_t prep = saver_.out_at() - kOutPrepMs;
            take(prep);
            if (now_ >= prep && (np_out_at_ != saver_.out_at() || !np_whole()))
                take(now_ + 16);
        }
        if (saver_.start_at() >= 0 && saver_.light_at() < 0)
            take(saver_.ask_from() + kHoldCapMs);
        if (saver_ask_at_ >= 0)
            take(saver_ask_at_);
    }
    if (lock_shown_ && !off_) {
        take(now_ + 1000);
        take(saver_line_due());
    }
    if (prefs_)
        take(prefs_->due());
    if (jack_at_ >= 0)
        take(jack_at_ + kJackSettleMs);
    if (held_play_)
        take(guard_.deadline());
    if (bt_.window != BtWindow::None)
        take(bt_page_.wake_at(now_));
    if (in_stack(PageId::UsbDac))
        take(usb_dac_page_.wake_at(now_));
    if (phone_.active)
        take(phone_active_at_ + kBtArtGateMs);
    if (stall_play_ >= 0)
        take(stall_play_);
    if (nudge_ != Nudge::Idle)
        take(nudge_at_ + (nudge_ == Nudge::Settle ? 2001 : 3001));
    if (stall_echo_ && stall_echo_end_ >= 0)
        take(stall_echo_end_);
    if (pause_at_ >= 0)
        take(pause_at_ + kBtStallMs);
    if (stall_at_ >= 0 && stall_armed_)
        take(std::max(stall_at_ + kBtStallMs, stall_last_ >= 0 ? stall_last_ + kBtStallGapMs : 0));
    take(eqs_.due());
    take(rescan_at_);
    take(lyr_save_at_);
    if (!deletes_.empty())
        take(now_ + 50);
    if (eqs_.listing() || eqs_.renaming() || eqs_.exporting() || backup_seq_)
        take(now_ + 50);
    if (player_ && player_->eq_busy())
        take(now_ + 16);
    take(sleep_at_);
    if (eq_waiting_)
        take(eq_wait_at_ < 0 ? now_ : eq_wait_at_ + kEqWaitMs);
    take(sleep_off_at_);
    if (over_ == Over::PullDown && !off_) {
        take(pull_.press_due(now_));
        take(pull_.next_change(now_));
        if (sleep_at_ > now_)
            take(now_ + (sleep_at_ - now_) % 1000);
    }
    if (idle_after_min() > 0) {
        int64_t end = idle_start() + (int64_t)idle_after_min() * 60000;
        take(end - kIdleWarnMs);
        take(end);
    }
    if (off_ && board::kSleep && sleep_facts_.flag && prefs().when_idle == WhenIdle::Sleep)
        take(std::max(off_at_, sleep_from_) + kSleepAfterMs);
    if (off_)
        return w;
    if (mount_shown() && over_ == Over::None && mount_band_.fill >= 0) {
        int64_t step = std::max(1, ms(tok::motion_progress)), at = mount_band_.next;
        take(at > now_ ? at : now_ + step - (now_ - at) % step);
    }
    take(home_press_.due(now_));
    take(home_items_.due(now_));
    int64_t pair_at = pair_due_ ? pair_leave_at(now_) : -1;
    if (pair_at >= 0)
        take(std::max(pair_at, now_ + 1));
    if ((phase_ == Phase::Page || phase_ == Phase::Np) && over_ == Over::None && !off_)
        if (const ThumbFade* f = page_fade(top()))
            take(f->wake_at(now_));
    if (over_ == Over::Sheet && !off_)
        take(menu_.thumb_fade().wake_at(now_));
    if (over_ == Over::Jump && !off_)
        take(jump_.thumb_fade().wake_at(now_));
    take(qp_.press_due(now_));
    take(jump_.press_due(now_));
    take(np_.press_due(now_));
    take(hub_.press_due(now_));
    take(search_hub_.press_due(now_));
    take(search_due_);
    if (search_kbd_ && phase_ == Phase::Page && top() == PageId::Search && over_ == Over::None && !storage_)
        take(now_ + 1);
    take(artist_.press_due(now_));
    take(album_.press_due(now_));
    take(albcol_.press_due(now_));
    take(queue_.press_due(now_));
    take(playlists_.press_due(now_));
    take(list_page_.press_due(now_));
    take(history_.press_due(now_));
    take(bt_page_.press_due(now_));
    take(settings_.press_due(now_));
    take(eq_.eq_pane().press_due(now_));
    take(usb_dac_page_.press_due(now_));
    take(pair_page_.press_due(now_));
    take(wifi_page_.press_due(now_));
    take(svc_page_.press_due(now_));
    take(svc_artist_.press_due(now_));
    take(svc_album_.press_due(now_));
    if (phase_ == Phase::Page && top() == PageId::SvcLogin)
        take(svc_login_.wake_at(now_));
    if (lp_armed_)
        take(lp_at_ + ms(tok::input_keyHoldMs));
    if (hdr_hold_at_ >= 0)
        take(hdr_hold_at_ + ms(tok::input_modeExitHoldMs));
    if (guard_down_at_ >= 0)
        take(guard_down_at_ + ms(tok::input_modeExitHoldMs));
    if (adj_lp_at_ >= 0)
        take(adj_lp_at_ + ms(tok::input_keyHoldMs));
    if (phase_ == Phase::Page && top() == PageId::Hub)
        take(hub_.scan_wake());
    if (phase_ == Phase::Page && top() == PageId::Settings && wall_)
        take(now_ + (60 - wall_() % 60) * 1000);
    if (phase_ == Phase::Page && top() == PageId::Settings && sleep_at_ > now_)
        take(sleep_at_ - (sleep_at_ - now_ - 1) / 60000 * 60000);
    if (status_shown())
        take(battery_at_ < 0 ? now_ : battery_at_ + kBatteryMs);
    if (over_ == Over::Volume) {
        take(vol_.wake_at(now_));
        if ((behind_ >= 0 || np_.dirty()) && np_behind())
            take(np_.motion_end(now_));
        int64_t pos = np_behind() && np_.ticking() ? saver_position() : -1;
        if (pos >= 0)
            take(now_ + 1000 - pos % 1000);
    } else if (vol_owed_ && player_ && !off_ && !vol_.visible(now_) && page_settled() && !animating(false)) {
        take(now_ + 1);
    }
    if (over_ == Over::Keyboard) {
        take(kbd_.wake_at());
        take(toast_.wake_at(now_));
    }
    if (phase_ == Phase::Np && (over_ == Over::None || ((over_ == Over::Sheet || over_ == Over::Adjust) && sheet_.lyrics)))
        take(np_.wake_at(pos_seen_, pos_seen_at_, now_));
    if (phase_ == Phase::Home || phase_ == Phase::Page || phase_ == Phase::Np)
        take(toast_.wake_at(now_));
    take(nav_.press.due(now_));
    if (phase_ == Phase::Np && over_ == Over::None)
        take(strip_.wake_at(now_));
    return w;
}

void App::backdrop_tick(int64_t now)
{
    np_.trim_backdrop(now);
    if (var_at_ < 0) {
        std::vector<uint8_t>().swap(var_alpha_);
        if (phase_ == Phase::Np)
            std::vector<uint8_t>().swap(np_alpha_);
    }
    if (!bd_src_)
        return;
    bool phone = phone_track(), waking = wake_.t0 >= 0;
    bd_src_->set_bt_playing((phone || bt_sending_) && (phone ? phone_view_.playing() : player_ && player_->playing()));
    bd_dirty_ = bd_src_->take_keys(bd_keys_) || bd_dirty_ || prefs().artist_photo != bd_on_;
    bd_on_ = prefs().artist_photo;
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    uint32_t t = player_ ? player_->track() : kNone;
    const BtPhone& ph = phone_view_;
    TrackView sv;
    if (bd_on_ && !phone_track_ && player_ && remote_track(t) && prefs().streaming)
        sv = player_->info(t);
    bool svc = sv.valid && sv.kind == RemoteKind::Service && !sv.service.empty();
    bool hold = bd_on_ && phone_track_ && bd_phone_ && ph.artist.empty() && (ph.title.empty() || ph.title == bd_title_);
    bd_hold_ = hold;
    if (!hold && (bd_dirty_ || t != bd_track_ || lib.get() != bd_lib_ || phone_track_ != bd_phone_ ||
                  (phone_track_ && ph.artist != bd_artist_) || (svc ? sv.artist : "") != bd_svc_artist_)) {
        if (t != bd_track_) {
            bd_change_at_ = now;
            bd_seen_at_ = -1;
        }
        bd_track_ = t;
        bd_lib_ = lib.get();
        bd_phone_ = phone_track_;
        bd_artist_ = phone_track_ ? ph.artist : "";
        bd_title_ = phone_track_ ? ph.title : "";
        bd_svc_artist_ = svc ? sv.artist : "";
        bd_dirty_ = false;
        uint64_t want = 0;
        uint32_t crc = 0;
        std::vector<std::string> artists;
        if (bd_on_ && phone_track_) {
            artists = split_artists({ph.artist}, "");
        } else if (bd_on_ && lib && t < lib->tracks()) {
            std::vector<std::string> mbids;
            link_artists(*lib, t, artists, mbids);
        } else if (svc) {
            artists = split_artists({sv.artist}, "");
        }
        for (const std::string& a : artists) {
            uint64_t k = artist_key(a);
            auto it = std::lower_bound(bd_keys_.begin(), bd_keys_.end(), std::make_pair(k, 0u));
            if (it != bd_keys_.end() && it->first == k) {
                want = it->first;
                crc = it->second;
                break;
            }
        }
        std::string asked = sv.service + "\n" + sv.artist_art;
        if (!want && svc && svc_art_ && !sv.artist_art.empty() && !artists.empty() &&
            !bd_src_->blocked(artist_key(artists[0])) && !svc_asked_.count(asked) &&
            svc_art_->artist(sv.service, sv.artist_art, artists[0]))
            svc_asked_.insert(asked);
        if (want != bd_want_ || crc != bd_crc_) {
            bd_want_ = want;
            bd_crc_ = crc;
            bd_ask_ = true;
            if (board::kSaverGroundCut) {
                copy_cancel();
                a1_ = a1_ || waking;
                wait_wake_ = wait_wake_ || start_waits_wake(now);
                gone_at_ = want ? -1 : now;
            }
            if (board::kSaverGroundCut && !want)
                np_.fade_handed(now);
            else if (!board::kSaverGroundCut || !a1_)
                np_.drop_handed();
            if (saver_.shown() && saver_.start_at() >= 0)
                saver_.drop_ground();
        }
    }
    if constexpr (board::kSaverGroundCut)
        lay_tick(now);
    cover_tick(now);
    bool cover = !(saver_.shown() && bd_want_) &&
                 (cover_want_ ? cover_want_ != cover_fail_ && cover_want_ != cover_held_ : cover_wait_);
    bool held = board::kSaverGroundCut && (saver_ask_at_ > now || (lay_wanted() && saver_.shown())), wait = false;
    if (board::kSaverGroundCut && !held && !cover && bd_ask_ && bd_want_ &&
        (np_.handed() || (waking && saver_.laid_ground())) &&
        (bd_want_ != bd_shown_ || bd_crc_ != bd_shown_crc_ || !np_.backdrop_image())) {
        wait = now < bd_room_at_ ||
               !cover_room(now, "backdrop", bd_want_, backdrop_need_kb(kPortraitW, kPortraitH), nullptr);
        if (wait && now >= bd_room_at_) {
            bd_room_ms_ = std::min(bd_room_ms_ * 2, kAheadBackoffMs);
            bd_room_at_ = now + bd_room_ms_;
        } else if (!wait) {
            bd_room_ms_ = kAheadReadMs;
        }
    }
    if (!held && !wait && (cover != bd_cover_ || (!cover && bd_ask_))) {
        bd_cover_ = cover;
        bd_ask_ = false;
        if (cover) {
            if (bd_want_)
                bd_src_->backdrop(0, 0, bd_shown_);
        } else if (!bd_want_) {
            np_.set_backdrop(nullptr, now, saver_.shown() || (board::kSaverGroundCut && lock_shown_));
            bd_shown_ = 0;
            cover_shown_ = 0;
            bd_src_->backdrop(0, 0);
        } else if (bd_want_ != bd_shown_ || bd_crc_ != bd_shown_crc_ || !np_.backdrop_image()) {
            bd_src_->backdrop(bd_want_, bd_crc_);
        } else {
            bd_src_->backdrop(0, 0, bd_shown_);
        }
    }
    if (bd_seen_at_ < 0 && np_.shown_track() == bd_track_)
        bd_seen_at_ = now;
    BackdropDone d;
    bool kept = board::kSaverGroundCut && waking && wake_ground_ && saver_.laid_ground();
    if (!held && !kept && bd_src_->take_backdrop(d) && !bd_cover_ && bd_want_ && d.key == bd_want_ &&
        d.crc == bd_crc_) {
        if (bd_change_at_ >= 0 && d.ok)
            log_info("funeos: backdrop %016llx handed off %lld ms after the track change, %lld ms after its track "
                     "showed\n",
                     (unsigned long long)d.key, (long long)(now - bd_change_at_),
                     (long long)(bd_seen_at_ >= 0 ? now - bd_seen_at_ : -1));
        bd_change_at_ = -1;
        bd_shown_ = d.ok ? d.key : 0;
        bd_shown_crc_ = d.crc;
        cover_shown_ = 0;
        bool cut = saver_.shown() || (board::kSaverGroundCut && lock_shown_);
        uint64_t id = d.key ^ (uint64_t)d.crc << 32;
        int64_t at = !cut && waking ? wake_end() : -1;
        if (board::kSaverGroundCut && np_.handed() && d.ok && np_.next_key() == id) {
            at = np_.next_at();
            np_.drop_next();
        } else if (board::kSaverGroundCut && np_.handed() && !d.ok) {
            np_.drop_handed();
        } else if (board::kSaverGroundCut && np_.handed() && np_.handed_key() == id && !np_.handed_blur()) {
            cut = true;
        }
        bool next = at >= 0 && !waking;
        np_.set_backdrop(d.ok ? std::make_shared<const Backdrop>(std::move(d.img)) : nullptr, now, cut, cut ? -1 : at);
        if (next && !cut)
            np_.backdrop_from(at);
    }
}

bool App::cover_view() const
{
    if (phone_track())
        return false;
    if (saver_.shown() && !bd_want_)
        return !saver_dropped_;
    if (lock_shown_ && !bd_want_)
        return true;
    if (phase_ == Phase::Np || phase_ == Phase::NpEnter)
        return np_.lyrics_shown();
    if (phase_ == Phase::NpExit)
        return bd_exit_view_;
    return lyrics_read() ? lyrics_target() : bd_view_;
}

bool App::cover_room(int64_t now, const char* what, uint64_t id, long need, const Image* tile)
{
    if (!ahead_mem_)
        return true;
    auto read = [&] {
        cover_read_at_ = now;
        if (!ahead_mem_(cover_anon_, cover_avail_))
            cover_anon_ = cover_avail_ = -1;
    };
    if (now - cover_read_at_ >= kAheadReadMs)
        read();
    long limit = ahead_gate_kb_ - board::kAheadMarginKb;
    long copy = tile ? (long)(page_round(tile->mem.size() * sizeof(Pix)) >> 10) : 0;
    auto floor_ok = [&] {
        return cover_anon_ >= 0 && cover_avail_ >= 0 && cover_avail_ - copy - need >= board::kAheadFloorKb;
    };
    auto anon_ok = [&] { return cover_anon_ + copy + need <= limit; };
    if (floor_ok() && !anon_ok() && cover_read_at_ != now)
        read();
    if (floor_ok() && !anon_ok()) {
        long want = cover_anon_ + copy + need - limit;
        size_t freed = tiles_.yield((size_t)want << 10, tile);
        if (freed) {
            read();
            log_info("funeos: %s %016llx tiles yield %zu kB of %ld kB short, anon %ld kB after\n", what,
                     (unsigned long long)id, freed >> 10, want, cover_anon_);
        }
    }
    bool ok = floor_ok() && anon_ok();
    if (!ok)
        log_info("funeos: %s %016llx held at the ask, avail %ld kB anon %ld kB copy %ld kB need %ld kB\n", what,
                 (unsigned long long)id, cover_avail_, cover_anon_, copy, need);
    return ok;
}

void App::cover_drop()
{
    if (cover_img_ && cover_shown_ != cover_img_id_) {
        cover_img_.reset();
        cover_img_id_ = cover_img_key_ = 0;
    }
}

void App::show_cover(std::shared_ptr<const Backdrop> img, uint64_t id, int64_t now)
{
    if (bd_change_at_ >= 0)
        log_info("funeos: cover %016llx handed off %lld ms after the track change\n", (unsigned long long)id,
                 (long long)(now - bd_change_at_));
    bd_change_at_ = -1;
    cover_shown_ = id;
    bd_shown_ = 0;
    bd_shown_crc_ = 0;
    if (over_ == Over::Sheet && (sheet_.art || sheet_.artists))
        close_overlay(now);
#ifndef FD_ALSA
    if (cover_land_) {
        cover_land_ = false;
        np_.shot_land_next();
    }
#endif
    bool cut = saver_.shown() || (board::kSaverGroundCut && lock_shown_);
    np_.set_backdrop(std::move(img), now, cut, !cut && wake_.t0 >= 0 ? wake_end() : -1);
}

void App::cover_tick(int64_t now)
{
    bd_view_ = cover_view();
    uint32_t t = player_ ? player_->track() : kNone;
    const Image* tile = nullptr;
    uint64_t key = 0, want = 0;
    bool phone = phone_track();
    CoverTile st = t == kNone || phone ? CoverTile::None : tiles_.cover(t, std_px(kNpArt), bd_view_, tile, key);
    if (st == CoverTile::Ready && (tile != cover_tile_ || key != cover_key_)) {
        cover_tile_ = tile;
        cover_key_ = key;
        uint64_t c = crc32(tile->mem.data(), tile->mem.size() * sizeof(Pix));
        cover_pic_ = c << 32 | (uint32_t)tile->w << 16 | (uint32_t)tile->h;
    }
    if (!phone && (st == CoverTile::Ready ? cover_pic_ != cover_img_id_ : key != cover_img_key_))
        cover_drop();
    if (bd_view_ && st == CoverTile::Ready)
        want = cover_pic_;
    bool wait = bd_view_ && st == CoverTile::Wait, held = board::kSaverGroundCut && saver_ask_at_ > now;
    bool keep = saver_.shown() && bd_want_;
    if (want != cover_want_) {
        cover_want_ = want;
        cover_held_ = cover_fail_ = 0;
        cover_wait_ms_ = kAheadReadMs;
        if (cover_asked_) {
            cover_asked_ = 0;
            bd_src_->cover(CoverAsk{});
        }
    }
    cover_wait_ = wait;
    if (want && cover_held_ == want && now - cover_read_at_ >= cover_wait_ms_)
        cover_held_ = 0;
    if (!held && want && want != cover_shown_ && want != cover_asked_ && want != cover_fail_ && !cover_held_) {
        if (cover_img_ && cover_img_id_ == want) {
            if (!keep)
                show_cover(cover_img_, want, now);
        } else if (!cover_room(now, "cover", want, cover_need_kb(kPortraitW, kPortraitH), cover_tile_)) {
            cover_held_ = want;
            cover_wait_ms_ = std::min(cover_wait_ms_ * 2, kAheadBackoffMs);
            cover_drop();
        } else {
            CoverAsk a;
            a.id = want;
            a.w = kPortraitW;
            a.h = kPortraitH;
            a.tile = *tile;
            cover_asked_ = want;
            cover_ask_key_ = key;
            bd_src_->cover(std::move(a));
        }
    }
    CoverDone d;
    if (held || !bd_src_->take_cover(d) || !d.id || d.id != cover_asked_ || d.id != cover_want_)
        return;
    cover_asked_ = 0;
    if (d.ok) {
        cover_img_ = std::make_shared<const Backdrop>(std::move(d.img));
        cover_img_id_ = d.id;
        cover_img_key_ = cover_ask_key_;
        if (!keep)
            show_cover(cover_img_, d.id, now);
    } else if (d.held) {
        cover_held_ = d.id;
        cover_read_at_ = now;
        cover_wait_ms_ = std::min(cover_wait_ms_ * 2, kAheadBackoffMs);
        cover_drop();
    } else {
        cover_fail_ = d.id;
    }
}

bool App::mtp_starting()
{
    if (!board::kArtAhead || !ahead_on_)
        return true;
    if (!ahead_susp_) {
        log_info("funeos: art ahead suspend mtp\n");
        ahead_susp_ = true;
        tiles_.ahead_suspend(true);
    }
    return !tiles_.ahead_running();
}

long App::ahead_reserve_kb() const
{
    size_t tiles = board::kMem.tiles - std::min(tiles_.bytes(), (size_t)board::kMem.tiles);
    return board::kAheadSwitchKb + (long)(tiles >> 10);
}

bool App::ahead_admit(size_t bytes)
{
    if (tiles_.decodes_held())
        return false;
    long anon = -1, avail = -1;
    if (!ahead_mem_ || !ahead_mem_(anon, avail) || anon < 0 || avail < 0) {
        ahead_wait_ms_ = std::min(ahead_wait_ms_ * 2, kAheadBackoffMs);
        return false;
    }
    long item = (long)(bytes >> 10), reserve = ahead_reserve_kb();
    bool ok = anon + item + reserve <= ahead_gate_kb_ - board::kAheadMarginKb &&
              avail - item - (long)(kArtArena >> 10) >= board::kAheadFloorKb;
    if (ok || ahead_log_ok_ || std::abs(anon - ahead_log_anon_) >= kAheadLogStepKb ||
        std::abs(avail - ahead_log_avail_) >= kAheadLogStepKb) {
        log_info("funeos: art ahead gate anon %ld kB avail %ld kB item %ld kB reserve %ld kB tiles %zu kB: %s\n", anon,
                 avail, item, reserve, tiles_.bytes() >> 10, ok ? "send" : "hold");
        ahead_log_ok_ = ok;
        ahead_log_anon_ = anon;
        ahead_log_avail_ = avail;
    }
    if (!ok) {
        ahead_wait_ms_ = std::min(ahead_wait_ms_ * 2, kAheadBackoffMs);
        cover_drop();
    }
    return ok;
}

void App::ahead_tick(int64_t now)
{
    const int side = std_px(kNpArt);
    std::shared_ptr<const Snapshot> lib = player_ ? player_->library() : nullptr;
    AheadKey k;
    std::vector<uint32_t> t;
    if (board::kArtAhead && ahead_on_ && lib && !phone_track_ && !player_->empty()) {
        k = {lib.get(), player_->queue_rev(), player_->slot(), player_->track(), (int)player_->repeat(), tiles_.gen()};
        for (uint32_t x : {player_->next_track(), player_->prev_track()})
            if (x < lib->tracks() && x != k.cur && std::find(t.begin(), t.end(), x) == t.end())
                t.push_back(x);
    }
    if (k != ahead_key_ || t != ahead_targets_) {
        ahead_key_ = k;
        ahead_targets_ = t;
        ahead_wait_ms_ = kAheadReadMs;
        std::vector<uint32_t> keep = t;
        if (lib && k.cur < lib->tracks())
            keep.push_back(k.cur);
        tiles_.ahead_set(keep, side);
    }
    if (np_.shown_track() != ahead_pin_ || tiles_.gen() != ahead_pin_gen_) {
        ahead_pin_ = np_.shown_track();
        ahead_pin_gen_ = tiles_.gen();
        tiles_.pin(ahead_pin_);
    }
    std::vector<std::string> svc_next;
    if (svc_art_ && player_ && !phone_track_ && prefs().streaming)
        for (uint32_t x : {player_->next_track(), player_->prev_track()}) {
            std::string id, ref;
            if (remote_track(x) && svc_cover_of(x, id, ref))
                svc_next.push_back(id + "\n" + ref);
        }
    if (svc_next != svc_ahead_) {
        svc_ahead_ = svc_next;
        for (const std::string& w : svc_next) {
            size_t n = w.find('\n');
            SvcArtFile f;
            svc_art_->cover(w.substr(0, n), w.substr(n + 1), SvcArtPrio::Queue, 0, f);
        }
    }
    const char* why = nullptr;
    if (board::kArtAhead && ahead_on_) {
        if (sys_ && sys_->usb_mtp_busy())
            why = "mtp";
        else if (bt_scope())
            why = "bt";
        else if (usb_dac_on())
            why = "usb dac page";
    }
    bool susp = why != nullptr;
    if (susp != ahead_susp_) {
        ahead_susp_ = susp;
        tiles_.ahead_suspend(susp);
        if (susp)
            log_info("funeos: art ahead suspend %s\n", why);
    }
    if (tiles_.ahead_stops() != ahead_stops_) {
        ahead_stops_ = tiles_.ahead_stops();
        ahead_wait_ms_ = std::min(ahead_wait_ms_ * 2, kAheadBackoffMs);
    }
    ahead_wait_ = false;
    ahead_due_ = -1;
    if (t.empty() || susp || off_ || animating(false) || prebuild_due(now) || icon_at_ < icon_press_at_ ||
        fonts_.warm_queued() || (fonts_.copying() && !copy_hold()) || tiles_.visible_pending() ||
        !tiles_.service_idle() || !tiles_.service_waiting() || tiles_.ahead_running() || library_pending() ||
        (sys_ && sys_->card_changing()) || storage_)
        return;
    if (now < last_input_ + kPrebuildMs) {
        ahead_wait_ = tiles_.ahead_want(t, side);
        return;
    }
    if (now - ahead_read_at_ < ahead_wait_ms_) {
        if (tiles_.ahead_want(t, side))
            ahead_due_ = ahead_read_at_ + ahead_wait_ms_;
        return;
    }
    tiles_.ahead_send(t, side, [this, now](size_t b) {
        ahead_read_at_ = now;
        return ahead_admit(b);
    });
}

void App::np_content(LayerBuf& b, std::vector<uint8_t>& alpha, int64_t now)
{
    Canvas c = layer_canvas(b);
    np_.render(c, now, false, false, tok::color_black);
    with_mask(b, [&](const Surface& s, auto... m) {
        if constexpr (sizeof...(m) > 0) {
            alpha.assign(m..., (m + (size_t)s.w * s.h)...);
        } else {
            auto white = std::make_unique<Buffer>();
            Canvas wc(white->surface());
            np_.render(wc, now, false, false, kWhite);
            alpha.resize(white->pix.size());
            for (size_t i = 0; i < alpha.size(); i++) {
                int k = 255 - (int)(white->pix[i] >> 8 & 0xFF) + (int)(s.px[i] >> 8 & 0xFF);
                alpha[i] = (uint8_t)std::clamp(k, 0, 255);
            }
        }
    });
}

bool App::np_track() const { return (player_ && !player_->empty()) || phone_track_; }

bool App::np_target() const
{
    if (!np_track())
        return false;
    return !in_stack(PageId::UsbDac) || exit_gated(PageId::UsbDac) || in_stack(PageId::Np);
}

void App::shot_page_paint(Canvas& c)
{
    DrawMarks keep(*this);
    render_page(top(), c, now_, false, false, false);
}

void App::open_now_playing(int64_t now)
{
    if (!np_target())
        return;
    if (over_ != Over::None || (phase_ != Phase::Home && phase_ != Phase::Page) || (phase_ == Phase::Home && pan_moving_))
        return;
    if (phase_ == Phase::Page && top() == PageId::UsbDac && guard_pass_ != PageId::UsbDac)
        return;
    int64_t at = leave_on_screen() && leave_.shown_at >= 0 ? leave_.shown_at : now;
    bool leave = leave_here(), hit = leave && leave_take(false);
    bool counted = hit && !leave_.cold && leave_.take_area < (int64_t)kPortraitW * kPortraitH;
    if (hit) {
        snap_owed_ = snap_hide_ = snap_covered_ = snap_chrome_ = false;
    } else if (leave) {
        land_pages();
        leave_.at = at;
        leave_whole(at);
    }
    if (leave)
        (counted ? leave_.hits : leave_.misses)++;
    if (phase_ == Phase::Page && top() == PageId::Bt)
        bt_page_.eq_pane().confirm();
    turns_++;
    hide_toast();
    strip_.drop();
    cancel_touch();
    status_refresh(now);
    bool home = phase_ == Phase::Home;
    np_req_ = !home ? NpForm::Page : qp_front_ ? NpForm::Front : NpForm::Ring;
    np_owed_ = false;
#ifdef FD_BOARD_A105
    int64_t leave_ns = 0, p0 = prof::mono_ns(), p1 = p0, p2 = p0;
    np_under_ = Layer(0, 0);
    np_delta_ok_ = home_delta_ok_ = false;
    np_twin_moved_ = true;
#endif
    if (home) {
        land_pages();
        hold_presses(now);
#ifdef FD_BOARD_A105
        p1 = prof::mono_ns();
        home_delta_ok_ = warmed_on_ && warmed_gen_ == leave_gen_ &&
                         np_delta(gl::MvB0, warm_stamp_np(), layer_[0].surface(), mask_of(layer_[0]),
                                  leave_twin_.surface(), mask_of(leave_twin_), home_owed_);
        if (home_delta_ok_)
            leave_gen_++;
        else if (gpu_p_ && gpu_p_->gpu_up())
            gpu_paths_.npwarm++;
        p2 = prof::mono_ns();
#endif
    } else {
#ifdef FD_BOARD_A105
        int64_t r0 = prof::mono_ns();
        land_pages();
        hold_presses(now);
        PrepStamp under = prep_stamp(top());
        under.gen = 0;
        const GpuLayer& ul = gpu_mv_[gl::Under - gl::MvB0];
        bool key = np_page_stamp_ == np_page_key(top());
        bool warm = np_page_on_ && key && presses_rest(now) && page_focus(top()) == np_page_focus_ &&
                    thumb_key(top()) == np_page_thumb_ && ul.painted && !ul.over && ul.stamp == np_page_fit() &&
                    ul.rows >= ul.t.h;
        if (log_info_on())
            np_page_say(warm, key, now);
        np_rest_on_ = false;
        np_page_warm_ = warm;
        if (warm) {
            layer_copy(layer_[0], np_page_);
            layer0_gen_++;
        } else {
            snapshot_page(now, false, false, false);
        }
        leave_ns = prof::mono_ns() - r0;
        p1 = p2 = prof::mono_ns();
#else
        land_pages();
        hold_presses(now);
#endif
        leave_tiles(top());
#ifdef FD_BOARD_A105
        np_under_.buf = layer_[0].buf;
        np_under_stamp_ = under;
        if (!warm)
            under_gen_++;
        np_page_on_ = false;
#endif
    }
    np_.set_variant(phone_track_, now);
    np_.set_lyrics_mode(lyrics_target());
    np_.set_dim(np_.lyrics_shown(), now);
    np_.sync(now);
    np_.reset_focus(now);
    np_.thumb_fade().show(now);
    std::vector<WarmText> warm;
    np_.warm_shown(warm);
    for (const WarmText& w : warm)
        fonts_.warm(w.st, w.s, w.dir, Need::Predicted, w.bucket);
    if (player_ && !player_->empty() && !off_)
        ask_art();
    turn_from_ = top();
    mv_ = MoveCtx{};
    mv_.from_home = home;
    if (!home)
        mv_.from = top();
    mv_.to = PageId::Np;
    phase_ = Phase::NpEnter;
    move_start(MoveKind::T7, now);
    phase_end_ = move_.end_at();
#ifdef FD_BOARD_A105
    if (!home)
        up_probe(layer_[0], leave_ns, false);
    int64_t p3 = prof::mono_ns();
    log_info("funeos: np open %s, layer %.2f ms, delta %.2f ms, move start %.2f ms\n", home ? "home" : "page",
             (p1 - p0) / 1e6, (p2 - p1) / 1e6, (p3 - p2) / 1e6);
#endif
    log_info("funeos: np leave %s, take %d rects %lld px %.2f ms, band max %.2f ms, step %.2f ms, hits %u, "
             "misses %u\n",
             !leave ? "off" : counted ? "hit" : "miss", leave_.take_rects, (long long)leave_.take_area,
             leave_.take_ns / 1e6, leave_.band_max / 1e6, leave_.step_ns / 1e6, leave_.hits, leave_.misses);
    if (warptally_ && log_info_on() && home && mv_.np_form == NpForm::Front) {
        LayerRef r = leave_layer();
        const InkCols* t = backend_.scratch().leave_cols.get();
        uint32_t n[kInkSpans + 1];
        ink_census(r, Rect{mv_.np_col1.x0, 0, mv_.np_col2.x1, kPortraitH}, n);
        log_info("funeos: np leave spans 1 %u 2 %u 3 %u 4 %u more %u table %s frame next\n", n[0], n[1], n[2], n[3],
                 n[4], t && t->matches(r, r.gen) ? "hit" : "miss");
    }
    leave_.took_rects = leave_.take_rects;
    leave_.took_area = leave_.take_area;
    leave_.take_rects = 0;
    leave_.take_area = leave_.take_ns = leave_.band_max = 0;
    leave_drop();
}

void App::np_home_layer(int64_t now, LayerBuf& dst, Rect band)
{
    Scope scope(Fit::Std, "home");
    fonts_.begin_frame(-1);
    if (&dst == &layer_[0])
        layer0_gen_++;
#ifdef FD_BOARD_A105
    if (&dst == &leave_twin_) {
        leave_gen_++;
        twin_on_ = false;
        leave_owed_.clear();
    }
#endif
    Canvas c = layer_canvas(dst);
    c.set_bound(band);
    c.set_clip(band);
    if (qp_front_) {
        render_front(c, now, false, -1, false);
    } else {
        std::vector<Rec> recs;
        home_recs(now, recs);
        render_home(c, now, recs, true, 0, -1, 0, true, -1);
        if (prefs().quickplay)
            draw_sprite(c, peek_sprite_, alpha256(peek_alpha(now)));
    }
    fonts_.begin_frame(kGlyphCap);
}

void App::leave_play(int64_t now)
{
    np_play_ = true;
    leave_freeze(now);
}

void App::leave_played()
{
    if (!play_then_ && !held_play_)
        np_play_ = false;
}

void App::leave_freeze(int64_t now)
{
    if (!leave_.on || !leave_here() || over_ != Over::None || !leave_screen() || leave_pivoting() ||
        leave_take(false))
        return;
    int64_t at = leave_on_screen() && leave_.shown_at >= 0 ? leave_.shown_at : now;
    bool owed = snap_owed_, hide = snap_hide_, covered = snap_covered_, chrome = snap_chrome_;
    DrawMarks keep(*this);
    leave_restart();
    leave_whole(at);
    leave_.whole = leave_.cold = true;
    leave_.ver = layer0_gen_;
    leave_.shown_at = leave_.at = at;
    if (snap_owed_) {
        leave_.glyph_r = kScreen;
        leave_.retry_at = now_ + kQuietMs;
    }
    snap_owed_ = owed;
    snap_hide_ = hide;
    snap_covered_ = covered;
    snap_chrome_ = chrome;
}

void App::close_now_playing(int64_t now)
{
    if (phase_ != Phase::Np || over_ != Over::None)
        return;
    turns_++;
    end_np_fade();
    strip_.drop();
    stack_pop();
    show_page_thumb(now);
    snapshot_state(now);
    np_.hold_dim(now);
    np_.hold_lines(false, now);
    np_.land(now);
    fonts_.begin_frame(-1);
    content_gen_++;
#ifdef FD_BOARD_A105
    content_ver_++;
#endif
    {
        Canvas c = layer_canvas(content_);
        np_.render(c, now, false, false, tok::color_bg);
    }
#ifdef FD_BOARD_A105
    np_delta_ok_ = np_twin_on_ && np_delta(gl::Np, np_twin_stamp(), content_.surface(), nullptr,
                                           np_twin_.surface(), nullptr, np_rows_owed_);
    if (!np_delta_ok_ && gpu_p_ && gpu_p_->gpu_up())
        gpu_paths_.npstale++;
#endif
    bd_exit_view_ = !phone_track() && np_.lyrics_shown();
    np_.set_lyrics_mode(false);
    lyr_hand_track_ = kNone;
    fonts_.begin_frame(kGlyphCap);
    np_req_ = stack_.empty() && qp_front_ ? NpForm::Front : NpForm::Page;
    mv_ = MoveCtx{};
    mv_.from = PageId::Np;
    if (stack_.empty())
        mv_.to_home = true;
    else
        mv_.to = top();
    phase_ = Phase::NpExit;
    move_start(MoveKind::T8, now);
    phase_end_ = move_.end_at();
}

void App::track_text(std::string& artist, std::string& title) const
{
    if (phone_track_) {
        artist = "from " + phone_view_.name;
        title = phone_view_.title;
        return;
    }
    TrackView v = player_->info(player_->track());
    if (v.valid) {
        artist = v.artist;
        title = v.title;
    }
}

void App::open_volume(int64_t now)
{
    if ((np_moving() || panning() || (phase_ == Phase::Np && var_at_ >= 0 && over_ == Over::None)) && !po_) {
        vol_due_ = true;
        return;
    }
    if (!player_ || (over_ != Over::None && over_ != Over::Volume) || (!page_settled() && !po_))
        return;
    std::string artist, title;
    track_text(artist, title);
    if (over_ == Over::None) {
        land_np_fade();
        strip_.drop();
        cancel_touch();
        ensure_sprites(now);
        vol_.drop_touch();
        toast_drawn_ = false;
        over_ = Over::Volume;
        status_volume_ = -1;
        over_closing_ = false;
        over_start_ = now;
        snapshot_page(now, false, false);
        behind_ = -1;
        behind_again_ = false;
        behind_sec_ = np_sec();
    }
    vol_.show(now, player_->percent(), phone_track_ ? phone_view_.playing() : player_->playing(), artist, title);
    over_dirty_ = true;
}

PullDown::Info App::pulldown_info(int64_t now) const
{
    PullDown::Info i;
    i.bt = bt_glyph_;
    i.wifi = wifi_glyph_;
    if (board::kHasFullScale && player_ && player_->has_full_scale())
        i.gain = gain_word(prefs().output_gain);
    if (sleep_at_ >= 0) {
        int64_t s = (std::max<int64_t>(0, sleep_at_ - now) + 999) / 1000;
        i.sleep = std::to_string(s / 60) + (s % 60 < 10 ? ":0" : ":") + std::to_string(s % 60);
    } else {
        i.sleep = "off";
    }
    std::vector<int> steps = token_steps(tok::settings_brightnessSteps);
    i.brightness = prefs().brightness;
    i.dimmer = !steps.empty() && i.brightness > steps.front();
    i.brighter = !steps.empty() && i.brightness < steps.back();
    i.playing = phone_track_ ? phone_view_.playing() : player_ && player_->playing();
    if (player_)
        track_text(i.artist, i.title);
    i.np = np_target();
    i.has_bt = !board::kHosted || board::kBtCleared;
    i.has_light = !board::kHosted;
    return i;
}

#ifndef FD_ALSA
void App::pd_reference(const Surface& dst, int64_t now, int inset)
{
    PullDown ref = pull_;
    ref.set_box_inset(inset);
    auto panel = std::make_unique<LayerBuf>();
    fonts_.begin_frame(-1);
    {
        Canvas lc = layer_canvas(*panel);
        ref.render(lc, fonts_, glyphs_, now);
    }
    fonts_.begin_frame(kGlyphCap);
    OverSrc src;
    src.app = this;
    src.panel = panel.get();
    Frame f;
    pull_ops(f, ref, now);
    FrameScratch sc;
    Canvas c(dst);
    frame_draw(f, c, src, sc);
}
#endif

bool App::open_copy() const
{
    if (!pres_ || !pres_->last().px || over_ != Over::None || off_ || po_ || boot_logo_shown() || kbd_.active() ||
        saver_.shown() || lock_shown_ || storage_ || toast_drawn_ || strip_drawn_)
        return false;
    if (animating() || play_state() != play_state_ || (player_ && player_->track_moved()) || frame_deferred_ ||
        fonts_.owes() || !presses_rest(now_) || touch_down_ || bar_touch_ || qp_.pressed() ||
        (phase_ == Phase::Page && !page_idle(top(), now_)))
        return false;
    return phase_ != Phase::Np || !np_.ticking();
}

void App::copy_page(const Surface& shown, int64_t now)
{
    snapshot_state(now);
    std::unique_ptr<Buffer> ref;
    if (snap_check_) {
        ref = std::make_unique<Buffer>();
        copy_surface(layer_[0].surface(), ref->surface());
        render_snapshot(ref->surface(), now, false, false, true);
    }
    {
        prof::Scope pl(prof::Layer0);
        layer0_gen_++;
        copy_surface(shown, layer_[0].surface());
    }
    snap_copies_++;
    snap_owed_ = snap_hide_ = snap_covered_ = false;
    snap_chrome_ = true;
    uint32_t n = ref ? surface_diff(layer_[0].surface(), ref->surface()) : 0;
    if (n) {
        g_snapshot_check_fails++;
        fprintf(stderr, "funeos: snapshot check: %u pixels differ\n", n);
    }
}

void App::open_pulldown(int64_t now)
{
    if ((over_ != Over::None && !(over_ == Over::PullDown && pull_.closing())) || storage_ || !page_settled())
        return;
    now_ = now;
    Surface shown = open_copy() ? pres_->last() : Surface{};
    land_np_fade();
    strip_.drop();
    cancel_touch();
    reset_presses();
    toast_drawn_ = false;
    over_ = Over::PullDown;
    over_closing_ = over_moving_ = false;
    over_start_ = now;
    if (shown.px)
        copy_page(shown, now);
    else
        snapshot_page(now, false, false);
    if (leave_.on && leave_here()) {
        leave_restart();
        leave_.whole = leave_.pd = true;
        leave_.shown_at = now;
        if (snap_owed_) {
            leave_.glyph_r = kScreen;
            leave_.retry_at = now + kQuietMs;
        }
        leave_owe(stack_.empty() ? kScreen : NavBar::band(), now);
    }
    pull_.set(pulldown_info(now));
    pull_.open(now);
    pull_drawn_ = {-kOne, -kOne};
    bool kept = prep1_.kind == Over::PullDown && pull_prep_ == pull_.info();
    if (prep_take(Over::PullDown, "") && kept)
        pull_.mark_drawn(now);
    else
        over_dirty_ = true;
}

bool App::pull_event(const Event& e, int64_t now)
{
    if (pd_replay_)
        return false;
    if (e.kind == Ev::TouchDown) {
        fx status = tok::statusTop + tok::statusHeight;
        pd_arm_ = page_settled() && e.y < (np_phase(phase_) ? std_u(status) : status) &&
                  e.x >= std_u(tok::backRingX + tok::backRing) + tok::statusGap;
        pd_x_ = e.x;
        pd_y_ = e.y;
        pd_at_ = e.ms;
        if (pd_arm_ && over_ == Over::None && toast_.hit(now, e.x, e.y))
            toast_.down(now);
        if (pd_arm_ && over_ == Over::None)
            press_event(e);
        if (pd_arm_ && over_ == Over::None)
            pull_layer_prep(now);
        return pd_arm_;
    }
    if (!pd_arm_)
        return false;
    if (e.kind == Ev::TouchMove) {
        press_event(e);
        if (!touch_tap(pd_x_, pd_y_, e.x, e.y))
            toast_.cancel(now);
        if (e.y - pd_y_ > std_u(tok::touchSlop)) {
            pd_arm_ = false;
            open_pulldown(now);
        }
        return true;
    }
    if (e.kind == Ev::TouchUp) {
        prep1_ = {};
        pd_arm_ = false;
        if (touch_tap(pd_x_, pd_y_, e.x, e.y) && e.ms - pd_at_ < ms(tok::input_keyHoldMs)) {
            if (over_ == Over::PullDown)
                drop_pulldown();
            pd_replay_ = true;
            handle(scoped({Ev::TouchDown, e.ms, pd_x_, pd_y_}), now);
            handle(e, now);
            pd_replay_ = false;
        } else {
            toast_.cancel(now);
        }
        return true;
    }
    return false;
}

void App::pd_page(PageId id, int64_t now)
{
    if (phase_ == Phase::Home) {
        leave_home(id, now);
        return;
    }
    bool np = phase_ == Phase::Np;
    int n = (int)stack_.size(), at = -1;
    for (int i = np ? n - 2 : n - 1; i >= 0 && at < 0; i--)
        if (stack_[(size_t)i].id == id)
            at = i;
    if (at < 0) {
        push_page(id, now);
        return;
    }
    if (!np && at == n - 1)
        return;
    for (int i = at + 1; i < n - 1; i++)
        page_leave(stack_[(size_t)i].id, now);
    stack_erase((size_t)at + 1, stack_.size() - 1);
    if (np)
        close_now_playing(now);
    else
        pop_page(now);
}

bool App::toast_event(const Event& e, int64_t now)
{
    if (e.kind == Ev::TouchDown) {
        toast_touch_ = page_settled() && !back_box(e.x, e.y) && (pd_replay_ ? toast_.target() : toast_.hit(now, e.x, e.y));
        if (!toast_touch_)
            return false;
        toast_.down(now);
        toast_x_ = e.x;
        toast_y_ = e.y;
        toast_at_ = e.ms;
        swipe_seen_ = true;
        return true;
    }
    if (!toast_touch_ || (e.kind != Ev::TouchMove && e.kind != Ev::TouchUp))
        return false;
    swipe_seen_ = true;
    if (e.kind == Ev::TouchMove) {
        if (!touch_tap(toast_x_, toast_y_, e.x, e.y))
            toast_.cancel(now);
        return true;
    }
    toast_touch_ = false;
    if (touch_tap(toast_x_, toast_y_, e.x, e.y) && e.ms - toast_at_ < ms(tok::input_keyHoldMs)) {
        if (toast_.tap(now))
            go_np(now);
    } else {
        toast_.cancel(now);
    }
    return true;
}

bool App::back_box(fx x, fx y) const
{
    if (phase_ != Phase::Page || !back_ring_hit(x, y))
        return false;
    switch (top()) {
    case PageId::Settings:
        return !settings_.editing();
    case PageId::Eq:
        return !eq_.editing();
    case PageId::CompanionPair:
        return !pair_page_.window_open();
    case PageId::Bt:
        return !exit_gated(PageId::Bt) && !bt_page_.header_closes() &&
               !(bt_page_.pivot() == BtPage::Eq && bt_page_.eq_pane().editing());
    case PageId::UsbDac:
        return !exit_gated(PageId::UsbDac) && !(usb_dac_page_.pivot() == UsbDacPage::Eq && usb_dac_page_.eq_pane().editing());
    case PageId::Rescan:
        return false;
    default:
        return true;
    }
}

void App::drop_pulldown()
{
    pull_.dismiss();
    over_ = Over::None;
    full_redraw();
}

void App::pd_np(int64_t now)
{
    drop_pulldown();
    go_np(now);
}

void App::go_np(int64_t now)
{
    if (phase_ == Phase::Np)
        return;
    if (in_stack(PageId::UsbDac) && gate_shut(PageId::UsbDac)) {
        if (np_track())
            guard_leave(PageId::UsbDac, GuardGo::NowPlaying, now);
        return;
    }
    auto last = [this](PageId id) {
        int i = (int)stack_.size() - 1;
        while (i >= 0 && stack_[(size_t)i].id != id)
            i--;
        return i;
    };
    int np = last(PageId::Np), bt = last(PageId::Bt);
    if (np >= 0 && !(bt > np && gate_shut(PageId::Bt))) {
        if (phase_ == Phase::Page)
            open_now_playing(now);
        if (phase_ != Phase::NpEnter) {
            pd_page(PageId::Np, now);
            return;
        }
        leave_pages((size_t)np + 1, stack_.size(), now);
        np_keep_ = np;
    } else {
        open_now_playing(now);
    }
}

void App::pulldown_act(int item, int64_t now)
{
    PageId to = PageId::Hub;
    bool jump = pull_jump(item, to);
    PageId mode = jump_mode();
    bool dac = phase_ == Phase::Page && top() == PageId::UsbDac;
    if (jump && ((dac && item == PullDown::Gain) || jump_blocked(to)) && (item != PullDown::Wifi || wifi_send_)) {
        drop_pulldown();
        if (item != PullDown::Gain || !dac) {
            GuardGo go = item == PullDown::Bluetooth ? GuardGo::Bluetooth
                         : item == PullDown::Wifi    ? GuardGo::Wifi
                         : item == PullDown::Gain    ? GuardGo::Gain
                                                     : GuardGo::Sleep;
            guard_leave(mode, go, now);
            return;
        }
        usb_dac_page_.switch_pivot(UsbDacPage::Settings, now);
        pd_value_ = SettingsPage::Key::Gain;
        return;
    }
    if (mode == PageId::UsbDac && (item == PullDown::Prev || item == PullDown::Play || item == PullDown::Next))
        return;
    switch (item) {
    case PullDown::Bluetooth:
    case PullDown::Wifi:
        pull_.close(now);
        if (item == PullDown::Wifi && !wifi_send_)
            return;
        drop_pulldown();
        if (item == PullDown::Bluetooth)
            open_bt_page(now);
        else
            open_wifi_page(now);
        return;
    case PullDown::Gain:
    case PullDown::Sleep:
        drop_pulldown();
        open_settings_page(now);
        pd_value_ = item == PullDown::Gain ? SettingsPage::Key::Gain : SettingsPage::Key::Sleep;
        return;
    case PullDown::Dimmer:
    case PullDown::Brighter: {
        std::vector<int> steps = token_steps(tok::settings_brightnessSteps);
        Prefs p = prefs();
        int k = item == PullDown::Brighter
                    ? (int)(std::upper_bound(steps.begin(), steps.end(), p.brightness) - steps.begin())
                    : (int)(std::lower_bound(steps.begin(), steps.end(), p.brightness) - steps.begin()) - 1;
        if (steps.empty() || k < 0 || k >= (int)steps.size())
            return;
        p.brightness = steps[(size_t)k];
        apply_prefs(p, now);
        settings_.set_prefs(p, now);
        return;
    }
    case PullDown::Prev:
    case PullDown::Play:
    case PullDown::Next:
        bar_transport(item == PullDown::Play ? Ev::Play : item == PullDown::Prev ? Ev::Prev : Ev::Next, now);
        return;
    case PullDown::Track:
        pd_np(now);
        return;
    default:
        return;
    }
}

void App::pulldown_event(const Event& e, int64_t now)
{
    if (pull_.closing()) {
        if (pull_event(e, now) || e.kind != Ev::TouchDown)
            return;
        drop_pulldown();
        event(e, now);
        return;
    }
    switch (e.kind) {
    case Ev::TouchDown: {
        touch_down_ = true;
        touch_x_ = e.x;
        touch_y_ = e.y;
        touch_item_ = pull_.hit(e.x, e.y);
        if (touch_item_ >= 0) {
            pull_.touch_down(touch_item_, now);
            pull_prepare(touch_item_, now);
        }
        return;
    }
    case Ev::TouchMove:
        if (!touch_down_ || touch_tap(touch_x_, touch_y_, e.x, e.y))
            return;
        pull_.cancel(now);
        touch_down_ = false;
        if (touch_y_ - e.y > std_u(tok::touchSlop))
            pull_.close(now);
        return;
    case Ev::TouchUp:
        if (!touch_down_)
            return;
        touch_down_ = false;
        if (touch_item_ < 0) {
            pull_.close(now);
            return;
        }
        pull_.tap(now);
        pulldown_act(touch_item_, now);
        return;
    default:
        return;
    }
}

void App::screen_off(int64_t now)
{
    albcol_drop();
    if (off_ || !page_settled())
        return;
    end_np_fade();
    nav_rep_ = nav_rep_bit_ = 0;
    vol_due_ = false;
    vol_tab_[0] = vol_tab_[1] = vol_held_[0] = vol_held_[1] = vol_guard_[0] = vol_guard_[1] = false;
    close_guard(now, false);
    adjust_close(false, now);
    close_value_sheet(false, true, now);
    if (EqPane* q = sheet_.choice ? band_pane() : nullptr)
        q->keep_pick();
    close_row_sheet(true, now);
    row_return_ = {};
    if (over_ == Over::Volume) {
        vol_.dismiss();
        over_ = Over::None;
    } else if (over_ != Over::None) {
        if (over_moving_)
            overlay_land(now);
        over_dirty_ = true;
    }
    hide_toast();
    toast_drawn_ = false;
    strip_.drop();
    np_.end_slide();
    cancel_touch();
    reset_presses();
    land_saver();
    saver_touch_ = false;
    lock_armed_ = lock_on();
    bool locked = lock_shown_;
    lock_shown_ = false;
    lock_.rest();
    if (locked && board::kSaverGroundCut)
        saver_cover_drop();
    settings_.confirm(now);
    eq_.confirm();
    bt_page_.eq_pane().confirm();
    usb_dac_page_.eq_pane().confirm();
    seek_dir_ = 0;
    off_ = true;
    off_at_ = sleep_from_ = now;
    sleep_logged_ = false;
    black_pending_ = true;
    if (player_) {
        player_->save_now();
        player_->set_screen_off(true);
    }
    log_info("funeos: screen off at %lld\n", (long long)now);
}

void App::wake(int64_t now)
{
    if (!off_)
        return;
    off_ = false;
    black_pending_ = false;
    exit_hold_ = false;
    finger_ = false;
    if (player_)
        player_->set_screen_off(false);
    last_input_ = now;
    input_by_ = "wake";
    if (pair_due_)
        pair_lit_ = now;
    if (bt_.role == BtRole::Receiver && bt_scope())
        bt_post(BtCommand::PhoneWake);
    bt_want(false);
    np_.sync(now);
    for (BusyBand* b : {&mount_band_, &rescan_band_})
        if (b->t0 >= 0)
            b->t0 += now - off_at_;
    full_redraw();
    if (lock_armed_ && lock_on() && !storage_)
        lock_show(now);
    if (over_ != Over::None) {
        over_dirty_ = true;
        if (lock_shown_)
            snapshot_page(now, false, false);
    }
    log_info("funeos: screen on at %lld\n", (long long)now);
}

bool App::animating(bool pan) const
{
    if (gpu_force_)
        return true;
#ifdef FD_BOARD_A105
    if (gpu_due_)
        return true;
#endif
    if (held_due_)
        return true;
    if (off_)
        return black_pending_;
    if (po_ && over_ == Over::Volume)
        return over_dirty_ || vol_.moving(now_) || !vol_.visible(now_);
    if (po_)
        return page_full_;
    if (vol_ready())
        return true;
    if (boot_logo_shown() && over_ == Over::None && !storage_ && storage_wanted() == storage_)
        return page_full_;
    if (over_ == Over::Volume)
        return over_dirty_ || vol_.moving(now_) || !vol_.visible(now_) ||
               ((behind_ >= 0 || np_.dirty() || np_sec() != behind_sec_) && np_behind() && !np_.in_motion(now_)) ||
               (mini_ && (toast_.moving(now_) || toast_drawn_ != toast_.visible(now_) || mini_press_.stale(now_)));
    if (over_ == Over::PullDown)
        return over_dirty_ || !pull_.visible(now_) || !pull_.damage(now_).empty() ||
               pull_.look(now_).dy != pull_drawn_.dy || pull_.look(now_).alpha != pull_drawn_.alpha;
    if (over_ == Over::Adjust)
        return over_dirty_ || adj_hud_.moving(now_) || !adj_hud_.visible(now_) || toast_.moving(now_) ||
               toast_drawn_ != toast_.visible(now_) || (sheet_.lyrics && phase_ == Phase::Np && np_.animating(now_));
    if (over_ == Over::Keyboard && (toast_.moving(now_) || toast_drawn_ != toast_.visible(now_) || usb_pending_ ||
                                    storage_wanted() != storage_))
        return true;
    if (over_ == Over::Sheet && (toast_.moving(now_) || toast_drawn_ != toast_.visible(now_)))
        return true;
    if ((over_ == Over::Dialog || over_ == Over::Guard) &&
        (hold_drawn_ != hold_toast_up(now_) || (hold_toast_up(now_) && toast_.moving(now_))))
        return true;
    if ((over_ == Over::Sheet || over_ == Over::Guard) && storage_wanted() != storage_ && page_settled())
        return true;
    if ((storage_ && storage_form() != storage_form_) ||
        (check_play_ && sys_ && !sys_->card_changing() && !sys_->card_run()))
        return true;
    if (over_ != Over::None)
        return over_moving_ || over_dirty_ || (over_ == Over::Jump && deco_dirty_) || menu_moving(now_) ||
               over_thumb_fading(now_) ||
               (over_ == Over::Sheet && sheet_.lyrics && phase_ == Phase::Np && np_.animating(now_)) ||
               (bar_over() && look_due(now_));
    if (lift_)
        return true;
    if (kbd_.active() && page_settled() && !lock_shown_)
        return true;
    if (pending_ && library_due(now_))
        return true;
    bool page = phase_ == Phase::Home || phase_ == Phase::Page || phase_ == Phase::Np;
    if (page && (toast_.moving(now_) || toast_drawn_ != toast_.visible(now_)))
        return true;
    if (nav_on() && phase_ == Phase::Np && (strip_.moving(now_) || strip_drawn_ != strip_.visible(now_)))
        return true;
    if (nav_due(now_))
        return true;
    if (storage_wanted() != storage_ && page_settled())
        return true;
    if (pending_usb_dac_ && over_ == Over::None && !storage_ && page_settled())
        return true;
    if (svc_take_due())
        return true;
    if (usb_dac_leave_ && phase_ == Phase::Page && top() == PageId::UsbDac)
        return true;
    if ((usb_pending_ || update_pending_ || row_return_.kind) && page_settled())
        return true;
    if (apps_free() && apps_errors_.empty() && apps_waiting())
        return true;
    if (wake_.t0 >= 0)
        return true;
    if (saver_.visible(now_))
        return saver_.moving(now_) || saver_.stale(now_, pan) || saver_np_stale(now_) || toast_.moving(now_) ||
               toast_drawn_ != toast_.visible(now_);
    if (lock_shown_)
        return lock_due();
    if (storage_ && page_settled())
        return page_full_ || mount_due(now_, pan);
    if (phase_ == Phase::NpEnter || phase_ == Phase::NpExit || (phase_ == Phase::Np && var_at_ >= 0))
        return true;
    if (lyrics_follow_due() && !np_.touching() && !lyr_art_wait_)
        return true;
    if (phase_ == Phase::Page && top() == PageId::Queue && queue_.stale())
        return true;
    if (pending_lists_ && !pending_ && page_settled())
        return true;
    if (lists_ && hub_.library() && lists_->stamp != hub_.library()->head().paths_stamp && page_settled())
        return true;
    if (phase_ == Phase::Page && top() == PageId::Playlists && playlists_.stale())
        return true;
    if (phase_ == Phase::Page && top() == PageId::Eq && eq_.stale())
        return true;
    if (phase_ == Phase::Page && top() == PageId::Bt && bt_page_.pivot() == BtPage::Eq && bt_page_.eq_pane().stale())
        return true;
    if (phase_ == Phase::Page && top() == PageId::UsbDac && usb_dac_page_.pivot() == UsbDacPage::Eq &&
        usb_dac_page_.eq_pane().stale())
        return true;
    if (favs_ && favs_->rev() != favs_rev_ && page_settled())
        return true;
    if (pled_.rev() != pled_rev_ && page_settled())
        return true;
    if (favs_ && in_stack(PageId::List) && favs_->rev() != list_favs_rev_ && page_settled())
        return true;
    if (phase_ == Phase::Page && top() == PageId::Hub && hub_.lists_stale(player_))
        return true;
    if (phase_ == Phase::Page && top() == PageId::History && history_.stale(marks_, recent_sig()))
        return true;
    if (phase_ == Phase::Page && top() == PageId::Hub && hub_.scan_stale(now_))
        return true;
    if (phase_ == Phase::Page || phase_ == Phase::Np)
        return page_full_ || (phase_ == Phase::Page && press_stale()) || page_animating(top(), now_, pan);
    if (phase_ != Phase::Home || full_ || retry_ || watermark_owed_ || pan_moving_ ||
        (pan_drag_ && pan_.at(now_) != pan_drawn_))
        return true;
    if (home_scroll_.moving() || home_drag_)
        return true;
    bool land = landscape();
    if (qp_front_)
        return front_dirty_ || qp_.animating(now_) || (land && home_press_.stale(now_)) ||
               (qp_stale() && !pan_drag_ && !qp_.pressed());
    if (land && (qp_.animating(now_) || (peek_stale_ && prefs().quickplay)))
        return true;
    if (home_press_.stale(now_) || home_items_.stale(now_))
        return true;
    if (alpha256(peek_alpha(now_)) != peek_drawn_ || ring_alpha(now_) != ring_drawn_ || peek_enter_.end() > drawn_at_)
        return true;
    if ((qp_stale() || (peek_stale_ && qp_.retrying())) && !pan_drag_)
        return true;
    for (const Item& it : items_)
        if (it.alpha.end() > drawn_at_)
            return true;
    return false;
}

Rect App::item_rect(const Item& it, int x64, int base) const
{
    Scope scope(Fit::Std, "home");
    int ip = text_px(role::homeItem.size), sp = text_px(role::homeSubtitle.size);
    int sub_base = base + px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    int x = x64 >> 6;
    int reach = home_glow_reach();
    int w = std::max(it.name_w64 + 64 * reach, to64(tok::homeSubtitleX) + it.sub_w64) >> 6;
    return Rect{x, base - fonts_.ascent(ip) - reach, x + w, sub_base + fonts_.descent(sp)}.grow(3);
}

void App::home_recs(int64_t now, std::vector<Rec>& recs)
{
    Scope scope(Fit::Std, "home");
    recs.assign(items_.size(), Rec{});
    for (size_t i = 0; i < items_.size(); i++) {
        const Item& it = items_[i];
        fx enter = it.enter.at(now);
        fx y = item_baseline((int)i) - home_off();
        fx v = enter;
        Rec& r = recs[i];
        r.x64 = to64(kHome.text_x) + 64 * px(fx_mul(tok::motion_homeEnterShift, kOne - enter));
        r.base = fx_round(to_px(y));
        fx a = home_lit_.on((int)i, now) ? tok::alpha_full : it.alpha.at(now);
        r.a = alpha256(fx_mul(v, a));
        r.v = alpha256(fx_mul(v, role::homeSubtitle.alpha));
        r.r = item_rect(it, r.x64, r.base);
    }
}

void App::draw_home_ring(Canvas& c, int a, fx lit, int ox, int oy)
{
    Scope scope(Fit::Std, "home");
    int size = px(tok::homeRingSize), stroke = px(tok::homeRingStroke);
    int cx = px(tok::homeRingX) - ox, cy = px(tok::homeRingY - home_off()) - oy;
    draw_ring_press(c, glyphs_, size, stroke, cx, cy, lit, a, px(tok::homeRingHalo), px(tok::homeRingHaloSpread),
                    tok::homeRingHaloAlpha);
    draw_centered(c, glyphs_.ring(size, stroke), cx, cy, kWhite, a);
    draw_centered(c, glyphs_.glyph("play", size / 2), cx, cy, kWhite, a);
}

void App::render_home(Canvas& c, int64_t now, const std::vector<Rec>& recs, bool peek, int watermark_a, int64_t press_at,
                      int peek_a, bool ground, int ring_a, Rect walk)
{
    Scope scope(Fit::Std, "home");
    Rect dmg = c.clip();
    if (walk.empty())
        walk = dmg;
    if (ground)
        c.ground(dmg, tok::color_bg);
    int pa = peek_a < 0 ? alpha256(peek_alpha(now)) : peek_a;
    if (peek && prefs().quickplay && landscape()) {
        Rect panel = qp_.panel().intersect(dmg);
        if (!panel.empty()) {
            c.set_clip(panel);
            c.ground(panel, tok::color_bg);
            if (pa > 0) {
                qp_.render(c, now, false, false);
                c.blend(panel, tok::color_bg, 256 - pa);
            }
            c.set_clip(dmg);
        }
    } else if (peek && prefs().quickplay) {
        draw_sprite(c, peek_sprite_, pa);
    }
    if (!fonts_.draw(c, role::watermark.style(), kOsName, to64(kHome.text_x), px(watermark_baseline() - home_off()),
                     kWhite, watermark_a))
        watermark_owed_ = true;
    if (peek && !home_ring_rect(home_off()).intersect(dmg).empty())
        draw_home_ring(c, ring_a < 0 ? ring_alpha(now) : ring_a, home_press_.look(now), 0, 0);
    TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
    int sub_drop = px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    for (size_t i = 0; i < items_.size(); i++) {
        const Rec& r = recs[i];
        if (r.r.intersect(walk).empty())
            continue;
        fx gl = press_at < 0 ? 0 : home_items_.look((int)i, press_at);
        PressGlow* hg = home_glow_.key() == (int)i        ? &home_glow_
                        : home_back_glow_.key() == (int)i ? &home_back_glow_
                                                           : nullptr;
        if (hg && gl == 0 && (hg == &home_back_glow_ || !home_lit_.on((int)i, now))) {
            hg->clear();
            hg = nullptr;
        }
        if (hg)
            hg->level(gl);
        bool ok = press_at < 0 || !hg ||
                  hg->draw(c, fonts_, {{ts, items_[i].name, r.x64, r.base}}, r.r, {}, now);
        ok = fonts_.draw(c, ts, items_[i].name, r.x64, r.base, kWhite, r.a) && ok;
        ok = fonts_.draw(c, ss, items_[i].sub, r.x64 + to64(tok::homeSubtitleX), r.base + sub_drop, kWhite, r.v) && ok;
        if (!ok)
            retry_ = true;
    }
}

Rect App::draw_home(int64_t now, Presenter& p)
{
    Scope scope(Fit::Std, "home");
    if (landscape()) {
        if (!qp_front_ && (qp_.step(now) || qp_.animating(now))) {
            peek_stale_ = true;
            peek_drawn_ = -1;
        }
        if (qp_front_ && home_press_.stale(now))
            menu_stale_ = front_dirty_ = true;
    }
#ifdef FD_ROT
    drawn_at_ = now;
    if (qp_front_) {
        bool moved = qp_.step(now);
        if (!front_dirty_ && !full_ && !moved && !qp_.animating(now))
            return {};
        ensure_sprites(now);
        p.begin_full();
        Canvas c(p.draw_target());
        render_front(c, now, false);
        front_dirty_ = qp_.animating(now);
        full_ = false;
        return kScreen;
    }
    bool fl = home_scroll_.flinging();
    home_scroll_.step(now);
    if (fl)
        home_focus_after_scroll(now);
    if (home_scroll_.pos() != home_drawn_off_)
        menu_stale_ = true;
    ensure_sprites(now);
    int pa = alpha256(peek_alpha(now)), ra = ring_alpha(now);
    std::vector<Rec> recs;
    home_recs(now, recs);
    Rect dmg;
    if (full_ || drawn_.size() != recs.size() || home_scroll_.pos() != home_drawn_off_) {
        dmg = kScreen;
    } else {
        int reach = home_glow_reach();
        for (size_t i = 0; i < recs.size(); i++)
            if (!(recs[i] == drawn_[i]))
                dmg = dmg.unite(recs[i].r.grow(reach)).unite(drawn_[i].r.grow(reach));
        if (pa != peek_drawn_)
            dmg = dmg.unite(projected_bounds(qp_.panel(), qp_projection(0))).unite(home_ring_rect(home_off()));
        if (home_press_.stale(now) || ra != ring_drawn_)
            dmg = dmg.unite(home_ring_rect(home_off()));
        for (size_t i = 0; i < recs.size(); i++)
            if (home_items_.stale((int)i, now))
                dmg = dmg.unite(recs[i].r.grow(reach)).unite(drawn_[i].r.grow(reach));
    }
    if (watermark_owed_)
        dmg = dmg.unite(watermark_rect());
    if (toast_.visible(now) && !dmg.intersect(toast_.rect()).empty())
        dmg = dmg.unite(toast_.rect());
    dmg = dmg.intersect(kScreen);
    retry_ = watermark_owed_ = false;
    ring_drawn_ = ra;
    if (dmg.empty())
        return dmg;
    p.begin_cover(dmg);
    Canvas c(p.draw_target());
    c.set_clip(dmg);
    render_home(c, now, recs, true, alpha256(role::watermark.alpha), now);
    peek_drawn_ = pa;
    if (retry_)
        for (Rec& r : recs)
            r.a = -1;
    drawn_ = recs;
    home_drawn_off_ = home_scroll_.pos();
    full_ = false;
    return dmg;
#else
    drawn_at_ = now;
    Frame& f = home_fr_[home_fi_ ^ 1];
    if (qp_front_) {
        bool moved = qp_.step(now);
        if (!front_dirty_ && !full_ && !moved && !qp_.animating(now))
            return {};
        bool part = !front_dirty_ && !full_ && !moved && !menu_stale_ && !toast_.visible(now);
        ensure_sprites(now);
        front_ops(f, part ? qp_.press_damage() : Rect{});
        tail_ops(f, now);
        FramePrep none;
        FrameShown sh = show_frame(f, home_src_, p, now, none);
        if (sh == FrameShown::Held)
            return {};
        toast_tailed_ = true;
        front_dirty_ = qp_.animating(now) && qp_.press_damage().empty();
        full_ = false;
        return sh == FrameShown::Cpu ? (f.flags & kFrameFull ? kScreen : f.damage) : Rect{};
    }
    bool fl = home_scroll_.flinging();
    home_scroll_.step(now);
    if (fl)
        home_focus_after_scroll(now);
    if (home_scroll_.pos() != home_drawn_off_)
        menu_stale_ = true;
    ensure_sprites(now);
    int pa = alpha256(peek_alpha(now)), ra = ring_alpha(now);
    std::vector<Rec> recs;
    home_recs(now, recs);
    home_ops(f, now, recs, pa, ra);
    tail_ops(f, now);
    Rect dmg = frame_damage(home_fr_[home_fi_], f, home_src_, frame_sc_);
    if (watermark_owed_)
        dmg = dmg.unite(watermark_rect());
    if (toast_.visible(now) && !dmg.intersect(toast_.rect()).empty())
        dmg = dmg.unite(toast_.rect());
    dmg = dmg.intersect(kScreen);
    retry_ = watermark_owed_ = false;
    ring_drawn_ = ra;
    if (dmg.empty())
        return dmg;
    f.damage = dmg;
    struct Prep : FramePrep {
        App& a;
        const Frame& f;
        int64_t now;
        Prep(App& app, const Frame& fr, int64_t t) : a(app), f(fr), now(t) {}
#ifdef FD_BOARD_A105
        int gpu(Presenter& pr) override
        {
            a.gpu_mark(pr);
            a.gpu_home_layers(f, now, true);
            return 1;
        }
#endif
    } prep(*this, f, now);
    FrameShown sh = show_frame(f, home_src_, p, now, prep);
    if (sh == FrameShown::Held)
        return {};
    toast_tailed_ = true;
    home_fi_ ^= 1;
    peek_drawn_ = pa;
    home_retry_ = retry_;
    drawn_ = recs;
    home_drawn_off_ = home_scroll_.pos();
    full_ = false;
    return sh == FrameShown::Cpu ? f.damage : Rect{};
#endif
}

#ifndef FD_ROT
namespace {

constexpr uint16_t kOpPeek = 1, kOpMark = 2, kOpCut = 3, kOpRing = 4, kOpMenu = 5, kOpQp = 6, kOpCutFill = 7,
                   kOpHome = 8, kOpToast = 10, kOpItem = 16;

const Op* op_of(const Frame& f, uint16_t id)
{
    for (int i = 0; i < f.n; i++)
        if (f.ops[i].id == id)
            return &f.ops[i];
    return nullptr;
}

MipForm mip_form(const Op& o) { return o.sample == Sample::Nearest ? MipForm::Nearest : MipForm::Bilinear; }

Sample op_sample(MipForm f) { return f == MipForm::Nearest ? Sample::Nearest : Sample::Linear; }

}

bool App::HomeSrc::layer(uint16_t id, LayerRef& r) const
{
    if (id != kLayerMenu && id != kLayerQp)
        return false;
    if (id == kLayerQp && !app->qp_back())
        return false;
    LayerBuf& l = id == kLayerMenu ? app->layer_[1] : app->qp_layer();
    r.s = l.surface();
    r.mask = mask_of(l);
    r.key = tok::color_bg;
    r.fmt = r.mask ? LayerFmt::Masked : LayerFmt::Opaque;
    return true;
}

bool App::HomeSrc::rects(uint16_t id, const Rect*& out, int& n) const
{
    if (id != kLayerQpCut)
        return false;
    out = app->cut_rects_.data();
    n = (int)app->cut_rects_.size();
    return true;
}

#ifdef FD_BOARD_A105
bool App::HomeSrc::retained(const Op& o, RetainedOps& out) const
{
    const App& a = *app;
    auto quad = [&](uint16_t layer, const GpuLayer& l, Xform xf, int alpha, Rect clip) {
        Op* q = out.add(OpKind::Quad);
        if (!q)
            return false;
        q->layer = layer;
        q->src = l.at;
        q->xf = xf;
        q->a = alpha;
        q->clip = clip;
        q->version = l.ver;
        return true;
    };
    if (o.id == kOpPeek)
        return quad(kLayerPeek, a.gpu_peek_, Xform::at(0, 0), o.a, o.clip);
    if (o.id == kOpQp && o.layer == 0) {
        if (!a.gpu_p_ || a.qp_.animating(a.now_) || a.qp_.pressed() || !a.qp_ready(true) || !a.gpu_rest_held(0))
            return false;
        Op* q = out.add(OpKind::Quad);
        if (!q)
            return false;
        q->layer = kLayerQp;
        q->src = a.qp_.panel();
        q->xf = Xform::of(qp_projection(kOne));
        q->a = 256;
        q->sample = Sample::Nearest;
        q->clip = o.clip;
        q->version = a.gpu_ver_[0];
        return true;
    }
    if (o.id == kOpRing && o.layer == 0)
        return a.gpu_ring_.painted && quad(kLayerHomeRing, a.gpu_ring_, o.xf, o.a, o.clip);
    if (o.id == kOpMark && o.layer == 0) {
        Op* q = out.add(OpKind::Quad);
        if (!q)
            return false;
        q->layer = kLayerHomeMark;
        q->src = a.gpu_mark_r_;
        q->xf = o.xf;
        q->a = o.a;
        q->clip = o.clip;
        q->version = a.mark_ver_;
        return a.gpu_mark_set_;
    }
    if (o.id == kOpToast) {
        if (!a.toast_shown_)
            return true;
        if (!a.gpu_toast_.painted)
            return false;
        const Toast::Look& l = a.toast_look_;
        Op* fl = out.add(OpKind::Fill);
        if (!fl)
            return false;
        fl->src = l.strip;
        fl->rgb = tok::color_black;
        fl->a = l.scrim;
        fl->clip = kNoClip;
        return quad(kLayerToast, a.gpu_toast_, Xform::at(0, fx_int(l.y)), alpha256(l.a), l.clip);
    }
    if (o.id >= kOpItem && o.layer == 0) {
        size_t k = (size_t)(o.id - kOpItem);
        if (k >= 2 * gl::kItems || !a.gpu_items_[k].painted)
            return false;
        const GpuLayer& l = a.gpu_items_[k];
        Xform xf = o.xf;
        xf.x += (fx)l.ox * 1024;
        xf.y += fx_int(l.oy);
        for (int g = 0; g < 2 && k % 2 == 0; g++) {
            const GpuLayer& gw = a.gpu_glow_[g];
            if (gw.painted && gw.zoom > 0 && (size_t)gw.key == k / 2 &&
                !quad((uint16_t)(kLayerGlow + g), gw, xf, alpha256(fx_mul(tok::homeGlowAlpha, gw.zoom)), o.clip))
                return false;
        }
        return quad((uint16_t)(kLayerItem + k), l, xf, o.a, o.clip);
    }
    return false;
}

bool App::GpuSrc::source(const Op& o, GlSrc& s) const
{
    if (owner == &app->move_src_)
        return app->move_source(o, s);
    return owner == &app->home_src_ && app->home_source(o, o.layer, s);
}

bool App::home_source(const Op& o, uint16_t layer, GlSrc& s) const
{
    const App& a = *this;
    if (layer == kLayerMark || layer == kLayerHomeMark) {
        s = a.gpu_mark_[layer == kLayerMark && o.level > 0];
        if (!s.slot) {
            s.slot = gl::Mark;
            s.hold = true;
            return true;
        }
        if (layer == kLayerMark)
            s.y0 += a.mark_shift();
        s.stale = a.gpu_mark_ver_ != a.mark_ver_;
        return true;
    }
    if (const GpuLayer* l = a.gpu_layer(layer)) {
        int role = home_role(layer);
        if (!l->painted || l->over || !a.gpu_p_)
            return false;
        s = GlSrc{(uint32_t)role, 0, 0, l->t.w, l->t.h, l->t.x0, l->t.y0, 1, GlFmt::Premul};
        uint32_t key = gpu_key(layer, *l);
        if (!a.gpu_p_->gpu_held(role, key, l->ver)) {
            s.stale = a.gpu_p_->gpu_whole(role, key);
            s.hold = !s.stale;
        }
        return true;
    }
    int slot = layer == kLayerQp      ? o.level > 0
               : layer == kLayerQpCut ? 0
               : layer == kLayerMenu  ? 2 + (o.level > 0)
               : layer == kLayerPanRing ? 4
                                        : -1;
    if (slot < 0 || a.gpu_tex_[slot].w <= 0)
        return false;
    const GlPanTex& t = a.gpu_tex_[slot];
    s = GlSrc{(uint32_t)slot + 1, 0, 0, t.w, t.h, t.x0, t.y0, t.sw / t.w,
              layer == kLayerQpCut ? GlFmt::Cover : GlFmt::Premul};
    s.hold = a.gpu_rows_[slot] < t.h;
    return true;
}

#ifndef FD_ALSA
bool App::shot_twin_rest() const
{
    const GpuLayer& l = gpu_mv_[0];
    return twin_on_ && leave_rows_ >= kPortraitH && l.painted && l.stamp == twin_stamp() && l.rows >= l.t.h &&
           leave_owed_.empty();
}

void App::shot_home_sub(size_t i, const std::string& s)
{
    if (i >= items_.size())
        return;
    shot_subs_.push_back(std::make_unique<std::string>(s));
    items_[i].sub = shot_subs_.back()->c_str();
    full_ = true;
}

bool App::shot_pan_lowered(GlFrameCmd& c, std::vector<GlPanTex>& tex)
{
    if (!pan_built_ || (!pan_moving_ && !pan_drag_) || shot_pt_ < 0)
        return false;
    int64_t pt = shot_pt_;
    fx t = shot_t_;
    const MipView* views[5] = {&lq_.l0, &lq_.l1, &lm_.l0, &lm_.l1, &lr_.l0};
    tex.assign((size_t)gl::Mark, GlPanTex{});
    for (int s = 0; s < 5; s++) {
        gpu_tex_[s] = GlPanTex{};
        gpu_rows_[s] = 0;
        if (!views[s]->v)
            continue;
        gl_pan_texture(*views[s], true, gpu_tex_[s]);
        uint32_t* d = gpu_tex_[s].px.data();
        if (s == 2 || s == 3)
            gl_pan_clear_rect(*views[s], gpu_hole(s - 2), &d, 1, gpu_tex_[s].w);
        gpu_rows_[s] = gpu_tex_[s].h;
        tex[(size_t)s] = gpu_tex_[s];
    }
    MarkTex mt;
    mark_tex(mt);
    if (mt.v0.r.empty())
        return false;
    GlPanTex& m = tex[(size_t)gl::Mark - 1];
    m.w = mt.src[1].tx + mt.src[1].w;
    m.h = std::max(mt.src[0].h, mt.src[1].h);
    m.px.assign((size_t)m.w * m.h, 0);
    uint32_t* d = m.px.data();
    mark_write(mt, &d, 1, m.w);
    gpu_mark_[0] = mt.src[0];
    gpu_mark_[1] = mt.src[1];
    gpu_mark_ver_ = mark_ver_;
    gpu_mark_set_ = true;
    pan_ops(gpu_fr_, pt, t);
    gpu_src_.owner = &home_src_;
    return gl_lower(gpu_fr_, home_src_, gpu_src_, c) == GlLowered::Ok;
}
#endif

void App::gpu_toast_layer(int64_t now)
{
    toast_shown_ = toast_.look(now, toast_look_);
    if (!toast_shown_)
        return;
    GpuLayer& l = gpu_toast_;
    std::string text = toast_.line(0) + "\n" + toast_.line(1);
    int key = size_large();
    if (l.painted && !l.owed && l.text == text && l.key == key && l.zoom == toast_look_.lit &&
        l.at.y1 == toast_look_.h)
        return;
    if (!l.painted || l.text != text || l.key != key)
        l.gen++;
    if (!gpu_paint(l, gl::Toast, kPortraitW, toast_look_.h))
        return;
    Canvas c(l.px);
    Rect clip{toast_look_.clip.x0, 0, toast_look_.clip.x1, toast_look_.h};
    l.owed = !toast_.text_at(c, fonts_, 0, clip, kOne, toast_look_.lit);
    l.text = text;
    l.key = key;
    l.zoom = toast_look_.lit;
}

void App::gpu_home_layers(const Frame& f, int64_t now, bool live)
{
    Scope scope(Fit::Std, "home");
    TextStyle ts = role::homeItem.style(), ss = role::homeSubtitle.style();
    int sub_drop = px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End)
            continue;
        if (o.id == kOpToast) {
            if (live)
                gpu_toast_layer(now);
        } else if (o.id == kOpPeek) {
            GpuLayer& l = gpu_peek_;
            if ((l.painted && l.key == (int)peek_gen_) || peek_sprite_.px.empty())
                continue;
            Rect r = peek_sprite_.r;
            l.sprite = &peek_sprite_;
            l.at = r;
            l.t = GlPanTex{};
            l.t.w = r.x1 - r.x0 + 2;
            l.t.h = r.y1 - r.y0 + 2;
            l.t.x0 = r.x0 - 1;
            l.t.y0 = r.y0 - 1;
            l.t.sw = l.t.w;
            l.t.sh = l.t.h;
            l.key = (int)peek_gen_;
            gpu_fit(l, gl::Peek);
        } else if (o.id == kOpRing && o.layer == 0) {
            GpuLayer& l = gpu_ring_;
            fx lit = live ? home_press_.look(now) : home_press_.lit(now);
            Rect rr = o.bounds;
            if (l.painted && l.zoom == lit && l.at.x1 == rr.x1 - rr.x0 && l.at.y1 == rr.y1 - rr.y0)
                continue;
            if (!gpu_paint(l, gl::HomeRing, rr.x1 - rr.x0, rr.y1 - rr.y0))
                continue;
            Canvas c(l.px);
            draw_home_ring(c, 256, lit, rr.x0, rr.y0);
            l.zoom = lit;
        } else if (o.id >= kOpItem && o.layer == 0) {
            size_t k = (size_t)(o.id - kOpItem), it = k / 2;
            int part = (int)(k & 1);
            if (k >= 2 * gl::kItems || it >= items_.size())
                continue;
            GpuLayer& l = gpu_items_[k];
            const char* text = part ? items_[it].sub : items_[it].name;
            const Role& rl = part ? role::homeSubtitle : role::homeItem;
            int pen_y = item_pen_y(rl), add = part ? to64(tok::homeSubtitleX) : 0;
            int frac = (to64(tok::homeTextX) + add) & 63;
            if (part == 0)
                gpu_glow_layer((int)it, ts, frac, live, now);
            if (l.painted && !l.owed && l.text == text) {
                if (part == 0 && l.rows >= l.t.h && !l.px.buf.pix.empty()) {
                    l.px = Layer(0, 0);
                    l.v = {};
                }
                continue;
            }
            if (!gpu_paint(l, gl::Item0 + (int)k, kPortraitW, item_layer_h(rl)))
                continue;
            Canvas c(l.px);
            bool ok = fonts_.draw(c, part ? ss : ts, text, item_pad() * 64 + frac, pen_y, kWhite, 256);
            l.text = text;
            l.owed = !ok;
            l.ox = add - frac - item_pad() * 64;
            l.oy = (part ? sub_drop : 0) - pen_y;
            retry_ = retry_ || !ok;
        }
    }
}

void App::gpu_glow_layer(int item, const TextStyle& st, int frac, bool live, int64_t now)
{
    fx lv = live ? home_items_.look(item, now) : home_items_.lit(item, now);
    PressGlow* hg = home_glow_.key() == item ? &home_glow_ : home_back_glow_.key() == item ? &home_back_glow_ : nullptr;
    int gi = -1;
    for (int g = 0; g < 2; g++)
        if (gpu_glow_[g].painted && gpu_glow_[g].key == item)
            gi = g;
    if (!hg || lv <= 0) {
        if (gi >= 0)
            gpu_glow_[gi].zoom = 0;
        return;
    }
    if (gi < 0) {
        int other = hg == &home_glow_ ? home_back_glow_.key() : home_glow_.key();
        gi = gpu_glow_[0].painted && gpu_glow_[0].key == other ? 1 : 0;
    }
    GpuLayer& l = gpu_glow_[gi];
    const char* text = items_[(size_t)item].name;
    int pen_y = item_pen_y(role::homeItem), h = item_layer_h(role::homeItem);
    if (!l.painted || l.owed || l.key != item || l.text != text) {
        if (l.px.buf.w != kPortraitW || l.px.buf.h != h)
            l.px = Layer(kPortraitW, h);
        Canvas c(l.px);
        c.ground(l.px.surface().rect(), tok::color_bg);
        Rect clip = item_rect(items_[(size_t)item], item_pad() * 64 + frac, pen_y);
        bool ok = hg->raster(c, fonts_, {{st, text, item_pad() * 64 + frac, pen_y}}, clip);
        Rect r = hg->rect(clip).intersect(l.px.surface().rect());
        l.sprite = nullptr;
        l.v = mip_view(l.px.surface(), l.px.mask.data(), r, tok::color_bg);
        l.t = gl_pan_geom(l.v);
        l.at = l.v.r;
        gpu_fit(l, gl::Glow0 + gi);
        l.key = item;
        l.text = text;
        l.owed = !ok || r.empty();
        retry_ = retry_ || l.owed;
    }
    l.zoom = l.at.empty() ? 0 : lv;
}

App::GpuTry App::gpu_try(Frame& f, const FrameSources& src, Presenter& p, FramePrep& prep, GlStale& stale)
{
    stale.reset();
    int g = prep.gpu(p);
    if (g == 0 || gpu_bad_)
        return GpuTry::Slot;
    if (&src != &move_src_ || gpu_run_.path != GpuPath::Cpu)
        gpu_uploads(f, src, p, gpu_tick_ - gpu_ahead_used_);
    if (g < 0)
        return GpuTry::Hold;
#ifndef FD_ALSA
    if (shot_force_ > 0) {
        shot_force_--;
        return shot_force_kind_ == 1 ? GpuTry::Cap : shot_force_kind_ == 2 ? GpuTry::Paint : GpuTry::Hold;
    }
#endif
    switch (gl_lower(f, src, gpu_src_, gpu_cmd_, &stale)) {
    case GlLowered::Ok:
        return stale.any() ? GpuTry::Stale : GpuTry::Ok;
    case GlLowered::Hold:
        return GpuTry::Hold;
    case GlLowered::Cap:
        return GpuTry::Cap;
    case GlLowered::Paint:
    case GlLowered::Flatten:
        return GpuTry::Paint;
    case GlLowered::Missing:
        break;
    }
    return GpuTry::Slot;
}

void App::gpu_count(GpuTry r)
{
    switch (r) {
    case GpuTry::Cap:
        gpu_paths_.cap++;
        break;
    case GpuTry::Paint:
        gpu_paths_.paint++;
        break;
    case GpuTry::Gone:
        gpu_paths_.lost++;
        break;
    case GpuTry::Moved:
        gpu_paths_.path++;
        break;
    default:
        gpu_paths_.slot++;
        break;
    }
}

int App::gpu_depth() const { return gpu_run_.path == GpuPath::Gpu ? gl::depth_of(gpu_run_.label) : 1; }

bool App::gpu_land_skip(Presenter& p)
{
    GpuRun& run = gpu_run_;
    if (gpu_p_ != &p || !run.run || !run.post || run.path != GpuPath::Gpu)
        return false;
    GpuLand l = run.land && !run.post_stale ? p.gpu_land(run.post) : GpuLand::Gone;
    gpu_due_ = l == GpuLand::Wait;
    if (gpu_due_)
        return true;
    run.post = 0;
    if (l == GpuLand::Gone) {
        gpu_paths_.paint++;
        return false;
    }
    page_full_ = false;
    return true;
}
#endif

void App::gpu_lost()
{
    gpu_force_ = over_dirty_ = true;
#ifdef FD_BOARD_A105
    if (gpu_run_.path == GpuPath::Gpu) {
        gpu_run_.path = GpuPath::Cpu;
        gpu_run_.lost = true;
        gpu_paths_.path++;
    }
#endif
    full_redraw();
}

App::FrameShown App::show_frame(Frame& f, const FrameSources& src, Presenter& p, int64_t now, FramePrep& prep)
{
#ifdef FD_BOARD_A105
    bool full = false;
    if (gpu_p_ == &p) {
        GpuRun& run = gpu_run_;
        bool quiet = false, next = f.run ? run.run != f.run : run.phase != f.phase;
        if (std::exchange(gpu_rest_, false) || run.seq + 1 != frame_seq_ || next ||
            std::strcmp(run.label, f.label) != 0) {
            run = GpuRun{};
            run.label = f.label;
            run.phase = f.phase;
            run.run = f.run;
            run.at = now;
        }
        run.seq = frame_seq_;
        bool up = !gpu_bad_ && p.gpu_up(), nav = nav_on() && !stack_.empty();
        gpu_src_.owner = &src;
        GlStale stale;
        GpuTry t = !up ? GpuTry::Gone : nav ? GpuTry::Paint : gpu_try(f, src, p, prep, stale);
        gpu_ahead_used_ = 0;
        gpu_framed_ = true;
        bool lowered = t == GpuTry::Ok || t == GpuTry::Stale, post = false;
        if (run.path == GpuPath::None) {
            post = t == GpuTry::Ok;
            if (!post && (t == GpuTry::Hold || t == GpuTry::Stale) && now - run.at < kGpuBeginMs) {
                gpu_paths_.hold++;
                gpu_due_ = true;
                return FrameShown::Held;
            }
            gpu_paths_.begin50 += !post && (t == GpuTry::Hold || t == GpuTry::Stale);
        } else if (run.path == GpuPath::Gpu) {
            post = lowered;
            if (!post && (t == GpuTry::Hold || t == GpuTry::Cap) && ++run.holds < kGpuHolds) {
                gpu_paths_.hold++;
                gpu_due_ = true;
                return FrameShown::Held;
            }
            if (!post) {
                run.path = GpuPath::Cpu;
                run.lost = t == GpuTry::Gone;
                gpu_paths_.path++;
                full = true;
            }
        } else {
            post = t == GpuTry::Ok && !run.lost && !run.moved;
        }
        if (post) {
            GpuPost r = p.gpu_present(gpu_cmd_);
            if (r == GpuPost::Posted) {
                if (run.path == GpuPath::Cpu) {
                    run.moved = true;
                    gpu_paths_.path++;
                }
                run.path = GpuPath::Gpu;
                run.holds = 0;
                run.post = p.gpu_posted_seq();
                run.post_stale = stale.any();
                gl_mark_stale(f, stale);
                gpu_paths_.stale += stale.any();
                gpu_due_ = stale.any();
                gpu_cmd_at_ = now;
                return FrameShown::Gpu;
            }
            if (r == GpuPost::Skip) {
                gpu_due_ = true;
                return FrameShown::Held;
            }
            bool mixed = r == GpuPost::Mixed, kept = mixed || r == GpuPost::Unready;
            t = mixed ? t : r == GpuPost::Unready ? GpuTry::Slot : GpuTry::Gone;
            if (run.path == GpuPath::Gpu) {
                run.lost = !kept;
                gpu_paths_.path++;
                full = true;
            } else if (kept) {
                run.moved = true;
            }
            full = full || kept;
            quiet = quiet || mixed;
            run.path = GpuPath::Cpu;
        }
        if (run.path == GpuPath::None)
            run.path = GpuPath::Cpu;
        else if (!post && t == GpuTry::Ok)
            t = run.lost ? GpuTry::Gone : GpuTry::Moved;
        if (up && !quiet)
            gpu_count(t);
        gpu_due_ = false;
        if (full || p.gpu_after()) {
            f.flags |= kFrameFull;
            f.damage = kScreen;
        }
    }
#endif
    cpu_begin(f, p);
    prep.cpu();
    cpu_draw(f, src, p, now);
    return FrameShown::Cpu;
}

void App::home_ops(Frame& f, int64_t now, const std::vector<Rec>& recs, int pa, int ra)
{
    Scope scope(Fit::Std, "home");
    bool full = full_ || drawn_.size() != recs.size();
    f.reset(tok::color_bg, "home", (int)Phase::Home, (int)Over::None, full ? kFrameFull : 0u);
    fx scroll = to_px(home_off());
    item_ver_.resize(recs.size());
    if (pa != peek_drawn_) {
        peek_ver_++;
        ring_ver_++;
    }
    if (home_press_.stale(now) || ra != ring_drawn_)
        ring_ver_++;
    int lit = home_items_.held() ? home_items_.on.item : -1;
    for (size_t i = 0; i < recs.size(); i++)
        if (home_retry_ || home_items_.stale((int)i, now))
            item_ver_[i]++;
    if (watermark_owed_)
        mark_ver_++;
    bold_drawn_ = lit;
    home_retry_ = false;
    if (Op* o = f.add(OpKind::Quad, kOpPeek)) {
        o->layer = kLayerQp;
        o->src = qp_.panel();
        o->xf = Xform::of(qp_projection(0));
        o->a = pa;
        o->sample = op_sample(pan_form_.qp);
        o->bounds = projected_bounds(qp_.panel(), qp_projection(0));
        o->clip = kNoClip;
        o->version = peek_ver_;
    }
    if (Op* o = f.add(OpKind::Group, kOpHome)) {
        o->xf = Xform::at(0, -scroll);
        o->bounds = kScreen;
        o->clip = kNoClip;
    }
    if (Op* o = f.add(OpKind::Quad, kOpMark)) {
        o->xf = Xform::at(0, fx_int(px(watermark_baseline() - home_off()) - px(watermark_baseline())) + scroll);
        o->bounds = watermark_rect();
        o->clip = kNoClip;
        o->a = alpha256(role::watermark.alpha);
        o->version = mark_ver_;
    }
    if (Op* o = f.add(OpKind::Quad, kOpRing)) {
        o->bounds = home_ring_rect(home_off());
        o->xf = Xform::at(fx_int(o->bounds.x0), fx_int(o->bounds.y0) + scroll);
        o->a = ra;
        o->clip = kNoClip;
        o->version = ring_ver_;
    }
    for (size_t i = 0; i < recs.size(); i++)
        for (int part = 0; part < 2; part++) {
            Op* o = f.add(OpKind::Quad, (uint16_t)(kOpItem + 2 * i + part));
            if (!o)
                break;
            o->xf = Xform::at(recs[i].x64 * 1024, fx_int(recs[i].base) + scroll);
            o->a = part ? recs[i].v : recs[i].a;
            o->bounds = recs[i].r;
            o->clip = kNoClip;
            o->version = item_ver_[i];
        }
    f.add(OpKind::End, 0);
}

void App::home_paint(const Frame& f, Canvas& c, int64_t now)
{
    Scope scope(Fit::Std, "home");
    std::vector<Rec>& recs = paint_recs_;
    recs.assign(items_.size(), Rec{});
    int mark = 0, peek = -1;
    fx gy = 0;
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End)
            continue;
        if (o.id == kOpHome)
            gy = o.xf.y;
        else if (o.id == kOpPeek)
            peek = o.a;
        else if (o.id == kOpMark)
            mark = o.a;
        else if (o.id >= kOpItem) {
            size_t k = (size_t)(o.id - kOpItem) / 2;
            if (k >= recs.size())
                continue;
            Rec& r = recs[k];
            if ((o.id - kOpItem) & 1) {
                r.v = o.a;
            } else {
                r.r = o.bounds;
                r.x64 = o.xf.x / 1024;
                r.base = (o.xf.y + gy) / kOne;
                r.a = o.a;
            }
        }
    }
    render_home(c, now, recs, true, mark, now, peek < 0 ? 0 : peek);
}

void App::front_ops(Frame& f, Rect damage)
{
    Scope scope(Fit::Std, "home");
    Rect ring = projected_bounds(home_ring_rect(home_off()), menu_projection(kOne)).grow(1);
    f.reset(tok::color_bg, "home", (int)Phase::Home, (int)Over::None, kFrameFront | (damage.empty() ? kFrameFull : 0));
    f.damage = damage.empty() ? kScreen : damage.unite(ring).intersect(kScreen);
    if (Op* o = f.add(OpKind::Quad, kOpMenu)) {
        o->layer = kLayerMenu;
        o->src = kScreen;
        o->xf = Xform::of(menu_projection(kOne));
        o->a = alpha256(tok::motion_quickplayAlpha);
        o->sample = op_sample(pan_form_.menu);
        o->level = mip_pick(kScreen, menu_projection(kOne), pan_form_.sw);
        o->bounds = menu_sprite_.r;
    }
    if (Op* o = f.add(OpKind::Quad, kOpRing)) {
        o->layer = kLayerPanRing;
        o->src = home_ring_rect(home_off(), false);
        o->xf = Xform::of(menu_projection(kOne));
        o->a = alpha256(peek_enter_.at(now_));
        o->sample = Sample::Linear;
    }
    Rect rb = projected_bounds(home_ring_rect(home_off(), false), menu_projection(kOne)).intersect(kScreen);
    cut_rects_.clear();
    if (pan_cut_on_ && !rb.empty())
        for (const QpRec& q : qp_.look_ahead(now_, true, false))
            if (Rect d = q.r.intersect(rb); q.shown && !d.empty())
                cut_rects_.push_back(d);
    if (!cut_rects_.empty())
        if (Op* o = f.add(OpKind::Fill, kOpCutFill)) {
            o->layer = kLayerQpCut;
            o->rgb = tok::color_bg;
            o->src = rb;
        }
    if (Op* o = f.add(OpKind::Quad, kOpQp))
        o->bounds = kScreen;
}

void App::pan_prep(int64_t now, fx t)
{
    Scope scope(Fit::Std, "home");
    if (!pan_built_)
        pan_levels();
    pan_press(now);
    pan_watermark(t);
    int lq = mip_pick(qp_.panel(), qp_projection(t), pan_form_.sw);
    int lm = mip_pick(kScreen, menu_projection(t), pan_form_.sw);
    if (lq || qp_band_ >= 0)
        qp_level(lq > 0);
    menu_bands(lm > 0);
}

void App::pan_head(Frame& f)
{
    f.reset(tok::color_bg, "pan", (int)Phase::Home, (int)Over::None, kFrameFull | kFramePan);
}

void App::pan_ops(Frame& f, int64_t now, fx t)
{
    Scope scope(Fit::Std, "home");
    if (t != (pan_front_ ? 0 : kOne))
        pan_moved_ = true;
    pan_head(f);
    fx peek = peek_enter_.at(now);
    int aq = alpha256(fx_mul(kHome.peek_alpha + fx_mul(kOne - kHome.peek_alpha, t), peek));
    int am = alpha256(kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne));
    Rect panel = qp_.panel();
    Projection pq = qp_projection(t), pm = menu_projection(t);
    int lq = mip_pick(panel, pq, pan_form_.sw), lm = mip_pick(kScreen, pm, pan_form_.sw);
    if (Op* o = f.add(OpKind::Quad, kOpMenu)) {
        o->layer = kLayerMenu;
        o->src = menu_ink_;
        o->xf = Xform::of(pm);
        o->a = am;
        o->sample = op_sample(pan_form_.menu);
        o->level = lm;
    }
    if (Op* o = f.add(OpKind::Quad, kOpMark)) {
        o->layer = kLayerMark;
        o->src = watermark_rect();
        o->xf = Xform::of(pm);
        o->a = (mark_alpha(t) * am + 128) >> 8;
        o->sample = op_sample(pan_form_.menu);
        o->level = lm;
    }
    auto ring = [&] {
        if (!pan_ring_on_)
            return;
        if (Op* o = f.add(OpKind::Quad, kOpRing)) {
            o->layer = kLayerPanRing;
            o->rgb = kWhite;
            o->src = home_ring_rect(home_off(), false);
            o->xf = Xform::of(pm);
            o->a = alpha256(peek);
            o->sample = Sample::Linear;
        }
    };
    bool over = !pan_front_ && pan_moved_;
    if (!over) {
        ring();
        Rect rb = projected_bounds(home_ring_rect(home_off(), false), pm).intersect(kScreen);
        cut_rects_.clear();
        if (pan_ring_on_ && pan_cut_on_ && !rb.empty()) {
            if (Op* o = f.add(OpKind::Quad, kOpCut)) {
                o->layer = kLayerQpCut;
                o->rgb = tok::color_bg;
                o->src = panel;
                o->xf = Xform::of(pq);
                o->clip = rb;
                o->sample = op_sample(pan_form_.qp);
            }
            for (Rect r : pan_tiles_) {
                Rect d = projected_bounds(r, pq).grow(-2).intersect(rb);
                if (!d.empty())
                    cut_rects_.push_back(d);
            }
            if (!cut_rects_.empty())
                if (Op* o = f.add(OpKind::Fill, kOpCutFill)) {
                    o->layer = kLayerQpCut;
                    o->rgb = tok::color_bg;
                    o->src = rb;
                }
        }
    }
    if (Op* o = f.add(OpKind::Quad, kOpQp)) {
        o->layer = kLayerQp;
        o->src = panel;
        o->xf = Xform::of(pq);
        o->a = aq;
        o->sample = op_sample(pan_form_.qp);
        o->level = lq;
    }
    if (Op* o = f.add(OpKind::Quad, kOpRing)) {
        o->layer = kLayerPanRing;
        o->src = home_ring_rect(home_off(), false);
        o->xf = Xform::of(pm);
        o->a = alpha256(peek);
        o->sample = Sample::Linear;
    }
}

void App::pan_compose(const Frame& f, const Surface& dst)
{
    Scope scope(Fit::Std, "home");
    const Op* q = op_of(f, kOpQp);
    const Op* m = op_of(f, kOpMenu);
    const Op* r = op_of(f, kOpRing);
    const Op* cq = op_of(f, kOpCut);
    const Op* cf = op_of(f, kOpCutFill);
    if (!q || !m)
        return;
    Projection pq = q->xf.projection(), pm = m->xf.projection();
    auto form = [&](Rect s, const Projection& pr, Rect busy, MipForm fm) {
        bool near = pan_identity(pr) || (pan_moved_ && !pan_tap_small(projected_bounds(s, pr), busy));
        return pan_form_.near_move && near ? MipForm::Nearest : fm;
    };
    Rect qb = pq.scale > 0 ? projected_bounds(q->src, pq).intersect(kScreen) : Rect{};
    MipForm fq = form(q->src, pq, Rect{}, mip_form(*q)), fm = form(kScreen, pm, qb, mip_form(*m));
    {
        prof::Scope pm5(prof::MipMenu);
        MipLayer ink = lm_;
        ink.l0.src = ink.l0.src.intersect(m->src);
        MipLayer cut;
        if (cq) {
            cut.l0 = mip_cover(lq_.l0.m, lq_.l0.stride, lq_.l0.src, tok::color_bg, lq_.l0.blocks);
            cut.l0.r = lq_.l0.r;
            cut.l0.ox = lq_.l0.ox;
            cut.l0.oy = lq_.l0.oy;
        }
        mip_pan(lq_, ink, dst, pq, mip_alpha<LiveF>(q->a), fq, q->level, pm, mip_alpha<LiveF>(m->a), fm, m->level,
                f.ground, mip_sc_, lr_, r ? mip_alpha<LiveF>(r->a) : 0, r && r > q, cut,
                cf ? cut_rects_.data() : nullptr, cf ? (int)cut_rects_.size() : 0);
    }
}

void App::cpu_begin(const Frame& f, Presenter& p)
{
    if (f.phase == (int)Phase::Home && !(f.flags & kFramePan) && (!(f.flags & kFrameFront) || !(f.flags & kFrameFull)))
        p.begin_cover(f.damage);
    else if (!(f.flags & kFrameFull) && !f.damage.empty() && !whole(f.damage))
        p.begin_cover(f.damage);
    else
        p.begin_full();
}

void App::tail_ops(Frame& f, int64_t now)
{
    if (phase_ != Phase::Home || !toast_.visible(now))
        return;
    if (Op* o = f.add(OpKind::Paint, kOpToast)) {
        o->src = toast_.rect();
        o->bounds = toast_.rect();
        o->clip = kNoClip;
    }
}

void App::home_tails(const Frame& f, Presenter& p, Rect clip, int64_t now)
{
    for (int i = 0; i < f.n; i++) {
        if (f.ops[i].kind != OpKind::Paint || f.ops[i].id != kOpToast)
            continue;
        Canvas c(p.draw_target());
        c.set_clip(clip);
        if (!clip.intersect(toast_.rect()).empty())
            toast_.draw(c, fonts_, now);
    }
}

Rect App::cpu_draw(const Frame& f, const FrameSources& src, Presenter& p, int64_t now)
{
    bool home = f.phase == (int)Phase::Home;
    if (home)
        frame_sc_.release();
    if (home && (f.flags & kFramePan)) {
        if constexpr (kPanFront) {
            pan_compose(f, p.warp_target());
            p.present_warp();
        } else {
            pan_compose(f, p.draw_target());
            p.present(kScreen);
        }
        return kScreen;
    }
    if (home && (f.flags & kFrameFront)) {
        const Op* m = op_of(f, kOpMenu);
        Rect d = f.flags & kFrameFull ? kScreen : f.damage;
        {
            Canvas c(p.draw_target());
            c.set_clip(d);
            render_front(c, now, false, m ? m->a : 0);
        }
        home_tails(f, p, d, now);
        return d;
    }
    if (home) {
        {
            Canvas c(p.draw_target());
            c.set_clip(f.damage);
            home_paint(f, c, now);
        }
        home_tails(f, p, f.damage, now);
        return f.damage;
    }
    Canvas c(p.draw_target());
    bool part = !(f.flags & kFrameFull) && !f.damage.empty() && !whole(f.damage);
    if (part)
        c.set_clip(f.damage);
    cpu_ok_ = frame_draw(f, c, src, frame_sc_);
    return part ? f.damage : kScreen;
}

Rect App::cpu_frame(const Frame& f, const FrameSources& src, Presenter& p, int64_t now)
{
    cpu_begin(f, p);
    return cpu_draw(f, src, p, now);
}
#endif

namespace {

constexpr uint16_t kMvLeave = 1, kMvArrive = 2, kMvTail = 3, kMvTile = 4, kMvStrip = 5, kMvPivRow = 6, kMvWord = 8,
                   kMvZoom = 10, kMvLeaveWord = 12, kMvFade = 14, kMvNpRing = 32, kMvNpTicks = 33, kMvNpStatus = 34,
                   kMvHead = 40;

bool mode_on(const char* mode, const char* want) { return std::strcmp(mode, want) == 0; }

fx fx_of64(int x64) { return (fx)((int64_t)x64 * 1024); }

#ifdef FD_BOARD_A105
int word_group(uint16_t id) { return id >= kMvWord && id < kMvFade + 4 ? (id - kMvWord) / 2 : -1; }
#endif

std::string fold_word(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

int gradient_a(int y)
{
    int top = accent_off() ? 0 : alpha256(tok::pageSurface_alphaTop), span = std::max(1, kPortraitH);
    int t = std::clamp(y, 0, span);
    return top + (0 - top) * t / span;
}

}

bool App::MoveSrc::layer(uint16_t id, LayerRef& r) const
{
    const MoveCtx& m = app->mv_;
    if (id == kMvLeave || id == kMvArrive) {
        LayerBuf& b = app->move_buf(id == kMvLeave ? m.leave : m.arrive);
        r.s = b.surface();
        r.mask = (id == kMvLeave ? m.leave_opaque : m.arrive_opaque) ? nullptr : mask_of(b);
        r.key = tok::color_bg;
        r.fmt = r.mask ? LayerFmt::Masked : LayerFmt::Opaque;
#ifdef FD_BOARD_A105
        r.gen = &b == &app->leave_twin_ ? app->leave_gen_
                : &b == &app->layer_[0] ? app->layer0_gen_
                                        : app->content_gen_;
#else
        r.gen = &b == &app->layer_[0] ? app->layer0_gen_ : 0;
#endif
        return true;
    }
    if (id == kMvTail) {
        if (!m.tail_on)
            return false;
        Layer& t = app->mv_.tail;
        r.s = t.surface();
        r.mask = t.mask.data();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Masked;
        r.oy = m.tail_y;
        r.gen = app->tail_gen_;
        return true;
    }
    if (id == kMvPivRow) {
        if (!m.pivrow_on)
            return false;
        Layer& p = app->mv_.pivrow;
        r.s = p.surface();
        r.mask = p.mask.data();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Masked;
        r.oy = m.pivrow_y;
        return true;
    }
    if (id == kMvNpRing) {
        if (!m.np || m.np_ring.empty())
            return false;
        r.s = app->np_ring_.surface();
        r.mask = app->np_ring_.mask.data();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Cover;
        r.ox = m.np_ring.x0;
        r.oy = m.np_ring.y0;
        return true;
    }
    if (id == kMvNpTicks || id == kMvNpStatus) {
        bool ticks = id == kMvNpTicks;
        Rect at = ticks ? m.np_ticks : m.np_status;
        Layer& l = ticks ? app->np_ticks_ : app->np_status_;
        if (!m.np || at.empty() || l.buf.pix.empty())
            return false;
        r.s = l.surface();
        r.mask = l.mask.data();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Masked;
        r.oy = at.y0;
        return true;
    }
    if (id == kMvTile) {
        if (!m.tile_on)
            return false;
        Image& t = app->mv_.tile;
        r.s = Surface{t.mem.data(), t.w, t.w, t.h};
        r.mask = m.tile_mask.data();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Masked;
        return true;
    }
    if (id >= kMvWord && id < kMvLeaveWord + 2) {
        bool zoom = id >= kMvZoom && id < kMvLeaveWord, lw = id >= kMvLeaveWord;
        int k = id - (lw ? kMvLeaveWord : zoom ? kMvZoom : kMvWord);
        int set = lw     ? app->word_find(m.leave_word, m.leave_word_st, m.leave_path)
                  : zoom ? app->word_find(m.zoom, m.zoom_st, m.zoom_path)
                         : app->word_find(m.word, m.word_st, m.morph ? m.morph_path : WordPath{});
        if (set < 0 || !app->words_[(size_t)set].ready)
            return false;
        r.fmt = LayerFmt::Mip;
        r.mip = app->word_view(app->words_[(size_t)set].r[k]);
        return true;
    }
    if (id >= kMvFade && id < kMvFade + 4) {
        const MoveCtx::Fade& f = m.fade[(id - kMvFade) / 2];
        int set = app->word_find(f.text, f.st, f.path);
        if (set < 0 || !app->words_[(size_t)set].ready)
            return false;
        r.fmt = LayerFmt::Mip;
        r.mip = app->word_view(app->words_[(size_t)set].r[(id - kMvFade) % 2]);
        return true;
    }
    return false;
}

bool App::MoveSrc::strip(uint16_t id, int row, uint32_t& rgb, int& a) const
{
    if (id != kMvStrip)
        return false;
    rgb = blend_px(tok::color_bg, accent(), gradient_a(row));
    a = 256;
    return true;
}

bool App::MoveSrc::paint(const Op& o, Canvas& c) const { return app->move_paint(o, c); }

#ifdef FD_BOARD_A105
uint16_t App::move_arrive_id() { return kMvArrive; }

int App::move_role(uint16_t id, MoveKind k) const
{
    if (np_move(k)) {
        if (id == kMvLeave || id == kMvArrive) {
            if (id == kMvLeave ? mv_.leave : mv_.arrive)
                return gl::Np;
            return mv_.np_form == NpForm::Page && !mv_.to_home ? gl::Under : gl::MvB0;
        }
        return id == kMvNpRing ? gl::NpRing : id == kMvNpTicks ? gl::NpTicks : id == kMvNpStatus ? gl::NpStatus : 0;
    }
    if (id == kMvLeave && np_leave_serial_ == move_serial() && np_leave_twin_)
        return gl::Np;
    if (id == kMvLeave || id == kMvArrive)
        return (id == kMvLeave ? mv_.leave : mv_.arrive) ? gl::MvB1 : gl::MvB0;
    if (id >= kMvHead && id < kMvHead + 4)
        return gl::HeadA + (id - kMvHead);
    if (int g = word_group(id); g >= 0)
        return word_role_[g];
    return id == kMvTile     ? gl::Tile
           : id == kMvStrip  ? gl::Strip0
           : id == kMvPivRow ? gl::PivRow
           : id == kMvTail   ? gl::RowTail
                             : 0;
}

void App::gpu_move_bind(const Frame& f, Presenter& p)
{
    MoveKind kind = move_.kind();
    bool t8 = kind == MoveKind::T8, np = np_move(kind);
    if (np_leave_serial_ != move_serial()) {
        np_leave_serial_ = move_serial();
        np_leave_twin_ = !np && mv_.from == PageId::Np && mv_.leave_drawn && !mv_.leave && !mv_.leave_owed &&
                         np_twin_on_ &&
                         np_delta(gl::Np, np_twin_stamp(), leave_twin_.surface(), nullptr, np_twin_.surface(), nullptr,
                                  np_rows_owed_);
    }
    if (!np) {
        if (word_run_ != move_serial()) {
            word_run_ = move_serial();
            std::fill(std::begin(word_role_), std::end(word_role_), 0);
        }
        gpu_words(f);
        if (!mv_.from_home)
            gpu_chrome(0, mv_.from);
        if (!mv_.to_home)
            gpu_chrome(1, mv_.to);
    }
    auto bind = [&](uint16_t layer, OpKind ok) {
        int role = move_role(layer, kind);
        if (!role || (ok != OpKind::Quad && ok != OpKind::Strip) || (role >= gl::WordA && role <= gl::PivL))
            return;
        GpuLayer& l = gpu_mv_[role - gl::MvB0];
        if (role == gl::Strip0) {
            uint32_t stamp = (accent() & 0xFFFFFF) | (accent_off() ? 1u << 24 : 0u);
            if (!l.painted || l.stamp != stamp) {
                l.stamp = stamp;
                l.ver++;
                l.rows = 0;
                l.painted = true;
                l.t.w = 3;
                l.t.h = kPortraitH + 2;
                uint32_t rgb = 0, first = 0;
                int sa = 0;
                bool flat = true;
                for (int y = 0; y < kPortraitH && flat; y++) {
                    move_src_.strip(kMvStrip, y, rgb, sa);
                    first = y ? first : rgb & 0xFFFFFF;
                    flat = (rgb & 0xFFFFFF) == first;
                }
                l.flat = flat ? (int)first : -1;
            }
            GpuWrite w;
            if (l.rows >= l.t.h || !p.gpu_write(role, gpu_key((uint16_t)role, l), l.ver, true, w))
                return;
            for (int j = 0; j < w.n; j++)
                for (int y = 0; y < l.t.h; y++) {
                    uint32_t rgb = blend_px(tok::color_bg, accent(), gradient_a(std::clamp(y - 1, 0, kPortraitH - 1)));
                    std::fill_n(w.px[j] + (size_t)y * w.stride, l.t.w, 0xFF000000u | (rgb & 0xFFFFFF));
                }
            l.rows = l.t.h;
            p.gpu_wrote(role, {0, 0, l.t.w, l.t.h}, true, (int64_t)w.n * l.t.w * l.t.h * 4);
            return;
        }
        uint32_t stamp = tile_gen_;
        l.avail = 1 << 30;
        if (role == gl::Tile) {
            Image& t = mv_.tile;
            l.v = mip_view(Surface{t.mem.data(), t.w, t.w, t.h}, mv_.tile_mask.data(), 0, 0, tok::color_bg);
        } else if (role == gl::PivRow) {
            if (!mv_.pivrow_on || mv_.pivrow.buf.pix.empty()) {
                l.painted = false;
                return;
            }
            Surface ps = mv_.pivrow.surface();
            Rect ink = mv_.pivrow_ink.empty() ? ps.rect() : mv_.pivrow_ink;
            l.v = mip_view(ps, mv_.pivrow.mask.data(), ps.rect(), tok::color_bg);
            l.v.oy = mv_.pivrow_y;
            l.v.r = l.v.src = Rect{ink.x0, mv_.pivrow_y + ink.y0, ink.x1, mv_.pivrow_y + ink.y1};
            stamp = pivrow_gen_;
        } else if (role == gl::RowTail) {
            if (!mv_.tail_on || mv_.tail.buf.pix.empty()) {
                l.painted = false;
                return;
            }
            Surface ts = mv_.tail.surface();
            l.v = mip_view(ts, mv_.tail.mask.data(), ts.rect(), tok::color_bg);
            l.v.oy = mv_.tail_y;
            l.v.r = l.v.src = Rect{0, mv_.tail_y, ts.w, mv_.tail_y + ts.h};
            stamp = tail_gen_;
        } else if (role == gl::NpRing || role == gl::NpTicks || role == gl::NpStatus) {
            bool ring = role == gl::NpRing, ticks = role == gl::NpTicks;
            Layer& s = ring ? np_ring_ : ticks ? np_ticks_ : np_status_;
            Rect at = ring ? mv_.np_ring : ticks ? mv_.np_ticks : mv_.np_status;
            if (s.buf.pix.empty() || at.empty()) {
                l.painted = false;
                return;
            }
            l.v = mip_view(s.surface(), s.mask.data(), ring ? at.x0 : 0, at.y0, tok::color_bg);
            stamp = ring ? ring_gen_ : ticks ? ticks_gen_ : status_gen_;
        } else {
            bool opaque = layer == kMvLeave ? mv_.leave_opaque : mv_.arrive_opaque;
            if (!np) {
                if (role == gl::MvB1)
                    gpu_bind_arrive(l, opaque);
                else if (role == gl::Np)
                    np_twin_bind();
                else
                    gpu_bind_twin(l);
                return;
            }
            bool kept = role == gl::Under && (kind == MoveKind::T7 || np_under_kept_);
            LayerBuf* b = &leave_twin_;
            uint32_t gen = leave_gen_, tag = 0;
            l.band = false;
            if (role == gl::MvB1 || role == gl::Np) {
                b = &content_;
                gen = content_gen_;
                tag = 1;
                if (role == gl::Np && kind == MoveKind::T7) {
                    gen = (uint32_t)move_serial() * 2654435761u ^ (np_.art_fading() ? content_gen_ : 0u);
                    l.avail = mv_.np_whole ? 1 << 30 : kPortraitH * mv_.np_slice / std::max(1, mv_.np_slices) + 1;
                    l.band = true;
                }
            } else if (role == gl::Under || mv_.np) {
                b = &layer_[0];
                gen = kept ? under_gen_ : t8 ? np_t8_gen_ : layer0_gen_;
                tag = kept ? 3 : 2;
                if (t8 && !kept && !mv_.np_whole)
                    l.avail = mv_.np_slice * kPortraitH / std::max(1, mv_.np_slices) + 1;
            }
            l.v = mip_view(b->surface(), opaque ? nullptr : mask_of(*b), kScreen, tok::color_bg);
            if ((role == gl::Np && t8 && np_delta_ok_) || (role == gl::MvB0 && kind == MoveKind::T7 && home_delta_ok_))
                return;
            stamp = gen << 4 | tag << 1 | (opaque ? 1u : 0u);
            if (role == gl::Np && l.painted && l.stamp != stamp)
                log_info("funeos: gl np stamp, frame %llu, content gen %u, rows %d\n",
                         (unsigned long long)frame_seq_, content_gen_, l.rows);
        }
        if (l.painted && l.stamp == stamp)
            return;
        l.sprite = nullptr;
        l.t = gl_pan_geom(l.v);
        l.at = l.v.r;
        l.stamp = stamp;
        gpu_fit(l, role);
    };
    for (int i = 0; i < f.n; i++)
        bind(f.ops[i].layer, f.ops[i].kind);
    if (t8 || (mv_.turn && mv_.home_slice > 0))
        bind(kMvArrive, OpKind::Quad);
    GpuLayer& m = a.gpu_mv_[gl::MvB1 - gl::MvB0];
    if (!later || !m.painted)
        return;
    a.gpu_bind_arrive(m, a.mv_.arrive_opaque);
    if (!m.over && m.rows < std::min(m.t.h, m.avail))
        a.backend_.upload(gl::MvB1, m, slack);
}

namespace {

void np_diff(const Surface& a, const uint8_t* am, const Surface& b, const uint8_t* bm, int boff, Rect rows,
             std::vector<Rect>& out)
{
    int w = kPortraitW, half = w / 2;
    for (int g = rows.y0; g < rows.y1; g += 16) {
        Rect span[2] = {};
        for (int y = g; y < std::min(g + 16, rows.y1); y++) {
            const auto* pa = a.row(y);
            const auto* pb = b.row(y - boff);
            const uint8_t* ma = am ? am + (size_t)y * w : nullptr;
            const uint8_t* mb = bm ? bm + (size_t)(y - boff) * w : nullptr;
            if (std::memcmp(pa, pb, (size_t)w * sizeof *pa) == 0 && (!ma || std::memcmp(ma, mb, (size_t)w) == 0))
                continue;
            for (int k = 0; k < 2; k++) {
                int lo = -1, hi = -1;
                for (int x = k ? half : 0; x < (k ? w : half); x++)
                    if (pa[x] != pb[x] || (ma && ma[x] != mb[x])) {
                        lo = lo < 0 ? x : lo;
                        hi = x + 1;
                    }
                if (lo >= 0)
                    span[k] = span[k].empty() ? Rect{lo, y, hi, y + 1} : span[k].unite(Rect{lo, y, hi, y + 1});
            }
        }
        for (const Rect& r : span)
            if (!r.empty())
                out.push_back(r);
    }
}

int64_t rect_cost(const Rect& r) { return (int64_t)(r.x1 - r.x0 + 2) * (r.y1 - r.y0 + 2) * 4; }

}

bool App::gpu_rects(Presenter& p, int role, GpuLayer& l, const MipView& v, const std::vector<Rect>& rs, int64_t& up)
{
    GpuWrite w;
    if (!p.gpu_write(role, gpu_key((uint16_t)role, l), l.ver, false, w))
        return false;
    Rect all;
    for (Rect r : rs) {
        if (r.x0 <= 0)
            r.x0 = -1;
        if (r.y0 <= 0)
            r.y0 = -1;
        if (r.x1 >= kPortraitW)
            r.x1 = kPortraitW + 1;
        if (r.y1 >= kPortraitH)
            r.y1 = kPortraitH + 1;
        up += gl_pan_write_rect(v, true, r, w.px, w.n, w.stride);
        Rect t{r.x0 + 1, r.y0 + 1, r.x1 + 1, r.y1 + 1};
        all = all.empty() ? t : all.unite(t);
    }
    p.gpu_wrote(role, all, l.rows >= l.t.h, up);
    return true;
}

bool App::np_delta(int role, uint32_t stamp, const Surface& cpu, const uint8_t* cm, Surface twin, uint8_t* tm,
                   std::vector<Rect>& owed)
{
    GpuLayer& l = gpu_mv_[role - gl::MvB0];
    if (!gpu_p_ || !gpu_p_->gpu_up() || gpu_bad_ || !l.painted || l.over || l.stamp != stamp)
        return false;
    std::vector<Rect> rs = owed;
    np_diff(cpu, cm, twin, tm, 0, kScreen, rs);
    if (l.rows < l.t.h)
        rs.push_back(Rect{0, std::max(0, l.rows - 1), kPortraitW, kPortraitH});
    int64_t cost = 0;
    for (const Rect& r : rs)
        cost += rect_cost(r);
    log_info("funeos: gl np delta, role %d, %lld bytes\n", role, (long long)cost);
    if (cost > std::max<int64_t>(gpu_first_tick_, kGpuUpRate * 4))
        return false;
    int64_t up = 0;
    if (!rs.empty()) {
        MipView v = mip_view(cpu, cm, kScreen, tok::color_bg);
        int rows = l.rows;
        l.rows = l.t.h;
        if (!gpu_rects(*gpu_p_, role, l, v, rs, up)) {
            l.rows = rows;
            return false;
        }
    }
    for (Rect r : rs) {
        r = r.intersect(kScreen);
        for (int y = r.y0; y < r.y1; y++) {
            std::copy(cpu.row(y) + r.x0, cpu.row(y) + r.x1, twin.row(y) + r.x0);
            if (cm && tm)
                std::copy(cm + (size_t)y * kPortraitW + r.x0, cm + (size_t)y * kPortraitW + r.x1,
                          tm + (size_t)y * kPortraitW + r.x0);
        }
    }
    owed.clear();
    gpu_paths_.npdelta += (uint32_t)up;
    gpu_ahead_used_ += up;
    gpu_framed_ = true;
    return true;
}

void App::np_twin_bind()
{
    GpuLayer& l = gpu_mv_[gl::Np - gl::MvB0];
    l.v = mip_view(np_twin_.surface(), nullptr, kScreen, tok::color_bg);
    l.avail = 1 << 30;
    l.band = false;
    if (l.painted && l.stamp == np_twin_stamp())
        return;
    np_twin_gen_++;
    np_rows_owed_.clear();
    l.sprite = nullptr;
    l.t = gl_pan_geom(l.v);
    l.at = l.v.r;
    l.stamp = np_twin_stamp();
    gpu_fit(l, gl::Np);
}

void App::np_twin_step(int64_t now, Rect drawn)
{
    if (!gpu_p_ || !gpu_p_->gpu_up() || gpu_bad_ || stack_.empty() || top() != PageId::Np)
        return;
    bool lyr = np_.lyrics_shown();
    if (move_.live() || over_ != Over::None) {
        np_twin_moved_ = true;
        np_twin_owed_ = false;
        return;
    }
    if (np_.in_motion(now) || np_.moving(now) || np_.thumb_fade().fading(now)) {
        if (lyr) {
            np_twin_lyr_ = true;
            np_lyr_at_ = std::max({now, np_.motion_end(now), np_.thumb_fade().wake_at(now)});
        } else {
            np_twin_moved_ = true;
        }
        np_twin_owed_ = false;
        return;
    }
    uint64_t key = np_.content_key(), base = np_.content_key(false);
    bool whole = drawn.x0 <= 0 && drawn.y0 <= 0 && drawn.x1 >= kPortraitW && drawn.y1 >= kPortraitH;
    bool full = !np_twin_on_ || np_twin_moved_ || base != np_twin_base_ || (whole && !lyr);
    Rect part = whole ? Rect{} : Rect{0, drawn.y0, kPortraitW, drawn.y1}.intersect(kScreen);
    Rect rows = full ? kScreen : part;
    if (!full && lyr && (np_twin_lyr_ || key != np_twin_key_ || whole)) {
        Rect band = np_.lyric_band();
        if (whole) {
            Rect parts[NowPlaying::kParts];
            np_.part_rects(parts);
            const Rect& st = parts[NowPlaying::kPartStatus];
            if (!st.empty())
                band = band.unite(Rect{0, st.y0, kPortraitW, st.y1});
        }
        rows = rows.empty() ? band : rows.unite(band);
    }
    np_twin_lyr_ = false;
    if (rows.empty())
        return;
    constexpr int kBand = 160;
    if (np_twin_.pix.empty())
        np_twin_ = Buffer(kPortraitW, kPortraitH);
    Buffer scratch(kPortraitW, std::min(kBand, rows.y1 - rows.y0));
    Surface twin = np_twin_.surface(), band = scratch.surface();
    bool owed = false;
    np_.twin_begin();
    for (int y0 = rows.y0; y0 < rows.y1; y0 += kBand) {
        int y1 = std::min(rows.y1, y0 + kBand);
        for (int y = y0; y < y1; y++)
            std::copy(twin.row(y), twin.row(y) + kPortraitW, band.row(y - y0));
        Rect r{0, y0, kPortraitW, y1};
        Canvas c(twin);
        c.set_bound(r);
        c.set_clip(r);
        owed = !np_.twin_band(c, now, r) || owed;
        if (np_twin_on_)
            np_diff(twin, nullptr, band, nullptr, y0, r, np_rows_owed_);
    }
    np_.twin_end();
    np_twin_key_ = key;
    np_twin_base_ = base;
    np_twin_moved_ = np_twin_owed_ = owed;
    np_twin_on_ = true;
}

bool App::np_twin_upload(Presenter& p)
{
    if (!np_twin_on_)
        return false;
    np_twin_bind();
    GpuLayer& l = gpu_mv_[gl::Np - gl::MvB0];
    int64_t budget = gpu_rest_tick_ - gpu_ahead_used_;
    if (l.rows < l.t.h)
        return gpu_upload(p, gl::Np, (uint16_t)gl::Np, l, budget);
    if (np_rows_owed_.empty())
        return true;
    if (budget <= 0)
        return false;
    std::vector<Rect> take;
    int64_t cost = 0;
    size_t k = 0;
    for (; k < np_rows_owed_.size() && (k == 0 || cost + rect_cost(np_rows_owed_[k]) <= budget); k++) {
        cost += rect_cost(np_rows_owed_[k]);
        take.push_back(np_rows_owed_[k]);
    }
    int64_t up = 0;
    if (!gpu_rects(p, gl::Np, l, l.v, take, up))
        return false;
    np_rows_owed_.erase(np_rows_owed_.begin(), np_rows_owed_.begin() + (long)k);
    return np_rows_owed_.empty();
}

bool App::np_home_ready() const
{
    return gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_ && phase_ == Phase::Home && over_ == Over::None && !pan_moving_ &&
           !pan_drag_ && !off_ && !move_.live() && (!animating(false) || np_down());
}

bool App::np_down() const
{
    if (!qp_front_)
        return false;
    const QpTile* t = qp_.focused();
    return qp_.pressed_tile() && t && t->section == kPlayingSection;
}

bool App::np_warm_stale() const
{
    return !warmed_on_ || leave_gen_ != warmed_gen_ || (!np_down() && np_home_key(now_) != warmed_key_);
}

uint64_t App::np_home_key(int64_t at) const
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(qp_front_);
    mix(qp_gen_);
    mix((uint64_t)qp_.offset());
    mix(peek_gen_);
    mix((uint64_t)alpha256(peek_alpha(at)));
    mix(prefs().quickplay);
    mix((uint64_t)home_scroll_.pos());
    mix((uint64_t)(int64_t)focus_);
    mix((uint64_t)(int64_t)bold_drawn_);
    mix((uint64_t)ring_alpha(at));
    mix(player_ && player_->playing());
    for (const Item& it : items_)
        for (const char* t : {it.name, it.sub}) {
            for (const char* c = t; c && *c; c++)
                mix((unsigned char)*c);
            mix(0x100);
        }
    return h;
}

void App::np_home_step(Presenter& p)
{
    if (!np_home_ready())
        return;
    GpuLayer& l = gpu_mv_[gl::MvB0 - gl::MvB0];
    if (np_warm_stale()) {
        uint64_t key = np_home_key(now_);
        np_home_layer(now_, leave_twin_);
        warmed_key_ = key;
        warmed_gen_ = leave_gen_;
        warmed_on_ = true;
        home_owed_.clear();
    }
    l.v = mip_view(leave_twin_.surface(), mask_of(leave_twin_), kScreen, tok::color_bg);
    l.avail = 1 << 30;
    if (!l.painted || l.stamp != warm_stamp_np()) {
        l.sprite = nullptr;
        l.t = gl_pan_geom(l.v);
        l.at = l.v.r;
        l.stamp = warm_stamp_np();
        gpu_fit(l, gl::MvB0);
        np_rest_step("fit", prof::mono_ns() - f0, 0);
        return;
    }
    int64_t budget = gpu_rest_tick_ - gpu_ahead_used_;
    if (l.rows < l.t.h) {
        uint64_t u0 = backend_.stats().upload;
        int64_t t0 = prof::mono_ns();
        gpu_upload(p, gl::MvB0, (uint16_t)gl::MvB0, l, budget, true);
        np_rest_step("up", prof::mono_ns() - t0, (int64_t)(backend_.stats().upload - u0));
    }
}

bool App::np_home_stale() const
{
#ifndef FD_ROT
    if (phase_ != Phase::Np || qp_front_ || !gpu_p_ || !gpu_p_->gpu_up() || gpu_bad_)
        return false;
    const Frame& f = home_fr_[home_fi_];
    if (f.n == 0 || std::strcmp(f.label, "home") != 0 || (f.flags & kFrameFront))
        return false;
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End || o.id < kOpItem || o.layer != 0)
            continue;
        size_t k = (size_t)(o.id - kOpItem), it = k / 2;
        if (k >= 2 * gl::kItems || it >= items_.size())
            continue;
        const GpuLayer& l = gpu_items_[k];
        if (l.over)
            continue;
        const char* text = (k & 1) ? items_[it].sub : items_[it].name;
        if (!l.painted || l.owed || l.text != text || l.rows < l.t.h)
            return true;
    }
    const GpuLayer& pk = gpu_peek_;
    return !peek_sprite_.px.empty() && !pk.over && (!pk.painted || pk.key != (int)peek_gen_ || pk.rows < pk.t.h);
#else
    return false;
#endif
}

bool App::np_rest_lag() const
{
    if (!gpu_p_ || !gpu_p_->gpu_up() || gpu_bad_ || over_ != Over::None || off_ || move_.live())
        return false;
    const GpuLayer& n = gpu_mv_[gl::Np - gl::MvB0];
    if (phase_ == Phase::Np)
        return (np_twin_on_ && (np_twin_owed_ || (np_twin_lyr_ && now_ >= np_lyr_at_) || n.stamp != np_twin_stamp() ||
                                n.rows < n.t.h || !np_rows_owed_.empty())) ||
               np_home_stale();
    if (!np_home_ready())
        return false;
    const GpuLayer& w = gpu_mv_[0];
    return np_warm_stale() || w.stamp != warm_stamp_np() || w.rows < w.t.h;
}
#endif

#ifdef FD_BOARD_A105
namespace {

constexpr int kTwinBand = 160, kTwinBands = (kPortraitH + kTwinBand - 1) / kTwinBand;
constexpr uint32_t kTwinAll = (1u << kTwinBands) - 1;
constexpr int kTwinRetries = 3;

int floor64(int v) { return v >= 0 ? v / 64 : -((-v + 63) / 64); }

uint64_t text_hash(const char* t)
{
    uint64_t h = 1469598103934665603ull;
    for (; t && *t; t++)
        h = (h ^ (unsigned char)*t) * 1099511628211ull;
    return h;
}

Rect texture_rect(Rect r)
{
    if (r.x0 <= 0)
        r.x0 = -1;
    if (r.y0 <= 0)
        r.y0 = -1;
    if (r.x1 >= kPortraitW)
        r.x1 = kPortraitW + 1;
    if (r.y1 >= kPortraitH)
        r.y1 = kPortraitH + 1;
    return r;
}

}

bool App::MoveSrc::retained(const Op& o, RetainedOps& out) const { return app->move_retained(o, out); }

bool App::move_retained(const Op& o, RetainedOps& out)
{
    if (np_move(move_.kind()))
        return false;
    if (o.kind == OpKind::Paint && o.id == kMoveHome)
        return move_home_ops(out);
    if (o.kind == OpKind::Paint && (o.id == kMoveChrome || o.id == kMoveLeaveChrome))
        return move_chrome_ops(o, out);
    if (o.kind != OpKind::Quad || o.id != kMoveArrive || !mv_.page_image)
        return false;
    if (o.a <= 0)
        return true;
    fx s = o.xf.scale > 0 ? o.xf.scale : kOne;
    Rect d{fx_round(o.xf.x), fx_round(o.xf.y), fx_round(o.xf.x + fx_mul(s, fx_int(kPortraitW))),
           fx_round(o.xf.y + fx_mul(s, fx_int(kPortraitH)))};
    Op* fl = out.add(OpKind::Fill);
    if (!fl)
        return false;
    fl->src = d.intersect(kScreen);
    fl->rgb = o.rgb;
    fl->a = 256;
    fl->clip = o.clip;
    Op* q = out.add(OpKind::Quad);
    if (!q)
        return false;
    *q = o;
    return true;
}

bool App::move_home_ops(RetainedOps& out)
{
    const MoveCtx& m = mv_;
    const PageMove& v = move_;
    int64_t at = m.shown;
    Scope scope(Fit::Std, "home");
    std::vector<Rec>& recs = paint_recs_;
    home_recs(at, recs);
    fx ha = v.at(Part::Home, Prop::A, at), sa = v.at(Part::Sub, Prop::A, at);
    bool word = !m.word.empty() && m.item >= 0;
    auto quad = [&](uint16_t layer, const GpuLayer& l, Xform xf, int a) {
        Op* q = out.add(OpKind::Quad);
        if (!q)
            return false;
        q->layer = (uint16_t)(kLayerMoveHome + layer);
        q->src = l.at;
        q->xf = xf;
        q->a = a;
        q->clip = kNoClip;
        q->version = l.ver;
        return true;
    };
    int peek = alpha256(v.at(Part::Peek, Prop::A, at));
    if (prefs().quickplay && peek > 0 && !peek_sprite_.px.empty()) {
        const GpuLayer& l = gpu_peek_;
        Xform pxf = Xform::at(fx_int(fx_round(v.at(Part::Peek, Prop::X, at))), 0);
        if (!l.painted || l.over || l.key != (int)peek_gen_ || !quad(kLayerPeek, l, pxf, peek))
            return false;
    }
    int wa = alpha256(fx_mul(role::watermark.alpha, ha));
    if (wa > 0) {
        Op* q = gpu_mark_set_ ? out.add(OpKind::Quad) : nullptr;
        if (!q)
            return false;
        q->layer = kLayerMoveHome + kLayerHomeMark;
        q->src = gpu_mark_r_;
        q->xf = Xform::at(0, fx_int(px(watermark_baseline() - home_off()) - px(watermark_baseline())));
        q->a = wa;
        q->clip = kNoClip;
        q->version = mark_ver_;
    }
    int ra = alpha256(fx_mul(tok::alpha_mid, ha));
    Rect rr = home_ring_rect(home_off());
    if (ra > 0) {
        const GpuLayer& l = gpu_ring_;
        if (!l.painted || l.over || l.zoom != home_press_.lit(at) || l.at.x1 != rr.x1 - rr.x0 ||
            l.at.y1 != rr.y1 - rr.y0 || !quad(kLayerHomeRing, l, Xform::at(fx_int(rr.x0), fx_int(rr.y0)), ra))
            return false;
    }
    for (size_t i = 0; i < recs.size(); i++) {
        const Rec& r = recs[i];
        bool sel = word && (int)i == m.item;
        fx a = ha;
        if (sel)
            a = m.to_home ? v.at(Part::Look, Prop::A, at) : (m.start_drawn ? kOne : 0);
        int ia = alpha256(fx_mul(a, items_[i].alpha.at(at)));
        int sv = alpha256(sel && m.to_home ? sa : fx_mul(ha, role::homeSubtitle.alpha));
        for (int part = 0; part < 2; part++) {
            int al = part ? sv : ia;
            if (al <= 0)
                continue;
            size_t k = 2 * i + (size_t)part;
            if (k >= 2 * gl::kItems)
                return false;
            const GpuLayer& l = gpu_items_[k];
            const char* text = part ? items_[i].sub : items_[i].name;
            if (!l.painted || l.over || l.owed || l.text != text)
                return false;
            Xform xf = Xform::at((fx)r.x64 * 1024 + (fx)l.ox * 1024, fx_int(r.base + l.oy));
            if (!quad((uint16_t)(kLayerItem + k), l, xf, al))
                return false;
        }
    }
    return true;
}

bool App::move_chrome_ops(const Op& o, RetainedOps& out)
{
    ChromeLook l;
    Scope scope(page_fit(o.id == kMoveLeaveChrome ? mv_.from : mv_.to), "move");
    Chrome* ch = chrome_look(o, l);
    if (!ch && !l.album)
        return true;
    if (l.row_a > 0)
        return false;
    int side = l.leave ? 0 : 1;
    const MoveChrome& mc = mv_chrome_[side];
    if (!mc.on || mc.id != l.id || (ch && ch->moving(mv_.shown)))
        return false;
    const GpuLayer& hl = gpu_mv_[(side ? gl::HeadA : gl::HeadL) - gl::MvB0];
    const GpuLayer& pl = gpu_mv_[(side ? gl::PivA : gl::PivL) - gl::MvB0];
    auto quad = [&](uint16_t layer, const GpuLayer& g, Rect src, int x, int y, int a) {
        Op* q = out.add(OpKind::Quad);
        if (!q)
            return false;
        q->layer = layer;
        q->src = src;
        q->xf = Xform::at(fx_int(x), fx_int(y));
        q->a = a;
        q->clip = kScreen;
        q->version = g.ver;
        return true;
    };
    if (!l.head.hidden && l.head.alpha > 0 &&
        !quad((uint16_t)(kMvHead + (side ? 0 : 1)), hl, hl.at, 0, 0, alpha256(l.head.alpha)))
        return false;
    if (l.album)
        return true;
    for (size_t i = 0; i < l.piv.size(); i++) {
        const ChromePart& p = l.piv[i];
        if (p.hidden || p.alpha <= 0)
            continue;
        if (i >= mc.label.size())
            return false;
        int dx = floor64(p.dx64);
        Rect r = mc.label[i];
        Rect need{std::max(r.x0, -dx), r.y0, std::min(r.x1, kPortraitW - dx), r.y1};
        if (need.empty())
            continue;
        if (need.x0 < 0 || need.x1 > pl.at.x1)
            return false;
        if (!quad((uint16_t)(kMvHead + (side ? 2 : 3)), pl, need, dx, mc.sy + p.dy, alpha256(p.alpha)))
            return false;
    }
    return true;
}

bool App::gpu_chrome(int side, PageId id)
{
    MoveChrome& mc = mv_chrome_[side];
    bool album = album_header(id);
    Chrome* ch = album ? nullptr : chrome_of(id);
    if (!album && !ch) {
        mc.on = false;
        return false;
    }
    Scope scope(page_fit(id), "move");
    int64_t at = move_.live() ? mv_.shown : now_;
    if (ch && ch->moving(at)) {
        mc.on = false;
        return false;
    }
    uint64_t names = 0;
    for (int i = 0; ch && i < ch->pivots(); i++)
        names = stamp_mix({names, text_hash(ch->name(i))});
    uint64_t key = stamp_mix({(uint64_t)id + 1, (uint64_t)album, ch ? text_hash(ch->word().c_str()) : 0, names,
                              ch ? (uint64_t)ch->active() : 0, ch ? (uint64_t)(int64_t)ch->header_x64() : 0,
                              ch ? (uint64_t)ch->header_alpha() : 0, ch ? (uint64_t)ch->header_style().tcase : 0,
                              ch ? (uint64_t)(int64_t)ch->pressed() : 0, ch ? (uint64_t)ch->lifted() : 0,
                              ch ? (uint64_t)ch->lit(Chrome::kHeader, at) : 0, (uint64_t)std_px(tok::pivotTop),
                              (uint64_t)px(tok::page_pivotBaseline), (uint64_t)role::pivotActive.style().px});
    if (mc.on && mc.key == key && mc.id == id)
        return true;
    mc = MoveChrome{};
    mc.key = key;
    mc.id = id;
    mc.album = album;
    int hrole = side ? gl::HeadA : gl::HeadL, prole = side ? gl::PivA : gl::PivL;
    GpuLayer& hl = gpu_mv_[hrole - gl::MvB0];
    int hh = std_px(tok::pivotTop);
    int budget = fonts_.budget();
    fonts_.begin_frame(-1);
    bool ok = gpu_paint(hl, hrole, kPortraitW, hh);
    if (ok) {
        Canvas c(hl.px);
        if (album) {
            ok = draw_clipped(c, fonts_, role::albumHeader.std_style(), "albums",
                              (std_to_px(tok::page_albumHeaderX) + 512) >> 10, std_px(tok::page_headerBaseline),
                              alpha256(role::albumHeader.alpha), {0, 0, kPortraitW, hh}, {}, tok::color_pageHeader);
        } else {
            ChromePart hidden;
            hidden.hidden = true;
            for (int i = 0; i < ch->pivots(); i++)
                ch->set_pivot_part(i, hidden);
            ok = ch->draw(c, fonts_, at);
            ch->clear_parts();
        }
    }
    if (ok && ch) {
        GpuLayer& pl = gpu_mv_[prole - gl::MvB0];
        int sy = px(tok::pivotTop), sh = gpu_size(prole).h - 2, sw = gpu_size(prole).w - 2;
        ok = gpu_paint(pl, prole, sw, sh);
        if (ok) {
            Canvas c(pl.px);
            ChromePart hidden;
            hidden.hidden = true;
            ch->set_header_part(hidden);
            for (int i = 0; i < ch->pivots(); i++) {
                ChromePart part;
                part.dy = -sy;
                ch->set_pivot_part(i, part);
            }
            ok = ch->draw(c, fonts_, at);
            ch->clear_parts();
            mc.sy = sy;
            for (int i = 0; i < ch->pivots(); i++) {
                const Role& r = i == ch->active() ? role::pivotActive : role::pivotInactive;
                int l64 = 0, r64 = 0;
                fonts_.ink64(r.style(), ch->name(i), l64, r64);
                int x64 = ch->pivot_x64(i);
                Rect lr{floor64(x64 + l64) - 2, 0, -floor64(-(x64 + r64)) + 2, sh};
                if (!mc.label.empty() && lr.x0 < mc.label.back().x1) {
                    int mid = (lr.x0 + mc.label.back().x1) / 2;
                    mc.label.back().x1 = mid;
                    lr.x0 = mid;
                }
                mc.label.push_back(lr);
            }
        }
    }
    fonts_.begin_frame(budget);
    mc.on = ok;
    return ok;
}

uint32_t App::word_img(const WordSet& w, int k, int level, Rect cut)
{
    const WordSet::Raster& r = w.r[k];
    uint64_t s = stamp_mix({w.born, (uint64_t)r.w, (uint64_t)r.h, (uint64_t)k, (uint64_t)level});
    if (!cut.empty())
        s = stamp_mix({s, (uint64_t)cut.x0, (uint64_t)cut.x1});
    return (uint32_t)s | 1u;
}

bool App::word_next(int g, const WordSet& w, int& k, int& level) const
{
    if (g < 0 || g > 2)
        return false;
    Part part = g == 0 ? Part::Word : g == 1 ? Part::Zoom : Part::LeaveWord;
    int64_t end = std::max(move_.end_at(), move_.part_end(part));
    for (int64_t t = mv_.shown + 2; t <= end; t += 2) {
        fx s = move_.at(part, Prop::S, t);
        int nk = s >= kOne / 4 || w.r[1].px == w.r[0].px ? 0 : 1;
        fx rs = nk ? fx_div(fx_mul(s, fx_int(w.r[0].px)), fx_int(std::max(1, w.r[1].px))) : s;
        int nl = rs <= kOne / 2 ? 1 : 0;
        if (nk != k || nl != level) {
            k = nk;
            level = nl;
            return true;
        }
    }
    return false;
}

Rect App::word_cut(int g, const WordSet::Raster& r, int k, int level) const
{
    if (k != 0 || g == 1 || g == 2)
        return {};
    constexpr double kMargin = 4;
    double lo = 1e9, hi = -1e9;
    auto take = [&](fx x, fx s) {
        double sd = (double)s / kOne, xd = (double)x / kOne;
        if (sd < 0.25 || (level ? sd > 33.0 / 64 : sd < 31.0 / 64))
            return;
        lo = std::min(lo, r.pen - (xd + kMargin) / sd);
        hi = std::max(hi, r.pen + (kPortraitW + kMargin - xd) / sd);
    };
    if (g == 0) {
        int64_t end = std::max(move_.end_at(), move_.part_end(Part::Word));
        for (int64_t t = move_.t0();; t = std::min(t + 2, end)) {
            take(move_.at(Part::Word, Prop::X, t), move_.at(Part::Word, Prop::S, t));
            if (t >= end)
                break;
        }
    } else {
        const MoveCtx::Fade& fd = mv_.fade[g - 3];
        take(fd.x, fd.s);
    }
    if (lo > hi)
        return {};
    Rect cut{std::max(0, (int)std::floor(lo) - 2), 0, std::min(r.w, (int)std::ceil(hi) + 2), r.h};
    return cut.x0 < cut.x1 ? cut : Rect{};
}

int App::move_word(uint16_t id, int& k) const
{
    const MoveCtx& m = mv_;
    int g = word_group(id);
    if (g < 0)
        return -1;
    k = (id - kMvWord) % 2;
    int set = g == 0   ? word_find(m.word, m.word_st, m.morph ? m.morph_path : WordPath{})
              : g == 1 ? word_find(m.zoom, m.zoom_st, m.zoom_path)
              : g == 2 ? word_find(m.leave_word, m.leave_word_st, m.leave_path)
                       : word_find(m.fade[g - 3].text, m.fade[g - 3].st, m.fade[g - 3].path);
    return set >= 0 && words_[(size_t)set].ready ? set : -1;
}

void App::gpu_words(const Frame& f)
{
    struct Use {
        int g = -1, set = -1, k = 0, level = 0, role = 0;
        uint32_t img = 0;
        Rect cut;
    };
    Use use[5];
    int n = 0;
    for (int i = 0; i < f.n && n < 5; i++) {
        const Op& o = f.ops[i];
        int g = o.kind == OpKind::Quad ? word_group(o.layer) : -1;
        if (g < 0 || std::any_of(use, use + n, [&](const Use& u) { return u.g == g; }))
            continue;
        Use u;
        u.g = g;
        u.set = move_word(o.layer, u.k);
        u.level = std::clamp(o.level, 0, 1);
        if (u.set >= 0) {
            WordSet::Raster& r = words_[(size_t)u.set].r[u.k];
            const MipLayer* ml = word_view(r);
            if (gl_pan_geom(u.level ? ml->l1 : ml->l0).w > gpu_size(gl::WordA).w)
                u.cut = word_cut(u.g, r, u.k, u.level);
            u.img = word_img(words_[(size_t)u.set], u.k, u.level, u.cut);
        }
        use[n++] = u;
    }
    bool taken[2] = {};
    auto stamp = [&](int role) { return gpu_mv_[role - gl::MvB0].painted ? gpu_mv_[role - gl::MvB0].stamp : 0u; };
    for (int i = 0; i < n; i++)
        for (int r : {gl::WordA, gl::WordB})
            if (use[i].img && !use[i].role && !taken[r - gl::WordA] && stamp(r) == use[i].img) {
                use[i].role = r;
                taken[r - gl::WordA] = true;
            }
    auto bind = [&](int role, const Use& u) {
        GpuLayer& l = gpu_mv_[role - gl::MvB0];
        const MipLayer* ml = word_view(words_[(size_t)u.set].r[u.k]);
        l.v = u.level ? ml->l1 : ml->l0;
        if (!u.cut.empty())
            l.v.r = l.v.r.intersect(u.level ? Rect{u.cut.x0 >> 1, l.v.r.y0, (u.cut.x1 + 1) >> 1, l.v.r.y1}
                                            : Rect{u.cut.x0, l.v.r.y0, u.cut.x1, l.v.r.y1});
        l.opaque = false;
        l.sprite = nullptr;
        l.avail = 1 << 30;
        l.t = gl_pan_geom(l.v);
        int& widest = u.cut.empty() ? word_whole_w_ : word_cut_w_;
        widest = std::max(widest, l.t.w);
        if (!u.cut.empty())
            log_info("funeos: gl word cut %s: level %d, %d of %d px, slot %d\n", words_[(size_t)u.set].text.c_str(),
                     u.level, l.t.w, gl_pan_geom(u.level ? ml->l1 : ml->l0).w, gpu_size(role).w);
        l.at = l.v.r;
        l.stamp = u.img;
        gpu_fit(l, u.role);
    }
    std::fill(std::begin(word_role_), std::end(word_role_), 0);
    for (int i = 0; i < n; i++)
        word_role_[use[i].g] = use[i].role;
}

bool App::gpu_word_put(Presenter& p, int set, int k, uint32_t keep, int64_t& budget)
{
    WordSet::Raster& r = words_[(size_t)set].r[k];
    uint32_t img = word_img(words_[(size_t)set], k, 0);
    int role = 0;
    for (int c : {gl::WordA, gl::WordB})
        if (gpu_mv_[c - gl::MvB0].painted && gpu_mv_[c - gl::MvB0].stamp == img)
            role = c;
    if (!role)
        for (int c : {gl::WordA, gl::WordB})
            if (!role && (!gpu_mv_[c - gl::MvB0].painted || gpu_mv_[c - gl::MvB0].stamp != keep))
                role = c;
    if (!role)
        return false;
    GpuLayer& l = gpu_mv_[role - gl::MvB0];
    if (!l.painted || l.stamp != img) {
        if (gl_pan_geom(word_view(r)->l0).w > gpu_size(role).w)
            return false;
        l.v = word_view(r)->l0;
        l.opaque = false;
        l.sprite = nullptr;
        l.avail = 1 << 30;
        l.t = gl_pan_geom(l.v);
        l.at = l.v.r;
        l.stamp = img;
        gpu_fit(l, role);
    }
    return l.rows >= l.t.h || gpu_upload(p, role, (uint16_t)role, l, budget);
}

void App::gpu_rest_words(Presenter& p, int64_t& budget)
{
    int want[2] = {-1, -1}, n = 0;
    for (size_t i = 0; i < words_.size() && n < 2; i++)
        if (words_[i].ready && row_warm_seq_ && words_[i].move == row_warm_seq_ && press_from_ != PressFrom::None)
            want[n++] = (int)i;
    int best = -1;
    for (size_t i = 0; i < words_.size(); i++)
        if (words_[i].ready && words_[i].resident && (int)i != want[0] &&
            (best < 0 || words_[i].seen > words_[(size_t)best].seen))
            best = (int)i;
    if (n < 2 && best >= 0)
        want[n++] = best;
    for (int i = 0; i < n && budget > 0; i++) {
        int o = want[1 - i];
        uint32_t keep = o >= 0 ? word_img(words_[(size_t)o], 0, 0) : 0;
        gpu_word_put(p, want[i], 0, keep, budget);
    }
}

bool App::move_source(const Op& o, GlSrc& s) const
{
    if (o.layer >= kLayerMoveHome)
        return home_source(o, (uint16_t)(o.layer - kLayerMoveHome), s);
    int role = move_role(o.layer, move_.kind());
    const GpuLayer* l = role ? &gpu_mv_[role - gl::MvB0] : nullptr;
    if (!l || !l->painted || l->over || !gpu_p_)
        return false;
    if (o.kind == OpKind::Strip)
        s = GlSrc{(uint32_t)role, 1, 1, 1, kPortraitH, 0, 0, 1, GlFmt::Opaque};
    else
        s = GlSrc{(uint32_t)role, 0, 0, l->t.w, l->t.h, l->t.x0, l->t.y0, l->t.w > 0 ? l->t.sw / l->t.w : 1,
                  role == gl::NpRing ? GlFmt::Cover : l->opaque ? GlFmt::Opaque : GlFmt::Premul};
    bool pane = role == gl::MvB0 || role == gl::MvB1 || role == gl::Np || role == gl::Under;
    s.move = o.kind == OpKind::Strip ? role == gl::Strip0 : pane;
    if (o.kind == OpKind::Strip)
        s.flat = l->flat;
    else if (pane && !l->opaque)
        s.ink = backend_.ink(role, s.bins);
    uint32_t key = gpu_key((uint16_t)role, *l);
    bool held = gpu_p_->gpu_held(role, key, l->ver) &&
                !(role == gl::MvB0 && !mv_.np && l->stamp == twin_stamp() && !leave_owed_.empty());
    if (!held && (l->band || (role == gl::MvB1 && !mv_.np))) {
        int rows = gpu_p_->gpu_rows(role, key, l->ver);
        if (rows > 0) {
            s.slot |= kGpuBandSrc;
            s.rows = rows;
            held = true;
        }
    }
    s.hold = !held;
    return true;
}

void App::gpu_bind_arrive(GpuLayer& l, bool opaque)
{
    l.v = mip_view(content_.surface(), opaque ? nullptr : mask_of(content_), kScreen, tok::color_bg);
    l.avail = content_rows_ >= kPortraitH ? 1 << 30 : content_rows_ + 1;
    uint32_t stamp = arrive_stamp(opaque);
    if (l.painted && l.stamp == stamp && l.opaque == opaque)
        return;
    l.opaque = opaque;
    l.sprite = nullptr;
    l.t = gl_pan_geom(l.v);
    l.at = l.v.r;
    l.stamp = stamp;
    gpu_fit(l, gl::MvB1);
}

void App::gpu_bind_twin(GpuLayer& l)
{
    bool opaque = move_.live() && mv_.leave_opaque;
    l.v = mip_view(leave_twin_.surface(), opaque ? nullptr : mask_of(leave_twin_), kScreen, tok::color_bg);
    l.avail = leave_rows_ >= kPortraitH ? 1 << 30 : leave_rows_ + 1;
    if (l.painted && l.stamp == twin_stamp() && l.opaque == opaque)
        return;
    l.opaque = opaque;
    l.sprite = nullptr;
    l.t = gl_pan_geom(l.v);
    l.at = l.v.r;
    l.stamp = twin_stamp();
    gpu_fit(l, gl::MvB0);
    leave_owed_.clear();
}

bool App::gpu_put_rects(Presenter& p, int role, GpuLayer& l, std::vector<Rect>& owed, int64_t& budget, bool both)
{
    if (owed.empty())
        return true;
    if (budget <= 0)
        return false;
    int mul = both ? 2 : 1;
    size_t k = 0;
    int64_t cost = 0;
    for (; k < owed.size() && (k == 0 || cost + rect_cost(owed[k]) * mul <= budget); k++)
        cost += rect_cost(owed[k]) * mul;
    GpuWrite w;
    if (!p.gpu_write(role, gpu_key((uint16_t)role, l), l.ver, both, w))
        return false;
    int64_t up = 0;
    Rect all;
    auto put = [&](Rect r) {
        r = texture_rect(r);
        up += gl_pan_write_rect(l.v, !l.opaque, r, w.px, w.n, w.stride);
        Rect t{r.x0 + 1, r.y0 + 1, r.x1 + 1, r.y1 + 1};
        all = all.empty() ? t : all.unite(t);
    };
    for (size_t i = 0; i < k; i++)
        put(owed[i]);
    for (int j = 0; j < w.n; j++)
        if (!w.owed[j].empty())
            put(Rect{w.owed[j].x0 - 1, w.owed[j].y0 - 1, w.owed[j].x1 - 1, w.owed[j].y1 - 1});
    p.gpu_wrote(role, all, l.rows >= l.t.h, up);
    owed.erase(owed.begin(), owed.begin() + (long)k);
    budget -= std::max<int64_t>(up, 1);
    return owed.empty();
}

App::PrepStamp App::twin_key(PageId id)
{
    PrepStamp s = prep_stamp(id);
    s.gen = chrome_gen_;
    return s;
}

void App::twin_before(PageId id, Rect band, bool whole)
{
    band = band.intersect(kScreen);
    twin_delta_ = !whole && twin_on_ && twin_page_ == id && leave_rows_ >= kPortraitH && !band.empty() &&
                  band.y1 - band.y0 <= kTwinBand;
    if (!twin_settle_)
        for (int b = band.y0 / kTwinBand; !band.empty() && b <= (band.y1 - 1) / kTwinBand && b < kTwinBands; b++) {
            twin_owed_bands_ |= 1u << b;
            if (twin_cpath_)
                twin_press_bits_ |= 1u << b;
        }
    if (whole || band.empty())
        twin_owed_bands_ = twin_settle_ ? twin_owed_bands_ : kTwinAll;
    if (twin_delta_) {
        int h = band.y1 - band.y0;
        twin_scratch_ = Buffer(kPortraitW, h);
        Surface twin = leave_twin_.surface(), old = twin_scratch_.surface();
        for (int y = band.y0; y < band.y1; y++)
            std::copy(twin.row(y), twin.row(y) + kPortraitW, old.row(y - band.y0));
        const uint8_t* m = mask_of(leave_twin_);
        if (m)
            twin_scratch_m_.assign(m + (size_t)band.y0 * kPortraitW, m + (size_t)band.y1 * kPortraitW);
        return;
    }
    if (whole) {
        leave_ver_++;
        leave_rows_ = kPortraitH;
        leave_owed_.clear();
    } else if (twin_on_ && twin_page_ == id && leave_rows_ >= kPortraitH) {
        twin_owe(band);
    } else if (!twin_on_ || twin_page_ != id || band.y0 <= 0 || band.y0 > leave_rows_) {
        leave_ver_++;
        leave_rows_ = band.y0 <= 0 ? band.y1 : 0;
        leave_owed_.clear();
    } else {
        leave_rows_ = std::max(leave_rows_, band.y1);
    }
    twin_page_ = id;
    twin_on_ = true;
}

void App::twin_after(Rect band)
{
    if (!twin_delta_)
        return;
    twin_delta_ = false;
    band = band.intersect(kScreen);
    const uint8_t* m = mask_of(leave_twin_);
    std::vector<Rect> rs;
    np_diff(leave_twin_.surface(), m, twin_scratch_.surface(), m ? twin_scratch_m_.data() : nullptr, band.y0, band,
            rs);
    twin_scratch_ = Buffer(0, 0);
    std::vector<uint8_t>().swap(twin_scratch_m_);
    for (const Rect& r : rs)
        twin_owe(r);
}

void App::twin_owe(Rect r)
{
    const GpuLayer& l = gpu_mv_[0];
    if (!l.painted || l.stamp != twin_stamp())
        return;
    r.y1 = std::min(r.y1, l.rows - 1);
    if (r.empty())
        return;
    leave_owed_.push_back(r);
    if (leave_owed_.size() > 64) {
        Rect u = leave_owed_[0];
        for (const Rect& q : leave_owed_)
            u = u.unite(q);
        leave_owed_.assign(1, u);
    }
}

bool App::twin_current(PageId id, bool press)
{
    uint32_t owed = twin_owed_bands_ & (press ? ~twin_press_bits_ : ~0u);
    if (!twin_on_ || twin_page_ != id || leave_rows_ < kPortraitH || owed || twin_glyph_bands_ ||
        !(twin_stamp_ == twin_key(id)))
        return false;
    return press || page_focus(id) == twin_focus_;
}

int App::page_focus(PageId id)
{
    if (id == PageId::Settings)
        return settings_.focus_row();
    ListView* v = list_view(id);
    return v ? v->focus_row() : -1;
}

bool App::twin_ready() const
{
    return gpu_p_ && gpu_p_->gpu_up() && !gpu_bad_ && !off_ && phase_ == Phase::Page && !stack_.empty() &&
           top() != PageId::Np && over_ == Over::None && !move_.live() && press_from_ == PressFrom::None &&
           !touch_down_ && !animating(false);
}

bool App::twin_lag() const
{
    if (!twin_ready())
        return false;
    App& a = const_cast<App&>(*this);
    PageId id = top();
    if (!a.twin_current(id, false))
        return twin_owed_bands_ || !twin_glyph_bands_ || now_ >= twin_retry_at_;
    const GpuLayer& l = gpu_mv_[0];
    return !twin_rest_done_ || l.stamp != twin_stamp() || l.rows < l.t.h || !leave_owed_.empty() ||
           (stack_.size() == 1 && home_layers_stale());
}

void App::twin_step(Presenter& p)
{
    if (!twin_ready())
        return;
    PageId id = top();
    PrepStamp key = twin_key(id);
    int focus = page_focus(id);
    if (!twin_on_ || twin_page_ != id || (leave_rows_ < kPortraitH && !twin_owed_bands_) || !(twin_stamp_ == key) ||
        focus != twin_focus_) {
        twin_owed_bands_ = kTwinAll;
        twin_glyph_bands_ = 0;
        twin_retries_ = 0;
        twin_stamp_ = key;
        twin_focus_ = focus;
    }
    if (!twin_owed_bands_ && twin_glyph_bands_ && now_ >= twin_retry_at_) {
        twin_owed_bands_ = twin_glyph_bands_;
        twin_glyph_bands_ = 0;
        twin_retries_++;
    }
    twin_rest_done_ = false;
    twin_press_bits_ = 0;
    int64_t t0 = prof::mono_ns(), spare = std::max<int64_t>(period_ns_ - frame_ns_, period_ns_ / 4) / 2;
    int hide = mv_.hide_row;
    mv_.hide_row = -1;
    twin_settle_ = true;
    int bands = 0;
    while (twin_owed_bands_ && prof::mono_ns() - t0 < spare) {
        bands++;
        int b = __builtin_ctz(twin_owed_bands_);
        Rect band{0, b * kTwinBand, kPortraitW, std::min(kPortraitH, (b + 1) * kTwinBand)};
        bool owed = false;
        move_render(id, leave_twin_, band, owed, false);
        twin_owed_bands_ &= ~(1u << b);
        if (owed && twin_retries_ < kTwinRetries) {
            twin_glyph_bands_ |= 1u << b;
            twin_retry_at_ = now_ + kQuietMs;
        }
    }
    twin_settle_ = false;
    mv_.hide_row = hide;
    if (bands)
        np_rest_step("twin bands", prof::mono_ns() - t0, bands);
    if (!(twin_key(id) == key))
        twin_owed_bands_ = kTwinAll;
    int64_t budget = gpu_rest_tick_ - gpu_ahead_used_;
    GpuLayer& l = gpu_mv_[0];
    gpu_bind_twin(l);
    uint64_t u0 = backend_.stats().upload;
    int64_t t1 = prof::mono_ns();
    if (l.rows < l.t.h)
        gpu_upload(p, gl::MvB0, (uint16_t)gl::MvB0, l, budget, true);
    else
        gpu_put_rects(p, gl::MvB0, l, leave_owed_, budget, true);
    if (backend_.stats().upload != u0)
        np_rest_step("twin up", prof::mono_ns() - t1, (int64_t)(backend_.stats().upload - u0));
    bool done = !twin_owed_bands_ && !twin_glyph_bands_ && l.rows >= l.t.h && leave_owed_.empty();
    if (done && budget > 0 && gpu_chrome(0, id)) {
        for (int r : {gl::HeadL, gl::PivL}) {
            GpuLayer& c = gpu_mv_[r - gl::MvB0];
            if (c.painted && !c.over && c.rows < c.t.h)
                done = gpu_upload(p, r, (uint16_t)r, c, budget) && done;
        }
    }
    if (done && budget > 0)
        gpu_rest_words(p, budget);
#ifndef FD_ROT
    if (done && budget > 0 && stack_.size() == 1 && home_layers_stale()) {
        const Frame& f = home_fr_[home_fi_];
        int glyphs = fonts_.budget();
        fonts_.begin_frame(-1);
        gpu_home_layers(f, now_, false);
        fonts_.begin_frame(glyphs);
        gpu_uploads(f, home_src_, p, budget);
        done = false;
    }
#endif
    twin_rest_done_ = done;
}

const Frame& App::home_frame() const
{
    const Frame& b = backend_.base();
    return b.n > 0 && std::strcmp(b.label, "home") == 0 && !(b.flags & kFrameFront) ? b : home_base_;
}

bool App::home_layers_stale() const
{
#ifndef FD_ROT
    if (qp_front_)
        return false;
    const Frame& f = home_fr_[home_fi_];
    if (f.n == 0 || std::strcmp(f.label, "home") != 0 || (f.flags & kFrameFront))
        return false;
    for (int i = 0; i < f.n; i++) {
        const Op& o = f.ops[i];
        if (o.kind == OpKind::End || o.id < kOpItem || o.layer != 0)
            continue;
        size_t k = (size_t)(o.id - kOpItem), it = k / 2;
        if (k >= 2 * gl::kItems || it >= items_.size())
            continue;
        const GpuLayer& l = gpu_items_[k];
        if (l.over)
            continue;
        bool part = (k & 1) != 0;
        bool glow = !part && (home_glow_.key() == (int)it || home_back_glow_.key() == (int)it);
        fx gl = glow ? home_items_.lit((int)it, now_) : 0;
        const char* text = part ? items_[it].sub : items_[it].name;
        if (!l.painted || l.text != text || l.rows < l.t.h)
            return true;
        if (gl > 0) {
            const GpuLayer* gw = nullptr;
            for (const GpuLayer& g : gpu_glow_)
                if (g.painted && g.key == (int)it)
                    gw = &g;
            if (!gw || (!gw->at.empty() && (gw->zoom != gl || gw->rows < gw->t.h)))
                return true;
        }
    }
#endif
    return false;
}

Rect App::press_rows(PageId id, int row)
{
    if (row < 0)
        return {};
    Scope scope(page_fit(id), "move");
    int reach = px(tok::pressGlowDilate) + px(tok::pressGlow) + 2;
    if (id == PageId::Settings) {
        if (row >= settings_.row_count())
            return {};
        pos64 t = (pos64)tok::page_contentTop + (pos64)settings_.row_top(row) - settings_.offset();
        return Rect{0, px64(t) - reach, kPortraitW, px64(t + settings_.row_height(row)) + reach}.intersect(kScreen);
    }
    ListView* v = list_view(id);
    if (!v || !v->cell_x.empty() || v->pitch() <= 0)
        return {};
    pos64 t = (pos64)v->top() + (pos64)row * v->pitch() - v->offset();
    return Rect{0, px64(t) - reach, kPortraitW, px64(t + v->pitch()) + reach}.intersect(kScreen);
}

void App::twin_press(PageId id, int row)
{
    twin_bands_.clear();
    twin_next_ = twin_need_ = 0;
    Rect a = press_rows(id, row);
    if (a.empty())
        return;
    Rect b = twin_focus_ >= 0 && twin_focus_ != row ? press_rows(id, twin_focus_) : Rect{};
    auto add = [&](Rect r) {
        for (int k = r.y0 / kTwinBand; !r.empty() && k <= (r.y1 - 1) / kTwinBand && k < kTwinBands; k++)
            if (std::find(twin_bands_.begin(), twin_bands_.end(), k) == twin_bands_.end())
                twin_bands_.push_back(k);
    };
    add(a);
    add(b);
    twin_need_ = twin_bands_.size();
    prep_band_ = -1;
    prep_owed_ = false;
}

void App::gpu_move_prep(PageId target, int item, int64_t now)
{
    (void)item;
    (void)now;
    gprep_on_ = press_from_ != PressFrom::None;
    gprep_to_ = target;
    twin_bands_.clear();
    twin_next_ = twin_need_ = 0;
    if (press_from_ == PressFrom::Page && prep_band_ == 0 && twin_current(prep_page_, true))
        twin_press(prep_page_, prep_row_);
}

void App::gpu_move_cancel(int64_t now)
{
    (void)now;
    gprep_on_ = false;
    twin_bands_.clear();
    twin_next_ = twin_need_ = 0;
}

void App::gpu_prep_up(Presenter& p, int64_t budget)
{
    if (!gprep_on_ || !p.gpu_up() || gpu_bad_ || move_.live() || budget <= 0)
        return;
    uint64_t sent = p.gpu_stats().upload;
    if (press_.on && press_.to == gprep_to_) {
        GpuLayer& l = gpu_mv_[gl::MvB1 - gl::MvB0];
        gpu_bind_arrive(l, !press_.bare);
        if (l.rows < l.t.h)
            gpu_upload(p, gl::MvB1, (uint16_t)gl::MvB1, l, budget);
    }
    if (press_from_ == PressFrom::Page && twin_on_ && twin_page_ == prep_page_ && budget > 0) {
        GpuLayer& l = gpu_mv_[0];
        gpu_bind_twin(l);
        if (l.rows < l.t.h)
            gpu_upload(p, gl::MvB0, (uint16_t)gl::MvB0, l, budget, true);
        else
            gpu_put_rects(p, gl::MvB0, l, leave_owed_, budget, true);
    }
    auto chrome = [&](int side, PageId id) {
        if (budget <= 0 || !gpu_chrome(side, id))
            return;
        int roles[2] = {side ? gl::HeadA : gl::HeadL, side ? gl::PivA : gl::PivL};
        for (int r : roles) {
            GpuLayer& c = gpu_mv_[r - gl::MvB0];
            if (budget > 0 && c.painted && !c.over && c.rows < c.t.h)
                gpu_upload(p, r, (uint16_t)r, c, budget);
        }
    };
    if (press_from_ == PressFrom::Page)
        chrome(0, prep_page_);
    chrome(1, gprep_to_);
    if (budget > 0)
        gpu_rest_words(p, budget);
    gpu_ahead_used_ += (int64_t)(p.gpu_stats().upload - sent);
}
#endif

const uint8_t* App::move_mask(bool arrive) { return mask_of(move_buf(arrive ? mv_.arrive : mv_.leave)); }

bool App::page_gradient(PageId id) const
{
    switch (id) {
    case PageId::Artist:
    case PageId::Album:
    case PageId::AlbumCol:
    case PageId::Np:
    case PageId::SvcArtist:
    case PageId::SvcAlbum:
        return false;
    default:
        return true;
    }
}

Chrome* App::chrome_of(PageId id)
{
    switch (id) {
    case PageId::Queue:
        return const_cast<Chrome*>(&queue_.chrome());
    case PageId::Playlists:
        return const_cast<Chrome*>(&playlists_.chrome());
    case PageId::List:
        return const_cast<Chrome*>(&list_page_.chrome());
    case PageId::Stream:
        return const_cast<Chrome*>(&stream_page_.chrome());
    case PageId::Apps:
        return const_cast<Chrome*>(&apps_page_.chrome());
    case PageId::CompanionPair:
        return const_cast<Chrome*>(&pair_page_.chrome());
    case PageId::SvcLogin:
        return const_cast<Chrome*>(&svc_login_.chrome());
    case PageId::Rescan:
        return &rescan_chrome_;
    default:
        return const_cast<Chrome*>(page_chrome(id));
    }
}

const char* App::header_word(PageId id)
{
    if (album_header(id))
        return "albums";
    const Chrome* ch = chrome_of(id);
    return ch ? ch->word().c_str() : nullptr;
}

TextStyle App::header_style(PageId id) const
{
    if (album_header(id))
        return role::albumHeader.std_style();
    TextStyle s = role::pageHeader.std_style();
    Case c = Case::Mixed;
    Weight w = s.weight;
    if (row_case(id, c, w)) {
        s.tcase = c;
        s.weight = w;
    }
    return s;
}

fx App::header_alpha(PageId id) const
{
    if (album_header(id))
        return role::albumHeader.alpha;
    const Chrome* ch = header_chrome(id);
    return ch ? ch->header_alpha() : role::pageHeader.alpha;
}

void App::header_rest(PageId id, fx& x, fx& y)
{
    Scope scope(page_fit(id), "move");
    if (album_header(id)) {
        x = std_to_px(tok::page_albumHeaderX);
    } else {
        Chrome* ch = chrome_of(id);
        x = ch ? fx_of64(ch->header_x64()) : 0;
    }
    y = fx_int(std_px(tok::page_headerBaseline));
}

int App::home_word(const char* word) const
{
    if (!word)
        return -1;
    for (size_t i = 0; i < items_.size(); i++)
        if (strcmp(items_[i].name, word) == 0)
            return (int)i;
    return -1;
}

int App::word_find(const std::string& text, const TextStyle& st, const WordPath& path) const
{
    int found = -1;
    for (size_t i = 0; i < words_.size(); i++) {
        const WordSet& w = words_[i];
        if (w.text == text && w.st.px == st.px && w.st.weight == st.weight && w.st.track64 == st.track64 &&
            w.st.tcase == st.tcase && (!w.path.on || w.path == path) && (found < 0 || !w.path.on))
            found = (int)i;
    }
    return found;
}

size_t App::word_sets() const { return words_.size(); }

size_t App::word_count(const std::string& text) const
{
    size_t n = 0;
    for (const WordSet& w : words_)
        n += w.text == text;
    return n;
}

size_t App::fade_sets() const
{
    size_t n = 0;
    for (const WordSet& w : words_)
        for (const MoveCtx::Fade& f : mv_.fade)
            n += !w.resident && !f.text.empty() && w.text == f.text && w.st.px == f.st.px;
    return n;
}

size_t App::morph_sets() const
{
    size_t n = 0;
    for (const WordSet& w : words_)
        n += mv_.morph && !w.resident && (w.text == mv_.word || w.text == mv_.leave_word);
    return n;
}

int App::word_width(const std::string& text) const
{
    int w = 0;
    for (const WordSet& s : words_)
        if (s.text == text)
            w = std::max(w, s.r[0].w);
    return w;
}

size_t App::word_area(const std::string& text) const
{
    size_t a = 0;
    for (const WordSet& s : words_)
        if (s.text == text)
            a = std::max(a, (size_t)s.r[0].w * s.r[0].h);
    return a;
}

int App::word_want(const std::string& text, const TextStyle& st, uint32_t move, bool resident, const WordPath& path)
{
    if (text.empty() || !forms_.word_morph)
        return -1;
    bool clip = path.on;
    int i = word_find(text, st, path);
    if (i >= 0) {
        WordSet& w = words_[(size_t)i];
        w.seen = ++word_seen_;
        if (resident) {
            w.resident = true;
        } else {
            w.hold = true;
            if (!w.resident)
                w.move = move;
        }
        return i;
    }
    if (!board::kWordResident) {
        resident = false;
        std::vector<uint32_t> other;
        for (const WordSet& w : words_)
            if (w.move != move)
                other.push_back(w.move);
        for (uint32_t o : other)
            words_free(o);
    }
    if (resident) {
        size_t held = 0;
        for (const WordSet& w : words_)
            held += w.resident;
        while (held >= kWordResidents) {
            size_t old = words_.size();
            for (size_t k = 0; k < words_.size(); k++)
                if (words_[k].resident && !words_[k].move &&
                    (old == words_.size() || words_[k].seen < words_[old].seen))
                    old = k;
            if (old == words_.size())
                break;
            word_drop(words_[old]);
            words_.erase(words_.begin() + (long)old);
            held--;
        }
    }
    WordSet w;
    w.seen = w.born = ++word_seen_;
    w.text = text;
    w.st = st;
    w.move = resident ? 0 : move;
    w.resident = resident;
    std::vector<bool> keep;
    for (int k = 0; k < 2; k++) {
        WordSet::Raster& r = w.r[k];
        r.px = k ? std::max(1, st.px / 4) : st.px;
        TextStyle rs = st;
        rs.px = r.px;
        rs.track64 = k ? st.track64 / 4 : st.track64;
        GlyphRun run = fonts_.run(rs, text, Dir::Auto);
        bool any = false;
        Rect ink;
        if (k == 0)
            keep.assign(run.g.size(), true);
        for (size_t j = 0; j < run.g.size(); j++) {
            const GlyphRun::G& rg = run.g[j];
            WordSet::Glyph g;
            g.face = rg.face;
            g.gid = rg.gid;
            g.x = (rg.x64 + rg.dx64 + 32) >> 6;
            g.y = rg.dy64 >> 6;
            Rect box;
            bool has = fonts_.glyph_box(g.face, r.px, (int)g.gid, box) && !box.empty();
            if (k == 0 && clip && has) {
                auto seen = [&](fx x, fx s) {
                    fx lo = x + fx_mul(fx_int(g.x + box.x0), s), hi = x + fx_mul(fx_int(g.x + box.x1), s);
                    return hi > 0 && lo < fx_int(kPortraitW);
                };
                keep[j] = seen(path.x0, path.s0) || seen(path.x1, path.s1);
                if (!keep[j])
                    w.path = path;
            }
            if (j < keep.size() && !keep[j])
                continue;
            if (!has) {
                g.got = true;
                r.g.push_back(std::move(g));
                continue;
            }
            Rect b{g.x + box.x0, g.y + box.y0, g.x + box.x1, g.y + box.y1};
            ink = any ? ink.unite(b) : b;
            any = true;
            r.g.push_back(std::move(g));
        }
        if (!any)
            return -1;
        r.pen = -ink.x0 + 1;
        r.base = -ink.y0 + 1;
        r.w = ink.x1 - ink.x0 + 2;
        r.h = ink.y1 - ink.y0 + 2;
        if ((size_t)r.w * r.h > kWordArea)
            return -1;
    }
    words_.push_back(std::move(w));
    return (int)words_.size() - 1;
}

bool App::word_build(WordSet& w)
{
    if (w.job) {
        if (!w.job->done.load(std::memory_order_acquire))
            return false;
        for (int k = 0; k < 2; k++)
            w.r[k] = std::move(w.job->r[k]);
        w.job.reset();
        w.ready = true;
        word_builds_++;
        return true;
    }
    bool sync = !fonts_.worker();
    bool all = true;
    for (WordSet::Raster& r : w.r)
        for (WordSet::Glyph& g : r.g) {
            if (g.got)
                continue;
            if (sync) {
                g.r = fonts_.direct(g.face, r.px, (int)g.gid);
                g.got = true;
            } else if (fonts_.take_direct(g.face, r.px, (int)g.gid, g.r)) {
                g.got = true;
            } else {
                fonts_.ask_direct(g.face, r.px, (int)g.gid, 0, w.resident && !w.hold ? Need::Predicted : Need::Hold);
                all = false;
            }
        }
    if (!all)
        return false;
    auto job = std::make_shared<WordSet::Job>();
    for (int k = 0; k < 2; k++)
        job->r[k] = std::move(w.r[k]);
    w.job = job;
    fonts_.post([job] {
        word_compose(job->r);
        job->done.store(true, std::memory_order_release);
    });
    return word_build(w);
}

void App::word_compose(WordSet::Raster* rs)
{
    for (int k = 0; k < 2; k++) {
        WordSet::Raster& r = rs[k];
        r.cov.assign((size_t)r.w * r.h, 0);
        for (const WordSet::Glyph& g : r.g) {
            int x0 = r.pen + g.x + g.r.xoff, y0 = r.base + g.y + g.r.yoff;
            for (int y = 0; y < g.r.h; y++)
                for (int x = 0; x < g.r.w; x++) {
                    int dx = x0 + x, dy = y0 + y;
                    if (dx < 0 || dy < 0 || dx >= r.w || dy >= r.h)
                        continue;
                    int v = g.r.cov[LiveL::index(g.r.w, g.r.h, x, y)];
                    uint8_t& d = r.cov[(size_t)dy * r.w + dx];
                    d = union8(d, (uint8_t)v);
                }
        }
        r.g.clear();
        r.g.shrink_to_fit();
        Rect area{0, 0, r.w, r.h};
        if constexpr (board::kWordColor) {
            r.color = Layer(r.w, r.h);
            Canvas c(r.color);
            c.ground(area, tok::color_bg);
            c.coverage(r.cov.data(), r.w, r.h, 0, 0, kWhite, 256);
            std::vector<uint8_t>().swap(r.cov);
            Surface s = r.color.surface();
            mip_build(s, r.color.mask.data(), area, tok::color_bg, r.l1);
            mip_blocks(s, r.color.mask.data(), area, tok::color_bg, area, r.b0);
        } else {
            mip_build(r.cov.data(), (size_t)r.w, area, kWhite, r.l1);
            mip_blocks(r.cov.data(), (size_t)r.w, area, area, r.b0);
        }
    }
}

void App::row_word_warm(PageId id, int row)
{
    if constexpr (!board::kWordResident || board::kArtAhead)
        return;
    row_warm_up_ = false;
    if (row_warm_seq_) {
        words_free(row_warm_seq_);
        row_warm_seq_ = 0;
    }
    if (row < 0 || !forms_.word_morph)
        return;
    if (id == PageId::Settings) {
        SettingsPage::Key k = settings_.key_at(row);
        if (k != SettingsPage::Key::Eq && k != SettingsPage::Key::EarEq && k != SettingsPage::Key::Wifi)
            return;
    } else if (id != PageId::Playlists && id != PageId::Stream) {
        return;
    }
    std::string text;
    TextStyle st;
    fx x = 0, y = 0, look = kOne;
    if (!row_word(id, row, text, st, x, y, look))
        return;
    PageId to = id == PageId::Playlists ? PageId::List : id == PageId::Stream ? PageId::Service : PageId::Eq;
    TextStyle hs = header_style(to);
    row_warm_seq_ = move_seq_ + 1;
    word_want(text, hs, row_warm_seq_, false);
    words_tick();
}

void App::words_rest(int64_t now)
{
    if (row_warm_seq_ && row_warm_up_ && !(move_.live() && mv_.seq == row_warm_seq_)) {
        words_free(row_warm_seq_);
        row_warm_seq_ = 0;
        row_warm_up_ = false;
    }
    if (board::kWordResident && forms_.word_morph && !move_.live()) {
        PageId hp = PageId::Hub;
        if (phase_ == Phase::Home && !pan_moving_ && !qp_front_ && now - focus_at_ >= kQuietMs &&
            item_page(focus_, hp)) {
            word_want(items_[focus_].name, header_style(hp), 0, true);
        } else if (phase_ == Phase::Page && !stack_.empty()) {
            const char* w = header_word(top());
            fx x = 0, y = 0;
            bool quiet = page_settled() && now - last_input_ >= kQuietMs && warm_left() == 0;
            PageId under = stack_.size() > 1 ? stack_[stack_.size() - 2].id : top();
            MorphSide a, b;
            WordPath path;
            bool pop = quiet && stack_.size() > 1 && morph_pair(top(), under, false, a, b, path);
            bool named = board::kWordNamed;
            if (w && *w) {
                header_rest(top(), x, y);
                bool bounded = home_word(w) >= 0 || album_header(top());
                if (bounded || named)
                    word_want(w, header_style(top()), 0, true, bounded ? WordPath{} : pop ? path : rest_path(x));
            }
            Kind k;
            uint32_t idx;
            if (quiet && hub_page(top()) && hub_at(top()).target(k, idx) && (k == Kind::Artist || k == Kind::Album)) {
                PageId to = k == Kind::Artist ? PageId::Artist : PageId::Album;
                if (const char* hw = header_word(to))
                    word_want(hw, header_style(to), 0, true);
            }
#ifdef FD_BOARD_A105
            if (hub_page(top()) && hub_at(top()).pivot() == hub_at(top()).album_pivot())
                word_want("albums", role::albumHeader.std_style(), 0, true);
#endif
        }
    }
    words_tick();
}

void App::words_tick()
{
    bool resident = false;
    for (WordSet& w : words_)
        if (!w.ready && (w.move || !resident)) {
            resident = resident || !w.move;
            int64_t at = prof::mono_ns();
            word_build(w);
            if (w.move)
                word_ns_ = prof::mono_ns() - at;
        }
}

void App::word_drop(const WordSet& w)
{
    if (!w.ready)
        for (const WordSet::Raster& r : w.r)
            for (const WordSet::Glyph& g : r.g)
                if (!g.got)
                    fonts_.drop_direct(g.face, r.px, (int)g.gid);
}

void App::words_free(uint32_t move)
{
    auto gone = [&](const WordSet& w) {
        if (w.resident || w.move != move)
            return false;
        word_drop(w);
        return true;
    };
    words_.erase(std::remove_if(words_.begin(), words_.end(), gone), words_.end());
    for (WordSet& w : words_)
        if (w.move == move)
            w.move = 0;
}

const MipLayer* App::word_layer(int set, fx s, int& raster)
{
    if (set < 0)
        return nullptr;
    WordSet& w = words_[(size_t)set];
    if (!w.ready)
        return nullptr;
    raster = s >= kOne / 4 || w.r[1].px == w.r[0].px ? 0 : 1;
    return word_view(w.r[raster]);
}

const MipLayer* App::word_view(WordSet::Raster& r)
{
    Rect area{0, 0, r.w, r.h};
    if constexpr (board::kWordColor)
        r.layer = {mip_view(r.color.surface(), r.color.mask.data(), area, tok::color_bg, &r.b0), mip_view(r.l1)};
    else
        r.layer = {mip_cover(r.cov.data(), (size_t)r.w, area, kWhite, &r.b0), mip_view(r.l1)};
    return &r.layer;
}

void App::move_render(PageId id, LayerBuf& b, Rect band, bool& owed, bool whole, bool bare, bool glyphs)
{
#ifdef FD_BOARD_A105
    if (&b == &leave_twin_) {
        leave_gen_++;
        twin_before(id, band, whole);
    } else if (&b == &content_) {
        Rect r = band.intersect(kScreen);
        if (whole || r.y0 <= 0) {
            content_ver_++;
            content_rows_ = whole ? kPortraitH : r.y1;
        } else if (r.y0 <= content_rows_) {
            content_rows_ = std::max(content_rows_, r.y1);
        } else {
            content_ver_++;
            content_rows_ = 0;
        }
    }
#endif
    if (&b == &content_)
        content_gen_++;
    prof::Scope pp(prof::Page);
    if (&b == &layer_[0])
        layer0_gen_++;
    fonts_.begin_frame(whole || glyphs ? -1 : kWarmGlyphs);
    if (!whole && !glyphs)
        fonts_.set_need(Need::Predicted);
    bool o = false;
    uint32_t misses = fonts_.fallback_misses(), deferred = fonts_.deferrals();
    {
        Owed ow(fonts_, o);
        Canvas c = layer_canvas(b);
        c.set_bound(band);
        c.set_clip(band);
        c.set_keyed(true);
        c.ground(band, tok::color_bg);
        bool art = id == PageId::Album && move_.kind() == MoveKind::T3m && mv_.tile_on;
        album_.hide_art(art);
        albcol_hide(id);
        bool prep = !move_.live();
        if (prep && hub_page(id))
            hub_at(id).hide_tile(prep_thumb_);
        if (prep && id == PageId::Artist)
            artist_.hide_tile(prep_thumb_, true);
        if (prep && id == PageId::Album && press_.to == id && press_.hide_art)
            album_.hide_art(true);
        hide_row_word(id, id == mv_.hide_page ? mv_.hide_row : -1);
        if (prep && hub_page(id))
            hub_at(id).pane().set_glow_off(true);
        render_page(id, c, now_, bare, false, false);
        if (prep && hub_page(id))
            hub_at(id).pane().set_glow_off(false);
        hide_row_word(id, -1);
        if (prep && hub_page(id))
            hub_at(id).hide_tile(kNone);
        if (prep && id == PageId::Artist)
            artist_.hide_tile(kNone);
        album_.hide_art(false);
    }
    fonts_.set_need(Need::Visible);
    fonts_.begin_frame(kGlyphCap);
    owed = owed || o || (!whole && (fonts_.fallback_misses() != misses || fonts_.deferrals() != deferred));
#ifdef FD_BOARD_A105
    if (&b == &leave_twin_)
        twin_after(band);
#endif
    move_table(b, was, band);
}

namespace {

bool rect_inside(const Rect& r, const Rect& h) { return h.x0 <= r.x0 && h.y0 <= r.y0 && h.x1 >= r.x1 && h.y1 >= r.y1; }

bool held_in(const Rect& r, const HeldRows& list)
{
    return std::any_of(list.begin(), list.end(), [&](const Rect& h) { return rect_inside(r, h); });
}

}

void App::move_leave()
{
    mv_.leave_owed = false;
    mv_.leave_stamp = warm_stamp();
    mv_.leave_drawn = false;
    bool ok = prep_ok_, edge = prep_edge_, still = edge_up_;
    int band = prep_band_;
    uint32_t thumb = prep_thumb_;
    int hide = prep_hide_;
    prep_ok_ = false;
    prep_band_ = -1;
    prep_thumb_ = kNone;
    prep_hide_ = -1;
    prep_edge_ = edge_up_ = false;
    HeldRows held = std::move(edge_held_), skip = std::move(edge_skip_);
    edge_held_.clear();
    edge_skip_.clear();
    if (mv_.from_home || mv_.np)
        return;
    bool seen = move_.reversed() || move_.at(Part::Leave, Prop::A, move_.t0()) > 0;
    for (const Leg& l : move_.legs())
        seen = seen || (l.part == Part::Leave && l.prop == Prop::A &&
                         (l.to > 0 || (l.from > 0 && (l.delay > 0 || l.dur > 0))));
    if (!seen) {
        leave_tiles(mv_.from);
        return;
    }
    mv_.leave_drawn = true;
    bool kept = (edge ? still && !prep_owed_ && (ok || band > 0) : ok) && !move_.reversed() &&
                (!mv_.tile_on || mv_.thumb) && thumb == (mv_.thumb ? mv_.tile_album : kNone) &&
                (mv_.hide_page == mv_.from ? mv_.hide_row : -1) == hide && mv_.leave == 0 &&
                prep_ == prep_stamp(mv_.from);
    if (edge)
        edge_kept_ = !kept ? 0 : ok ? 1 : 2;
    if (kept && edge && !ok) {
        move_render(mv_.from, move_buf(mv_.leave), Rect{0, band, kPortraitW, kPortraitH}, prep_owed_, false, true,
                    true);
        pop_rows_ += kPortraitH - band;
    }
    if (kept && edge) {
        HeldRows fix = skip;
        Rect done{0, 0, kPortraitW, ok ? kPortraitH : band};
        for (const Rect& r : held)
            if (!r.intersect(done).empty())
                fix.push_back(r.intersect(done));
        if (edge_fade_moved_ || edge_fade_ != thumb_key(mv_.from)) {
            Scope scope(page_fit(mv_.from), "move");
            int x0 = std::clamp(px(canvas_w() - tok::scrollbar_width), 0, kPortraitW);
            fix.push_back(Rect{x0, 0, kPortraitW, kPortraitH});
        }
        for (size_t i = 0; i < fix.size(); i++) {
            const Rect& r = fix[i];
            bool inside = false;
            for (size_t j = 0; j < fix.size() && !inside; j++)
                inside = j != i && rect_inside(r, fix[j]) && (!rect_inside(fix[j], r) || j < i);
            if (inside)
                continue;
            move_render(mv_.from, move_buf(mv_.leave), r, prep_owed_, false, true, true);
            if (r.x0 == 0 && r.x1 == kPortraitW)
                pop_rows_ += (uint32_t)(r.y1 - r.y0);
        }
    }
    kept = leave_twin_kept(mv_.from, !kept && !move_.reversed() && mv_.leave == 0 && (!mv_.tile_on || mv_.thumb),
                           hide, thumb) ||
           kept;
    if (kept) {
        mv_.prepared = true;
        mv_.leave_owed = prep_owed_;
        leave_tiles(mv_.from);
        return;
    }
#ifdef FD_BOARD_A105
    int64_t r0 = prof::mono_ns();
#endif
    move_render(mv_.from, move_buf(mv_.leave), kScreen, mv_.leave_owed, true);
#ifdef FD_BOARD_A105
    up_probe(move_buf(mv_.leave), prof::mono_ns() - r0, false);
#endif
    pop_rows_ += kPortraitH;
    move_renders_++;
    if (!move_.reversed())
        leave_tiles(mv_.from);
}

bool App::leave_twin_kept(PageId id, bool fit, int hide, uint32_t thumb)
{
#ifdef FD_BOARD_A105
    bool kept = false, press = prep_row_ >= 0 && prep_page_ == id;
    int mrow = mv_.hide_page == id ? mv_.hide_row : -1, row = press ? prep_row_ : mrow;
    bool fits = press ? mrow == hide && thumb == (mv_.thumb ? mv_.tile_album : kNone) : thumb == kNone;
    if (fit && fits && twin_current(id, press)) {
        if (row >= 0) {
            twin_press(id, row);
            kept = twin_need_ > 0;
            twin_cpath_ = true;
            for (size_t i = 0; kept && i < twin_need_; i++) {
                int b = twin_bands_[i];
                bool owed = false;
                move_render(id, leave_twin_,
                            Rect{0, b * kTwinBand, kPortraitW, std::min(kPortraitH, (b + 1) * kTwinBand)}, owed, false);
                prep_owed_ = prep_owed_ || owed;
            }
            twin_cpath_ = false;
            twin_bands_.clear();
            twin_next_ = twin_need_ = 0;
        } else {
            prep_owed_ = false;
            kept = true;
        }
    }
    prep_row_ = -1;
    return kept;
#else
    (void)id;
    (void)fit;
    (void)hide;
    (void)thumb;
    return false;
#endif
}

pos64 App::page_scroll(PageId id)
{
    if (id == PageId::Settings)
        return settings_.scroll().pos();
    ListView* v = list_view(id);
    return v ? v->offset() : 0;
}

App::PrepStamp App::prep_stamp(PageId id)
{
    PrepStamp s;
    s.warm = warm_stamp();
    s.page = id;
    s.scroll = page_scroll(id);
    ListView* v = id == PageId::Settings ? nullptr : list_view(id);
    s.rev = prefs_rev_ + (v ? v->gen() : 0) + (id == PageId::Settings ? settings_.info_rev() : 0) +
            (id == PageId::Playlists || id == PageId::List ? pled_.rev() : 0);
    if (id == PageId::Bt)
        s.rev += (uint32_t)bt_page_.pane_stamp();
    else if (id == PageId::Wifi)
        s.rev += (uint32_t)wifi_page_.pane_stamp();
    else if (id == PageId::UsbDac)
        s.rev += (uint32_t)usb_dac_page_.pane_stamp();
#ifdef FD_BOARD_A105
    s.gen = leave_gen_ + chrome_gen_;
#else
    s.gen = layer0_gen_;
#endif
    s.lib = lib_seq_;
    s.role = (int)bt_.role;
    s.eq = eq_output();
    return s;
}

int App::thumb_key(PageId id) const
{
    const ThumbFade* f = page_fade(id);
    return f ? alpha256(fx_mul(tok::scrollbar_alpha, f->at(now_))) : 0;
}

void App::move_prepare(int item, int row, int64_t now)
{
    press_drop(false);
    prep_ok_ = false;
    prep_band_ = -1;
    prep_thumb_ = kNone;
    prep_hide_ = -1;
    press_from_ = PressFrom::None;
    press_zoom_ = -1;
#ifdef FD_BOARD_A105
    prep_row_ = -1;
#endif
    if (move_.live() || over_ != Over::None)
        return;
    table_room();
    PageId to = PageId::Hub;
    if (phase_ == Phase::Home) {
        if (!item_page(item, to))
            return;
        press_from_ = PressFrom::Home;
        if constexpr (!board::kWordResident) {
            if (forms_.word_morph) {
                if (row_warm_seq_)
                    words_free(row_warm_seq_);
                row_warm_seq_ = move_seq_ + 1;
                row_warm_up_ = false;
                word_want(items_[(size_t)item].name, header_style(to), row_warm_seq_, false);
                words_tick();
                press_zoom_ = item;
                press_zoom_at_ = now;
            }
        }
        if constexpr (board::kPressArrive) {
            item_open(to, now);
            press_arm(to, item, true);
        }
        gpu_move_prep(to, item, now);
        return;
    }
    if (phase_ != Phase::Page || stack_.empty() || row < 0)
        return;
    PageId id = top();
    prep_page_ = id;
    mv_.hide_row = -1;
    std::shared_ptr<const Snapshot> lib = hub_.library();
    std::string text;
    TextStyle hs;
    bool lift = true, leave = true;
    int key = row;
    if (id == PageId::Artist || id == PageId::AlbumCol) {
        uint32_t a = id == PageId::Artist ? artist_.album_at(row) : albcol_.album_at(row);
        if (a == kNone || !lib || a >= lib->albums())
            return;
        to = PageId::Album;
        key = (int)a;
        bool cover = has_cover(a);
        leave = id == PageId::Artist && !cover;
        lift = false;
        text = "albums";
        hs = role::albumHeader.std_style();
        if constexpr (board::kPressArrive)
            if (!in_stack(to)) {
                album_.open(lib, a, player_, now);
                press_arm(to, key, id != PageId::Artist || cover);
                press_.hide_art = id == PageId::AlbumCol || cover;
            }
    } else if (id == PageId::Settings) {
        SettingsPage::Key k = settings_.key_at(row);
        bool rescan = k == SettingsPage::Key::Rescan && card_mounted();
        bool pair = k == SettingsPage::Key::CompanionPair && !headset_streams();
        bool eq = k == SettingsPage::Key::Eq || k == SettingsPage::Key::EarEq;
        if (!eq && k != SettingsPage::Key::Wifi && !rescan && !pair)
            return;
        to = rescan ? PageId::Rescan : pair ? PageId::CompanionPair : eq ? PageId::Eq : PageId::Wifi;
        key = (int)k;
        hs = header_style(to);
        TextStyle st;
        fx x = 0, y = 0, look = kOne;
        const char* hw = header_word(to);
        if ((rescan || pair) && hw)
            text = hw;
        else if (!row_word(id, row, text, st, x, y, look))
            text.clear();
        if constexpr (board::kPressArrive)
            if (!in_stack(to)) {
                if (to == PageId::Wifi) {
                    wifi_page_.open(now, false);
                } else if (to == PageId::Eq) {
                    eq_.open(&eqs_, eq_output(), now, k == SettingsPage::Key::EarEq);
                } else if (to == PageId::Rescan) {
                    rescan_band_ = BusyBand{};
                    rescan_drawn_ = false;
                } else {
                    pair_page_.open(now, false);
                }
                press_arm(to, key, true);
            }
    } else if (id == PageId::Stream || id == PageId::Apps) {
        std::string sid;
        if (id == PageId::Stream && row < (int)stream_page_.rows().size()) {
            sid = stream_page_.rows()[(size_t)row].id;
        } else if (id == PageId::Apps && row < (int)apps_page_.rows().size()) {
            const AppsRow& r = apps_page_.rows()[(size_t)row];
            if (r.installed && !r.installing && r.fits && r.word != "stopped" && r.pages && prefs().streaming)
                sid = r.id;
        }
        const SvcView* v = sid.empty() ? nullptr : svc_view(sid);
        if (!v || svc_gone(sid))
            return;
        to = v->signed_in == 0 ? PageId::SvcLogin : PageId::Service;
        key = svc_key(sid);
        text = v->name.empty() ? v->id : v->name;
        hs = header_style(to);
        if constexpr (board::kPressArrive)
            if (!in_stack(to)) {
                if (to == PageId::SvcLogin)
                    svc_login_.open(*v, now, false, false);
                else
                    svc_page_.open_hub(*v, now, radio_possible());
                press_arm(to, key, true);
            }
    } else if (SvcPage* sp = svc_on(id)) {
        SvcPage::Want w = SvcPage::Want::None;
        const SvcRow* r = sp->open_row(row, sp->pane().focus_col(), w);
        const SvcView* v = svc_view(sp->id());
        if (!r || !v)
            return;
        SvcRow pick = *r;
        to = w == SvcPage::Want::Artist ? PageId::SvcArtist : PageId::SvcAlbum;
        key = svc_key(pick.node);
        if (const char* hw = header_word(to))
            text = hw;
        hs = header_style(to);
        if constexpr (board::kPressArrive)
            if (!in_stack(to)) {
                (to == PageId::SvcArtist ? svc_artist_ : svc_album_).open_detail(*v, pick, now);
                press_arm(to, key, true);
            }
    } else {
        Kind k;
        uint32_t idx;
        if (!hub_page(id) || !hub_at(id).target(k, idx) || (k != Kind::Artist && k != Kind::Album))
            return;
        to = k == Kind::Artist ? PageId::Artist : PageId::Album;
        if (const char* w = header_word(to))
            text = w;
        hs = header_style(to);
        bool grid = hub_at(id).pivot() == hub_at(id).album_pivot();
        lift = leave = to == PageId::Artist || !grid;
        key = (int)idx;
        if constexpr (board::kPressArrive)
            if (!in_stack(to)) {
                if (to == PageId::Artist)
                    artist_.open(hub_at(id).library(), idx, now);
                else
                    album_.open(hub_at(id).library(), idx, player_, now);
                press_arm(to, key, true);
                press_.hide_art = to == PageId::Album && grid;
            }
        Rect th;
        uint32_t album = kNone;
        if (to == PageId::Artist && hub_at(id).row_thumb(row, th, album)) {
            Scope scope(page_fit(to), "move");
            if (tiles_.peek(album, std_px(tok::tileL)) || tiles_.peek(album, std_px(tok::rowThumb)))
                prep_thumb_ = album;
        }
    }
    if (forms_.word_morph) {
        std::string rw;
        TextStyle rst;
        fx rx = 0, ry = 0, rl = kOne;
        MorphSide side;
        if (row_word(id, row, rw, rst, rx, ry, rl) && morph_side(to, false, side) &&
            side.kind == MorphSide::Kind::Header && fold_word(rw) == fold_word(side.text))
            prep_hide_ = row;
    }
    mv_.hide_page = id;
    mv_.hide_row = prep_hide_;
    press_from_ = PressFrom::Page;
#ifdef FD_BOARD_A105
    prep_row_ = row;
#endif
    if (leave)
        prep_band_ = 0;
    press_words(id, text, hs, lift);
    gpu_move_prep(to, key, now);
}

void App::press_words(PageId from, const std::string& text, const TextStyle& st, bool lift)
{
    if (!forms_.word_morph)
        return;
    if (!row_warm_seq_) {
        row_warm_seq_ = move_seq_ + 1;
        row_warm_up_ = false;
    }
    if (const char* hw = header_word(from); lift && hw && *hw) {
        fx pen = 0, base = 0;
        header_rest(from, pen, base);
        word_want(hw, header_style(from), row_warm_seq_, false, WordPath{pen, kOne, pen, kOne, true});
    }
    word_want(text, st, row_warm_seq_, false);
    words_tick();
}

void App::sheet_prepare(int item, int64_t now)
{
    press_drop(false);
    prep_ok_ = false;
    prep_band_ = -1;
    prep_thumb_ = kNone;
    prep_hide_ = -1;
    press_from_ = PressFrom::None;
    PageId to = PageId::Hub;
    uint32_t idx = kNone;
    if (move_.live() || phase_ != Phase::Page || stack_.empty() || !sheet_push(item, to, idx))
        return;
    press_from_ = PressFrom::Sheet;
    press_item_ = item;
    std::string text;
    if (to == PageId::List) {
        if (const Playlist* pl = shown_list(sheet_.source))
            text = pl->name;
    } else if (const char* hw = header_word(to)) {
        text = hw;
    }
    if constexpr (board::kPressArrive)
        if (!in_stack(to)) {
            sheet_open(to, idx, now);
            press_arm(to, (int)idx, true);
        }
    press_words(top(), text, header_style(to), false);
    gpu_move_prep(to, (int)idx, now);
}

void App::pull_prepare(int item, int64_t now)
{
    press_drop(false);
    prep_ok_ = false;
    prep_band_ = -1;
    prep_thumb_ = kNone;
    prep_hide_ = -1;
    press_from_ = PressFrom::None;
    PageId to = PageId::Hub;
    bool dac = phase_ == Phase::Page && top() == PageId::UsbDac;
    if (move_.live() || !pull_jump(item, to) || jump_blocked(to) || (dac && item == PullDown::Gain) ||
        (item == PullDown::Wifi && !wifi_send_))
        return;
    press_from_ = PressFrom::Pull;
    press_item_ = item;
    if constexpr (board::kPressArrive)
        if (!in_stack(to)) {
            if (to == PageId::Bt)
                bt_page_.open(bt_.role == BtRole::Headphones ? BtPage::Headphones : BtPage::Phone, now);
            else if (to == PageId::Wifi)
                wifi_page_.open(now, false);
            else
                settings_.open(prefs(), settings_info(), now);
            press_arm(to, (int)to, true);
        }
    gpu_move_prep(to, (int)to, now);
}

void App::press_start(int64_t now)
{
    if (phase_ != Phase::Page || stack_.empty())
        return;
    PageId id = top();
    int row = -1;
    if (id == PageId::Settings)
        row = settings_.pressed_row();
    else if (hub_page(id))
        row = hub_at(id).pressed_item() ? hub_at(id).pane().focus_row() : -1;
    else if (DetailPage* pg = press_page(id))
        row = pg->pressed_item() ? pg->pane().pressed_row() : -1;
    if (row >= 0)
        move_prepare(-1, row, now);
}

DetailPage* App::press_page(PageId id)
{
    switch (id) {
    case PageId::Artist:
        return &artist_;
    case PageId::AlbumCol:
        return &albcol_;
    case PageId::Stream:
        return &stream_page_;
    case PageId::Apps:
        return &apps_page_;
    default:
        return svc_on(id);
    }
}

void App::prep_tick()
{
    if (press_from_ == PressFrom::None || move_.live())
        return;
    if (!press_held()) {
        prep_drop();
        return;
    }
    bool clock = press_rows_ <= 0, forced = false;
    int64_t t0 = clock ? prof::mono_ns() : 0, budget = period_ns_ - frame_ns_;
#ifdef FD_BOARD_A105
    struct PrepUp {
        App& a;
        int64_t at, ns;
        ~PrepUp()
        {
            int64_t spare = ns - (prof::mono_ns() - at);
            if (a.gpu_p_ && spare > 0)
                a.gpu_prep_up(*a.gpu_p_, kGpuUpRate * spare / 1000000);
        }
    } up{*this, prof::mono_ns(), budget};
#endif
    struct PrepLine {
        int64_t at, budget;
        int rows;
        ~PrepLine()
        {
            if (rows <= 0)
                return;
            int64_t ns = prof::mono_ns() - at;
            log_info("funeos: prep-tick %.2f rows %d spare %.2f\n", ns / 1e6, rows, (budget - ns) / 1e6);
        }
    } line{prof::mono_ns(), budget, 0};
    auto rows = [&](int64_t row_ns, int left) {
        if (!clock)
            return std::min(left, press_rows_);
        int64_t spare = budget - (prof::mono_ns() - t0);
        int n = spare <= 0 ? 0 : row_ns <= 0 ? kPortraitH / 4 : (int)std::min<int64_t>(spare / row_ns, kPortraitH);
        if (n <= 0) {
            if (forced)
                return 0;
            n = kPortraitH / 16;
        }
        forced = true;
        return std::clamp(n, 1, left);
    };
    if (press_.on) {
        PrepStamp s = prep_stamp(press_.to);
        s.gen = 0;
        if (!(s == press_.stamp) && (press_.painted || press_.band > 0)) {
            press_.band = 0;
            press_.painted = false;
        }
        int n = press_.band >= 0 ? rows(press_row_ns_, kPortraitH - press_.band) : 0;
        if (n > 0) {
            if (press_.band == 0)
                press_.owed = false;
            int y0 = press_.band, y1 = y0 + n;
            int64_t r0 = clock ? prof::mono_ns() : 0;
            move_render(press_.to, content_, Rect{0, y0, kPortraitW, y1}, press_.owed, false, press_.bare);
            move_tables();
            line.rows += n;
            if (clock)
                press_row_ns_ = (prof::mono_ns() - r0) / n;
            press_.stamp = prep_stamp(press_.to);
            press_.stamp.gen = 0;
            press_.painted = y1 >= kPortraitH;
            press_.band = press_.painted ? -1 : y1;
        }
    }
    if constexpr (!board::kWordResident)
        if (press_from_ == PressFrom::Home && press_words_ && press_zoom_ >= 0 && now_ > press_zoom_at_)
            press_zoom_tick(clock ? budget - (prof::mono_ns() - line.at) : -1);
    if (press_from_ != PressFrom::Page && press_from_ != PressFrom::Edge)
        return;
    PageId id = prep_page_;
    if ((prep_ok_ || prep_band_ > 0) && !(prep_ == prep_stamp(id))) {
        prep_ok_ = false;
        prep_band_ = 0;
        edge_skip_.clear();
    }
    bool edge = press_from_ == PressFrom::Edge;
    HeldRows held;
    if (edge && prep_band_ >= 0 && !page_held(id, now_, &held)) {
        if (edge_since_ < 0)
            edge_since_ = now_;
        return;
    }
    for (const Rect& r : held)
        if (!held_in(r, edge_held_))
            edge_held_.push_back(r);
    if (edge && edge_since_ >= 0) {
        edge_wait_ += now_ - edge_since_;
        edge_since_ = -1;
    }
#ifdef FD_BOARD_A105
    if (prep_band_ >= 0)
        twin_bands_.clear();
    if (twin_next_ < twin_bands_.size()) {
        bool any = false;
        twin_cpath_ = true;
        while (twin_next_ < twin_bands_.size()) {
            int want = rows(prep_row_ns_, kTwinBand);
            if (want <= 0 || (any && want < kTwinBand))
                break;
            int b = twin_bands_[twin_next_++];
            Rect band{0, b * kTwinBand, kPortraitW, std::min(kPortraitH, (b + 1) * kTwinBand)};
            int64_t r0 = clock ? prof::mono_ns() : 0;
            bool owed = false;
            move_render(id, leave_twin_, band, owed, false);
            line.rows += band.y1 - band.y0;
            if (clock)
                prep_row_ns_ = (prof::mono_ns() - r0) / std::max(1, band.y1 - band.y0);
            prep_owed_ = prep_owed_ || owed;
            prep_ = prep_stamp(id);
            any = true;
        }
        twin_cpath_ = false;
        if (twin_next_ >= twin_need_ && !prep_ok_) {
            prep_ok_ = true;
            move_renders_++;
        }
        return;
    }
#endif
    int n = prep_band_ >= 0 ? rows(prep_row_ns_, kPortraitH - prep_band_) : 0;
    if (n <= 0)
        return;
    if (prep_band_ == 0)
        prep_owed_ = false;
    int y0 = prep_band_, y1 = y0 + n, drawn = 0;
    int64_t r0 = clock ? prof::mono_ns() : 0;
    auto band = [&](int a, int b) {
        if (a >= b)
            return;
#ifdef FD_BOARD_A105
        move_render(id, leave_twin_, Rect{0, a, kPortraitW, b}, prep_owed_, false, true, edge);
#else
        move_render(id, layer_[0], Rect{0, a, kPortraitW, b}, prep_owed_, false, true, edge);
#endif
        drawn += b - a;
    };
    std::vector<std::pair<int, int>> spans;
    if (edge)
        for (const Rect& r : edge_held_)
            if (r.y0 < y1 && r.y1 > y0)
                spans.push_back({std::max(r.y0, y0), std::min(r.y1, y1)});
    std::sort(spans.begin(), spans.end());
    int y = y0;
    for (const auto& s : spans) {
        if (s.second <= y)
            continue;
        band(y, s.first);
        y = std::max(y, s.first);
        edge_skip_.push_back(Rect{0, y, kPortraitW, s.second});
        y = s.second;
    }
    band(y, y1);
    line.rows += drawn;
    if (edge) {
        edge_n_ += drawn;
        edge_rows_ += (uint32_t)drawn;
        int key = thumb_key(id);
        edge_fade_moved_ = y0 > 0 && (edge_fade_moved_ || key != edge_fade_);
        edge_fade_ = key;
    }
    if (clock && drawn > 0)
        prep_row_ns_ = (prof::mono_ns() - r0) / drawn;
    prep_ = prep_stamp(id);
    prep_band_ = y1;
    if (y1 < kPortraitH)
        return;
    prep_band_ = -1;
    prep_ok_ = true;
    move_renders_++;
    if (edge)
        move_tables();
}

void App::press_zoom_tick(int64_t spare)
{
    if ((spare >= 0 && (word_ns_ <= 0 || spare < word_ns_)) || row_warm_seq_ != move_seq_ + 1)
        return;
    int item = press_zoom_;
    press_zoom_ = -1;
    PageId to = PageId::Hub;
    if (!item_page(item, to))
        return;
    const char* hw = header_word(to);
    if (!hw || !*hw)
        return;
    if (strcmp(hw, items_[(size_t)item].name) == 0) {
        TextStyle st;
        {
            Scope scope(Fit::Std, "home");
            st = role::homeItem.style();
        }
        word_want(items_[(size_t)item].name, st, row_warm_seq_, false);
    } else {
        fx pen = 0, base = 0;
        header_rest(to, pen, base);
        word_want(hw, header_style(to), row_warm_seq_, false, rest_path(pen));
    }
    words_tick();
}

void App::band_leave(MoveCtx& m)
{
    m.leave_bands = 0;
    m.leave_s = kOne;
    m.leave_ox = m.leave_oy = 0;
    m.leave_bar_x = kPortraitW;
    if (m.from_home)
        return;
    Scope scope(page_fit(m.from), "move");
    if (m.from == PageId::Settings)
        m.leave_bands = settings_.bands(m.leave_y, MoveCtx::kBands);
    else if (ListView* v = list_view(m.from))
        m.leave_bands = v->cell_x.empty() ? v->bands(m.leave_y, MoveCtx::kBands) : 0;
    if (m.leave_bands > 0)
        m.leave_bar_x = std::clamp(px(canvas_w() - tok::scrollbar_width), 0, kPortraitW);
}

void App::pivrow_render(PageId id, int w)
{
    MoveCtx& m = mv_;
    m.pivrow_on = false;
    Chrome* ch = chrome_of(id);
    if (!ch || ch->pivots() == 0)
        return;
    Scope scope(page_fit(id), "move");
    int y0 = px(tok::pivotTop), y1 = px(tok::page_contentTop);
    if (y1 <= y0)
        return;
    m.pivrow = Layer(w, y1 - y0);
    m.pivrow_y = y0;
#ifdef FD_BOARD_A105
    pivrow_gen_++;
#endif
    Canvas c(m.pivrow);
    c.set_keyed(true);
    c.ground(Rect{0, 0, w, y1 - y0}, tok::color_bg);
    ChromePart hidden;
    hidden.hidden = true;
    ch->set_header_part(hidden);
    for (int i = 0; i < ch->pivots(); i++) {
        ChromePart p;
        p.dy = -y0;
        ch->set_pivot_part(i, p);
    }
    fonts_.begin_frame(-1);
    m.pivrow_on = ch->draw(c, fonts_, now_);
    if (id == PageId::Artist)
        m.pivrow_on = artist_.draw_name(c, -y0) && m.pivrow_on;
    else if (id == PageId::SvcArtist)
        m.pivrow_on = svc_artist_.draw_name(c, -y0) && m.pivrow_on;
    fonts_.begin_frame(kGlyphCap);
    ch->clear_parts();
#ifdef FD_BOARD_A105
    Surface ps = m.pivrow.surface();
    int ix0 = ps.w, iy0 = ps.h, ix1 = 0, iy1 = 0;
    for (int y = 0; y < ps.h; y++) {
        const uint8_t* row = m.pivrow.mask.data() + (size_t)y * ps.stride;
        int lo = 0, hi = ps.w;
        while (lo < hi && !row[lo])
            lo++;
        while (hi > lo && !row[hi - 1])
            hi--;
        if (lo < hi) {
            ix0 = std::min(ix0, lo);
            ix1 = std::max(ix1, hi);
            iy0 = std::min(iy0, y);
            iy1 = y + 1;
        }
    }
    m.pivrow_ink = ix0 < ix1 ? Rect{ix0, iy0, ix1, iy1} : Rect{};
#endif
    if (m.pivrow_on)
        m.arrive_line = line_band(id);
}

Rect App::line_band(PageId id)
{
    if (id != PageId::Artist && id != PageId::SvcArtist)
        return {};
    Scope scope(page_fit(id), "move");
    int bottom = px(tok::detailNameBaseline) + std::max(1, fonts_.descent(role::detailName.style().px));
    return Rect{0, px(tok::pivotTop), kPortraitW, bottom};
}

bool App::row_case(PageId id, Case& c, Weight& w) const
{
    for (const RowCase& r : kRowCases)
        if (r.id == id) {
            c = r.c;
            w = r.w;
            return true;
        }
    return false;
}

void App::press_arm(PageId to, int key, bool bare)
{
    press_ = PressOpen{};
    press_.to = to;
    press_.key = key;
    press_.on = true;
    press_.band = 0;
    press_.bare = bare;
    press_.opened = prep_stamp(to);
    press_.opened.gen = 0;
    press_.opened.warm.gen = 0;
}

bool App::press_take(PageId to, int key)
{
    if (!press_.on)
        return false;
    PrepStamp s = prep_stamp(to);
    s.gen = 0;
    s.warm.gen = 0;
    if (press_.to == to && press_.key == key && !in_stack(to) && s == press_.opened) {
        press_.taken = true;
        return true;
    }
    if (press_.to == to)
        arrive_misses_++;
    press_drop(press_.to == to);
    return false;
}

void App::press_drop(bool live)
{
    gpu_move_cancel(now_);
    if (press_.on && !live && !press_.taken)
        leave_tiles(press_.to);
    press_ = PressOpen{};
}

void App::prep_drop()
{
    press_drop(false);
#ifdef FD_BOARD_A105
    prep_row_ = -1;
#endif
    prep_ok_ = false;
    prep_band_ = -1;
    prep_thumb_ = kNone;
    prep_hide_ = -1;
    prep_edge_ = edge_up_ = false;
    edge_held_.clear();
    edge_skip_.clear();
    press_from_ = PressFrom::None;
    press_item_ = -1;
    press_zoom_ = -1;
        for (TableOwed& o : table_owed_)
            o = TableOwed{};
    }
    if (row_warm_seq_ && !(move_.live() && mv_.seq == row_warm_seq_)) {
        words_free(row_warm_seq_);
        row_warm_seq_ = 0;
        row_warm_up_ = false;
    }
}

bool App::press_held()
{
    switch (press_from_) {
    case PressFrom::None:
        return false;
    case PressFrom::Home:
        return phase_ == Phase::Home && over_ == Over::None && touch_down_ && lp_armed_ && !home_drag_ &&
               touch_item_ >= 0;
    case PressFrom::Sheet:
        return over_ == Over::Sheet && touch_down_ && menu_.pressed() >= 0 && menu_.pressed() == press_item_;
    case PressFrom::Pull:
        return over_ == Over::PullDown && touch_down_ && touch_item_ == press_item_;
    case PressFrom::Edge:
        return over_ == Over::None && phase_ == Phase::Page && !stack_.empty() && top() == prep_page_ && finger_ &&
               swipe_.state() == Gesture::State::Horizontal && swipe_.edge() != Gesture::Edge::None &&
               !swipe_.turned() && !swipe_took_ && !pdrag_;
    case PressFrom::Page:
        break;
    }
    if (over_ != Over::None || phase_ != Phase::Page || stack_.empty() || top() != prep_page_ || !lp_armed_)
        return false;
    if (prep_page_ == PageId::Settings)
        return settings_.pressed_item();
    if (hub_page(prep_page_))
        return hub_at(prep_page_).pressed_item();
    DetailPage* pg = press_page(prep_page_);
    return pg && pg->pressed_item();
}

int App::svc_key(const std::string& id) { return (int)(std::hash<std::string>{}(id) & 0x7fffffff); }

bool App::pull_jump(int item, PageId& to)
{
    to = item == PullDown::Bluetooth ? PageId::Bt : item == PullDown::Wifi ? PageId::Wifi : PageId::Settings;
    return item == PullDown::Bluetooth || item == PullDown::Wifi || item == PullDown::Gain || item == PullDown::Sleep;
}

bool App::sheet_push(int item, PageId& to, uint32_t& idx) const
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (over_ != Over::Sheet || item < 0 || !lib || rows_open() || sheet_.info || sheet_.value || sheet_.pick ||
        sheet_.artists || sheet_.svc || sheet_.svc_value)
        return false;
    if (sheet_.go_artist) {
        if (item >= (int)go_artists_.size() || go_artists_[(size_t)item] >= lib->artists())
            return false;
        to = PageId::Artist;
        idx = go_artists_[(size_t)item];
        return true;
    }
    if (item >= (int)sheet_verbs_.size())
        return false;
    const std::string& verb = sheet_verbs_[(size_t)item];
    uint32_t track = sheet_.index;
    bool song = track < lib->tracks();
    if (verb == "go to album" && song && lib->track(track).album < lib->albums()) {
        to = PageId::Album;
        idx = lib->track(track).album;
        return true;
    }
    if (verb == "go to artist" && song && lib->track_artists_end(track) == lib->track(track).artist_first + 1) {
        to = PageId::Artist;
        idx = lib->track_artist(lib->track(track).artist_first);
        return true;
    }
    if (verb == "open playlist" && shown_list(sheet_.source)) {
        to = PageId::List;
        idx = 0;
        return true;
    }
    return false;
}

void App::sheet_open(PageId to, uint32_t idx, int64_t now)
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    if (to == PageId::Artist) {
        artist_.open(lib, idx, now);
    } else if (to == PageId::Album) {
        album_.open(lib, idx, player_, now, sheet_.index);
    } else if (const Playlist* pl = shown_list(sheet_.source)) {
        list_favs_rev_ = favs_ ? favs_->rev() : 0;
        list_page_.open(lib, *pl, now);
    }
}

int App::slices_of(PageId to) const
{
    int n = tok::motion_slices >> kFxBits;
    if ((to == PageId::Hub && hub_.pivot() == hub_.album_pivot()) ||
        (to == PageId::Search && search_hub_.pivot() == search_hub_.album_pivot()))
        n = tok::motion_slicesAlbums >> kFxBits;
    else if (to == PageId::Settings)
        n = tok::motion_slicesSettings >> kFxBits;
    return std::max(1, n);
}

bool App::item_page(int item, PageId& id) const
{
    static const struct {
        const char* name;
        PageId id;
    } kPages[] = {{"settings", PageId::Settings}, {"playlists", PageId::Playlists}, {"history", PageId::History},
                  {"bluetooth", PageId::Bt},      {"streaming", PageId::Stream},    {"apps", PageId::Apps}};
    id = PageId::Hub;
    if (item < 0 || item >= (int)items_.size())
        return false;
    for (const auto& p : kPages)
        if (strcmp(items_[(size_t)item].name, p.name) == 0) {
            id = p.id;
            return true;
        }
    return item == 0;
}

bool App::morph_side(PageId id, bool pivot, MorphSide& s)
{
    Scope scope(page_fit(id), "move");
    const Chrome* ch = chrome_of(id);
    if (pivot && ch && ch->pivots() > 0 && ch->active() >= 0 && ch->active() < ch->pivots()) {
        s.kind = MorphSide::Kind::Pivot;
        s.pivot = ch->active();
        s.text = ch->name(s.pivot);
        s.st = role::pivotActive.style();
        s.look = role::pivotActive.alpha;
        s.x = fx_of64(ch->pivot_x64(s.pivot));
        s.y = fx_int(px(tok::page_pivotBaseline));
        return true;
    }
    const char* hw = header_word(id);
    if (!hw || !*hw)
        return false;
    s.kind = MorphSide::Kind::Header;
    s.text = hw;
    s.st = header_style(id);
    s.look = header_alpha(id);
    header_rest(id, s.x, s.y);
    return true;
}

bool App::row_side(PageId id, const StackEntry& e, MorphSide& s)
{
    if (!e.from || e.src != id || e.row < 0 || e.row_word.empty())
        return false;
    std::string text;
    TextStyle st;
    fx x = 0, y = 0, look = kOne;
    if (!row_word(id, e.row, text, st, x, y, look) || text != e.row_word)
        return false;
    s = MorphSide{};
    s.kind = MorphSide::Kind::Row;
    s.text = text;
    s.st = st;
    s.look = look;
    s.x = x;
    s.y = y;
    s.row = e.row;
    return true;
}

bool App::morph_pair(PageId from, PageId to, bool push, MorphSide& a, MorphSide& b, WordPath& path,
                     const StackEntry* row)
{
    MorphSide& rs = push ? a : b;
    MorphSide& hs = push ? b : a;
    bool rows = row && row_side(push ? from : to, *row, rs) && morph_side(push ? to : from, false, hs) &&
                hs.kind == MorphSide::Kind::Header && fold_word(rs.text) == fold_word(hs.text);
    if (!rows) {
        a = b = MorphSide{};
        if (!morph_side(from, push, a) || !morph_side(to, !push, b) || (a.text == b.text && a.kind == b.kind))
            return false;
    }
    int hpx = std::max(a.kind == MorphSide::Kind::Header ? a.st.px : 0, b.kind == MorphSide::Kind::Header ? b.st.px : 0);
    if (hpx <= 0)
        return false;
    for (MorphSide* m : {&a, &b}) {
        m->s = fx_div(fx_int(m->st.px), fx_int(hpx));
        if (m->st.px != hpx && m->st.px > 0) {
            m->st.track64 = m->st.track64 * hpx / m->st.px;
            m->st.px = hpx;
        }
    }
    path = a.x <= b.x ? WordPath{a.x, a.s, b.x, b.s, true} : WordPath{b.x, b.s, a.x, a.s, true};
    return true;
}

bool App::row_word(PageId id, int row, std::string& text, TextStyle& st, fx& x, fx& base, fx& look)
{
    Scope scope(page_fit(id), "move");
    if (id == PageId::Settings)
        return settings_.row_word(row, text, st, x, base, look);
    ListView* v = list_view(id);
    return v && list_row_word(fonts_, *v, row, text, st, x, base, look);
}

void App::hide_row_word(PageId id, int row)
{
    if (id == PageId::Settings)
        settings_.hide_row = row;
    else if (ListView* v = list_view(id))
        v->hide_title = row;
}

ListView* App::list_view(PageId id)
{
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        return &hub_at(id).pane();
    case PageId::Artist:
        return &artist_.pane();
    case PageId::Album:
        return &album_.pane();
    case PageId::AlbumCol:
        return &albcol_.pane();
    case PageId::Queue:
        return &queue_.pane();
    case PageId::History:
        return &history_.pane();
    case PageId::Playlists:
        return &playlists_.pane();
    case PageId::List:
        return &list_page_.pane();
    case PageId::Stream:
        return &stream_page_.pane();
    case PageId::Apps:
        return &apps_page_.pane();
    case PageId::Eq:
        return &eq_.pane();
    case PageId::Bt:
        return &bt_page_.list();
    case PageId::Wifi:
        return &wifi_page_.list();
    case PageId::Service:
        return &svc_page_.pane();
    case PageId::SvcArtist:
        return &svc_artist_.pane();
    case PageId::SvcAlbum:
        return &svc_album_.pane();
    default:
        return nullptr;
    }
}

bool App::grid_page(PageId id)
{
    ListView* v = id == PageId::Settings ? nullptr : list_view(id);
    return v && !v->cell_x.empty();
}

bool App::word_ends(MoveKind k, MoveCtx& m, MoveEnds& e)
{
    int64_t now = m.t0;
    PageId from = m.from, to = m.to;
    bool to_home = m.to_home;
    int item = m.item;
    e.grounds = m.leave_gradient != m.arrive_gradient;
    if (m.tile_on)
        m.tile_mask.assign(m.tile.mem.size(), 255);
    PageId page = to_home ? from : to;
    {
        Scope scope(page_fit(page), "move");
        e.pivot_x = to_px(tok::motion_pivotInX);
        e.pivot_y = to_px(tok::motion_pivotInY);
        m.zx = to_px(tok::motion_headerZoomX);
        m.zy = to_px(tok::motion_headerZoomY);
    }
    m.ox = fx_mul(tok::motion_contentX, fx_int(kPortraitW));
    m.oy = fx_mul(tok::motion_contentY, fx_int(kPortraitH));
    const Chrome* pch = page_chrome(page);
    e.pivots = pch && pch->pivots() > 0;
    const char* hw = to_home ? nullptr : header_word(to);
    e.zoom = hw && *hw;
    if (e.zoom) {
        m.zoom = hw;
        m.zoom_st = header_style(to);
        header_rest(to, m.zoom_pen, m.zoom_base);
    }
    uint32_t id = m.seq;
    e.np_home = m.to_home;
    if (np_move(k))
        return np_ends(k, m, e);
    if (k == MoveKind::T2 || k == MoveKind::T4h) {
        PageId p = k == MoveKind::T2 ? to : from;
        std::vector<Rec> recs;
        home_recs(now, recs);
        int ip = 0;
        {
            Scope scope(Fit::Std, "home");
            ip = text_px(role::homeItem.size);
        }
        TextStyle hs = header_style(p);
        fx hx = 0, hy = 0;
        header_rest(p, hx, hy);
        fx ix = item >= 0 ? fx_of64(recs[(size_t)item].x64) : 0;
        fx iy = item >= 0 ? fx_int(recs[(size_t)item].base) : 0;
        if (k == MoveKind::T4h && item >= 0) {
            Scope scope(Fit::Std, "home");
            ix = to_px(kHome.text_x);
            iy = fx_int(fx_round(to_px(item_baseline(item) - home_off())));
        }
        fx sm = fx_div(fx_int(ip), fx_int(std::max(1, hs.px)));
        e.word = item >= 0;
        e.word_s0 = k == MoveKind::T2 ? sm : kOne;
        e.word_s1 = k == MoveKind::T2 ? kOne : sm;
        e.word_x0 = k == MoveKind::T2 ? ix : hx;
        e.word_x1 = k == MoveKind::T2 ? hx : ix;
        e.word_y0 = k == MoveKind::T2 ? iy : hy;
        e.word_y1 = k == MoveKind::T2 ? hy : iy;
        if (e.word) {
            m.word = items_[(size_t)item].name;
            m.word_st = hs;
            word_want(m.word, m.word_st, id, false);
        }
        if (e.word) {
            {
                Scope scope(Fit::Std, "home");
                m.zoom = m.word;
                m.zoom_st = role::homeItem.style();
            }
            word_want(m.zoom, m.zoom_st, id, false);
            int ws = word_find(m.word, m.word_st, WordPath{}), zs = word_find(m.zoom, m.zoom_st, WordPath{});
            fx& at_item = k == MoveKind::T2 ? e.word_s0 : e.word_s1;
            if (ws >= 0 && zs >= 0)
                at_item = fx_div(fx_int(std::max(1, words_[(size_t)zs].r[0].w - 2)),
                                 fx_int(std::max(1, words_[(size_t)ws].r[0].w - 2)));
            else
                m.zoom.clear();
        }
        {
            Scope scope(Fit::Std, "home");
            e.sub = role::homeSubtitle.alpha;
        }
        if (k == MoveKind::T2)
            e.zoom = false;
        else
            e.look = m.leave_lit ? tok::alpha_full : header_alpha(from);
    }
    if (k == MoveKind::T2 || k == MoveKind::T2n) {
        e.peek0 = prefs().quickplay ? peek_alpha(now) : 0;
        m.peek = e.peek0;
    }
    if (k == MoveKind::T4h || k == MoveKind::T4n) {
        e.peek1 = prefs().quickplay ? kHome.peek_alpha : 0;
        e.sub = role::homeSubtitle.alpha;
    }
    if (k == MoveKind::T4m || k == MoveKind::T3m || k == MoveKind::T3c) {
        bool pop = k == MoveKind::T4m;
        PageId hubp = pop ? to : from;
        const Chrome* ch = page_chrome(hubp);
        int act = ch ? ch->active() : 0;
        fx px0 = 0, py0 = 0, ax = 0, ay = 0;
        int pvp = 0;
        {
            Scope scope(page_fit(hubp), "move");
            px0 = ch ? fx_of64(ch->pivot_x64(act)) : 0;
            py0 = fx_int(px(tok::page_pivotBaseline));
            pvp = role::pivotActive.style().px;
        }
        header_rest(pop ? from : to, ax, ay);
        TextStyle as = role::albumHeader.std_style();
        fx sp = fx_div(fx_int(pvp), fx_int(std::max(1, as.px)));
        e.word = true;
        e.word_s0 = pop ? kOne : sp;
        e.word_s1 = pop ? sp : kOne;
        e.word_x0 = pop ? ax : px0;
        e.word_x1 = pop ? px0 : ax;
        e.word_y0 = pop ? ay : py0;
        e.word_y1 = pop ? py0 : ay;
        m.word = "albums";
        m.word_st = as;
        word_want(m.word, m.word_st, id, false);
        e.col_back = pop && from == PageId::AlbumCol;
        if (!pop) {
            e.zoom = false;
            e.tile_s0 = m.tile_rect.x1 > m.tile_rect.x0 ? fx_int(m.tile_rect.x1 - m.tile_rect.x0) : kOne;
            e.tile_x0 = fx_int(m.tile_rect.x0 + m.tile_rect.x1) / 2;
            e.tile_y0 = fx_int(m.tile_rect.y0 + m.tile_rect.y1) / 2;
            Rect art = album_.art_rect();
            if (!m.tile_on)
                e.tile_s0 = e.tile_s1 = kOne;
            e.tile_s1 = fx_int(art.x1 - art.x0);
            e.tile_x1 = fx_int(art.x0 + art.x1) / 2;
            e.tile_y1 = fx_int(art.y0 + art.y1) / 2;
        }
    }
    albcol_tile_ends(k, m, e);
    return true;
}

void App::scroll_land_move(MoveCtx& m)
{
    home_scroll_.land();
    if (m.from_home)
        return;
    if (ListView* v = list_view(m.from))
        v->scroll().land();
    switch (m.from) {
    case PageId::Settings:
        settings_.scroll().land();
        break;
    case PageId::Np:
        np_.plain_scroll().land();
        break;
    case PageId::SvcLogin:
        svc_login_.pane().scroll().land();
        break;
    case PageId::Bt:
        bt_page_.phones_list().scroll().land();
        bt_page_.eq_pane().list().scroll().land();
        break;
    case PageId::UsbDac:
        usb_dac_page_.eq_pane().list().scroll().land();
        break;
    default:
        break;
    }
}

void App::move_start(MoveKind k, int64_t now)
{
    if (move_.live())
        move_stop();
    MoveCtx& m = mv_;
    MoveCtx req = std::move(m);
    m = MoveCtx{};
    m.from = req.from;
    m.to = req.to;
    m.from_home = req.from_home;
    m.to_home = req.to_home;
    m.item = req.item;
    m.turn = req.turn && k == MoveKind::T4n;
    m.tile_rect = req.tile_rect;
    m.tile = std::move(req.tile);
    m.tile_on = req.tile_on;
    m.tile_px = req.tile_px;
    m.tile_album = req.tile_album;
    m.seq = ++move_seq_;
    scroll_land_move(m);
    m.t0 = now;
    if (row_warm_seq_ == m.seq)
        row_warm_seq_ = 0;
    PageId from = m.from, to = m.to;
    bool from_home = m.from_home, to_home = m.to_home;
    m.leave_lit = !from_home && press_chrome_ && press_chrome_ == chrome_of(from) &&
                  press_chrome_->pressed() == Chrome::kHeader;
    m.leave_gradient = !from_home && page_gradient(from);
    m.arrive_gradient = !to_home && page_gradient(to);
    m.leave_opaque = !np_move(k) && !from_home && from == PageId::Np;
    if constexpr (!board::kMoveMaskResident)
        if (!retargeting_ && !np_move(k) && (!to_home || m.turn || mask_size(content_) != 0)) {
            prof::Scope pm(prof::MoveMask);
            mask_alloc(content_);
            content_gen_++;
        }
    {
        prof::Scope pr(prof::MoveRoom);
        table_room();
    }
    MoveEnds e;
    e.retarget = retargeting_;
    e.turn = m.turn;
    {
        Scope scope(np_move(k) ? Fit::Std : page_fit(to_home ? from : to), "move");
        e.px_u = ppu();
        m.xa = to_px(std_u(tok::hubEdge));
    }
    if (m.turn) {
        Scope scope(Fit::Std, "move");
        e.home_u = ppu();
        m.turn_d = std::max(1, fx_round(to_px(tok::motion_perspective)));
        m.turn_hinge = fx_round(to_px(tok::motion_t8OutHinge));
        m.turn_eye = fx_round(fx_mul(tok::motion_t8OutEye, fx_int(kPortraitH)));
        m.turn_in_d = std::max(1, fx_round(to_px(tok::motion_t7Persp)));
        m.turn_in_eye = fx_round(fx_mul(kT4nInEye, fx_int(kPortraitH)));
        m.turn_cx = fx_round(fx_mul(tok::motion_t7EyeX, fx_int(kPortraitW)));
    }
    e.sw = fx_int(kPortraitW);
    e.sh = fx_int(kPortraitH);
    bool klog = log_info_on();
    prof::Use ku = klog ? prof::use_now() : prof::Use{};
    int64_t kw = klog ? prof::mono_ns() : 0;
    auto kstep = [&](const char* step) {
        if (!klog)
            return;
        prof::Use u = prof::use_now();
        int64_t w = prof::mono_ns();
        log_info("funeos: move-keys %u %s wall %.2f cpu %.2f minflt %ld majflt %ld nvcsw %ld nivcsw %ld\n", m.seq, step,
                 (w - kw) / 1e6, (u.cpu - ku.cpu) / 1e6, u.minflt - ku.minflt, u.majflt - ku.majflt,
                 u.nvcsw - ku.nvcsw, u.nivcsw - ku.nivcsw);
        ku = u;
        kw = w;
    };
    bool keys = prof::g_on && prof::enter(prof::MoveKeys);
    word_ends(k, m, e);
    kstep("word_ends");
    e.zoom_x = m.zx;
    e.zoom_y = m.zy;
    e.zoom_base = m.zoom_base;
    uint32_t id = m.seq;
    MoveForms f = forms_;
    if (!to_home) {
        bool grid = grid_page(to);
        e.rows = !grid;
        e.plug = k == MoveKind::T2n && to == PageId::UsbDac;
        f.content = grid ? forms_.content : hub_page(to) ? forms_.hub_rows : forms_.page_rows;
        m.rows = e.rows && f.content != ContentForm::Rest &&
                 (k == MoveKind::T2 || k == MoveKind::T2n || k == MoveKind::T3);
        Scope scope(page_fit(to), "move");
        e.rows_dx = to_px(std_u(tok::motion_rowsDx));
        m.ya = fx_int(kPortraitH) - to_px(std_u(tok::motion_rowsYa));
    }
    if ((k == MoveKind::T3 || k == MoveKind::T4) && forms_.word_morph && !from_home && !to_home) {
        bool push = k == MoveKind::T3;
        MorphSide a, b;
        WordPath path;
        const StackEntry* row = push ? &pending_entry_ : !stack_.empty() ? &stack_.back() : nullptr;
        if (morph_pair(from, to, push, a, b, path, row)) {
            bool rows = a.kind == MorphSide::Kind::Row || b.kind == MorphSide::Kind::Row;
            const MorphSide& w = push ? b : a;
            const MorphSide& o = push ? a : b;
            m.morph = true;
            m.word = w.text;
            m.word_st = w.st;
            m.other_word = o.text;
            m.morph_leave = a.pivot;
            m.morph_arrive = b.pivot;
            m.leave_kind = a.kind;
            m.arrive_kind = b.kind;
            m.word_look =
                !push && !rows && m.leave_lit && a.kind == MorphSide::Kind::Header ? tok::alpha_full : w.look;
            e.morph = true;
            e.morph_kind = rows ? MorphKind::Row : MorphKind::Pivot;
            e.morph_s0 = a.s;
            e.morph_s1 = b.s;
            e.morph_x0 = a.x;
            e.morph_x1 = b.x;
            e.morph_y0 = a.y;
            e.morph_y1 = b.y;
            e.morph_header_out = a.kind == MorphSide::Kind::Header;
            e.morph_header_in = b.kind == MorphSide::Kind::Header;
            if (push && b.kind == MorphSide::Kind::Header) {
                e.zoom = false;
                m.zoom.clear();
            }
            if (rows) {
                const MorphSide& r = push ? a : b;
                PageId rp = push ? from : to;
                std::string text;
                row_word(rp, r.row, text, m.row_st, m.row_x, m.row_y, m.row_look);
                m.row_text = r.text;
                m.hide_page = rp;
                m.hide_row = r.row;
                Scope scope(page_fit(push ? to : from), "move");
                m.row_bottom = fx_round(m.row_y) + std::max(1, fonts_.descent(m.row_st.px));
            }
            m.morph_path = path;
            word_want(m.word, m.word_st, id, false, m.morph_path);
            if (push && (rows || a.kind == MorphSide::Kind::Pivot)) {
                const char* hw = header_word(from);
                if (hw && *hw && (rows || std::string(hw) != m.word)) {
                    e.lhead = true;
                    m.leave_word = hw;
                    m.leave_word_st = header_style(from);
                    header_rest(from, m.leave_pen, m.leave_base);
                    m.leave_path = WordPath{m.leave_pen, kOne, m.leave_pen, kOne, true};
                    e.lhead_base = m.leave_base;
                    word_want(m.leave_word, m.leave_word_st, id, false, m.leave_path);
                }
            }
            if (push && !rows) {
                Scope scope(page_fit(from), "move");
                e.tap_x = fx_int(kPortraitW / 2);
                e.tap_y = fx_int(kPortraitH / 2);
                ListView* v = list_view(from);
                if (v && pending_entry_.from && pending_entry_.src == from && pending_entry_.row >= 0)
                    e.tap_y = to_px((fx)((pos64)v->top() + (pos64)pending_entry_.row * v->pitch() - v->offset()) +
                                    v->pitch() / 2);
                Rect th, t;
                uint32_t album = kNone;
                const Image* img = nullptr;
                if (hub_page(from) && to == PageId::Artist && pending_entry_.from && pending_entry_.row >= 0 &&
                    hub_at(from).row_thumb(pending_entry_.row, th, album)) {
                    Scope ascope(page_fit(to), "move");
                    img = tiles_.peek(album, std_px(tok::tileL));
                    if (!img)
                        img = tiles_.peek(album, std_px(tok::rowThumb));
                    if (img && !artist_.album_art_rect(artist_.album_row(album), t))
                        img = nullptr;
                }
                if (img) {
                    e.thumb = m.thumb = m.tile_on = true;
                    m.tile = *img;
                    m.tile_px = img->w;
                    m.tile_mask.assign(m.tile.mem.size(), 255);
                    m.tile_album = album;
                    m.tile_rect = th;
                    e.tile_s0 = fx_int(th.x1 - th.x0);
                    e.tile_x0 = fx_int(th.x0 + th.x1) / 2;
                    e.tile_y0 = fx_int(th.y0 + th.y1) / 2;
                    e.tile_s1 = fx_int(t.x1 - t.x0);
                    e.tile_x1 = fx_int(t.x0 + t.x1) / 2;
                    e.tile_y1 = fx_int(t.y0 + t.y1) / 2;
                }
                m.rows = false;
            }
        }
    }
    if (!from_home && !m.turn && (k == MoveKind::T4 || k == MoveKind::T4h || k == MoveKind::T4n) &&
        (k != MoveKind::T4 || e.morph_kind == MorphKind::Row))
        band_leave(m);
    if (!from_home && !m.turn)
        m.leave_line = line_band(from);
    e.leave_rows = m.leave_bands > 0;
    m.leave_anchor = m.leave_bands > 0 ? PageMove::pop_anchor(k, m.leave_y[0], kPortraitH) : 0;
    kstep("morph");
    if (e.zoom) {
        m.zoom_path = rest_path(m.zoom_pen);
        word_want(m.zoom, m.zoom_st, id, false, m.zoom_path);
    }
    kstep("zoom_word");
    m.page_image = k == MoveKind::T3z;
    if (m.page_image)
        m.arrive_opaque = true;
    move_.start(k, now, e, f);
    kstep("start");
    if ((k == MoveKind::T2 || k == MoveKind::T3) && e.pivots && move_.has(Part::Pivots, Prop::S)) {
        fx w = fx_int(kPortraitW), reach = w;
        for (int64_t t = now + move_.leg(Part::Pivots, Prop::S)->delay; t <= move_.part_end(Part::Pivots); t += 16) {
            fx s = move_.at(Part::Pivots, Prop::S, t), ox = move_.at(Part::Pivots, Prop::PX, t);
            reach = std::max(reach, ox + fx_div(w - move_.at(Part::Pivots, Prop::X, t) - ox, s));
        }
        pivrow_render(to, fx_floor(reach) + 2);
    }
    kstep("reach");
    m.morph_end = now + move_.word_end();
    words_tick();
    kstep("words_tick");
    if (keys)
        prof::leave();
    if (!words_ready()) {
        move_.hold(Part::Word);
        move_.hold(Part::LeaveWord);
    }
    if (!to_home)
        chrome_warm(to);
    m.slices = slices_of(to);
    if constexpr (board::kPressArrive) {
        PrepStamp ps = prep_stamp(to);
        ps.gen = 0;
        bool art = to == PageId::Album && m.tile_on && (k == MoveKind::T3m || k == MoveKind::T3a);
        bool thumb = (m.thumb ? m.tile_album : kNone) == prep_thumb_;
        if (press_.on && press_.taken) {
            if (!press_.painted)
                pterm = "unpainted";
            else if (press_.to != to)
                pterm = "to";
            else if (to_home)
                pterm = "home";
            else if (retargeting_)
                pterm = "retarget";
            else if (np_move(k))
                pterm = "np";
            else if (press_.bare != !m.page_image)
                pterm = "bare";
            else if (press_.hide_art != art)
                pterm = "art";
            else if (!thumb)
                pterm = "thumb";
            else if (!(ps == press_.stamp))
                pterm = "stamp";
        }
        if (press_.taken && press_.painted && press_.to == to && !to_home && !retargeting_ && !np_move(k) &&
            press_.bare == !m.page_image && press_.hide_art == art && thumb && ps == press_.stamp) {
            ptaken = true;
            m.arrive_ok = m.arrive_on = true;
            m.slice = m.slices;
            m.stamp = warm_stamp();
            m.arrive_owed = press_.owed;
            m.done_at = now;
            band_rows();
        } else if (press_.taken) {
            arrive_misses_++;
        }
    }
    if (press_from_ != PressFrom::None)
        log_info("funeos: press-prep rows %d taken %c %s\n",
                 press_.on ? (press_.painted ? kPortraitH : std::max(press_.band, 0)) : 0, ptaken ? 'y' : 'n', pterm);
    press_drop(true);
    press_from_ = PressFrom::None;
    press_zoom_ = -1;
    phase_start_ = now;
    phase_end_ = move_.swap_at();
    if (!retargeting_) {
        move_leave();
        leave_tail();
        if (m.turn)
            turn_chrome();
    }
    bool np_touch = k != MoveKind::T8;
    motion_begin(now, np_touch);
}

bool App::words_ready() const
{
    const MoveCtx& m = mv_;
    auto ready = [&](const std::string& t, const TextStyle& st, const WordPath& p) {
        int i = t.empty() ? -1 : word_find(t, st, p);
        return i < 0 || words_[(size_t)i].ready;
    };
    return ready(m.word, m.word_st, m.morph ? m.morph_path : WordPath{}) &&
           ready(m.leave_word, m.leave_word_st, m.leave_path) &&
           (move_.kind() != MoveKind::T2 || ready(m.zoom, m.zoom_st, WordPath{}));
}

void App::move_words(int64_t at)
{
    if (!move_.held(Part::Word) && !move_.held(Part::LeaveWord))
        return;
    if (!words_ready() && at - move_.t0() < ms(tok::motion_wordHoldMax))
        return;
    mv_.morph_end += move_.release_words(at);
}

void App::chrome_warm(PageId id)
{
    Scope scope(page_fit(id), "move");
    if (const char* w = header_word(id))
        fonts_.warm(header_style(id), w, Need::Predicted);
    if (const Chrome* ch = chrome_of(id))
        for (int i = 0; i < ch->pivots(); i++) {
            fonts_.warm(role::pivotActive.style(), ch->name(i), Need::Predicted);
            fonts_.warm(role::pivotInactive.style(), ch->name(i), Need::Predicted);
        }
}

bool App::move_held(int64_t at) const
{
    if (held_seg_ < 0 || !held_target_ || !reversible())
        return false;
    const Event& d = held_[(size_t)held_seg_].e;
    return d.kind == Ev::TouchDown && d.ms < move_.swap_at() && at < move_.swap_at() + ms(tok::input_keyHoldMs);
}

void App::move_swap(int64_t at)
{
    exit_stack();
    mv_.swapped = true;
    mv_.swapped_at = at;
    int held = mv_.held ? (int)(at - move_.swap_at()) : 0;
    if (held > 0)
        move_.shift(Part::Content, held, at);
    if (stack_.empty()) {
        phase_ = Phase::HomeEnter;
        qp_front_ = pan_moving_ = pan_drag_ = pan_finishing_ = false;
        pan_until_ = std::min(pan_until_, at);
        pan_.set(0);
        pan_press_end();
        for (Item& it : items_)
            it.enter.set(kOne);
        peek_enter_.set(kOne);
        peek_stale_ = true;
    } else {
        phase_ = Phase::PageEnter;
        show_page_thumb(at);
    }
    phase_start_ = held > 0 ? at : move_.swap_at();
    phase_end_ = move_.end_at();
    note_shown(at);
}

void App::move_slice(int64_t at, bool all)
{
    if (np_slice(at, all))
        return;
    MoveCtx& m = mv_;
    if (m.turn) {
        turn_slice(at, all);
        return;
    }
    if (m.to_home || move_.reversed())
        return;
    if (m.arrive_ok && at > m.done_at) {
        move_.release(kArriveGroup | part_bit(Part::Ground), at);
    }
    if (m.swapped && m.swapped_at == at && !all)
        return;
    bool started = move_.at(Part::Content, Prop::A, at) > 0 || at >= move_.end_at();
    if (started)
        all = true;
    if (m.slice > 0 && !(m.stamp == warm_stamp()))
        m.slice = 0;
    if (m.arrive_ok && (!(m.stamp == warm_stamp()) || (started && m.arrive_owed && !m.whole))) {
        m.arrive_ok = false;
        m.slice = 0;
        m.glyphs = reglyph;
    }
    if (m.arrive_ok)
        return;
    if (m.slice == 0) {
        m.stamp = warm_stamp();
        m.arrive_owed = false;
        m.pressed = false;
    }
    PageId id = top();
    if (!m.swapped)
        id = m.to;
    if (id != m.to) {
        m.arrive_ok = false;
        return;
    }
    LayerBuf& b = move_buf(m.arrive);
    int n = m.slices;
#ifdef FD_BOARD_A105
    if (m.slice == 0)
        up_arrive_ns_ = 0;
    int64_t r0 = prof::mono_ns();
#endif
    do {
        int y0 = kPortraitH * m.slice / n, y1 = kPortraitH * (m.slice + 1) / n;
        move_render(m.to, b, Rect{0, y0, kPortraitW, y1}, m.arrive_owed, all, !m.page_image, m.glyphs);
        move_slices_++;
        m.slice++;
    } while (all && m.slice < n);
#ifdef FD_BOARD_A105
    up_arrive_ns_ += prof::mono_ns() - r0;
#endif
    if (m.slice >= n) {
        m.arrive_ok = true;
        m.arrive_on = true;
        m.whole = m.whole || all;
        m.done_at = at;
        move_renders_ += !m.glyphs;
        move_reglyphs_ += m.glyphs;
        band_rows();
        if (move_.cut())
            move_.release(kArriveGroup | part_bit(Part::Ground), at);
#ifdef FD_BOARD_A105
        up_probe(b, up_arrive_ns_, true);
#endif
    }
}

void App::turn_chrome()
{
    MoveCtx& m = mv_;
    Chrome* ch = chrome_of(m.from);
    if (!ch)
        return;
    LayerBuf& b = move_buf(m.leave);
    Scope scope(page_fit(m.from), "move");
    int pp = std::max(role::pivotActive.style().px, role::pivotInactive.style().px);
    int bottom = std::max(std_px(tok::pivotTop), px(tok::page_pivotBaseline) + pp);
    Rect r = Rect{0, 0, kPortraitW, bottom}.intersect(kScreen);
    fonts_.begin_frame(-1);
    Canvas c = layer_canvas(b);
    c.set_keyed(true);
    c.set_bound(r);
    c.set_clip(r);
    ch->draw(c, fonts_, now_);
    fonts_.begin_frame(kGlyphCap);
    if (&b == &layer_[0])
        layer0_gen_++;
#ifdef FD_BOARD_A105
    if (&b == &leave_twin_) {
        twin_owe(r);
        leave_gen_++;
        twin_on_ = false;
    }
#endif
}

void App::turn_slice(int64_t at, bool all)
{
    MoveCtx& m = mv_;
    constexpr int kSlices = 4;
    int64_t e = at - move_.t0();
    bool out = all || e >= kT4nOut;
    if (!m.home_whole) {
        int need = out ? kSlices : (int)std::clamp<int64_t>((kSlices * e + kT4nOut - 1) / kT4nOut, 0, kSlices);
        for (; m.home_slice < need; m.home_slice++)
            turn_home(at, Rect{0, kPortraitH * m.home_slice / kSlices, kPortraitW,
                               kPortraitH * (m.home_slice + 1) / kSlices});
        if (m.home_slice >= kSlices) {
            m.home_whole = true;
            move_renders_++;
        }
    }
    if (!m.subs_drawn && e >= kT4nOut) {
        turn_sub_bands(at);
        m.subs_drawn = true;
    }
}

void App::turn_home(int64_t at, Rect band)
{
    LayerBuf& b = move_buf(mv_.arrive);
#ifdef FD_BOARD_A105
    if (&b == &content_) {
        Rect r = band.intersect(kScreen);
        if (r.y0 <= 0) {
            content_ver_++;
            content_rows_ = r.y1;
        } else if (r.y0 <= content_rows_) {
            content_rows_ = std::max(content_rows_, r.y1);
        } else {
            content_ver_++;
            content_rows_ = 0;
        }
    }
#endif
    if (&b == &content_)
        content_gen_++;
    move_slices_++;
    Scope scope(Fit::Std, "home");
    fonts_.begin_frame(-1);
    std::vector<Rec> recs;
    home_recs(at, recs);
    for (size_t i = 0; i < recs.size(); i++) {
        Rec& r = recs[i];
        r.x64 = to64(tok::homeTextX);
        r.a = alpha256(items_[i].alpha.at(at));
        r.v = 0;
        r.r = item_rect(items_[i], r.x64, r.base);
    }
    Canvas c = layer_canvas(b);
    c.set_bound(band);
    c.set_clip(band);
    c.set_keyed(true);
    render_home(c, at, recs, true, alpha256(role::watermark.alpha), -1, 0, true,
                alpha256(np_track() ? tok::alpha_full : tok::alpha_mid));
    fonts_.begin_frame(kGlyphCap);
}

void App::turn_sub_bands(int64_t at)
{
    MoveCtx& m = mv_;
    LayerBuf& b = move_buf(m.leave);
    Scope scope(Fit::Std, "home");
    fonts_.begin_frame(-1);
    std::vector<Rec> recs;
    home_recs(at, recs);
    TextStyle ss = role::homeSubtitle.style();
    int drop = px(tok::homeSubtitleDrop + fx_mul(tok::capHeight, role::homeSubtitle.size));
    int asc = fonts_.ascent(ss.px), desc = fonts_.descent(ss.px);
    Canvas c = layer_canvas(b);
    c.set_keyed(true);
    m.sub_bands.clear();
    for (size_t i = 0; i < recs.size(); i++) {
        int base = recs[i].base + drop;
        Rect r = Rect{0, base - asc, kPortraitW, base + desc}.intersect(kScreen);
        if (r.empty())
            continue;
        c.set_bound(r);
        c.set_clip(r);
        c.ground(r, tok::color_bg);
        if (!fonts_.draw(c, ss, items_[i].sub, to64(tok::homeTextX) + to64(tok::homeSubtitleX), base, kWhite,
                         alpha256(role::homeSubtitle.alpha)))
            retry_ = true;
        m.sub_bands.push_back(r);
#ifdef FD_BOARD_A105
        if (&b == &leave_twin_)
            twin_owe(r);
#endif
    }
    fonts_.begin_frame(kGlyphCap);
    if (&b == &layer_[0])
        layer0_gen_++;
#ifdef FD_BOARD_A105
    if (&b == &leave_twin_) {
        leave_gen_++;
        twin_on_ = false;
    }
#endif
}

void App::band_rows()
{
    MoveCtx& m = mv_;
    m.bands = 0;
    if (!m.rows)
        return;
    Scope scope(page_fit(m.to), "move");
    if (m.to == PageId::Settings)
        m.bands = settings_.bands(m.band_y, MoveCtx::kBands);
    else if (ListView* v = list_view(m.to))
        m.bands = v->cell_x.empty() ? v->bands(m.band_y, MoveCtx::kBands) : 0;
    band_tail();
}

void App::band_tail()
{
    MoveCtx& m = mv_;
    m.tail_on = m.tail_leave = false;
    m.tail = Layer(0, 0);
    m.bar_x = kPortraitW;
    if (m.bands <= 0)
        return;
    m.bar_x = std::clamp(px(canvas_w() - tok::scrollbar_width), 0, kPortraitW);
    int hb = m.band_y[m.bands];
    fx lift = fx_int(hb) - m.ya;
    if (lift <= 0 || hb > kPortraitH)
        return;
    fx extra = fx_mul(lift, fx_div(kOne - tok::motion_rowsDy, tok::motion_rowsDy));
    int need = (extra + kOne - 1) >> kFxBits;
    MoveKind back = move_.kind() != MoveKind::T3          ? MoveKind::T4h
                    : move_.cut() && m.from != PageId::Np ? MoveKind::T4
                                                          : MoveKind::None;
    if (back != MoveKind::None) {
        MoveEnds e;
        e.leave_rows = true;
        e.morph = back == MoveKind::T4;
        e.morph_kind = MorphKind::Row;
        e.px_u = ppu();
        PageMove p;
        p.start(back, 0, e, forms_);
        int anchor = PageMove::pop_anchor(back, m.band_y[0], kPortraitH);
        need = std::max(need, tail_need(p, hb, anchor, tok::motion_rowsDy, fx_mul(kOne - tok::motion_rowsDy, m.ya)));
    }
    row_tail(m.to, move_buf(m.arrive), m.band_y[0], hb, need);
}

int App::tail_need(const PageMove& v, int hb, int anchor, fx s0, fx oy) const
{
    fx need = 0;
    for (int64_t t = v.t0(); t <= v.end_at(); t += 4) {
        fx ls = v.at(Part::Leave, Prop::S, t);
        if (ls <= 0 || fx_mul(s0, ls) >= kOne || v.at(Part::Leave, Prop::A, t) <= 0)
            continue;
        fx y = fx_div(fx_div(fx_int(hb) - oy, s0) - v.at(Part::Leave, Prop::Y, t) - fx_mul(kOne - ls, fx_int(anchor)),
                      ls);
        need = std::max(need, y - fx_int(hb));
    }
    return (need + kOne - 1) >> kFxBits;
}

void App::leave_tail()
{
    MoveCtx& m = mv_;
    if (m.leave_bands <= 0 || m.tail_on)
        return;
    int hb = m.leave_y[m.leave_bands];
    if (hb > kPortraitH)
        return;
    Scope scope(page_fit(m.from), "move");
    int need = tail_need(move_, hb, m.leave_anchor, m.leave_s, m.leave_oy);
    if (need > 0)
        m.tail_leave = row_tail(m.from, move_buf(m.arrive), m.leave_y[0], hb, need);
}

bool App::row_tail(PageId id, LayerBuf& b, int top, int hb, int need)
{
    MoveCtx& m = mv_;
    ListView* v = id == PageId::Settings ? nullptr : list_view(id);
    Scroll* s = id == PageId::Settings ? &settings_.scroll() : v ? &v->scroll() : nullptr;
    uint8_t* bm = mask_of(b);
    int n = std::min({need + 2, gl::kTailRows, hb - top});
    if (!s || !bm || n <= 0)
        return false;
    top = hb - n;
    pos64 d = ((pos64)n << 32) / ppu();
    Surface bs = b.surface();
    std::vector<Pix> keep((size_t)kPortraitW * n);
    std::vector<uint8_t> keep_m((size_t)kPortraitW * n);
    for (int r = 0; r < n; r++) {
        copy_px(keep.data() + (size_t)r * kPortraitW, bs.row(top + r), kPortraitW);
        std::copy_n(bm + bs.index(0, top + r), kPortraitW, keep_m.data() + (size_t)r * kPortraitW);
    }
    Scroll was = *s;
    s->set_limit(was.limit() + d);
    s->set(was.pos() + d);
    bool shifted = s->pos() == was.pos() + d;
    if (shifted) {
        bool owed = false;
        tiles_.mute(true);
        move_render(id, b, Rect{0, top, kPortraitW, hb}, owed, true, !m.page_image);
        tiles_.mute(false);
        shifted = s->pos() == was.pos() + d;
    }
    *s = was;
    if (shifted) {
        m.tail = Layer(kPortraitW, n);
        Surface ts = m.tail.surface();
        for (int r = 0; r < n; r++) {
            copy_px(ts.row(r), bs.row(top + r), kPortraitW);
            std::copy_n(bm + bs.index(0, top + r), kPortraitW, m.tail.mask.data() + ts.index(0, r));
        }
        m.tail_y = hb;
        m.tail_on = true;
        tail_gen_++;
    }
    for (int r = 0; r < n; r++) {
        copy_px(bs.row(top + r), keep.data() + (size_t)r * kPortraitW, kPortraitW);
        std::copy_n(keep_m.data() + (size_t)r * kPortraitW, kPortraitW, bm + bs.index(0, top + r));
    }
    return shifted;
}

void App::move_stop()
{
    if (!move_.live())
        return;
    words_free(mv_.seq);
    move_.stop();
    hide_row_word(mv_.hide_page, -1);
    if (retargeting_)
        return;
    for (TableOwed& o : table_owed_)
        o = TableOwed{};
    mv_.hide_row = -1;
    albcol_hide_clear();
    mv_.tile_on = mv_.thumb = mv_.pivrow_on = mv_.tail_on = false;
    mv_.pivrow = Layer(0, 0);
    mv_.tail = Layer(0, 0);
    Image().mem.swap(mv_.tile.mem);
    std::vector<uint8_t>().swap(mv_.tile_mask);
    if constexpr (!board::kMoveMaskResident)
        content_mask_drop();
}

void App::move_ops(Frame& f, int64_t at)
{
    if (np_ops(f, at))
        return;
    const MoveCtx& m = mv_;
    const PageMove& v = move_;
    f.reset(tok::color_bg, "move", (int)phase_, (int)Over::None, kFrameFull);
    fx la = v.at(Part::Leave, Prop::A, at);
    int lg = m.leave_gradient ? alpha256(v.at(Part::LeaveGround, Prop::A, at)) : 0;
    int ag = m.arrive_gradient
                 ? alpha256(m.leave_gradient && !v.has(Part::Ground, Prop::A) ? 0 : v.at(Part::Ground, Prop::A, at))
                 : 0;
    if (m.leave_gradient && m.arrive_gradient && !v.has(Part::Ground, Prop::A))
        lg = 256;
    if (lg > 0)
        if (Op* o = f.add(OpKind::Strip, kMoveLeaveGround)) {
            o->layer = kMvStrip;
            o->src = kScreen;
            o->a = lg;
        }
    if (ag > 0)
        if (Op* o = f.add(OpKind::Strip, kMoveGround)) {
            o->layer = kMvStrip;
            o->src = kScreen;
            o->a = ag;
        }
    auto place = [](Op* o, fx s, fx tx, fx ty) {
        o->xf.scale = s;
        o->xf.x = tx;
        o->xf.y = ty;
        if (s == kOne) {
            o->xf.x = fx_int(fx_round(o->xf.x));
            o->xf.y = fx_int(fx_round(o->xf.y));
        } else {
            o->part = true;
        }
    };
    auto zoom = [&](Op* o, fx s, fx px, fx py, fx dy) { place(o, s, px - fx_mul(px, s), py - fx_mul(py, s) + dy); };
    auto bands = [&](uint16_t op, uint16_t layer, int n, const int* y, int x1, fx s, fx tx, fx ty, int a) {
        for (int i = 0; i < n; i++)
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(op + i))) {
                o->layer = layer;
                o->src = Rect{0, y[i], x1, y[i + 1]};
                o->a = a;
                o->sample = s == kOne ? Sample::Nearest : Sample::Linear;
                place(o, s, tx, ty);
            }
    };
    bool line = !m.from_home && m.leave_bands == 0 && !m.leave_line.empty() &&
                fx_mul(m.leave_s, v.at(Part::Leave, Prop::S, at)) == kOne;
    if (!m.from_home && la > 0 && m.leave_bands > 0) {
        fx ls = v.at(Part::Leave, Prop::S, at), ly = v.at(Part::Leave, Prop::Y, at);
        fx lx = fx_int(fx_round(v.at(Part::Leave, Prop::X, at))) + fx_mul(kOne - ls, m.xa);
        fx ty = ly + fx_mul(kOne - ls, fx_int(m.leave_anchor));
        bands(kMoveLeaveBand, kMvLeave, m.leave_bands, m.leave_y, kPortraitW, fx_mul(m.leave_s, ls),
              fx_mul(m.leave_s, lx) + m.leave_ox, fx_mul(m.leave_s, ty) + m.leave_oy, alpha256(la));
    } else if (!m.from_home && la > 0) {
        if (Op* o = f.add(OpKind::Quad, kMoveLeave)) {
            o->layer = kMvLeave;
            o->src = line ? Rect{0, m.leave_line.y1, kPortraitW, kPortraitH} : kScreen;
            o->a = alpha256(la);
            fx px = v.at(Part::Leave, Prop::PX, at), py = v.at(Part::Leave, Prop::PY, at);
            if (px == 0 && py == 0) {
                px = m.ox;
                py = m.oy;
            }
            fx ls = v.at(Part::Leave, Prop::S, at);
            place(o, fx_mul(m.leave_s, ls), fx_mul(m.leave_s, px - fx_mul(px, ls)) + m.leave_ox,
                  fx_mul(m.leave_s, py - fx_mul(py, ls) + v.at(Part::Leave, Prop::Y, at)) + m.leave_oy);
            if (m.turn) {
                o->xf.angle = v.at(Part::Leave, Prop::R, at);
                o->xf.hinge = m.turn_hinge;
                o->xf.d = m.turn_d;
                o->xf.eye = m.turn_eye;
                o->part = true;
            }
        }
    }
    if (!m.from_home)
        if (Op* o = f.add(OpKind::Paint, kMoveLeaveChrome))
            o->src = kScreen;
    if (m.from_home || m.to_home)
        if (Op* o = f.add(OpKind::Paint, kMoveHome))
            o->src = kScreen;
    fx ca = v.at(Part::Content, Prop::A, at), cs = v.at(Part::Content, Prop::S, at);
    fx rx = fx_int(fx_round(v.at(Part::Content, Prop::X, at))) + fx_mul(kOne - cs, m.xa), ry = fx_mul(kOne - cs, m.ya);
    bool pivrow = m.pivrow_on && v.has(Part::Pivots, Prop::S);
    fx pva = pivrow ? v.at(Part::Pivots, Prop::A, at) : 0;
    mv_.bands_drawn = !m.to_home && m.arrive_on && ca > 0 && m.rows && m.bands > 0;
    auto tile = [&] {
        if (m.tile_on && v.at(Part::Tile, Prop::A, at) > 0)
            if (Op* o = f.add(OpKind::Quad, kMoveTile)) {
                fx side = v.at(Part::Tile, Prop::S, at), cx = v.at(Part::Tile, Prop::X, at),
                   cy = v.at(Part::Tile, Prop::Y, at);
                o->layer = kMvTile;
                o->src = Rect{0, 0, m.tile.w, m.tile.h};
                o->a = alpha256(v.at(Part::Tile, Prop::A, at));
                o->xf.scale = fx_div(side, fx_int(std::max(1, m.tile.w)));
                o->xf.x = cx - side / 2;
                o->xf.y = cy - side / 2;
            }
    };
    if (m.thumb)
        tile();
    if (m.bands_drawn) {
        int a = alpha256(ca);
        bands(kMoveBand, kMvArrive, m.bands, m.band_y, m.bar_x, cs, rx, ry, a);
        if (m.tail_on && cs != kOne)
            if (Op* o = f.add(OpKind::Quad, kMoveTail)) {
                o->layer = kMvTail;
                o->src = Rect{0, m.tail_y, m.bar_x, m.tail_y + mv_.tail.surface().h};
                o->a = a;
                o->clip = Rect{0, 0, kPortraitW, m.tail_y};
                o->sample = Sample::Linear;
                place(o, cs, rx, ry);
            }
        if (m.bar_x < kPortraitW)
            if (Op* o = f.add(OpKind::Quad, kMoveBar)) {
                o->layer = kMvArrive;
                o->src = Rect{m.bar_x, m.band_y[0], kPortraitW, m.band_y[m.bands]};
                o->a = a;
                place(o, kOne, 0, 0);
            }
    } else if (!m.to_home && m.arrive_on && ca > 0) {
        if (Op* o = f.add(OpKind::Quad, kMoveArrive)) {
            fx px = m.page_image ? v.at(Part::Content, Prop::PX, at) : m.ox;
            fx py = m.page_image ? v.at(Part::Content, Prop::PY, at) : m.oy;
            o->layer = kMvArrive;
            o->src = cut ? Rect{0, m.arrive_line.y1, kPortraitW, kPortraitH} : kScreen;
            o->a = alpha256(ca);
            if (m.rows)
                place(o, cs, rx, ry);
            else
                zoom(o, cs, px, py, v.at(Part::Content, Prop::Y, at));
            if (m.page_image) {
                o->part = true;
                o->blend = Blend::Copy;
                o->rgb = tok::color_bg;
            }
        }
    }
    if (!m.thumb)
        tile();
    if (pva > 0)
        if (Op* o = f.add(OpKind::Quad, kMovePivRow)) {
            fx s = v.at(Part::Pivots, Prop::S, at), ox = v.at(Part::Pivots, Prop::PX, at);
            fx oy = v.at(Part::Pivots, Prop::PY, at);
            o->layer = kMvPivRow;
            o->src = Rect{0, m.pivrow_y, mv_.pivrow.surface().w, m.pivrow_y + mv_.pivrow.surface().h};
            o->a = alpha256(pva);
            place(o, s, ox - fx_mul(ox, s) + v.at(Part::Pivots, Prop::X, at), oy - fx_mul(oy, s));
        }
    if (!m.to_home)
        if (Op* o = f.add(OpKind::Paint, kMoveChrome))
            o->src = kScreen;
    mv_.word_drawn = mv_.start_drawn = mv_.leave_sprite = mv_.arrive_sprite = false;
    fx hext = fx_int(std_px(tok::pivotTop) - std_px(tok::page_headerBaseline));
    Sample word_sample = mode_on(tok::motion_wordSample, "linear") ? Sample::Linear : Sample::Nearest;
    auto sprite = [&](uint16_t op, uint16_t base, const std::string& text, const TextStyle& st, fx s, fx x, fx y,
                      int a, const WordPath& path, int bottom) {
        int set = word_find(text, st, path), k = 0;
        const MipLayer* l = word_layer(set, s, k);
        if (!l)
            return false;
        const WordSet::Raster& r = words_[(size_t)set].r[k];
        fx rs = k ? fx_div(fx_mul(s, fx_int(words_[(size_t)set].r[0].px)), fx_int(r.px)) : s;
        Op* o = f.add(OpKind::Quad, op);
        if (!o)
            return false;
        Projection pr;
        pr.scale = std::max(rs, (fx)1);
        pr.x = x - fx_mul(fx_int(r.pen), pr.scale);
        pr.y = y - fx_mul(fx_int(r.base), pr.scale);
        o->layer = (uint16_t)(base + k);
        o->src = Rect{0, 0, r.w, r.h};
        o->xf = Xform::of(pr);
        o->a = a;
        o->clip = Rect{0, 0, kPortraitW, std::clamp(bottom, 0, kPortraitH)};
        o->sample = word_sample;
        o->level = mip_pick(o->src, pr, kMipSwitch);
        return true;
    };
    auto progress = [&](Prop q, fx now_v) {
        fx a0 = 0, a1 = 0;
        return v.span(Part::Word, q, a0, a1) && a1 != a0 ? std::clamp(fx_div(now_v - a0, a1 - a0), (fx)0, kOne) : kOne;
    };
    if (m.morph && at < m.morph_end) {
        fx s = v.at(Part::Word, Prop::S, at), x = v.at(Part::Word, Prop::X, at), y = v.at(Part::Word, Prop::Y, at);
        fx p = progress(Prop::S, s);
        bool header_end = m.arrive_kind == MorphSide::Kind::Header;
        int bottom = m.arrive_kind == MorphSide::Kind::Row
                         ? m.row_bottom
                         : fx_round(fx_lerp(fx_int(kPortraitH), y + fx_mul(hext, s), header_end ? p : kOne - p));
        int wa = alpha256(fx_mul(m.word_look, v.at(Part::Word, Prop::A, at)));
        mv_.arrive_sprite = wa > 0 && sprite(kMoveWord, kMvWord, m.word, m.word_st, s, x, y, wa, m.morph_path, bottom);
    }
    for (int i = 0; i < 2; i++) {
        const MoveCtx::Fade& fd = m.fade[i];
        if (fd.text.empty() || fd.a <= 0)
            continue;
        int span = std::max(1, ms(tok::motion_leave));
        int e = (int)std::clamp<int64_t>(at - m.fade_at, 0, span);
        int a = alpha256(fx_mul(fd.a, kOne - fx_div(fx_int(e), fx_int(span))));
        if (a > 0)
            sprite((uint16_t)(kMoveFade + i), (uint16_t)(kMvFade + 2 * i), fd.text, fd.st, fd.s, fd.x, fd.y, a, fd.path,
                   fx_round(fd.y + fx_mul(hext, fd.s)));
    }
    if (!m.morph && !m.word.empty() && v.at(Part::Word, Prop::A, at) > 0) {
        bool morph = v.has(Part::Word, Prop::S);
        PageId hp = move_.kind() == MoveKind::T3m || move_.kind() == MoveKind::T4m ? PageId::Album
                    : m.to_home                                                    ? m.from
                                                                                   : m.to;
        fx look = m.leave_lit && hp == m.from ? tok::alpha_full : header_alpha(hp);
        int a = alpha256(fx_mul(look, kOne - v.at(Part::Look, Prop::A, at)));
        fx s = v.at(Part::Word, Prop::S, at), y = v.at(Part::Word, Prop::Y, at);
        fx p = std::min(progress(Prop::S, s), progress(Prop::Y, y));
        bool to_header = move_.kind() == MoveKind::T2 || move_.kind() == MoveKind::T3m;
        int bottom = fx_round(fx_lerp(fx_int(kPortraitH), y + fx_mul(hext, s), to_header ? p : kOne - p));
        fx face = morph && !m.zoom.empty() ? v.at(Part::Face, Prop::A, at) : 0, fa = fx_mul(wa, face), s0 = 0, s1 = 0;
        bool spans = face > 0 && v.span(Part::Word, Prop::S, s0, s1);
        fx item_s = mk == MoveKind::T2 ? s0 : s1;
        bool faced = spans && item_s > 0 &&
                     sprite(kMoveZoom, kMvZoom, m.zoom, m.zoom_st, fx_div(s, item_s), wx, y, alpha256(fa), WordPath{},
                            bottom);
        fx wl = !faced ? wa : face >= kOne ? 0 : fx_div(fx_mul(wa, kOne - face), kOne - fa);
        bool drew = morph && (!faced || wl > 0) &&
                    sprite(kMoveWord, kMvWord, m.word, m.word_st, s, wx, y, alpha256(wl), WordPath{}, bottom);
        if (faced || drew)
            mv_.word_drawn = true;
        else
            mv_.start_drawn = true;
    }
    if (!m.leave_word.empty() && v.at(Part::LeaveWord, Prop::A, at) > 0) {
        fx s = v.at(Part::LeaveWord, Prop::S, at), px = v.at(Part::LeaveWord, Prop::PX, at),
           py = v.at(Part::LeaveWord, Prop::PY, at);
        if (px == 0 && py == 0) {
            px = m.zx;
            py = m.zy;
        }
        fx x = px + fx_mul(m.leave_pen - px, s) + v.at(Part::LeaveWord, Prop::X, at);
        fx y = py + fx_mul(m.leave_base - py, s) + v.at(Part::LeaveWord, Prop::Y, at);
        int a = alpha256(fx_mul(m.leave_lit ? tok::alpha_full : header_alpha(m.from), v.at(Part::LeaveWord, Prop::A, at)));
        mv_.leave_sprite =
            sprite(kMoveLeaveWord, kMvLeaveWord, m.leave_word, m.leave_word_st, s, x, y, a, m.leave_path,
                   fx_round(y + fx_mul(hext, s)));
    }
    if (!m.zoom.empty() && v.at(Part::Zoom, Prop::A, at) > 0 && v.at(Part::Header, Prop::A, at) <= 0) {
        fx s = v.at(Part::Zoom, Prop::S, at), px = v.at(Part::Zoom, Prop::PX, at), py = v.at(Part::Zoom, Prop::PY, at);
        fx y = py + fx_mul(m.zoom_base - py, s);
        sprite(kMoveZoom, kMvZoom, m.zoom, m.zoom_st, s, px + fx_mul(m.zoom_pen - px, s), y,
               alpha256(fx_mul(header_alpha(m.to), v.at(Part::Zoom, Prop::A, at))), m.zoom_path,
               fx_round(y + fx_mul(hext, s)));
    }
    for (int i : {chrome_op, home_op})
        if (i >= 0)
            f.ops[i].src = f.ops[i].bounds = move_paint_bounds(f.ops[i]);
}

Rect App::move_paint_bounds(const Op& o)
{
    const MoveCtx& m = mv_;
    if (o.id == kMoveHome) {
        Scope scope(Fit::Std, "home");
        std::vector<Rec>& recs = paint_recs_;
        home_recs(m.shown, recs);
        int reach = px(tok::pressGlowDilate) + px(tok::pressGlow);
        int dx = fx_round(move_.at(Part::Peek, Prop::X, m.shown));
        Rect pk = peek_sprite_.r;
        Rect b = watermark_rect().unite(home_ring_rect(home_off())).unite(Rect{pk.x0 + dx, pk.y0, pk.x1 + dx, pk.y1});
        for (const Rec& r : recs)
            b = b.unite(r.r);
        return b.grow(reach).intersect(kScreen);
    }
    ChromeLook l;
    Scope scope(page_fit(o.id == kMoveLeaveChrome ? m.from : m.to), "move");
    Chrome* ch = chrome_look(o, l);
    int head = std_px(tok::pivotTop);
    if (l.album)
        return l.head.alpha > 0 ? Rect{0, 0, kPortraitW, head}.intersect(kScreen) : Rect{};
    Rect b;
    if (ch) {
        if (!l.head.hidden)
            b = Rect{0, l.head.dy, kPortraitW, l.head.dy + head};
        int base = px(tok::page_pivotBaseline);
        int pp = std::max(role::pivotActive.style().px, role::pivotInactive.style().px);
        for (const ChromePart& p : l.piv)
            if (!p.hidden)
                b = b.unite(Rect{0, base + p.dy - 2 * pp, kPortraitW, base + p.dy + pp});
    }
    if (l.row_a > 0) {
        int base = fx_round(m.row_y), rp = std::max(1, m.row_st.px);
        b = b.unite(Rect{0, base - 2 * rp, kPortraitW, base + rp});
    }
    return b.intersect(kScreen);
}

bool App::move_paint(const Op& o, Canvas& c)
{
    prof::Scope pm(prof::MovePaint);
    const MoveCtx& m = mv_;
    const PageMove& v = move_;
    int64_t at = m.shown;
    if (o.id == kMoveHome) {
        Scope scope(Fit::Std, "home");
        std::vector<Rec>& recs = paint_recs_;
        home_recs(at, recs);
        fx ha = v.at(Part::Home, Prop::A, at), sa = v.at(Part::Sub, Prop::A, at);
        bool word = !m.word.empty() && m.item >= 0;
        for (size_t i = 0; i < recs.size(); i++) {
            Rec& r = recs[i];
            bool sel = word && (int)i == m.item;
            fx a = ha;
            if (sel)
                a = m.to_home ? v.at(Part::Look, Prop::A, at) : (m.start_drawn ? kOne : 0);
            r.a = alpha256(fx_mul(a, items_[i].alpha.at(at)));
            r.v = alpha256(sel && m.to_home ? sa : fx_mul(ha, role::homeSubtitle.alpha));
        }
        int peek = alpha256(v.at(Part::Peek, Prop::A, at)), dx = fx_round(v.at(Part::Peek, Prop::X, at));
        Rect pk = peek_sprite_.r;
        peek_sprite_.r = Rect{pk.x0 + dx, pk.y0, pk.x1 + dx, pk.y1};
        render_home(c, at, recs, true, alpha256(fx_mul(role::watermark.alpha, ha)), -1, peek, false,
                    alpha256(fx_mul(tok::alpha_mid, ha)));
        peek_sprite_.r = pk;
        return true;
    }
    ChromeLook l;
    Scope scope(page_fit(o.id == kMoveLeaveChrome ? m.from : m.to), "move");
    Chrome* ch = chrome_look(o, l);
    if (l.album) {
        if (l.head.alpha > 0)
            return draw_clipped(c, fonts_, role::albumHeader.std_style(), "albums",
                                (std_to_px(tok::page_albumHeaderX) + 512) >> 10, std_px(tok::page_headerBaseline),
                                alpha256(fx_mul(role::albumHeader.alpha, l.head.alpha)),
                                {0, 0, kPortraitW, std_px(tok::pivotTop)}, {}, tok::color_pageHeader);
        return true;
    }
    if (!ch)
        return true;
    ch->set_header_part(l.head);
    for (int i = 0; i < ch->pivots(); i++)
        ch->set_pivot_part(i, l.piv[(size_t)i]);
    bool ok = ch->draw(c, fonts_, at);
    ch->clear_parts();
    if (l.row_a > 0)
        ok = draw_clipped(c, fonts_, m.row_st, m.row_text, (m.row_x + 512) >> 10, fx_round(m.row_y), l.row_a,
                          kScreen) &&
             ok;
    return ok;
}

Chrome* App::chrome_look(const Op& o, ChromeLook& l)
{
    const MoveCtx& m = mv_;
    const PageMove& v = move_;
    int64_t at = m.shown;
    bool leave = o.id == kMoveLeaveChrome;
    PageId id = leave ? m.from : m.to;
    MoveKind k = move_.kind();
    l = ChromeLook{};
    l.id = id;
    l.leave = leave;
    fx ha = v.at(leave ? Part::LeaveHeader : Part::Header, Prop::A, at);
    bool start = leave && !m.word.empty() && (k == MoveKind::T4h || k == MoveKind::T4m || k == MoveKind::T3m);
    if (start && k != MoveKind::T3m)
        ha = m.start_drawn ? kOne : 0;
    if (album_header(id)) {
        l.album = true;
        l.head.alpha = ha;
        l.head.hidden = ha <= 0;
        return nullptr;
    }
    Chrome* ch = chrome_of(id);
    if (!ch)
        return nullptr;
    Part pp = leave ? Part::LeavePivots : Part::Pivots;
    ChromePart& h = l.head;
    h.alpha = ha;
    h.hidden = ha <= 0;
    ChromePart pv;
    pv.alpha = v.at(pp, Prop::A, at);
    pv.dx64 = fx_round(v.at(pp, Prop::X, at)) * 64;
    pv.dy = fx_round(v.at(pp, Prop::Y, at));
    pv.hidden = pv.alpha <= 0;
    bool morphing = m.morph && at < m.morph_end;
    int mp = leave ? m.morph_leave : m.morph_arrive;
    MorphSide::Kind side = leave ? m.leave_kind : m.arrive_kind;
    fx ma = v.at(Part::Word, Prop::A, at);
    bool drawn = m.arrive_sprite;
    bool pivrow = !leave && m.pivrow_on && v.has(Part::Pivots, Prop::S);
    if (morphing && side == MorphSide::Kind::Header && (leave || k != MoveKind::T4)) {
        h.alpha = drawn ? 0 : ma;
        h.hidden = h.alpha <= 0;
    }
    int act = ch->active();
    l.piv.assign((size_t)ch->pivots(), ChromePart{});
    for (int i = 0; i < ch->pivots(); i++) {
        ChromePart p = pv;
        if (k == MoveKind::T3m && leave)
            p = ChromePart{0, 0, kOne, !(start && m.start_drawn && i == act)};
        if (k == MoveKind::T4m && !leave && i == act && v.at(Part::Word, Prop::A, at) > 0)
            p.hidden = true;
        if (m.morph && i == mp && (morphing || leave) && (leave || drawn || k != MoveKind::T4)) {
            p = ChromePart{};
            p.alpha = morphing && !drawn ? ma : 0;
            p.hidden = p.alpha <= 0;
        }
        if (pivrow)
            p.hidden = true;
        l.piv[(size_t)i] = p;
    }
    if (m.morph && side == MorphSide::Kind::Row && (morphing ? !drawn : !leave))
        l.row_a = alpha256(fx_mul(m.row_look, morphing ? ma : v.at(Part::Content, Prop::A, at)));
    return ch;
}

bool App::move_retargetable()
{
    if (!move_.live() || move_.reversed() || !mv_.swapped || phase_ != Phase::PageEnter || stack_.empty() ||
        over_ != Over::None)
        return false;
    PageId id = top();
    if (id == PageId::Np || id == PageId::UsbDac || (guarded(id) && exit_gated(id)))
        return false;
    if ((id == PageId::Bt && bt_page_.back_key() != BtPage::Act::Back) ||
        (id == PageId::CompanionPair && pair_page_.back_key() != PairPage::Act::Back))
        return false;
    return !(hub_page(id) && hub_at(id).pivot() == kFolderPivot) && id != PageId::Service;
}

void App::move_retarget(int64_t now)
{
    prof::Scope pr(prof::MoveRetarget);
    int64_t at = mv_.shown >= 0 ? std::max(mv_.shown, now) : now;
    const PageMove& v = move_;
    auto cur = [&](Part p, Prop q) { return v.at(p, q, at); };
    fx got[(int)Part::Count][(int)Prop::Count] = {};
    for (int i = 0; i < (int)Part::Count; i++)
        if ((kArriveGroup | part_bit(Part::Ground)) >> i & 1)
            for (int q = 0; q < (int)Prop::Count; q++)
                got[i][q] = cur((Part)i, (Prop)q);
    auto was = [&](Part p, Prop q) { return got[(int)p][(int)q]; };
    fx ca = was(Part::Content, Prop::A), cs = mv_.rows ? kOne : was(Part::Content, Prop::S);
    fx ha = was(Part::Header, Prop::A);
    int band_n = mv_.rows && mv_.bands_drawn && ca > 0 ? mv_.bands : 0, band_dx = fx_round(was(Part::Content, Prop::X));
    int band_y[MoveCtx::kBands + 1] = {};
    bool rows_on = mv_.rows && mv_.arrive_on && ca > 0;
    fx band_s = rows_on ? was(Part::Content, Prop::S) : kOne;
    fx band_ox = rows_on ? fx_int(band_dx) + fx_mul(kOne - band_s, mv_.xa) : 0,
       band_oy = fx_mul(kOne - band_s, mv_.ya);
    std::copy(mv_.band_y, mv_.band_y + band_n + 1, band_y);
    bool tail_on = band_n > 0 && mv_.tail_on && !mv_.tail_leave;
    int tail_y = mv_.tail_y, bar_x = band_n > 0 ? mv_.bar_x : kPortraitW;
    Layer tail = std::move(mv_.tail);
    int zset = word_find(mv_.zoom, mv_.zoom_st, mv_.zoom_path);
    WordPath zoom_path = mv_.zoom_path;
    bool zoomed = !mv_.zoom.empty() && cur(Part::Zoom, Prop::A) > 0 && ha <= 0 && zset >= 0 &&
                  words_[(size_t)zset].ready;
    fx zs = cur(Part::Zoom, Prop::S);
    fx pa = was(Part::Pivots, Prop::A), pvx = was(Part::Pivots, Prop::X), pvy = was(Part::Pivots, Prop::Y);
    fx ga = was(Part::Ground, Prop::A);
    bool word = v.has(Part::Word, Prop::S) && cur(Part::Word, Prop::A) > 0;
    fx ws = cur(Part::Word, Prop::S), wx = cur(Part::Word, Prop::X), wy = cur(Part::Word, Prop::Y);
    fx tile_s = cur(Part::Tile, Prop::S), tile_x = cur(Part::Tile, Prop::X), tile_y = cur(Part::Tile, Prop::Y);
    bool was_morph = mv_.morph && at < mv_.morph_end;
    std::string morph_word = mv_.word, morph_other = mv_.other_word;
    fx mwa = cur(Part::Word, Prop::A);
    MoveCtx::Fade fades[2];
    if (was_morph)
        fades[0] = {mv_.word, mv_.word_st, mv_.morph_path, ws, wx, wy, mv_.arrive_sprite ? fx_mul(mv_.word_look, mwa) : 0};
    bool tile = mv_.tile_on && cur(Part::Tile, Prop::A) > 0;
    int old_leave = mv_.leave, old_arrive = mv_.arrive;
    bool under_ok = mv_.leave_drawn && mv_.leave_stamp == warm_stamp() && !mv_.from_home && mv_.leave_owed == false;
    bool arrive_on = mv_.arrive_on;
    std::string zoom = mv_.zoom;
    TextStyle zoom_st = mv_.zoom_st;
    fx zoom_pen = mv_.zoom_pen, zoom_base = mv_.zoom_base;
    Image tile_img = std::move(mv_.tile);
    std::vector<uint8_t> tile_mask = std::move(mv_.tile_mask);
    uint32_t next = move_seq_ + 1;
    for (WordSet& w : words_)
        if (w.move == mv_.seq && !w.resident && (board::kWordResident || w.text != zoom || !zoomed))
            w.move = next;
    words_free(mv_.seq);
    retargeting_ = true;
    pop_page(now);
    retargeting_ = false;
    MoveCtx& m = mv_;
    PageMove& n = move_;
    if (!n.live()) {
        turn_land(now);
        return;
    }
    m.leave = old_arrive;
    m.arrive = old_leave;
    m.leave_bands = band_n;
    m.leave_s = band_s;
    m.leave_ox = band_ox;
    m.leave_oy = band_oy;
    std::copy(band_y, band_y + band_n + 1, m.leave_y);
    m.leave_anchor = m.leave_bands > 0 ? PageMove::pop_anchor(n.kind(), m.leave_y[0], kPortraitH) : 0;
    m.leave_bar_x = bar_x;
    m.tail = std::move(tail);
    m.tail_y = tail_y;
    m.tail_on = m.tail_leave = tail_on;
    m.arrive_ok = under_ok && !m.to_home;
    m.arrive_on = m.arrive_ok;
    if (m.arrive_ok)
        m.stamp = warm_stamp();
    int leave = (int)(tok::motion_leave >> kFxBits);
    if (n.kind() == MoveKind::T4h || n.kind() == MoveKind::T4n)
        leave = (int)(tok::motion_t4hContent >> kFxBits);
    auto fade_from = [&](Part p, fx a) {
        const Leg* f = n.leg(p, Prop::A);
        if (!f || f->from != kOne || n.legs_of(p, Prop::A) < 2) {
            n.from(p, Prop::A, a);
            return;
        }
        std::vector<Leg> chain;
        for (const Leg& l : n.legs())
            if (l.part == p && l.prop == Prop::A)
                chain.push_back(l);
        for (size_t i = 0; i < chain.size(); i++) {
            chain[i].from = fx_mul(chain[i].from, a);
            chain[i].to = fx_mul(chain[i].to, a);
            if (i == 0)
                n.add(chain[i]);
            else
                n.append(chain[i]);
        }
    };
    fade_from(Part::Leave, arrive_on ? ca : 0);
    n.set(Part::Leave, Prop::S, cs);
    fade_from(Part::LeaveHeader, ha);
    fade_from(Part::LeavePivots, pa);
    if (n.has(Part::LeavePivots, Prop::X)) {
        n.from(Part::LeavePivots, Prop::X, pvx);
        n.from(Part::LeavePivots, Prop::Y, pvy);
    } else {
        n.set(Part::LeavePivots, Prop::X, pvx);
        n.set(Part::LeavePivots, Prop::Y, pvy);
    }
    if (n.has(Part::LeaveGround, Prop::A))
        n.from(Part::LeaveGround, Prop::A, ga);
    if (was_morph && m.morph && m.word == morph_word && m.other_word == morph_other) {
        n.from(Part::Word, Prop::S, ws);
        n.from(Part::Word, Prop::X, wx);
        n.from(Part::Word, Prop::Y, wy);
        n.from(Part::Word, Prop::A, mwa);
        if (m.leave_kind != MorphSide::Kind::Row && m.arrive_kind != MorphSide::Kind::Row)
            n.shift(Part::Word, -ms(tok::motion_t4mDelay));
    } else {
        if (was_morph && board::kWordResident) {
            m.fade[0] = fades[0];
            m.fade[1] = fades[1];
            m.fade_at = now;
            m.fade_live = true;
        } else if (was_morph) {
            auto gone = [&](const WordSet& w) {
                if (w.resident || w.move != m.seq || (w.text != fades[0].text && w.text != fades[1].text) ||
                    w.text == m.word || w.text == m.leave_word || w.text == m.zoom)
                    return false;
                word_drop(w);
                return true;
            };
            words_.erase(std::remove_if(words_.begin(), words_.end(), gone), words_.end());
        }
        if (zoomed && board::kWordResident && !m.morph) {
            m.leave_word = zoom;
            m.leave_path = zoom_path;
            m.leave_word_st = zoom_st;
            m.leave_pen = zoom_pen;
            m.leave_base = zoom_base;
            n.set(Part::LeaveWord, Prop::S, zs);
            n.add(Leg{Part::LeaveWord, Prop::A, kOne, 0, 0, leave, Curve::Linear});
        } else if (zoomed) {
            n.from(Part::LeaveHeader, Prop::A, kOne);
        }
    }
    if (word && !m.morph && m.word == morph_word && n.has(Part::Word, Prop::S)) {
        n.from(Part::Word, Prop::S, ws);
        n.from(Part::Word, Prop::X, wx);
        n.from(Part::Word, Prop::Y, wy);
    }
    m.tile_live = tile;
    m.tile_img = std::move(tile_img);
    m.tile_keep = std::move(tile_mask);
    m.tile_s = tile_s;
    m.tile_x = tile_x;
    m.tile_y = tile_y;
    tile_retarget(n);
}

void App::tile_retarget(PageMove& n)
{
    MoveCtx& m = mv_;
    if (!m.tile_live)
        return;
    m.tile = std::move(m.tile_img);
    m.tile_mask = std::move(m.tile_keep);
    m.tile_on = true;
    m.tile_live = false;
    if (n.has(Part::Tile, Prop::S)) {
        for (Prop q : {Prop::S, Prop::X, Prop::Y})
            if (const Leg* l = n.leg(Part::Tile, q)) {
                Leg b = *l;
                b.from = q == Prop::S ? m.tile_s : q == Prop::X ? m.tile_x : m.tile_y;
                b.curve = Curve::EaseIn;
                n.add(b);
            }
        n.set(Part::Tile, Prop::A, kOne);
        return;
    }
    int leave = ms(n.kind() == MoveKind::T4h || n.kind() == MoveKind::T4n ? tok::motion_t4hContent : tok::motion_leave);
    n.set(Part::Tile, Prop::S, m.tile_s);
    n.set(Part::Tile, Prop::X, m.tile_x);
    n.set(Part::Tile, Prop::Y, m.tile_y);
    n.add(Leg{Part::Tile, Prop::A, kOne, 0, 0, leave, Curve::Linear});
}

MoveKind App::albcol_push_kind(PageId from, PageId to, MoveCtx& req, int64_t now)
{
    (void)now;
    if (to == PageId::AlbumCol)
        return from == PageId::Hub ? MoveKind::T3c : MoveKind::None;
    Rect r;
    uint32_t album = album_.album();
    if (to == PageId::Album && from == PageId::Artist && !has_cover(album))
        return MoveKind::T3z;
    if (to != PageId::Album || (from != PageId::AlbumCol && from != PageId::Artist) || !albcol_cell(from, album, r))
        return MoveKind::None;
    req.tile_rect = r;
    req.tile_album = album;
    move_tile_art(req);
    return MoveKind::T3a;
}

bool App::has_cover(uint32_t album) const
{
    std::shared_ptr<const Snapshot> lib = hub_.library();
    return lib && album < lib->albums() && lib->album(album).art_kind != 0;
}

MoveKind App::albcol_pop_kind(PageId from, PageId to, const StackEntry& e)
{
    Rect r;
    if (from == PageId::Album && to == PageId::Artist && e.album != kNone && !has_cover(e.album))
        return MoveKind::T4z;
    if (from != PageId::Album || !e.tile || (to != PageId::AlbumCol && to != PageId::Artist))
        return MoveKind::None;
    if (!albcol_cell(to, e.album, r))
        return MoveKind::None;
    return MoveKind::T4a;
}

void App::albcol_entry(StackEntry& e, const MoveCtx& req)
{
    if (e.id != PageId::Album)
        return;
    e.album = album_.album();
    e.tile = req.tile_on;
}

bool App::albcol_cell(PageId id, uint32_t album, Rect& r)
{
    if (album == kNone)
        return false;
    if (id == PageId::AlbumCol)
        return albcol_.art_rect(album, r);
    if (id == PageId::Artist)
        return artist_.album_art_rect(artist_.album_row(album), r);
    if (id != PageId::Hub || hub_.pivot() != kAlbumPivot)
        return false;
    uint32_t a = kNone;
    fx press = kOne;
    Scope scope(page_fit(id), "move");
    return hub_.grid_tile(r, a, press, now_) && a == album && r.y0 >= px(tok::page_contentTop) &&
           r.y1 <= px(content_bottom());
}

void App::albcol_word(MoveCtx& m, MoveEnds& e, PageId page, bool grow, bool hold)
{
    e.col_hold = hold;
    if (hold)
        return;
    fx ax = 0, ay = 0, px0 = 0, py0 = 0, sp = kOne;
    header_rest(PageId::Album, ax, ay);
    TextStyle as = role::albumHeader.std_style();
    {
        const Chrome* ch = page_chrome(page);
        Scope scope(page_fit(page), "move");
        px0 = ch ? fx_of64(ch->pivot_x64(0)) : 0;
        py0 = fx_int(px(tok::page_pivotBaseline));
        sp = fx_div(fx_int(role::pivotActive.style().px), fx_int(std::max(1, as.px)));
    }
    e.word = true;
    e.word_s0 = grow ? sp : kOne;
    e.word_s1 = grow ? kOne : sp;
    e.word_x0 = grow ? px0 : ax;
    e.word_x1 = grow ? ax : px0;
    e.word_y0 = grow ? py0 : ay;
    e.word_y1 = grow ? ay : py0;
    m.word = "albums";
    m.word_st = as;
    word_want(m.word, m.word_st, m.seq, false);
}

void App::albcol_tile_ends(MoveKind k, MoveCtx& m, MoveEnds& e)
{
    auto ends = [&](Rect a, Rect b) {
        e.tile_s0 = fx_int(a.x1 - a.x0);
        e.tile_x0 = fx_int(a.x0 + a.x1) / 2;
        e.tile_y0 = fx_int(a.y0 + a.y1) / 2;
        e.tile_s1 = fx_int(b.x1 - b.x0);
        e.tile_x1 = fx_int(b.x0 + b.x1) / 2;
        e.tile_y1 = fx_int(b.y0 + b.y1) / 2;
    };
    if (k == MoveKind::T3a) {
        e.zoom = false;
        ends(m.tile_rect, album_.art_rect());
        albcol_word(m, e, m.from, true, m.from == PageId::AlbumCol);
        return;
    }
    if (k != MoveKind::T4a || stack_.empty())
        return;
    const StackEntry& se = stack_.back();
    Rect cell;
    if (!se.tile || !albcol_cell(m.to, se.album, cell))
        return;
    m.tile_rect = cell;
    m.tile_album = se.album;
    move_tile_art(m);
    ends(album_.art_rect(), cell);
    e.tile_back = k == MoveKind::T4a;
    e.col_hold = k == MoveKind::T4a && m.to == PageId::AlbumCol;
    if (e.col_hold)
        e.zoom = false;
    else
        albcol_word(m, e, m.to, false, false);
}

void App::albcol_hide(PageId id)
{
    MoveKind k = move_.kind();
    bool tile = move_.live() && mv_.tile_on && move_.has(Part::Tile, Prop::S);
    bool ours = tile && (k == MoveKind::T3a || k == MoveKind::T4a || mv_.thumb);
    if (id == PageId::Album && ours)
        album_.hide_art(true);
    if (id == PageId::AlbumCol)
        albcol_.hide_album(ours ? mv_.tile_album : kNone);
    if (id == PageId::Artist)
        artist_.hide_tile(ours ? mv_.tile_album : kNone, ours && mv_.thumb);
    if (hub_page(id)) {
        uint32_t a = !tile ? kNone : k == MoveKind::T3m ? album_.album() : mv_.thumb ? mv_.tile_album : kNone;
        hub_at(id).hide_tile(a);
    }
}

void App::albcol_hide_clear()
{
    album_.hide_art(false);
    albcol_.hide_album(kNone);
    artist_.hide_tile(kNone);
    hub_.hide_tile(kNone);
    search_hub_.hide_tile(kNone);
}

void App::albcol_remap()
{
    std::shared_ptr<const Snapshot> old = hub_.library();
    for (StackEntry& e : stack_) {
        if (e.album == kNone)
            continue;
        uint64_t key = old && e.album < old->albums() ? album_key(*old, e.album) : 0;
        for (const auto& mv : pending_moves_)
            if (key == mv.first)
                key = mv.second;
        e.album = kNone;
        for (uint32_t i = 0; key && pending_ && i < pending_->albums(); i++)
            if (album_key(*pending_, i) == key) {
                e.album = i;
                break;
            }
        if (e.album == kNone)
            e.tile = false;
    }
}

void App::move_tile_art(MoveCtx& m)
{
    int grid = std_px(kGridTile);
    const Image* img = album_.art_image();
    if (!img) {
        img = tiles_.peek(album_.album(), grid);
        if (img && img->w != grid)
            img = nullptr;
    }
    if (img && img->w > m.tile_px) {
        m.tile = *img;
        m.tile_px = img->w;
    } else if (!m.tile_on) {
        m.tile.w = m.tile.h = grid;
        m.tile.mem.assign((size_t)grid * grid, LiveF::pack(tok::color_tile));
    } else {
        return;
    }
    m.tile_mask.assign(m.tile.mem.size(), 255);
    m.tile_on = true;
#ifdef FD_BOARD_A105
    tile_gen_++;
#endif
}

void App::move_touch_down(const Event& e)
{
    prof::Scope pt(prof::MoveTouch);
    mv_.touch_part = -1;
    if (!move_.live() || e.kind != Ev::TouchDown)
        return;
    int64_t at = mv_.shown;
    const MoveCtx& m = mv_;
    bool bar = bar_here() && e.y >= NavBar::top();
    Scope scope(page_fit(m.to_home ? m.from : m.to), "move");
    fx y = to_px(e.y);
    bool content = !bar && !m.to_home && m.arrive_on && move_.at(Part::Content, Prop::A, at) > 0 &&
                   y >= fx_int(px(tok::page_contentTop));
    bool pivots = !bar && !m.to_home && move_.at(Part::Pivots, Prop::A, at) > 0 && y >= fx_int(px(tok::pivotTop)) &&
                  y < fx_int(px(tok::pivotBottom));
    if (content && m.rows) {
        fx s = move_.at(Part::Content, Prop::S, at);
        int top = m.bands_drawn ? m.band_y[0] : px(tok::page_contentTop);
        if (y >= m.ya + fx_mul(s, fx_int(top) - m.ya)) {
            mv_.touch_part = 1;
            mv_.touch_s = std::max(s, (fx)1);
            mv_.touch_ox = m.xa;
            mv_.touch_oy = m.ya;
            mv_.touch_dx = fx_int(fx_round(move_.at(Part::Content, Prop::X, at)));
            mv_.touch_dy = 0;
        }
    } else if (content) {
        mv_.touch_part = 1;
        mv_.touch_s = std::max(move_.at(Part::Content, Prop::S, at), (fx)1);
        mv_.touch_ox = m.ox;
        mv_.touch_oy = m.oy;
        mv_.touch_dx = mv_.touch_dy = 0;
    } else if (pivots) {
        mv_.touch_part = 2;
        mv_.touch_dx = fx_int(fx_round(move_.at(Part::Pivots, Prop::X, at)));
        mv_.touch_dy = fx_int(fx_round(move_.at(Part::Pivots, Prop::Y, at)));
    }
    if (!bar)
        np_touch_down(e);
}

void App::move_touch(Event& e)
{
    bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
    if (!touch || mv_.touch_part < 0)
        return;
    prof::Scope pt(prof::MoveTouch);
    Scope scope(stack_.empty() ? Fit::Std : page_fit(top()), "move");
    fx x = to_px(e.x), y = to_px(e.y);
    if (mv_.touch_part == 1) {
        x = mv_.touch_ox + fx_div(x - mv_.touch_dx - mv_.touch_ox, mv_.touch_s);
        y = mv_.touch_oy + fx_div(y - mv_.touch_dy - mv_.touch_oy, mv_.touch_s);
    } else {
        x -= mv_.touch_dx;
        y -= mv_.touch_dy;
    }
    e.x = fx_div(x, ppu());
    e.y = fx_div(y, ppu());
    if (e.kind == Ev::TouchUp)
        mv_.touch_part = -1;
}

bool App::np_ends(MoveKind k, MoveCtx& m, MoveEnds& e)
{
    m.np = true;
    m.np_form = np_req_;
    bool t8 = k == MoveKind::T8;
#ifdef FD_BOARD_A105
    np_under_kept_ = false;
#endif
    m.leave_opaque = t8 || m.np_form == NpForm::Page;
    m.arrive_opaque = t8;
    m.np_mask_owed = !board::kMoveMaskResident && !t8;
    m.leave = t8 ? 1 : 0;
    m.arrive = t8 ? 0 : 1;
    m.zoom.clear();
    e.zoom = e.pivots = e.grounds = false;
    e.np_form = m.np_form;
    e.np_cut = !mode_on(tok::motion_npIn, "turn");
    m.np_slices = std::max(1, tok::motion_npSlices >> kFxBits);
    int due = t8 ? ms(tok::motion_t8OutEnd) + ms(tok::motion_npDark) : PageMove::np_ink();
    int frames = std::max(1, due * 3 / 50);
    m.np_per = (m.np_slices + frames - 1) / frames;
    np_.part_rects(m.np_part);
    Scope scope(Fit::Std, "move");
    auto whole = [](fx u) { return fx_round(to_px(u)); };
    auto eye = [](fx r) { return fx_round(fx_mul(r, fx_int(kPortraitH))); };
    m.np_d = std::max(1, whole(tok::motion_perspective));
    m.np_hinge = whole(tok::motion_t8OutHinge);
    m.np_eye = eye(t8 ? tok::motion_t8OutEye : tok::motion_t7Eye);
    m.np_pd = std::max(1, whole(tok::motion_t7Persp));
    m.np_peye = eye(tok::motion_t7EyeY);
    m.np_cx = fx_round(fx_mul(tok::motion_t7EyeX, fx_int(kPortraitW)));
    m.np_in_eye = eye(tok::motion_t8InEye);
    m.np_in_d = std::max(1, whole(tok::motion_t8InD));
    m.np_paned = std::max(1, whole(tok::motion_t7PaneD));
    int x1 = std_px(tok::qpEdge), x2 = std_px(tok::qpEdge + tok::qpTile + tok::qpGutter), side = std_px(tok::qpTile);
    m.np_col1 = {x1, 0, x1 + side, kPortraitH};
    m.np_col2 = {x2, 0, x2 + side, kPortraitH};
    m.np_pane = qp_.panel();
    if (m.np_form == NpForm::Front) {
        Rect r = menu_sprite_.r;
        m.np_peek_r = {std::max(r.x0, m.np_pane.x1), r.y0, r.x1, r.y1};
    } else if (t8 && !m.to_home) {
#ifdef FD_BOARD_A105
        PrepStamp under = prep_stamp(m.to);
        under.gen = 0;
        if (!np_under_.buf.pix.empty() && np_under_stamp_ == under && np_under_.buf.w == layer_[0].buf.w &&
            np_under_.buf.h == layer_[0].buf.h) {
            std::swap(layer_[0].buf.pix, np_under_.buf.pix);
            layer0_gen_++;
            np_under_kept_ = true;
            m.np_slice = m.np_slices;
            m.np_whole = true;
        }
#endif
        int y[MoveCtx::kBands + 1] = {}, n = 0;
        {
            Scope ps(page_fit(m.to), "move");
            if (m.to == PageId::Settings)
                n = settings_.bands(y, MoveCtx::kBands);
            else if (ListView* v = list_view(m.to))
                n = v->cell_x.empty() ? v->bands(y, MoveCtx::kBands) : 0;
        }
        int hy = std::min(std_px(tok::pivotTop), kPortraitH);
        int top = n > 0 ? std::clamp(y[0], hy, kPortraitH) : kPortraitH, head = hy;
        auto band = [&](int y0, int y1, Part p) {
            if (y1 <= y0)
                return;
            m.np_bands.push_back({0, y0, kPortraitW, y1});
            m.np_legs.push_back(p);
        };
        band(0, hy, Part::NpUHeader);
        if (m.to == PageId::Album) {
            int art = std::clamp(album_.art_rect().y0, hy, top);
            int mid = std::clamp((px(tok::npTextTop) + px(tok::npAlbumBaseline)) / 2, hy, art);
            band(hy, mid, Part::NpUArtist);
            band(mid, art, Part::NpUHeader);
            head = art;
        }
        band(head, top, Part::NpUnder);
        static constexpr Part kRows[] = {Part::NpURow0, Part::NpURow1, Part::NpURow2, Part::NpURow3, Part::NpURows};
        constexpr int kLast = (int)(sizeof kRows / sizeof kRows[0]) - 1;
        for (int i = 0; i < n; i++) {
            int y0 = std::max(y[i], top), y1 = i + 1 == n ? kPortraitH : std::max(y[i + 1], y0);
            band(y0, y1, kRows[std::min(i, kLast)]);
        }
    }
    if (!t8) {
        np_.hold_lines(true, now_);
        m.np_ring_owed = m.np_strips_owed = true;
        m.np_clock = status_clock_;
        m.np_pct = status_percent_;
        m.np_vol = status_volume_;
        m.np_bat = battery_;
    }
#ifdef FD_BOARD_A105
    if (t8) {
        np_under_ = Layer(0, 0);
        np_t8_gen_++;
        if (!m.np_whole) {
            m.np_slices = 8;
            m.np_per = 1;
            m.np_slice = 0;
        }
    }
#endif
    return true;
}

void App::np_ring_render()
{
    MoveCtx& m = mv_;
    const BackRing& r = kNpBackRing;
    int s = 0, ox = 0, oy = 0;
    {
        Scope scope(Fit::Std, "backring");
        int d = px(r.size);
        s = d + px(r.size / 2) - d / 2;
        ox = px(r.x + r.size / 2) - px(r.size / 2);
        oy = px(r.y + r.size / 2) - px(r.size / 2);
    }
    if (np_ring_.buf.w != s || np_ring_.buf.h != s)
        np_ring_ = Layer(s, s);
    np_ring_renders_++;
#ifdef FD_BOARD_A105
    ring_gen_++;
#endif
    Canvas c(np_ring_);
    c.ground(c.surface().rect(), tok::color_bg);
    draw_back_ring(c, glyphs_, false, 0, BackRing{r.size, 0, 0, r.stroke, r.glyph});
    m.np_ring = {ox, oy, ox + s, oy + s};
}

bool App::np_slice(int64_t at, bool all)
{
    MoveCtx& m = mv_;
    if (!m.np)
        return false;
    bool t8 = move_.kind() == MoveKind::T8;
    int64_t e = at - move_.t0();
    if (!t8 && !all && !move_.clocked())
        return true;
    if (m.np_mask_owed) {
        mask_alloc(content_);
        content_gen_++;
        m.np_mask_owed = false;
        if (!all)
            return true;
    }
    auto setup = [&](bool every) {
        bool did = false;
        if (m.np_ring_owed) {
            np_ring_render();
            m.np_ring_owed = false;
            np_setup_ |= 1;
            did = true;
        }
        if (m.np_strips_owed && (every || !did)) {
            np_.set_clock(&m.np_clock, &m.np_pct, &m.np_vol);
            np_.set_battery(&m.np_bat);
            np_strips_render(true);
            np_.set_battery(&battery_);
            np_.set_clock(&status_clock_, &status_percent_, &status_volume_);
            m.np_strips_owed = false;
            np_setup_ |= 2;
            did = true;
        }
        return did;
    };
    if (m.np_whole) {
        if (!t8) {
            int64_t ink = PageMove::np_ink() + (m.np_late ? ms(tok::motion_npDark) : 0);
            bool did = setup(all || e + 3 * (period_ns_ / 1000000) >= ink);
            if (!did || all)
                np_tick();
            if (np_.art_fading()) {
                Rect a = np_.art_rect();
                fonts_.begin_frame(-1);
                np_band(a.y0, a.y1);
                np_art_rows_ += (uint32_t)std::max(0, a.y1 - a.y0);
                np_marked_ = Rect{0, a.y0, kPortraitW, a.y1};
                fonts_.begin_frame(kGlyphCap);
            }
        }
        return true;
    }
#ifdef FD_BOARD_A105
    if (t8) {
        bool home = m.to_home;
        if (e <= 0 && !all)
            return true;
        uint64_t key = home ? np_home_key(move_.t0()) : 0;
        bool restart = m.np_slice > 0 && key != np_t8_key_;
        if (restart) {
            m.np_slice = 0;
            np_t8_gen_++;
        }
        np_t8_key_ = key;
        layer0_gen_++;
        fonts_.begin_frame(-1);
        int64_t due = ms(tok::motion_t8OutEnd) + ms(tok::motion_npDark) - period_ns_ / 1000000;
        int need = (int)((m.np_slices * e + due - 1) / std::max<int64_t>(1, due));
        int n = all || e >= due ? m.np_slices - m.np_slice
                                : std::min(restart ? 1 : std::max(1, need - m.np_slice), m.np_slices - m.np_slice);
        for (int i = 0; i < n; i++, m.np_slice++) {
            Rect band{0, kPortraitH * m.np_slice / m.np_slices, kPortraitW,
                      kPortraitH * (m.np_slice + 1) / m.np_slices};
            if (home)
                render_snapshot(layer_[0].surface(), move_.t0(), false, false, false, false, band);
            else
                np_band(band.y0, band.y1);
            move_slices_++;
        }
        fonts_.begin_frame(kGlyphCap);
        if (m.np_slice >= m.np_slices) {
            m.np_whole = true;
            move_renders_++;
        }
        return true;
    }
#endif
    int64_t due = (t8 ? ms(tok::motion_t8OutEnd) + ms(tok::motion_npDark) : PageMove::np_ink()) +
                  (m.np_late ? ms(tok::motion_npDark) : 0);
    bool gated = e < np_gate_;
    if (!t8 && !all && art_ask_ns_ && m.np_slice == 0) {
        int64_t lead = (m.np_slices + m.np_per - 1) / m.np_per + 1 + m.np_ring_owed + m.np_strips_owed;
        if (e < due - lead * (period_ns_ / 1000000))
            gated = true;
        else
            np_.hold_art();
    }
    if (!t8 && !m.np_late && e >= due && (gated || m.np_slice + m.np_per < m.np_slices)) {
        m.np_late = true;
        np_shifts_++;
        move_.np_shift(ms(tok::motion_npDark));
        phase_end_ = move_.end_at();
        due += ms(tok::motion_npDark);
    }
    bool rest = all || e >= due, home = t8 && m.to_home;
    if ((gated && e < due) || (home && e < ms(tok::motion_t8OutEnd) && !all))
        return true;
    if (t8)
        layer0_gen_++;
    fonts_.begin_frame(-1);
#ifdef FD_BOARD_A105
    if (m.np_slice == 0)
        up_arrive_ns_ = 0;
    int64_t r0 = prof::mono_ns();
#endif
    if (home) {
        render_snapshot(layer_[0].surface(), move_.t0(), false, false, false);
        m.np_slice = m.np_slices;
    } else {
        int n = rest ? m.np_slices - m.np_slice : std::min(m.np_per, m.np_slices - m.np_slice);
        for (int i = 0; i < n; i++, m.np_slice++) {
            np_band(kPortraitH * m.np_slice / m.np_slices, kPortraitH * (m.np_slice + 1) / m.np_slices);
            move_slices_++;
        }
    }
    fonts_.begin_frame(kGlyphCap);
#ifdef FD_BOARD_A105
    up_arrive_ns_ += prof::mono_ns() - r0;
#endif
    if (m.np_slice >= m.np_slices) {
        m.np_whole = true;
        move_renders_++;
#ifdef FD_BOARD_A105
        up_probe(t8 && m.to_home ? layer_[0] : move_buf(m.arrive), up_arrive_ns_, true);
#endif
    }
    if (m.np_whole && !t8 && rest)
        setup(true);
    return true;
}

LayerRef App::np_arrive_ref()
{
    LayerBuf& b = move_buf(mv_.arrive);
    LayerRef r;
    r.s = b.surface();
    r.mask = mask_of(b);
    r.key = tok::color_bg;
    r.fmt = LayerFmt::Masked;
    r.gen = buf_gen(b);
    return r;
}

void App::np_ahead()
{
    const MoveCtx& m = mv_;
    if (!m.np || !m.np_whole || move_.kind() == MoveKind::T8)
        return;
#ifdef FD_BOARD_A105
    if (gpu_frames())
        return;
#endif
    uint16_t arrive = pane_id(true);
    for (int j = 0; j < move_fr_.n; j++) {
        const Op& o = move_fr_.ops[j];
        if (o.kind == OpKind::Quad && o.layer == arrive && o.id >= kMoveNpPart &&
            o.id < kMoveNpPart + NowPlaying::kParts)
            return;
    }
    static constexpr int kOrder[] = {NowPlaying::kPartArtist,  NowPlaying::kPartAlbum, NowPlaying::kPartTitle,
                                     NowPlaying::kPartRings,   NowPlaying::kPartShuffle, NowPlaying::kPartNext,
                                     NowPlaying::kPartArt};
    FrameScratch& sc = backend_.scratch();
    LayerRef r = np_arrive_ref();
    int rendered = kPortraitH * m.np_slice / std::max(1, m.np_slices);
    bool fading = np_.art_fading();
    prof::Scope pt(prof::MoveTable);
    for (int i : kOrder) {
        int y0 = std::max(m.np_part[i].y0, 0), y1 = std::min(m.np_part[i].y1, r.s.h);
        if (y0 >= y1 || y1 > rendered || (i == NowPlaying::kPartArt && fading) ||
            (y0 < np_marked_.y1 && y1 > np_marked_.y0))
            continue;
        ink_cols_of(sc, r, y0, y1);
        if (sc.ink_frame == sc.frames)
            return;
    }
}

void App::np_band(int y0, int y1)
{
    MoveCtx& m = mv_;
    Rect band{0, y0, kPortraitW, y1};
    if (&move_buf(m.arrive) == &content_) {
        content_gen_++;
#ifdef FD_BOARD_A105
        content_ver_++;
#endif
    }
    Canvas c = layer_canvas(move_buf(m.arrive));
    c.set_bound(band);
    c.set_clip(band);
    if (move_.kind() == MoveKind::T8) {
        render_page(m.to, c, move_.t0(), false, false, false);
        return;
    }
    NpParts q;
    q.back = 0;
    np_.render(c, now_, false, false, tok::color_bg, q, band);
}

void App::np_tick()
{
    if (!np_owed_ && np_.tick_due(now_))
        np_strips_render(false);
}

void App::np_strips_render(bool status)
{
    MoveCtx& m = mv_;
    const Rect* p = m.np_part;
    Rect t = p[NowPlaying::kPartBar].unite(p[NowPlaying::kPartTimeL]).unite(p[NowPlaying::kPartTimeR]);
    m.np_ticks = t.empty() ? Rect{} : Rect{0, t.y0, kPortraitW, t.y1};
    if (status)
        m.np_status = p[NowPlaying::kPartStatus];
    fonts_.begin_frame(-1);
    if (!m.np_ticks.empty()) {
        int h = m.np_ticks.y1 - m.np_ticks.y0;
        if (np_ticks_.buf.w != kPortraitW || np_ticks_.buf.h != h)
            np_ticks_ = Layer(kPortraitW, h);
#ifdef FD_BOARD_A105
        ticks_gen_++;
#endif
        Canvas c(np_ticks_);
        np_.render_ticks(c, now_, m.np_ticks.y0);
        np_strip_renders_++;
    }
    if (status && m.np_status.y1 > 0) {
        if (np_status_.buf.w != kPortraitW || np_status_.buf.h != m.np_status.y1)
            np_status_ = Layer(kPortraitW, m.np_status.y1);
#ifdef FD_BOARD_A105
        status_gen_++;
#endif
        Canvas c(np_status_);
        np_.render_status(c, now_);
    }
    fonts_.begin_frame(kGlyphCap);
}

namespace {

fx turn_deg(double rad)
{
    double edge = tok::motion_npEdgeOn / 65536.0;
    return (fx)std::lround(std::clamp(rad * 180 / M_PI, -edge, edge) * 65536);
}

fx edge_angle(double x, double to, int hinge, int d)
{
    double X = x - hinge, t = to - hinge;
    if (std::fabs(X) < 0.5 || d <= 0)
        return 0;
    double phi = std::atan2(-t / d, 1.0), r = std::sqrt(1 + t * t / ((double)d * d));
    return turn_deg(phi + (X > 0 ? 1 : -1) * std::acos(std::clamp(t / X / r, -1.0, 1.0)));
}

}

Xform App::np_cam(Part p, int d, int64_t at) const
{
    const MoveCtx& m = mv_;
    Xform xf;
    int slide = fx_round(move_.at(p, Prop::X, at));
    xf.angle = move_.at(p, Prop::R, at);
    xf.hinge = fx_round(move_.at(p, Prop::PX, at));
    xf.x = fx_int(slide);
    xf.d = d;
    xf.eye = m.np_peye;
    xf.cam = true;
    xf.cx = m.np_cx - slide;
    return xf;
}

Xform App::np_under_xf(int64_t at) const
{
    const MoveCtx& m = mv_;
    const PageMove& v = move_;
    Xform xf;
    xf.d = m.np_d;
    xf.eye = m.np_in_eye;
    if (m.np_form == NpForm::Front) {
        fx l = v.at(Part::NpUnder, Prop::X, at), r = v.at(Part::NpEdge, Prop::X, at);
        xf.x = fx_int(fx_round(l));
        xf.hinge = m.np_col1.x0;
        xf.angle = edge_angle(m.np_col2.x1, m.np_col2.x1 + (r - l) / 65536.0, xf.hinge, xf.d);
    } else if (m.to_home) {
        xf = np_cam(Part::NpUnder, m.np_pd, at);
    } else {
        xf.d = m.np_in_d;
        xf.angle = v.at(Part::NpUnder, Prop::R, at);
    }
    return xf;
}

bool App::np_ops(Frame& f, int64_t at)
{
    const MoveCtx& m = mv_;
    if (!m.np)
        return false;
    const PageMove& v = move_;
    f.reset(tok::color_bg, "move", (int)phase_, (int)Over::None, kFrameFull);
    auto quad = [&](uint16_t layer, uint16_t id, Rect src, const Xform& xf, fx a, bool part) {
        int a256 = alpha256(a);
        if (a256 <= 0 || src.empty())
            return;
        if (Op* o = f.add(OpKind::Quad, id)) {
            o->layer = layer;
            o->src = src;
            o->a = a256;
            o->xf = xf;
            o->part = part;
        }
    };
    auto shift = [](fx x, fx y) { return Xform::at(fx_int(fx_round(x)), fx_int(fx_round(y))); };
    auto peek = [&](uint16_t layer) {
        Xform xf = shift(v.at(Part::NpPeek, Prop::X, at), v.at(Part::NpPeek, Prop::Y, at));
        xf.angle = v.at(Part::NpPeek, Prop::R, at);
        if (xf.angle != 0) {
            xf.hinge = m.np_peek_r.x0;
            xf.d = m.np_d;
            xf.eye = (m.np_peek_r.y0 + m.np_peek_r.y1) / 2;
        }
        quad(layer, kMoveNpPeek, m.np_peek_r, xf, v.at(Part::NpPeek, Prop::A, at), true);
    };
    Xform plane;
    plane.d = m.np_d;
    plane.eye = m.np_eye;
    if (v.kind() == MoveKind::T8) {
        plane.angle = v.at(Part::NpOut, Prop::R, at);
        plane.hinge = m.np_hinge;
        quad(kMvLeave, kMoveLeave, kScreen, plane, v.at(Part::NpOut, Prop::A, at), false);
        if (!m.np_whole)
            return true;
        Xform in = np_under_xf(at);
        if (m.np_form == NpForm::Front) {
            peek(kMvArrive);
            quad(kMvArrive, kMoveNpPane, {m.np_col1.x0, 0, m.np_col2.x1, kPortraitH}, in,
                 v.at(Part::NpUnder, Prop::A, at), true);
        } else if (m.to_home) {
            quad(kMvArrive, kMoveNpPane, kScreen, in, v.at(Part::NpUnder, Prop::A, at), true);
        } else {
            for (size_t i = 0; i < m.np_bands.size() && i < m.np_legs.size(); i++)
                quad(kMvArrive, (uint16_t)(kMoveNpUnder + i), m.np_bands[i], in, v.at(m.np_legs[i], Prop::A, at), true);
        }
        return true;
    }
    bool front = m.np_form == NpForm::Front;
    auto leave = [&] {
        Rect src = front ? Rect{m.np_col1.x0, 0, m.np_col2.x1, kPortraitH} : kScreen;
        Xform xf = np_cam(Part::NpLeave, m.np_paned, at);
        int n0 = f.n;
        if (xf.front())
            quad(kMvLeave, kMoveNpPane, src, xf, v.at(Part::NpLeave, Prop::A, at), true);
        LayerRef lr;
        if (front && qp_front_ && f.n > n0 && backend_.scratch().leave_copy && move_src_.layer(pane_id(false), lr) &&
            lr.fmt == LayerFmt::Masked && lr.key == f.ground) {
            Op& o = f.ops[f.n - 1];
            Rect lb = op_bounds(o);
            bool met = false;
            for (int j = 0; j < n0 && !met; j++)
                met = !op_bounds(f.ops[j]).intersect(lb).empty();
            o.copy = !met;
        }
        if (front)
            peek(kMvLeave);
    };
    if (!m.np_whole || m.leave_opaque)
        leave();
    if (!m.np_whole)
        return true;
    static constexpr Part kNpLegs[NowPlaying::kParts] = {Part::NpStatus, Part::NpArtist, Part::NpAlbum, Part::NpIn,
                                                        Part::NpBar,    Part::NpTimeL,  Part::NpTimeR, Part::NpTitle,
                                                        Part::NpNext,   Part::NpShuffle, Part::NpRings};
    Xform np = np_cam(Part::NpIn, m.np_pd, at);
    for (int i = 0; i < NowPlaying::kParts; i++) {
        bool status = i == NowPlaying::kPartStatus,
             tick = i == NowPlaying::kPartBar || i == NowPlaying::kPartTimeL || i == NowPlaying::kPartTimeR;
        quad(status ? kMvNpStatus : tick ? kMvNpTicks : kMvArrive, (uint16_t)(kMoveNpPart + i), m.np_part[i], np,
             v.at(kNpLegs[i], Prop::A, at), true);
    }
    fx s = v.at(Part::NpRing, Prop::S, at);
    Xform ring;
    ring.angle = v.at(Part::NpRing, Prop::R, at);
    ring.hinge = (m.np_ring.x0 + m.np_ring.x1) / 2;
    ring.eye = (m.np_ring.y0 + m.np_ring.y1) / 2;
    ring.d = m.np_d;
    ring.scale = s > 0 ? s : kOne;
    ring.x = fx_mul(kOne - ring.scale, fx_int(ring.hinge)) + v.at(Part::NpRing, Prop::X, at);
    ring.y = fx_mul(kOne - ring.scale, fx_int(ring.eye)) + v.at(Part::NpRing, Prop::Y, at);
    double mx[9];
    ring.forward(mx);
    if (const Hom* h = f.homography(mx)) {
        fx a = v.at(Part::NpRing, Prop::A, at);
        int a256 = alpha256(a);
        if (a256 > 0)
            if (Op* o = f.add(OpKind::Quad, kMoveNpRing)) {
                o->layer = kMvNpRing;
                o->src = m.np_ring;
                o->a = a256;
                o->rgb = kWhite;
                o->xf = Xform::homography(h);
            }
    }
    if (!m.leave_opaque)
        leave();
    return true;
}

void App::np_touch_down(const Event& e)
{
    MoveCtx& m = mv_;
    if (!m.np || !move_.live() || e.kind != Ev::TouchDown || move_.kind() != MoveKind::T8 || !m.np_whole)
        return;
    int64_t at = m.shown;
    if (move_.at(Part::NpUnder, Prop::A, at) <= 0)
        return;
    Xform xf = np_under_xf(at);
    Scope scope(stack_.empty() ? Fit::Std : page_fit(top()), "move");
    double inv[9];
    xf.inverse(inv);
    double x = to_px(e.x) / 65536.0, y = to_px(e.y) / 65536.0, w = inv[6] * x + inv[7] * y + inv[8];
    if (!(w > 0))
        return;
    double u = (inv[0] * x + inv[1] * y + inv[2]) / w, v = (inv[3] * x + inv[4] * y + inv[5]) / w;
    m.touch_part = 2;
    m.touch_dx = to_px(e.x) - (fx)std::lround(u * 65536);
    m.touch_dy = to_px(e.y) - (fx)std::lround(v * 65536);
}

size_t App::content_mask_bytes() const { return mask_size(content_); }
const uint8_t* App::page_mask() { return mask_of(layer_[0]); }

void App::draw_move(int64_t at, Presenter& p)
{
    int64_t wall = at;
    at = move_.frame_time(at);
    mv_.shown = at;
    if (mv_.fade_live && at >= mv_.fade_at + ms(tok::motion_leave)) {
        const MoveCtx& m = mv_;
        auto gone = [&](const WordSet& w) {
            if (w.resident || w.move != m.seq || (w.text != m.fade[0].text && w.text != m.fade[1].text) ||
                w.text == m.word || w.text == m.leave_word || w.text == m.zoom)
                return false;
            word_drop(w);
            return true;
        };
        words_.erase(std::remove_if(words_.begin(), words_.end(), gone), words_.end());
        mv_.fade[0].a = mv_.fade[1].a = 0;
        mv_.fade_live = false;
    }
    if (mv_.morph && at >= mv_.morph_end) {
        auto gone = [&](const WordSet& w) {
            if (w.resident || w.move != mv_.seq || (w.text != mv_.word && w.text != mv_.leave_word))
                return false;
            word_drop(w);
            return true;
        };
        words_.erase(std::remove_if(words_.begin(), words_.end(), gone), words_.end());
    }
    uint32_t g0 = fonts_.rasters(), w0 = word_builds_;
    {
        prof::Scope pw(prof::MoveWords);
        words_tick();
        move_words(at);
    }
    uint32_t g1 = fonts_.rasters();
    np_marked_ = Rect{};
    {
        prof::Scope ps(prof::MoveSlice);
        move_slice(at, false);
    }
    uint32_t g2 = fonts_.rasters();
    move_tables();
    move_ops(move_fr_, at);
    WarpTally wt = fs.warps;
    fs.tally = mv_.np && log_info_on();
    fs.zeros = fs.tally && warptally_;
    move_fr_.run = move_serial();
#ifdef FD_ROT
    p.begin_full();
    {
        prof::Scope pc(prof::MoveCompose);
        Canvas c(p.draw_target());
        move_ok_ = frame_draw(move_fr_, c, move_src_, frame_sc_);
    }
    bool cpu = true, held = false;
#else
    FramePrep none;
    FrameShown shown = show_frame(move_fr_, move_src_, p, wall, none);
    bool cpu = shown == FrameShown::Cpu, held = shown == FrameShown::Held;
    if (cpu)
        move_ok_ = cpu_ok_;
    np_ahead();
#endif
    uint32_t g3 = fonts_.rasters();
    if (g3 != g0)
        log_info("funeos: move glyphs, move %u at +%lld ms: words %u (%u sets), slice %u, ops and draw %u\n", mv_.seq,
                 (long long)(at - move_.t0()), g1 - g0, word_builds_ - w0, g2 - g1, g3 - g2);
    int64_t rel = at - move_.t0();
    if (movecheck_)
        movecheck_lines();
    if (!held)
        if (int64_t d = move_.shown(wall)) {
            mv_.shown += d;
            mv_.morph_end += d;
            phase_start_ += d;
            phase_end_ += d;
        }
    if (cpu) {
        prof::Scope pp(prof::MovePresent);
        if (nav_on()) {
            Canvas c(p.draw_target());
            nav_drawn_ = nav_glyphs(at, 0);
            nav_.draw(c, glyphs_, nav_drawn_, 256);
        }
        p.present(kScreen);
    }
    full_ = true;
    page_full_ = true;
}

Rect App::draw_page(int64_t now, Presenter& p)
{
#ifdef FD_BOARD_A105
    if (gpu_land_skip(p))
        return {};
#endif
    gpu_cpu_tick();
    page_owe_.clear();
    if (press_stale()) {
        page_full_ = true;
        press_drawn_c_ = press_chrome_;
        press_drawn_ = press_chrome_ ? press_chrome_->pressed() : Chrome::kNoPress;
    }
    if (page_full_)
        p.begin_full();
    Canvas c(p.draw_target());
    if (page_full_) {
        if (hub_page(top()))
            hub_at(top()).step(now);
        render_page(top(), c, now, false, false, false);
        page_rows_rest(top(), now);
        page_full_ = false;
        return kScreen;
    }
    return update_page(top(), c, now);
}

void App::overlay_layer(int64_t now)
{
    if (over_ == Over::Jump) {
        if (over_dirty_)
            jump_layer(now);
        over_dirty_ = false;
        return;
    }
    if (over_dirty_ || menu_moving(now)) {
        prof::Scope pl(prof::Layer1);
        over_renders_++;
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc = layer_canvas(layer_[1]);
        if (over_ == Over::Keyboard) {
            kbd_.render(lc, fonts_, false, toast_.visible(now));
            layer_bounds_ = kScreen;
        } else {
            layer_bounds_ = menu_.render(lc, fonts_, now, false);
        }
        fonts_.begin_frame(kGlyphCap);
        over_dirty_ = false;
    }
}

Toast::Place App::toast_place(int64_t now) const
{
    if (mini_)
        return Toast::Top;
    bool dlg = (over_ == Over::Dialog || over_ == Over::Guard) && hold_toast_up(now);
    bool over = (over_ == Over::Sheet || over_ == Over::Keyboard || dlg) && !over_closing_;
    return over || phase_ == Phase::Np || phase_ == Phase::NpEnter ? Toast::Top : Toast::Bottom;
}

namespace {

constexpr uint16_t kOvPage = 1, kOvLayer = 2, kOvCover = 3, kOvGround = 4, kOvDeco = 8, kOvThumb = 12;

}

bool App::OverSrc::layer(uint16_t id, LayerRef& r) const
{
    if (id == kOvPage) {
        r.s = app->layer_[0].surface();
        r.key = tok::color_bg;
        r.fmt = LayerFmt::Opaque;
        r.gen = app->layer0_gen_;
        return true;
    }
    if (id == kOvThumb) {
        if (!app->sthumb_on_ || !app->sthumb_)
            return false;
        LayerBuf& d = *app->sthumb_;
        r.s = d.surface();
        r.mask = mask_of(d);
        r.key = tok::color_bg;
        r.fmt = r.mask ? LayerFmt::Masked : LayerFmt::Opaque;
        r.ox = app->sthumb_at_.x0;
        r.oy = app->sthumb_at_.y0;
        return true;
    }
    if (id >= kOvDeco && id < kOvDeco + JumpGrid::kDecos) {
        int k = id - kOvDeco;
        if (k >= app->jdeco_n_ || !app->jdeco_[k] || app->jdeco_at_[k].empty())
            return false;
        LayerBuf& d = *app->jdeco_[k];
        r.s = d.surface();
        r.mask = mask_of(d);
        r.key = tok::color_bg;
        r.fmt = r.mask ? LayerFmt::Masked : LayerFmt::Opaque;
        r.ox = app->jdeco_at_[k].x0;
        r.oy = app->jdeco_at_[k].y0;
        return true;
    }
    if (id != kOvLayer && id != kOvCover)
        return false;
    LayerBuf& b = panel ? *panel : app->layer_[1];
    r.s = b.surface();
    r.mask = mask_of(b);
    r.key = tok::color_bg;
    r.fmt = id == kOvCover ? LayerFmt::Cover : r.mask ? LayerFmt::Masked : LayerFmt::Opaque;
    return true;
}

bool App::OverSrc::strip(uint16_t id, int row, uint32_t& rgb, int& a) const
{
    if (id != kOvGround || row < 0 || row >= kPortraitH)
        return false;
    rgb = LiveF::unpack(app->lift_ground_.surface().at(0, row));
    a = 256;
    return true;
}

bool App::OverSrc::paint(const Op& o, Canvas& c) const
{
    App& a = *app;
    if (o.id == kOverNav) {
        if (c.clip().empty())
            return true;
        a.paint_band(c);
        a.nav_drawn_ = a.nav_glyphs(a.over_at_, 0);
        a.nav_.draw(c, a.glyphs_, a.nav_drawn_, 256);
        return true;
    }
    if (o.id == kOverToast) {
        a.toast_.draw(c, a.fonts_, a.over_at_);
        return true;
    }
    return false;
}

int App::over_ms(Over k, bool closing) const
{
    if (k == Over::Keyboard)
        return closing ? panel_close_ms() : panel_open_ms();
    if (k == Over::Sheet)
        return closing ? sheet_out_ms() : sheet_in_ms();
    if (k == Over::Dialog || k == Over::Guard)
        return ms(closing ? tok::motion_dialogHide : tok::motion_dialog);
    if (closing)
        return jump_lead() + std::max({ms(tok::motion_jumpCloseIn), ms(tok::motion_jumpOut),
                                       ms(tok::motion_jumpPageInDelay + tok::motion_jumpPageIn)});
    return jump_lead() + std::max(ms(tok::motion_jumpPageOut),
                                  ms(tok::motion_jumpInDelay) +
                                      std::max(ms(tok::motion_jumpRiseIn), ms(tok::motion_jumpIn)));
}

int App::overlay_dur() const
{
    if (over_ == Over::Sheet && over_closing_)
        return sheet_out_ms(sheet_from_);
    if (over_ != Over::Keyboard && over_closing_ && back_ms_ >= 0)
        return back_ms_;
    return over_ms(over_, over_closing_);
}

App::JumpLook App::jump_look(int64_t e) const
{
    Scope scope(Fit::Kept, "jump");
    JumpLook l;
    int64_t t = e - jump_lead();
    if (!over_closing_) {
        int64_t r = t - ms(tok::motion_jumpInDelay);
        l.page = kOne - curve(Curve::ExpOut6, progress(t, ms(tok::motion_jumpPageOut)));
        l.dy = fx_round(fx_mul(kOne - curve(Curve::EaseOut, progress(r, ms(tok::motion_jumpRiseIn))),
                               to_px(tok::jumpPitch)));
        l.alpha = curve(Curve::EaseOut, progress(r, ms(tok::motion_jumpIn)));
        return l;
    }
    fx rise = curve(Curve::EaseOut, progress(t, ms(tok::motion_jumpCloseIn)));
    l.dy = fx_round(fx_lerp(fx_int(jump_dy0_), -to_px(tok::motion_jumpCloseRise), rise));
    l.alpha = fx_mul(jump_a0_, kOne - curve(Curve::CubicOut, progress(t, ms(tok::motion_jumpOut))));
    l.page = fx_lerp(jump_p0_, kOne, progress(t - ms(tok::motion_jumpPageInDelay), ms(tok::motion_jumpPageIn)));
    return l;
}

PanelLook App::kb_look(int64_t e) const
{
    return over_closing_ ? panel_close(e, kb_from_) : panel_open(e, panel_hidden());
}

void App::over_tail_ops(Frame& f, bool toast)
{
    if (bar_over())
        if (Op* o = f.add(OpKind::Paint, kOverNav)) {
            o->src = o->bounds = NavBar::band();
            o->clip = kNoClip;
        }
    if (toast)
        if (Op* o = f.add(OpKind::Paint, kOverToast)) {
            o->src = o->bounds = toast_.rect();
            o->clip = kNoClip;
        }
}

void App::overlay_ops(Frame& f, int64_t now, int64_t e, bool toast, bool& done)
{
    overlay_layer(now);
    int dur = overlay_dur();
    done = e >= dur;
    bool rest = !over_closing_ && done;
    f.reset(tok::color_bg, "overlay", phase_ == Phase::Home ? -1 : (int)phase_, (int)over_, 0);
    auto quad = [&](uint16_t id, uint16_t layer, Rect src, Xform xf, int a) {
        Op* o = f.add(OpKind::Quad, id);
        if (o) {
            o->layer = layer;
            o->src = src;
            o->xf = xf;
            o->a = a;
            o->rest = rest;
        }
        return o;
    };
    auto fill = [&](uint16_t id, Rect r, uint32_t rgb, int a) {
        Op* o = f.add(OpKind::Fill, id);
        if (o) {
            o->src = r;
            o->rgb = rgb;
            o->a = a;
            o->rest = rest;
        }
        return o;
    };
    auto around = [&](uint16_t id, uint16_t more, uint16_t layer, Rect src, Xform xf, int a, Rect hole) {
        const Rect bands[4] = {{0, 0, kPortraitW, hole.y0},
                               {0, hole.y1, kPortraitW, kPortraitH},
                               {0, hole.y0, hole.x0, hole.y1},
                               {hole.x1, hole.y0, kPortraitW, hole.y1}};
        for (int k = 0; k < 4; k++)
            if (Op* o = quad(k ? (uint16_t)(more + k - 1) : id, layer, src, xf, a))
                o->clip = bands[k];
    };
    auto lifted = [&] {
        int ldy = lift_page_dy(), y1 = std::min(lift_band_.y1, kPortraitH);
        if (ldy <= 0 || y1 <= lift_band_.y0)
            return;
        Rect band{0, lift_band_.y0, kPortraitW, y1};
        fill(kOverBand, band, tok::color_bg, 256);
        if (Op* o = quad(kOverBandPage, kOvPage, Rect{0, band.y0 + ldy, kPortraitW, lift_band_.y1},
                         Xform::at(0, -fx_int(ldy)), 256))
            o->clip = band;
        if (Op* o = f.add(OpKind::Strip, kOverGround)) {
            o->layer = kOvGround;
            o->src = kScreen;
            o->clip = Rect{0, std::max(band.y0, lift_band_.y1 - ldy), kPortraitW, y1};
            o->rest = rest;
        }
    };
    int b = menu_.bottom_px();
    if (over_ == Over::Sheet) {
        SheetLook l = over_closing_ ? sheet_out(e, sheet_from_) : sheet_in(e);
        int h = menu_.panel_h(), dy = fx_round(fx_mul(kOne - l.rise, fx_int(h))), a = alpha256(l.alpha);
        quad(kOverPage, kOvPage, kScreen, Xform{}, 256);
        lifted();
        fill(kOverScrim, kScreen, tok::color_bg, alpha256(fx_mul(l.scrim, tok::motion_sheetScrim)));
        Rect pr{0, b - h, kPortraitW, b};
        Xform sx = Xform::at(0, fx_int(dy));
        if (sheet_thumb(now, pr)) {
            Rect hole{sthumb_at_.x0, sthumb_at_.y0 + dy, sthumb_at_.x1, sthumb_at_.y1 + dy};
            around(kOverPanel, kOverPanelBand, kOvLayer, pr, sx, a, hole);
            quad(kOverThumb, kOvThumb, sthumb_at_, sx, a);
        } else {
            quad(kOverPanel, kOvLayer, pr, sx, a);
        }
    } else if (over_ == Over::Keyboard) {
        PanelLook l = kb_look(e);
        int kdy = 0;
        {
            Scope scope(Fit::Kept, "kbd");
            kdy = px(l.dy);
        }
        quad(kOverPage, kOvPage, kScreen, Xform{}, 256);
        lifted();
        fill(kOverScrim, kScreen, tok::color_bg, alpha256(fx_mul(l.alpha, tok::motion_sheetScrim)));
        quad(kOverPanel, kOvLayer, Rect{0, 0, kPortraitW, b}, Xform::at(0, fx_int(kdy)), alpha256(l.alpha));
    } else if (over_ == Over::Dialog || over_ == Over::Guard) {
        bool back = over_closing_ && back_ms_ >= 0;
        fx t = progress(e, back ? ms(tok::motion_dialogHide) : dur);
        fx pop = curve(Curve::Pop, t);
        fx o = !over_closing_ ? pop : back ? fx_mul(back_o_, kOne - pop) : kOne - pop;
        fx s = !over_closing_ ? fx_lerp(tok::motion_dialogScale, kOne, curve(Curve::BezierPop, t))
               : back         ? back_from_
                              : kOne;
        fx cx = fx_int(kPortraitW / 2) + kHalf, cy = fx_int(kPortraitH / 2) + kHalf;
        Xform xf = Xform::at(cx - fx_mul(s, cx), cy - fx_mul(s, cy));
        xf.scale = s;
        quad(kOverPage, kOvPage, kScreen, Xform{}, 256);
        fill(kOverScrim, kScreen, tok::color_bg, alpha256(fx_mul(o, tok::motion_dialogScrim)));
        if (Op* q = quad(kOverPanel, kOvCover, layer_bounds_, xf, alpha256(o)))
            q->rgb = kWhite;
    } else {
        JumpLook l = jump_look(e);
        int ga = alpha256(l.alpha), pa = alpha256(l.page);
        Xform gx = Xform::at(0, fx_int(l.dy));
        if (pa > 0)
            quad(kOverPage, kOvPage, kScreen, Xform{}, pa);
        if (!over_moving_) {
            quad(kOverPanel, kOvLayer, kScreen, gx, ga);
            for (int k = 0; k < jdeco_n_; k++)
                if (!jdeco_at_[k].empty())
                    quad((uint16_t)(kOverDeco + k), (uint16_t)(kOvDeco + k), jdeco_at_[k], gx, ga);
        } else if (!over_closing_ && jfocus_ && jdeco_n_ > 0 && !jdeco_at_[0].empty()) {
            const Rect& r = jdeco_at_[0];
            around(kOverPanel, kOverGridBand, kOvLayer, kScreen, gx, ga, Rect{r.x0, r.y0 + l.dy, r.x1, r.y1 + l.dy});
            quad(kOverDeco, kOvDeco, r, gx, ga);
        } else {
            quad(kOverPanel, kOvLayer, kScreen, gx, ga);
        }
        Thumb th = jump_.track_thumb(now);
        if (th.on())
            fill(kOverThumb, Rect{th.r.x0, th.r.y0 + l.dy, th.r.x1, th.r.y1 + l.dy}, kWhite,
                 alpha256(fx_mul(th.a, l.alpha)));
    }
    over_tail_ops(f, toast);
}

void App::pull_ops(Frame& f, const PullDown& pd, int64_t now)
{
    Scope scope(Fit::Kept, "pull");
    PanelLook l = pd.look(now);
    f.reset(tok::color_bg, "pull", phase_ == Phase::Home ? -1 : (int)phase_, (int)Over::PullDown, 0);
    if (Op* o = f.add(OpKind::Quad, kOverPage)) {
        o->layer = kOvPage;
        o->src = kScreen;
    }
    if (Op* o = f.add(OpKind::Fill, kOverScrim)) {
        o->src = kScreen;
        o->rgb = tok::color_black;
        o->a = alpha256(fx_mul(l.alpha, tok::scrim_overlay_alpha));
    }
    if (Op* o = f.add(OpKind::Quad, kOverPanel)) {
        o->layer = kOvLayer;
        o->src = kScreen;
        o->xf = Xform::at(0, -fx_int(px(l.dy)));
        o->a = alpha256(l.alpha);
    }
}

void App::over_show(Presenter& p, int64_t now, Rect clip)
{
    over_at_ = now;
    over_fr_.damage = clip;
#ifdef FD_ROT
    if (whole(clip))
        p.begin_full();
    else
        p.begin_cover(clip);
    {
        Canvas c(p.draw_target());
        c.set_clip(clip);
        frame_draw(over_fr_, c, over_src_, frame_sc_);
    }
    p.present(clip);
#else
    FramePrep none;
    FrameShown shown = show_frame(over_fr_, over_src_, p, now, none);
    if (shown == FrameShown::Cpu)
        p.present(over_fr_.damage.empty() ? kScreen : over_fr_.damage);
    else if (shown == FrameShown::Held)
        over_dirty_ = true;
#endif
}

std::string App::jump_key(const bool* avail, int section, fx bottom) const
{
    std::string k(avail, avail + kSectionCount);
    k += std::to_string(section) + ":" + std::to_string(bottom) + ":" + std::to_string(jump_.offset()) + ":" +
         std::to_string(ppu());
    return k;
}

std::string App::kb_key(const KbRequest& r, bool toast, fx bottom)
{
    return r.title + '\x1f' + r.initial + '\x1f' + r.hint + '\x1f' + r.extras + '\x1f' + r.unit + '\x1f' +
           std::to_string((int)r.target) + ":" + std::to_string((int)r.kind) + ":" + std::to_string(r.min) + ":" +
           std::to_string(r.max) + ":" + std::to_string(r.decimals) + ":" + std::to_string(toast) + ":" +
           std::to_string(bottom) + ":" + std::to_string(ppu()) + ":" + std::to_string(accent()) + ":" +
           std::to_string(accent_off());
}

std::string App::search_open_word() const
{
    if (search_query_.empty())
        return {};
    std::shared_ptr<const SearchHits> h = search_hits(search_query_);
    return h ? search_word(*h) : std::string();
}

KbRequest App::search_request() const
{
    KbRequest r;
    r.target = KbTarget::Search;
    r.title = "search";
    r.initial = search_query_;
    r.min = 1;
    r.max = kSearchMaxBytes;
    return r;
}

void App::jump_prepare(int64_t now)
{
    prep1_ = {};
    if constexpr (board::kPressArrive)
        return;
    if (over_ != Over::None || phase_ != Phase::Page || !hub_page(top()) || storage_)
        return;
    ensure_sprites(now);
    bool avail[kSectionCount];
    hub_at(top()).sections(avail);
    int section = hub_at(top()).focus_section();
    fx bottom = surface_bottom();
    jump_.set_bottom(bottom, ppu());
    jump_.open(avail, section);
    uint32_t epoch = fonts_.owed_epoch();
    {
        prof::Scope pl(prof::Layer1);
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc = layer_canvas(layer_[1]);
        jump_.render(lc, fonts_, now);
        fonts_.begin_frame(kGlyphCap);
    }
    over_preps_++;
    if (fonts_.owed_epoch() != epoch) {
        jgrid_key_.clear();
        return;
    }
    jgrid_gen_ = layer1_gen_;
    jgrid_key_ = jgrid_key();
    {
        Scope scope(Fit::Kept, "jump");
        jgrid_px_ = jump_.pos_px();
    }
    prep1_ = {Over::Jump, layer1_gen_, jump_key(avail, section, bottom)};
}

void App::search_prepare(int64_t now)
{
    prep1_ = {};
    if constexpr (board::kPressArrive)
        return;
    if (over_ != Over::None || phase_ != Phase::Page || storage_ || kbd_.active())
        return;
    ensure_sprites(now);
    fx bottom = surface_bottom();
    bool toast = toast_.visible(now);
    KbRequest r = search_request();
    std::string word = search_open_word();
    std::string key = kb_key(r, toast, bottom) + '\x1f' + word;
    Keyboard k = kbd_;
    k.set_bottom(bottom, ppu());
    k.open(std::move(r));
    k.set_word(word);
    uint32_t epoch = fonts_.owed_epoch();
    {
        prof::Scope pl(prof::Layer1);
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc = layer_canvas(layer_[1]);
        k.render(lc, fonts_, false, toast);
        fonts_.begin_frame(kGlyphCap);
    }
    over_preps_++;
    if (fonts_.owed_epoch() == epoch)
        prep1_ = {Over::Keyboard, layer1_gen_, std::move(key)};
}

void App::pull_layer_prep(int64_t now)
{
    prep1_ = {};
    if constexpr (board::kPressArrive)
        return;
    if (over_ != Over::None || storage_ || phase_ != Phase::Page || stack_.empty())
        return;
    PullDown pd = pull_;
    pd.set(pulldown_info(now));
    pd.open(now);
    uint32_t epoch = fonts_.owed_epoch();
    {
        prof::Scope pl(prof::Layer1);
        fonts_.begin_frame(-1);
        menu_scratch();
        Canvas lc = layer_canvas(layer_[1]);
        pd.render(lc, fonts_, glyphs_, now);
        fonts_.begin_frame(kGlyphCap);
    }
    over_preps_++;
    pull_prep_ = pd.info();
    if (fonts_.owed_epoch() == epoch)
        prep1_ = {Over::PullDown, layer1_gen_, ""};
}

std::string App::jgrid_key() const
{
    std::string k;
    for (int i = 0; i < kSectionCount; i++)
        k += jump_.has(i) ? '1' : '0';
    k += ":" + std::to_string(surface_bottom()) + ":" + std::to_string(ppu());
    return k;
}

void App::jump_layer(int64_t now)
{
    prof::Scope pl(prof::Layer1);
    std::string key = jgrid_key();
    int to = 0;
    {
        Scope scope(Fit::Kept, "jump");
        to = jump_.pos_px();
    }
    int d = to - jgrid_px_;
    bool valid = jgrid_gen_ == layer1_gen_ && key == jgrid_key_;
    if (valid && d == 0) {
        jump_decos(now);
        return;
    }
    bool band = std::is_same_v<LiveL, Rows> && valid && std::abs(d) < kPortraitH;
    uint32_t epoch = fonts_.owed_epoch();
    fonts_.begin_frame(-1);
    menu_scratch();
    {
        Canvas lc = layer_canvas(layer_[1]);
        if (band) {
            Surface s = layer_[1].surface();
            uint8_t* m = mask_of(layer_[1]);
            int keep = kPortraitH - std::abs(d), from = d > 0 ? d : 0, at = d > 0 ? 0 : -d;
            std::memmove(s.px + s.index(0, at), s.px + s.index(0, from), (size_t)keep * s.stride * sizeof(Pix));
            if (m)
                std::memmove(m + s.index(0, at), m + s.index(0, from), (size_t)keep * s.stride);
            lc.set_clip(d > 0 ? Rect{0, keep, kPortraitW, kPortraitH} : Rect{0, 0, kPortraitW, -d});
            over_bands_++;
        } else {
            over_renders_++;
        }
        jump_.render(lc, fonts_, now);
    }
    fonts_.begin_frame(kGlyphCap);
    layer_bounds_ = kScreen;
    jgrid_gen_ = layer1_gen_;
    jgrid_px_ = to;
    jgrid_key_ = fonts_.owed_epoch() == epoch ? std::move(key) : std::string();
    jump_decos(now);
}

Rect App::jump_damage() const
{
    Rect d = jump_.thumb_rect();
    for (int k = 0; k < jdeco_n_; k++)
        d = d.unite(jdeco_at_[k]);
    return d;
}

bool App::sheet_thumb(int64_t now, Rect panel)
{
    Thumb th = menu_.track_thumb(now);
    Rect r = th.r.intersect(panel).intersect(kScreen);
    sthumb_on_ = th.on() && !r.empty();
    if (!sthumb_on_)
        return false;
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    if (!sthumb_ || sthumb_->surface().w < w || sthumb_->surface().h < h)
        sthumb_ = std::make_unique<LayerBuf>(w, h);
    Surface from = layer_[1].surface(), to = sthumb_->surface();
    const uint8_t* fm = mask_of(layer_[1]);
    uint8_t* tm = mask_of(*sthumb_);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            to.at(x, y) = from.at(r.x0 + x, r.y0 + y);
            if (fm && tm)
                tm[to.index(x, y)] = fm[from.index(r.x0 + x, r.y0 + y)];
        }
    Canvas c = layer_canvas(*sthumb_);
    c.set_clip(Rect{0, 0, w, h});
    c.blend(Rect{0, 0, w, h}, kWhite, alpha256(th.a));
    sthumb_at_ = r;
    return true;
}

void App::jump_decos(int64_t now)
{
    int items[JumpGrid::kDecos];
    deco_dirty_ = false;
    jdeco_n_ = jump_.decos(items);
    jfocus_ = jdeco_n_ > 0 && !jump_.lifted() && items[0] == jump_.focus();
    bool open = over_ == Over::Jump && over_moving_ && !over_closing_;
    fonts_.begin_frame(-1);
    for (int k = 0; k < jdeco_n_; k++) {
        Rect r = jump_.deco_rect(items[k]);
        jdeco_at_[k] = r;
        if (r.empty())
            continue;
        int w = r.x1 - r.x0, h = r.y1 - r.y0;
        std::unique_ptr<LayerBuf>& l = jdeco_[k];
        if (!l || l->surface().w < w || l->surface().h < h)
            l = std::make_unique<LayerBuf>(w, h);
        Canvas c = layer_canvas(*l);
        c.set_clip(Rect{0, 0, w, h});
        jump_.render_deco(c, fonts_, items[k], now, r.x0, r.y0, !(open && jfocus_ && k == 0));
    }
    fonts_.begin_frame(kGlyphCap);
}

bool App::prep_take(Over kind, const std::string& key)
{
    bool ok = prep1_.kind == kind && prep1_.gen == layer1_gen_ && prep1_.key == key;
    prep1_ = {};
    if (!ok)
        return false;
    over_dirty_ = false;
    layer_bounds_ = kScreen;
    return true;
}

void App::adjust_ops(int64_t now, Presenter& p)
{
    if (!adj_hud_.visible(now)) {
        adj_ = Adj::None;
        adj_hud_.drop();
        over_ = Over::None;
        full_redraw();
        frame_at(now, p);
        return;
    }
    bool toast = toast_.moving(now) || toast_drawn_ != toast_.visible(now);
    if (over_dirty_ || toast || adj_hud_.moving(now)) {
        fonts_.begin_frame(-1);
        p.begin_full();
        adjust_frame(over_fr_, now);
        {
            Canvas c(p.draw_target());
            HudSrc src = hud_src(true);
            cpu_ok_ = frame_draw(over_fr_, c, src, frame_sc_);
        }
        toast_drawn_ = toast_.visible(now);
        if (toast_drawn_) {
            Canvas c(p.draw_target());
            toast_.draw(c, fonts_, now);
        }
        fonts_.begin_frame(kGlyphCap);
        p.present(kScreen);
        over_dirty_ = false;
    }
}

void App::vol_ops(int64_t now, Presenter& p)
{
    if (!vol_.visible(now)) {
        mini_hide_ = mini_hide_ || mini_;
        vol_.release();
        over_ = Over::None;
        full_redraw();
        if (!mini_)
            frame_at(now, p);
        return;
    }
    vol_behind(now);
    if (vol_track(now))
        over_dirty_ = true;
    bool toast = mini_ && (toast_.moving(now) || toast_drawn_ != toast_.visible(now) || mini_press_.stale(now));
    if (over_dirty_ || vol_.moving(now) || toast) {
        fonts_.begin_frame(-1);
        p.begin_full();
        if (mini_) {
            layer0_gen_++;
            Canvas(layer_[0].surface()).fill(kScreen, tok::color_black);
        }
        vol_frame(over_fr_, now, false);
        {
            Canvas c(p.draw_target());
            HudSrc src = hud_src(false);
            cpu_ok_ = frame_draw(over_fr_, c, src, frame_sc_);
        }
        if (mini_) {
            mini_caption(p.draw_target(), now);
            toast_drawn_ = toast_.visible(now);
            if (toast_drawn_) {
                Canvas c(p.draw_target());
                toast_.draw(c, fonts_, now);
            }
        }
        fonts_.begin_frame(kGlyphCap);
        p.present(kScreen);
        over_dirty_ = false;
    }
}

void App::draw_overlay(int64_t now, Presenter& p)
{
    gpu_cpu_tick();
    if (over_ == Over::Jump && jump_.advance(now))
        over_dirty_ = true;
    if (over_ == Over::PullDown) {
        if (!pull_.visible(now)) {
            drop_pulldown();
            frame_at(now, p);
            return;
        }
        Rect d = over_dirty_ ? kScreen : pull_.dirty(now);
        PanelLook l = pull_.look(now);
        bool slid = over_dirty_ || l.dy != pull_drawn_.dy || l.alpha != pull_drawn_.alpha;
        if (d.empty() && !slid)
            return;
        if (!d.empty()) {
            over_renders_++;
            fonts_.begin_frame(-1);
            menu_scratch();
            Canvas lc = layer_canvas(layer_[1]);
            pull_.render(lc, fonts_, glyphs_, now, d);
            fonts_.begin_frame(kGlyphCap);
        }
        pull_drawn_ = l;
        pull_ops(over_fr_, pull_, now);
        over_show(p, now, slid ? kScreen : d);
        over_dirty_ = false;
        return;
    }
    if (over_ == Over::Adjust) {
        adjust_ops(now, p);
        return;
    }
    if (over_ == Over::Volume) {
        vol_ops(now, p);
        return;
    }
    bool done = false;
    if (over_moving_) {
        if (lift_open_ && !over_closing_)
            lift_opener(now);
        if (lifting_ && lift_ && over_closing_) {
            EqPane* q = phase_ == Phase::Page ? eq_pane() : nullptr;
            bool settings = phase_ == Phase::Page && top() == PageId::Settings && lift_ == &settings_.scroll();
            bool shown = (settings || (q && lift_ == &q->list().scroll())) && !kbd_.active();
            if (!shown || (over_ != Over::Sheet && over_ != Over::Keyboard)) {
                lift_->drop(now, 0, Curve::EaseIn);
                lifting_ = false;
                if (shown)
                    snapshot_lift_end(now);
            } else if (lift_owed_) {
                snapshot_lift_end(now);
                lift_band_ = settings ? Rect{0, px(tok::page_contentTop), kPortraitW, px(content_bottom())}
                                      : Rect{0, px(q->list().top()), kPortraitW, px(q->list().bottom())};
                Canvas gc(lift_ground_.surface());
                page_ground(gc, {0, 0, 1, kPortraitH});
            }
            lift_owed_ = false;
        }
        if (lifting_ && lift_) {
            lifting_ = lift_->step(now) && lift_->moving();
            if (!over_closing_) {
                snapshot_page(now, false, over_ == Over::Sheet);
                fonts_.begin_frame(kGlyphCap);
            }
        }
        bool dlg = over_ == Over::Dialog || over_ == Over::Guard, hold = dlg && hold_toast_up(now);
        bool drawn = ((over_ == Over::Keyboard || over_ == Over::Sheet) && toast_.visible(now)) || hold;
        if (!over_closing_ && now - over_start_ >= overlay_dur()) {
            done = true;
        } else {
            overlay_ops(over_fr_, now, now - over_start_, drawn, done);
            over_show(p, now);
            if (dlg)
                hold_drawn_ = hold;
        }
        if (!done)
            return;
        if (!overlay_settle(now)) {
            if (EqPane* q = over_ == Over::None ? eq_pane() : nullptr)
                q->run_rows(now);
            return;
        }
    }
    if (rise_end_ < 0 && bar_kind())
        rise_end_ = std::max(now, over_start_ + overlay_dur());
    if (over_ == Over::Jump && !over_dirty_ && !jump_.moving() &&
        (deco_dirty_ || jump_.animating(now) || jump_.thumb_stale(now))) {
        Rect d = jump_damage();
        if (deco_dirty_ || jump_.animating(now))
            jump_decos(now);
        overlay_ops(over_fr_, now, kSettled, false, done);
        d = d.unite(jump_damage());
        if (bar_over() && !d.intersect(NavBar::band()).empty())
            d = d.unite(NavBar::band());
        over_show(p, now, d);
        return;
    }
    bool dlg = over_ == Over::Dialog || over_ == Over::Guard, hold = dlg && hold_toast_up(now);
    bool toasted = over_ == Over::Keyboard || over_ == Over::Sheet || hold || (dlg && hold_drawn_);
    bool drawn = dlg ? hold_drawn_ : toast_drawn_, up = dlg ? hold : toast_.visible(now);
    bool toast = toasted && (((!dlg || hold) && toast_.moving(now)) || drawn != up);
    if (toasted && drawn != up)
        over_dirty_ = true;
    if (over_ == Over::Jump && !jump_.animating(now) && (over_dirty_ || jump_.moving())) {
        over_dirty_ = true;
        overlay_ops(over_fr_, now, kSettled, false, done);
        over_show(p, now);
        return;
    }
    if (over_ == Over::Sheet && !over_dirty_ && !toast && !menu_moving(now) && menu_.thumb_stale(now)) {
        Rect d = menu_.thumb_rect();
        overlay_ops(over_fr_, now, kSettled, toast_.visible(now), done);
        d = d.unite(menu_.thumb_rect());
        if (bar_over() && !d.intersect(NavBar::band()).empty())
            d = d.unite(NavBar::band());
        over_show(p, now, d);
        return;
    }
    if (over_dirty_ || toast || menu_moving(now)) {
        if (toasted) {
            if (dlg)
                hold_drawn_ = up;
            else
                toast_drawn_ = up;
        }
        overlay_ops(over_fr_, now, kSettled, toasted && up, done);
        over_show(p, now);
    } else if (bar_over() && look_due(now)) {
        Rect band = NavBar::band();
        p.begin_cover(band);
        overlay_band(p.draw_target(), now);
        p.present(band);
    }
}

bool App::library_due(int64_t now) const
{
    bool waits = run_waits();
    if (over_ != Over::None && !waits)
        return false;
    if (off_ || storage_ || (waits && over_ != Over::None))
        return true;
    return (phase_ == Phase::Home && !pan_moving_ && !pan_drag_) || phase_ == Phase::Np ||
           (phase_ == Phase::Page && page_idle(top(), now));
}

void App::close_card_overlays(int64_t now)
{
    bool close = false;
    switch (over_) {
    case Over::Sheet:
        close = !sheet_.wifi && !sheet_.eq && !sheet_.bt;
        break;
    case Over::Jump:
        close = true;
        break;
    case Over::Keyboard:
        close = kbd_.request().target == KbTarget::Search;
        break;
    case Over::Dialog:
        close = dialog_ == DialogKind::Delete || dialog_ == DialogKind::DeleteSong ||
                dialog_ == DialogKind::ImportSettings;
        break;
    default:
        break;
    }
    if (!close)
        return;
    bool search = over_ == Over::Keyboard;
    if (over_ == Over::Jump)
        jump_.stop_scroll();
    if (search) {
        kbd_.close();
        search_due_ = -1;
    }
    adjust_close(false, now);
    close_value_sheet(false, true, now);
    if (EqPane* q = sheet_.choice ? band_pane() : nullptr)
        q->keep_pick();
    close_row_sheet(true, now);
    sheet_ = SheetTarget{};
    sheet_verbs_.clear();
    row_return_ = {};
    over_ = Over::None;
    over_moving_ = over_closing_ = false;
    cancel_touch();
    reset_presses();
    full_redraw();
    if (search && !stack_.empty() && top() == PageId::Search && search_query_.empty())
        pop_page(now);
}

void App::apply_library(int64_t now)
{
    albcol_remap();
    warm_cur_ = warm_next_ = kNone;
    prewarmed_ = false;
    if (player_)
        player_->set_library(pending_);
    hub_.set_library(pending_, now, std::move(pending_folders_));
    lib_seq_++;
    search_index_ = pending_search_ && pending_search_->of(pending_) ? std::move(pending_search_) : nullptr;
    pending_search_.reset();
    search_cache_.clear();
    run_search(now);
    if (in_stack(PageId::Artist))
        artist_.set_library(pending_, now);
    else
        artist_.release(now);
    if (in_stack(PageId::Album)) {
        album_.move_key(pending_moves_);
        album_.set_library(pending_, now);
    } else {
        album_.release(now);
    }
    albcol_drop();
    if (in_stack(PageId::AlbumCol)) {
        albcol_.move_key(pending_moves_);
        albcol_.set_library(pending_, now);
    } else {
        albcol_.release(now);
    }
    bool marks_load = false;
    if (pending_card_.gen && (pending_card_.dir != card_dir_ || pending_card_.adopted)) {
        marks_load = true;
        card_dir_ = pending_card_.dir;
        fonts_.drop_warm();
        warm_idle_.clear();
        if (marks_)
            marks_->attach_card(card_dir_);
        if (favs_)
            favs_->attach_card(card_dir_);
        pled_.attach_card(card_dir_);
        if (player_)
            player_->attach_card(card_dir_, pending_card_.adopted);
    }
    lib_gen_ = pending_card_.gen;
    lib_ready_ = !pending_card_.gen || pending_card_.indexed;
    if (marks_)
        marks_->move_albums(pending_moves_);
    pending_moves_.clear();
    queue_.set_library(pending_, now);
    playlists_.set_library(pending_, now);
    list_page_.set_library(pending_, now);
    history_.set_library(pending_, now);
    tiles_.set_library(pending_);
    drop_art_ask();
    if (player_)
        player_->set_folders(hub_.folders());
    if (marks_load && player_ && player_->track() == lyrics_.track)
        lyrics_offset_changed();
    if (favs_)
        favs_->set_library(pending_);
    pled_.set_library(pending_);
    pending_.reset();
    turn_gen_++;
    newest_ = std::move(pending_newest_);
    history_.refresh(marks_, newest_, now, recent());
    rebuild_quickplay();
    if (marks_ && hub_.library()->tracks() > 0 && (!pending_card_.gen || pending_card_.scanned))
        for (Pin pin : std::vector<Pin>(qp_.unresolved()))
            marks_->pin(pin.kind, pin.key, false);
    page_full_ = true;
}

void App::apply_search(int64_t now)
{
    if (pending_search_->of(hub_.library())) {
        search_index_ = std::move(pending_search_);
        search_cache_.clear();
        run_search(now);
    }
    pending_search_.reset();
}

#ifdef FD_BOARD_A105
App::Motion App::motion(MotionId id) const
{
    bool np = phase_ == Phase::Np;
    int64_t slide = np_.slide_at();
    int mv = move_.live() ? (int)(move_.end_at() - move_.t0()) : 0;
    bool pop = phase_ == Phase::PageExit || phase_ == Phase::HomeEnter;
    switch (id) {
    case MotionId::Pan:
        return {kPanLabel, pan_front_ ? "in" : "out", pan_begun_, pan_shown(), 0};
    case MotionId::HomeEnter:
        return {"t1", "", phase_start_, phase_ == Phase::HomeEnter && !move_.live(), (int)(phase_end_ - phase_start_)};
    case MotionId::Move:
        return {"move", pop ? "pop" : "push", move_.t0(), move_.live() && !np_moving(), mv};
    case MotionId::NpEnter:
        return {"t7", "", move_.t0(), move_.live() && phase_ == Phase::NpEnter, mv};
    case MotionId::NpExit:
        return {"t8", "", move_.t0(), move_.live() && phase_ == Phase::NpExit, mv};
    case MotionId::Backdrop:
        return {"t10", "", np_.backdrop_at(), np && np_.backdrop_fading(now_), ms(tok::motion_backdropFade)};
    case MotionId::Saver:
        return {"t16", "", saver_.shown_at(), saver_.shown() && saver_.moving(now_), ms(tok::motion_saverFade)};
    case MotionId::Lyric:
        return {"f13", "", slide, np && slide >= 0 && now_ - slide < np_.slide_ms(), np_.slide_ms()};
    case MotionId::Count:
        break;
    }
    return {};
}
#endif

void App::set_step_clock(bool on)
{
    step_on_ = on;
    step_base_ = -1;
    step_n_ = 0;
}

int64_t App::step_time(int64_t now)
{
    int64_t t = step_on_ && step_base_ >= 0 ? step_base_ + ((int64_t)step_n_ * 1000 + 30) / 60 : std::max(now, step_last_);
    if (step_on_)
        step_last_ = t;
    else if (now >= step_last_)
        step_last_ = -1;
    return t;
}

void App::step_begin(int64_t t)
{
    if (!step_on_)
        return;
    bool moving = animating();
    if (step_base_ < 0 && moving) {
        step_base_ = t;
        step_n_ = 0;
    } else if (step_base_ >= 0 && !moving) {
        step_base_ = -1;
    }
}

void App::frame(int64_t now, Presenter& p, int64_t motion)
{
#ifdef FD_BOARD_A105
    gpu_lead_ = motion >= 0 ? motion - now : 0;
#else
    (void)motion;
#endif
    period_ns_ = std::max<int64_t>(1, (int64_t)p.period_us()) * 1000;
    int64_t f0 = prof::mono_ns();
    if (!step_on_) {
        int64_t t = step_last_ < 0 ? now : step_time(now);
        step_skew_ = t - now;
#ifdef FD_BOARD_A105
        gpu_framed_ = false;
#endif
        frame_at(t, p);
        frame_ns_ = prof::mono_ns() - f0;
        gpu_force_ = false;
#ifdef FD_BOARD_A105
        gpu_rest_ = !animating();
        gpu_ahead_owe();
#endif
        return;
    }
    if (step_base_ < 0) {
        step_base_ = step_time(now);
        step_n_ = 0;
    }
    int64_t t = step_time(now);
    step_skew_ = t - now;
#ifdef FD_BOARD_A105
    gpu_framed_ = false;
#endif
    frame_at(t, p);
    frame_ns_ = prof::mono_ns() - f0;
    gpu_force_ = false;
    step_n_++;
#ifdef FD_BOARD_A105
    gpu_rest_ = !animating();
    gpu_ahead_owe();
#endif
    if (!animating())
        step_base_ = -1;
}

void App::frame_at(int64_t now, Presenter& p)
{
    FrameMark mark(fonts_, tiles_, p, framing_);
    System sys(*this);
    now_ = now;
    frame_seq_++;
    toast_tailed_ = false;
    if (over_ != Over::None ? over_ != Over::PullDown || !leave_.pd : !leave_screen())
        leave_drop();
    if (over_ != Over::None || (phase_ != Phase::Home && phase_ != Phase::Page) || move_.live() || pan_moving_ ||
        pan_drag_)
        lat_at_ = -1;
#ifndef FD_ROT
    if (over_ == Over::None)
        frame_sc_.drop_scrim();
#endif
#ifdef FD_BOARD_A105
    if (!np_under_.buf.pix.empty() && !np_moving() && !in_stack(PageId::Np))
        np_under_ = Layer(0, 0);
#endif
#if defined(FD_BOARD_A105) && !defined(FD_ALSA)
    shot_pt_ = -1;
#endif
    fonts_ui(now);
    fonts_.begin_frame(land_glyphs_ ? -1 : kGlyphCap);
    land_glyphs_ = false;
    uint32_t deferrals = fonts_.deferrals();
    if (over_ != over_drawn_) {
        if (over_ == Over::None && over_drawn_ != Over::Volume && over_drawn_ != Over::Adjust)
            show_page_thumb(now);
        if (EqPane* q = over_ == Over::None ? eq_pane() : nullptr)
            q->run_rows(now);
        over_drawn_ = over_;
    }
    bool nav_was = nav_shown_;
    nav_shown_ = false;
    if (!nav_was && !(phase_ == Phase::Np && strip_drawn_))
        nav_glyph_ = nav_custom();
    if (off_) {
        if (black_pending_) {
            p.begin_full();
            Canvas c(p.draw_target());
            c.fill(kScreen, tok::color_black);
            p.present(kScreen);
            black_pending_ = false;
        }
        return;
    }
    if (po_) {
        if (over_ == Over::Volume) {
            draw_overlay(now, p);
            return;
        }
        gpu_cpu_tick();
        if (page_full_) {
            Canvas c(p.draw_target());
            render_power(c);
            page_full_ = full_ = front_dirty_ = false;
            p.present(kScreen);
        }
        return;
    }
    toast_.set_nav(nav_here() && !mini_);
    toast_.set_place(toast_place(now), now);
    if (qp_stale() && over_ == Over::None && !pan_moving_ && !pan_drag_ && (phase_ != Phase::Home || !qp_.pressed()))
        rebuild_quickplay();
    bool wanted = storage_wanted();
    bool first = !framed_;
    framed_ = true;
    if (wanted != storage_ && (page_settled() || first)) {
        if (wanted && kbd_.active()) {
            kbd_.close();
            if (over_ == Over::Keyboard) {
                over_ = Over::None;
                over_moving_ = over_closing_ = false;
            }
        }
        if (wanted) {
            adjust_close(true, now);
            close_value_sheet(true, true, now);
            close_row_sheet(true, now);
            row_return_ = {};
            boot_end(false, now);
            close_guard(now, false);
        }
        if (wanted && over_ == Over::PullDown) {
            pull_.dismiss();
            over_ = Over::None;
        }
        land_saver();
        if (wanted && lock_shown_)
            lock_hide();
        storage_ = wanted;
        storage_form_ = storage_form();
        mount_band_.t0 = -1;
        storage_down_ = false;
        cancel_touch();
        full_redraw();
    } else if (storage_ && storage_form() != storage_form_) {
        storage_form_ = storage_form();
        mount_band_.t0 = -1;
        storage_down_ = false;
        cancel_touch();
        full_redraw();
    }
    if (check_play_ && sys_ && !sys_->card_changing() && !sys_->card_run()) {
        check_play_ = false;
        if (sys_->mounted() && player_)
            player_->resume();
    }
    if (usb_dac_leave_ && !in_stack(PageId::UsbDac) && !usb_dac_scope())
        usb_dac_leave_ = false;
    if (usb_dac_leave_ && phase_ == Phase::Page && top() == PageId::UsbDac) {
        usb_dac_leave_ = false;
        mode_leave(now);
    }
    usb_dac_take(now);
    svc_phone_take(now);
    if (usb_pending_ && slot_free() && page_settled()) {
        usb_pending_ = false;
        std::vector<std::string> items = {"usb storage"};
        if (board::kMtp)
            items.push_back("mtp");
        if (board::kUsbDac && !usb_audio_refused())
            items.push_back("usb audio");
        items.push_back("cancel");
        open_dialog(DialogKind::Usb, "usb", items, player_ && player_->playing() ? (int)items.size() - 1 : 0, now);
    }
    row_reopen(now);
    adjust_check(now);
#ifdef FD_BOARD_A105
    if (reboot_ask_ && over_ == Over::None && page_settled()) {
        reboot_ask_ = false;
        open_dialog(DialogKind::BootAndroid, kSwitchAndroid, {"boot android", "cancel"}, 1, now);
    }
#endif
    if (!backup_ask_.empty() && over_ == Over::None && page_settled()) {
        backup_pick_ = std::move(backup_ask_);
        backup_ask_.clear();
        open_dialog(DialogKind::ImportSettings, "import settings?", {"import settings", "keep settings"}, 1, now);
    }
    if (update_pending_ && over_ == Over::None && page_settled()) {
        update_pending_ = false;
        open_dialog(DialogKind::Update, update_title(upd_info_).c_str(), {"update firmware", "keep firmware"}, 1, now);
    }
    if (upd_wait_ && upd_art_->update_hold_acked(upd_mark_)) {
        upd_wait_ = false;
        if (!sys_ || !sys_->update_check())
            upd_hold_ = false;
        settings_.set_info(settings_info(), now);
    }
    if (upd_hold_ && !upd_wait_ && !upd_confirmed_ && !(sys_ && sys_->update_busy()) && !update_pending_ &&
        !update_open())
        upd_hold_ = false;
    if (upd_art_ && update_hold() != upd_art_on_) {
        upd_art_on_ = update_hold();
        upd_art_->set_update_hold(upd_art_on_);
    }
    if (pair_wait_ && over_ == Over::None && page_settled())
        open_pair_code(now);
    if (phase_ == Phase::Page && top() == PageId::Queue)
        queue_.sync(now);
    if ((pled_.rev() != pled_rev_ || (favs_ && in_stack(PageId::List) && favs_->rev() != list_favs_rev_)) &&
        page_settled())
        show_lists(now);
    if (favs_ && favs_->rev() != favs_rev_) {
        favs_rev_ = favs_->rev();
        np_.invalidate();
    }
    if (phase_ == Phase::Page && top() == PageId::Playlists)
        playlists_.sync(now);
    if (phase_ == Phase::Page && top() == PageId::Hub && hub_.lists_stale(player_))
        hub_.sync_lists(player_);
    if (phase_ == Phase::Page && top() == PageId::Eq)
        eq_.sync(now);
    else if (EqPane* q = phase_ == Phase::Page ? eq_pane() : nullptr)
        q->sync(now);
    if (phase_ == Phase::Page && top() == PageId::History && history_.stale(marks_, recent_sig()) && history_.idle(now))
        history_.refresh(marks_, newest_, now, recent());
    resume_keyboard();
    if (lift_ && over_ == Over::None) {
        lift_->drop(now, 0, Curve::EaseIn);
        lift_ = nullptr;
        lifting_ = false;
    }
    if (np_moving() && move_.live() && !storage_ && p.show_at(now, false) >= move_.end_at()) {
        move_stop();
        np_end();
        settle_phase();
    }
    if (vol_ready()) {
        vol_due_ = false;
        if (over_ == Over::None && !storage_)
            open_volume(now);
    }
    if (over_ != Over::None) {
        np_under_sheet(now);
        draw_overlay(now, p);
        return;
    }
    if (boot_logo_shown() && !storage_) {
        gpu_cpu_tick();
        if (page_full_) {
            p.begin_full();
            Canvas c(p.draw_target());
            c.blit(boot_preview_, 0, 0);
            page_full_ = full_ = front_dirty_ = false;
            p.present(kScreen);
        }
        return;
    }
    if (draw_wake(now, p))
        return;
    if (saver_.visible(now)) {
        draw_saver(now, p);
        return;
    }
    if (lock_shown_) {
        draw_lock(now, p);
        return;
    }
    int64_t at = now;
    if (move_.live() && !storage_) {
        at = p.show_at(now);
        if ((phase_ == Phase::HomeExit || phase_ == Phase::PageExit) && at >= phase_end_) {
            if (move_held(at)) {
                mv_.held = true;
            } else {
                int64_t t0 = move_.t0(), end = phase_end_, shift = move_.shift();
                unsigned seq = mv_.seq;
                move_swap(at);
                log_info("funeos: move swap %u now %lld ms, show %lld ms, end %lld ms, shift %lld ms, frame %u\n",
                         seq, (long long)(now - t0), (long long)(at - t0), (long long)(end - t0), (long long)shift,
                         (unsigned)p.posted_seq());
            }
        }
        if (mv_.swapped && (stack_.empty() != mv_.to_home || (!mv_.to_home && top() != mv_.to)))
            turn_land(now);
    }
    bt_scope_edge(now);
    usb_dac_edge(now);
    bool page = phase_ == Phase::Home || phase_ == Phase::Page || phase_ == Phase::Np;
    if (page && (toast_.moving(now) || toast_drawn_ != toast_.visible(now))) {
        full_ = true;
        page_full_ = true;
        front_dirty_ = true;
    }
    if (nav_on() && page && !storage_)
        nav_settle(now);
    if (nav_on() && phase_ == Phase::Np &&
        (strip_.moving(now) || strip_drawn_ != strip_.visible(now) ||
         (strip_.visible(now) && strip_look(now) != nav_drawn_))) {
        full_ = true;
        page_full_ = true;
    }
    Rect d;
    if (storage_) {
        gpu_cpu_tick();
        if (page_full_) {
            p.begin_full();
            Canvas c(p.draw_target());
            render_storage(c);
            page_full_ = false;
            d = kScreen;
        } else if (mount_due(now)) {
            Canvas c(p.draw_target());
            d = draw_mount_band(c, now, false);
        }
        page = true;
    } else {
        if (move_.live()) {
            draw_move(at, p);
            bool np = np_moving();
            if ((phase_ == Phase::PageEnter || phase_ == Phase::HomeEnter || np) && at >= move_.end_at()) {
                move_stop();
                if (np) {
                    np_end();
                    settle_phase();
                } else if (phase_ == Phase::PageEnter) {
                    settle_phase();
                } else {
                    phase_ = Phase::Home;
                    motion_end(now);
                    full_ = true;
                }
            }
            return;
        }
        switch (phase_) {
        case Phase::HomeEnter:
        case Phase::Home:
        case Phase::HomeExit:
            if (pan_moving_ || pan_drag_) {
                draw_pan(now, p);
                if (!board::kMipPan || pan_moving_ || pan_drag_)
                    return;
            }
            {
                prof::Scope pp(prof::Page);
                shown_gpu_ = false;
                d = draw_home(now, p);
            }
            if (phase_ == Phase::Home && (shown_gpu_ || !d.empty())) {
                leave_owe(shown_gpu_ ? kScreen : d, now);
                leave_.shown_at = now;
                press_lat(now);
            }
            if (phase_ == Phase::HomeEnter && now >= phase_end_) {
                phase_ = Phase::Home;
                motion_end(now);
            }
            break;
        case Phase::PageEnter:
        case Phase::PageExit:
            settle_phase();
            d = draw_page(now, p);
            break;
        case Phase::Page:
        case Phase::Np:
            if (phase_ == Phase::Np && var_at_ >= 0) {
                draw_np_variant(now, p);
                return;
            }
            {
                prof::Scope pp(prof::Page);
                d = draw_page(now, p);
            }
            if (phase_ == Phase::Page && !d.empty()) {
                if (page_owe_.empty())
                    leave_owe(d, now);
                for (const Rect& r : page_owe_)
                    leave_owe(r, now, true);
                leave_.shown_at = now;
                press_lat(now);
            }
#ifdef FD_BOARD_A105
            if (phase_ == Phase::Np)
                np_twin_step(now, d);
#endif
            break;
        case Phase::NpEnter:
        case Phase::NpExit:
            np_end();
            settle_phase();
            return;
        }
    }
    if (!storage_ && nav_on())
        d = nav_tail(p, d, now, nav_was);
    else
        nav_shown_ = false;
    toast_drawn_ = false;
    if (page && toast_.visible(now)) {
        if (!toast_tailed_) {
            Canvas c(p.draw_target());
            c.set_clip(d);
            if (!d.intersect(toast_.rect()).empty())
                toast_.draw(c, fonts_, now);
        }
        toast_drawn_ = true;
    }
    if (!d.empty()) {
        frame_deferred_ = fonts_.deferrals() != deferrals;
        p.present(d);
    }
}

void App::set_bt(BtSend* s, bool page)
{
    bt_send_ = s;
    tap_.app = this;
    output_sent_ = boot_output_bt(prefs(), route_in(jack_), jack_detect_);
    bt_present_ = s != nullptr && page;
    bt_page_.set_send(bt_present_ ? &tap_ : nullptr);
    pair_page_.set_send(bt_send_ ? &tap_ : nullptr);
    np_.set_phone(&phone_view_, bt_present_ ? &tap_ : nullptr);
    bt_page_.set_model(bt_, bt_present_, bt_lost_, now_);
    pair_page_.set_model(bt_, bt_send_ != nullptr, bt_lost_, now_);
    refresh_bt_sub(now_);
    scope_sent_ = !bt_scope();
    bt_scope_edge(now_);
}

bool App::receiver_hold() const { return bt_present_ && bt_.role == BtRole::Receiver && bt_scope(); }

bool App::phone_track() const
{
    return phone_.active || (receiver_hold() && phone_.player && !phone_.title.empty() && !(player_ && player_->playing()));
}

bool App::bt_scope() const
{
    return force_scope_ || (in_stack(PageId::Bt) && !(board::kHosted && background_));
}

void App::bt_scope_edge(int64_t now)
{
    bool s = bt_scope();
    if (s == scope_sent_ || !bt_present_)
        return;
    scope_sent_ = s;
    log_info("funeos: bluetooth scope %s posted\n", s ? "in" : "out");
    BtCommand c;
    c.type = BtCommand::Scope;
    c.n = s ? 1 : 0;
    bt_send_->post(c);
    if (s)
        bt_want(true);
    take_bt(bt_, now);
}

void App::bt_want(bool page)
{
    if (page) {
        if (bt_.role != BtRole::Headphones)
            return;
    } else {
        if (audio_off())
            return;
        const BtDevice* d = bt_audio_peer(bt_);
        bool pick = pick_stands(prefs(), jack_detect_) || (!pick_path_.empty() && !pick_gone_);
        if (output_effective() || jack_first(route_in(jack_), pick) ||
            phone_.active || (d && bt_headset(*d)))
            return;
    }
    bt_post(BtCommand::Want);
}

void App::phone_set(const std::string& prop, const std::string& value)
{
    if (bt_present_)
        bt_phone_set(tap_, prop, value);
}

void App::bt_post(BtCommand::Type t, const std::string& path, const std::string& value)
{
    if (!bt_present_)
        return;
    BtCommand c;
    c.type = t;
    c.path = path;
    c.value = value;
    tap_.post(c);
}

void App::post_output()
{
    bool on = !output_effective();
    if (board::kHosted || on == output_sent_ || !bt_send_)
        return;
    output_sent_ = on;
    if (!on && !audio_off() && jack_detect_ && bt_.role == BtRole::Headphones)
        for (const BtDevice& d : bt_.devices)
            if (d.connected && bt_headset(d)) {
                toast_.show(now_, d.alias.empty() ? d.address : d.alias, "headphones in");
                break;
            }
    BtCommand c;
    c.type = BtCommand::Output;
    c.n = on ? 1 : 0;
    bt_send_->post(c);
}

void App::headset_tap(const BtCommand& c)
{
    if (board::kHosted)
        return;
    if (c.type == BtCommand::Disconnect && c.path == bt_.last_headset)
        pick_to(false, now_);
    const BtDevice* d = bt_device(bt_, c.path);
    bool headset = c.type == BtCommand::Pair || (c.type == BtCommand::Connect && d && bt_headset(*d));
    if (!headset)
        return;
    if (!prefs().bt_audio) {
        Prefs p = prefs();
        p.bt_audio = true;
        log_info("funeos: bluetooth headset tap, bluetooth on\n");
        apply_prefs(p, now_);
        settings_.set_prefs(p, now_);
        post_output();
    }
    if (!jack_first(route_in(jack_) || route_in(jack_settled_), false))
        return;
    log_info("funeos: bluetooth headset picked with the jack in\n");
    if (!jack_detect_) {
        pick_to(true, now_);
        return;
    }
    pick_path_ = c.path;
    pick_up_ = pick_gone_ = false;
    post_output();
}

void App::headset_edges(const BtModel& m)
{
    if (m.role != BtRole::Headphones)
        return;
    for (const BtDevice& d : m.devices) {
        if (!d.connected || !bt_headset(d))
            continue;
        const BtDevice* o = bt_device(bt_, d.path);
        if ((!o || !o->connected) && !d.by_run)
            newest_jack_ = false;
        if (d.path == pick_path_)
            pick_up_ = true;
    }
    const BtDevice* p = pick_up_ ? bt_device(m, pick_path_) : nullptr;
    if (pick_up_ && (!p || !p->connected))
        pick_gone_ = true;
}

void App::eq_headset(int64_t now)
{
    const BtDevice* d = bt_.role == BtRole::Headphones ? bt_connected(bt_) : nullptr;
    std::string id = eq_headset_id(d ? d->address : "");
    if (player_)
        player_->set_eq_owner(int(fa::EqOut::Pipe), d ? d->address : "");
    eqs_.set_headset_name(d ? d->alias : "");
    if (id == eqs_.headset())
        return;
    eqs_.set_headset(id, now);
    apply_eq();
}

void App::eq_cap()
{
    uint32_t rate = 0;
    fa::OutFormat f;
    bool dop = false;
    if (!player_ || player_->stopped()) {
        eq_dop_ = false;
        eq_trim_ = 0;
        eq_cap_ = 0;
    } else if (player_->output(rate, f, dop)) {
        eq_dop_ = dop;
        eq_trim_ = player_->dop_trim();
        eq_cap_ = dop ? 0 : player_->eq_capped();
    }
    int o = eq_output();
    eqs_.set_cap(o, eq_cap_);
    eqs_.set_cap(1 - o, 0);
    eqs_.set_dop(o, eq_dop_, eq_trim_);
    eqs_.set_dop(1 - o, false, 0);
}

void App::eq_peaks()
{
    fa::EqPeaks set, alone;
    for (int o = 0; o < kEqOutputs && player_; o++)
        if (player_->eq_peaks(o, eq_peaks_gen_[o], set, alone))
            eqs_.set_peaks(o, set, alone);
}

void App::BtTap::post(const BtCommand& c)
{
    app->headset_tap(c);
    app->phone_sent(c);
    app->bt_send_->post(c);
}

void App::phone_sent(const BtCommand& c)
{
    if (c.type != BtCommand::Player)
        return;
    if (stall_play_ >= 0)
        stall_drop();
    if (c.value == "Pause")
        pause_at_ = now_;
}

void App::set_phone_paused(int64_t at)
{
    if (at <= pause_at_)
        return;
    pause_at_ = at;
    if (stall_play_ >= 0)
        stall_drop();
}

void App::jack_edge(JackState s, int64_t now)
{
    now_ = now;
    JackState was = jack_;
    jack_ = s;
    if (was == JackState::Unknown) {
        jack_settled_ = s;
    } else if (s != was) {
        jack_at_ = now;
        if (s == JackState::In)
            pick_path_.clear();
    }
    if (s == JackState::In)
        newest_jack_ = true;
    if (was != JackState::In || s != JackState::Out)
        return;
    if (phone_.active)
        bt_post(BtCommand::Player, "", "Pause");
    else if (player_ && !bt_sending_ && !bt_holding_)
        player_->pause();
}

void App::settle_jack()
{
    jack_at_ = -1;
    jack_settled_ = jack_;
    if (jack_settled_ != JackState::In)
        pick_path_.clear();
}

void App::jack_wake(JackState s, int64_t now)
{
    jack_edge(s, now);
    if (jack_at_ >= 0)
        settle_jack();
    post_output();
}

void App::set_bt_sending(bool sending)
{
    if (sending == bt_sending_)
        return;
    bt_sending_ = sending;
    usb_dac_page_.set_eq_output(eq_output(), now_);
}

void App::local_play(std::function<void(int64_t)> f, int64_t now, uint32_t gen)
{
    svc_fetch_ = SvcFetch();
    if (player_ && !player_->card_ready()) {
        toast_.show(now, kCardUnavailable, "");
        return;
    }
    if (guard_.request(phone_.active, now)) {
        held_play_ = nullptr;
        f(now);
        return;
    }
    bt_post(BtCommand::Player, "", "Pause");
    held_play_ = std::move(f);
    held_gen_ = gen;
}

void App::local_play(PlayReq req, std::function<void(bool, int64_t)> then, int64_t now, std::function<bool()> keep)
{
    svc_fetch_ = SvcFetch();
    if (!player_->card_ready()) {
        toast_.show(now, kCardUnavailable, "");
        return;
    }
    uint32_t gen = player_->request(std::move(req));
    fonts_.set_copy_hold(copy_hold());
    local_play([this, gen, then = std::move(then), keep = std::move(keep)](int64_t at) {
        if (keep && !keep()) {
            player_->veto(gen);
            poll_player(at);
            return;
        }
        Commit c = player_->commit(gen);
        if (c != Commit::Wanted) {
            play_done(c, then, at);
            return;
        }
        play_gen_ = gen;
        play_then_ = then;
    }, now, gen);
}

void App::play_done(Commit c, const std::function<void(bool, int64_t)>& then, int64_t now)
{
    if (c == Commit::Card) {
        toast_.show(now, kCardUnavailable, "");
        poll_player(now);
    } else if (c == Commit::Done || c == Commit::None) {
        if (c == Commit::None)
            poll_player(now);
        then(c == Commit::Done, now);
    }
}

bool App::pivot_page(PageId id) const
{
    return hub_page(id) || id == PageId::Artist || id == PageId::History || id == PageId::Eq || id == PageId::Bt ||
           id == PageId::UsbDac || id == PageId::Wifi || (id == PageId::Settings && !settings_.editing()) ||
           (id == PageId::Service && svc_page_.pivots() > 1) || id == PageId::SvcArtist;
}

const Chrome* App::page_chrome(PageId id) const
{
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        return &hub_at(id).chrome();
    case PageId::Artist:
        return &artist_.chrome();
    case PageId::History:
        return &history_.chrome();
    case PageId::Eq:
        return &eq_.chrome();
    case PageId::Bt:
        return &bt_page_.chrome();
    case PageId::UsbDac:
        return &usb_dac_page_.chrome();
    case PageId::Wifi:
        return &wifi_page_.chrome();
    case PageId::Settings:
        return &settings_.chrome();
    case PageId::Service:
        return &svc_page_.chrome();
    case PageId::SvcArtist:
        return &svc_artist_.chrome();
    default:
        return nullptr;
    }
}

bool App::switch_pivot_of(PageId id, int d, int64_t now)
{
    if (id == PageId::Bt && (bt_page_.switching() || bt_page_.starting()))
        return true;
    bool drag = pdrag_ && pdrag_id_ == id;
    pdrag_ = false;
    cancel_touch();
    switch (id) {
    case PageId::Hub:
    case PageId::Search:
        hub_at(id).switch_pivot(hub_at(id).pivot() + d, now);
        break;
    case PageId::Artist:
        artist_.switch_pivot(artist_.pivot() + d, now);
        break;
    case PageId::History:
        history_.switch_pivot(history_.pivot() + d, now);
        break;
    case PageId::Eq:
        eq_.switch_pivot(eq_.pivot() + d, now);
        break;
    case PageId::Bt: {
        int was = bt_page_.pivot();
        bt_page_.switch_pivot(was + d, now);
        if (was != BtPage::Eq && bt_page_.pivot() == BtPage::Eq)
            eqs_.relist(card_mounted());
        break;
    }
    case PageId::UsbDac: {
        int was = usb_dac_page_.pivot();
        usb_dac_page_.switch_pivot(was + d, now);
        if (was != UsbDacPage::Eq && usb_dac_page_.pivot() == UsbDacPage::Eq)
            eqs_.relist(card_mounted());
        break;
    }
    case PageId::Settings:
        settings_.switch_pivot(settings_.pivot() + d, now);
        break;
    case PageId::Wifi:
        if (!wifi_page_.starting())
            wifi_page_.switch_pivot(wifi_page_.pivot() + d, now);
        break;
    case PageId::Service:
        svc_page_.switch_pivot(svc_page_.pivot() + d, now);
        break;
    case PageId::SvcArtist:
        svc_artist_.switch_pivot(svc_artist_.pivot() + d, now);
        break;
    default:
        return false;
    }
    if (drag)
        with_pivot_page(id, [&](auto& pg) { pg.pivot_release(now); });
    return true;
}

void App::pivot_tap_down(const Event& e, int64_t now)
{
    const Chrome* ch = page_chrome(top());
    int pv = ch ? ch->pivot_hit(e.x, e.y) : -1;
    if (pv >= 0 && pv != ch->active())
        with_pivot_page(top(), [&](auto& pg) { pg.pivot_prepare(now); });
}

void App::pivot_follow(const Event& e, int64_t now)
{
    if (!pivot_page(top()) || swipe_.state() != Gesture::State::Horizontal || swipe_bar_ || !swipe_same() ||
        !swipe_ok())
        return;
    fx dx = e.x - swipe_.origin_x();
    bool back = (swipe_.edge() == Gesture::Edge::Left && dx > 0) || (swipe_.edge() == Gesture::Edge::Right && dx < 0);
    if ((back && !pdrag_) || (!swipe_took_ && swipe_.turned()))
        return;
    if (!swipe_took_)
        swipe_take(e.x, now);
    pdrag_ = true;
    pdrag_id_ = top();
    with_pivot_page(pdrag_id_, [&](auto& pg) { pg.pivot_drag(back ? 0 : dx, now); });
}

void App::pivot_lift(int64_t now)
{
    if (!pdrag_ && (phase_ != Phase::Page || stack_.empty()))
        return;
    bool drag = pdrag_;
    PageId id = drag ? pdrag_id_ : top();
    pdrag_ = false;
    with_pivot_page(id, [&](auto& pg) {
        if (drag)
            pg.pivot_release(now);
        else if (!pg.pivot_motion().active(now))
            pg.pivot_motion().end();
    });
}

void App::pivot_book(PageId id, int64_t now)
{
    bool t5 = false, moving = false;
    with_pivot_page(id, [&](auto& pg) {
        PivotMotion& m = pg.pivot_motion();
        moving = m.active(now);
        if (!m.switching(now))
            return;
        t5 = true;
        if (pivot_gen_ != layer0_gen_)
            m.restage();
    });
    const Chrome* ch = id == PageId::Np ? nullptr : chrome_of(id);
    if (t5 || (ch && ch->moving(now))) {
        layer0_gen_++;
#ifdef FD_BOARD_A105
        chrome_gen_++;
#endif
    }
    if (t5) {
        pivot_gen_ = layer0_gen_;
        pivot_out_ = true;
    } else if (std::exchange(pivot_out_, false)) {
        content_gen_++;
    }
}

bool App::pivot_key(const Event& e, int64_t now)
{
    if (board::kKeyMap == board::KeyMap::Icons || (e.kind != Ev::Prev && e.kind != Ev::Next) || over_ != Over::None ||
        storage_ || np_phase(shown_at(e.pressed()).phase))
        return false;
    int d = e.kind == Ev::Next ? 1 : -1;
    if (phase_ == Phase::Home && !pan_moving_) {
        home_pan(d, now);
        return true;
    }
    return phase_ == Phase::Page && pivot_page(top()) && switch_pivot_of(top(), d, now);
}

bool App::dac_held() const { return in_stack(PageId::UsbDac) || usb_dac_scope(); }

void App::np_skip(const Event& e, int64_t now)
{
    if (!phone_key(e) && !dac_held())
        transport(e, now);
}

bool App::swipe_ok()
{
    if (phase_ == Phase::Np)
        return !np_.seeking();
    if (phase_ == Phase::Home)
        return !landscape() && !pan_moving_ && (qp_front_ ? swipe_peek_ : prefs().quickplay);
    if (phase_ != Phase::Page || !pivot_page(top()))
        return false;
    EqPane* q = eq_pane();
    if (q && q->editing())
        return false;
    if (top() == PageId::Bt)
        return !bt_page_.switching() && !bt_page_.starting();
    return top() != PageId::Wifi || !wifi_page_.starting();
}

bool App::edge_ok()
{
    if (phase_ != Phase::Page || (top() == PageId::Settings && settings_.editing()))
        return false;
    EqPane* q = eq_pane();
    return !q || !q->editing();
}

void App::swipe_watch(const Event& in, int64_t now)
{
    prof::Scope pw(prof::Swipe);
    if (in.kind == Ev::TouchDown)
        swipe_home_ = phase_ == Phase::Home;
    Scope scope(swipe_home_ ? Fit::Std : Fit::Page, "swipe");
    Event e = scoped(in);
    swipe_watched_ = true;
    if (e.kind == Ev::TouchDown) {
        edge_try_ = false;
        edge_kept_ = edge_n_ = 0;
        edge_since_ = -1;
        edge_wait_ = 0;
        swipe_peek_ = qp_front_ && menu_peek_hit(in);
        swipe_.reset();
        swipe_over_ = Over::None;
        if (over_ != Over::None) {
            Gesture::Edge edge = edge_band(e.x);
            bool kind = over_ == Over::Sheet || over_ == Over::Dialog || over_ == Over::Jump ||
                        (over_ == Over::PullDown && !pull_.moving(now));
            if (kind && !over_moving_ && edge != Gesture::Edge::None && !(bar_over() && e.y >= NavBar::top())) {
                swipe_over_ = over_;
                swipe_.arm(e.x, e.y, edge, false, false, e.ms);
            }
            return;
        }
        Gesture::Edge edge = edge_ok() ? edge_band(e.x) : Gesture::Edge::None;
        swipe_bar_ = nav_here() && e.y >= NavBar::top();
        if (phase_ == Phase::Page && page_settled() && pivot_page(top()))
            pivot_tap_down(e, now);
        if (!swipe_seen_ || pd_arm_ || !page_settled() || !(swipe_ok() || edge != Gesture::Edge::None) ||
            (phase_ == Phase::Np && np_.seek_band_hit(e)) || (swipe_bar_ && edge == Gesture::Edge::None))
            return;
        bool band = phase_ == Phase::Np && e.y >= canvas_h() - std_u(tok::gesture_bottom);
        swipe_strip_ = phase_ == Phase::Np && strip_hit(e, now);
        bool turn = phase_ == Phase::Home || (phase_ == Phase::Page && pivot_page(top()));
        if (nav_on() && (band || swipe_strip_))
            swipe_.arm_vertical(e.x, e.y, swipe_strip_, e.ms);
        else
            swipe_.arm(e.x, e.y, edge, band && !np_.lyrics_shown(), turn, e.ms);
        swipe_phase_ = phase_;
        swipe_variant_ = np_.variant();
        swipe_qp_ = qp_front_;
        swipe_turns_ = turns_;
        swipe_x_ = e.x;
        swipe_took_ = false;
        return;
    }
    if (swipe_over_ != Over::None) {
        if (e.kind == Ev::TouchMove) {
            swipe_.move(e.x, e.y, e.ms);
            return;
        }
        Swipe s = swipe_.up(e.x, e.y, e.ms, e.bare_lift);
        bool back = (swipe_.edge() == Gesture::Edge::Left && s == Swipe::Right) ||
                    (swipe_.edge() == Gesture::Edge::Right && s == Swipe::Left);
        Over o = swipe_over_;
        swipe_over_ = Over::None;
        swipe_.reset();
        if (back && over_ == o && !over_moving_)
            overlay_back(now);
        return;
    }
    if (!swipe_seen_)
        swipe_.cancel();
    if (e.kind == Ev::TouchMove) {
        if (swipe_.move(e.x, e.y, e.ms)) {
            if (swipe_.turned())
                swipe_x_ = swipe_.origin_x();
            if (!swipe_ok() && !(swipe_.edge() != Gesture::Edge::None && edge_ok()))
                swipe_.cancel();
            else if (phase_ == Phase::Home && swipe_.state() == Gesture::State::Horizontal && !swipe_.turned() &&
                     (qp_front_ ? e.x < swipe_x_ : e.x > swipe_x_))
                pan_begin(e.x, now);
        }
        if (swipe_.turned() && !swipe_took_ && swipe_can_act(swipe_.commit_at(e.x, e.y)))
            swipe_take(e.x, now);
        if (phase_ == Phase::Page)
            pivot_follow(e, now);
        edge_arm(now);
        if (pan_drag_)
            pan_drag(e.x);
        return;
    }
    HeldRows up;
    edge_up_ = press_from_ == PressFrom::Edge && page_held(prep_page_, now, &up) &&
               std::all_of(up.begin(), up.end(), [&](const Rect& r) { return held_in(r, edge_held_); });
    Swipe s = swipe_.up(e.x, e.y, e.ms, e.bare_lift);
    bool back = ((swipe_.edge() == Gesture::Edge::Left && s == Swipe::Right) ||
                 (swipe_.edge() == Gesture::Edge::Right && s == Swipe::Left)) &&
                edge_ok();
    bool ok = s != Swipe::None && swipe_same() && (back || swipe_ok());
    if (pan_drag_) {
        pan_drag(swipe_.lift_x());
        pan_end(ok && (s == Swipe::Right) != qp_front_, now);
        return;
    }
    if (ok && back)
        page_back(now);
    else if (ok && !swipe_bar_)
        swipe_act(s, now);
    pivot_lift(now);
    if (press_from_ == PressFrom::Edge)
        prep_drop();
    edge_up_ = false;
    if (edge_try_)
        log_info("funeos: edge-prep rows %d kept %s waited %lld\n", edge_n_,
                 edge_kept_ == 1 ? "whole" : edge_kept_ == 2 ? "partial" : "no",
                 (long long)(edge_wait_ + (edge_since_ >= 0 ? now - edge_since_ : 0)));
    edge_try_ = false;
}

void App::edge_arm(int64_t now)
{
    if (!edge_on_ || phase_ != Phase::Page || stack_.empty() || over_ != Over::None || move_.live() ||
        swipe_.state() != Gesture::State::Horizontal || swipe_.edge() == Gesture::Edge::None || swipe_.turned() ||
        swipe_took_ || pdrag_ || press_from_ == PressFrom::Edge)
        return;
    if (press_from_ == PressFrom::Page && press_held())
        return;
    HeldRows held;
    if (!page_held(top(), now, &held)) {
        edge_try_ = true;
        if (edge_since_ < 0)
            edge_since_ = now;
        return;
    }
    if (edge_since_ >= 0) {
        edge_wait_ += now - edge_since_;
        edge_since_ = -1;
    }
    if (press_from_ != PressFrom::None)
        prep_drop();
    mv_.hide_row = -1;
    if (leave_twin_kept(top(), true, -1, kNone))
        return;
    edge_try_ = true;
    press_from_ = PressFrom::Edge;
    prep_page_ = top();
    prep_band_ = 0;
    prep_ok_ = prep_owed_ = false;
    prep_hide_ = -1;
    prep_thumb_ = kNone;
    prep_edge_ = true;
    edge_held_ = std::move(held);
    edge_skip_.clear();
    table_room();
}

bool App::swipe_same() const
{
    return over_ == Over::None && !saver_touch_ && page_settled() && phase_ == swipe_phase_ &&
           np_.variant() == swipe_variant_ && qp_front_ == swipe_qp_ && turns_ == swipe_turns_;
}

void App::swipe_take(fx x, int64_t now)
{
    swipe_took_ = true;
    swipe_.keep();
    take_touch();
    if (phase_ == Phase::Home)
        pan_begin(x, now);
}

void App::swipe_lift(const Event& in, int64_t now)
{
    Scope scope(swipe_home_ ? Fit::Std : Fit::Page, "swipe");
    Event e = scoped(in);
    bool turned = false;
    fx lift = 0;
    if (!e.bare_lift || swipe_took_ || !swipe_same() || !swipe_ok() ||
        !swipe_can_act(swipe_.lift_commit(e.x, e.y, e.ms, true, turned, lift)) || !turned)
        return;
    now_ = now;
    swipe_take(lift, now);
}

bool App::swipe_can_act(Swipe s) const
{
    if (s != Swipe::Left && s != Swipe::Right)
        return false;
    int d = s == Swipe::Left ? 1 : -1;
    if (phase_ == Phase::Home)
        return d > 0 ? qp_front_ : !qp_front_ && prefs().quickplay;
    if (phase_ != Phase::Page || !pivot_page(top()))
        return false;
    int p = 0, n = 0;
    switch (top()) {
    case PageId::Hub:
    case PageId::Search:
        p = hub_at(top()).pivot();
        n = hub_at(top()).pivots();
        break;
    case PageId::Artist:
        p = artist_.pivot();
        n = 2;
        break;
    case PageId::History:
        p = history_.pivot();
        n = 2;
        break;
    case PageId::Eq:
        p = eq_.pivot();
        n = kEqOutputs;
        break;
    case PageId::Bt:
        p = bt_page_.pivot();
        n = BtPage::Settings + 1;
        break;
    case PageId::UsbDac:
        p = usb_dac_page_.pivot();
        n = usb_dac_page_.pivots();
        break;
    case PageId::Settings:
        p = settings_.pivot();
        n = (int)SettingsPage::Pivot::Count;
        break;
    case PageId::Wifi:
        p = wifi_page_.pivot();
        n = WifiPage::Saved + 1;
        break;
    case PageId::Service:
        p = svc_page_.pivot();
        n = svc_page_.pivots();
        break;
    case PageId::SvcArtist:
        p = svc_artist_.pivot();
        n = 2;
        break;
    default:
        return false;
    }
    return p + d >= 0 && p + d < n;
}

void App::swipe_act(Swipe s, int64_t now)
{
    int d = s == Swipe::Left ? 1 : -1;
    if (phase_ == Phase::Np && s == Swipe::Down) {
        strip_.hide(now);
    } else if (phase_ == Phase::Np && s == Swipe::Up) {
        if (nav_on() && !swipe_strip_)
            strip_.show(now);
        else if (!np_.lyrics_shown())
            open_queue(now);
    } else if (phase_ == Phase::Np) {
        if (!np_.slide_touch() || (player_ && player_->track() == np_.slide_start() && card_queue_ok() &&
                                   np_.slide_commit(d, kHoldCapMs)))
            np_skip({d > 0 ? Ev::Next : Ev::Prev, now}, now);
    } else if (phase_ == Phase::Page && pivot_page(top()))
        switch_pivot_of(top(), d, now);
    else if (phase_ == Phase::Home)
        home_pan(d, now);
}

void App::home_pan(int d, int64_t now)
{
    if (d < 0 && !prefs().quickplay)
        return;
    if ((d < 0 && !qp_front_) || (d > 0 && qp_front_))
        key_pan(d < 0, now);
}

void App::key_pan(bool front, int64_t now)
{
    if (pan_drag_) {
        swipe_.cancel();
        pan_end(front != qp_front_, now);
    }
    cancel_touch();
    show_quickplay(front, now);
}

bool App::phone_key(const Event& e)
{
    switch (e.kind) {
    case Ev::Play:
    case Ev::Prev:
    case Ev::Next:
    case Ev::PrevHold:
    case Ev::NextHold:
    case Ev::RemoteRew:
    case Ev::RemoteFf:
        break;
    default:
        return false;
    }
    if (!phone_.active) {
        bool page = phase_ == Phase::Page && top() == PageId::Bt && (over_ == Over::None || over_ == Over::Guard);
        bool guard = over_ == Over::Guard && guard_page_ == PageId::Bt && e.src != Src::Board;
        if (e.kind == Ev::Play && !off_ && (page || guard))
            return bt_page_.play_key();
        return false;
    }
    if (const char* m = phone_method(e.kind, phone_.playing()))
        bt_post(BtCommand::Player, "", m);
    phone_holds_ |= hold_bit(e.kind);
    return true;
}

void App::refresh_bt_sub(int64_t now)
{
    Scope scope(Fit::Std, "home");
    std::string sub = bt_home_sub(bt_, bt_present_, bt_lost_, now, bt_scope());
    if (sub == bt_sub_)
        return;
    bt_sub_ = sub;
    for (Item& it : items_)
        if (strcmp(it.name, "bluetooth") == 0) {
            it.sub = bt_sub_.c_str();
            it.sub_w64 = fonts_.width64(role::homeSubtitle.style(), it.sub);
        }
    if (faces_warmed_)
        warm_home();
    menu_stale_ = pan_stale_ = true;
    full_ = true;
}

void App::apply_bt_prefs(int64_t now)
{
    if (!bt_core_seen_)
        return;
    Prefs p = prefs();
    p.bt_role = bt_.role;
    bool forgot = bt_.phone_forgets != phone_forgets_;
    phone_forgets_ = bt_.phone_forgets;
    std::string phone = bt_address(bt_.last_phone);
    if (forgot || !phone.empty()) {
        if (forgot || phone != p.bt_last_phone || !bt_.last_phone_name.empty())
            p.bt_last_phone_name = bt_.last_phone_name;
        p.bt_last_phone = phone;
    }
    p.bt_last_headset = bt_address(bt_.last_headset);
    p.bt_phones_a2dp.clear();
    for (const std::string& path : bt_.phones_a2dp)
        if (!bt_address(path).empty())
            p.bt_phones_a2dp.push_back(bt_address(path));
    if (bt_.companion == p.companion)
        p.companion_phone = bt_address(bt_.companion_phone);
    if (p == prefs())
        return;
    bool bound = p.companion_phone != prefs().companion_phone;
    bool forgot_headset = p.bt_last_headset.empty() && !prefs().bt_last_headset.empty();
    const std::string& was = prefs().bt_last_phone;
    if (p.bt_last_phone != was)
        printf("funeos: settings btLastPhone %s -> %s\n", was.empty() ? "none" : was.c_str(),
               p.bt_last_phone.empty() ? "none" : p.bt_last_phone.c_str());
    apply_prefs(p, now);
    settings_.set_prefs(p, now);
    if (forgot_headset)
        pick_to(false, now);
    if (bound && prefs_)
        prefs_->flush();
}

void App::bt_model(const BtModel& m, int64_t now)
{
    now = step_time(now);
    bt_core_seen_ = true;
    take_bt(m, now);
}

void App::take_bt(const BtModel& m, int64_t now)
{
    now_ = now;
    BtPhone was = phone_;
    bool had_glyph = bt_glyph_;
    headset_edges(m);
    bool settled = bt_.up && m.up && !bt_.switching && !m.switching && !bt_.stopped && !m.stopped;
    for (const BtDevice& n : m.devices)
        for (const BtDevice& o : bt_.devices)
            if (settled && !n.paired && o.paired && o.address == n.address)
                eqs_.forget_headset(n.address, now);
    bt_ = m;
    if (!bt_.approved.empty() || bt_.window != BtWindow::Companion)
        pair_yes_ = false;
    eq_headset(now);
    if (!bt_.companion_phone.empty())
        bind_.clear();
    if (bt_.up)
        bt_lost_ = false;
    phone_ = bt_phone(bt_, bt_scope());
    if (phone_.active && !was.active) {
        phone_active_at_ = now;
        svc_fetch_ = SvcFetch();
    }
    nudge(now);
    BtPhone was_view = phone_view_;
    bool was_track = phone_track_;
    phone_view_ = nudge_ != Nudge::Idle ? nudge_phone_ : phone_;
    phone_track_ = phone_track();
    vol_owed_ = vol_owed_ || phone_view_.title != was_view.title || phone_view_.name != was_view.name;
    if (was_track && phone_track_ && now - phone_start_at_ >= kHoldCapMs &&
        (phone_view_.title != was_view.title || phone_view_.artist != was_view.artist ||
         phone_view_.album != was_view.album)) {
        phone_start_at_ = now;
        saver_start(now, false);
    }
    np_.set_phone_track(phone_track_);
    bt_stall(now);
    bt_glyph_ = bt_connected(bt_, bt_scope()) != nullptr;
    if (over_ == Over::Guard && !exit_gated(guard_page_))
        close_guard(now, false);
    bt_page_.set_visible(phase_ == Phase::Page && top() == PageId::Bt && over_ == Over::None);
    bt_page_.set_model(bt_, bt_present_, bt_lost_, now);
    pair_page_.set_model(bt_, bt_send_ != nullptr, bt_lost_, now);
    refresh_bt_sub(now);
    apply_bt_prefs(now);
    pair_link(now);
    bool page = phase_ == Phase::Home || (phase_ == Phase::Page && top() != PageId::Bt);
    if (!phone_track_) {
        toast_title_.clear();
    } else if (phone_.active && phone_view_.title != toast_title_) {
        toast_title_ = phone_view_.title;
        if (!off_ && page)
            track_toast(now, "from " + phone_view_.name, phone_view_.title);
    }
    if (phase_ == Phase::NpEnter && move_.live() && np_.want_variant() != np_.variant())
        turn_land(now);
    if (np_.want_variant() != np_.variant()) {
        if (phase_ == Phase::Np && over_ == Over::None && !off_ && !lock_shown_) {
            fonts_.begin_frame(-1);
            layer0_gen_++;
            np_content(layer_[0], var_alpha_, now);
            np_.set_variant(np_.want_variant(), now);
            np_.set_dim(np_.lyrics_shown(), now, ms(tok::motion_nowPlayingFade), Curve::Pop);
            menu_scratch();
            np_content(layer_[1], np_alpha_, now);
            fonts_.begin_frame(kGlyphCap);
            var_in_ = np_.variant();
            var_at_ = now;
            lyr_fade_ = false;
            lyr_back_at_ = -1;
        } else {
            np_.set_variant(np_.want_variant(), now);
            if (phase_ != Phase::NpExit)
                np_.set_dim(np_.lyrics_shown(), now);
        }
    } else if (np_.variant() && phone_view_ != was_view) {
        bool track = phone_view_.title != was_view.title || phone_view_.artist != was_view.artist ||
                     phone_view_.album != was_view.album || phone_view_.img != was_view.img;
        if (track && saver_.shown())
            np_.sync(now);
        else if (track)
            np_changed(now);
        else
            np_.invalidate();
    }
    if (bt_glyph_ != had_glyph) {
        turn_gen_++;
        np_.invalidate();
        album_.invalidate();
    }
    if (over_ == Over::Volume && phone_track_) {
        std::string artist, title;
        track_text(artist, title);
        vol_.set_track(phone_view_.playing(), artist, title, now);
        over_dirty_ = true;
    }
    if (phase_ == Phase::Page && top() == PageId::Settings)
        settings_.set_info(settings_info(), now);
}

BtArtTarget App::art_target()
{
    BtArtTarget t;
    if (phone_.connected && phone_.psm && !phone_.address.empty()) {
        t.address = phone_.address;
        t.psm = uint16_t(phone_.psm);
        bool gated = art_gated(now_);
        if (!gated && !phone_.title.empty())
            t.track = phone_.title + "\n" + phone_.artist + "\n" + phone_.album;
        if (!gated)
            t.handle = phone_.img;
        else if (art_busy_)
            t.handle = art_handle_;
        if (t.handle != art_handle_)
            art_busy_ = !t.handle.empty();
        art_handle_ = t.handle;
        return t;
    }
    art_handle_.clear();
    art_busy_ = false;
    if (art_.serial) {
        art_ = PhoneArt();
        np_.invalidate();
        lock_.art_changed();
    }
    return t;
}

bool App::art_gated(int64_t now) const
{
    return stall_echo_ || (phone_.playing() && (!phone_.active || now - phone_active_at_ < kBtArtGateMs));
}

void App::stall_drop()
{
    stall_play_ = -1;
    stall_echo_ = false;
}

void App::bt_stall(int64_t now)
{
    auto send = [&](const char* m) {
        if (!bt_present_)
            return;
        BtCommand c;
        c.type = BtCommand::Player;
        c.value = m;
        bt_send_->post(c);
    };
    bool here = bt_scope() && phone_.connected;
    bool local = local_audio();
    bool turned = phone_.playing() && stall_status_ != phone_.status;
    stall_status_ = phone_.status;
    if (!here || (stall_play_ >= 0 && (nudge_ != Nudge::Idle || local)))
        stall_drop();
    if (stall_play_ >= 0 && now >= stall_play_) {
        stall_play_ = -1;
        stall_echo_end_ = now + kBtStallMs;
        send("Play");
    }
    if (stall_echo_ && stall_play_ < 0 && (turned || phone_.active || now >= stall_echo_end_))
        stall_echo_ = false;
    bool steady = phone_.active && now - phone_active_at_ >= kBtArtGateMs;
    if (steady || !phone_.connected ||
        (!stall_echo_ && (phone_.status == "paused" || phone_.status == "stopped")))
        stall_armed_ = true;
    if (local)
        stall_armed_ = false;
    bool held = pause_at_ >= 0 && now - pause_at_ < kBtStallMs;
    if (!here || !phone_.playing() || phone_.active || nudge_ != Nudge::Idle || local || held) {
        stall_at_ = -1;
        return;
    }
    if (stall_at_ < 0)
        stall_at_ = now;
    if (!stall_armed_ || now - stall_at_ < kBtStallMs || (stall_last_ >= 0 && now - stall_last_ < kBtStallGapMs))
        return;
    stall_armed_ = false;
    stall_last_ = now;
    stall_play_ = now + kBtStallPlayMs;
    stall_echo_ = true;
    stall_echo_end_ = -1;
    log_info("funeos: bluetooth phone playing without a stream, pause and play\n");
    send("Pause");
}

void App::nudge(int64_t now)
{
    if (!phone_.connected) {
        nudged_ = false;
        nudge_ = Nudge::Idle;
        return;
    }
    bool home = phone_.title == nudge_title_ && phone_.track == nudge_track_;
    bool moved = !phone_.title.empty() && (!home || (!phone_.track && !phone_.img.empty()));
    if (nudge_ == Nudge::Next && moved) {
        nudge_ = Nudge::Back;
        nudge_at_ = now;
        nudge_img_ = phone_.img;
        bt_post(BtCommand::Player, "", "Previous");
    } else if (nudge_ == Nudge::Back && home && phone_.img != nudge_img_) {
        nudge_ = Nudge::Settle;
        nudge_at_ = now;
        log_info("funeos: btart back on the paused track, handle [%s]\n", phone_.img.c_str());
    }
    if (nudge_ == Nudge::Settle && phone_.playing()) {
        nudge_ = Nudge::Idle;
        bt_post(BtCommand::Player, "", "Pause");
    } else if (nudge_ == Nudge::Settle && now - nudge_at_ > 2000) {
        nudge_ = Nudge::Idle;
    } else if (nudge_ != Nudge::Idle && nudge_ != Nudge::Settle && now - nudge_at_ > 3000) {
        log_info("funeos: btart next and back gave up on [%s]\n", phone_.title.c_str());
        nudge_ = Nudge::Idle;
        if (phone_.playing())
            bt_post(BtCommand::Player, "", "Pause");
    }
}

void App::phone_art(BtArtEvent e)
{
    if (e.type == BtArtEvent::Opened) {
        art_ = PhoneArt();
        art_.serial = e.serial;
        art_.address = e.address;
        art_handle_.clear();
        art_busy_ = false;
        if (!nudged_ && phone_.connected && phone_.status == "paused" && phone_.img.empty() && !phone_.title.empty()) {
            nudged_ = true;
            nudge_ = Nudge::Next;
            nudge_phone_ = phone_view_ = phone_;
            nudge_title_ = phone_.title;
            nudge_track_ = phone_.track;
            nudge_img_.clear();
            nudge_at_ = now_;
            log_info("funeos: btart next and back for the paused track's art\n");
            bt_post(BtCommand::Player, "", "Next");
        }
    } else if (e.type == BtArtEvent::Closed) {
        if (e.serial != art_.serial)
            return;
        art_ = PhoneArt();
        art_handle_.clear();
        art_busy_ = false;
    } else {
        if (e.serial != art_.serial)
            return;
        if (e.handle == art_handle_)
            art_busy_ = false;
        if (!e.ok)
            return;
        art_.handle = e.handle;
        art_.np = std::move(e.np);
        art_.saver = std::move(e.saver);
        art_.jpg = std::move(e.jpg);
        art_.crc = e.crc;
        art_.w = e.w;
        art_.h = e.h;
    }
    np_.invalidate();
    lock_.art_changed();
}

void App::bt_event(const BtEvent& e, int64_t now)
{
    System sys(*this);
    now = step_time(now);
    if (e.type == BtEvent::Removed) {
        eqs_.forget_headset(bt_address(e.path), now);
        return;
    }
    if (e.type == BtEvent::KeyMissing) {
        if (e.path == bt_.last_headset)
            pick_to(false, now);
        return;
    }
    if (e.type == BtEvent::Lost) {
        bt_lost_ = true;
        bt_page_.set_visible(phase_ == Phase::Page && top() == PageId::Bt && over_ == Over::None);
        bt_page_.set_model(bt_, bt_present_, bt_lost_, now);
        pair_page_.set_model(bt_, bt_send_ != nullptr, bt_lost_, now);
        refresh_bt_sub(now);
        return;
    }
    if (e.type == BtEvent::Confirm || e.type == BtEvent::ConfirmEnd) {
        pair_confirm(e, now);
        return;
    }
    if (e.type == BtEvent::PairFailed)
        pair_yes_ = false;
    auto pair_name = [&] {
        const BtDevice* d = bt_device(bt_, e.path);
        return printable(d ? (d->alias.empty() ? d->address : d->alias) : bt_address(e.path));
    };
    if ((e.type == BtEvent::Paired || e.type == BtEvent::PairFailed) && in_stack(PageId::Bt) &&
        !in_stack(PageId::CompanionPair)) {
        bool paired = e.type == BtEvent::Paired;
        if (!off_)
            toast_.show(now, pair_name(), paired ? "paired" : "pair failed");
        if (paired || pair_watch_ == e.path)
            pair_watch_ = paired ? e.path : "";
        if (paired && e.headset)
            bt_page_.land_pivot(BtPage::Headphones, now);
        bt_page_.focus_device(paired ? e.path : "", now);
        pair_link(now);
        if (paired && e.headset)
            bt_post(BtCommand::Connect, e.path);
        return;
    }
    if (e.type == BtEvent::Paired && e.headset) {
        if (in_stack(PageId::CompanionPair)) {
            if (!off_)
                toast_.show(now, pair_name(), "paired");
            pair_watch_ = e.path;
        }
        bt_post(BtCommand::Connect, e.path);
        return;
    }
    if (e.type == BtEvent::Rebind || (e.type == BtEvent::Companion && e.value == "rebind")) {
        pair_yes_ = false;
        if (in_stack(PageId::CompanionPair)) {
            pair_page_.bound(now, e.path);
            pair_due_ = false;
            pair_np_ = -1;
        }
        const BtDevice* d = bt_device(bt_, e.path);
        if (!off_)
            toast_.show(now, "phone app", d ? (d->alias.empty() ? d->address : d->alias) : bt_address(e.path));
        return;
    }
    if (e.type == BtEvent::Volume) {
        int k = over_ == Over::Volume ? vol_.keep() : -1;
        if (k >= 0 && player_) {
            if (player_->percent() != k)
                player_->set_number(k, now);
            return;
        }
        if (!off_)
            open_volume(now);
        return;
    }
    if ((e.type != BtEvent::WrongRole && e.type != BtEvent::PhoneWaits && e.type != BtEvent::PickAgain) || off_)
        return;
    const BtDevice* d = bt_device(bt_, e.path);
    std::string name = d ? (d->alias.empty() ? d->address : d->alias) : bt_address(e.path);
    if (e.type == BtEvent::PhoneWaits)
        toast_.show(now, name, "connect from your phone");
    else if (e.type == BtEvent::PickAgain)
        toast_.show(now, name, e.value + " still playing");
    else
        toast_.show(now, name, bt_.role == BtRole::Receiver ? "use the headphones pivot" : "use the phone pivot");
}

void App::pair_link(int64_t now)
{
    if (pair_watch_.empty())
        return;
    const BtDevice* d = bt_device(bt_, pair_watch_);
    bool head = d && bt_headset(*d) && std::find(d->uuids.begin(), d->uuids.end(), kBtSourceUuid) == d->uuids.end();
    bool rx = bt_.role == BtRole::Receiver && !head;
    bool link = d && d->connected && rx && d->avrcp;
    for (const BtPcm& c : bt_.pcms)
        link = link || (d && d->connected && c.device == d->path && c.transport == (rx ? "A2DP-sink" : "A2DP-source"));
    for (const BtPlayer& pl : bt_.players)
        link = link || (d && d->connected && rx && pl.device == d->path);
    if (!d || (!in_stack(PageId::Bt) && !in_stack(PageId::CompanionPair)) || link)
        pair_watch_.clear();
    if (link && !off_)
        toast_.show(now, printable(d->alias.empty() ? d->address : d->alias), "connected");
}

void App::pair_confirm(const BtEvent& e, int64_t now)
{
    if (e.type == BtEvent::ConfirmEnd) {
        if (e.token == 0 && e.value == "cancelled") {
            pair_yes_ = false;
            pair_cancel_ = true;
        }
        if (e.token == 0 || e.token != pair_token_)
            return;
        pair_token_ = 0;
        pair_wait_ = false;
        if (pair_code_open())
            close_overlay(now);
        if (e.value == "cancelled" && !off_)
            toast_.show(now, pair_name_.empty() ? bt_address(e.path) : pair_name_, "pair failed");
        return;
    }
    pair_cancel_ = false;
    bool busy = over_ == Over::Dialog && dialog_ != DialogKind::Power &&
                !(dialog_ == DialogKind::PairCode && over_closing_);
    if (storage_ || busy) {
        BtCommand c;
        c.type = BtCommand::PairConfirm;
        c.n = 0;
        c.value = std::to_string(e.token);
        if (bt_send_)
            bt_send_->post(c);
        if (!off_)
            toast_.show(now, e.window == BtWindow::Receiver ? "bluetooth" : "phone app", "pairing refused");
        return;
    }
    pair_token_ = e.token;
    pair_passkey_ = e.passkey;
    pair_code_ = e.code || e.window != BtWindow::Receiver;
    pair_receiver_ = e.window == BtWindow::Receiver;
    pair_name_ = printable(e.value);
    pair_wait_ = true;
    if (off_)
        wake(now);
    last_input_ = now;
    input_by_ = "pair";
    adjust_close(true, now);
    close_value_sheet(true, true, now);
    close_row_sheet(true, now);
    row_return_ = {};
    if (over_ != Over::None) {
        if (over_ == Over::Volume)
            vol_.dismiss();
        if (over_ == Over::PullDown)
            pull_.dismiss();
        over_ = Over::None;
        over_moving_ = over_closing_ = false;
        full_redraw();
    }
    if (page_settled())
        open_pair_code(now);
}

bool App::headset_streams() const
{
    for (const BtPcm& c : bt_.pcms)
        if (c.transport == "A2DP-source" && c.running)
            return true;
    return false;
}

void App::pair_window(bool ring, int64_t now)
{
    if (!headset_streams()) {
        pair_start(ring, now);
        return;
    }
    pair_ask_ring_ = ring;
    open_dialog(DialogKind::PairAsk, "headset stops briefly", {"pair phone app", "keep playing"}, 1, now);
}

void App::pair_start(bool ring, int64_t now)
{
    pair_due_ = false;
    pair_np_ = -1;
    if (ring) {
        BtCommand c;
        c.type = BtCommand::CompanionPair;
        c.n = 1;
        if (bt_send_)
            bt_send_->post(c);
        return;
    }
    if (press_take(PageId::CompanionPair, (int)SettingsPage::Key::CompanionPair))
        pair_page_.ask_pair();
    else
        pair_page_.open(now);
    push_page(PageId::CompanionPair, now);
}

void App::open_pair_code(int64_t now)
{
    pair_wait_ = false;
    if (!pair_token_)
        return;
    char t[32];
    snprintf(t, sizeof t, "code %06u", pair_passkey_);
    pair_title_ = pair_code_ || pair_name_.empty() ? t : pair_name_;
    const char* yes = pair_receiver_ ? "pair" : "pair phone";
    if (pair_code_ && !pair_name_.empty())
        open_dialog(DialogKind::PairCode, pair_title_.c_str(), {pair_name_, yes, "keep unpaired"}, 2, now, 1);
    else
        open_dialog(DialogKind::PairCode, pair_title_.c_str(), {yes, "keep unpaired"}, 1, now);
}

void App::pair_answer(bool yes)
{
    if (!pair_token_)
        return;
    BtCommand c;
    c.type = BtCommand::PairConfirm;
    c.n = yes ? 1 : 0;
    c.value = std::to_string(pair_token_);
    pair_token_ = 0;
    pair_yes_ = yes;
    if (bt_send_)
        bt_send_->post(c);
}

bool App::pair_busy() const
{
    return pair_token_ || pair_wait_ || pair_yes_ || (!bt_.approved.empty() && !pair_cancel_);
}

int64_t App::pair_leave_at(int64_t now) const
{
    if (!pair_due_ || !in_stack(PageId::CompanionPair) || over_ != Over::None || storage_ || off_ || saver_.shown() ||
        pair_busy())
        return -1;
    if (top() != PageId::CompanionPair)
        return page_settled() ? now : -1;
    if (phase_ != Phase::Page)
        return -1;
    if (pair_page_.window_open())
        return pair_shut_ ? -1 : now;
    if (pair_page_.count() != "connected")
        return -1;
    int64_t at = std::max(pair_page_.swap_at(), pair_lit_);
    return at < 0 ? now : std::max(now, at + ms(tok::motion_pairConnectedHold));
}

void App::pair_leave(int64_t now)
{
    if (!in_stack(PageId::CompanionPair)) {
        pair_due_ = false;
        pair_np_ = -1;
        return;
    }
    if (pair_busy())
        pair_held_ = true;
    int64_t at = pair_leave_at(now);
    if (at < 0 || at > now)
        return;
    size_t page = 0;
    while (page < stack_.size() && stack_[page].id != PageId::CompanionPair)
        page++;
    size_t from = 0;
    for (size_t i = 0; i < page; i++)
        if (stack_[i].id == PageId::Bt && gate_shut(PageId::Bt))
            from = i + 1;
    if (top() != PageId::CompanionPair) {
        leave_pages(from, page + 1, now);
        stack_erase(from, page + 1);
        if (stack_.front().id == PageId::Np)
            home_under(now);
        if (!in_stack(PageId::Hub))
            hub_.folder_root(now);
        log_info("funeos: pair phone app leaves to %s, under a page\n", page_name());
        return;
    }
    if (pair_page_.window_open()) {
        pair_page_.close();
        pair_shut_ = true;
        return;
    }
    const char* cause = !pair_held_ ? "hello" : pair_shut_ ? "pair end" : "window end";
    const char* to = "home";
    if (np_target()) {
        open_now_playing(now);
        if (phase_ != Phase::NpEnter)
            return;
        leave_pages(from, stack_.size(), now);
        pair_np_ = (int)from;
        to = "now playing";
    } else if (from) {
        pd_page(PageId::Bt, now);
        to = "bluetooth";
    } else {
        go_home(now);
    }
    log_info("funeos: pair phone app leaves to %s, %s\n", to, cause);
}

std::shared_ptr<const Snapshot> App::link_library() const { return player_ ? player_->library() : nullptr; }

bool App::link_hello(const std::string& device, int64_t now)
{
    now = step_time(now);
    bool bound = !pair_page_.bound_phone().empty() && device == pair_page_.bound_phone();
    if (in_stack(PageId::CompanionPair) && prefs().companion &&
        (bound || device == bt_.companion_phone || (bt_.companion_phone.empty() && (bind_.empty() || bind_ == device)))) {
        if (!pair_due_) {
            pair_held_ = pair_shut_ = false;
            pair_lit_ = -1;
        }
        pair_due_ = true;
        pair_page_.hello(now);
    }
    if (!prefs().companion || !bt_.companion_phone.empty() || !bt_send_)
        return true;
    if (!bind_.empty())
        return bind_ == device;
    bind_ = device;
    printf("funeos: companion phone %s bound\n", bt_address(device).c_str());
    BtCommand c;
    c.type = BtCommand::Companion;
    c.n = 1;
    c.path = device;
    bt_send_->post(c);
    return true;
}

const PhoneArt* App::link_phone_art() const
{
    return link_phone() && art_.matches(phone_view_) && !art_.jpg.empty() ? &art_ : nullptr;
}

LinkSig App::link_sig(int64_t now, bool card_cause) const
{
    LinkSig s;
    s.sleep_at = board::kLpaSleep && sleep_at_ >= 0 ? sleep_at_ + slept_ms_ : sleep_at_;
    s.play_log = playlog_ ? playlog_->newest() : 0;
    s.receiver = receiver_hold();
    bool phone = phone_track();
    const BtPhone& ph = phone_view_;
    s.source = phone ? proto::val::SOURCE::phone : proto::val::SOURCE::local;
    if (sys_) {
        s.battery = std::min(sys_->battery(), 100);
        s.charging = sys_->charging();
        namespace c = proto::val::CARD;
        bool busy = sys_->card_run() || sys_->exported() || sys_->formatting() || sys_->card_changing();
        s.card = sys_->card_out()                   ? c::out
                 : !card_cause                      ? c::ready
                 : busy || card_status().empty()    ? c::busy
                                                    : c::error;
    }
    s.output = phone ? proto::val::OUTPUT::phoneReceiver
                             : bt_sending_ ? proto::val::OUTPUT::btHeadset : proto::val::OUTPUT::wired;
    s.eq_out = eq_output();
    if (player_) {
        s.volume = player_->volume();
        s.max_volume = player_->volume_cap();
        s.volume_pct = player_->percent();
        s.step_pct = player_->volume_step_pct();
        s.max_pct = scale_p(s.max_volume, s.max_volume);
        s.queue_rev = player_->link_queue_rev();
        s.slot = player_->slot();
        s.slots = player_->slots();
    }
    if (phone) {
        s.title = ph.title;
        s.artist = ph.artist;
        s.album = ph.album;
        s.duration = ph.duration;
        s.phone_name = ph.name;
        if (const PhoneArt* a = link_phone_art()) {
            s.art = true;
            s.art_crc = a->crc;
        }
        s.track_no = ph.track;
        s.tracks = ph.tracks;
        s.playing = ph.playing();
        s.shuffle = bt_shuffle_on(ph.shuffle);
        s.repeat = bt_repeat_mode(ph.repeat);
        s.position = ph.position_ms(now);
        return s;
    }
    if (!player_)
        return s;
    std::shared_ptr<const Snapshot> lib = player_->library();
    uint32_t i = player_->track();
    if (lib && i < lib->tracks()) {
        s.track = lib->track(i).id;
        LrcHave have = lyrics_.timed ? LrcHave::Synced : lrc_have({}, lyrics_.plain);
        if (lyrics_.track == i && !lyrics_.pending && !lyrics_.unread)
            s.lyrics = (int)have;
        if (s.lyrics > (int)LrcHave::None)
            s.lyrics_crc = lyrics_.crc;
        if (s.lyrics >= 0 && !lyrics_.src.empty())
            s.lyrics_offset = lyrics_.offset_ms;
        if (favs_ && favs_->ready() && link_card_mounted())
            s.favorite = favs_->has(i) ? 1 : 0;
    }
    s.playing = player_->playing();
    s.held = player_->position_held();
    s.shuffle = player_->shuffle();
    s.repeat = (int)player_->repeat();
    s.position = player_->position_ms();
    return s;
}

LinkSig App::link_state(LinkWriter& w, uint32_t lib_rev, const LinkTime& at, bool card_cause, bool svc) const
{
    namespace t = proto::tag::STATE;
    int64_t now = at.mono;
    LinkSig s = link_sig(now, card_cause);
    w.u8(t::source, (uint8_t)s.source).u8(t::output, (uint8_t)s.output);
    bool phone = s.source == proto::val::SOURCE::phone;
    if (phone) {
        w.u64(t::track, 0).str(t::title, s.title).str(t::artist, s.artist);
        for (const std::string& a : split_artists({s.artist}, ""))
            w.str(t::artists, a);
        w.u32(t::durationMs, s.duration).u32(t::positionMs, (uint32_t)std::max<int64_t>(0, s.position));
    } else if (player_) {
        std::shared_ptr<const Snapshot> lib = player_->library();
        uint32_t i = player_->track();
        if (lib && i < lib->tracks()) {
            const LibTrack& tr = lib->track(i);
            w.u64(t::track, tr.id).str(t::title, lib->str(tr.title)).str(t::artist, lib->str(tr.artist));
            std::vector<std::string> names, mbids;
            link_artists(*lib, i, names, mbids);
            for (const std::string& a : names)
                w.str(t::artists, a);
            for (const std::string& id : mbids)
                w.str(t::mbids, id);
        } else if (remote_track(i)) {
            TrackView v = player_->info(i);
            w.str(t::title, v.title).str(t::artist, v.artist);
            for (const std::string& a : v.artists)
                w.str(t::artists, a);
            for (const std::string& id : v.mbids)
                w.str(t::mbids, id);
            uint64_t key = 0;
            if (svc && svc_path_key(v.service, v.path, key))
                w.str(t::service, v.service).u64(t::serviceKey, key);
        }
        w.u32(t::durationMs, (uint32_t)std::max<int64_t>(0, player_->duration_ms()))
            .u32(t::positionMs, (uint32_t)std::max<int64_t>(0, s.position));
    }
    w.u64(t::sampleMs, (uint64_t)at.boot).flag(t::playing, s.playing).flag(t::positionHeld, s.held);
    w.flag(t::shuffle, s.shuffle).u8(t::repeat, (uint8_t)s.repeat);
    w.u16(t::volume, (uint16_t)s.volume).u16(t::maxVolume, (uint16_t)s.max_volume);
    if (player_)
        w.u8(t::volumePct, (uint8_t)s.volume_pct).u8(t::volumeStepPct, (uint8_t)s.step_pct)
            .u8(t::maxVolumePct, (uint8_t)s.max_pct);
    if (s.battery >= 0)
        w.u8(t::battery, (uint8_t)s.battery);
    if (sys_)
        w.flag(t::charging, s.charging);
    w.u32(t::queueRev, s.queue_rev).u32(t::slot, s.slot).u32(t::slots, s.slots).u32(t::libRev, lib_rev);
    if (phone) {
        w.str(t::album, s.album).str(t::phoneName, s.phone_name);
        if (s.track_no)
            w.u32(t::phoneTrackNo, s.track_no);
        if (s.tracks)
            w.u32(t::phoneTracks, s.tracks);
    } else if (player_) {
        std::shared_ptr<const Snapshot> lib = player_->library();
        uint32_t i = player_->track();
        if (lib && i < lib->tracks() && lib->track(i).album < lib->albums())
            w.str(t::album, lib->str(lib->album(lib->track(i).album).title));
        else if (remote_track(i)) {
            const TrackView* v = player_->remote().get(i);
            if (v && !v->album.empty())
                w.str(t::album, v->album);
        }
    }
    w.u32(t::sleepLeftS, sleep_at_ > now ? (uint32_t)((sleep_at_ - now + 999) / 1000) : 0);
    if (s.lyrics >= 0)
        w.flag(t::lyrics, s.lyrics == (int)LrcHave::Synced).flag(t::lyricsPlain, s.lyrics == (int)LrcHave::Plain);
    if (s.lyrics > (int)LrcHave::None)
        w.u32(t::lyricsCrc, s.lyrics_crc);
    if (s.lyrics_offset)
        w.i32(t::lyricsOffsetMs, s.lyrics_offset);
    if (s.favorite >= 0)
        w.flag(t::favorite, s.favorite != 0);
    if (s.card >= 0)
        w.u8(t::card, (uint8_t)s.card);
    if (s.receiver)
        w.flag(t::receiver, true);
    return s;
}

LinkResult App::link_command(const LinkCommand& c, int64_t now)
{
    now = step_time(now);
    namespace m = proto::msg;
    namespace v = proto::val;
    if (!player_)
        return LinkResult(proto::err::busy);
    idle_from_ = std::max(idle_from_, now);
    if (c.type == m::VOLUME) {
        if (c.body.has("set")) {
            int n = std::clamp((int)c.body.u("set"), 0, player_->volume_cap());
            player_->set_volume(n, now);
        } else if (c.body.has("percent")) {
            player_->set_number((int)std::min<uint64_t>(c.body.u("percent"), 100), now);
        } else if (c.body.has("step")) {
            if (c.body.i("step") != 0)
                player_->step_volume((int)c.body.i("step"), now);
        } else {
            return LinkResult(proto::err::badValue);
        }
        return LinkResult();
    }
    if (c.type != m::TRANSPORT || !c.body.has("cmd"))
        return LinkResult(proto::err::badValue);
    uint64_t cmd = c.body.u("cmd");
    if (receiver_hold() && !phone_.active && !player_->playing()) {
        namespace tc = v::TRANSPORT_CMD;
        bool player = false, sink = false;
        const std::string& sel = bt_.last_phone.empty() ? phone_.path : bt_.last_phone;
        for (const BtPlayer& pl : bt_.players)
            player = player || (!sel.empty() && pl.device == sel);
        for (const BtPcm& pc : bt_.pcms)
            sink = sink || (!sel.empty() && pc.device == sel && pc.transport == "A2DP-sink");
        if (cmd == tc::toggle || cmd == tc::play) {
            if (!player || !sink)
                return LinkResult(proto::err::refused, kLinkReceiver);
            bt_post(BtCommand::Player, "", "Play");
            return LinkResult();
        }
        if (player && (cmd == tc::pause || cmd == tc::next || cmd == tc::prev)) {
            bt_post(BtCommand::Player, "", cmd == tc::pause ? "Pause" : cmd == tc::next ? "Next" : "Previous");
            return LinkResult();
        }
    }
    if (dac_held() && !phone_.active) {
        namespace tc = v::TRANSPORT_CMD;
        if (cmd == tc::toggle || cmd == tc::play || cmd == tc::next || cmd == tc::prev || cmd == tc::seek)
            return LinkResult(proto::err::refused, kLinkUsbDac);
    }
    Event e{};
    switch (cmd) {
    case v::TRANSPORT_CMD::toggle:
    case v::TRANSPORT_CMD::next:
    case v::TRANSPORT_CMD::prev:
        e.kind = cmd == v::TRANSPORT_CMD::toggle ? Ev::Play : cmd == v::TRANSPORT_CMD::next ? Ev::Next : Ev::Prev;
        e.ms = now;
        if (phone_.active) {
            if (const char* pm = phone_method(e.kind, phone_.playing()))
                bt_post(BtCommand::Player, "", pm);
            return LinkResult();
        }
        if ((link_card_busy() || !card_queue_ok()) && !(e.kind == Ev::Play && player_->playing()))
            return LinkResult(proto::err::busy, kCardUnavailable);
        transport(e, now);
        return LinkResult();
    case v::TRANSPORT_CMD::play:
        if (phone_.active)
            bt_post(BtCommand::Player, "", "Play");
        else if (!player_->playing() && (link_card_busy() || !card_queue_ok()))
            return LinkResult(proto::err::busy, kCardUnavailable);
        else
            player_->resume();
        break;
    case v::TRANSPORT_CMD::pause:
        if (phone_.active)
            bt_post(BtCommand::Player, "", "Pause");
        else
            player_->pause();
        break;
    case v::TRANSPORT_CMD::seek:
        if (phone_track())
            return LinkResult(proto::err::refused);
        if (!c.body.has("seekMs"))
            return LinkResult(proto::err::badValue);
        if ((link_card_busy() || !card_queue_ok()))
            return LinkResult(proto::err::busy, kCardUnavailable);
        player_->seek_ms((int64_t)c.body.u("seekMs"));
        break;
    case v::TRANSPORT_CMD::shuffle:
        if (phone_track() && !phone_.has_shuffle)
            return LinkResult(proto::err::refused);
        if (!c.body.has("on"))
            return LinkResult(proto::err::badValue);
        if (phone_track()) {
            bool on = c.body.u("on") != 0;
            if (bt_shuffle_on(phone_.shuffle) != on)
                phone_set("Shuffle", on ? "alltracks" : "off");
            return LinkResult();
        }
        if ((link_card_busy() || !card_queue_ok()))
            return LinkResult(proto::err::busy, kCardUnavailable);
        player_->set_shuffle(c.body.u("on") != 0);
        break;
    case v::TRANSPORT_CMD::repeat: {
        if (phone_track() && !phone_.has_repeat)
            return LinkResult(proto::err::refused);
        uint64_t want = c.body.u("repeat", 3);
        if (want > 2)
            return LinkResult(proto::err::badValue);
        if (phone_track()) {
            if ((uint64_t)bt_repeat_mode(phone_.repeat) != want)
                phone_set("Repeat", want == 0 ? "off" : want == 1 ? "alltracks" : "singletrack");
            return LinkResult();
        }
        player_->set_repeat((fa::Repeat)want);
        break;
    }
    default:
        return LinkResult(proto::err::badValue);
    }
    poll_player(now);
    np_.invalidate();
    return LinkResult();
}

void App::draw_np_variant(int64_t now, Presenter& p)
{
#ifdef FD_BOARD_A105
    if (gpu_land_skip(p))
        return;
#endif
    int64_t e = lyr_back_at_ < 0 ? now - var_at_ : 2 * lyr_back_at_ - var_at_ - now;
    p.begin_full();
    Surface dst = p.warp_target();
    int cx = fx_round(kPortraitW * tok::motion_nowPlayingOriginX), cy = fx_round(kPortraitH * tok::motion_nowPlayingOriginY);
    Canvas dc(dst);
    np_.draw_backdrop(dc, now, kScreen);
    Surface from = layer_[0].surface(), to = layer_[1].surface();
    bool done;
    if (var_in_) {
        int out = ms(tok::motion_nowPlayingFade), in = ms(tok::motion_nowPlayingIn);
        if (e < out) {
            blend_scaled_premul(from, var_alpha_.data(), dst, kOne, cx, cy,
                                256 - alpha256(curve(Curve::Pop, progress(e, out))));
        } else {
            fx t = curve(Curve::EaseIn, progress(e - out, in));
            blend_scaled_premul(to, np_alpha_.data(), dst, fx_lerp(tok::motion_nowPlayingScale, kOne, t), cx, cy,
                                alpha256(t));
        }
        done = e >= out + in;
    } else {
        int d = ms(tok::motion_variantFade);
        if (e < d)
            blend_scaled_premul(from, var_alpha_.data(), dst, kOne, cx, cy,
                                256 - alpha256(curve(Curve::Decel, progress(e, d))));
        else
            blend_scaled_premul(to, np_alpha_.data(), dst, kOne, cx, cy,
                                alpha256(curve(Curve::Decel, progress(e - d, d))));
        done = lyr_back_at_ < 0 ? e >= 2 * d : e <= 0;
    }
    strip_drawn_ = nav_on() && strip_.visible(now);
    if (strip_drawn_) {
        dc.set_clip(kScreen);
        draw_strip(dc, now);
    }
    p.present_warp();
    if (done) {
        end_np_fade();
        full_redraw();
    }
}

PageId App::jump_mode() const
{
    return in_stack(PageId::UsbDac) ? PageId::UsbDac : in_stack(PageId::Bt) ? PageId::Bt : PageId::Hub;
}

bool App::jump_blocked(PageId to) const
{
    PageId mode = jump_mode();
    auto at = [this](PageId id) {
        int i = 0;
        while (i < (int)stack_.size() && stack_[(size_t)i].id != id)
            i++;
        return i;
    };
    bool kept = mode == to || (in_stack(to) && at(to) > at(mode));
    return mode != PageId::Hub && gate_shut(mode) && !kept;
}

void App::open_bt_page(int64_t now)
{
    PageId mode = jump_mode();
    if (jump_blocked(PageId::Bt)) {
        guard_leave(mode, GuardGo::Bluetooth, now);
        return;
    }
    if (!press_take(PageId::Bt, (int)PageId::Bt))
        bt_page_.open(bt_.role == BtRole::Headphones ? BtPage::Headphones : BtPage::Phone, now);
    pd_page(PageId::Bt, now);
    if (mode == PageId::UsbDac && phase_ == Phase::PageExit && !popping_)
        leave_mode_page(PageId::UsbDac);
}

void App::open_settings_page(int64_t now)
{
    PageId mode = jump_mode();
    if (jump_blocked(PageId::Settings)) {
        guard_leave(mode, GuardGo::Settings, now);
        return;
    }
    if (!in_stack(PageId::Settings) && !press_take(PageId::Settings, (int)PageId::Settings))
        settings_.open(prefs(), settings_info(), now);
    pd_page(PageId::Settings, now);
    if (mode == PageId::UsbDac && phase_ == Phase::PageExit && !popping_)
        leave_mode_page(PageId::UsbDac);
}

void App::open_search_page(int64_t now)
{
    PageId mode = jump_mode();
    if (jump_blocked(PageId::Search)) {
        guard_leave(mode, GuardGo::Search, now);
        return;
    }
    search_kbd_ = true;
    if (!in_stack(PageId::Search)) {
        run_search(now);
        search_hub_.open_first(now);
    }
    pd_page(PageId::Search, now);
    if (mode == PageId::UsbDac && phase_ == Phase::PageExit && !popping_)
        leave_mode_page(PageId::UsbDac);
}

void App::open_wifi_page(int64_t now)
{
    if (!wifi_send_)
        return;
    PageId mode = jump_mode();
    if (press_take(PageId::Wifi, (int)PageId::Wifi))
        wifi_page_.scan();
    else
        wifi_page_.open(now);
    pd_page(PageId::Wifi, now);
    if (mode == PageId::UsbDac && phase_ == Phase::PageExit && !popping_)
        leave_mode_page(PageId::UsbDac);
}

void App::bar_transport(Ev k, int64_t now)
{
    if (in_stack(PageId::UsbDac))
        return;
    Event ev{k, now};
    if (!phone_key(ev))
        transport(ev, now);
}

void App::go_home(int64_t now)
{
    if (!page_settled() || over_ != Over::None)
        return;
    if (stack_.empty()) {
        if (qp_front_)
            show_quickplay(false, now);
        return;
    }
    PageId mode = jump_mode();
    if (mode != PageId::Hub && gate_shut(mode)) {
        guard_leave(mode, GuardGo::Home, now);
        return;
    }
    leave_pages(0, stack_.size() - 1, now);
    eq_.confirm();
    bt_page_.eq_pane().confirm();
    usb_dac_page_.eq_pane().confirm();
    if (phase_ == Phase::Np) {
        stack_root(PageId::Np);
        home_under(now);
        close_now_playing(now);
        hub_.folder_root(now);
        return;
    }
    stack_root(top());
    pop_page(now, false);
    hub_.folder_root(now);
}

void App::nav_layout()
{
    fx b = nav_bottom();
    turn_gen_++;
    set_content_bottom(b);
    hub_.set_bottom(b);
    search_hub_.set_bottom(b);
    for (DetailPage* pg :
         std::initializer_list<DetailPage*>{&artist_, &album_, &albcol_, &queue_, &playlists_, &list_page_, &history_,
                                            &stream_page_, &apps_page_, &svc_page_, &svc_artist_, &svc_album_,
                                            &svc_login_})
        pg->set_bottom(b);
    eq_.set_bottom(b);
    bt_page_.list().set_bottom(b);
    bt_page_.phones_list().set_bottom(b);
    bt_page_.eq_pane().list().set_bottom(b);
    usb_dac_page_.eq_pane().list().set_bottom(b);
    wifi_page_.list().set_bottom(b);
    settings_.fit_bottom();
    drawn_.clear();
    menu_stale_ = peek_stale_ = true;
    full_redraw();
}

unsigned App::nav_set_of(bool home, PageId id) const
{
    if (home)
        return 0;
    unsigned s = 1u << NavBar::Back | 1u << NavBar::Home;
    bool live = true;
    switch (prefs().nav_button) {
    case NavButton::NowPlaying:
        live = id != PageId::Np && np_target();
        break;
    case NavButton::Bluetooth:
        live = id != PageId::Bt;
        break;
    case NavButton::Search:
        live = id != PageId::Search;
        break;
    case NavButton::Settings:
        live = id != PageId::Settings;
        break;
    default:
        break;
    }
    return live ? s | 1u << NavBar::Custom : s;
}

unsigned App::nav_set() const { return nav_set_of(stack_.empty(), top()); }

unsigned App::nav_page_set() const { return !stack_.empty() && top() == PageId::Np ? 0 : nav_set(); }

unsigned App::nav_next_set() const
{
    PageId to = pending_page_;
    if (phase_ == Phase::PageExit && popping_) {
        if (stack_.size() < 2)
            return 0;
        to = stack_[stack_.size() - 2].id;
    }
    return to == PageId::Np ? 0 : nav_set_of(false, to);
}

const char* App::nav_custom() const
{
    bool playing = phone_track_ ? phone_view_.playing() : player_ && player_->playing();
    return NavBar::glyph_of(prefs().nav_button, playing);
}

void App::nav_alpha(int64_t now, fx a[NavBar::kSlots]) const
{
    unsigned cur = nav_page_set(), other = cur;
    fx t = kOne;
    bool out = false;
    int64_t e = now - phase_start_;
    switch (phase_) {
    case Phase::PageExit:
        other = nav_next_set();
        t = curve(Curve::ExpIn6, progress(e, (int)(phase_end_ - phase_start_)));
        out = true;
        break;
    case Phase::PageEnter:
        other = nav_leave_;
        t = curve(Curve::ExpOut6, progress(e, (int)(phase_end_ - phase_start_)));
        break;
    case Phase::HomeExit:
        other = nav_next_set();
        t = progress(e, (int)(phase_end_ - phase_start_));
        out = true;
        break;
    case Phase::HomeEnter:
        other = nav_leave_;
        t = progress(e, (int)(phase_end_ - phase_start_));
        break;
    case Phase::Np:
        cur = nav_set();
        for (int i = 0; i < NavBar::kSlots; i++)
            a[i] = cur >> i & 1 ? kOne : 0;
        return;
    default:
        for (int i = 0; i < NavBar::kSlots; i++)
            a[i] = nav_fade_[i].at(now);
        return;
    }
    for (int i = 0; i < NavBar::kSlots; i++) {
        bool in = cur >> i & 1, there = other >> i & 1;
        a[i] = !in ? 0 : there ? kOne : out ? kOne - t : t;
    }
}

void App::nav_settle(int64_t now)
{
    unsigned s = nav_page_set();
    for (int i = 0; i < NavBar::kSlots; i++) {
        fx to = s >> i & 1 ? kOne : 0;
        if (turns_ != nav_turns_)
            nav_fade_[i].set(to);
        else if ((s ^ nav_set_drawn_) >> i & 1)
            nav_fade_[i].retarget(now, to, ms(tok::motion_toggleSwap), Curve::Linear);
    }
    nav_turns_ = turns_;
    nav_set_drawn_ = s;
    nav_leave_ = s;
}

bool App::nav_due(int64_t now) const
{
    if (!nav_on() || stack_.empty() || storage_ || off_ || saver_.visible(now) || lock_shown_ || over_ != Over::None)
        return false;
    if (phase_ != Phase::Home && phase_ != Phase::Page && phase_ != Phase::Np)
        return false;
    if (phase_ == Phase::Np && !strip_.visible(now))
        return false;
    if (phase_ != Phase::Np && (!nav_shown_ || nav_page_set() != nav_set_drawn_ || turns_ != nav_turns_))
        return true;
    return look_due(now);
}

bool App::look_due(int64_t now) const
{
    if (nav_.press.stale(now) || (nav_swap_at_ >= 0 && now - nav_swap_at_ < ms(tok::motion_toggle)) ||
        nav_drawn_.pop != kOne)
        return true;
    for (int i = 0; phase_ != Phase::Np && i < NavBar::kSlots; i++)
        if (alpha256(nav_fade_[i].at(now)) != alpha256(nav_drawn_.alpha[i]))
            return true;
    return nav_glyph_ && strcmp(nav_custom(), nav_glyph_) != 0;
}

NavBar::Look App::nav_glyphs(int64_t now, int y)
{
    const char* g = nav_custom();
    if (nav_glyph_ && strcmp(g, nav_glyph_) != 0)
        nav_swap_at_ = now;
    nav_glyph_ = g;
    fx a[NavBar::kSlots];
    nav_alpha(now, a);
    fx pop = kOne;
    int64_t e = now - nav_swap_at_;
    if (nav_swap_at_ >= 0 && e < ms(tok::motion_toggle)) {
        pop = fx_lerp(tok::motion_toggleScale, kOne, curve(Curve::BezierPop, progress(e, ms(tok::motion_toggle))));
        a[NavBar::Custom] = fx_mul(a[NavBar::Custom], progress(e, ms(tok::motion_toggleSwap)));
    }
    return nav_.look(a, g, pop, y, now);
}

void App::paint_band(Canvas& c)
{
    Rect b = NavBar::band();
    if (top() == PageId::Artist || top() == PageId::Album || top() == PageId::AlbumCol)
        c.fill(b, tok::color_bg);
    else
        page_ground(c, b);
}

void App::draw_nav(Canvas& c, int64_t now)
{
    c.set_clip(NavBar::band());
    paint_band(c);
    nav_.draw(c, glyphs_, nav_glyphs(now, 0), 256);
}

void App::overlay_band(const Surface& dst, int64_t now)
{
    if (!bar_over())
        return;
    Canvas c(dst);
    c.set_clip(NavBar::band());
    paint_band(c);
    nav_drawn_ = nav_glyphs(now, 0);
    nav_.draw(c, glyphs_, nav_drawn_, 256);
}

Rect App::nav_tail(Presenter& p, Rect d, int64_t now, bool was)
{
    if (phase_ == Phase::Np) {
        bool shown = strip_.visible(now);
        if (shown) {
            Canvas c(p.draw_target());
            c.set_clip(d);
            draw_strip(c, now);
        }
        strip_drawn_ = shown;
        return d;
    }
    strip_drawn_ = false;
    if (stack_.empty()) {
        nav_shown_ = false;
        nav_drawn_ = NavBar::Look{};
        return d;
    }
    NavBar::Look l = nav_glyphs(now, 0);
    Rect band = NavBar::band();
    nav_shown_ = true;
    if (was && l == nav_drawn_ && d.intersect(band).empty())
        return d;
    Canvas c(p.draw_target());
    c.set_clip(band);
    paint_band(c);
    nav_.draw(c, glyphs_, l, 256);
    nav_drawn_ = l;
    return d.unite(band);
}

int App::strip_offset(int64_t now) const { return fx_round(to_px(fx_mul(tok::navH, kOne - strip_.eased(now)))); }

NavBar::Look App::strip_look(int64_t now)
{
    Scope scope(Fit::Std, "np.strip");
    return nav_glyphs(now, strip_offset(now));
}

void App::draw_strip(Canvas& c, int64_t now)
{
    Scope scope(Fit::Std, "np.strip");
    fx e = strip_.eased(now), a = strip_.fade(now);
    strip_.drawn(now);
    NavBar::Look l = strip_look(now);
    nav_drawn_ = l;
    if (e <= 0 || a <= 0)
        return;
    c.blend(Rect{0, px(NavBar::top()) + l.y, kPortraitW, kPortraitH + l.y}, tok::color_black,
            alpha256(fx_mul(a, tok::scrim_overlay_alpha)));
    nav_.set_rings(true);
    nav_.draw(c, glyphs_, l, alpha256(a));
    nav_.set_rings(false);
}

bool App::strip_hit(const Event& in, int64_t now) const
{
    Scope scope(Fit::Std, "np.strip");
    return nav_on() && phase_ == Phase::Np && strip_.visible(now) && scoped(in).y >= NavBar::top();
}

bool App::bar_event(const Event& e, int64_t now)
{
    int slot = -1;
    bool used = bar_touch(e, now, slot);
    if (slot >= 0)
        bar_act(slot, now);
    return used;
}

bool App::bar_touch(const Event& in, int64_t now, int& act)
{
    bool np = np_phase(phase_);
    Scope scope(np ? Fit::Std : Fit::Page, "bar");
    Event e = scoped(in);
    if (e.kind == Ev::TouchDown) {
        bar_touch_ = false;
        bar_slot_ = -1;
        if (e.y < NavBar::top() || !(np ? strip_hit(e, now) : bar_here()))
            return false;
        bar_touch_ = true;
        bar_x_ = e.x;
        bar_y_down_ = e.y;
        bar_turns_ = turns_;
        if (np)
            strip_.show(now);
        if (!page_settled() || overlay_moving())
            return true;
        fx a[NavBar::kSlots];
        nav_alpha(now, a);
        nav_.set_rings(np);
        bar_slot_ = nav_.hit(e.x, e.y, a);
        nav_.set_rings(false);
        if (bar_slot_ >= 0)
            nav_.press.down(bar_slot_, now);
        return true;
    }
    if (!bar_touch_ || (e.kind != Ev::TouchMove && e.kind != Ev::TouchUp))
        return false;
    if (e.kind == Ev::TouchMove) {
        if (bar_slot_ >= 0 && !touch_tap(bar_x_, bar_y_down_, e.x, e.y)) {
            nav_.press.cancel(now);
            bar_slot_ = -1;
        }
        return true;
    }
    bar_touch_ = false;
    int slot = bar_slot_;
    bar_slot_ = -1;
    if (slot < 0)
        return true;
    if (!touch_tap(bar_x_, bar_y_down_, e.x, e.y) || !page_settled() || overlay_moving() || turns_ != bar_turns_) {
        nav_.press.cancel(now);
        return true;
    }
    nav_.press.tap(now);
    act = slot;
    return true;
}

void App::bar_act(int slot, int64_t now)
{
    bool np = phase_ == Phase::Np;
    if (np)
        strip_.show(now);
    if (slot == NavBar::Back) {
        if (over_ != Over::None)
            overlay_back(now);
        else if (np)
            np_back(now);
        else
            page_back(now);
        return;
    }
    NavButton b = prefs().nav_button;
    bool jump = slot == NavBar::Home || b == NavButton::NowPlaying || b == NavButton::Bluetooth ||
                b == NavButton::Search || b == NavButton::Settings;
    if (jump && kbd_.active() && kbd_.request().target != KbTarget::Search && kbd_.edited() &&
        (over_ == Over::Keyboard || discard_open())) {
        if (over_ == Over::Keyboard)
            open_dialog(DialogKind::Discard, "discard text?", {"discard", "keep"}, 1, now);
        discard_slot_ = slot;
        return;
    }
    if (jump && over_ != Over::None)
        overlay_drop(now);
    if (slot == NavBar::Home) {
        go_home(now);
        return;
    }
    switch (b) {
    case NavButton::Play:
        bar_transport(Ev::Play, now);
        break;
    case NavButton::NowPlaying:
        go_np(now);
        break;
    case NavButton::Bluetooth:
        open_bt_page(now);
        break;
    case NavButton::Next:
        bar_transport(Ev::Next, now);
        break;
    case NavButton::Shuffle:
        shuffle_library(now);
        break;
    case NavButton::Search:
        open_search_page(now);
        break;
    case NavButton::Settings:
        open_settings_page(now);
        break;
    }
}

}
