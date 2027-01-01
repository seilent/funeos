#include "devtree.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "../lib/search.h"
#include "../lib/section.h"
#include "app.h"
#include "detail.h"
#include "qppan.h"
#include "size.h"
#include "style.h"

namespace fd {

namespace {

constexpr HomeLay kHome = home_lay();
constexpr int kMaxActs = 64;

const char* const kNavNames[] = {"back", "home", "custom"};
const char* const kButtonNames[] = {"play", "nowplaying", "bluetooth", "next", "shuffle", "search", "settings"};
const char* const kVolNames[] = {"exit", "plus", "minus", "prev", "ring", "next", "lyrics"};
const char* const kPullNames[] = {"dimmer", "brighter", "brightness", "prev", "play", "next", "track"};
const char* const kAdjNames[] = {"exit", "up0", "down0", "up1", "down1"};
const char* const kPickerSlots[] = {"done", "cancel"};
const char* const kRingNames[3][3] = {
    {"shuffle", "repeat", "favorite"}, {"play", "shuffle", "repeat"}, {"skipback", "speed", "skipahead"}};
const char* const kDetailRings[] = {"play", "add", "shuffle"};

static_assert(sizeof(kNavNames) / sizeof(*kNavNames) == NavBar::kSlots, "one name per nav slot");
static_assert(sizeof(kButtonNames) / sizeof(*kButtonNames) == kNavButtons, "one name per nav button");
static_assert(sizeof(kVolNames) / sizeof(*kVolNames) == VolumeHud::Find + 1, "one name per volume part");
static_assert(sizeof(kPullNames) / sizeof(*kPullNames) == PullDown::kPanelItems - PullDown::Dimmer,
              "one name per pulldown item under the tiles");
static_assert(sizeof(kAdjNames) / sizeof(*kAdjNames) == AdjustHud::Down1 + 1, "one name per adjust part");
static_assert(sizeof(kPickerSlots) / sizeof(*kPickerSlots) == ClockPicker::kSlots, "one name per picker band slot");

const char* const kZoneNames[] = {"none",    "page",     "scroll",    "shared",   "keys",   "choices",  "pull",
                                  "bright",  "device",   "card",      "pullout",  "pulldrag", "pullband", "ask",
                                  "askout",  "tab",      "value",     "level",    "seek",   "letters",  "map",
                                  "left",    "right",    "low",       "lock",     "out"};
const char* const kHitNames[] = {"none", "item", "hero", "recent", "row", "header", "menu",   "field", "verb",
                                 "next", "column", "tile", "pin",  "choice", "heard", "device", "nine"};
static_assert(sizeof(kZoneNames) / sizeof(*kZoneNames) == (size_t)style::DevZone::Out + 1, "one name per style zone");
static_assert(sizeof(kHitNames) / sizeof(*kHitNames) == (size_t)style::Hit::Nine + 1, "one name per style hit");

std::string pull_name(const PullDown& p, int item)
{
    if (item < PullDown::Dimmer)
        return pull_tile((PullFn)item).id;
    if (item < PullDown::kPanelItems)
        return kPullNames[item - PullDown::Dimmer];
    if (item < PullDown::TabFunction)
        return "place" + std::to_string(item - PullDown::Place);
    if (item < PullDown::Cell)
        return item == PullDown::TabFunction ? "function" : item == PullDown::TabIcon ? "icon" : "open";
    if (p.info().edit.icons) {
        int i = p.cell_icon(item - PullDown::Cell);
        return i < 0 ? "pic-value" : std::string("pic-") + kPullIcons[(size_t)i].word;
    }
    PullFn f = p.cell_fn(item - PullDown::Cell);
    return std::string("fn-") + (f == PullFn::None ? "none" : pull_tile(f).id);
}

struct Id {
    char s[kDevIdMax] = {};
    size_t n = 0;

    explicit Id(const char* scope) { add(scope); }
    void put(char c)
    {
        if (n + 1 < kDevIdMax) {
            s[n++] = c;
            s[n] = 0;
        }
    }
    void add(const char* p)
    {
        while (*p)
            put(*p++);
    }
    void part(const char* p)
    {
        put('.');
        add(p);
    }
    void key(std::string_view k)
    {
        put('.');
        bool run = false;
        for (char ch : k) {
            char c = ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
            bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            if (ok)
                put(c);
            else if (!run)
                put('-');
            run = !ok;
        }
    }
    void hex(char tag, uint64_t v)
    {
        char b[24];
        snprintf(b, sizeof b, ".%c%llx", tag, (unsigned long long)v);
        add(b);
    }
    void num(const char* tag, int v)
    {
        char b[24];
        snprintf(b, sizeof b, "%s%d", tag, v);
        add(b);
    }
};

template <class F> void ordinal(Id& id, int i, int count, const char* scope, F base)
{
    int seen = 0, at = 0;
    for (int j = 0; j < count; j++) {
        Id o(scope);
        base(j, o);
        if (strcmp(o.s, id.s))
            continue;
        seen++;
        if (j == i)
            at = seen;
    }
    if (seen > 1)
        id.num("~", at);
}

bool hex_digit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

void mask_addr(char* t, size_t n)
{
    for (size_t i = 0; i + 17 <= n; i++) {
        if ((i > 0 && t[i - 1] != ' ') || (i + 17 < n && t[i + 17] != ' '))
            continue;
        bool ok = true;
        for (size_t k = 0; k < 17 && ok; k++)
            ok = k % 3 == 2 ? t[i + k] == ' ' : hex_digit(t[i + k]);
        if (!ok)
            continue;
        for (size_t k = 0; k < 11; k++)
            if (k % 3 != 2)
                t[i + k] = 'x';
        i += 16;
    }
}

void set_text(DevEl& e, std::string_view s) { mask_addr(e.text, search_fold_to(s, e.text, kDevTextMax)); }

int edge_px(fx u) { return -fx_floor(-to_px(u)); }

int edge64(pos64 u)
{
    int64_t p = u * ppu();
    return (int)-((-p) >> (2 * kFxBits));
}

Rect unit_rect(fx x0, fx y0, fx x1, fx y1) { return {edge_px(x0), edge_px(y0), edge_px(x1), edge_px(y1)}; }

fx mid(int a, int b) { return (fx)(((int64_t)a + b) << (kFxBits - 1)); }

Event touch_at(fx x, fx y)
{
    Event e{Ev::TouchDown};
    e.px_x = x;
    e.px_y = y;
    e.ppu = tok::u;
    e.x = fx_div(x, tok::u);
    e.y = fx_div(y, tok::u);
    return e;
}

bool np_phase(Phase p) { return p == Phase::NpEnter || p == Phase::Np || p == Phase::NpExit; }

bool place(Rect& r, uint8_t& flags)
{
    Rect c = r.intersect(kScreen);
    if (c.empty())
        return false;
    if (!same_rect(c, r))
        flags |= kElClip;
    r = c;
    return true;
}

struct LEnt {
    int r = 0, c = 0;
    bool ring = false;
    uint64_t key = 0;
    Rect rect;
};

}

struct DevTree::Surf {
    enum Site {
        SNone,
        SLock,
        SSaver,
        SStorage,
        SNav,
        SRow,
        SLead,
        STitle,
        SNotes,
        SJump,
        SKbd,
        SVol,
        SMini,
        SPull,
        SAdjust,
        SNum,
        SPicker,
        SToast,
        SChrome,
        SSet,
        SList,
        SRing,
        SHome,
        STile,
        SQpMenu,
        SNp,
        SPair,
        SPan,
        SAct,
        SPart,
        SStyle
    };
    enum NpPart { NpTitle = NowPlaying::kMarkPress + 1, NpArt, NpSeek, NpLine };
    enum PagePart { PHeader, PRing, PArt, PHead, PSlide, PField, PRow, PMiddle, PPrev, PNext };
    enum PanKind { PanBand, PanContent, PanScreen, PanMenu, PanStyle };
    enum class Route { Off, Lock, Guard, Saver, Over, Storage, Home, Qp, Np, Page, None };
    struct Hit {
        int surf = SNone, a = 0, b = 0;
        bool operator==(const Hit& o) const { return surf == o.surf && a == o.a && b == o.b; }
    };

    App& app;
    int64_t now;
    const char* pre = "";
    size_t pre_n = 0;
    DevEl* out = nullptr;
    size_t cap = 0, n = 0;
    bool check = false;
    const char* want = nullptr;
    DevEl* found = nullptr;
    bool got = false;
    const Hit* hit_want = nullptr;

    explicit Surf(App& a) : app(a), now(a.time_now()) {}

    bool done() const { return want || hit_want ? got : n >= cap; }
    bool wants(const char* surf) const;
    DevEl* emit(const Id& id, Rect r, uint16_t cls, uint8_t flags, Hit h);
    void all();
    void lock();
    void saver();
    void storage();
    void nav();
    void overlay();
    void menu();
    void jump();
    void kbd();
    void vol();
    void pull();
    void adjust();
    void picker();
    void toast();
    void page();
    void chrome(const char* sc);
    void ring(const char* sc);
    void login(const char* sc);
    void own(const char* sc);
    void rings(const char* sc, const RingRow& r, int y0, int y1, uint16_t cls);
    void content(const char* sc);
    void band();
    void screen();
    void settings(const char* sc);
    void list(const char* sc);
    void home();
    void qp();
    void np();
    void rail();

    static Route route(App& a);
    static Hit resolve(App& a, int64_t now, fx x, fx y);
    static bool pan_hit(App& a, int kind, fx x, fx y);
    static bool pull_band(App& a, const Event& e);
    static Hit nav_hit(App& a, int64_t now, const Event& in, bool& took);
    static Hit over_hit(App& a, int64_t now, const Event& e);
    static Hit page_hit(App& a, const Event& e);
    static Hit own_hit(App& a, PageId pg, const Event& in);
    static Hit np_hit(App& a, int64_t now, const Event& in);
    static int chrome_part(App& a, const Chrome& c, fx x, fx y);
    static bool list_rect(ListView& v, int r, int c, bool ring, const int* spot, Rect& out);
    static bool ring_spot(App& a, PageId pg, const ListView& v, int* spot);
    static bool cell_keyed(PageId pg, const ListView& v);
    static void list_id(const ListView& v, const LEnt& e, bool keyed, Id& id);
    static ListView* page_list(App& a, PageId pg);
    static bool page_blocked(App& a, PageId pg);
    static const PairingDraw* pair_draw(App& a, PageId pg);
    static uint16_t page_cls(PageId pg);
    static uint16_t row_cls(App& a, PageId pg);
    static uint16_t list_cls(App& a, PageId pg, int r, uint16_t base);
    static uint16_t svc_row_cls(App& a, const std::string& id);
    static uint16_t chrome_cls(PageId pg, int part);
    static const char* dialog_scope(App::DialogKind k);
    static const char* over_scope(App& a);
    static std::string_view menu_word(App& a, int i);
    static void menu_id(App& a, const char* sc, int i, Id& id);
    static uint16_t sheet_cls(App& a, int i);
    static SettingsPage::Key row_opener(App& a);
    static void jump_id(int i, Id& id);
    static void settings_id(App& a, const char* sc, int i, Id& id);
    static void tile_id(const Quickplay& q, int i, Id& id);
    static uint16_t tile_cls(App& a, const QpTile* t);
    static uint16_t transport_cls(App& a);
    static const char* ring_name(const NowPlaying& p, int i);
    static bool press(App& a, Id& id);
    static bool over_press(App& a, Id& id);
    static bool page_press(App& a, Id& id);
    static bool own_press(App& a, PageId pg, const char* sc, Id& id);
    static bool np_press(App& a, Id& id);
    static bool offscreen(App& a, const char* id, DevOff& off);
    static bool styled(App& a);
    static void style_id(const style::DevSpot& s, Id& id);
    static Hit style_hit(const style::DevSpot& s);
    static style::DevSpot style_at(App& a, int64_t now, fx x, fx y);
    static bool style_off(App& a, const char* id, DevOff& off);
    static uint16_t focus_cls(App& a);
    static uint16_t adj_cls(App& a);
};

bool DevTree::Surf::wants(const char* surf) const
{
    const char* p = want ? want : pre;
    size_t k = strlen(p), m = strlen(surf);
    return !k || !strncmp(p, surf, std::min(k, m));
}

DevEl* DevTree::Surf::emit(const Id& id, Rect r, uint16_t cls, uint8_t flags, Hit h)
{
    if (done() || !place(r, flags))
        return nullptr;
    DevEl* e;
    if (hit_want) {
        if (h.surf == SPan || !(h == *hit_want))
            return nullptr;
        got = true;
        e = found;
    } else if (want) {
        if (strcmp(id.s, want))
            return nullptr;
        got = true;
        e = found;
    } else {
        if (strncmp(id.s, pre, pre_n))
            return nullptr;
        e = &out[n++];
    }
    memcpy(e->id, id.s, id.n + 1);
    e->text[0] = 0;
    e->rect = r;
    e->px = mid(r.x0, r.x1);
    e->py = mid(r.y0, r.y1);
    e->cls = cls;
    e->flags = flags;
    if (check && !(h.surf == SPan ? pan_hit(app, h.a, e->px, e->py) : resolve(app, now, e->px, e->py) == h))
        e->flags |= kElNoHit;
    return e;
}

bool DevTree::Surf::pull_band(App& a, const Event& e)
{
    fx status = tok::statusTop + tok::statusHeight;
    return a.page_settled() && e.y < (np_phase(a.phase_) ? std_u(status) : status) &&
           e.x >= std_u(tok::backRingX + tok::backRing) + tok::statusGap;
}

bool DevTree::Surf::pan_hit(App& a, int kind, fx x, fx y)
{
    Event e = scoped(touch_at(x, y));
    Route r = route(a);
    bool live = r == Route::Home || r == Route::Qp || r == Route::Np || r == Route::Page;
    if (kind == PanScreen || kind == PanStyle)
        return true;
    if (kind == PanBand)
        return live && pull_band(a, e);
    if (kind == PanMenu) {
        if (r != Route::Over || (a.over_ != Over::Sheet && a.over_ != Over::Dialog) || a.over_moving_ || a.row_field())
            return false;
        Scope scope(np_phase(a.phase_) ? Fit::Std : Fit::Page, "devtree.bar");
        return !(a.bar_over() && scoped(e).y >= NavBar::top());
    }
    if (r != Route::Page || !a.page_settled() || pull_band(a, e))
        return false;
    PageId pg = a.top();
    bool scrolls = (pg == PageId::Settings && !a.settings_.editing()) || (!page_blocked(a, pg) && page_list(a, pg));
    if (!scrolls && !(a.pivot_page(pg) && a.swipe_ok()))
        return false;
    Scope scope(Fit::Page, "devtree.swipe");
    return !(a.nav_here() && scoped(e).y >= NavBar::top());
}

DevTree::Surf::Route DevTree::Surf::route(App& a)
{
    if (a.off_ || a.po_ || a.held_at(a.time_now()))
        return Route::Off;
    if (a.lock_shown_ && (a.lock_.dragging() || (!a.lock_keeps() && a.over_ != Over::Volume)))
        return Route::Lock;
    if (a.over_ == Over::Guard)
        return Route::Guard;
    if ((a.saver_.shown() || a.saver_touch_) && a.over_ == Over::None)
        return Route::Saver;
    if (a.over_ != Over::None)
        return Route::Over;
    if (a.storage_)
        return Route::Storage;
    switch (a.phase_) {
    case Phase::Home:
        return a.pan_moving_ ? Route::None : a.qp_front_ ? Route::Qp : Route::Home;
    case Phase::HomeEnter:
        return Route::Home;
    case Phase::Np:
        return Route::Np;
    case Phase::Page:
        return Route::Page;
    default:
        return Route::None;
    }
}

void DevTree::Surf::all()
{
    if (styled(app)) {
        rail();
        screen();
        return;
    }
    Route r = route(app);
    switch (r) {
    case Route::Lock:
        lock();
        break;
    case Route::Saver:
        saver();
        break;
    case Route::Over:
        if (app.bar_over())
            nav();
        overlay();
        break;
    case Route::Storage:
        storage();
        break;
    case Route::Home:
    case Route::Qp:
    case Route::Np:
    case Route::Page:
        band();
        toast();
        nav();
        if (r == Route::Home)
            home();
        else if (r == Route::Qp)
            qp();
        else if (r == Route::Np)
            np();
        else
            page();
        break;
    default:
        break;
    }
    screen();
}

void DevTree::Surf::band()
{
    App& a = app;
    if (!wants("status") || !a.page_settled())
        return;
    fx status = tok::statusTop + tok::statusHeight;
    fx x0 = std_u(tok::backRingX + tok::backRing) + tok::statusGap;
    fx y1 = np_phase(a.phase_) ? std_u(status) : status;
    Id id("status");
    id.part("band");
    emit(id, unit_rect(x0, 0, canvas_w(), y1), 0, kElNoPress, {SPan, PanBand});
}

void DevTree::Surf::screen()
{
    if (!wants("screen"))
        return;
    Id id("screen");
    emit(id, kScreen, 0, kElNoPress, {SPan, PanScreen});
}

void DevTree::Surf::content(const char* sc)
{
    Scope scope(Fit::Page, "devtree.content");
    fx y1 = content_bottom();
    if (app.nav_here())
        y1 = std::min(y1, NavBar::top());
    Id id(sc);
    id.part("content");
    emit(id, unit_rect(0, tok::page_contentTop, canvas_w(), y1), 0, kElNoPress, {SPan, PanContent});
}

DevTree::Surf::Hit DevTree::Surf::resolve(App& a, int64_t now, fx x, fx y)
{
    if (styled(a)) {
        style::DevSpot s = style_at(a, now, x, y);
        if (s.zone == style::DevZone::None)
            return {};
        return s.zone == style::DevZone::Keys ? over_hit(a, now, scoped(touch_at(x, y))) : style_hit(s);
    }
    Event e = scoped(touch_at(x, y));
    Route r = route(a);
    bool took = false;
    switch (r) {
    case Route::Lock:
        return {SLock};
    case Route::Saver:
        return {SSaver};
    case Route::Over: {
        Hit h = a.bar_over() ? nav_hit(a, now, e, took) : Hit{};
        return took ? h : over_hit(a, now, e);
    }
    case Route::Storage: {
        std::pair<fx, fx> row = a.storage_row();
        if (a.storage_form_ == StoreForm::Usb && e.y >= row.first && e.y < row.second)
            return {SStorage};
        return {};
    }
    case Route::Home:
    case Route::Qp:
    case Route::Np:
    case Route::Page:
        break;
    default:
        return {};
    }
    if (a.page_settled() && !a.back_box(e.x, e.y) && a.toast_.hit(now, e.x, e.y))
        return {SToast};
    Hit h = nav_hit(a, now, e, took);
    if (took)
        return h;
    if (r == Route::Home) {
        int i = a.home_hit(e);
        return i >= -3 && i != -1 ? Hit{SHome, i} : Hit{};
    }
    if (r == Route::Qp) {
        if (a.menu_peek_hit(e))
            return {SQpMenu};
        Scope scope(Fit::Kept, "devtree.qp");
        Event q = scoped(e);
        int t = a.qp_.tile_at(q.x, q.y);
        return t >= 0 ? Hit{STile, t} : Hit{};
    }
    if (r == Route::Np)
        return np_hit(a, now, e);
    return page_hit(a, e);
}

DevTree::Surf::Hit DevTree::Surf::nav_hit(App& a, int64_t now, const Event& in, bool& took)
{
    bool np = np_phase(a.phase_);
    Scope scope(np ? Fit::Std : Fit::Page, "devtree.bar");
    Event e = scoped(in);
    took = e.y >= NavBar::top() && (np ? a.strip_hit(e, now) : a.bar_here());
    if (!took || !a.page_settled() || a.overlay_moving())
        return {};
    fx al[NavBar::kSlots];
    a.nav_alpha(now, al);
    a.nav_.set_rings(np && !np_lay().column);
    int s = a.nav_.hit(e.x, e.y, al);
    a.nav_.set_rings(false);
    return s >= 0 ? Hit{SNav, s} : Hit{};
}

DevTree::Surf::Hit DevTree::Surf::over_hit(App& a, int64_t now, const Event& e)
{
    switch (a.over_) {
    case Over::Adjust: {
        if (a.adj_hud_.closing())
            return {};
        int h = a.adj_hud_.hit(e.x, e.y);
        if (h != AdjustHud::None)
            return {SAdjust, h};
        int i = a.adj_hud_.number_at(e.x, e.y);
        return i >= 0 ? Hit{SNum, i} : Hit{};
    }
    case Over::Picker: {
        if (a.over_moving_)
            return {};
        Scope scope(Fit::Kept, "devtree.picker");
        Event k = scoped(e);
        const ClockPicker& p = a.picker_;
        int s = p.slot_at(k.x, k.y), c = s < 0 ? p.col_at(k.x, k.y) : -1;
        if (s >= 0)
            return {SPicker, ClockPicker::kCols + s};
        return c >= 0 ? Hit{SPicker, c, p.item_at(c, k.y, now)} : Hit{};
    }
    case Over::PullDown: {
        if (a.pull_.closing())
            return {};
        int i = a.pull_.hit(e.x, e.y);
        return i >= 0 ? Hit{SPull, i} : Hit{};
    }
    case Over::Volume: {
        if (a.mini_ && a.mini_close_hit(e))
            return {SMini};
        if (a.saver_.shown() || a.lock_shown_)
            return {};
        Scope scope(Fit::Kept, "devtree.vol");
        Event v = scoped(e);
        const VolumeHud& h = a.vol_;
        if (!h.visible(now) || h.closing(now) ||
            (h.bottom_band() && v.y >= canvas_h() - std_u(tok::gesture_bottom)))
            return {};
        fx k, size;
        h.hit_look(now, k, size);
        int p = h.hit(v.x, v.y, k, size);
        return p != VolumeHud::None ? Hit{SVol, p} : Hit{};
    }
    case Over::Keyboard: {
        if (a.over_moving_)
            return {};
        Scope scope(Fit::Kept, "devtree.kbd");
        Event k = scoped(e);
        int c = a.kbd_.hit_at(k.x, k.y);
        return c >= 0 ? Hit{SKbd, c} : Hit{};
    }
    case Over::Jump: {
        if (a.over_moving_)
            return {};
        int h = a.jump_.hit(e.x, e.y);
        return h != -2 ? Hit{SJump, h} : Hit{};
    }
    case Over::Sheet:
    case Over::Dialog: {
        if (a.over_moving_)
            return {};
        const Menu& m = a.menu_;
        int i = m.hit(e.y);
        if (i >= 0)
            return {SRow, i};
        if (a.over_ != Over::Dialog)
            return {};
        if (m.title_hit(e.x, e.y))
            return {STitle};
        if (m.lead_hit(e.y))
            return {SLead, -1};
        return m.notes_hit(e.y) ? Hit{SNotes} : Hit{};
    }
    case Over::Guard:
    case Over::None:
        return {};
    }
    return {};
}

int DevTree::Surf::chrome_part(App& a, const Chrome& c, fx x, fx y)
{
    bool head = c.header_hit(x, y);
    int pv = c.pivot_hit(x, y);
    PageId t = a.top();
    if (head && (t == PageId::Bt || t == PageId::UsbDac || t == PageId::Wifi))
        pv = -1;
    return pv >= 0 ? pv : head ? Chrome::kHeader : Chrome::kNoPress;
}

DevTree::Surf::Hit DevTree::Surf::page_hit(App& a, const Event& in)
{
    PageId pg = a.top();
    if (const Chrome* c = a.chrome_of(pg)) {
        int part = chrome_part(a, *c, in.x, in.y);
        if (part >= 0 && page_blocked(a, pg))
            return {};
        if (part != Chrome::kNoPress)
            return {SChrome, part};
    }
    Scope scope(Fit::Page, "devtree.page");
    Event e = scoped(in);
    if (pg == PageId::Settings) {
        int i = a.settings_.hit_row(e.y);
        return i >= 0 ? Hit{SSet, i} : Hit{};
    }
    if (page_blocked(a, pg))
        return {};
    if (const PairingDraw* d = pair_draw(a, pg))
        return d->ring_hit(e.x, e.y) ? Hit{SPair} : Hit{};
    if (pg == PageId::SvcLogin)
        return e.y >= tok::page_contentTop ? Hit{SAct} : Hit{};
    Hit own = own_hit(a, pg, in);
    if (own.surf != SNone)
        return own;
    ListView* v = page_list(a, pg);
    bool gate = App::hub_page(pg) || pg == PageId::Bt || pg == PageId::UsbDac;
    if (!v || (gate && e.y < tok::page_contentTop))
        return {};
    int col = 0, sp[3];
    bool ring = false;
    int r = v->hit(e.x, e.y, col, ring);
    if (r >= 0 && !ring && v->ring_r == 0 && ring_spot(a, pg, *v, sp))
        ring = v->ring_in(r, e.x, e.y, sp[0], sp[1], sp[2]);
    if (r < 0 && App::album_on(pg)) {
        int i = a.album_body(pg).ring_hit(in.x, in.y);
        return i >= 0 ? Hit{SPart, PRing, i} : Hit{};
    }
    if (r < 0)
        return {};
    return ring ? Hit{SRing, r, 0} : Hit{SList, r, col};
}

DevTree::Surf::Hit DevTree::Surf::own_hit(App& a, PageId pg, const Event& in)
{
    fx x = in.x, y = in.y;
    int i = -1;
    switch (pg) {
    case PageId::Album:
    case PageId::SvcAlbum: {
        const AlbumBody& p = a.album_body(pg);
        if ((pg == PageId::SvcAlbum && !a.svc_album_.shown()) || (pos64)y >= p.rows_top())
            return {};
        if (p.header_hit(x, y))
            return {SPart, PHeader};
        if (!p.head_hit(x, y))
            return {};
        return {SPart, p.art_hit(x, y) ? PArt : PHead};
    }
    case PageId::AlbumCol:
        return a.albcol_.header_at(x, y) ? Hit{SPart, PHeader} : Hit{};
    case PageId::Artist:
        i = a.artist_.ring_at(x, y);
        break;
    case PageId::SvcArtist:
        i = a.svc_artist_.ring_at(x, y);
        break;
    case PageId::Wb: {
        Rect band = a.wb_band(), slide = a.wb_slide();
        int py = px(y);
        if (py >= slide.y0 && py < slide.y1)
            return {SPart, PSlide};
        return py < band.y0 ? Hit{SPart, PField} : Hit{};
    }
    case PageId::Bt: {
        const BtPage& p = a.bt_page_;
        int r = p.pivot() == BtPage::Settings ? p.settings_hit(x, y) : -1;
        return r >= 0 ? Hit{SPart, PRow, r} : Hit{};
    }
    case PageId::UsbDac: {
        const UsbDacPage& p = a.usb_dac_page_;
        int r = p.pivot() == UsbDacPage::Settings ? p.row_hit(x, y) : -1;
        return r >= 0 ? Hit{SPart, PRow, r} : Hit{};
    }
    case PageId::Read: {
        const ReaderPage& p = a.read_;
        if (p.chrome_shown() && p.head().header_hit(x, y))
            return {SPart, PHeader};
        if (x >= p.cut(0) && x < p.cut(1))
            return {SPart, PMiddle};
        return {SPart, (x < p.cut(0)) == p.rtl() ? PNext : PPrev};
    }
    default:
        break;
    }
    return i >= 0 ? Hit{SPart, PRing, i} : Hit{};
}

DevTree::Surf::Hit DevTree::Surf::np_hit(App& a, int64_t now, const Event& in)
{
    const NowPlaying& p = a.np_;
    Scope scope(Fit::Kept, "devtree.np");
    Event e = scoped(in);
    fx x = e.x, y = e.y;
    if (!p.lyrics_shown() && p.seek_band_hit(e))
        return {SNp, NpSeek};
    if (back_ring_hit(x, y, kNpBackRing))
        return {SNp, NowPlaying::kBackPress};
    if (p.lyrics_shown()) {
        int i = p.ring_at(x, y);
        return i >= 0 ? Hit{SNp, i} : Hit{};
    }
    if (p.mark_hit(x, y, now))
        return {SNp, NowPlaying::kMarkPress};
    int i = p.ring_at(x, y);
    if (i >= 0)
        return {SNp, i};
    fx x0, y0, x1, y1;
    p.title_area(x0, y0, x1, y1);
    if (x >= x0 && x < x1 && y >= y0 && y < y1)
        return {SNp, NpTitle};
    Kind k;
    uint32_t idx;
    for (int l : {NowPlaying::kLineArtist, NowPlaying::kLineAlbum})
        if (a.np_line(l, k, idx) && p.line_area(l, x0, y0, x1, y1) && x >= x0 && x < x1 && y >= y0 && y < y1)
            return {SNp, NpLine + l};
    return p.art_hit(x, y) ? Hit{SNp, NpArt} : Hit{};
}

bool DevTree::Surf::list_rect(ListView& v, int r, int c, bool ring, const int* spot, Rect& out)
{
    bool box, line;
    fx h = v.hit_h(r, box, line);
    pos64 y0 = (pos64)v.top() + v.row_top(r) - v.scroll().pos();
    pos64 y1 = std::min<pos64>(y0 + (h ? h : v.row_h(r)), v.bottom());
    y0 = std::max<pos64>(y0, (pos64)v.top() - v.lift());
    fx x0 = 0, x1 = canvas_w();
    if (box) {
        x0 = v.box_l;
        x1 = v.box_r;
    } else if (!line && !v.cell_x.empty()) {
        if (c < 0 || c >= (int)v.cell_x.size())
            return false;
        x0 = v.cell_x[(size_t)c];
        x1 = x0 + kept_u(v.cell_w);
    }
    out = {edge_px(x0), edge64(y0), edge_px(x1), edge64(y1)};
    if (ring) {
        const Row& row = v.slot(r);
        Rect g;
        if (spot) {
            int cx = spot[0], cy = v.row_px(r) + spot[1], rr = spot[2];
            g = {cx - rr, cy - rr, cx + rr + 1, cy + rr + 1};
        } else if (row.collection && row.ring) {
            g = unit_rect(tok::rowPlayRingX - tok::rowPlayRing / 2, 0, tok::rowPlayRingX + tok::rowPlayRing / 2 + 1, 0);
            g.y0 = out.y0;
            g.y1 = out.y1;
        } else {
            return false;
        }
        out = out.intersect(g);
    }
    return !out.empty();
}

bool DevTree::Surf::cell_keyed(PageId pg, const ListView& v)
{
    return pg == PageId::AlbumCol || pg == PageId::Service || pg == PageId::SvcArtist || pg == PageId::SvcAlbum ||
           (App::hub_page(pg) && !v.cell_x.empty());
}

void DevTree::Surf::list_id(const ListView& v, const LEnt& e, bool keyed, Id& id)
{
    id.part(e.ring ? "ring" : v.cell_x.empty() ? "row" : "cell");
    id.hex('k', e.key);
    if (keyed)
        id.num(".c", e.c);
}

uint16_t DevTree::Surf::page_cls(PageId pg)
{
    uint16_t u = 0;
    for (int act = 0; act < kMaxActs; act++) {
        uint16_t c = cls_page((int)pg, act);
        if (c != kClsUnclassed)
            u |= c;
    }
    return u;
}

uint16_t DevTree::Surf::row_cls(App& a, PageId pg)
{
    if (pg == PageId::Bt && a.bt_page_.pivot() == BtPage::Eq)
        return (uint16_t)(kClsBt | page_cls(PageId::Eq));
    if (pg == PageId::UsbDac && a.usb_dac_page_.pivot() == UsbDacPage::Eq)
        return page_cls(PageId::Eq);
    return pg == PageId::Bt ? cls_page((int)pg, (int)BtPage::Act::None) : page_cls(pg);
}

uint16_t DevTree::Surf::svc_row_cls(App& a, const std::string& id)
{
    const SvcView* v = a.svc_view(id);
    if (!v || a.svc_gone(id))
        return 0;
    if (v->stopped)
        return kClsSys;
    return v->signed_in == 0 && v->can_login ? kClsNet : 0;
}

uint16_t DevTree::Surf::list_cls(App& a, PageId pg, int r, uint16_t base)
{
    if (pg == PageId::Apps) {
        const std::vector<AppsRow>& rows = a.apps_page_.rows();
        if (r < 0 || r >= (int)rows.size())
            return base;
        const AppsRow& x = rows[(size_t)r];
        if (x.installing || !x.fits)
            return 0;
        if (!x.installed || x.word == "stopped")
            return kClsSys;
        if (x.prefs_bad)
            return kClsData;
        return x.pages && a.prefs().streaming ? svc_row_cls(a, x.id) : 0;
    }
    if (pg == PageId::Stream) {
        const std::vector<StreamRow>& rows = a.stream_page_.rows();
        return r >= 0 && r < (int)rows.size() ? svc_row_cls(a, rows[(size_t)r].id) : base;
    }
    if (pg == PageId::History) {
        uint64_t id = 0;
        if (!a.history_.remote_row(r, id))
            return base;
        const TrackView* v = a.svc_hist_ ? a.svc_hist_->view(id) : nullptr;
        return v && a.svc_recent(v->service) ? kClsNet : kClsBt;
    }
    if (pg == PageId::Radio)
        return a.air_page_.add_at(r) ? cls_sheet("add station") : (uint16_t)(base | kClsNet);
    if (pg == PageId::Playlists ? a.playlists_.new_list_row(r) : pg == PageId::Hub && a.hub_at(pg).new_list_row(r))
        return cls_sheet("new playlist");
    return base;
}

uint16_t DevTree::Surf::chrome_cls(PageId pg, int part)
{
    if (pg == PageId::Bt)
        return cls_page((int)pg, (int)(part == Chrome::kHeader ? BtPage::Act::Back : BtPage::Act::None));
    if (pg == PageId::CompanionPair)
        return cls_page((int)pg, (int)PairPage::Act::Back);
    return 0;
}

ListView* DevTree::Surf::page_list(App& a, PageId pg)
{
    if (pg == PageId::Bt)
        return a.bt_page_.pivot() == BtPage::Eq ? &a.bt_page_.eq_pane().list() : a.bt_page_.press_list();
    if (pg == PageId::UsbDac)
        return a.usb_dac_page_.pivot() == UsbDacPage::Eq ? &a.usb_dac_page_.eq_pane().list() : nullptr;
    return a.list_view(pg);
}

bool DevTree::Surf::ring_spot(App& a, PageId pg, const ListView& v, int* spot)
{
    if (v.ring_r > 0) {
        spot[0] = v.ring_x;
        spot[1] = v.ring_y;
        spot[2] = v.ring_r;
    } else if (pg == PageId::Artist && a.artist_.ring_pane(v)) {
        a.artist_.ring_spot(spot[0], spot[1], spot[2]);
    } else if (pg == PageId::AlbumCol) {
        a.albcol_.ring_spot(spot[0], spot[1], spot[2]);
    } else {
        return false;
    }
    return true;
}

bool DevTree::Surf::page_blocked(App& a, PageId pg)
{
    if (pg == PageId::Bt)
        return a.bt_page_.switching() || a.bt_page_.starting();
    return pg == PageId::CompanionPair && a.pair_page_.blocked();
}

const PairingDraw* DevTree::Surf::pair_draw(App& a, PageId pg)
{
    if (pg == PageId::CompanionPair)
        return &a.pair_page_.pairing();
    return nullptr;
}

#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
const char* DevTree::Surf::dialog_scope(App::DialogKind k)
{
    using K = App::DialogKind;
    switch (k) {
    case K::Power:
        return "dialog.power";
    case K::Usb:
        return "dialog.usb";
    case K::Leave:
        return "dialog.leave";
    case K::Update:
        return "dialog.update";
    case K::Delete:
        return "dialog.delete";
    case K::Format:
        return "dialog.format";
    case K::PairCode:
        return "dialog.paircode";
    case K::Discard:
        return "dialog.discard";
    case K::TagLeave:
        return "dialog.tagleave";
    case K::EqDelete:
        return "dialog.eqdelete";
    case K::DeleteSong:
        return "dialog.deletesong";
    case K::Check:
        return "dialog.check";
    case K::ImportSettings:
        return "dialog.importsettings";
    case K::BootLogo:
        return "dialog.bootlogo";
    case K::SvcClear:
        return "dialog.svcclear";
    case K::SvcReset:
        return "dialog.svcreset";
    case K::SvcKeys:
        return "dialog.svckeys";
    case K::Rebuild:
        return "dialog.rebuild";
    case K::SvcRemove:
        return "dialog.svcremove";
    case K::AppInstall:
        return "dialog.appinstall";
    case K::AppError:
        return "dialog.apperror";
    case K::AppRemove:
        return "dialog.appremove";
    case K::AppStopped:
        return "dialog.appstopped";
    case K::AppAsk:
        return "dialog.appask";
    case K::AppClear:
        return "dialog.appclear";
    case K::AppReset:
        return "dialog.appreset";
    case K::Keep:
        return "dialog.keep";
    case K::DeleteAlbum:
        return "dialog.deletealbum";
    case K::EqUpdate:
        return "dialog.equpdate";
    case K::EqReset:
        return "dialog.eqreset";
    case K::FwPick:
        return "dialog.fwpick";
    case K::FwKeep:
        return "dialog.fwkeep";
    case K::FwWait:
        return "dialog.fwwait";
    case K::WebPair:
        return "dialog.webpair";
    case K::WebForgetAll:
        return "dialog.webforgetall";
    case K::WebDrop:
        return "dialog.webdrop";
    case K::WebEmpty:
        return "dialog.webempty";
    case K::WebLeave:
        return "dialog.webleave";
    case K::SyncAsk:
        return "dialog.syncask";
    case K::SvcSignOut:
        return "dialog.svcsignout";
    case K::ScrobSignOut:
        return "dialog.scrobsignout";
    case K::WifiForget:
        return "dialog.wififorget";
    case K::Recovery:
        return "dialog.recovery";
    case K::BuiltIn:
        return "dialog.builtin";
    case K::GoBack:
        return "dialog.goback";
    case K::AutoNotice:
        return "dialog.autonotice";
#ifdef FD_IMAGE_NOTICE
    case K::ImageNotice:
        return "dialog.imagenotice";
    case K::ImageGet:
        return "dialog.imageget";
#endif
    case K::LyricsNone:
        return "dialog.lyricsnone";
    case K::LineOut:
        return "dialog.lineout";
    case K::ClearHistory:
        return "dialog.clearhistory";
    case K::ClearStats:
        return "dialog.clearstats";
    case K::ClearQueue:
        return "dialog.clearqueue";
    case K::ClearFavs:
        return "dialog.clearfavs";
    case K::BtLeave:
        return "dialog.btleave";
    case K::BtPlay:
        return "dialog.btplay";
    case K::DacLeave:
        return "dialog.dacleave";
#ifdef FD_BOARD_A105
    case K::Restore:
        return "dialog.restore";
#endif
    }
    return "dialog";
}
#pragma GCC diagnostic pop

const char* DevTree::Surf::over_scope(App& a)
{
    switch (a.over_) {
    case Over::Sheet:
        return "sheet";
    case Over::Dialog:
        return dialog_scope(a.dialog_);
    case Over::Jump:
        return "jump";
    case Over::Volume:
        return "vol";
    case Over::Keyboard:
        return "kbd";
    case Over::PullDown:
        return "pull";
    case Over::Adjust:
        return "adjust";
    case Over::Picker:
        return "picker";
    case Over::Guard:
        return "guard";
    case Over::None:
        return "";
    }
    return "";
}

void DevTree::Surf::lock()
{
    if (!wants("lock"))
        return;
    Id id("lock");
    id.part("screen");
    if (DevEl* e = emit(id, kScreen, 0, 0, {SLock}))
        set_text(*e, app.lock_.title());
}

void DevTree::Surf::saver()
{
    if (!wants("saver"))
        return;
    Id id("saver");
    id.part("screen");
    emit(id, kScreen, 0, 0, {SSaver});
}

void DevTree::Surf::storage()
{
    App& a = app;
    if (!wants("storage") || a.storage_form_ != StoreForm::Usb)
        return;
    std::pair<fx, fx> row = a.storage_row();
    Id id("storage");
    id.part("leave");
    if (DevEl* e = emit(id, unit_rect(0, row.first, canvas_w(), row.second), kClsUsb, 0, {SStorage}))
        set_text(*e, "leave usb storage");
}

void DevTree::Surf::nav()
{
    App& a = app;
    bool np = np_phase(a.phase_);
    if (!wants("nav") || !(np ? a.nav_on() && a.phase_ == Phase::Np && a.strip_.visible(now) : a.bar_here()))
        return;
    Scope scope(np ? Fit::Std : Fit::Page, "devtree.bar");
    fx al[NavBar::kSlots];
    a.nav_alpha(now, al);
    Rect r[NavBar::kSlots];
    bool on[NavBar::kSlots];
    a.nav_.set_rings(np && !np_lay().column);
    for (int i = 0; i < NavBar::kSlots; i++) {
        fx x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        on[i] = a.nav_.rect_of(i, al, x0, y0, x1, y1);
        r[i] = unit_rect(x0, y0, x1, y1);
    }
    a.nav_.set_rings(false);
    for (int i = 0; i < NavBar::kSlots; i++) {
        if (!on[i])
            continue;
        Id id("nav");
        id.part(kNavNames[i]);
        if (DevEl* e = emit(id, r[i], 0, 0, {SNav, i}))
            set_text(*e, i == NavBar::Custom ? kButtonNames[(int)a.prefs().nav_button] : kNavNames[i]);
    }
}

void DevTree::Surf::overlay()
{
    switch (app.over_) {
    case Over::Sheet:
    case Over::Dialog:
        menu();
        return;
    case Over::Jump:
        jump();
        return;
    case Over::Keyboard:
        kbd();
        return;
    case Over::Volume:
        vol();
        return;
    case Over::PullDown:
        pull();
        return;
    case Over::Adjust:
        adjust();
        return;
    case Over::Picker:
        picker();
        return;
    case Over::Guard:
    case Over::None:
        return;
    }
}

std::string_view DevTree::Surf::menu_word(App& a, int i)
{
    const std::string& s = a.menu_.items()[(size_t)i];
    if (a.over_ == Over::Dialog && a.dialog_ == App::DialogKind::Power &&
        style::power_row(s) == (int)style::PowerRow::Suspend)
        return "suspend";
    if (a.over_ != Over::Sheet || !a.sheet_rows() || i >= (int)a.row_items_.size())
        return s;
    switch (a.row_items_[(size_t)i].key) {
    case SettingsPage::Key::GoBack:
        return "go back";
    case SettingsPage::Key::Zone:
        return "zone";
    default:
        return s;
    }
}

void DevTree::Surf::menu_id(App& a, const char* sc, int i, Id& id)
{
    const Menu& m = a.menu_;
    const std::vector<std::string>& items = m.items();
    auto base = [&a, &m](int j, Id& o) {
        o.part(j < m.lead() ? "lead" : "row");
        if (j >= m.lead() || !secret(a))
            o.key(menu_word(a, j));
    };
    base(i, id);
    ordinal(id, i, (int)items.size(), sc, base);
}

SettingsPage::Key DevTree::Surf::row_opener(App& a)
{
    using K = SettingsPage::Key;
#ifdef FD_BOARD_A105
    if (a.reboot_sheet_)
        return K::PowerReboot;
#endif
    if (a.sheet_.row)
        return a.sheet_.row_key;
    if (a.sheet_.sync != SyncSheet::None)
        return a.sheet_.row_key;
    if (a.sheet_.format)
        return K::Format;
    if (a.sheet_.firmware)
        return K::Firmware;
    if (a.sheet_.pictures)
        return K::BootLogo;
    if (a.sheet_.backups)
        return K::ImportSettings;
    if (a.sheet_.playlists)
        return K::PlayThrough;
    if (a.sheet_.band || a.sheet_.import)
        return K::Eq;
    return K::None;
}

uint16_t DevTree::Surf::sheet_cls(App& a, int i)
{
    using K = SettingsPage::Key;
    const std::vector<std::string>& items = a.menu_.items();
    if (i < 0 || i >= (int)items.size())
        return kClsUnclassed;
    const App::SheetTarget& t = a.sheet_;
    if (t.value || t.led)
        return cls_setting((int)a.settings_.edit_key());
    if (t.zone)
        return cls_setting((int)K::Zone);
    if (t.type || t.choice)
        return cls_setting((int)K::Eq);
    if (t.lyrics)
        return cls_sheet("lyrics offset");
    if (t.find)
        return t.results ? kClsData | kClsNet : items[(size_t)i] == "search" ? kClsNet : 0;
    if (t.tags)
        return items[(size_t)i] == "save" ? kClsData : items[(size_t)i] == "look up" || items[(size_t)i] == "no network" ? kClsNet : 0;
    if (t.speed)
        return 0;
    if (t.go_artist)
        return cls_sheet("go to artist");
    if (t.artists)
        return cls_sheet("pick photo");
    if (t.pick) {
        bool fav = a.favs_ && i < (int)a.pick_sources_.size() && a.pick_sources_[(size_t)i] == a.favs_->list().source;
        return cls_sheet(fav ? "add to favorites" : "new playlist");
    }
    if (t.svc_value || (t.svc && i < (int)a.svc_keys_.size() && !a.svc_keys_[(size_t)i].empty()))
        return cls_setting((int)K::Service);
    if (t.web && t.row_key == K::WebBrowsers && i < (int)a.web_forget_.size())
        return cls_setting((int)K::WebBrowsers);
    if (a.rows_open()) {
        K k = i < (int)a.row_items_.size() ? a.row_items_[(size_t)i].key : K::None;
        if (k == K::None)
            k = row_opener(a);
        if (k != K::None)
            return cls_setting((int)k);
    }
    return cls_sheet(items[(size_t)i].c_str());
}

void DevTree::Surf::menu()
{
    App& a = app;
    bool dialog = a.over_ == Over::Dialog;
    const char* sc = dialog ? dialog_scope(a.dialog_) : "sheet";
    if (!wants(sc))
        return;
    const Menu& m = a.menu_;
    const std::vector<std::string>& items = m.items();
    bool hide = dialog && secret(a);
    if (dialog && m.title_shown()) {
        Id id(sc);
        id.part("title");
        DevEl* e = emit(id, m.title_rect(), 0, kElNoPress, {STitle});
        if (e && !hide)
            set_text(*e, m.title());
    }
    if (dialog && !m.notes_rect().empty()) {
        Id id(sc);
        id.part("notes");
        emit(id, m.notes_rect(), 0, kElNoPress, {SNotes});
    }
    for (int i = 0; i < (int)items.size(); i++) {
        bool lead = i < m.lead();
        if (lead ? !dialog : m.read_only() || i >= m.tail())
            continue;
        Rect r = m.row_rect(i);
        if (r.empty() || m.sliver(i))
            continue;
        Id id(sc);
        menu_id(a, sc, i, id);
        uint16_t cls = lead ? 0 : dialog ? cls_dialog((int)a.dialog_, items[(size_t)i].c_str()) : sheet_cls(a, i);
        uint8_t fl = (i == m.focus() ? kElFocus : 0) | (lead ? kElNoPress : 0);
        DevEl* e = emit(id, r, cls, fl, lead ? Hit{SLead, -1} : Hit{SRow, i});
        if (e && !hide)
            set_text(*e, items[(size_t)i]);
    }
    Rect area{};
    int shown = 0;
    for (int i = 0; i < (int)items.size(); i++) {
        Rect r = m.row_rect(i);
        if (!r.empty())
            area = shown++ ? area.unite(r) : r;
    }
    bool notes = dialog && !m.notes_rect().empty();
    if (notes)
        area = area.empty() ? m.notes_rect() : area.unite(m.notes_rect());
    if (area.empty() || (shown == (int)items.size() && !notes && !m.scrolls()))
        return;
    Id id(sc);
    id.part("content");
    emit(id, area, 0, kElNoPress, {SPan, PanMenu});
}

void DevTree::Surf::jump_id(int i, Id& id)
{
    if (i == JumpGrid::kExit) {
        id.part("exit");
        return;
    }
    if (i == JumpGrid::kSearch) {
        id.part("search");
        return;
    }
    auto base = [](int k, Id& o) {
        o.part("letter");
        o.key(section_letter(k));
    };
    base(i, id);
    ordinal(id, i, kSectionCount, "jump", base);
}

void DevTree::Surf::jump()
{
    const JumpGrid& j = app.jump_;
    if (!wants("jump"))
        return;
    Scope scope(Fit::Kept, "devtree.jump");
    for (int i = JumpGrid::kExit; i <= JumpGrid::kSearch; i++) {
        if (i == JumpGrid::kSearch ? !j.search() : i != JumpGrid::kExit && !j.has(i))
            continue;
        fx x0, y0, x1, y1;
        j.rect_of(i, x0, y0, x1, y1);
        Id id("jump");
        jump_id(i, id);
        uint8_t fl = (j.focus() == i ? kElFocus : 0) | (i == JumpGrid::kExit ? kElNoPress : 0);
        DevEl* e = emit(id, unit_rect(x0, y0, x1, y1), 0, fl, {SJump, i});
        if (e && i >= 0)
            set_text(*e, i == JumpGrid::kSearch ? "search" : section_letter(i));
    }
}

void DevTree::Surf::kbd()
{
    const Keyboard& k = app.kbd_;
    if (!wants("kbd") || !k.active() || k.hidden())
        return;
    bool hide = secret(app);
    Scope scope(Fit::Kept, "devtree.kbd");
    fx m = k.hit_margin();
    Keyboard::Key keys[Keyboard::kKeysMax + 1];
    int nk = k.keys_into(keys, Keyboard::kKeysMax), nall = nk + (k.toggle_of(keys[nk]) ? 1 : 0);
    uint16_t submit = cls_kbd((int)k.request().target);
    for (int i = 0; i < nall; i++) {
        const Keyboard::Key& key = keys[i];
        fx g = i < nk ? m : 0;
        Id id("kbd");
        id.part("key");
        id.hex('k', (uint64_t)key.code);
        Rect r = unit_rect(key.x - g, key.y - g, key.x + key.w + g, key.y + key.h + g);
        uint16_t cls = key.code == Keyboard::Done ? submit : 0;
        DevEl* e = emit(id, r, cls, k.focus_code() == key.code ? kElFocus : 0, {SKbd, key.code});
        if (e && !hide) {
            char b[Keyboard::kLabelMax];
            set_text(*e, std::string_view(b, k.label_into(key.code, b, sizeof b)));
        }
    }
}

void DevTree::Surf::vol()
{
    App& a = app;
    if (!wants("vol"))
        return;
    Scope scope(Fit::Kept, "devtree.vol");
    if (a.mini_) {
        fx cx = canvas_w() - tok::vol_exitX, h = tok::adjustExit / 2;
        Id id("vol");
        id.part("close");
        emit(id, unit_rect(cx - h, tok::vol_exitY - h, cx + h + 1, tok::vol_exitY + h + 1), 0, 0, {SMini});
    }
    const VolumeHud& v = a.vol_;
    if (!v.visible(now) || v.closing(now))
        return;
    fx k, size, band = v.bottom_band() ? canvas_h() - std_u(tok::gesture_bottom) : canvas_h();
    v.hit_look(now, k, size);
    for (int p = VolumeHud::Exit; p <= (v.find() ? VolumeHud::Find : VolumeHud::Next); p++) {
        fx x0, y0, x1, y1;
        v.rect_of(p, k, size, x0, y0, x1, y1);
        Id id("vol");
        id.part(kVolNames[p]);
        if (DevEl* e = emit(id, unit_rect(x0, y0, x1, std::min(y1, band)), cls_vol(p), 0, {SVol, p}))
            set_text(*e, kVolNames[p]);
    }
}

void DevTree::Surf::pull()
{
    const PullDown& p = app.pull_;
    if (!wants("pull") || !p.visible(now) || p.closing())
        return;
    Scope scope(Fit::Kept, "devtree.pull");
    for (int i = 0; i < PullDown::kItems; i++) {
        if (!p.lists(i))
            continue;
        const std::string name = pull_name(p, i);
        Id id("pull");
        id.part(name.c_str());
        uint16_t c = cls_pull(i);
        if (i == PullDown::Prev || i == PullDown::Play || i == PullDown::Next)
            c |= transport_cls(app);
        DevEl* e = emit(id, p.rect_of(i), c, 0, {SPull, i});
        if (!e)
            continue;
        const PullDown::Info& f = p.info();
        set_text(*e, i == PullDown::Gain    ? std::string_view(f.gain)
                     : i == PullDown::Sleep ? std::string_view(f.sleep)
                     : i == PullDown::Track ? std::string_view(f.title)
                                            : std::string_view(name));
    }
}

void DevTree::Surf::adjust()
{
    const AdjustHud& h = app.adj_hud_;
    if (!wants("adjust") || !h.visible(now) || h.closing())
        return;
    Scope scope(Fit::Kept, "devtree.adjust");
    uint16_t cls = adj_cls(app);
    const std::vector<AdjustHud::Col>& cols = h.cols();
    for (int p = AdjustHud::Exit; p <= AdjustHud::Down1; p++) {
        Id id("adjust");
        id.part(kAdjNames[p]);
        DevEl* e = emit(id, h.rect_of(p), cls, 0, {SAdjust, p});
        size_t c = (size_t)(p - AdjustHud::Up0) / 2;
        if (e && p != AdjustHud::Exit && c < cols.size())
            set_text(*e, cols[c].label);
    }
    for (int i = 0; i < 2 && i < (int)cols.size(); i++) {
        Id id("adjust");
        id.num(".num", i);
        if (DevEl* e = emit(id, h.number_rect(i), cls, 0, {SNum, i}))
            set_text(*e, cols[(size_t)i].num);
    }
}

void DevTree::Surf::picker()
{
    const ClockPicker& p = app.picker_;
    if (!wants("picker") || app.over_moving_ || !p.shown())
        return;
    Scope scope(Fit::Kept, "devtree.picker");
    uint16_t cls = cls_setting((int)SettingsPage::Key::DateTime);
    for (int s = 0; s < ClockPicker::kSlots; s++) {
        Id id("picker");
        id.part(kPickerSlots[s]);
        emit(id, p.slot_rect(s), cls, 0, {SPicker, ClockPicker::kCols + s});
    }
    for (int c = 0; c < p.cols(); c++)
        for (int k = -ClockPicker::kReach; k <= ClockPicker::kReach; k++) {
            Id id("picker");
            id.num(".col", c);
            id.num(".item", k);
            if (DevEl* e = emit(id, p.item_rect(c, k, now), cls, 0, {SPicker, c, k}))
                set_text(*e, p.number(c, k));
        }
}

void DevTree::Surf::toast()
{
    App& a = app;
    if (!wants("toast") || !a.page_settled())
        return;
    Scope scope(Fit::Page, "devtree.toast");
    const Toast& t = a.toast_;
    fx at = t.shown_pos(now), y0, y1;
    if (at <= 0)
        return;
    if (t.bottom()) {
        y1 = t.surface_y();
        y0 = y1 - t.strip_h() + fx_mul(sz().toastTravel, kOne - at);
    } else {
        y0 = fx_mul(-sz().toastTravel, kOne - at);
        y1 = y0 + t.strip_h();
    }
    Id id("toast");
    bool track = t.track();
    id.part(track ? "track" : "note");
    if (DevEl* e = emit(id, unit_rect(0, y0, canvas_w(), y1), 0, track ? 0 : kElNoPress,
                        track ? Hit{SToast} : Hit{SPan, PanScreen}))
        set_text(*e, track ? t.title() : t.artist() + " " + t.title());
}

void DevTree::Surf::page()
{
    Id sc("page.");
    sc.add(app.page_name());
    if (!wants(sc.s))
        return;
    chrome(sc.s);
    own(sc.s);
    PageId pg = app.top();
    bool blocked = page_blocked(app, pg);
    if (pg == PageId::Settings)
        settings(sc.s);
    else if (pg == PageId::SvcLogin)
        login(sc.s);
    else if (!blocked && pair_draw(app, pg))
        ring(sc.s);
    else if (!blocked)
        list(sc.s);
    content(sc.s);
}

void DevTree::Surf::ring(const char* sc)
{
    PageId pg = app.top();
    const PairingDraw* d = pair_draw(app, pg);
    if (!d)
        return;
    Scope scope(Fit::Page, "devtree.ring");
    fx half = tok::backRing / 2, cx = canvas_w() / 2, cy = kPairRingY + fx_div(fx_int(d->ring_dy()), ppu());
    Id id(sc);
    id.part("ring");
    uint16_t cls = cls_page((int)pg, (int)PairPage::Act::Open);
    emit(id, unit_rect(cx - half, cy - half, cx + half, cy + half), cls, 0, {SPair});
}

void DevTree::Surf::login(const char* sc)
{
    Scope scope(Fit::Page, "devtree.login");
    fx y1 = app.nav_here() ? NavBar::top() : canvas_h();
    Id id(sc);
    id.part("login");
    emit(id, unit_rect(0, tok::page_contentTop, canvas_w(), y1), kClsNet, 0, {SAct});
}

void DevTree::Surf::own(const char* sc)
{
    App& a = app;
    PageId pg = a.top();
    uint16_t cls = page_cls(pg);
    Scope scope(Fit::Page, "devtree.own");
    bool body = pg == PageId::Album || (pg == PageId::SvcAlbum && a.svc_album_.shown());
    if (body || pg == PageId::AlbumCol) {
        HeaderBox b = body ? a.album_body(pg).header_box() : a.albcol_.header_box();
        Id id(sc);
        id.part("header");
        if (DevEl* e = emit(id, b.rect(), cls, 0, {SPart, PHeader}))
            set_text(*e, a.album_word(pg));
    }
    if (body) {
        const AlbumBody& p = a.album_body(pg);
        Id art(sc);
        art.part("art");
        emit(art, p.art_rect(), cls, 0, {SPart, PArt});
        Id head(sc);
        head.part("head");
        emit(head, p.lines_rect(), cls, 0, {SPart, PHead});
        pos64 y0, y1;
        if (p.ring_box_y(y0, y1))
            rings(sc, p.ring_row(), edge64(y0), edge64(y1), cls);
    } else if (pg == PageId::Artist || (pg == PageId::SvcArtist && a.svc_artist_.shown())) {
        const RingRow& r = pg == PageId::Artist ? a.artist_.ring_row() : a.svc_artist_.ring_row();
        fx y0, y1;
        r.box_y(y0, y1);
        Scope std_scope(Fit::Std, "devtree.rings");
        rings(sc, r, edge_px(y0), edge_px(y1), cls);
    } else if (pg == PageId::Wb) {
        Rect band = a.wb_band();
        Id slide(sc);
        slide.part("slider");
        if (DevEl* e = emit(slide, a.wb_slide(), cls, 0, {SPart, PSlide}))
            set_text(*e, wb_word(a.prefs().wb));
        Id field(sc);
        field.part("field");
        emit(field, {0, 0, kPortraitW, band.y0}, cls, 0, {SPart, PField});
    } else if (pg == PageId::Bt && !page_blocked(a, pg)) {
        const BtPage& p = a.bt_page_;
        uint16_t bt = cls_page((int)pg, (int)BtPage::Act::None);
        fx x1, y0, y1;
        if (p.pivot() == BtPage::Settings) {
            for (int i = 0; i < p.settings_count() && !done() && p.settings_box(i, x1, y0, y1); i++) {
                Id id(sc);
                id.part("row");
                id.key(p.settings_name(i));
                uint8_t fl = p.focus_row() == i ? kElFocus : 0;
                if (DevEl* e = emit(id, unit_rect(0, y0, x1, y1), bt, fl, {SPart, PRow, i}))
                    set_text(*e, p.settings_name(i));
            }
        }
    } else if (pg == PageId::UsbDac && a.usb_dac_page_.pivot() == UsbDacPage::Settings) {
        const UsbDacPage& p = a.usb_dac_page_;
        fx x1, y0, y1;
        for (int i = 0; i < (int)p.rows().size() && !done() && p.row_box(i, x1, y0, y1); i++) {
            const UsbDacPage::SRow& row = p.rows()[(size_t)i];
            Id id(sc);
            id.part("row");
            id.key(row.title);
            uint8_t fl = p.focus_row() == i ? kElFocus : 0;
            if (DevEl* e = emit(id, unit_rect(0, y0, x1, y1), cls_page((int)pg, (int)row.act), fl, {SPart, PRow, i}))
                set_text(*e, row.title);
        }
    } else if (pg == PageId::Read) {
        const ReaderPage& p = a.read_;
        fx c0 = p.cut(0), c1 = p.cut(1), h = canvas_h();
        if (p.chrome_shown() && p.head().header_w64() > 0) {
            Id id(sc);
            id.part("header");
            if (DevEl* e = emit(id, p.head().rect_of(Chrome::kHeader), cls, 0, {SPart, PHeader}))
                set_text(*e, p.head().word());
        }
        Id mid(sc);
        mid.part("middle");
        emit(mid, unit_rect(c0, 0, c1, h), cls, 0, {SPart, PMiddle});
        Id lo(sc);
        lo.part(p.rtl() ? "next" : "prev");
        emit(lo, unit_rect(0, 0, c0, h), cls, 0, {SPart, p.rtl() ? PNext : PPrev});
        Id hi(sc);
        hi.part(p.rtl() ? "prev" : "next");
        emit(hi, unit_rect(c1, 0, canvas_w(), h), cls, 0, {SPart, p.rtl() ? PPrev : PNext});
    }
}

void DevTree::Surf::rings(const char* sc, const RingRow& r, int y0, int y1, uint16_t cls)
{
    Scope scope(Fit::Std, "devtree.rings");
    for (int i = 0; i < r.count && i < 3 && !done(); i++) {
        fx x0, x1;
        r.box_x(i, x0, x1);
        Id id(sc);
        id.part("ring");
        id.part(kDetailRings[i]);
        uint8_t fl = r.on && r.ring == i ? kElFocus : 0;
        if (DevEl* e = emit(id, {edge_px(x0), y0, edge_px(x1), y1}, cls, fl, {SPart, PRing, i}))
            set_text(*e, kDetailRings[i]);
    }
}

void DevTree::Surf::chrome(const char* sc)
{
    PageId pg = app.top();
    const Chrome* c = app.chrome_of(pg);
    if (!c)
        return;
    Scope scope(Fit::Page, "devtree.chrome");
    if (c->header_w64() > 0) {
        Id id(sc);
        id.part("header");
        uint16_t cls = chrome_cls(pg, Chrome::kHeader);
        if (DevEl* e = emit(id, c->rect_of(Chrome::kHeader), cls, 0, {SChrome, Chrome::kHeader}))
            set_text(*e, c->word());
    }
    for (int i = 0; i < c->pivots(); i++) {
        Id id(sc);
        id.part("pivot");
        id.key(c->name(i));
        if (DevEl* e = emit(id, c->rect_of(i), chrome_cls(pg, i), i == c->active() ? kElFocus : 0, {SChrome, i}))
            set_text(*e, c->name(i));
    }
}

void DevTree::Surf::settings_id(App& a, const char* sc, int i, Id& id)
{
    const SettingsPage& s = a.settings_;
    auto base = [&s](int j, Id& o) {
        SettingsPage::Key k = s.key_at(j);
        bool svc = k == SettingsPage::Key::Service;
        o.part(svc ? "svc" : "row");
        o.key(svc ? s.row_svc(j) : k == SettingsPage::Key::PowerSuspend ? "suspend" : s.row_title(j));
    };
    base(i, id);
    ordinal(id, i, s.row_count(), sc, base);
}

void DevTree::Surf::settings(const char* sc)
{
    const SettingsPage& s = app.settings_;
    Scope scope(Fit::Page, "devtree.settings");
    int top = edge_px(tok::page_contentTop), bottom = edge_px(content_bottom());
    for (int i = 0; i < s.row_count() && !done(); i++) {
        pos64 y0, y1;
        if (!s.rect_of(i, y0, y1))
            continue;
        Rect r{0, edge64(y0), kPortraitW, edge64(y1)};
        uint8_t fl = i == s.focus_row() ? kElFocus : 0;
        if (r.y0 < top || r.y1 > bottom) {
            fl |= kElClip;
            r.y0 = std::max(r.y0, top);
            r.y1 = std::min(r.y1, bottom);
        }
        if (r.empty())
            continue;
        Id id(sc);
        settings_id(app, sc, i, id);
        if (DevEl* e = emit(id, r, cls_setting((int)s.key_at(i)), fl, {SSet, i}))
            set_text(*e, s.row_title(i));
    }
}

void DevTree::Surf::list(const char* sc)
{
    PageId pg = app.top();
    ListView* v = page_list(app, pg);
    const ListModel* m = v ? v->model() : nullptr;
    if (!m || !m->count())
        return;
    Scope scope(Fit::Page, "devtree.list");
    bool keyed = cell_keyed(pg, *v);
    uint16_t cls = row_cls(app, pg);
    int sp[3];
    const int* spot = ring_spot(app, pg, *v, sp) ? sp : nullptr;
    LEnt ents[kDevEls];
    int ne = 0, last = std::min(v->last_visible(), m->count() - 1);
    for (int r = std::max(0, v->first_visible()); r <= last && ne < (int)kDevEls; r++) {
        int nc = m->cells(r);
        const Row& row = v->slot(r);
        bool ring = row.kind == Row::Item && ((spot != nullptr && (row.ring || !v->ring_rows)) ||
                                              (row.collection && row.ring));
        for (int c = 0; c <= nc && ne < (int)kDevEls; c++) {
            bool rg = c == nc;
            if (rg && !ring)
                break;
            LEnt& e = ents[ne];
            e = LEnt{};
            e.r = r;
            e.c = rg ? 0 : c;
            e.ring = rg;
            e.key = m->key(r, e.c);
            if (list_rect(*v, r, e.c, rg, spot, e.rect))
                ne++;
        }
    }
    for (int i = 0; i < ne && !done(); i++) {
        const LEnt& t = ents[i];
        Id id(sc);
        list_id(*v, t, keyed, id);
        uint8_t fl = t.r == v->focus_row() && t.c == v->focus_col() && !t.ring ? kElFocus : 0;
        const Row& cur = v->slot(t.r);
        if (cur.ring_toggle && !t.ring)
            fl |= cur.ring_on ? kElOn : kElOff;
        Hit h = t.ring ? Hit{SRing, t.r, 0} : Hit{SList, t.r, t.c};
        DevEl* e = emit(id, t.rect, list_cls(app, pg, t.r, cls), fl, h);
        if (!e)
            continue;
        const Row& row = v->slot(t.r);
        if (!v->cell_x.empty() && row.kind == Row::Grid && t.c < row.ncells)
            set_text(*e, row.cells[t.c].title);
        else
            set_text(*e, row.primary.empty() ? row.secondary : row.primary);
    }
}

void DevTree::Surf::home()
{
    App& a = app;
    if (!wants("home"))
        return;
    Scope scope(Fit::Std, "devtree.home");
    fx off = a.home_off();
    fx right = kHome.peek_x + fx_mul(kHome.qp_w, kHome.peek_scale);
    Id peek("home");
    peek.part("peek");
    Rect pr = unit_rect(0, kHome.peek_y, right, kHome.peek_y + fx_mul(tok::canvasH, kHome.peek_scale));
    if (DevEl* e = emit(peek, pr, 0, 0, {SHome, -2}))
        set_text(*e, "quickplay");
    Id ring("home");
    ring.part("shuffle");
    if (DevEl* e = emit(ring, unit_rect(0, 0, kHome.bar_x, kHome.ring_hit_bottom - off), 0, 0, {SHome, -3}))
        set_text(*e, "shuffle");
    for (int i = 0; i < (int)a.items_.size() && !done(); i++) {
        fx top = kHome.first + i * kHome.pitch - tok::homeBarTop - off;
        Id id("home");
        id.part("item");
        id.key(a.items_[(size_t)i].name);
        Rect r = unit_rect(kHome.bar_x, top, canvas_w(), top + kHome.pitch);
        if (DevEl* e = emit(id, r, 0, a.focus_ == i ? kElFocus : 0, {SHome, i}))
            set_text(*e, a.items_[(size_t)i].name);
    }
}

void DevTree::Surf::tile_id(const Quickplay& q, int i, Id& id)
{
    const QpTile* t = q.tile(i);
    id.part("tile");
    if (t->svc)
        id.hex('v', t->svc);
    else
        id.hex(t->kind == Kind::Album ? 'a' : t->kind == Kind::Artist ? 'r' : 't', t->index);
    id.num(".s", t->section);
}

uint16_t DevTree::Surf::tile_cls(App& a, const QpTile* t)
{
    if (!t)
        return 0;
    uint16_t c = t->section == kPlayingSection || a.qp_same(*t) ? transport_cls(a) : 0;
    if (!t->svc)
        return c;
    const TrackView* v = a.svc_hist_ ? a.svc_hist_->view(t->svc) : nullptr;
    return c | (v && a.svc_recent(v->service) ? kClsNet : kClsBt);
}

uint16_t DevTree::Surf::transport_cls(App& a)
{
    uint16_t c = a.phone_.active || (a.phone_.player && a.hold_phone()) ? kClsBt : 0;
    if (a.web_track())
        c |= kClsNet;
    if (a.player_)
        for (const std::string& p : a.player_->remote_paths())
            c |= p.compare(0, 6, "phone:") ? kClsNet : kClsBt;
    return c;
}

void DevTree::Surf::qp()
{
    App& a = app;
    if (!wants("qp"))
        return;
    {
        Scope scope(Fit::Std, "devtree.qp.menu");
        fx x0, y0, x1, y1;
        a.menu_peek_box(x0, y0, x1, y1);
        Id id("qp");
        id.part("menu");
        emit(id, unit_rect(x0, y0, x1, y1), 0, 0, {SQpMenu});
    }
    const Quickplay& q = a.qp_;
    Scope scope(Fit::Kept, "devtree.qp");
    for (int i = 0; i < q.count() && !done(); i++) {
        Rect r = q.tile_rect(i, q.offset());
        if (r.intersect(kScreen).empty())
            continue;
        Id id("qp");
        tile_id(q, i, id);
        if (DevEl* e = emit(id, r, tile_cls(a, q.tile(i)), q.key_focus() && q.focus() == i ? kElFocus : 0, {STile, i}))
            set_text(*e, q.tile(i)->title);
    }
}

const char* DevTree::Surf::ring_name(const NowPlaying& p, int i)
{
    return kRingNames[p.book_shown() ? 2 : p.phone_rings() ? 1 : 0][i];
}

void DevTree::Surf::np()
{
    const NowPlaying& p = app.np_;
    if (!wants("np"))
        return;
    bool lyr = p.lyrics_shown();
    fx x0, y0, x1, y1;
    {
        Scope scope(Fit::Kept, "devtree.np");
        if (p.seek_area(x0, y0, x1, y1)) {
            Id id("np");
            id.part("seek");
            emit(id, unit_rect(x0, y0, x1, y1), 0, 0, {SNp, NpSeek});
        }
    }
    {
        Scope scope(Fit::Std, "devtree.backring");
        Id id("np");
        id.part("back");
        Rect r = unit_rect(0, 0, kNpBackRing.x + kNpBackRing.size, kNpBackRing.y + kNpBackRing.size);
        emit(id, r, 0, 0, {SNp, NowPlaying::kBackPress});
    }
    Scope scope(Fit::Kept, "devtree.np");
    if (!lyr && p.mark_area(now, x0, y0, x1, y1)) {
        Id id("np");
        id.part("mark");
        emit(id, unit_rect(x0, y0, x1, y1), 0, 0, {SNp, NowPlaying::kMarkPress});
    }
    for (int i = 0; i < 3; i++) {
        if (!p.ring_area(i, x0, y0, x1, y1))
            continue;
        Id id("np");
        id.part("ring");
        id.part(ring_name(p, i));
        if (DevEl* e = emit(id, unit_rect(x0, y0, x1, y1), p.phone_rings() ? kClsBt : 0, 0, {SNp, i}))
            set_text(*e, ring_name(p, i));
    }
    if (lyr)
        return;
    p.title_area(x0, y0, x1, y1);
    Id title("np");
    title.part("title");
    uint8_t tf = p.variant() || p.shown_track() == kNone ? kElNoPress : 0;
    emit(title, unit_rect(x0, y0, x1, y1), 0, tf, {SNp, NpTitle});
    Kind k;
    uint32_t idx;
    for (int l : {NowPlaying::kLineArtist, NowPlaying::kLineAlbum}) {
        if (!app.np_line(l, k, idx) || !p.line_area(l, x0, y0, x1, y1))
            continue;
        Id id("np");
        id.part(l == NowPlaying::kLineArtist ? "artist" : "album");
        emit(id, unit_rect(x0, y0, x1, y1), 0, 0, {SNp, NpLine + l});
    }
    p.art_area(x0, y0, x1, y1);
    Id art("np");
    art.part("art");
    emit(art, unit_rect(x0, y0, x1, y1), 0, kElNoPress, {SNp, NpArt});
}

bool DevTree::Surf::over_press(App& a, Id& id)
{
    switch (a.over_) {
    case Over::Sheet:
    case Over::Dialog: {
        int i = a.menu_.pressed();
        if (i < 0 || i >= (int)a.menu_.items().size())
            return false;
        const char* sc = over_scope(a);
        id.add(sc);
        menu_id(a, sc, i, id);
        return true;
    }
    case Over::Jump: {
        const PressSlots& p = a.jump_.presses();
        if (!p.held())
            return false;
        id.add("jump");
        jump_id(p.on.item, id);
        return true;
    }
    case Over::Keyboard: {
        int c = a.kbd_.down_code();
        if (c < 0)
            return false;
        id.add("kbd");
        id.part("key");
        id.hex('k', (uint64_t)c);
        return true;
    }
    case Over::Volume: {
        if (a.mini_down_) {
            id.add("vol");
            id.part("close");
            return true;
        }
        int p = a.vol_.down_hit();
        if (p < VolumeHud::Exit || p > VolumeHud::Find)
            return false;
        id.add("vol");
        id.part(kVolNames[p]);
        return true;
    }
    case Over::PullDown:
        if (!a.touch_down_ || a.touch_item_ < 0 || a.touch_item_ >= PullDown::kItems)
            return false;
        id.add("pull");
        id.part(pull_name(a.pull_, a.touch_item_).c_str());
        return true;
    case Over::Adjust:
        if (!a.adj_down_)
            return false;
        id.add("adjust");
        if (a.adj_hit_ >= AdjustHud::Exit && a.adj_hit_ <= AdjustHud::Down1)
            id.part(kAdjNames[a.adj_hit_]);
        else if (a.adj_num_ >= 0)
            id.num(".num", a.adj_num_);
        else
            return false;
        return true;
    case Over::Picker: {
        Scope scope(Fit::Kept, "devtree.picker");
        int c = 0, k = 0;
        if (a.picker_.pressed() >= 0) {
            id.add("picker");
            id.part(kPickerSlots[a.picker_.pressed()]);
            return true;
        }
        if (!a.picker_.held_item(a.time_now(), c, k))
            return false;
        id.add("picker");
        id.num(".col", c);
        id.num(".item", k);
        return true;
    }
    case Over::Guard:
    case Over::None:
        return false;
    }
    return false;
}

bool DevTree::Surf::np_press(App& a, Id& id)
{
    const NowPlaying& p = a.np_;
    id.add("np");
    if (p.seeking()) {
        id.part("seek");
        return true;
    }
    if (!p.touching())
        return false;
    if (p.press(NowPlaying::kBackPress).held()) {
        id.part("back");
        return true;
    }
    if (p.mark_pressed()) {
        id.part("mark");
        return true;
    }
    for (int i = 0; i < 3; i++)
        if (p.press(i).held()) {
            id.part("ring");
            id.part(ring_name(p, i));
            return true;
        }
    if (int l = p.pressed_line()) {
        id.part(l == NowPlaying::kLineArtist ? "artist" : "album");
        return true;
    }
    if (p.title_pressed()) {
        id.part("title");
        return true;
    }
    return false;
}

bool DevTree::Surf::page_press(App& a, Id& id)
{
    PageId pg = a.top();
    Id sc("page.");
    sc.add(a.page_name());
    const Chrome* c = a.press_chrome_;
    if (c && c->pressed() != Chrome::kNoPress && !c->lifted()) {
        id.add(sc.s);
        int part = c->pressed();
        if (part == Chrome::kHeader) {
            id.part("header");
        } else if (part >= 0 && part < c->pivots()) {
            id.part("pivot");
            id.key(c->name(part));
        } else {
            return false;
        }
        return true;
    }
    if (own_press(a, pg, sc.s, id))
        return true;
    if (pg == PageId::Settings) {
        int i = a.settings_.pressed_row();
        if (i < 0 || i >= a.settings_.row_count())
            return false;
        id.add(sc.s);
        settings_id(a, sc.s, i, id);
        return true;
    }
    if (pair_draw(a, pg)) {
        if (!a.pair_page_.press().held())
            return false;
        id.add(sc.s);
        id.part("ring");
        return true;
    }
    if (pg == PageId::SvcLogin) {
        if (!a.svc_login_.touch_held() || a.svc_login_.touch_down_y() < tok::page_contentTop)
            return false;
        id.add(sc.s);
        id.part("login");
        return true;
    }
    ListView* v = page_list(a, pg);
    const ListModel* m = v ? v->model() : nullptr;
    int r = v ? v->pressed_row() : -1;
    if (!m || r < 0 || r >= m->count())
        return false;
    LEnt e;
    e.r = r;
    e.ring = v->ring_down();
    e.c = e.ring ? 0 : v->pressed_col();
    e.key = m->key(r, e.c);
    id.add(sc.s);
    list_id(*v, e, cell_keyed(pg, *v), id);
    return true;
}

bool DevTree::Surf::own_press(App& a, PageId pg, const char* sc, Id& id)
{
    const char* part = nullptr;
    int ring = -1;
    switch (pg) {
    case PageId::Album:
    case PageId::SvcAlbum: {
        const AlbumBody& p = a.album_body(pg);
        ring = p.ring_row().touch;
        part = p.art_touched() ? "art" : p.head_touched() ? "head" : p.header_pressed() ? "header" : nullptr;
        break;
    }
    case PageId::AlbumCol:
        part = a.albcol_.header_pressed() ? "header" : nullptr;
        break;
    case PageId::Artist:
        ring = a.artist_.ring_pressed();
        break;
    case PageId::SvcArtist:
        ring = a.svc_artist_.ring_pressed();
        break;
    case PageId::Wb:
        part = a.wb_touch_ ? "slider" : a.wb_field_ ? "field" : nullptr;
        break;
    case PageId::Bt: {
        const BtPage& p = a.bt_page_;
        if (page_blocked(a, pg))
            return false;
        int r = p.settings_pressed();
        if (r < 0)
            return false;
        id.add(sc);
        id.part("row");
        id.key(p.settings_name(r));
        return true;
    }
    case PageId::UsbDac: {
        const UsbDacPage& p = a.usb_dac_page_;
        int r = p.row_pressed();
        if (r < 0)
            return false;
        id.add(sc);
        id.part("row");
        id.key(p.rows()[(size_t)r].title);
        return true;
    }
    case PageId::Read: {
        const ReaderPage& p = a.read_;
        fx x, y;
        if (!p.held_at(x, y))
            return false;
        if (p.chrome_shown() && p.head().header_hit(x, y))
            part = "header";
        else if (x >= p.cut(0) && x < p.cut(1))
            part = "middle";
        else
            part = (x < p.cut(0)) == p.rtl() ? "next" : "prev";
        break;
    }
    default:
        break;
    }
    if (ring >= 0 && ring < 3) {
        id.add(sc);
        id.part("ring");
        id.part(kDetailRings[ring]);
        return true;
    }
    if (!part)
        return false;
    id.add(sc);
    id.part(part);
    return true;
}

bool DevTree::Surf::press(App& a, Id& id)
{
    Route r = route(a);
    switch (r) {
    case Route::Lock:
        if (!a.lock_.dragging())
            return false;
        id.add("lock");
        id.part("screen");
        return true;
    case Route::Saver:
        if (!a.saver_touch_)
            return false;
        id.add("saver");
        id.part("screen");
        return true;
    case Route::Storage:
        if (!a.storage_down_)
            return false;
        id.add("storage");
        id.part("leave");
        return true;
    case Route::Over:
    case Route::Home:
    case Route::Qp:
    case Route::Np:
    case Route::Page:
        break;
    default:
        return false;
    }
    if (r != Route::Over && a.pd_arm_) {
        id.add("status");
        id.part("band");
        return true;
    }
    if (a.bar_touch_ && (r != Route::Over || a.bar_over())) {
        if (a.bar_slot_ < 0 || a.bar_slot_ >= NavBar::kSlots)
            return false;
        id.add("nav");
        id.part(kNavNames[a.bar_slot_]);
        return true;
    }
    if (r == Route::Over)
        return over_press(a, id);
    if (a.toast_touch_) {
        if (!a.toast_.target())
            return false;
        id.add("toast");
        id.part("track");
        return true;
    }
    switch (r) {
    case Route::Home:
        if (!a.touch_down_ || a.touch_item_ < -3 || a.touch_item_ == -1 || a.touch_item_ >= (int)a.items_.size())
            return false;
        id.add("home");
        if (a.touch_item_ == -2) {
            id.part("peek");
        } else if (a.touch_item_ == -3) {
            id.part("shuffle");
        } else {
            id.part("item");
            id.key(a.items_[(size_t)a.touch_item_].name);
        }
        return true;
    case Route::Qp:
        if (a.touch_menu_) {
            id.add("qp");
            id.part("menu");
            return true;
        }
        if (a.qp_.down_tile() < 0 || a.qp_.down_tile() >= a.qp_.count())
            return false;
        id.add("qp");
        tile_id(a.qp_, a.qp_.down_tile(), id);
        return true;
    case Route::Np:
        return np_press(a, id);
    default:
        return page_press(a, id);
    }
}

bool DevTree::Surf::styled(App& a)
{
    if (!a.style_on())
        return false;
    switch (route(a)) {
    case Route::Off:
    case Route::Guard:
    case Route::Saver:
        return false;
    case Route::Lock:
        return !a.zune_view();
    case Route::Over:
        return a.style_draws() || a.style_shuts();
    default:
        return true;
    }
}

void DevTree::Surf::style_id(const style::DevSpot& s, Id& id)
{
    id.part(s.zone == style::DevZone::Page ? kHitNames[(size_t)s.hit] : kZoneNames[(size_t)s.zone]);
    if (s.key)
        id.hex('k', s.key);
    else if (s.n > 0)
        id.num(".n", s.n);
}

DevTree::Surf::Hit DevTree::Surf::style_hit(const style::DevSpot& s)
{
    return {SStyle, (int)s.zone << 8 | (int)s.hit, s.n};
}

style::DevSpot DevTree::Surf::style_at(App& a, int64_t now, fx x, fx y)
{
    Event p = std_event(touch_at(x, y));
    if constexpr (board::kStyleUi)
        return a.style_.dev_spot_at(p.px_x >> kFxBits, p.px_y >> kFxBits, now);
    else
        return {};
}

void DevTree::Surf::rail()
{
    if constexpr (board::kStyleUi) {
        App& a = app;
        std::vector<style::DevSpot> spots;
        a.style_.dev_spots(false, now, [&](const style::DevSpot& s) { spots.push_back(s); });
        for (size_t i = 0; i < spots.size() && !done(); i++) {
            const style::DevSpot& s = spots[i];
            if (s.zone == style::DevZone::Keys) {
                kbd();
                continue;
            }
            Id id("style");
            style_id(s, id);
            int seen = 0, at = 0;
            for (size_t j = 0; j < spots.size(); j++) {
                const style::DevSpot& o = spots[j];
                if (o.zone != s.zone || o.hit != s.hit || o.key != s.key || (!s.key && o.n != s.n))
                    continue;
                seen++;
                if (j == i)
                    at = seen;
            }
            if (seen > 1)
                id.num("~", at);
            uint16_t cls = s.sheet >= 0 && (s.cls & kClsUnclassed) ? sheet_cls(a, s.sheet) : s.cls;
            uint8_t flags = (uint8_t)((s.cut ? kElClip : 0) | (s.under ? kElNoHit : 0) | (s.press ? 0 : kElNoPress));
            DevEl* e = emit(id, s.rect, cls, flags, s.press ? style_hit(s) : Hit{SPan, PanStyle});
            if (!e)
                continue;
            char row[16] = "", t[32];
            if (s.hit == style::Hit::Row && s.n >= 0)
                snprintf(row, sizeof row, "row %d", s.n);
            snprintf(t, sizeof t, "%s%s%s", row, *row && s.turns ? " " : "", s.turns ? "turns" : "");
            set_text(*e, t);
        }
    }
}

bool DevTree::Surf::style_off(App& a, const char* id, DevOff& off)
{
    if constexpr (board::kStyleUi) {
        int first = -1, last = -1, at = -1;
        a.style_.dev_spots(true, a.time_now(), [&](const style::DevSpot& s) {
            if (s.zone != style::DevZone::Page || s.hit != style::Hit::Row)
                return;
            if (!s.off) {
                first = first < 0 ? s.n : std::min(first, s.n);
                last = std::max(last, s.n);
                return;
            }
            if (at >= 0)
                return;
            Id o("style");
            style_id(s, o);
            if (!strcmp(o.s, id))
                at = s.n;
        });
        if (at < 0 || first < 0)
            return false;
        off.dir = at < first ? -1 : 1;
        off.rows = at < first ? first - at : at > last ? at - last : 1;
        return true;
    } else {
        return false;
    }
}

bool DevTree::Surf::offscreen(App& a, const char* id, DevOff& off)
{
    if (styled(a))
        return style_off(a, id, off);
    if (route(a) == Route::Over && (a.over_ == Over::Sheet || a.over_ == Over::Dialog)) {
        const char* sc = over_scope(a);
        size_t k = strlen(sc);
        const Menu& m = a.menu_;
        int n = (int)m.items().size(), first = -1, last = -1, at = -1;
        if (strncmp(id, sc, k) || id[k] != '.')
            return false;
        for (int i = 0; i < n; i++) {
            if (!m.row_rect(i).empty() && !m.sliver(i) && i >= m.pinned()) {
                first = first < 0 ? i : first;
                last = i;
            }
            if (i < m.lead() ? a.over_ != Over::Dialog : m.read_only())
                continue;
            Id o(sc);
            o.part(i < m.lead() ? "lead" : "row");
            o.key(menu_word(a, i));
            if (at >= 0 || strncmp(o.s, id, o.n) || (id[o.n] && id[o.n] != '~'))
                continue;
            Id full(sc);
            menu_id(a, sc, i, full);
            if (!strcmp(full.s, id))
                at = i;
        }
        if (at < 0 || first < 0)
            return false;
        off.dir = at < first ? -1 : 1;
        off.rows = at < first ? first - at : at > last ? at - last : 1;
        return true;
    }
    if (route(a) != Route::Page)
        return false;
    Id sc("page.");
    sc.add(a.page_name());
    if (strncmp(id, sc.s, sc.n) || id[sc.n] != '.')
        return false;
    if (a.top() == PageId::Settings) {
        const SettingsPage& s = a.settings_;
        Scope scope(Fit::Page, "devtree.settings");
        int top = edge_px(tok::page_contentTop), bottom = edge_px(content_bottom()), first = -1, last = -1, at = -1;
        for (int i = 0; i < s.row_count(); i++) {
            pos64 y0, y1;
            if (s.rect_of(i, y0, y1) && edge64(y1) > top && edge64(y0) < bottom) {
                first = first < 0 ? i : first;
                last = i;
            }
            Id o(sc.s);
            settings_id(a, sc.s, i, o);
            if (!strcmp(o.s, id))
                at = i;
        }
        if (at < 0 || first < 0)
            return false;
        off.dir = at < first || (at == first && at <= last) ? -1 : 1;
        off.rows = at < first ? first - at : at > last ? at - last : 1;
        return true;
    }
    ListView* v = page_list(a, a.top());
    const ListModel* m = v ? v->model() : nullptr;
    const char* part = id + sc.n + 1;
    const char* p = strchr(part, '.');
    if (!m || !p || strncmp(p, ".k", 2))
        return false;
    std::string_view pv(part, (size_t)(p - part));
    if (pv != "row" && pv != "cell" && pv != "ring")
        return false;
    char* end = nullptr;
    uint64_t key = strtoull(p + 2, &end, 16);
    long col = -1;
    if (!strncmp(end, ".c", 2))
        col = strtol(end + 2, &end, 10);
    int row = -1, c = 0;
    if (*end || !m->find(key, row, c) || (col >= 0 && col != c))
        return false;
    int first = v->first_visible(), last = v->last_visible();
    off.dir = row < first || (row == first && row <= last) ? -1 : 1;
    off.rows = row < first ? first - row : row > last ? row - last : 1;
    return true;
}

uint16_t DevTree::Surf::focus_cls(App& a)
{
    switch (route(a)) {
    case Route::Over:
        if (a.over_ == Over::Dialog) {
            int i = a.menu_.focus();
            const std::vector<std::string>& items = a.menu_.items();
            if (i < a.menu_.lead() || i >= (int)items.size())
                return 0;
            return cls_dialog((int)a.dialog_, items[(size_t)i].c_str());
        }
        if (a.over_ == Over::Keyboard)
            return a.kbd_.focus_code() == Keyboard::Done ? cls_kbd((int)a.kbd_.request().target) : 0;
        return a.over_ == Over::Sheet ? sheet_cls(a, a.menu_.focus()) : 0;
    case Route::Page:
        if (a.top() == PageId::Settings)
            return cls_setting((int)a.settings_.focus_key());
        if (a.top() == PageId::History)
            return list_cls(a, PageId::History, a.history_.pane().focus_row(), row_cls(a, PageId::History));
        if (a.top() == PageId::Playlists)
            return list_cls(a, a.top(), a.playlists_.pane().focus_row(), row_cls(a, a.top()));
        if (a.top() == PageId::Radio)
            return list_cls(a, a.top(), a.air_page_.pane().focus_row(), row_cls(a, a.top()));
        if (a.top() == PageId::Hub)
            return list_cls(a, a.top(), a.hub_at(a.top()).pane().focus_row(), row_cls(a, a.top()));
        return row_cls(a, a.top());
    case Route::Qp:
        return a.qp_.key_focus() ? tile_cls(a, a.qp_.tile(a.qp_.focus())) : 0;
    default:
        return 0;
    }
}

uint16_t DevTree::Surf::adj_cls(App& a)
{
    switch (a.adj_) {
    case App::Adj::None:
        return 0;
    case App::Adj::Balance:
        return cls_setting((int)SettingsPage::Key::Balance);
    case App::Adj::Eq:
        if (a.top() == PageId::Bt)
            return cls_page((int)PageId::Bt, (int)BtPage::Act::EqBand);
        if (a.top() == PageId::UsbDac)
            return cls_page((int)PageId::UsbDac, (int)UsbDacPage::Act::EqBand);
        return cls_page((int)PageId::Eq, (int)EqPage::Act::Band);
    case App::Adj::Field:
        if (a.sheet_.lyrics)
            return cls_sheet("lyrics offset");
        return sheet_cls(a, a.menu_.edit() >= 0 ? a.menu_.edit() : a.menu_.focus());
    }
    return kClsUnclassed;
}

size_t DevTree::tree(App& app, const char* scope, DevEl* out, size_t cap, bool check)
{
    Surf w(app);
    w.pre = scope ? scope : "";
    w.pre_n = strlen(w.pre);
    w.out = out;
    w.cap = cap;
    w.check = check;
    w.all();
    return w.n;
}

int DevTree::find(App& app, const char* id, DevEl& out, DevOff& off)
{
    Surf w(app);
    w.want = id;
    w.found = &out;
    w.all();
    if (w.got)
        return 1;
    return Surf::offscreen(app, id, off) ? 2 : 0;
}

int DevTree::at(App& app, fx x, fx y, DevEl& out)
{
    Surf w(app);
    Surf::Hit h = Surf::resolve(app, w.now, x, y);
    if (h.surf == Surf::SNone || h.surf == Surf::SPan)
        return 0;
    w.hit_want = &h;
    w.found = &out;
    w.all();
    return w.got ? 1 : -1;
}

int DevTree::style_did(App& app, uint32_t& n, char* id, size_t cap)
{
    if constexpr (board::kStyleUi) {
        if (!Surf::styled(app))
            return (int)style::DevDid::None;
        const style::DevTook& t = app.style_.dev_took();
        n = t.n;
        if (t.spot.zone == style::DevZone::None) {
            snprintf(id, cap, "none");
        } else {
            Id o("style");
            Surf::style_id(t.spot, o);
            snprintf(id, cap, "%s", o.s);
        }
        return (int)t.did;
    } else {
        return 0;
    }
}

int DevTree::style_first(App& app)
{
    if constexpr (board::kStyleUi)
        return app.style_.dev_first();
    else
        return -1;
}

bool DevTree::pressed(App& app, char* id, size_t cap)
{
    Id o("");
    bool styled = Surf::styled(app);
    if (!cap)
        return false;
    if (styled && (app.over_ != Over::Keyboard || !Surf::over_press(app, o))) {
        uint32_t n = 0;
        int did = style_did(app, n, id, cap);
        return (did == (int)style::DevDid::Down || did == (int)style::DevDid::Hold) && strcmp(id, "none");
    }
    if (!styled && !Surf::press(app, o))
        return false;
    snprintf(id, cap, "%s", o.s);
    return true;
}

void DevTree::sig_vals(App& app, uint64_t (&v)[kDevSigs])
{
    v[0] = (uint64_t)app.phase();
    v[1] = (uint64_t)app.top();
    v[2] = (uint64_t)app.depth();
    v[3] = (uint64_t)app.overlay();
    v[4] = app.quickplay_front();
    v[5] = app.saver_shown();
    v[6] = app.now_playing().lyrics_shown();
    v[7] = app.mv_session();
    v[8] = app.toast_visible();
    v[9] = app.screen_on();
    v[10] = Surf::styled(app);
}

const char* DevTree::sig_word(size_t i)
{
    static const char* const kWords[] = {"sig-phase", "sig-page",   "sig-depth", "sig-overlay", "sig-qp",
                                         "sig-saver", "sig-lyrics", "sig-mv",    "sig-toast",   "sig-screen", "sig-style"};
    static_assert(sizeof kWords / sizeof kWords[0] == kDevSigs, "every value of the signature has a word");
    return kWords[i];
}

uint64_t DevTree::sig(App& app)
{
    uint64_t v[kDevSigs];
    sig_vals(app, v);
    uint64_t h = 1469598103934665603ull;
    for (uint64_t x : v)
        for (int i = 0; i < 8; i++) {
            h ^= (x >> (8 * i)) & 0xFF;
            h *= 1099511628211ull;
        }
    return h;
}

bool DevTree::styled(App& app) { return Surf::styled(app); }

const char* DevTree::scope_of(App& app)
{
    static char buf[kDevIdMax];
    if (styled(app))
        return "style";
    switch (Surf::route(app)) {
    case Surf::Route::Off:
        return "off";
    case Surf::Route::Lock:
        return "lock";
    case Surf::Route::Guard:
        return "guard";
    case Surf::Route::Saver:
        return "saver";
    case Surf::Route::Over:
        return Surf::over_scope(app);
    case Surf::Route::Storage:
        return "storage";
    case Surf::Route::Home:
        return "home";
    case Surf::Route::Qp:
        return "qp";
    case Surf::Route::Np:
        return "np";
    case Surf::Route::Page:
        snprintf(buf, sizeof buf, "page.%s", app.page_name());
        return buf;
    case Surf::Route::None:
        return "";
    }
    return "";
}

bool DevTree::still(App& app, const char* scope, int64_t now)
{
    App& a = app;
    if (scope && !strcmp(scope, "style")) {
        if constexpr (board::kStyleUi)
            return a.style_on() && a.style_.settled(now);
        else
            return false;
    }
    if (!scope || a.move_.live() || a.pan_moving_ || a.pan_drag_)
        return false;
    auto is = [scope](const char* s) { return !strcmp(scope, s); };
    if (!strncmp(scope, "page.", 5))
        return a.phase_ == Phase::Page && a.page_idle(a.top(), now);
    if (is("home"))
        return !a.home_scroll_.moving() && !a.home_drag_ && !a.home_moving(now) && !a.peek_glides();
    if (is("qp"))
        return !a.qp_.scrolling() && !a.qp_.tile_moving(now);
    if (is("np"))
        return a.var_at_ < 0 && !a.np_.backdrop_fading(now) && !a.np_.press_moving(now) && !a.np_.dim_moving(now) &&
               !a.np_.art_ramping(now) && !a.np_.slide_live() && !a.np_.slide_busy();
    if (is("vol"))
        return now >= a.vol_.end_at() && !a.vol_.closing(now);
    if (is("jump"))
        return !a.over_moving_ && !a.jump_.moving() && !a.jump_.dragging();
    if (is("sheet") || !strncmp(scope, "dialog.", 7))
        return !a.over_moving_ && !a.menu_.animating(now) && !a.sheet_moves();
    if (is("kbd"))
        return !a.over_moving_ && !a.kbd_owed(now) && !a.kbd_.fan_moving(now);
    if (is("pull"))
        return !a.pull_.moving(now);
    if (is("adjust"))
        return !a.adj_hud_.moving(now);
    if (is("picker"))
        return a.over_ == Over::Picker && !a.over_moving_ && !a.picker_.moving(now);
    if (is("nav")) {
        for (const Tween& t : a.nav_fade_)
            if (!t.done(now))
                return false;
        return a.page_settled();
    }
    if (is("toast"))
        return !a.toast_.moving(now);
    if (is("lock"))
        return !a.lock_.moving(now) && !a.lock_.dragging() && !a.lock_.committing();
    if (is("saver"))
        return a.saver_.shown() && now >= a.saver_.first_at();
    if (is("storage"))
        return a.storage_ && a.over_ == Over::None && !a.mount_due(now);
    if (is("guard"))
        return a.over_ == Over::Guard && !a.over_moving_;
    return false;
}

int64_t DevTree::scroll(App& app, const char* scope)
{
    App& a = app;
    if (!scope)
        return INT64_MIN;
    if (!strcmp(scope, "home"))
        return a.home_scroll_.pos();
    if (!strcmp(scope, "qp"))
        return a.qp_.offset();
    if (!strcmp(scope, "jump"))
        return a.over_ == Over::Jump ? a.jump_.offset() : INT64_MIN;
    if (!strcmp(scope, "sheet") || !strncmp(scope, "dialog.", 7)) {
        if (a.over_ != Over::Sheet && a.over_ != Over::Dialog)
            return INT64_MIN;
        return a.menu_.scrolls() ? a.menu_.offset() : a.menu_.first();
    }
    if (strncmp(scope, "page.", 5) || a.phase_ != Phase::Page || strcmp(scope + 5, a.page_name()))
        return INT64_MIN;
    if (a.top() == PageId::Settings)
        return a.settings_.offset();
    ListView* v = Surf::page_list(a, a.top());
    return v ? v->offset() : INT64_MIN;
}

uint16_t DevTree::key_cls(App& app, int ev_kind)
{
    Ev k = (Ev)ev_kind;
    uint16_t c = k == Ev::Play || k == Ev::Prev || k == Ev::Next ? Surf::transport_cls(app) : 0;
    bool select = k == Ev::KnobSelect || k == Ev::SelectDown || k == Ev::SelectUp;
    if (styled(app))
        return c | (select ? kClsUnclassed : 0);
    if (app.over_ == Over::Adjust && !app.adj_hud_.closing())
        return c | Surf::adj_cls(app);
    if (app.over_ == Over::Picker)
        return c | cls_setting((int)SettingsPage::Key::DateTime);
    if (app.settings_.editing())
        return c | cls_setting((int)app.settings_.edit_key());
    EqPane* q = app.phase_ == Phase::Page ? app.eq_pane() : nullptr;
    if (q && q->editing())
        return c | (app.top() == PageId::Bt ? kClsVol | kClsBt : kClsVol);
    return c | (select ? Surf::focus_cls(app) : 0);
}

bool DevTree::secret(App& app) { return app.kbd_.secret_text() || app.pair_code_open() || app.sync_pair_up(); }

void DevTree::touch_cut(App& app, int64_t since)
{
    App& a = app;
    a.adj_down_ = false;
    a.adj_hit_ = -1;
    a.picker_.cut(a.time_now());
    int seg = a.held_seg_, before = 0;
    size_t wait = 0, k = 0;
    for (size_t i = 0; i < a.held_.size(); i++) {
        const Event& e = a.held_[i].e;
        bool touch = e.kind == Ev::TouchDown || e.kind == Ev::TouchMove || e.kind == Ev::TouchUp;
        if (touch && e.ms >= since) {
            if ((int)i < a.held_seg_)
                before++;
            else if ((int)i == a.held_seg_)
                seg = -1;
            if (i < a.pan_wait_.held)
                wait++;
            continue;
        }
        a.held_[k++] = a.held_[i];
    }
    a.held_.erase(a.held_.begin() + (long)k, a.held_.end());
    a.held_seg_ = seg < 0 ? -1 : seg - before;
    a.pan_wait_.held -= wait;
}

const char* DevTree::ask(App& app)
{
    if (app.overlay() != Over::Dialog)
        return nullptr;
    if (app.dialog_ == App::DialogKind::Usb)
        return "usb";
    if (app.dialog_ == App::DialogKind::PairCode)
        return "pair";
    return "dialog";
}

}
