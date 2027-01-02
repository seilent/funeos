#include "style.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <thread>

#include "../core/curves.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../core/memledger.h"
#include "../core/plat.h"
#include "../core/prof.h"
#include "../gfx/compose.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "../lib/library.h"
#include "../lib/thumbs.h"
#include "../lib/util.h"
#include "app.h"
#include "steps.h"
#include "tiles.h"

namespace fd::style {

namespace {

constexpr int kGlyphBox = 32, kGlyphInk = 22;
constexpr fx kGlyphScale = (fx)((int64_t)kOne * kGlyphBox / kGlyphInk);
constexpr const char* kPlayInkCentred = "M 7 5 L 25 16 L 7 27 Z";
constexpr const char* kPinPath = "M 10 5 H 22 M 12 5 V 14 L 8 19 H 24 L 20 14 V 5 M 16 19 V 29";
constexpr const char* kSignPath[] = {"M 2 4.5 H 30 M 2 12.5 H 30 M 2 23.5 H 14 M 18 23.5 L 22.5 28 L 30 19",
                                     "M 2 4.5 H 30 M 2 12.5 H 30 M 2 23.5 H 14 M 19 18.5 L 29 28.5 M 29 18.5 L 19 28.5"};
static_assert(std::size(kSignPath) == (size_t)kSignCells, "save and clear have their glyphs");
constexpr int kTimesTop = px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH) - px_of(tok::rail_homeCoverY);
static_assert(px_of(tok::rail_artPitch) > 0 && px_of(tok::rail_trackPitch) > 0 && px_of(tok::rail_textPitch) > 0,
              "every list row pitch is above 0");
constexpr const char* kWordMusic = "Music";
constexpr const char* kWordAlbums = "Albums";
constexpr const char* kWordArtists = "Artists";
constexpr const char* kWordSongs = "Songs";
constexpr const char* kWordGenres = "Genres";
constexpr const char* kWordFolders = "Folders";
constexpr const char* kWordPlaylists = "Playlists";
constexpr const char* kWordBooks = "Audiobooks";
constexpr const char* kWordCancel = "Cancel";
constexpr const char* kWordSearch = "Search";
constexpr const char* kMusicRows[] = {kWordAlbums, kWordArtists, kWordSongs, kWordGenres, kWordFolders, kWordSearch};
constexpr Screen kMusicScreens[] = {Screen::Albums, Screen::Artists, Screen::Songs,
                                    Screen::Genres, Screen::Folders, Screen::Search};
constexpr const char* kFindHeads[] = {kWordArtists, kWordAlbums, kWordSongs};
static_assert(std::size(kMusicRows) == std::size(kMusicScreens), "a Music row for each list it opens");
static_assert(kHomeScreens[kListsRow] == Screen::Playlists && kHomeScreens[kBooksRow] == Screen::Audiobooks,
              "each switch hides its own home row");
constexpr PageId kSharedPages[] = {PageId::Bt, PageId::CompanionPair, PageId::Wifi, PageId::SvcLogin, PageId::UsbDac,
                                   PageId::Web, PageId::Settings, PageId::Service, PageId::SvcArtist, PageId::SvcAlbum,
                                   PageId::Eq, PageId::Rescan, PageId::System, PageId::Read, PageId::Stats, PageId::Sync,
                                   PageId::Radio};
constexpr const char* kKindName[] = {"none", "push", "back", "in", "out", "list"};
constexpr int64_t kViewAnswerMs = 100, kRush = 3;
constexpr int kCellRoom = 208 * 624;
constexpr int kRowsWaitMs = 80, kRowsStandMs = 400;
constexpr int kSwipeStill = 100, kSwipeGive = 40, kSwipeHeld = 120, kSwipeTurn = 300, kSwipeEase = 64,
              kSwipeStep = 16;
static_assert(kSwipeStill >= kSwipeEase + kSwipeStep,
              "a swipe draws on until it has caught up with a finger that stops");
constexpr int64_t kSwipeOpen = INT64_MAX;
constexpr int kAheadTicks = 12;
constexpr const char* kHoldWord[] = {"Hold", "Hold off"};
static_assert(std::size(kHoldWord) == (size_t)kWordCells && kWordHold == 0 && kWordFree == 1,
              "each hold word has its StyMark cell, Hold first");

uint32_t folder_of(const Folders& f, uint32_t item) { return item < f.count() ? item : 0; }

Rect play_span()
{
    const board::KeySpan& s = board::kKeySpans[(size_t)span_of(board::kKeyPlay)];
    return {px_of(tok::rail_x0), s.top, px_of(tok::rail_x1), s.bottom};
}

uint32_t list_album(const Snapshot& s, const Playlist& p)
{
    uint32_t t = p.tracks.empty() ? kNone : p.tracks[0];
    return t < s.tracks() && s.track(t).album < s.albums() ? s.track(t).album : kNone;
}

int entries(const Lib& l, Screen screen, uint32_t item)
{
    if (screen == Screen::Queue)
        return l.queue ? l.queue->mark.n : 0;
    const Snapshot* s = l.snap.get();
    if (!s)
        return 0;
    switch (screen) {
    case Screen::Music:
        return (int)std::size(kMusicRows);
    case Screen::Albums:
        return (int)s->music_albums();
    case Screen::Artists:
        return l.artists ? (int)l.artists->rows.size() : (int)s->music_artists();
    case Screen::Songs:
        return (int)s->music_tracks();
    case Screen::Genres:
        return l.genres ? (int)l.genres->rows.size() : 0;
    case Screen::Folders: {
        if (!l.folders || !l.folders->count())
            return 0;
        const FolderDir& d = l.folders->dir(folder_of(*l.folders, item));
        return (int)(d.children + d.own);
    }
    case Screen::Playlists:
        return l.lists ? (int)l.lists->lists.size() : 0;
    case Screen::Audiobooks:
        return l.books ? (int)l.books->ids.size() : 0;
    case Screen::Album:
        if (shelf_album(item))
            return l.toc_of(item) ? (int)l.toc_of(item)->rows.size() : 0;
        return item < s->albums() ? (int)s->album(item).count : 0;
    case Screen::GenreAlbums:
        return l.genres && item < l.genres->rows.size() ? (int)l.genres->albums[item].size() : 0;
    case Screen::Playlist:
        return l.lists && item < l.lists->lists.size() ? (int)l.lists->lists[item].tracks.size() : 0;
    default:
        return 0;
    }
}

bool same_status(const Status& a, const Status& b)
{
    return a.clock == b.clock && a.battery == b.battery && a.percent == b.percent && a.charging == b.charging &&
           a.power == b.power;
}

bool same_lib(const Lib& a, const Lib& b, std::initializer_list<int> shown)
{
    if (a.snap != b.snap || a.artists != b.artists || a.folders != b.folders || a.genres != b.genres ||
        a.books != b.books || a.toc != b.toc)
        return false;
    return a.lists == b.lists || std::none_of(shown.begin(), shown.end(), [&](int s) {
        return s == (int)Screen::Playlists || s == (int)Screen::Playlist ||
               (s == (int)Screen::Music &&
                entries(a, Screen::Playlists, kNone) != entries(b, Screen::Playlists, kNone));
    });
}

bool same_lines(const Now& a, const Now& b)
{
    return a.valid == b.valid && a.due == b.due && a.title == b.title && a.artist == b.artist &&
           a.album_title == b.album_title && a.dur_ms == b.dur_ms;
}

bool same_card(const Card& a, const Card& b)
{
    return a.picture == b.picture && a.text == b.text && a.subtext == b.subtext;
}

void late_done(Rect& late, Rect box)
{
    if (box.x0 > late.x0 || box.x1 < late.x1)
        return;
    if (box.y0 <= late.y0)
        late.y0 = std::max(late.y0, std::min(box.y1, late.y1));
    else if (box.y1 >= late.y1)
        late.y1 = std::min(late.y1, std::max(box.y0, late.y0));
}

Rect extent_rect(uint16_t id)
{
    return id == kStyText2 ? Rect{0, 0, kText2W, kText2H}
           : id == kStyT   ? Rect{0, 0, kPortraitW, kNpSlots * kNpSlotH}
                           : kScreen;
}

struct Term {
    const char* word;
    const char* shown;
};
constexpr Term kTerms[] = {{"aac", "AAC"}, {"adb", "adb"}, {"android", "Android"}, {"apfs", "APFS"}, {"aptx", "aptX"},
                           {"bluetooth", "Bluetooth"}, {"chu", "Chu"}, {"dop", "DoP"}, {"dsd", "DSD"},
                           {"eq", "EQ"}, {"exfat", "exFAT"}, {"ext2", "ext2"}, {"ext3", "ext3"},
                           {"ext4", "ext4"}, {"fat32", "FAT32"}, {"gpu", "GPU"}, {"hfs", "HFS"},
                           {"jan", "Jan"}, {"kasumi", "KASUMI"}, {"ldac", "LDAC"}, {"listenbrainz", "ListenBrainz"},
                           {"meier", "Meier"}, {"moy", "Moy"}, {"mtp", "MTP"}, {"mv", "MV"}, {"ntfs", "NTFS"}, {"pcm", "PCM"},
                           {"pin", "PIN"},
                           {"replaygain", "ReplayGain"}, {"sbc", "SBC"}, {"ui", "UI"}, {"usb", "USB"},
                           {"wi-fi", "Wi-Fi"}, {"wip", "WIP"}, {"ip", "IP"}};
constexpr Term kUnits[] = {{"db", "dB"}, {"dbm", "dBm"}, {"gb", "GB"}, {"ghz", "GHz"}, {"hz", "Hz"}, {"kb", "KB"},
                           {"khz", "kHz"}, {"ma", "mA"}, {"mb", "MB"}, {"mhz", "MHz"}, {"v", "V"},
                           {"am", "AM"}, {"pm", "PM"}};

bool all_digits(const std::string& s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit((unsigned char)c); });
}

bool word_char(const std::string& s, size_t i)
{
    auto alnum = [&](size_t k) { return k < s.size() && std::isalnum((unsigned char)s[k]); };
    return alnum(i) || (s[i] == '-' && i > 0 && alnum(i - 1) && alnum(i + 1));
}

}

std::string_view name_shown(std::string_view s)
{
    constexpr std::pair<const char*, const char*> kNames[] = {{kUnknownArtist, "Unknown artist"},
                                                              {kUnknownAlbum, "Unknown album"},
                                                              {kVariousArtists, "Various artists"}};
    for (const auto& n : kNames)
        if (s == n.first)
            return n.second;
    return s;
}

std::string text_shown(const std::string& s, bool given) { return given ? std::string(name_shown(s)) : cased(s); }

std::string cased(const std::string& s)
{
    if (s == "pin")
        return "Pin";
    std::string out = s;
    bool first = true, number = false;
    size_t last = std::string::npos, path = out.find(" > ");
    for (size_t b = 0; b < out.size();) {
        if (!word_char(out, b)) {
            b++;
            continue;
        }
        size_t e = b;
        bool up = false, low = false;
        for (; e < out.size() && word_char(out, e); e++) {
            up = up || std::isupper((unsigned char)out[e]);
            low = low || std::islower((unsigned char)out[e]);
        }
        std::string w = out.substr(b, e - b);
        for (char& c : w)
            c = (char)std::tolower((unsigned char)c);
        bool unit = number && last != std::string::npos && b > last && out.find_first_not_of(' ', last) == b;
        number = all_digits(w);
        last = e;
        const char* fixed = nullptr;
        for (const Term& t : kTerms)
            if (w == t.word)
                fixed = t.shown;
        for (const Term& t : kUnits)
            if (unit && w == t.word)
                fixed = t.shown;
        if (fixed)
            out.replace(b, e - b, fixed);
        else if (!up || !low)
            out.replace(b, e - b, w);
        bool step = path != std::string::npos && (e == path || (b >= 3 && out.compare(b - 3, 3, " > ") == 0));
        if ((first || step) && !fixed && (!up || !low) && std::islower((unsigned char)out[b]))
            out[b] = (char)std::toupper((unsigned char)out[b]);
        first = false;
        b = e;
    }
    return out;
}

Style::Style(Fonts& fonts, TileCache& tiles)
    : fonts_(fonts), tiles_(tiles), roles_(roles(scheme_, black_)), tint_to_(roles_)
{
#if FD_DEVCTL
    mark_y_ = (board::kHoldSpan.top + board::kHoldSpan.bottom) / 2;
#endif
}

Style::~Style()
{
    if constexpr (board::kMem.ledger)
        mem::drop(this);
}

void Style::choose(UiStyle s, ColorScheme c, bool black)
{
    style_ = s;
    tint_at_ = -1;
    tint_art_ = 0;
    tint_shown_ = false;
    stack_.assign(1, Entry{});
    vent_ = Entry{};
    view_ = vshow_ = View{};
    vptr_.reset();
    vback_.clear();
    bar_ = bshow_ = Bar{};
    bar_in_ = bar_out_ = bar_move_ = -1;
    view_in_ = view_out_ = 0;
    swap_row_ = -1;
    dead_ = false;
    fsel_ = FieldMove{};
    froll_ = FieldRoll{};
    pring_ = FieldMove{};
    tval_ = TabValue{};
    set_fold_ = SetFold{};
    mp_ = MapScrub{};
    levs_.fill(LevelRun{});
    value_keys_ = 0;
    wt_ = WaitRun{};
    loads_ = false;
    idle_held_ = idle_out_ = false;
    sheet_ = SheetRun{};
    sheet_late_ = false;
    sgn_.reset();
    sign_text_.clear();
    sign_word_.clear();
    sg_ = SignRun{};
    sign_built_ = sign_posted_ = 0;
    cols_ = ColModel{};
    col_ = ColRun{};
    cdrag_ = ColDrag{};
    keys_ = KeysFeed{};
    kb_ = KbSlide{};
    kb_built_ = kb_posted_ = code_built_ = code_posted_ = 0;
    shown_ = Keys{};
    sides_[0] = sides_[1] = Side{};
    front_ = 0;
    home_pos_ = -1;
    sw_ = SwipeRun{};
    move_ = PageMove{};
    for (Pl& p : pl_)
        p.owed = p.late = {};
    std::fill(std::begin(t_area_), std::end(t_area_), TArea{});
    t_own_ = t_rows();
    lyr_ = LyrRun{};
    lyr_ask_ = lyr_look_ = -1;
    lyr_wish_ = kNone;
    t_pair_ = false;
    pl_owed_ = 0;
    landed_ = prov_on_ = primed_ = prov_cut_ = false;
    turn_at_ = veil_at_ = mark_at_ = line_at_ = line_fade_ = level_at_ = line_rise_ = -1;
    roll_ = VolRoll{};
    due_ = VolDue{};
    tab_w_ = tab_g_ = 0;
    key_at_.fill(-1);
    key_down_.fill(false);
    rest_at_ = bar_t_ = land_at_ = -1;
    press_ = Press{};
    hold_clear();
    fold_drop();
    scroll_.stop();
    scroll_.set(0);
    home_lim_ = false;
    line_span_ = vol_ = -1;
    veil_from_ = veil_to_ = mark_rings_ = line_slot_ = 0;
    tm_ = TrackMove{};
    rv_ = RowsMove{};
    rd_ = RailDrag{};
    sk_ = SeekRun{};
    next_at_ = -1;
    nshow_ = 0;
    home_hold_ = HomeHold{};
    rm_ = RecentMove{};
    pm_ = PinMove{};
    std::fill(std::begin(slots_), std::end(slots_), Slot{});
    next_ = NextSlot{};
    late_ = LateSlot{};
    hero_due_ = {};
    calm_at_ = next_wake_ = -1;
    form_ = form_next_ = FormRun{};
    tab_drop();
    std::fill(std::begin(tab_text_), std::end(tab_text_), TabWords{});
    hold_title_.clear();
    hold_artist_.clear();
    wh_ = Wheel{};
    pr_ = PullRun{};
    mx_ = MixRun{};
    replay_.clear();
    pull_long_ = pull_reset_ = pull_given_ = warm_due_ = false;
    side_p_ = side_l_ = 0;
    narrow_ = sq_src_ = menu_act_ = pull_act_ = pull_lv_ = -1;
    menu_carry_ = false;
    sb_ = SeekBand{};
    shared_hid_ = 0;
    form_down_ = Form::None;
    form_ph_ = 0;
    down_ = menu_down_ = false;
    edge_.reset();
    glass_ = GlassRun{};
    glass_tiles_ = Buffer(0, 0);
    glass_log_.clear();
    if (!on()) {
        scheme_ = c;
        black_ = black;
        tint_to_ = roles(c, black);
        tint_land();
        if (art_.pix.empty())
            return;
        art_ = Buffer(0, 0);
        mark_ = Buffer(0, 0);
        small_ = {};
        for (Cell& cl : cells_)
            cl = Cell{};
        if constexpr (board::kMem.ledger)
            mem::set(this, mem::Class::Style, 0, 0);
        return;
    }
    make_canvas();
    set_scheme(c, black);
}

void Style::make_canvas()
{
    if (!art_.pix.empty())
        return;
    art_ = Buffer(kArtW, kArtH);
    mark_ = Buffer(kMarkW, kMarkH);
    art_gen_++;
    art_whole_ = 0;
    ahead_ = 0;
    write_marks();
    digits_ = digits_failed_ = digits_said_ = letters_ = letters_failed_ = letters_said_ = false;
    words_ = words_failed_ = words_said_ = false;
    home_words_ = home_words_failed_ = home_words_said_ = false;
    pulls_ = pulls_failed_ = pulls_said_ = false;
    mem_note();
}

void Style::mem_note()
{
    if constexpr (board::kMem.ledger) {
        size_t n = art_.pix.size() + mark_.pix.size() + glass_tiles_.pix.size();
        mem::set(this, mem::Class::Style, n * sizeof(Pix), n * sizeof(Pix));
    }
}

bool Style::make_ahead()
{
    if (art_.pix.empty()) {
        make_canvas();
        return true;
    }
    if (ahead_ >= kAheadTicks)
        return false;
    ahead_++;
    if (fonts_.owes())
        return true;
    if (!digits_ && !digits_failed_)
        write_digits();
    else if (!letters_ && !letters_failed_)
        write_letters();
    else if (!words_ && !words_failed_)
        write_words();
    else if (!home_words_ && !home_words_failed_)
        write_home_words();
    else if (!pulls_ && !pulls_failed_)
        write_pull();
    else
        return false;
    return true;
}

void Style::set_scheme(ColorScheme c, bool black)
{
    scheme_ = c;
    black_ = black;
    key_refit();
    for (Cell& cl : cells_)
        cl.owed = cl.owed || !cl.art;
    art_owed_ = true;
    for (uint16_t id = kStyP0; id <= kStyD; id++)
        if (pl_of(id) >= 0)
            bump(pl_[pl_of(id)], extent_rect(id));
}

void Style::set_dynamic(bool on)
{
    if (on == dynamic_)
        return;
    dynamic_ = on;
    tint_art_ = 0;
    tint_shown_ = false;
    tint_to_ = roles(scheme_, black_);
    tint_land();
    title_bump();
    seq_++;
}

void Style::key_refit()
{
    const Roles& col = roles(scheme_, black_);
    for (KeyPick& p : picks_)
        p.roles = p.absent ? col : key_fit(p.lab, scheme_, black_);
    tint_to_ = col;
    for (const KeyPick& p : picks_)
        if (dynamic_ && tint_art_ && p.seen && p.art == tint_art_)
            tint_to_ = p.roles;
    tint_land();
}

void Style::tint_land()
{
    tint_at_ = -1;
    roles_ = tint_to_;
    tm_.key = tint_to_.key;
}

Style::KeyPick& Style::key_pick_of(uint64_t art, const Image* img)
{
    KeyPick* p = &picks_[0];
    for (KeyPick& q : picks_) {
        if (q.seen && q.art == art) {
            q.seen = ++pick_seen_;
            return q;
        }
        if (q.seen < p->seen)
            p = &q;
    }
    int64_t t0 = prof::mono_ns();
    *p = KeyPick{};
    p->art = art;
    p->seen = ++pick_seen_;
    p->absent = !img || !key_pick(*img, p->lab);
    p->roles = p->absent ? roles(scheme_, black_) : key_fit(p->lab, scheme_, black_);
    const Roles& r = p->roles;
    long long us = (long long)((prof::mono_ns() - t0) / 1000);
    if (p->absent)
        log_info("funeos: cover key %016llx absent key %06x %lld us\n", (unsigned long long)art, (unsigned)r.key, us);
    else
        log_info("funeos: cover key %016llx pick %06x key %06x accent %06x lit %06x on key %06x toast %06x track %06x "
                 "seek %06x %.2f %.2f %lld us\n",
                 (unsigned long long)art, (unsigned)key_hex(p->lab), (unsigned)r.key, (unsigned)r.accent,
                 (unsigned)r.on_accent, (unsigned)r.on_key, (unsigned)r.toast_sub, (unsigned)r.track,
                 (unsigned)r.seek_fill, key_contrast(r.seek_fill, r.accent), key_contrast(r.seek_fill, r.dark), us);
    return *p;
}

void Style::key_step(int64_t now, const Now& nw)
{
    if (!dynamic_ || (dark_ && tint_shown_))
        return;
    const Image* img = nullptr;
    uint64_t art = 0;
    bool keep = false;
    if (nw.valid && nw.phone) {
        img = nw.phone_key ? nw.phone_art : nullptr;
        art = img ? nw.phone_key : 0;
    } else if (nw.valid) {
        bool lost = false;
        CoverTile c = first_ ? tiles_.cover(nw.track, np_art_px(), false, img, art) : CoverTile::Wait;
        if (c != CoverTile::Ready)
            c = tiles_.cover(nw.track, std_px(tok::tileL), true, img, art, &lost);
        keep = c == CoverTile::Wait || lost;
        if (c != CoverTile::Ready)
            art = 0;
    }
    if (keep && tint_shown_)
        art = tint_art_;
    const Roles& to = art && art == tint_art_ && tint_shown_ ? tint_to_
                      : art                                  ? key_pick_of(art, img).roles
                                                             : roles(scheme_, black_);
    if (!tint_shown_ || art != tint_art_) {
        bool fade = tint_shown_ && !waking(now);
        tint_from_ = tint_to_.key;
        tint_to_ = to;
        tint_art_ = art;
        tint_at_ = fade && tint_from_ != tint_to_.key ? now : -1;
        tint_shown_ = true;
        title_bump();
        cols_tint();
        for (int s = 0; s < 2; s++)
            if (search_side(sides_[s]))
                bump(pl_[s], find_ink(sides_[s]));
        seq_++;
    }
    if (tint_at_ < 0 || now - tint_at_ >= kKeyFadeMs) {
        tint_at_ = -1;
        roles_ = tint_to_;
        return;
    }
    fx p = curve(Curve::Soft, fx_div(fx_int((int)(now - tint_at_)), fx_int(kKeyFadeMs)));
    roles_ = key_roles(scheme_, black_, key_mix(tint_from_, tint_to_.key, p));
    roles_.accent = tint_to_.accent;
    roles_.on_accent = tint_to_.on_accent;
    roles_.on_key = tint_to_.on_key;
    roles_.toast_sub = tint_to_.toast_sub;
    roles_.track = tint_to_.track;
    roles_.seek_fill = tint_to_.seek_fill;
    seq_++;
}

void Style::title_bump(int only)
{
    for (int s = 0; s < 2; s++) {
        const Side& sd = sides_[s];
        bool artist = artist_side(sd);
        if (sd.screen < 0 || (!text_list(sd) && !artist) || (only >= 0 && s != only))
            continue;
        Item it;
        Pl& rows = pl_[pl_of((uint16_t)(kStyL0 + s))];
        int lo = 0, hi = 0;
        rows_ahead(sd, first_row(sd), lo, hi);
        for (int row = lo; row < hi; row++)
            if (list_item(sd, row, it) &&
                (it.tracked || artist ? it.track == shown_.track || it.track == book_mark(sd)
                                      : set_page(sd) && it.marked))
                if (Rect s = row_slot(sd, row); !s.empty())
                    bump(rows, s);
    }
}

void Style::rush_step(int64_t now)
{
    if (rush_at_ < 0)
        return;
    if (!busy()) {
        rush_at_ = -1;
        return;
    }
    int64_t gone = now - std::exchange(rush_at_, now), end = sw_.on ? sw_.end : move_.end;
    bool runs = running() && move_.kind != Kind::In && move_.kind != Kind::Out && !sw_.hold &&
                (!sw_.on || sw_.at >= 0);
    if (!runs || gone <= 0 || now >= end)
        return;
    int64_t by = std::min(gone * kRush, end - now);
    move_.at -= by;
    move_.end -= by;
    if (sw_.on) {
        sw_.at -= by;
        sw_.end -= by;
    }
    seq_++;
}

void Style::prepare_cut(int64_t now)
{
    haste_ = true;
    prepare(now);
    haste_ = false;
    for (uint16_t id : {(uint16_t)(kStyP0 + front_), (uint16_t)(kStyL0 + front_)}) {
        Pl& p = pl_[pl_of(id)];
        p.keyed = p.ver;
        p.whole = p.whole == p.ver ? p.whole : 0;
    }
}

void Style::prepare(int64_t now)
{
    if (!on())
        return;
    frame_now_ = now;
    rush_step(now);
    if (!digits_ && (!digits_failed_ || fonts_.plain_rev() != digits_rev_) && !fonts_.owes())
        write_digits();
    if (!letters_ && (!letters_failed_ || fonts_.plain_rev() != letters_rev_) && !fonts_.owes())
        write_letters();
    if (!words_ && (!words_failed_ || fonts_.plain_rev() != words_rev_) && !fonts_.owes())
        write_words();
    if (!home_words_ && (!home_words_failed_ || fonts_.plain_rev() != home_words_rev_) && !fonts_.owes())
        write_home_words();
    if (!pulls_ && (!pulls_failed_ || fonts_.plain_rev() != pulls_rev_) && !fonts_.owes())
        write_pull();
    if (pl_owed_ && !fonts_.owes()) {
        uint32_t owed = std::exchange(pl_owed_, 0u), again = 0;
        for (uint16_t id = kStyP0; id <= kStyD; id++) {
            int i = pl_of(id);
            bool rows = id == kStyT && (lyric_lates() || std::any_of(std::begin(t_area_), std::end(t_area_),
                                                                     [](const TArea& a) { return !a.late.empty(); }));
            if (i < 0 || !(owed & (1u << i)) || (pl_[i].late.empty() && !rows))
                continue;
            if (id != kStyD && !whole_(id, pl_[i].ver)) {
                pl_owed_ |= 1u << i;
                continue;
            }
            if (rows) {
                t_flush(&TArea::late);
                lyric_again();
            } else {
                bump(pl_[i], std::exchange(pl_[i].late, Rect{}));
            }
            again |= 1u << i;
        }
        if (again)
            log_info("funeos: style rebump owed layers %x\n", (unsigned)again);
    }
    bool answer = answering(now) || runs(turn_at_, now, ms_of(tok::rail_answerMs)) ||
                  runs(veil_at_, now, ms_of(tok::rail_panelMs)) || runs(mark_at_, now, ms_of(tok::rail_pageMs)) ||
                  press_moving(now);
    if (answered_ && !answer)
        seq_++;
    answered_ = answer;
    line_hold(now);
    if (line_fade_ >= 0 && now >= line_fade_ + ms_of(tok::rail_answerMs))
        line_at_ = line_fade_ = -1;
    if (running() && now >= move_.end && move_.kind != Kind::Out)
        land(now);
    lock_step(now);
    if (sw_.on && sw_.goal < 0 && sw_.at >= 0 && now >= sw_.end) {
        sw_ = SwipeRun{};
        seq_++;
    }
    fold_land(now);
    quest_step(now);
    view_step(now);
    kb_step(now);
    col_step(now);
    curve_step(now);
    set_step(now);
    if (rd_.on && rd_.pull.at >= 0) {
        rd_.y = bar_now(rd_.pull, now);
        seq_++;
    }
    if (line_fade_ >= 0 && held_left() >= px_of(tok::rail_x0))
        line_at_ = line_fade_ = -1;
    int band = seek_step(now);
    if (tm_.at >= 0 && now >= tm_.end) {
        track_land(now);
        seq_++;
    }
    bool same = same_lib(found_, lib_, {sides_[front_].screen, (int)dest().screen,
                                        busy() ? sides_[move_.to].screen : -1});
    if (!same && fold_.on && drawn_ && !busy())
        fold_close(now);
    if (found_.snap != lib_.snap && drawn_)
        menu_out(now);
    bool lib_waits = ((wipes() && running()) || list_runs() || fold_closing() || (pr_.ask && !quest_wants())) && !same;
    if (lib_waits && list_runs())
        rush(now);
    if (same && found_.lists != lib_.lists && !busy()) {
        found_.lists = lib_.lists;
        refind(now);
    }
    if (!lib_waits && !same) {
        list_cancel();
        if (move_.kind != Kind::In)
            land(now);
        cover(front_);
        found_ = lib_;
        refind(now);
        list_ask(now);
    }
    const Side& f = sides_[front_];
    bool keep = !f.waits && f.screen == (int)dest().screen && f.key == dest().key;
    pos64 place = f.scroll;
    lyric_wait(now);
    lyric_quit(now);
    queue_step(now);
    int ks = busy() ? move_.to : front_;
    bool listed = !lib_waits && key(ks, dest());
    if (listed && move_.kind == Kind::Rows && move_.at < 0 && !(queue_side(f) ? queue_plan() : list_plan())) {
        list_cancel();
        ks = front_;
        listed = key(ks, dest());
    }
    listed = find_take(ks) || listed;
    if (listed && ks == front_ && !busy())
        scroll_to_front(keep && f.scroll == place);
    if (listed && ks == front_ && side_warm(now))
        narrow_drop();
    else if (listed && ks == front_ && narrow_ >= 0)
        narrow_key(sides_[narrow_].narrow);
    sign_step(now);
    Pl& page = pl_[front_];
    Pl& rows = pl_[pl_of((uint16_t)(kStyL0 + front_))];
    Pl& hero = pl_[pl_of(kStyText2)];
    Pl& np = pl_[pl_of(kStyT)];
    bool tapped = prov_on_;
    if (prov_on_ && now_.valid && (now_.track == prov_.track || now_.track != prov_from_)) {
        prov_cut_ = prov_cut_ || now_.track != prov_.track;
        prov_on_ = false;
    }
    const Now& nw = prov_on_ ? prov_ : now_;
    uint32_t track = nw.valid ? nw.track : kNone, album = nw.valid ? nw.album : kNone;
    uint64_t phone_song = nw.valid ? nw.phone_song : 0;
    auto place_of_now = [&] {
        int64_t at = std::max<int64_t>(0, nw.pos_ms + (nw.playing && !nw.seek ? (now - nw.at) * nw.speed / 100 : 0));
        if (rd_.on)
            at = drag_ms(rd_.y);
        return nw.dur_ms > 0 ? std::min(at, nw.dur_ms) : at;
    };
    bool told = false, turned = std::exchange(ring_from_, ctl_feed_.row) != ctl_feed_.row || track != shown_.track;
    if (!hero_due_.empty() && hero_shown() && !lyric_rests()) {
        bump(hero, std::exchange(hero_due_, Rect{}));
        wt_.text = hero.ver;
    }
    if (track != shown_.track || phone_song != shown_.phone_song) {
        Screen top = stack_.back().screen;
        bool skip = !(tapped && track == prov_.track) && !prov_cut_;
        bool lined = f.screen == (int)Screen::Home || f.screen == (int)Screen::Np || lyric_side(f);
        bool here = drawn_ && ((busy() && lined) || top == Screen::Home || top == Screen::Np || top == Screen::Lyrics);
        if (primed_ && skip && (here || lock_still())) {
            static_assert(kNpSlots == 3, "the pending slot is the one neither from nor to");
            int to = tm_.at >= 0 ? 3 - tm_.from - tm_.to : tm_.to >= 0 ? tm_.to : (line_slot_ + 1) % kNpSlots;
            if (tm_.to < 0 && rv_.to >= 0)
                to = 3 - line_slot_ - rv_.to;
            bool fits = tm_.to < 0 && rv_.to < 0 && next_.slot >= 0 && !nw.phone &&
                        same_drawn(slots_[next_.slot].now, nw);
            int todo = fits ? kSlotAll & ~next_.done : kSlotAll;
            to = fits ? next_.slot : to;
            if (fits) {
                slots_[to].now = nw;
                slots_[to].card = card_;
            } else {
                slots_[to] = Slot{nw, card_, nw.valid ? place_of_now() / 1000 : -1};
            }
            if (next_.slot == to)
                next_ = NextSlot{};
            log_info("funeos: style next slot %d fits %d, to paint %d\n", to, (int)fits, todo);
            lyric_yield();
            slot_ask(to, todo, now);
            told = true;
            if (tm_.at >= 0) {
                tm_.next = to;
                log_info("funeos: style move track next %d at %lld\n", to, (long long)now);
            } else if (rv_.to >= 0) {
                rv_.next = to;
                rows_hurry(now);
                log_info("funeos: style move track waits for the rows at %lld\n", (long long)now);
            } else {
                track_ask(to, now);
            }
            if (rd_.on && tm_.to >= 0) {
                tm_.fill0 = drag_top(now);
                rd_ = RailDrag{};
                drag_.reset();
                log_info("funeos: style seek drag ended by a track change at %lld\n", (long long)now);
            } else if (rd_.on) {
                drag_stop(now, false);
            }
        } else {
            tm_.next = -1;
            rv_.next = -1;
            rows_land(now);
            drag_stop(now, false);
            track_land(now);
            if (home_hold_.slot == line_slot_) {
                int spare = (line_slot_ + 1) % kNpSlots;
                slots_[spare] = Slot{nw, card_, nw.valid ? place_of_now() / 1000 : -1};
                next_ = next_.slot == spare ? NextSlot{} : next_;
                slot_mark(spare, kSlotAll);
                line_slot_ = spare;
            }
        }
        if (!lined)
            title_bump(front_);
        shown_.track = track;
        shown_.phone_song = phone_song;
        shared_gen_++;
        if (!lined)
            title_bump(front_);
        narrow_bump();
    }
    prov_cut_ = false;
    key_step(now, quiet(now) && tm_.to >= 0 ? slots_[line_slot_].now : nw);
    bool ringed = album != shown_.album;
    shown_.album = album;
    const Side& fs = sides_[front_];
    auto rings = [&](const Side& sd) { return !queue_side(sd) && (queue_list(sd) ? turned : ringed); };
    bool mark = rings(fs) && primed_ && drawn_ && !busy() && fs.screen >= 0 && art_list(fs);
    if (mark) {
        mark_rings_ = fs.rings;
        mark_ring_ = fs.ring_box;
        mark_row_ = fs.ring_row;
        mark_top_ = mark_rings_ ? top_of(fs, mark_row_) : 0;
    }
    for (int s = 0; s < 2; s++) {
        Side& sd = sides_[s];
        if (sd.screen < 0 || !(rings(sd) || (listed && s == ks)))
            continue;
        int was = sd.rings;
        Rect box = sd.ring_box;
        ring_find(sd);
        if (sd.rings != was || (sd.rings && !same_rect(sd.ring_box, box)))
            seq_++;
    }
    if (mark)
        mark_at_ = mark_rings_ || fs.rings ? now : -1;
    if (!same_status(shown_.status, status_)) {
        shown_.status = status_;
        shared_gen_++;
        bump(page, {0, 0, px_of(tok::rail_x0), px_of(tok::rail_statusH)});
        if (int k = lyric_kept(); k >= 0)
            bump(pl_[k], {0, 0, px_of(tok::rail_x0), px_of(tok::rail_statusH)});
    }
    bool homes = busy() && (move_.kind != Kind::In || running()) &&
                 (sides_[move_.from].screen == (int)Screen::Home || sides_[move_.to].screen == (int)Screen::Home);
    if (!busy() && sides_[front_].screen == (int)Screen::Home)
        home_src_ = HomeArt{};
    if (songs_gen_ != lib_gen_ && !rm_.on && !pm_.on) {
        songs_gen_ = lib_gen_;
        bool same = shown_.home.songs == home_.songs && shown_.home.pins == home_.pins;
        shown_.home.songs = home_.songs;
        shown_.home.pins = home_.pins;
        if (!same) {
            seq_++;
            home_owe();
        }
    }
    if (!homes) {
        bool live = primed_ && drawn_ && !busy() && sides_[front_].screen == (int)Screen::Home &&
                    stack_.back().screen == Screen::Home;
        bool rows = shown_.home.lists != home_.lists || shown_.home.books != home_.books ||
                    shown_.home.radio != home_.radio;
        if (shown_.home.music != home_.music || rows) {
            shared_gen_++;
            bump(page, kScreen);
        }
        if (shown_.home.music != home_.music)
            shown_.home.music = home_.music;
        shown_.home.lists = home_.lists;
        shown_.home.books = home_.books;
        shown_.home.radio = home_.radio;
        if (rows)
            home_owe();
        if (!rm_.on && shown_.home.songs == home_.songs) {
            shown_.home.songs = home_.songs;
        } else if (!rm_.on && !pr_.on && (!pm_.on || recent_linked())) {
            if (live) {
                recent_ask(now);
            } else {
                shown_.home.songs = home_.songs;
                home_owe();
            }
        }
        if (pm_.on && pm_.frozen < 0 && !(pm_.want == home_.pins)) {
            pins_join();
        } else if (!pm_.on && !(shown_.home.pins == home_.pins)) {
            if (live && pins_calm()) {
                pins_ask(now);
            } else if (!live) {
                shown_.home.pins = home_.pins;
                home_owe();
            }
        }
    }
    bool lines = !same_lines(shown_.now, nw);
    bool name = shown_.now.phone != nw.phone || shown_.now.phone_key != nw.phone_key ||
                shown_.now.phone_name != nw.phone_name;
    bool sets = !same_rows(shown_.now, nw), moves = sets && rows_moved(shown_.now, nw);
    bool np_up = sides_[front_].screen == (int)Screen::Np, calm = tm_.to < 0 && rv_.to < 0;
    bool held = moves && ((tm_.at >= 0 && tm_.next < 0) || rv_.at >= 0 || (np_up && calm && (busy() || rd_.on)));
    if (moves && rv_.at >= 0)
        rows_hurry(now);
    auto keep_rows = [](Now& to, const Now& from) {
        std::copy(std::begin(from.ahead), std::end(from.ahead), std::begin(to.ahead));
        to.next_n = from.next_n;
        to.heard_n = from.heard_n;
        to.next_end = from.next_end;
        to.next_timed = from.next_timed;
        to.count = from.count;
    };
    if (moves && !held && !lines && !name && np_up && calm && primed_ && drawn_) {
        shown_.now = nw;
        rows_ask(nw, now);
    } else if (lines || name || (sets && !held)) {
        Now in = nw, seen = nw;
        if (held) {
            keep_rows(in, slots_[newest()].now);
            keep_rows(seen, shown_.now);
        }
        shown_.now = seen;
        slots_[newest()].now = in;
        slots_[newest()].boxes[0] = slots_[newest()].boxes[1] = Boxes{};
        if (!told && (lines || (name && !nw.valid)))
            hero_mark(hero_slot(newest()));
        if (name) {
            shared_gen_++;
            bump(rows, text_slot(0));
        }
        if (!told)
            t_bump(newest(), np_words(newest()));
        if (!told && sets && !held)
            bump_set(newest());
        narrow_bump();
    }
    sides_[front_].shared = shared_gen_;
    if (int k = lyric_kept(); k >= 0)
        sides_[k].shared = shared_gen_;
    if (bool none = nothing(slots_[newest()]); none != nothing_) {
        nothing_ = none;
        slots_[newest()].boxes[0] = slots_[newest()].boxes[1] = Boxes{};
        t_bump(newest(), np_words(newest()));
        seq_++;
    }
    if (!same_card(shown_.card, card_)) {
        if (shown_.card.picture != card_.picture) {
            for (int i = kCellNp; i < kCellAlbum; i++)
                if (cells_[i].card)
                    cells_[i] = Cell{};
            tiles_.cover_unfail();
        }
        shown_.card = card_;
        slots_[newest()].card = card_;
        slots_[newest()].boxes[0] = slots_[newest()].boxes[1] = Boxes{};
        if (!nw.valid) {
            hero_mark(hero_slot(newest()));
            t_bump(newest(), np_words(newest()));
        }
    }
    if (rd_.on && nw.seek)
        drag_stop(now, false);
    if (rd_.hold >= 0 && (!menu_up(now) || menu_g(now) >= kOne))
        rd_.hold = -1;
    int64_t at = place_of_now(), second = nw.valid ? at / 1000 : -1;
    if (int64_t stood = slots_[newest()].second; dark_ && nw.valid && stood >= 0)
        second = stood;
    seek_note(nw, at, now);
    bool live = rv_.to >= 0 && rv_.next < 0;
    if (second != shown_.second || second != slots_[newest()].second) {
        Rect s = hero_slot(newest());
        shown_.second = second;
        if (std::exchange(slots_[newest()].second, second) != second && late_.slot != newest()) {
            Rect times{s.x0, s.y0 + kTimesTop, s.x1, s.y1};
            if (lyric_rests())
                hero_due_ = hero_due_.empty() ? times : hero_due_.unite(times);
            else if (calm_at_ >= 0 && !busy() && tm_.to < 0 && rv_.to < 0)
                bump(hero, times);
            else
                hero_mark(times);
            bump_times(newest());
        }
        if (narrow_ >= 0 && sides_[narrow_].screen == (int)Screen::Home) {
            int top = px_of(tok::rail_homeCoverY);
            bump(pl_[pl_of((uint16_t)(kStyL0 + narrow_))],
                 {side_x(sides_[narrow_], px_of(tok::rail_homeTextX)), top + kTimesTop, edge_of(sides_[narrow_]),
                  top + kHeroSlotH});
        }
    }
    if (live && slots_[line_slot_].second != second) {
        slots_[line_slot_].second = second;
        bump_times(line_slot_);
    }
    int64_t pos = nw.valid && nw.dur_ms > 0 ? at : 0, len = nw.valid && nw.dur_ms > 0 ? nw.dur_ms : 0;
    bool moved = fill_px(pos, len, kHomeSpan) != fill_px(shown_.pos, shown_.len, kHomeSpan) ||
                 fill_px(pos, len, kPortraitH) != fill_px(shown_.pos, shown_.len, kPortraitH) || band != sb_.px;
    sb_.px = band;
    if (want_ >= 0 && (!nw.valid || nw.playing == (want_ == 1) || now >= want_to_))
        play_drop();
    bool playing = quiet(now) && primed_ ? shown_.playing : want_ >= 0 ? want_ == 1 : nw.playing;
    if (moved || playing != shown_.playing)
        seq_++;
    bool turn = primed_ && up_ && playing != shown_.playing;
    if (playing != shown_.playing) {
        turn_from_ = turn_dy(now);
        turn_at_ = turn ? now - kFirstMs : -1;
    }
    int veil_to = nw.valid && !playing ? fx_round(fx_mul(fx_int(256), tok::rail_veilA)) : 0;
    if (veil_to != veil_to_) {
        veil_from_ = veil(now);
        veil_at_ = turn ? now - kFirstMs : -1;
        veil_to_ = veil_to;
    }
    primed_ = true;
    shown_.pos = pos;
    shown_.len = len;
    slots_[newest()].pos = pos;
    slots_[newest()].len = len;
    if (live) {
        slots_[line_slot_].pos = pos;
        slots_[line_slot_].len = len;
    }
    shown_.playing = playing;
    wait_step(nw, now);
    for (uint16_t id = kStyP0; id <= kStyD; id++)
        whole_read(id);
    lyric_whole(now);
    if (lit_at_ >= 0 && posted_) {
        auto fresh = [&](uint16_t id) { return pl_[pl_of(id)].whole == pl_[pl_of(id)].ver; };
        if (fresh((uint16_t)(kStyP0 + front_)) && fresh((uint16_t)(kStyL0 + front_)) && fresh(kStyT) &&
            fresh(kStyText2) && (!lk_.on || fresh(kStyD))) {
            lit_at_ = -1;
            seq_++;
        }
    }
    Side& fr = sides_[front_];
    if (home_lim_ && (fr.screen != (int)Screen::Home || !drawn_)) {
        home_lim_ = false;
        if (fr.screen == (int)Screen::Home && !busy())
            scroll_to_front(true);
    }
    if (home_lim_ && !busy() && !rm_.on && !pm_.on && !down_ && whole_((uint16_t)(kStyP0 + front_), pl_[front_].ver)) {
        home_lim_ = false;
        if (pos64 lim = limit_of(fr); lim != scroll_.base()) {
            scroll_.recede(lim, now);
            log_info("funeos: style scroll recede at %lld from %lld limit %lld\n", (long long)now,
                     (long long)scroll_.pos(), (long long)lim);
        }
    }
    scrub_step(now);
    if (!busy() && scroll_.moving()) {
        scroll_.step(now);
        if (!scroll_.moving())
            log_info("funeos: style scroll rest %lld limit %lld\n", (long long)scroll_.pos(),
                     (long long)scroll_.limit());
    }
    if (std::exchange(text_left_, false) && !busy() && fr.scroll == scroll_.pos() && !scroll_.moving()) {
        text_left_ = rows.whole < rows.ver || (scrub_on_ && hero.whole < scrub_ver_);
        seq_ += !text_left_;
    }
    if (!busy() && lyric_side(fr) && fr.scroll != scroll_.pos()) {
        fr.scroll = scroll_.pos();
        seq_++;
    }
    if (!busy() && fr.scroll != scroll_.pos()) {
        int dy = px64(fr.scroll) - px64(scroll_.pos());
        fr.scroll = scroll_.pos();
        seq_++;
        if (queue_side(fr))
            queue_fill();
        int first = first_row(fr), end = rows_shown(fr);
        bool art = art_list(fr);
        if (first != fr.win && fr.keyed) {
            ring_keys(front_, false);
        } else if (first != fr.win) {
            int lo = 0, hi = 0, was_lo = 0, was_hi = 0;
            rows_ahead(fr, first, lo, hi);
            rows_got(fr, was_lo, was_hi);
            bool near = first >= was_lo && end <= was_hi;
            if (sweeps()) {
                lo = near ? std::max(lo, was_lo) : first;
                hi = near ? std::min(hi, was_hi) : end;
            }
            rows_take(front_, first, lo, hi);
            if (sweeps())
                scrub_rows_ = rows.ver;
        }
        if (first != fr.win || end != fr.end) {
            fr.win = first;
            fr.end = end;
            ring_find(fr);
            if (art)
                cells_for(front_);
        } else {
            fr.ring_box.y0 += dy;
            fr.ring_box.y1 += dy;
            for (int i = 0; i < fr.rings; i++) {
                fr.ring[i].y0 += dy;
                fr.ring[i].y1 += dy;
            }
        }
    }
    find_step(now);
    if (!busy() && fm_.at != -2 && find_bare(fr))
        cells_for(front_);
    if (rows_short(fr) && (fm_.at == -1 || (fm_.at >= 0 && !find_keys())) && !busy() && rows.whole == rows.ver) {
        int lo = 0, hi = 0;
        rows_ahead(fr, fr.win, lo, hi);
        rows_take(front_, fr.win, lo, hi);
    }
    if (!drawn_ || busy() || fold_.on || pr_.on) {
        rest_at_ = -1;
    } else if (rest_at_ < 0) {
        rest_at_ = now;
        bar_t_ = -1;
        idle_start(now);
    }
    idle_step(now);
    late_step(now);
    Screen top = stack_.back().screen;
    bool rests = drawn_ ? top == Screen::Home || top == Screen::Np || top == Screen::Lyrics : lock_still();
    if (tm_.to >= 0 && tm_.at < 0 && !busy() && (!rests || !posted_))
        track_land(now);
    bool folds = drawn_ && top == Screen::Np && fold_side(front_);
    if (tm_.to >= 0 && tm_.at < 0 && !busy() && folds)
        fold_close(now);
    if (tm_.to >= 0 && tm_.at < 0 && !busy() && !menu_up(now) && rv_.to < 0 && !folds) {
        bool on_np = drawn_ && top == Screen::Np;
        uint16_t id = on_np ? kStyT : kStyText2, lid = (uint16_t)(kStyL0 + front_);
        uint32_t v = pl_[pl_of(id)].ver;
        const Now& tn = slots_[tm_.to].now;
        int cell = -1, row_cell = -1;
        bool lw = !on_np ? !pr_.on || whole_(kStyT, pl_[pl_of(kStyT)].ver)
                         : !np_side(sides_[front_]) || whole_(lid, pl_[pl_of(lid)].ver);
        bool whole = late_.slot != tm_.to && whole_(id, v) && whole_(kStyArt, art_gen_) && lw;
        bool ready = !on_np || next_ready(tn, row_cell);
        int rc = -1, song = on_np ? kCellNp : kCellHero;
        bool recent = !rm_.on || !rm_.linked || rm_.fade || recent_ready(rm_.to, rc);
        bool art = cover_ready(song, on_np ? kCellHero : kCellAlbum, tn.valid && !tn.phone ? tn.track : kNone, true,
                               cell);
        art = recent && ready && (art || cover_none(cell, on_np));
        if (whole && !art) {
            tm_.held = cell;
            tm_.held_row = row_cell;
        }
        const bool copied = art_copied(tm_.asked);
        if (whole && (art || waited(tm_.asked)) && copied && lyric_even(now)) {
            if (tm_.held > -2 && log_frames_on())
                log_info("funeos: style move track waited %lld for cell %d id %u, row cell %d id %u, shown %d\n",
                         (long long)(now - tm_.asked), tm_.held, tm_.held < 0 ? kNone : cells_[tm_.held].id,
                         tm_.held_row, tm_.held_row < 0 ? kNone : cells_[tm_.held_row].id, (int)art);
            const Now& fn = slots_[tm_.from].now;
            int na = set_rows(fn), nb = set_rows(tn), shift = 0;
            int seen = pull_due() ? kNextRows : kNextRest;
            int pressed = on_np && press_.next && press_.carry ? press_.row : -1;
            for (int k = 0; k < kNextRows; k++)
                if (row_song(fn, k) && tn.valid && fn.ahead[k].track == tn.track && (!shift || k == pressed))
                    shift = k + 1;
            if (!shift && row_song(tn, 0) && fn.valid && tn.ahead[0].track == fn.track)
                shift = -1;
            tm_.shift = on_np ? shift : 0;
            for (int j = 0; tm_.shift && j < kNextRows; j++)
                if (int p = j + shift; p >= 0 && p < kNextRows && (p < na || j < nb) &&
                                       !(p < na && j < nb && same_row(fn, p, tn, j)))
                    tm_.late |= 1u << j;
            if (Count c = counting(now); c.a >= 0)
                slots_[tm_.from].second = count_at(c.second, slots_[c.b].second, c.p);
            sk_.at = -1;
            tm_.at = now;
            tm_.key = tint_to_.key;
            LinePart was[kLineRoles], is[kLineRoles];
            LineWipe wipe[kLineRoles];
            if (!tm_.shift)
                rows_plan(fn, tn, std::min(std::max(na, nb), seen));
            int queue = on_np && !tm_.shift ? ms_of(tok::rail_swapGap) + rp_.end : 0;
            int card = pr_.on ? (kLineRoles - 1) * ms_of(tok::rail_swapGap) + ms_of(tok::rail_wipeMs) : 0;
            tm_.end = now + std::max({ms_of(tok::rail_pageMs) + ms_of(tok::rail_stripLag), queue, card,
                                      line_wipes(on_np, was, is, wipe)});
            for (int j = 0; j < seen; j++)
                if (row_late(j))
                    tm_.end = std::max(tm_.end, now + late_at(j) + ms_of(tok::rail_pageMs));
            if (np_pressed())
                press_paint();
            seq_++;
            log_info("funeos: style move track %d to %d asked %lld at %lld end %lld rows %d late %x\n", tm_.from,
                     tm_.to, (long long)tm_.asked, (long long)tm_.at, (long long)tm_.end, tm_.shift,
                     (unsigned)tm_.late);
        } else if (!tm_.said && now - tm_.asked > kMoveWaitMs) {
            tm_.said = true;
            if (whole)
                log_info("funeos: style move %s waits %lld for cell %d id %u, written %d art %d owed %d pending %d, "
                         "row cell %d id %u\n",
                         "track", (long long)(now - tm_.asked), cell, cell < 0 ? kNone : cells_[cell].id, cell >= 0,
                         cell >= 0 && cells_[cell].art, (int)art_owed_, (int)tiles_.visible_pending(), row_cell,
                         row_cell < 0 ? kNone : cells_[row_cell].id);
            else
                log_info("funeos: style move %s waits %lld for %u %u\n", "track", (long long)(now - tm_.asked),
                         (unsigned)(lw ? id : lid), (unsigned)(lw ? v : pl_[pl_of(lid)].ver));
        }
    }
    rows_step(now);
    next_step(now);
    queue_tiles();
    int to = busy() ? move_.to : front_;
    auto shows = [&](Screen s) { return sides_[front_].screen == (int)s || sides_[to].screen == (int)s; };
    const Now& cn = tm_.at >= 0 ? slots_[tm_.to].now : nw;
    bool card = !cn.valid && !card_.picture.empty();
    uint32_t ids[kNpCells] = {cn.valid ? cn.track : kNone, cn.valid ? cn.next : kNone, cn.valid ? cn.prev : kNone};
    bool hero_card = card && (lk_.on || shows(Screen::Home));
    const Side& qs = queue_side(sides_[front_]) ? sides_[front_] : sides_[to];
    cell_roles(kCellHero, hero_cell_, ids, cn.phone, cn.phone_key, hero_card,
               home_hold_.cell >= 0 ? home_hold_.cell
               : tm_.to >= 0        ? tm_.hero_from
               : queue_side(qs)     ? hero_cell(qs)
                                    : -1,
               false);
    bool flies = move_.pic || (busy() && sides_[move_.to].screen == (int)Screen::Np);
    face_sync();
    face_cell();
    if (!cn.valid && nine_on() && nine_rect(np_art(), 1).empty())
        ids[0] = lone_track();
    if (shows(Screen::Np))
        cell_roles(kCellNp, np_cell_, ids, cn.phone, cn.phone_key, card, tm_.to >= 0 ? tm_.np_from : -1, flies);
    else if (queue_keeps())
        cell_roles(kCellNp, np_cell_, ids, false, 0, false, -1, true);
    recent_step(now);
    pins_step(now);
    heard_step();
    dev_step(now);
    recent_cells();
    next_cells();
    const Side& al = sides_[to].screen == (int)Screen::Album || sides_[to].screen == (int)Screen::Playlist
                         ? sides_[to]
                         : sides_[front_];
    if (al.screen == (int)Screen::Album)
        want(kCellAlbum, al.item, false);
    else if (al.screen == (int)Screen::Playlist)
        want(kCellAlbum,
             al.lib.snap && al.lib.lists && al.item < al.lib.lists->lists.size()
                 ? list_album(*al.lib.snap, al.lib.lists->lists[al.item])
                 : kNone,
             false);
    if (art_list(sides_[ks]) && (listed || (ks != front_ && cells_lent_)))
        cells_for(ks);
    cells_lent_ = cells_lent_ && ks == front_;
    photos_step();
    pick_cells();
    art_lags_ = !whole_(kStyArt, art_gen_);
    if (!art_lags_)
        art_whole_ = art_gen_;
    if (small_.sharp && art_whole_ >= small_.sharp) {
        cells_[small_.cell].ver = small_.sharp;
        small_ = {};
        art_owed_ = true;
        seq_++;
    }
    if (!art_lags_ && std::exchange(art_left_, false))
        seq_++;
    write_cells();
    lyric_step(now);
    glass_step(now);
    swipe_step(nw, now);
    if (busy() && !sw_.on && move_.at < 0 && (move_.cut || sg_.phase == Veil::None)) {
        if (move_.asked < 0)
            move_.asked = now;
        if (!drawn_) {
            move_.kind = Kind::None;
            move_.cut = true;
        }
        uint16_t id = 0;
        uint32_t v = 0;
        int cell = -1;
        bool whole = side_whole(move_.to, id, v);
        if (move_.face && move_.pic)
            move_.dst = face_box(sides_[move_.to]);
        if (whole && move_.kind == Kind::Push && lyric_pair())
            queue_head();
        else if (whole && move_.kind == Kind::Push)
            word_find();
        if (!quest_wants())
            pull_close(now);
        bool clear = !pr_.on || (move_.cut && pr_.ask && !pr_.bye);
        const bool hasty = haste_ && move_.cut;
        const bool copied = hasty || art_copied(move_.asked);
        bool lines = hasty || !whole || !lyric_side(sides_[move_.to]) || lyric_ready();
        seq_ += !lines;
        bool go = clear && lines && (hasty || (whole && grow_ready(nw, cell) && copied));
        if (move_.kind == Kind::In && !go)
            in_by_ = whole ? "cover " + std::to_string(cell) : "layer " + std::to_string(id);
        if (go) {
            if (move_.cut) {
                land(now);
            } else {
                move_.rest = move_.src;
                two_covers();
                if (move_.sq && menu_g(now) > 0) {
                    fx k = squeeze_k(now);
                    Rect s = move_.src;
                    int x0 = sq_x(s.x0, k);
                    move_.src = {x0, s.y0, x0 + fx_round(fx_mul(fx_int(s.x1 - s.x0), k)),
                                 s.y0 + fx_round(fx_mul(fx_int(s.y1 - s.y0), k))};
                }
                move_.at = now;
                if (move_.kind == Kind::Rows)
                    queue_ring(now);
                move_.lat = come_lat(now);
                if (move_.pic && dip_.side == move_.from) {
                    move_.dip = dip_q(now);
                    move_.src = dip_map(move_.src, move_.dip);
                }
                dip_end(now);
                if (move_.kind == Kind::Push)
                    press_back(now);
                line_hold(now);
                move_.end = now + (lyric_pair() && move_.kind == Kind::Push ? lyric_in_ms(now) : length(move_.kind));
                seq_++;
                log_info("funeos: style move %s %d to %d asked %lld at %lld end %lld\n", kKindName[(int)move_.kind],
                         sides_[move_.from].screen, sides_[move_.to].screen, (long long)move_.asked,
                         (long long)move_.at, (long long)move_.end);
            }
        } else if (uint32_t by = 1u << (whole ? 0 : id - kStyP0 + 1);
                   !(move_.said & by) && now - move_.asked > kMoveWaitMs) {
            move_.said |= by;
            if (whole)
                log_info("funeos: style move %s waits %lld for cell %d id %u, written %d art %d owed %d pending %d\n",
                         kKindName[(int)move_.kind], (long long)(now - move_.asked), cell,
                         cell < 0 ? kNone : cells_[cell].id, cell >= 0, cell >= 0 && cells_[cell].art, (int)art_owed_,
                         (int)tiles_.visible_pending());
            else
                log_info("funeos: style move %s waits %lld for %u %u\n",
                         move_.cut ? "cut" : kKindName[(int)move_.kind], (long long)(now - move_.asked), (unsigned)id,
                         (unsigned)v);
        }
    }
    dip_step(now);
    press_step(now);
    ctl_step(now);
    fold_step(now);
#if FD_DEVCTL
    mark_step(now);
#endif
    tab_step(now);
    form_step(now);
    menu_step(now);
    pull_step(now);
    vol_step(now);
    cover_late(now);
    if (dark_) {
        tiles_.cover_drop();
        return;
    }
    if (pick_ask())
        return;
    bool on_np = stack_.back().screen == Screen::Np;
    int ask = on_np ? np_cell_[0] : hero_cell_[0];
    if (cells_[ask].card) {
        Cell& c = cells_[ask];
        bool lost = c.lost;
        if (!c.full && tiles_.card_ask(card_.picture, on_np ? kNpSide : kHeroSide)) {
            c.lost = tiles_.card_lost();
            c.failed = c.lost && !tiles_.cover_held();
        } else {
            tiles_.cover_drop();
        }
        if (c.lost != lost)
            seq_++;
        return;
    }
    if (const Side& sd = sides_[busy() ? move_.to : front_]; face_own(sd) && !sd.face_low) {
        Cell& c = cells_[face_cell_];
        if (c.id == kNone || c.full || c.failed || c.bare) {
            tiles_.cover_drop();
            return;
        }
        c.bare = !tiles_.photo_ask(c.photo, kNpSide);
        bool lost = tiles_.photo_slot_lost(c.photo);
        c.failed = lost && !tiles_.cover_held();
        if (bool none = (lost || c.bare) && !c.art && !art_owed_; none != c.lost) {
            c.lost = none;
            seq_++;
        }
        return;
    }
    if (first_ && on_np && cells_[ask].art)
        return;
    int j = 0, asks = flies ? 1 : kNpCells;
    for (; on_np && j < asks; j++) {
        if (np_cell_[j] < 0)
            continue;
        Cell& c = cells_[np_cell_[j]];
        if (c.id == kNone || c.full || c.failed || c.bare || np_cell_[j] == small_.host)
            continue;
        if (!c.src)
            c.src = tiles_.saver_key(c.id);
        if (c.src && j > 0 && !art_calm() && !art_soon(np_cell_[j]) && twin_cell(np_cell_[j]) >= 0) {
            art_holds_ = true;
            tiles_.cover_drop();
            return;
        }
        if (c.src && copy_cell(np_cell_[j]))
            continue;
        if (tiles_.cover_ask(c.id, kNpSide))
            break;
        c.bare = true;
    }
    if (on_np && j < asks) {
        ask = np_cell_[j];
        bool lost = cells_[ask].lost;
        cells_[ask].lost = tiles_.cover_lost(cells_[ask].id);
        cells_[ask].failed = cells_[ask].lost && !tiles_.cover_held();
        if (cells_[ask].lost != lost)
            seq_++;
    } else {
        tiles_.cover_drop();
    }
}

int Style::pl_of(uint16_t id)
{
    if (id >= kStyP0 && id <= kStyT)
        return id - kStyP0;
    return id == kStyText2 ? kPlText2 : id == kStyD ? kPlD : -1;
}

void Style::bump_page()
{
    if (fed(sides_[front_]))
        bump(pl_[front_], kScreen);
}

int Style::band_side() const
{
    for (int k = 0; k < 2 && !running(); k++)
        if (fed(sides_[k]) && sides_[k].page == page_top())
            return k;
    return -1;
}

const BookPlace* Style::book_at(uint32_t album) const
{
    auto b = std::lower_bound(books_.begin(), books_.end(), album,
                              [](const BookPlace& p, uint32_t a) { return p.album < a; });
    return b != books_.end() && b->album == album ? &*b : nullptr;
}

uint32_t Style::book_mark(const Side& sd) const
{
    const BookPlace* b = sd.screen == (int)Screen::Album ? book_at(sd.item) : nullptr;
    return b ? b->track : kNone;
}

bool Style::books_held() const
{
    const Snapshot* s = lib_.snap.get();
    return std::any_of(stack_.begin(), stack_.end(), [s](const Entry& e) {
        return e.screen == Screen::Audiobooks ||
               (e.screen == Screen::Album && s && e.item < s->albums() && s->book_album(e.item));
    });
}

Rect Style::page_box() const { return {kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1}; }

Rect Style::page_text() const
{
    int side = px_of(tok::rail_contentX0);
    return {side, px_of(tok::rail_textTop), px_of(tok::rail_contentX1), kScreen.y1 - side};
}

uint32_t Style::page_ink() const { return roles_.light; }

void Style::set_read(const std::string& word, const std::string& count)
{
    bool named = word != read_word_;
    if (!named && count == read_count_)
        return;
    read_word_ = word;
    read_count_ = count;
    for (int k = 0; k < 2; k++) {
        if (!read_side(sides_[k]))
            continue;
        bump(pl_[k], {kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), px_of(tok::rail_textTop)});
        if (named)
            bump(pl_[pl_of((uint16_t)(kStyL0 + k))], art_slot(kArtSlots));
    }
}

void Style::push_read(int row, bool play, int64_t now)
{
    push_shared(PageId::Read, now);
    if (move_.kind != Kind::Push || move_.from != front_ || stack_.back().page != PageId::Read)
        return;
    const Side& sd = sides_[front_];
    if (sd.screen != (int)Screen::Album)
        return;
    if (row >= 0)
        rise(front_, row);
    else if (play && ctl_h(sd))
        move_.tile = std::clamp(ctl_top(sd) + kCtlH / 2, px_of(tok::rail_statusH), kPortraitH - 1);
}

bool Style::head_at(const Event& e) const
{
    Event p = std_event(e);
    return page_rest() && read_side(sides_[front_]) &&
           hit(p.px_x >> kFxBits, p.px_y >> kFxBits).hit == Hit::Header;
}

uint32_t Style::epub_held() const
{
    for (const Entry& e : stack_)
        if (e.screen == Screen::Album && shelf_album(e.item))
            return e.item;
    return kNone;
}

void Style::set_pages(std::shared_ptr<const TocPages> p)
{
    pages_at_ = std::move(p);
    for (int k = 0; k < 2; k++)
        if (sides_[k].screen == (int)Screen::Album && shelf_album(sides_[k].item))
            bump_rows_ink(k);
}

void Style::set_books(std::vector<BookPlace> b)
{
    if (b == books_)
        return;
    books_ = std::move(b);
    shared_gen_++;
    for (int s = 0; s < 2; s++) {
        Side& sd = sides_[s];
        if (sd.screen != (int)Screen::Audiobooks && sd.screen != (int)Screen::Album)
            continue;
        sd.lines = Boxes{};
        sd.ink_row[0] = sd.ink_row[1] = -1;
        sd.right_ver = 0;
        bump_rows_ink(s);
    }
}

bool Style::bands_owed() const
{
    int k = band_side();
    return k >= 0 && (bands_of_[k].page != sides_[k].page || bands_of_[k].ver != pl_[k].ver);
}

void Style::set_shared(const SharedRows& s)
{
    shared_ = s;
    int k = band_side();
    if (k < 0 || s.page != sides_[k].page)
        return;
    BandRows& b = bands_of_[k];
    b.page = s.page;
    b.n = s.n;
    b.ver = pl_[k].ver;
    std::copy(s.band, s.band + s.n, b.band);
}

void Style::feed_page(PageId id, const SetModel& m)
{
    int slot = page_slot(id);
    SetModel& to = slot < 0 ? set_ : pages_[slot];
    if (m.gen == to.gen)
        return;
    SetModel was = std::move(to);
    to = m;
    wrap_rows(to);
    for (size_t p = 0; p < to.rows.size(); p++)
        for (SetRow& r : to.rows[p]) {
            if (r.pos < 0)
                continue;
            for (size_t i = 0; p < was.rows.size() && i < was.rows[p].size(); i++)
                if (const SetRow& o = was.rows[p][i]; r.key == o.key && r.svc == o.svc)
                    r.base = o.base;
            set_base(r);
        }
    if (id == PageId::Settings) {
        static const std::vector<SetRow> kNoRows;
        const std::vector<SetRow>& old = was.rows.empty() ? kNoRows : was.rows[0];
        set_lay();
        if (set_side(sides_[front_]))
            set_note(old, to.rows[0], frame_now_);
    } else if (const Side& f = sides_[front_];
               page_side(f, id) && f.item < was.rows.size() && f.item < to.rows.size()) {
        set_note(was.rows[f.item], to.rows[f.item], frame_now_);
    }
    seq_ += was.name != to.name || was.fill != to.fill || was.busy != to.busy;
    if (slot >= 0 && was.pivots == to.pivots && was.words == to.words && was.states == to.states &&
        was.title == to.title && was.rows == to.rows) {
        Rect head{kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), px_of(tok::rail_textTop)};
        for (int s = 0; s < 2; s++)
            if ((was.count != to.count || was.counted != to.counted) && page_side(sides_[s], id))
                bump(pl_[s], head);
        return;
    }
    if (set_fold_.page == id)
        set_fold_ = SetFold{};
    const Side& fr = sides_[front_];
    if ((press_.keep || press_.turns || eq_side(fr)) && press_.side == front_ && page_side(fr, id) &&
        fr.item < was.rows.size() && fr.item < to.rows.size()) {
        const std::vector<SetRow>&a = was.rows[fr.item], &b = to.rows[fr.item];
        int at = -1;
        for (size_t i = 0; press_.row >= 0 && press_.row < (int)a.size() && i < b.size(); i++)
            if (b[i].key == a[(size_t)press_.row].key && b[i].svc == a[(size_t)press_.row].svc)
                at = (int)i;
        if (at < 0)
            press_drop();
        else if (at != press_.row) {
            press_.row = press_.painted = at;
            press_.wait = -1;
        }
    }
    bool head = was.pivots != to.pivots || was.words != to.words || was.states != to.states || was.title != to.title ||
                was.count != to.count;
    for (int s = 0; s < 2; s++) {
        Side& sd = sides_[s];
        if (!page_side(sd, id) || (slot >= 0 && sd.item == kNone && !head))
            continue;
        sd.lines = Boxes{};
        sd.ink_row[0] = sd.ink_row[1] = -1;
        sd.right_ver = 0;
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
        if (head || (id != PageId::Settings && !cols_side(sd) && !busy_side(sd)))
            bump_page_ink(s);
        if (sd.keyed && sd.item < was.rows.size()) {
            set_fold_start(s, was.rows[sd.item]);
            continue;
        }
        bump_rows_ink(s);
        ring_keys(s, true);
    }
    if (busy() || !page_side(sides_[front_], id))
        return;
    pos64 at = sides_[front_].scroll;
    scroll_to_front(true);
    if (slot >= 0)
        sheet_fit(at);
}

void Style::sheet_fit(pos64 was)
{
    Side& sd = sides_[front_];
    const std::vector<SetRow>* rows = rows_at(sd);
    if (!rows)
        return;
    int first = -1, last = -1;
    for (int r = 0; r < (int)rows->size(); r++)
        if (int k = (*rows)[(size_t)r].key; k == kRowVerb || k == kRowLine) {
            first = first < 0 ? r : first;
            last = r;
        }
    pos64 over = first > 0 ? std::min(top_of(sd, last + 1) - kScreen.y1, top_of(sd, first - 1) - list_top(sd)) : 0;
    if (over > 0) {
        sd.scroll = std::clamp<pos64>(sd.scroll + (over << kFxBits) * kOne / ppu(), 0, limit_of(sd));
        scroll_.set(sd.scroll);
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
        ring_keys(front_, false);
    }
    if (set_fold_.at == -2)
        set_fold_.from = px64(sd.scroll) - px64(was);
}

bool Style::rows_held(PageId id) const
{
    const Side& sd = sides_[front_];
    bool slides = press_.keep && runs(press_.move, frame_now_, ms_of(tok::rail_answerMs));
    bool turned = press_.turns && press_.lift >= 0;
    bool press = press_.row >= 0 && press_.side == front_ && (!press_.keep || slides) && !turned && sd.item != kNone &&
                 (!eq_side(sd) || sheet_row(sd, press_.row));
    return (set_fold_.at != -1 && set_fold_.page == id) || running() || (page_side(sd, id) && (busy() || press));
}

void Style::keep_press(bool on, int64_t now)
{
    if (press_.row < 0 || press_.out >= 0 || (!on && !press_.keep))
        return;
    press_.keep = press_.carry = on;
    press_.lift = on ? now : -1;
}

void Style::sheet_step(int64_t now)
{
    if (!view_.open || !view_.fold) {
        sheet_ = SheetRun{};
        return;
    }
    const std::vector<SetRow>* rows = rows_at(sides_[front_]);
    if (view_.seq != sheet_.seq || view_.start != sheet_.start) {
        sheet_ = SheetRun{};
        sheet_.seq = view_.seq;
        sheet_.start = view_.start;
    }
    bool list = dev_side(sides_[front_]);
    uint32_t shown = rows || list ? model(sides_[front_]).sheet : 0;
    bool still = set_fold_.at == -1 && !busy() && !(list && devs_move(now));
    if (view_.closing) {
        if (still && !shown && !std::exchange(sheet_.out, true))
            view_out_ = view_.seq;
        return;
    }
    if (still && !sheet_.in && shown == view_.seq && model(sides_[front_]).start == view_.start) {
        sheet_.in = true;
        view_in_ = view_.seq;
        sheet_.timed =
            list || std::any_of(rows->begin(), rows->end(), [](const SetRow& r) { return r.key == kRowVerb; });
        sheet_.due = sheet_.timed && !down_ ? now + ms_of(tok::rail_menuHold) : -1;
        log_info("funeos: style sheet in %u at %lld\n", (unsigned)view_.seq, (long long)now);
    }
    if (sheet_.in && sheet_.due >= 0 && now >= sheet_.due) {
        sheet_.due = -1;
        sheet_late_ = true;
        log_info("funeos: style sheet timer %u at %lld\n", (unsigned)view_.seq, (long long)now);
    }
}

uint64_t row_id(const SetRow& r)
{
    return (1ull << 63) | ((uint64_t)(uint32_t)r.key << 32) | (uint32_t)std::hash<std::string>{}(r.svc);
}

uint64_t Style::id_of(const Side& sd, int row) const
{
    const std::vector<SetRow>* rows = rows_at(sd);
    return rows && row >= 0 && row < (int)rows->size() ? row_id((*rows)[(size_t)row]) : 0;
}

uint64_t Style::row_mark(const Side& sd, int row) const
{
    if (rows_at(sd))
        return id_of(sd, row);
    if (queue_side(sd)) {
        const QueueRow* q = queue_at(sd, row);
        return q ? 5ull << 32 | q->key : 0;
    }
    Item it;
    if (!list_item(sd, row, it))
        return 0;
    uint64_t kind = it.track != kNone ? 1 : it.artist != kNone ? 2 : it.album != kNone ? 3 : 4;
    uint32_t id = kind == 1 ? it.track : kind == 2 ? it.artist : it.album;
    return kind << 32 | (kind == 4 ? (uint32_t)std::hash<std::string>{}(it.title) : id);
}

void Style::down_note(const Side& sd, const Target& t)
{
    down_t_ = t;
    down_hit_ = true;
    down_id_ = t.hit == Hit::Row ? row_mark(sd, t.n) : 0;
    down_dev_ = t.hit == Hit::Device ? devs_[(size_t)dev_at_hit(t.n)].dev.path : std::string();
}

bool Style::down_moved(const Side& sd, const Target& t) const
{
    if (!down_hit_)
        return false;
    if (t.hit == Hit::Device)
        return down_t_.hit != Hit::Device || down_t_.n / kDevTiles != t.n / kDevTiles ||
               (t.n >= kDevTiles && down_t_.n != t.n) ||
               devs_[(size_t)dev_at_hit(t.n)].dev.path != down_dev_;
    if (t.hit == Hit::Nine)
        return down_t_.hit != Hit::Nine || !(t.art == down_t_.art);
    if (t.hit == Hit::Next)
        return down_t_.hit == Hit::Next && t.n == down_t_.n && t.song != down_t_.song;
    if (t.hit != Hit::Row || !down_id_)
        return false;
    return row_mark(sd, down_t_.n) != down_id_ && row_mark(sd, t.n) != down_id_;
}

void Style::cols_relay()
{
    if (set_fold_.page == PageId::Eq || (set_fold_.page == PageId::Bt && set_fold_.item == kRxEqPivot))
        set_fold_ = SetFold{};
    for (int s = 0; s < 2; s++) {
        Side& sd = sides_[s];
        if (!eq_side(sd) || sd.item == kNone)
            continue;
        sd.lines = Boxes{};
        sd.ink_row[0] = sd.ink_row[1] = -1;
        sd.right_ver = 0;
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
        bump_page_ink(s);
        bump_rows_ink(s);
        ring_keys(s, true);
    }
    if (!busy() && eq_side(sides_[front_]))
        scroll_to_front(true);
}

void Style::set_cols(const ColModel& m)
{
    if (m.gen == cols_.gen)
        return;
    int drawn = col_gain(frame_now_), n = (int)m.cols.size();
    ColModel was = std::exchange(cols_, m);
    seq_++;
    if (was.cols.size() != m.cols.size()) {
        col_ = ColRun{};
        cols_relay();
        return;
    }
    int at = m.pick >= 0 ? m.pick : was.pick >= 0 ? was.pick : col_.from;
    if (at >= 0 && at < n && m.cols[(size_t)at].gain10 != was.cols[(size_t)at].gain10) {
        col_.gain0 = drawn;
        col_.move = at == was.pick && !m.drag ? -2 : -1;
    }
    if (m.pick != was.pick) {
        int old = std::exchange(col_.from, was.pick < n ? was.pick : -1);
        col_.back = false;
        col_.at = -2;
        col_.slot = 1 - col_.slot;
        if (m.pick >= 0)
            col_.move = -1;
        if (old >= 0)
            col_bump(old);
        if (m.pick >= 0) {
            col_bump(m.pick);
            bump_slot(col_slot(col_.slot));
            col_.text_ver[col_.slot] = pl_[kPlText2].ver;
        }
    }
    if (m.pick >= 0 && m.pick < n)
        col_text(col_.slot, m.cols[(size_t)m.pick].gain);
    if (col_.from >= 0)
        col_text(1 - col_.slot, m.cols[(size_t)col_.from].gain);
    for (int i = 0; i < n; i++)
        if (m.cols[(size_t)i].freq != was.cols[(size_t)i].freq ||
            (!(m.cols[(size_t)i] == was.cols[(size_t)i]) && !col_drawn(i)))
            col_bump(i);
}

bool Style::curve_drag(const Event& e)
{
    const Side& sd = sides_[front_];
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits, dx = x - cdrag_.x, dy = cdrag_.y - y;
    int most = std::max(std::abs(dx), std::abs(dy));
    bool tile = cdrag_.col >= kCurveTile, was = cdrag_.on;
    if (cdrag_.col < kCurveTile && cdrag_.col >= (int)curve_.bands.size())
        return false;
    if (!was && (tile ? !bar_starts(dy, dx) : most < kSwipeStart))
        return false;
    if (!was) {
        int up = dy * kSwipeStart / most;
        cdrag_.gx -= dx * kSwipeStart / most;
        cdrag_.y -= up;
        dy -= up;
    }
    dev_did(DevDid::Drag, DevZone::Page, frame_now_);
    cdrag_.on = true;
    tap_ok_ = false;
    col_act_ = {cdrag_.col, dy, true, false, !was, 0};
    if (tile)
        return true;
    int x0 = px_of(tok::rail_contentX0), wide = std::max(edge_of(sd) - x0, 1);
    float unit = curve_y(0, frame_now_) - curve_y(1, frame_now_);
    cdrag_.total = std::clamp(cdrag_.total + dy / unit, -40.0f, 40.0f);
    cdrag_.y = y;
    col_act_.u = std::clamp((x + cdrag_.gx - x0) * kCurveUnit / wide, 0, kCurveUnit);
    col_act_.gain10 = (int)std::lround(cdrag_.total * 10);
    return true;
}

Act Style::curve_tap(int n, int px, int py)
{
    if (n < kCurveTile) {
        int dx = px - cu_.tap_x, dy = py - cu_.tap_y;
        bool same = cu_.tap_x >= 0 && dx * dx + dy * dy <= kCurveSame * kCurveSame && curve_.band >= 0;
        cu_.near = same ? cu_.near + 1 : 0;
        cu_.tap_x = px;
        cu_.tap_y = py;
        n = curve_near(sides_[front_], px, py, cu_.near, n == kCurveGraph ? -1 : kCurveReach);
        if (n < 0)
            return Act::None;
    } else {
        cu_.tap_x = -1;
    }
    col_act_ = {n, 0, false, false};
    return Act::Column;
}

void Style::col_text(int slot, const std::string& s)
{
    if (col_.text[slot] == s)
        return;
    col_.text[slot] = s;
    bump_slot(col_slot(slot));
}

void Style::col_bump(int i)
{
    int g = px_of(tok::rail_eqGap) / 2;
    for (int s = 0; s < 2; s++)
        if (cols_side(sides_[s]) && i < (int)cols_.cols.size()) {
            Rect r = col_rect(sides_[s], i);
            bump(pl_[s], {r.x0 - g, r.y0, r.x1 + g, kColFoot});
        }
}

void Style::col_step(int64_t now)
{
    if (col_.at == -2)
        col_.at = now;
    if (col_.move == -2)
        col_.move = now;
    if (col_.from < 0 || busy())
        return;
    if (!cols_side(sides_[front_])) {
        col_.from = -1;
        return;
    }
    if (!col_.back) {
        if (now - col_.at < ms_of(tok::rail_panelMs))
            return;
        col_.back = true;
        col_bump(col_.from);
        col_.ver = pl_[front_].ver;
    } else if (pl_[front_].whole >= col_.ver) {
        col_.from = -1;
        seq_++;
    }
}

int Style::slot_by_id(const Side& sd, uint64_t id) const
{
    for (int i = 0; id && i < kTextSlots; i++)
        if (sd.slot_id[i] == id)
            return i;
    return -1;
}

Rect Style::text_row_slot(const Side& sd, int row) const
{
    int k = sd.keyed ? slot_by_id(sd, id_of(sd, row)) : row % kTextSlots;
    return k >= 0 ? text_slot(k) : Rect{};
}

void Style::ring_keys(int s, bool fresh)
{
    Side& sd = sides_[s];
    bool keyed = rows_at(sd) != nullptr, was = sd.keyed, whole = fresh || !was;
    sd.keyed = keyed;
    if (!keyed || whole)
        std::fill(std::begin(sd.slot_id), std::end(sd.slot_id), 0);
    if (!keyed)
        return;
    Pl& l = pl_[pl_of((uint16_t)(kStyL0 + s))];
    int first = first_row(sd), shown = rows_shown(sd), n = list_size(sd);
    int lo = std::max(0, first - kTextAbove), hi = std::min(n, first + kTextSlots - kTextAbove);
    bool pin = set_fold_.at != -1 && set_fold_.item == sd.item && set_fold_.page == sd.page;
    static_assert(kTextSlots <= 32, "one bit a slot");
    uint32_t in = 0;
    auto row_at = [&](uint64_t id) {
        for (int r = lo; r < hi; r++)
            if (id_of(sd, r) == id)
                return r;
        return -1;
    };
    auto gone = [&](uint64_t id) {
        for (const FoldRow& f : set_fold_.rows)
            if (f.id == id)
                return f.kind == FoldRow::Gone;
        return false;
    };
    for (uint64_t& id : sd.slot_id)
        if (id && row_at(id) < 0 && !(pin && gone(id)))
            id = 0;
    auto take = [&](int r) {
        uint64_t id = id_of(sd, r);
        if (!id || slot_by_id(sd, id) >= 0)
            return;
        int k = -1;
        for (int i = 0; i < kTextSlots && k < 0; i++)
            if (!sd.slot_id[i])
                k = i;
        if (k < 0)
            for (int i = 0, far = 0; i < kTextSlots; i++) {
                int at = row_at(sd.slot_id[i]);
                int d = at < 0 ? 0 : at < first ? first - at : at >= shown ? at - shown + 1 : 0;
                if (d > far) {
                    far = d;
                    k = i;
                }
            }
        if (k < 0) {
            if (!std::exchange(ring_said_, true))
                fprintf(stderr, "funeos: style ring full, row %d of item %u not drawn\n", r, (unsigned)sd.item);
            return;
        }
        sd.slot_id[k] = id;
        if (!whole)
            in |= 1u << k;
    };
    for (int r = first; r < shown; r++)
        take(r);
    for (int r = first - 1; r >= lo; r--)
        take(r);
    for (int r = shown; r < hi; r++)
        take(r);
    Rect slots[kTextSlots];
    int m = 0;
    for (int k = 0; k < kTextSlots; k++)
        if (in >> k & 1)
            slots[m++] = text_slot(k);
    rows_bump(l, slots, m, false);
    if (whole && !fresh)
        bump_rows_ink(s);
}

void Style::set_fold_start(int s, const std::vector<SetRow>& old)
{
    Side& sd = sides_[s];
    static const std::vector<SetRow> kBare;
    const std::vector<SetRow>* at = rows_at(sd);
    const std::vector<SetRow>& rows = at ? *at : kBare;
    Pl& l = pl_[pl_of((uint16_t)(kStyL0 + s))];
    std::vector<uint64_t> a, b;
    for (const SetRow& r : old)
        a.push_back(row_id(r));
    for (const SetRow& r : rows)
        b.push_back(row_id(r));
    for (size_t i = 0; i < rows.size(); i++)
        for (size_t j = 0; j < old.size(); j++)
            if (b[i] == a[j] &&
                (rows[i].title != old[j].title || rows[i].value != old[j].value || rows[i].acts != old[j].acts ||
                 rows[i].pos != old[j].pos || rows[i].now != old[j].now))
                if (int k = slot_by_id(sd, b[i]); k >= 0)
                    bump(l, text_slot(k));
    auto in = [](const std::vector<uint64_t>& v, uint64_t x) { return std::find(v.begin(), v.end(), x) != v.end(); };
    if (a != b && !a.empty() && drawn_ && (s == front_ || s == narrow_) && set_fold_.at == -1) {
        SetFold fd{-2, sd.item, {}, sd.page};
        size_t i = 0, j = 0;
        bool ok = true;
        while (ok && (i < a.size() || j < b.size())) {
            if (i < a.size() && j < b.size() && a[i] == b[j]) {
                fd.rows.push_back({a[i], (int)j, FoldRow::Stay});
                i++;
                j++;
            } else if (i < a.size() && !in(b, a[i])) {
                fd.rows.push_back({a[i], -1, FoldRow::Gone, old[i]});
                i++;
            } else if (j < b.size() && !in(a, b[j])) {
                fd.rows.push_back({b[j], (int)j, FoldRow::Come});
                j++;
            } else {
                ok = false;
            }
        }
        if (ok)
            set_fold_ = std::move(fd);
    }
    ring_keys(s, false);
}

void Style::fold_land(int64_t now)
{
    if (set_fold_.at == -2) {
        set_fold_.at = now;
        for (const FoldRow& r : set_fold_.rows)
            log_info("funeos: style rows fold item %u row %llx kind %d slot %d\n", (unsigned)set_fold_.item,
                     set_fold_.page == PageId::Settings ? (unsigned long long)r.id : 0ull, (int)r.kind,
                     slot_by_id(sides_[front_], r.id));
        seq_++;
        return;
    }
    if (set_fold_.at < 0 || now - set_fold_.at < ms_of(tok::rail_panelMs))
        return;
    uint32_t item = set_fold_.item;
    PageId page = set_fold_.page;
    set_fold_ = SetFold{};
    for (int s = 0; s < 2; s++)
        if (page_side(sides_[s], page) && sides_[s].item == item)
            ring_keys(s, false);
    log_info("funeos: style rows fold landed item %u at %lld\n", (unsigned)item, (long long)now);
    seq_++;
}

void Style::set_view(const View& v)
{
    bool rows = v.words != view_.words || v.title != view_.title || v.lead != view_.lead || v.mark != view_.mark ||
                v.values != view_.values || v.lines != view_.lines || v.fields != view_.fields ||
                v.field_row != view_.field_row ||
                v.edit != view_.edit || v.given != view_.given || v.value_given != view_.value_given ||
                v.title_given != view_.title_given || v.ask != view_.ask || v.subs != view_.subs ||
                v.notes != view_.notes || v.note_gaps != view_.note_gaps || v.code != view_.code ||
                v.sub_given != view_.sub_given || v.choice != view_.choice || v.sets != view_.sets ||
                v.form != view_.form || v.changed != view_.changed || v.off != view_.off || v.bar != view_.bar;
    if (v.seq != view_.seq || !v.fields || v.fields != view_.fields) {
        fsel_ = FieldMove{};
        froll_ = FieldRoll{};
    } else {
        int e = v.edit;
        if (e != view_.edit && (e < v.fields || view_.edit < v.fields))
            fsel_ = {-2, view_.edit, e};
        if (e >= 0 && e == view_.edit && e < v.fields && (size_t)e < v.values.size() &&
            (size_t)e < view_.values.size() && v.values[(size_t)e] != view_.values[(size_t)e]) {
            const std::string &a = view_.values[(size_t)e], &b = v.values[(size_t)e];
            froll_ = {-2, e, (b.size() != a.size() ? b.size() > a.size() : b > a) ? 1 : -1, a};
        }
    }
    if (!v.pick || !view_.pick || v.seq != view_.seq)
        pring_ = FieldMove{};
    else if (v.mark != view_.mark)
        pring_ = {-2, view_.mark, v.mark};
    view_ = v;
    if (!rows || !viewing() || vent_.move == Move::Leaving || v.seq != vent_.key || !v.open || v.closing ||
        v.start != vshow_.start)
        return;
    view_relay();
}

void Style::view_relay()
{
    std::shared_ptr<const View> was = vptr_;
    vshow_ = view_;
    vptr_ = view_snap(vshow_);
    for (int s = 0; s < 2; s++) {
        Side& sd = sides_[s];
        if ((Screen)sd.screen != Screen::View || sd.view != was)
            continue;
        sd.view = vptr_;
        if (s == front_)
            set_note(was->sets, vptr_->sets, frame_now_);
        sd.lines = Boxes{};
        sd.ink_row[0] = sd.ink_row[1] = -1;
        sd.right_ver = 0;
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
        bump_page_ink(s);
        bump_rows_ink(s);
    }
    if (!busy() && (Screen)sides_[front_].screen == Screen::View)
        scroll_to_front(true);
}

void Style::view_take(bool under, int64_t now)
{
    kb_ride_ = vshow_.kb && !kb_gone_;
    if (under) {
        vent_.key = view_.seq;
        vent_.scroll = vback_.empty() ? 0 : vback_.back().scroll;
        vent_.move = Move::Entering;
        if (!vback_.empty())
            vback_.pop_back();
        vshow_ = view_;
        vptr_ = view_snap(vshow_);
        sw_.view = false;
    } else {
        vent_.move = Move::Leaving;
    }
    sw_.taken = true;
    swipe_run(true, now);
}

void Style::view_leave(bool under, int64_t now)
{
    cancel_touch();
    if (drawn_) {
        swipe_out(depth() - 1, now);
        view_take(under, now);
        return;
    }
    if (under) {
        vback_.clear();
        vshow_ = view_;
        vptr_ = view_snap(vshow_);
        vent_.key = view_.seq;
        vent_.move = Move::Entering;
    } else {
        vent_.move = Move::Leaving;
    }
    ask(Kind::Back, now);
}

bool Style::view_lift(bool want, int64_t now)
{
    bool under = sw_.view && !vback_.empty();
    bool fresh = view_.seq != vent_.key || view_.start != vshow_.start;
    bool gone = under ? want && fresh && view_.seq == vback_.back().seq && view_.level == vback_.back().v->level
                      : !want;
    if (!gone) {
        bool other = want && fresh;
        if (!other && now - sw_.asked <= kViewAnswerMs)
            return true;
        log_info("funeos: style swipe view %u stays at %lld\n", (unsigned)vent_.key, (long long)now);
        sw_.asked = -1;
        if (other)
            land(now);
        else
            swipe_run(false, now);
        return !other;
    }
    sw_.asked = -1;
    log_info("funeos: style swipe view %u gives way to %u at %lld\n", (unsigned)vent_.key,
             under ? (unsigned)view_.seq : 0u, (long long)now);
    view_take(under, now);
    return true;
}

void Style::view_step(int64_t now)
{
    int pressed = std::exchange(swap_row_, -1);
    if (fsel_.at == -2)
        fsel_.at = now;
    if (froll_.at == -2)
        froll_.at = now;
    if (pring_.at == -2)
        pring_.at = now;
    bar_step(now);
    sheet_step(now);
    bool under = viewing() && (value_wanted() || ask_wanted()) && view_.seq == vent_.key;
    if (pr_.ask || under || quest_next() || quest_unread()) {
        if (viewing() && sw_.asked >= 0) {
            log_info("funeos: style swipe view %u stays for question %u at %lld\n", (unsigned)vent_.key,
                     (unsigned)view_.seq, (long long)now);
            sw_.asked = -1;
            swipe_run(false, now);
        }
        return;
    }
    if (viewing() && vent_.move == Move::Rest && !busy() && view_.open && !view_.closing && view_.after &&
        view_.after == qlast_ && view_.ask < 0 && !view_.kb && !vshow_.kb && vent_.key != view_.seq) {
        vent_.key = view_in_ = view_.seq;
        qlast_ = 0;
        view_relay();
        log_info("funeos: style view kept as %u at %lld\n", (unsigned)view_.seq, (long long)now);
        return;
    }
    bool want = view_.open && !view_.closing && !view_.fold && !view_.rail;
    if (viewing() && sw_.asked >= 0 && view_lift(want, now))
        return;
    if (viewing()) {
        bool same = want && view_.seq == vent_.key;
        bool ready = want && !same && vent_.move == Move::Rest && !busy();
        bool left = view_.after && view_.after == qlast_ && vshow_.kb;
        bool ret = ready &&
                   ((view_.kb && vshow_.under == view_.seq) || (view_.after && view_.after == vent_.key) || left);
        bool head = ret || (ready && (view_.kb ? vshow_.fields > 0 : view_.under && view_.under == vent_.key));
        bool next = head || (ready && (view_.ask >= 0 || view_.kb) && pressed >= 0);
        if (next || (same && view_.start != vshow_.start && (vent_.move == Move::Leaving || !busy()))) {
            bool back = ret || (!next && view_.level < vshow_.level);
            for (size_t i = 0; same && vent_.move == Move::Rest && pressed < 0 && i < vshow_.words.size(); i++)
                if (vshow_.words[i] == view_.title)
                    pressed = view_row(sides_[front_], (int)i);
            if (back) {
                qlast_ = left ? 0 : qlast_;
                land(now);
                if (!viewing())
                    return;
                view_leave(true, now);
            } else {
                if (!same || view_.level > vshow_.level) {
                    vback_.push_back({vptr_, (uint32_t)vent_.key, sides_[front_].scroll});
                    vent_.scroll = 0;
                }
                vshow_ = view_;
                vptr_ = view_snap(vshow_);
                cancel_touch();
                vent_.key = view_.seq;
                vent_.move = Move::Entering;
                ask(Kind::Push, now);
                if (!head && pressed >= 0)
                    rise(front_, pressed);
            }
            log_info("funeos: style view swap %u row %d back %d at %lld\n", (unsigned)view_.seq, back ? -1 : pressed,
                     (int)back, (long long)now);
        }
        if (same || next || vent_.move == Move::Leaving)
            return;
        land(now);
        view_leave(false, now);
        log_info("funeos: style view out %u at %lld\n", (unsigned)vent_.key, (long long)now);
        return;
    }
    if (!want)
        return;
    bool verb = press_.lift >= 0 && press_.out < 0 && press_.side == front_ && sheet_row(sides_[front_], press_.row);
    int row = verb ? press_.row : -1;
    land(now);
    cover(front_);
    cancel_touch();
    vshow_ = view_;
    vptr_ = view_snap(vshow_);
    vent_ = {Screen::View, kNone, view_.seq, PageId::Hub, false, Move::Entering};
    ask(Kind::Push, now);
    if (row < 0)
        row = view_.facts ? view_.from : key_row(sides_[front_], view_.key, view_.svc);
    if (row >= 0)
        rise(front_, row);
    log_info("funeos: style view in %u row %d at %lld\n", (unsigned)view_.seq, row, (long long)now);
}

void Style::set_sign(const SignModel& m)
{
    sign_text_ = m.word;
    if (!sgn_ || m.gen != sgn_->gen)
        sgn_ = sign_snap(m);
}

void Style::sign_step(int64_t now)
{
    auto run = [&](Veil v, int a0, bool deep) {
        sg_ = {v, now, a0, deep, false};
        seq_++;
        log_info("funeos: style sign veil %d from %d deep %d at %lld\n", (int)v, a0, (int)deep, (long long)now);
    };
    if (busy() && move_.at < 0 && sgn_ && sign_page(sides_[move_.to]) && sides_[move_.to].sign != sgn_)
        sign_take(move_.to);
    const Side& fr = sides_[front_];
    if (!sign_page(fr) || !drawn_) {
        if (sign_owed() && !busy())
            sign_take(front_);
        sg_ = SignRun{};
        sign_word();
        return;
    }
    int ms = ms_of(tok::rail_panelMs);
    bool owed = !busy() && sign_owed(), deep = owed && fr.sign && fr.sign->cancel != sgn_->cancel;
    bool fits = owed && (!deep || sg_.deep), done = now - sg_.at >= ms;
    if (sg_.phase == Veil::Rise && busy()) {
        run(Veil::Fall, sign_veil(now), sg_.deep);
    } else if (sg_.phase == Veil::Rise && done && !fits) {
        run(Veil::Fall, 256, sg_.deep);
    } else if ((sg_.phase == Veil::Rise && done) || (sg_.phase == Veil::Whole && fits)) {
        sign_take(front_);
        run(Veil::Whole, 256, sg_.deep);
    } else if (sg_.phase == Veil::Whole) {
        uint16_t id = 0;
        uint32_t v = 0;
        if (side_whole(front_, id, v)) {
            run(Veil::Fall, 256, sg_.deep);
        } else if (!sg_.said && now - sg_.at > kMoveWaitMs) {
            sg_.said = true;
            log_info("funeos: style sign waits %lld for %u %u\n", (long long)(now - sg_.at), (unsigned)id, (unsigned)v);
        }
    } else if (sg_.phase == Veil::Fall && fits) {
        run(Veil::Rise, sign_veil(now), sg_.deep);
    } else if (sg_.phase == Veil::Fall && done) {
        sg_ = SignRun{};
        seq_++;
    }
    if (sg_.phase == Veil::None && owed && sign_clear(now))
        run(Veil::Rise, 0, deep);
    sign_word();
}

void Style::sign_take(int side)
{
    Side& sd = sides_[side];
    Pl& p = pl_[side];
    bool hot = sign_hot(side);
    sd.sign = sgn_;
    sd.lines = Boxes{};
    sd.ink_row[0] = sd.ink_row[1] = -1;
    sd.right_ver = 0;
    sd.win = first_row(sd);
    sd.end = rows_shown(sd);
    bump(p, kScreen);
    bump(pl_[pl_of((uint16_t)(kStyL0 + side))], kScreen);
    sd.hot = hot;
    sd.hot_ver = p.ver;
    log_info("funeos: style sign state %d side %d v %u at %lld\n", sd.sign->state, side, (unsigned)p.ver,
             (long long)frame_now_);
}

void Style::sign_word()
{
    const Side& fr = sides_[front_];
    const Side* sd = sign_page(fr) ? &fr : busy() && sign_page(sides_[move_.to]) ? &sides_[move_.to] : nullptr;
    if (sd && !(sd->sign && sgn_ && sd->sign->state == sgn_->state))
        return;
    const std::string& w = sd ? sign_text_ : std::string();
    if (w == sign_word_)
        return;
    bool fresh = sign_word_.empty();
    sign_word_ = w;
    bump_slot(kSignSlot);
    if (fresh)
        sign_ver_ = pl_[kPlText2].ver;
}

bool Style::view_held(int64_t now) const
{
    bool waits = !lk_.on && view_.open && !view_.closing && !view_.fold && !pr_.ask && (view_.rail || !viewing());
    return waits || (viewing() && busy() && !sw_.hold) || sheet_held();
}

int Style::view_item(const Side& sd, int row) const
{
    const View* v = sd.view.get();
    if (!v || row < 0 || row >= (int)v->part_item.size())
        return -1;
    int i = v->part_item[(size_t)row];
    return i < (int)v->words.size() ? i : -1;
}

int Style::view_row(const Side& sd, int item) const
{
    const View* v = sd.view.get();
    for (size_t r = 0; v && r < v->part_item.size(); r++)
        if (v->part_item[r] == item)
            return (int)r;
    return -1;
}

std::string Style::view_value(const View& v, int i) const
{
    size_t u = (size_t)i;
    if (i < 0 || u >= v.values.size())
        return std::string();
    return u < v.value_given.size() && v.value_given[u] ? v.values[u] : cased(v.values[u]);
}

bool Style::pressable(const Side& sd, int row) const
{
    if (eq_held())
        return false;
    if (search_side(sd))
        return !find_head(sd, row);
    if (sign_page(sd)) {
        if (!sd.sign || row < 0 || row >= list_size(sd))
            return false;
        if (pinned(sd, row))
            return sg_.phase == Veil::None || !sg_.deep;
        return sd.sign->acts && sd.sign == sgn_ && sg_.phase == Veil::None;
    }
    if (sheet_on() && !sheet_row(sd, row))
        return false;
    if (set_page(sd) && sd.item != kNone) {
        const std::vector<SetRow>* rows = rows_at(sd);
        return rows && row >= 0 && row < (int)rows->size() && (*rows)[(size_t)row].acts;
    }
    if ((Screen)sd.screen == Screen::View) {
        int i = view_item(sd, row);
        const View* v = sd.view.get();
        return v && i >= 0 && i >= v->lead && !(i < (int)v->lines.size() && v->lines[(size_t)i]);
    }
    return true;
}

int Style::key_row(const Side& sd, int key, const std::string& svc) const
{
    const std::vector<SetRow>* at = rows_at(sd);
    if (!at)
        return -1;
    const std::vector<SetRow>& rows = *at;
    for (size_t i = 0; i < rows.size(); i++)
        if (rows[i].key == key && (svc.empty() || rows[i].svc == svc))
            return (int)i;
    return -1;
}

void Style::row_in(int row, int64_t now)
{
    const Side& sd = sides_[front_];
    if (row < 0 || !drawn_ || busy())
        return;
    int up = top_of(sd, row) - list_top(sd), over = top_of(sd, row_next(sd, row)) - kScreen.y1;
    int by = up < 0 ? up : std::min(std::max(over, 0), up);
    if (by)
        scroll_.animate(now, std::clamp<pos64>(sd.scroll + ((pos64)by << kFxBits) * kOne / ppu(), 0, limit_of(sd)),
                        ms_of(tok::rail_panelMs), Curve::Soft);
}

void Style::bar_step(int64_t now)
{
    int in = ms_of(tok::rail_panelMs), out = ms_of(tok::rail_panelMs);
    bool same = bar_.on && bar_.key == bshow_.key;
    if (bshow_.on && bar_out_ < 0 && !same) {
        bar_g0_ = bar_over_ ? kOne : bar_g(now);
        bar_out_ = now;
        tab_end(!eq_top() && !lyric_side(sides_[front_]), now);
        seq_++;
        log_info("funeos: style bar out %d at %lld\n", bshow_.key, (long long)now);
    }
    if (bar_out_ >= 0 && (!drawn_ || now - bar_out_ >= out)) {
        log_info("funeos: style bar gone %d at %lld\n", bshow_.key, (long long)now);
        bshow_ = Bar{};
        bar_in_ = bar_out_ = bar_move_ = -1;
        seq_++;
    }
    if (!bshow_.on && bar_.on) {
        bshow_ = bar_;
        bar_over_ = level_g(now) > 0;
        pre_was_ = bar_.pos;
        tval_.most = pre_wide();
        bar_in_ = drawn_ ? now : now - in;
        bar_move_ = -1;
        bar_last_ = now;
        row_in(bar_row(sides_[front_]), now);
        seq_++;
        log_info("funeos: style bar in %d pos %d of %d at %lld\n", bar_.key, bar_.pos, bar_.n, (long long)now);
    }
    if (!bar_open())
        return;
    if (bar_.pos != bshow_.pos || bar_.n != bshow_.n) {
        bar_from_ = bar_pos(now);
        bar_last_ = now;
        bar_move_ = pre_drag_ == 2 ? -1 : now;
        bshow_.pos = bar_.pos;
        bshow_.n = bar_.n;
        seq_++;
        log_info("funeos: style bar step %d pos %d of %d at %lld\n", bshow_.key, bshow_.pos, bshow_.n, (long long)now);
    }
    if (!busy())
        pre_say(now);
}

int Style::pivot_row(uint32_t p, PageId id) const
{
    const SetModel& m = model(id);
    for (size_t i = 0; i < m.pivots.size(); i++)
        if ((uint32_t)m.pivots[i] == p)
            return (int)i;
    return -1;
}

void Style::rise_row(int row)
{
    if (busy() && row >= 0)
        rise(move_.from, row);
}

void Style::bump(Pl& p, Rect r)
{
    if (running() && (!sw_.on || sw_.seen)) {
        p.owed = p.owed.empty() ? r : p.owed.unite(r);
        return;
    }
    p.log.add(p.ver, p.ver + 1, r);
    p.ink = p.ink.unite(r);
    p.ver++;
    seq_++;
}

void Style::bump_parts(Pl& p, const Rect* parts, int n)
{
    if (n <= 0)
        return;
    p.log.add(p.ver, p.ver + 1, parts, n);
    for (int i = 0; i < n; i++)
        p.ink = p.ink.unite(parts[i]);
    p.ver++;
    seq_++;
}

bool Style::t_owns(int area, Rect r) const
{
    for (int k = std::max(0, r.y0 / kTRowH); k < kTRows && k * kTRowH < r.y1; k++)
        if (t_own_[(size_t)k] != area)
            return false;
    return true;
}

void Style::t_bump(int area, Rect r)
{
    TArea& a = t_area_[area];
    if (!t_owns(area, r))
        a.owed = a.owed.unite(r);
    else if (running() && (!sw_.on || sw_.seen))
        a.held = a.held.unite(r);
    else
        bump(pl_[pl_of(kStyT)], r);
}

void Style::t_flush(Rect TArea::*from)
{
    Rect parts[kTAreas];
    int n = 0;
    for (int i = 0; i < kTAreas; i++)
        if (Rect r = std::exchange(t_area_[i].*from, Rect{}); !r.empty()) {
            if (t_owns(i, r))
                parts[n++] = r;
            else
                t_area_[i].owed = t_area_[i].owed.unite(r);
        }
    bump_parts(pl_[pl_of(kStyT)], parts, n);
}

void Style::t_late(Rect box, bool owed)
{
    lyric_late(box, owed);
    for (int i = 0; i < kTAreas; i++) {
        Rect in = box.intersect(i < kTHot ? np_words(i) : dev_hot_rows(i - kTHot));
        if (in.empty())
            continue;
        if (owed)
            t_area_[i].late = t_area_[i].late.unite(in);
        else
            late_done(t_area_[i].late, in);
    }
}

void Style::rows_bump(Pl& p, Rect* slots, int n, bool art)
{
    if (n <= 0)
        return;
    std::sort(slots, slots + n, [](const Rect& a, const Rect& b) { return a.y0 < b.y0; });
    bool owes = running() && (!sw_.on || sw_.seen);
    uint32_t to = p.ver + 1;
    Rect parts[kTextSlots];
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (int k = slots[i].y0 / (art ? kArtSlotH : kTextSlotH); k >= 0 && k < kTextSlots)
            p.fresh[k] = to;
        if (m && slots[i].y0 <= parts[m - 1].y1)
            parts[m - 1] = parts[m - 1].unite(slots[i]);
        else
            parts[m++] = slots[i];
    }
    if (owes) {
        for (int i = 0; i < m; i++)
            bump(p, parts[i]);
        return;
    }
    p.log.add(p.ver, to, parts, m);
    for (int i = 0; i < m; i++)
        p.ink = p.ink.unite(parts[i]);
    p.ver = to;
    seq_++;
}

bool Style::row_old(const Pl& p, Rect slot, bool art) const
{
    int k = slot.y0 / (art ? kArtSlotH : kTextSlotH);
    return p.stand() && k >= 0 && k < kTextSlots && p.stand() < p.fresh[k];
}

void Style::bump_ink(Pl& p, Rect ink, Rect more)
{
    Rect r = p.ink.unite(ink);
    if (running() && (!sw_.on || sw_.seen)) {
        bump(p, r.unite(more));
        return;
    }
    const Rect parts[] = {r, more};
    p.log.add(p.ver, p.ver + 1, parts, more.empty() || r.y1 >= more.y1 ? 1 : 2);
    p.ink = ink;
    p.ver++;
    seq_++;
}

int Style::page_foot(const Side& sd) const
{
    std::string word, count;
    if (fed(sd) || sign_page(sd) || cols_side(sd) || pins(sd) || dev_page(sd))
        return kScreen.y1;
    if (sd.screen == (int)Screen::Home)
        return home_end();
    if (face_side(sd))
        return kFaceEnd;
    if (hero_side(sd))
        return px_of(tok::rail_trackTop) + (sd.name_off ? kLowRise : 0);
    if (!header(sd, word, count))
        return px_of(tok::rail_statusH);
    if (search_side(sd) && none_word(sd).empty())
        return row_top(sd, 0);
    if (!none_word(sd).empty())
        return std::min(kScreen.y1, row_top(sd, 0) + px_of(tok::rail_artPitch));
    return px_of(tok::rail_textTop);
}

int Style::rows_foot(const Side& sd) const
{
    if (lyric_side(sd) && !sd.narrow)
        return kScreen.y0;
    bool art = art_list(sd), narrow = sd.narrow && (home_head(sd) || sd.screen == (int)Screen::Np);
    if (narrow || dev_page(sd) || artist_side(sd))
        return kScreen.y1;
    if (sd.screen == (int)Screen::Home)
        return home_end();
    if (!art && !text_list(sd))
        return kScreen.y1;
    int n = std::min(list_size(sd), art ? kArtSlots : kTextSlots);
    for (int k = n; search_side(sd) && k < kArtSlots; k++)
        if (sd.find_id[k])
            n = k + 1;
    for (int k = n; !art && sd.keyed && k < kTextSlots; k++)
        if (sd.slot_id[k])
            n = k + 1;
    return std::min(kScreen.y1, n * (art ? kArtSlotH : kTextSlotH));
}

void Style::bump_page_ink(int side)
{
    bump_ink(pl_[side], {kScreen.x0, kScreen.y0, kScreen.x1, page_foot(sides_[side])});
}

void Style::bump_rows_ink(int side)
{
    sides_[side].got_win = -1;
    bump_ink(pl_[pl_of((uint16_t)(kStyL0 + side))],
             {kScreen.x0, kScreen.y0, kScreen.x1, rows_foot(sides_[side])}, art_slot(kArtSlots));
}

void Style::narrow_bump()
{
    if (narrow_ >= 0)
        bump_rows_ink(narrow_);
}

void Style::bump_form(Form k)
{
    if (k != Form::Menu)
        bump_slot(form_slot(kCardSlot));
}

void Style::bump_slot(Rect r)
{
    Pl& p = pl_[kPlText2];
    p.log.add(p.ver, p.ver + 1, r);
    p.ver++;
    seq_++;
}

bool Style::dips(const Side& sd, const Target& t) const
{
    if (home_cover(t.hit))
        return covers_calm();
    if (t.hit == Hit::Row)
        return (art_list(sd) || text_list(sd)) && !set_page(sd) && !sign_page(sd) && sd.screen != (int)Screen::View &&
               pressable(sd, t.n);
    return t.hit == Hit::Item || t.hit == Hit::Next || (t.hit == Hit::Hero && sd.screen == (int)Screen::Home);
}

void Style::dip_start(const Target& t, int x, int y, int64_t now)
{
    dip_ = {t, front_, x, y, now + kPressRest, -1, 0};
    seq_++;
}

void Style::dip_end(int64_t now)
{
    if (dip_.side < 0 || dip_.out >= 0)
        return;
    dip_.from = dip_q(now);
    dip_.out = now;
    if (!dip_.from)
        dip_ = Dip{};
    seq_++;
}

void Style::dip_step(int64_t now)
{
    if (dip_.side < 0)
        return;
    bool turns = dip_.t.hit == Hit::Next && (tm_.at >= 0 || rv_.at >= 0);
    if (turns || dip_.side != front_ || fold_.on || (home_cover(dip_.t.hit) && !covers_calm()))
        dip_end(now);
    if (dip_.side >= 0 && ((dip_.out >= 0 && now - dip_.out >= ms_of(tok::rail_answerMs)) ||
                           (dip_.side != front_ && !running())))
        dip_ = Dip{};
    else if (dip_.side < 0 || !dip_moving(now))
        return;
    seq_++;
}

bool Style::dip_moving(int64_t now) const
{
    return dip_.side >= 0 && now >= dip_.at && (dip_.out >= 0 || runs(dip_.at, now, ms_of(tok::rail_answerMs)));
}

fx Style::dip_q(int64_t now) const
{
    int ms = ms_of(tok::rail_answerMs);
    auto part = [&](int64_t t) {
        return curve(Curve::Soft, fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms)));
    };
    if (dip_.side < 0 || now < dip_.at)
        return 0;
    return dip_.out >= 0 ? fx_mul(dip_.from, kOne - part(now - dip_.out)) : part(now - dip_.at);
}

void Style::pull_pick(int row, int64_t now)
{
    pr_.pick = row;
    pr_.pick_key = pshow_.dev[(size_t)row].path;
    pr_.picked = pull_text(pshow_.dev[(size_t)row]);
    pr_.pick_at = now + kPressRest;
    pr_.pick_out = -1;
    bump(pl_[kPlD], kPickSlot);
    pr_.pick_ver = pl_[kPlD].ver;
    mx_.ver = 0;
    mx_.bar[0] = mx_.bar[1] = mx_.hint = MixPart{};
    seq_++;
}

void Style::pull_unpick(bool acts, int64_t now)
{
    if (pr_.pick < 0 || pr_.pick_out >= 0)
        return;
    seq_++;
    if (!acts && now < pr_.pick_at) {
        pr_.pick = -1;
        return;
    }
    pr_.pick_at = std::min(pr_.pick_at, now);
    int64_t out = acts ? std::max(now, pr_.pick_at + ms_of(tok::rail_answerMs)) : now;
    pr_.pick_lo = pull_pick_left(out);
    pr_.pick_out = out;
}

void Style::press_start(int row, int64_t now, bool rests)
{
    Rect b;
    bool move = press_.side == front_ && !value_side(sides_[front_]) && (press_.out >= 0 || press_.keep) &&
                press_band(now, b);
    if (move && rests) {
        press_.wait = row;
        press_.wait_at = now + kPressRest;
        return;
    }
    if (move) {
        press_.old = press_.painted;
        press_.move = now;
        press_.top0 = b.y0;
        press_.bottom0 = b.y1;
        press_.l0 = b.x0;
    } else {
        press_drop();
        press_.l0 = px_of(tok::rail_x0);
    }
    press_.row = row;
    press_.side = front_;
    press_.at = now + (rests ? kPressRest : 0);
    press_.lift = press_.out = press_.wait = -1;
    press_.carry = press_.keep = false;
    press_.opens = row_opens(sides_[front_], row);
    press_turns(row);
    if (!move)
        press_paint();
    seq_++;
}

bool Style::row_opens(const Side& sd, int row) const
{
    Item it;
    if (sd.screen == (int)Screen::Home)
        return true;
    if (set_page(sd) && sd.item != kNone) {
        const std::vector<SetRow>* rows = rows_at(sd);
        return rows && row >= 0 && row < (int)rows->size() && (*rows)[(size_t)row].opens;
    }
    return set_page(sd) || ((art_list(sd) || text_list(sd)) && !sign_page(sd) && sd.screen != (int)Screen::View &&
                            list_item(sd, row, it) && !it.tracked && it.track == kNone);
}

void Style::press_paint()
{
    press_.painted = press_.row;
    bump_slot(kPressSlot);
    press_.ver = pl_[kPlText2].ver;
    press_.whole = false;
}

void Style::press_cancel(int64_t now)
{
    dip_end(now);
    ctl_cancel(now);
    press_.wait = -1;
    if (press_.row < 0 || press_.out >= 0 || press_.lift >= 0 || fold_side(press_.side))
        return;
    if (now < press_.at) {
        press_drop();
        seq_++;
        return;
    }
    press_.lo = press_left(now);
    press_.out = now;
    seq_++;
}

void Style::press_drop()
{
    if (press_.painted >= 0) {
        press_.painted = -1;
        bump_slot(kPressSlot);
    }
    press_ = Press{};
}

void Style::press_back(int64_t now)
{
    int ms = ms_of(tok::rail_answerMs);
    if (press_.carry && press_.side == move_.from) {
        press_.carry = press_.keep = false;
        press_.lo = press_end_x(sides_[press_.side]);
        press_.out = std::max(now, press_.at + ms);
    }
}

void Style::press_thin(bool on)
{
    if (press_.thin == on || press_.painted < 0 || press_.turns)
        return;
    press_.thin = on;
    bump_slot(kPressSlot);
}

void Style::press_free(int64_t now)
{
    if (!press_.keep)
        return;
    press_.keep = press_.carry = false;
    press_.lo = press_left(now);
    press_.out = now;
    seq_++;
}

void Style::press_step(int64_t now)
{
    if (press_.row < 0)
        return;
    if (press_.wait >= 0 && (press_.side != front_ || busy()))
        press_.wait = -1;
    if (press_.wait >= 0 && now >= press_.wait_at)
        press_start(press_.wait, now);
    if (press_.next && press_.carry && press_.out < 0 && tm_.at < 0 &&
        (tm_.said || (tm_.to < 0 && next_at_ < 0 && now - press_.lift > kMoveWaitMs)))
        next_out(now);
    bool sheet = sheet_on() && press_.side == front_ && set_page(sides_[front_]) &&
                 !sheet_row(sides_[front_], press_.row);
    sheet = sheet || fold_held(press_.side, press_.row);
    if (press_.keep && !sheet)
        press_free(now);
    if (press_.lift >= 0 && press_.out < 0 && !press_.carry && !busy() && sheet_on() && press_.side == front_ &&
        sheet_row(sides_[front_], press_.row)) {
        const std::vector<SetRow>& rows = *rows_at(sides_[front_]);
        int to = press_.row;
        while (to > 0 && (rows[(size_t)to].key == kRowVerb || rows[(size_t)to].key == kRowLine))
            to--;
        press_.keep = true;
        press_start(to, now);
        keep_press(true, now);
    }
    if (press_.lift >= 0 && press_.out < 0 && !press_.carry) {
        bool carry = busy() && move_.from == press_.side && move_.kind == Kind::Back;
        press_.keep = sheet;
        carry = carry || press_.next || sheet;
        if (carry) {
            press_.carry = true;
        } else {
            press_.out = std::max(press_.lift, press_.at + ms_of(tok::rail_answerMs));
            press_.lo = press_end_x(sides_[press_.side]);
        }
        seq_++;
    }
    int tmove = ms_of(tok::rail_answerMs);
    if (press_.painted != press_.row && press_.out < 0 &&
        ((press_.carry && !press_.keep) || !runs(press_.move, now, tmove)))
        press_paint();
    bool whole = press_.painted >= 0 && pl_[kPlText2].whole >= press_.ver;
    if (whole != press_.whole) {
        press_.whole = whole;
        seq_++;
    }
    if (press_.out >= 0 && now - press_.out >= ms_of(tok::rail_answerMs)) {
        int row = press_.wait;
        int64_t at = press_.wait_at;
        press_drop();
        if (row >= 0) {
            press_start(row, now);
            press_.at = at;
        }
        seq_++;
    }
}

#if FD_DEVCTL
void Style::mark_step(int64_t now)
{
    if (!mark_on_ || !up_)
        return;
    int h = board::kHoldSpan.bottom - board::kHoldSpan.top;
    board::Span span{mark_y_ - h / 2, mark_y_ - h / 2 + h};
    if (form_.kind != Form::Hold || (form_.in_at >= 0 && now >= form_out_at(form_))) {
        if (form_next_.kind != Form::Hold) {
            hold_title_ = mark_title_;
            hold_artist_ = mark_artist_;
            form_show(Form::Hold, span, now);
        }
        return;
    }
    if (form_.span.top != span.top || form_.span.bottom != span.bottom) {
        form_.span = span;
        seq_++;
    }
    if (form_.in_at >= 0)
        form_.hold_from = now;
}

bool Style::mark_touch(const Event& e, int64_t)
{
    if (!mark_on_)
        return false;
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits;
    if (e.kind == Ev::TouchDown) {
        mark_drag_ = false;
        mark_fx_ = e.x;
        mark_fy_ = e.y;
        mark_x_ = x;
        mark_down_ = y;
        mark_y0_ = mark_y_;
        return false;
    }
    if (e.kind == Ev::TouchMove && !mark_drag_ && std::abs(y - mark_down_) > std::abs(x - mark_x_) &&
        !touch_tap(mark_fx_, mark_fy_, e.x, e.y)) {
        mark_drag_ = true;
        cancel_touch();
    }
    if (mark_drag_ && e.kind != Ev::TouchDown) {
        int h = std::max(board::kHoldSpan.bottom - board::kHoldSpan.top, px_of(tok::rail_toastMinH));
        mark_y_ = std::clamp(mark_y0_ + y - mark_down_, px_of(tok::rail_statusH) + h / 2, kPortraitH - h + h / 2);
        seq_++;
    }
    if (e.kind != Ev::TouchUp)
        return mark_drag_;
    fprintf(stderr, "funeos: style holdmark y %d\n", mark_y_);
    return std::exchange(mark_drag_, false);
}
#endif

void Style::form_clear(Form k)
{
    if (k == Form::Hold) {
        hold_title_.clear();
        hold_artist_.clear();
    } else if (k == Form::Menu) {
        wh_ = Wheel{};
        narrow_drop();
    }
    bump_form(k);
}

void Style::form_drop()
{
    if (form_next_.kind != Form::None)
        form_clear(form_next_.kind);
    if (form_.kind != Form::None && form_.drawn)
        form_clear(form_.kind);
    form_ = form_next_ = FormRun{};
}

void Style::form_show(Form k, board::Span span, int64_t now)
{
    if (!up_) {
        form_drop();
        form_.kind = k;
        form_.span = span;
        form_.asked = form_.in_at = now;
        form_.drawn = false;
        return;
    }
    if (k != Form::Menu && !pr_.ask)
        pull_close(now);
    bump_form(k);
    if (form_.kind == k && form_.drawn) {
        if (form_next_.kind != Form::None) {
            form_clear(form_next_.kind);
            form_next_ = FormRun{};
        }
        if (form_.in_at < 0 || now < form_out_at(form_)) {
            form_.swap = form_.in_at >= 0;
            return;
        }
        form_.a0 = form_pose(form_, now);
        form_.in_at = now;
        form_.out_at = form_.hold_from = -1;
        form_.swap = true;
        return;
    }
    if (form_.kind == Form::None || !form_.drawn || form_.in_at < 0) {
        if (form_.kind != Form::None && form_.kind != k && form_.drawn)
            form_clear(form_.kind);
        form_ = FormRun{};
        form_.kind = k;
        form_.span = span;
        form_.asked = now;
        return;
    }
    if (form_.kind == Form::Menu && form_.pause >= 0) {
        form_.out_at += now - form_.pause;
        form_.pause = -1;
    }
    if (now < form_out_at(form_)) {
        if (form_.kind == Form::Menu)
            form_.g1 = menu_g(form_, now);
        else
            form_.a0 = form_pose(form_, now);
        form_.out_at = now;
        form_.swap = false;
    }
    form_next_ = FormRun{};
    form_next_.kind = k;
    form_next_.span = span;
    form_next_.asked = now;
}

void Style::form_step(int64_t now)
{
    if (form_.kind != Form::None && form_.in_at >= 0 && now >= form_end(form_)) {
        if (form_.drawn)
            form_clear(form_.kind);
        form_ = std::exchange(form_next_, FormRun{});
        form_.asked = form_.kind != Form::None ? now : -1;
    }
    if (form_.kind == Form::Menu && form_.drawn && (form_.in_at < 0 || now < form_out_at(form_))) {
        if (menu_.n != wh_.rows.n || !std::equal(menu_.row, menu_.row + menu_.n, wh_.rows.row)) {
            form_out(now);
        } else if (!std::equal(menu_.value, menu_.value + menu_.n, wh_.rows.value)) {
            wh_.rows = menu_;
            seq_++;
        }
    }
    const char* name = form_.kind == Form::Hold ? "hold" : "menu";
    uint32_t v = pl_[kPlText2].ver;
    uint16_t nid = 0;
    uint32_t nv = 0;
    bool menu = form_.kind == Form::Menu;
    bool meets = !menu && tb_.now.kind != Tab::None &&
                 std::abs(tb_.mid() - (board::kHoldSpan.top + board::kHoldSpan.bottom) / 2) < kTabH;
    if (form_.kind != Form::None && form_.drawn && form_.in_at < 0 && !meets && !(pr_.on && !menu)) {
        if (menu ? narrow_ >= 0 && side_whole(narrow_, nid, nv) : whole_(kStyText2, v)) {
            form_.in_at = now;
            form_.a0 = px_of(tok::rail_toastShift);
            if (menu) {
                int lx = 0, la = 0;
                const int play = span_of(board::kKeyPlay);
                wh_.line = line_span_ == play && line_pose(now, lx, la);
                wh_.line_l = lx;
                wh_.line_a = la;
                if (line_span_ == play)
                    line_at_ = line_fade_ = -1;
                key_down_[(size_t)play] = false;
            }
            log_info("funeos: style move %s asked %lld at %lld end %lld\n", name, (long long)form_.asked,
                     (long long)now, (long long)form_end(form_));
        } else if (!form_.said && now - form_.asked > kMoveWaitMs) {
            form_.said = true;
            log_info("funeos: style move %s waits %lld for %u %u\n", name, (long long)(now - form_.asked),
                     (unsigned)(menu ? nid : kStyText2), (unsigned)(menu ? nv : v));
        }
    }
    if (form_.swap && whole_(kStyText2, v)) {
        form_.swap = false;
        form_.hold_from = std::max(now, form_land(form_));
        seq_++;
    }
    int ph = form_.kind == Form::None   ? 0
             : form_.in_at < 0          ? 1
             : now < form_land(form_)   ? 2
             : now < form_out_at(form_) ? 3
                                        : 4;
    if (ph != form_ph_) {
        form_ph_ = ph;
        seq_++;
    }
}

void Style::form_out(int64_t now)
{
    if (form_next_.kind != Form::None) {
        form_clear(form_next_.kind);
        form_next_ = FormRun{};
        return;
    }
    if (form_.kind == Form::None)
        return;
    if (form_.in_at < 0) {
        form_clear(form_.kind);
        form_ = FormRun{};
        return;
    }
    if (now >= form_out_at(form_))
        return;
    if (form_.kind == Form::Menu)
        form_.g1 = menu_g(form_, now);
    else
        form_.a0 = form_pose(form_, now);
    form_.out_at = now;
    form_.swap = false;
}

int64_t Style::form_land(const FormRun& r) const
{
    return r.in_at + ms_of(tok::rail_panelMs);
}

int64_t Style::form_out_at(const FormRun& r) const
{
    if (r.out_at >= 0)
        return r.out_at;
    int hold = r.kind == Form::Menu ? ms_of(tok::rail_menuHold) : ms_of(tok::rail_toastHold);
    return std::max(form_land(r), r.hold_from) + hold;
}

int64_t Style::form_end(const FormRun& r) const
{
    if (r.kind == Form::Menu)
        return r.pause >= 0 ? INT64_MAX : form_out_at(r) + ms_of(tok::rail_panelMs);
    return form_out_at(r) + ms_of(tok::rail_panelMs);
}

bool Style::form_up(int64_t now) const
{
    const FormRun& r = form_take();
    return tab_told() || (r.kind == Form::Hold && (r.in_at < 0 || now < form_end(r)));
}

bool Style::menu_up(int64_t now) const
{
    auto up = [&](const FormRun& r) {
        return r.kind == Form::Menu && r.drawn && (r.in_at < 0 || now < form_end(r));
    };
    return up(form_) || up(form_next_);
}

void Style::menu_out(int64_t now)
{
    if (form_last().kind == Form::Menu)
        form_out(now);
}

bool Style::menu_keys(int64_t now) const
{
    const FormRun* r = menu_run();
    return r && (r->in_at < 0 || now < form_out_at(*r));
}

bool Style::menu_turn(int key, int64_t now)
{
    int n = wh_.rows.n, took = 1 << (key == board::kKeyNext ? 1 : 0);
    if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    int up = board::kNextKeyAbove == (key == board::kKeyNext) ? -1 : 1;
    if (!(menu_keys(now) || pull_keys(now)) || n <= 1)
        return false;
    int to = n >= 5 ? (wh_.lit + up + n) % n : std::clamp(wh_.lit + up, 0, n - 1);
    wh_.took |= took;
    if (menu_run() && form_.in_at >= 0)
        form_.hold_from = now;
    pr_.last = now;
    if (to == wh_.lit)
        return true;
    if (wh_.press >= 0)
        menu_lift(now);
    wheel_to(to, now);
    return true;
}

bool Style::menu_took(int key)
{
    int bit = 1 << (key == board::kKeyNext ? 1 : 0);
    bool took = wh_.took & bit;
    wh_.took &= ~bit;
    return took;
}

bool Style::menu_down(int64_t now)
{
    if (menu_keys(now)) {
        if (form_.in_at >= 0 && !menu_dim(wh_.lit))
            menu_press_at(wh_.lit, true, now);
        return true;
    }
    const FormRun* r = menu_run();
    if (!r || r->pause >= 0 || r->in_at < 0 || now >= form_end(*r) || sq_src_ >= 0)
        return false;
    form_.pause = now;
    seq_++;
    return true;
}

int Style::menu_play(int64_t now)
{
    const FormRun* r = menu_run();
    if (r && r->pause >= 0) {
        form_.out_at += now - form_.pause;
        form_.pause = -1;
        seq_++;
        return -1;
    }
    if (!menu_keys(now))
        return -1;
    if (wh_.press != wh_.lit || !wh_.play || wh_.lift >= 0)
        return 0;
    menu_lift(now);
    menu_act_ = wh_.lit;
    MenuRow k = wh_.rows.row[wh_.lit];
    menu_carry_ = k == MenuRow::Library || k == MenuRow::Play || k == MenuRow::PageShuffle;
    if (form_.in_at >= 0)
        form_.hold_from = now;
    return 1;
}

bool Style::menu_hold(int64_t now)
{
    const FormRun* r = menu_run();
    if (r && r->pause >= 0) {
        wheel_back(now);
        form_.g0 = menu_g(form_, now);
        form_.in_at = now;
        form_.out_at = form_.hold_from = form_.pause = -1;
        form_.g1 = kOne;
        seq_++;
        return true;
    }
    if (!menu_keys(now))
        return false;
    if (wh_.press >= 0)
        menu_lift(now);
    menu_out(now);
    return true;
}

void Style::go_album(uint32_t album, int64_t now)
{
    bool lines = lyric_side(sides_[front_]);
    if (!menu_up(now) || (!lines && sides_[front_].screen != (int)Screen::Np))
        return;
    Rect art = lines ? hero_art() : np_art();
    narrow_front();
    menu_out(now);
    push_move(Screen::Album, album, now, art, false);
    move_.cell = lines ? kCellAlbum : kCellNp;
    move_.sq = true;
}

void Style::go_artist(uint32_t artist, int64_t now)
{
    if (!menu_up(now) || (!lyric_side(sides_[front_]) && sides_[front_].screen != (int)Screen::Np))
        return;
    narrow_front();
    menu_out(now);
    open(Screen::ArtistAlbums, artist, now);
}

void Style::menu_press_at(int tile, bool play, int64_t now)
{
    if (wh_.press >= 0 && wh_.lift < 0)
        menu_lift(now);
    wh_.press = tile;
    wh_.play = play;
    wh_.press_at = now;
    wh_.lift = -1;
    wh_.press_l0 = px_of(tok::rail_x0);
    seq_++;
}

void Style::menu_lift(int64_t now)
{
    if (wh_.press < 0 || wh_.lift >= 0)
        return;
    wh_.press_lo = menu_press_left(now);
    wh_.lift = now;
    bed_lift(now);
    seq_++;
}

void Style::menu_step(int64_t now)
{
    if (wh_.lift >= 0 && !runs(wh_.lift, now, ms_of(tok::rail_answerMs))) {
        wh_.press = -1;
        wh_.lift = -1;
        wh_.play = false;
        seq_++;
    }
    Side& fr = sides_[front_];
    if (!busy() && fr.narrow && !menu_up(now) && !pr_.on) {
        fr.narrow = 0;
        fr.name_off = false;
        fr.lines = Boxes{};
        fr.ink_row[0] = fr.ink_row[1] = -1;
        fr.right_ver = 0;
        bump_page_ink(front_);
        bump_rows_ink(front_);
        sq_src_ = -1;
    }
    if (side_warm(now)) {
        if (!drawn_ || busy() || side_stale())
            narrow_drop();
    } else if (narrow_ >= 0 && !pr_.arm) {
        Side& sd = sides_[narrow_];
        if (sd.scroll != fr.scroll) {
            sd.scroll = fr.scroll;
            sd.win = fr.win;
            sd.end = fr.end;
            std::copy(std::begin(fr.find_id), std::end(fr.find_id), std::begin(sd.find_id));
            bump_rows_ink(narrow_);
            ring_keys(narrow_, false);
        }
    }
    warm_step(now);
}

bool Style::side_stale() const
{
    return pl_[front_].ver != side_p_ || pl_[pl_of((uint16_t)(kStyL0 + front_))].ver != side_l_ ||
           (narrow_ >= 0 && sides_[narrow_].scroll != sides_[front_].scroll);
}

void Style::side_sync()
{
    side_p_ = pl_[front_].ver;
    side_l_ = pl_[pl_of((uint16_t)(kStyL0 + front_))].ver;
}

bool Style::side_warm(int64_t now) const { return narrow_ >= 0 && !menu_up(now) && !pr_.on && !pr_.arm; }

bool Style::warm_ready(int64_t now) const
{
    const Entry& top = stack_.back();
    return drawn_ && !busy() && view_pulls() && !bar_open() && !pic_.on && !mp_.on && !menu_up(now) &&
           !lyric_side(sides_[front_]) && !fold_.on && !pr_.on && !pr_.arm && !down_ && pull_.n > 0 && tm_.to < 0 &&
           rv_.to < 0 && !rm_.on &&
           !pm_.on && !(top.shared && top.page == PageId::SvcLogin) && !motion_term(now, false);
}

void Style::warm_step(int64_t now)
{
    warm_due_ = false;
    if (narrow_ >= 0)
        return;
    bool still = !side_stale();
    side_sync();
    if (!warm_ready(now) || !pull_fits(sides_[front_]))
        return;
    if (still)
        narrow_key(kPullX1);
    else
        warm_due_ = true;
}

void Style::narrow_key(int edge)
{
    curve_land(frame_now_);
    int n = 1 - front_;
    sides_[n] = sides_[front_];
    Side& sd = sides_[n];
    sd.narrow = edge;
    sd.keep = edge == kPullX1 && art_list(sd) && !queue_list(sd);
    sd.bare = pr_.bare;
    sd.name_off = pr_.page_name;
    sd.hot = false;
    sd.lines = Boxes{};
    sd.ink_row[0] = sd.ink_row[1] = -1;
    sd.right_ver = 0;
    Pl& p = pl_[n];
    Pl& l = pl_[pl_of((uint16_t)(kStyL0 + n))];
    bump_page_ink(n);
    bump_rows_ink(n);
    p.keyed = p.ver;
    l.keyed = l.ver;
    narrow_ = n;
    nshow_ = 0;
    rv_.narrow = false;
    side_sync();
}

void Style::narrow_drop()
{
    if (narrow_ < 0)
        return;
    if (!busy())
        sides_[narrow_] = Side{};
    narrow_ = -1;
}

void Style::narrow_front()
{
    if (narrow_ < 0)
        return;
    front_ = narrow_;
    sq_src_ = narrow_;
    narrow_ = -1;
}

void Style::take_out(int64_t now)
{
    if (form_last().kind != Form::Menu)
        form_out(now);
    asks_[(size_t)Tab::Song] = asks_[(size_t)Tab::Notice] = TabAsk{};
    if (tab_shows(Tab::Song) || tab_shows(Tab::Notice))
        tab_out(now);
}

bool Style::form_waits(int64_t now) const
{
    auto told = [](Tab k) { return k == Tab::Song || k == Tab::Notice; };
    return tab_told() && !told(tb_.now.kind) && !told(tb_.to.kind) && form_take().kind != Form::Hold &&
           tab_blocked(now);
}

bool Style::form_showing(int64_t now) const
{
    const FormRun& r = form_take();
    bool card = r.kind == Form::Hold && (r.in_at < 0 || now < form_out_at(r));
    return card || (tab_told() && tb_.out < 0);
}

int64_t Style::form_hold_end(int64_t now) const
{
    const FormRun& r = form_take();
    if (r.kind == Form::Hold)
        return r.in_at < 0 || now < form_land(r) ? INT64_MAX : form_out_at(r);
    bool lands = tb_.turn >= 0 || now < tb_.in + ms_of(tok::rail_panelMs);
    return !tab_told() || tb_.now.kind == Tab::None || lands ? INT64_MAX : tb_.out >= 0 ? tb_.out : tab_due();
}

int64_t Style::form_wake(int64_t now) const
{
    if (form_.kind == Form::None || form_.in_at < 0)
        return -1;
    int64_t hold = form_out_at(form_), end = form_end(form_);
    return now < hold ? hold : now < end ? end : -1;
}

Style::Form Style::form_hit(const Event& e, int64_t now) const
{
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits;
    auto in = [&](Rect r) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; };
    if (in(form_rect(now)))
        return Form::Hold;
    if (tb_.now.kind == Tab::None || !in(tab_box(now)))
        return Form::None;
    Tab k = (tb_.turn >= 0 ? tb_.to : tb_.now).kind;
    return k == Tab::Song ? Form::Card : k == Tab::Hold ? Form::Hold : k == Tab::Notice ? Form::Notice : Form::None;
}

bool Style::form_at(const Event& e, int64_t now) const { return form_hit(e, now) != Form::None; }

bool Style::card_holds(int64_t now) const
{
    return form_.kind == Form::Hold && form_.drawn && form_.in_at >= 0 && now < form_end(form_);
}

const Entry& Style::dest() const
{
    if (busy() && sw_.on && sw_.goal >= 0 && viewing() && vent_.move == Move::Rest)
        return sw_.view ? vunder_ : stack_[(size_t)sw_.goal];
    if (viewing() && vent_.move != Move::Leaving)
        return vent_;
    if (busy() && sw_.on && sw_.goal >= 0)
        return stack_[(size_t)sw_.goal];
    if (busy() && stack_.size() > 1 && stack_.back().move == Move::Leaving)
        return stack_[stack_.size() - 2];
    return stack_.back();
}

bool Style::key(int side, const Entry& e)
{
    Side& sd = sides_[side];
    std::shared_ptr<const View> view = &e == &vunder_ && !vback_.empty() ? vback_.back().v : vptr_;
    bool hold = e.screen == Screen::Playlist && !lib_.lists && sd.screen == (int)e.screen && sd.item == e.item;
    Lib held;
    if (hold) {
        held = lib_;
        held.lists = sd.lib.lists;
    }
    bool finds = search_side(sd) && e.screen == Screen::Search && find_ && !find_->text.empty();
    if (finds && lib_.snap && lib_.snap->tracks() && find_->snap != lib_.snap && find_->snap == sd.lib.snap &&
        find_hits(sd, 0)) {
        hold = true;
        held = sd.lib;
    }
    const Lib& lib = hold ? held : lib_;
    bool page = sd.screen != (int)e.screen || sd.item != e.item || sd.page != e.page ||
                (e.screen == Screen::View && sd.view != view);
    if (!page && same_lib(sd.lib, lib, {sd.screen}) && (!queue_side(sd) || sd.lib.queue == lib.queue)) {
        sd.lib.lists = lib.lists;
        return false;
    }
    sd.view = e.screen == Screen::View ? view : nullptr;
    bool anew = !page && search_side(sd) && sd.find && find_ && sd.find->of != find_->of;
    sd.find = e.screen == Screen::Search ? find_ : nullptr;
    if (page) {
        sd.sign = e.shared && e.page == PageId::SvcLogin ? sgn_ : nullptr;
        sd.hot = false;
    }
    if (side == front_ && hold_at_ >= 0)
        hold_clear();
    if (fold_side(side) && !page) {
        log_info("funeos: style move rowfold ended at %lld, the lib changed\n", (long long)frame_now_);
        if (press_.side == side)
            press_drop();
    }
    if (fold_side(side))
        fold_drop();
    if (side == front_ && sd.screen >= 0 && (sd.screen != (int)e.screen || sd.key != e.key))
        cancel_touch();
    sd.screen = (int)e.screen;
    sd.item = e.item;
    sd.key = e.key;
    sd.page = e.page;
    sd.lib = lib;
    sd.find_artists.clear();
    sd.lines = Boxes{};
    sd.ink_row[0] = sd.ink_row[1] = -1;
    sd.right_ver = 0;
    artist_lay(sd);
    bool empty = (art_list(sd) || text_list(sd)) && list_size(sd) == 0;
    if (dev_page(sd) && devs_.empty())
        dev_lay(sd);
    if (page || sd.waits || empty) {
        pos64 was = sd.scroll;
        bool back = sd.waits && !empty;
        sd.waits = empty;
        int row = pick_side(sd) ? std::max(sd.view->mark, 0) / kPickAcross : -1;
        int over = row < 0 ? 0 : row_top(sd, row) + kPickSide + px_of(tok::rail_pickRing) - kScreen.y1;
        if (int aim = sd.view && row < 0 && sd.view->aim >= 0 ? view_row(sd, sd.view->aim) : -1; aim >= 0)
            over = row_top(sd, aim + 1) - kScreen.y1;
        pos64 from = over > 0 ? ((pos64)over << kFxBits) * kOne / ppu() : e.scroll;
        sd.scroll = empty ? 0 : std::clamp<pos64>(from, 0, limit_of(sd));
        if (side == front_ && (back || sd.scroll != was))
            drag_.reset();
    }
    if (anew) {
        sd.scroll = 0;
        find_home();
    }
    sd.track_x = track_title_x(sd);
    Pl& p = pl_[side];
    Pl& l = pl_[pl_of((uint16_t)(kStyL0 + side))];
    if (np_side(sd))
        next_.done &= ~kSlotRows;
    bump_page_ink(side);
    bump_rows_ink(side);
    sd.win = first_row(sd);
    sd.end = rows_shown(sd);
    ring_keys(side, page);
    if (search_side(sd))
        find_fresh(side);
    if (page) {
        p.keyed = p.ver;
        l.keyed = l.ver;
    }
    sd.shared = shared_gen_;
    return true;
}

void Style::cells_for(int side)
{
    Side& sd = sides_[side];
    if (find_old(sd))
        return;
    const Side& other = sides_[1 - side];
    bool swept = sweeps() && side == scrub_side_, alone = search_side(sd) && side == front_ && !busy();
    bool listed = !swept && !alone && other.screen >= 0 && art_list(other);
    cells_lent_ = cells_lent_ || swept;
    int from = listed ? first_row(other) : 0, theirs = listed ? rows_shown(other) : 0, first = first_row(sd);
    int last = find_end(sd);
    Item it;
    std::bitset<kCells> kept;
    auto cell_as = [&](uint32_t id, bool song, uint64_t photo) {
        int c = kCellRow;
        while (c < kCellNext && (cells_[c].id != id || cells_[c].track != song || cells_[c].photo != photo))
            c++;
        return c;
    };
    auto pic_of = [&](int r, bool& song) {
        bool got = list_item(sd, r, it);
        song = got && it.track != kNone;
        return !got ? kNone : it.photo ? it.artist : song ? it.track : it.album;
    };
    for (int r = first, n = search_side(sd) ? rows_shown(sd) : 0; r < n; r++) {
        if (!cover_row(sd, r))
            continue;
        bool song = false;
        uint32_t id = pic_of(r, song);
        int c = cell_as(id, song, it.photo);
        sd.cell[r % kArtSlots] = c < kCellNext ? c : -1;
        if (c < kCellNext)
            kept.set((size_t)c);
    }
    for (int r = first, n = rows_shown(sd); r < n; r++) {
        if (!cover_row(sd, r))
            continue;
        if (r >= last)
            break;
        bool song = false;
        uint32_t id = pic_of(r, song);
        auto taken = [&](int c) {
            if (kept.test((size_t)c))
                return true;
            for (int k = from; k < theirs; k++)
                if (cover_row(other, k) && other.cell[k % kArtSlots] == c)
                    return true;
            for (int k = 0; fm_.at != -1 && side == front_ && k < fm_.gone_n; k++)
                if (fm_.gone[k].cell == c)
                    return true;
            const Side& was = swas_.side;
            bool stands = swept && swas_.ok;
            for (int k = stands ? first_row(was) : 0; stands && k < rows_shown(was); k++)
                if (was.cell[k % kArtSlots] == c)
                    return true;
            for (int k = first; k < r; k++)
                if (cover_row(sd, k) && sd.cell[k % kArtSlots] == c)
                    return true;
            return false;
        };
        int c = cell_as(id, song, it.photo);
        for (int k = kCellRow; c == kCellNext && k < kCellNext; k++)
            if (!taken(k))
                c = k;
        sd.cell[r % kArtSlots] = c < kCellNext ? c : -1;
        if (c < kCellNext)
            want(c, id, song, 0, it.photo);
    }
}

void Style::photos_step()
{
    uint32_t rev = tiles_.photo_rev();
    const Side& sd = sides_[front_];
    if (photo_seen_ == rev || busy() || dark_ || find_old(sd))
        return;
    bool whole = true, apart = false;
    int thumb = std_px(kGridTile);
    Item it;
    bool faces = sd.screen == (int)Screen::Artists || search_side(sd);
    for (int r = first_row(sd), n = faces ? rows_shown(sd) : 0; r < n; r++) {
        int c = sd.cell[r % kArtSlots];
        if (c < 0 || !list_item(sd, r, it) || it.artist == kNone ||
            (cells_[c].photo == it.photo && (it.photo || cells_[c].id == it.album)))
            continue;
        CoverTile tile = CoverTile::None;
        if (it.photo)
            tiles_.photo(it.photo, thumb, &tile);
        else
            tiles_.get(it.album, thumb, &tile);
        auto shares = [&] {
            for (int k = first_row(sd); search_side(sd) && k < n; k++)
                if (k != r && cover_row(sd, k) && sd.cell[k % kArtSlots] == c)
                    return true;
            return false;
        };
        if (tile == CoverTile::Wait && cell_shows(c))
            whole = false;
        else if (shares())
            apart = true;
        else
            want(c, it.photo ? it.artist : it.album, false, 0, it.photo);
    }
    if (whole && apart)
        cells_for(front_);
    if (whole)
        photo_seen_ = rev;
}

int Style::cell_of(const HomeArt& h) const
{
    for (int c = kCellRecent; c < kCellPool && h.thing != Thing::None; c++)
        if (cells_[c].id == h.pic() && cells_[c].track == h.track() && cells_[c].photo == h.photo)
            return c;
    return -1;
}

Rect Style::cell_box(int cell) const
{
    Rect r = cell_rect(cell >= 0 && cell == small_.cell ? small_.host : cell);
    if (cell >= 0 && cell == small_.cell)
        return square(r.x0, r.y0, small_.side);
    if (cell < kCellHero && cells_[cell].low)
        return square(r.x0, r.y0, kHeroSide);
    return cell >= kCellPick && cell < kCellPool && !cells_[cell].card ? square(r.x0, r.y0, kRecentSide) : r;
}

void Style::recent_cells()
{
    const Songs none{};
    const Songs* all[] = {&shown_.home.songs, &shown_.home.pins, rm_.on && !rm_.swapped ? &rm_.to : &none,
                          pm_.on && !pm_.swapped ? &pm_.to : &none};
    bool heard = heard_side(sides_[front_]) || (busy() && heard_side(sides_[move_.to]));
    auto held = [&](const Cell& c) {
        return std::any_of(std::begin(all), std::end(all),
                           [&](const Songs* s) { return has_cell(*s, c); }) ||
               (heard && has_cell(heard_, c));
    };
    int end = pick_holds() ? kCellPick : kCellPool;
    for (const Songs* s : all)
        for (const HomeArt& h : *s)
            for (bool seen : {false, true})
                for (int c = kCellRecent; c < end && h.thing != Thing::None && cell_of(h) < 0; c++)
                    if (!held(cells_[c]) &&
                        (seen || ((c < kCellPick || !pick_seen(c - kCellPick)) && !has_cell(heard_, cells_[c])))) {
                        want(c, h.pic(), h.track(), 0, h.photo);
                        if (c >= kCellPick)
                            log_info("funeos: style lent cell %d to id %u track %d at %lld\n", c, (unsigned)h.pic(),
                                     (int)h.track(), (long long)frame_now_);
                    }
    const Side& sd = sides_[busy() ? move_.to : front_];
    if (busy() ? !heard_side(sd) : !heard && (rm_.on || pm_.on || tm_.to >= 0))
        return;
    for (int i = 0, n = heard_count(heard_); i < n; i++) {
        const HomeArt& h = heard_[(size_t)i];
        if (cell_of(h) >= 0 || (busy() && heard_drawn(sd, i).empty()))
            continue;
        int c = kCellRecent;
        while (c < end && (held(cells_[c]) || has_cell(heard_, cells_[c])))
            c++;
        if (c == end)
            return;
        want(c, h.pic(), h.track(), 0, h.photo);
    }
}

const HomeArt* Style::cover_of(Hit h, int i) const
{
    if (i < 0 || i >= (h == Hit::Heard ? kHeardCells : kRecentCells))
        return nullptr;
    return h == Hit::Heard ? &heard_[(size_t)i] : &covers(h == Hit::Pin)[(size_t)i];
}

bool Style::heard_ready(const Side& sd, int& cell) const
{
    for (int i = 0, n = heard_side(sd) ? heard_count(heard_) : 0; i < n; i++) {
        const HomeArt& h = heard_[(size_t)i];
        if (heard_drawn(sd, i).empty())
            continue;
        cell = cell_of(h);
        if (cell < 0 || !cover_ready(cell, cell + 1, h.pic(), h.track(), cell, h.photo))
            return false;
    }
    return true;
}

void Style::heard_take()
{
    heard_ = home_.heard;
    seq_++;
    if (!busy() && sides_[front_].screen == (int)Screen::Music)
        scroll_to_front(true);
}

void Style::heard_step()
{
    bool shown = primed_ && drawn_ &&
                 (sides_[front_].screen == (int)Screen::Music ||
                  (busy() && sides_[move_.to].screen == (int)Screen::Music));
    bool lib = std::exchange(heard_lib_, lib_gen_) != lib_gen_;
    if ((lib || !shown) && !(heard_ == home_.heard))
        heard_take();
}

std::string Style::face_name(const Side& sd) const
{
    const Snapshot* s = sd.lib.snap.get();
    return artist_side(sd) && s && artist_row(*s, sd.lib.artists.get(), sd.item)
               ? std::string(name_shown(artist_name(*s, sd.item)))
               : std::string();
}

void Style::artist_lay(Side& sd)
{
    sd.artist_rows.clear();
    sd.artist_tops = {0};
    sd.artist_lines = {0};
    sd.artist_n[0] = sd.artist_n[1] = 0;
    sd.face = 0;
    sd.face_low = false;
    const Snapshot* s = sd.lib.snap.get();
    const AlbumArtistList* l = sd.lib.artists.get();
    if (!artist_side(sd) || !s || !artist_row(*s, l, sd.item))
        return;
    std::vector<uint32_t> songs = artist_songs(*s, l, sd.item);
    int y = 0;
    auto put = [&](ArtistRow r) {
        y += px_of(r.number ? tok::rail_textPitch : tok::rail_artPitch);
        sd.artist_rows.push_back(r);
        sd.artist_tops.push_back(y);
        sd.artist_lines.push_back(sd.artist_lines.back() + (r.number ? 1 : 2));
    };
    for (uint32_t a : artist_albums(*s, l, sd.item)) {
        put({a, 0});
        sd.artist_n[0]++;
        int n = 0;
        for (uint32_t t : songs)
            if (s->track(t).album == a)
                put({t, ++n});
        sd.artist_n[1] += (uint32_t)n;
    }
    sd.face = tiles_.photo_id(artist_key(face_name(sd)));
    int side = tiles_.photo_side(sd.face);
    sd.face_low = sd.face && side >= 0 && side < kNpSide;
}

void Style::face_sync()
{
    for (int k = 0; k < 2; k++) {
        Side& sd = sides_[k];
        if (!artist_side(sd) || running() || pr_.on || (down_ && k == front_))
            continue;
        uint64_t id = tiles_.photo_id(artist_key(face_name(sd)));
        int side = tiles_.photo_side(id);
        bool low = id && side >= 0 && side < kNpSide;
        CoverTile tile = CoverTile::None;
        if (id == sd.face && low == sd.face_low)
            continue;
        if (id && id != sd.face)
            tiles_.photo(id, std_px(tok::tileL), &tile);
        if (tile == CoverTile::Wait)
            continue;
        log_info("funeos: style face side %d photo %d low %d of %d px\n", k, (int)(id != 0), (int)low, side);
        bool same = !id == !sd.face && low == sd.face_low;
        sd.face = id;
        sd.face_low = low;
        if (same)
            continue;
        sd.lines = Boxes{};
        bump_page_ink(k);
        if (k == front_ && !busy())
            scroll_to_front(true);
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
        ring_find(sd);
        bump_rows_ink(k);
    }
}

int Style::face_rise(const Side& sd) const
{
    int side = (int)(&sd - sides_), most = px_of(tok::rail_x0) - kPullX0;
    bool own = face_side(sd) && !sd.face_low && rail_names(side);
    return own ? rail_part(pull_pose(side, frame_now_).d, kRiseIn, most, kPhotoRise) : 0;
}

int Style::face_pull(const Side& sd) const
{
    int d = face_side(sd) && !sd.face_low ? pull_pose((int)(&sd - sides_), frame_now_).d : 0;
    return std::clamp(np_art().y1 - px64(sd.scroll) - px_of(tok::rail_statusH), 0, d + face_rise(sd));
}

Rect Style::face_box(const Side& sd) const
{
    Rect r = sd.face_low ? hero_art() : np_art();
    int side = r.x1 - r.x0, y = r.y0 + face_dy(sd) + face_pull(sd);
    int at = (int)(&sd - sides_), d = sd.face_low && rail_names(at) ? 0 : pull_pose(at, frame_now_).d;
    return square(r.x0, y, side * (kNpSide - d) / kNpSide);
}

bool Style::face_own(const Side& sd) const
{
    const Cell& c = cells_[face_cell_];
    return face_on_ && face_side(sd) && c.photo == sd.face && c.id == sd.item && c.low == sd.face_low;
}

void Style::face_cell()
{
    if (Side& fr = sides_[front_]; artist_side(fr) && !busy() && rows_shown(fr) != fr.end) {
        fr.end = rows_shown(fr);
        cells_for(front_);
    }
    const Side &to = sides_[busy() ? move_.to : front_], &sd = face_side(to) ? to : sides_[front_];
    face_on_ = face_side(sd);
    if (!face_on_)
        return;
    int held = tm_.to >= 0 ? tm_.np_from : -1, at = -1;
    for (bool same : {true, false})
        for (int c = kCellNp + kNpCells - 1; c >= kCellNp && at < 0; c--)
            if (c != held && c != np_cell_[0] &&
                (!same || (!cells_[c].card && cells_[c].id == sd.item && cells_[c].photo == sd.face &&
                           cells_[c].low == sd.face_low)))
                at = c;
    face_cell_ = at;
    want(at, sd.item, false, 0, sd.face);
    if (cells_[at].low != sd.face_low) {
        cells_[at] = Cell{};
        want(at, sd.item, false, 0, sd.face);
        cells_[at].low = sd.face_low;
    }
}

bool Style::face_ready(const Side& sd, int& cell) const
{
    cell = face_cell_;
    if (!sd.face)
        return true;
    return face_own(sd) && tiles_.photo_side(sd.face) >= 0 &&
           cover_ready(face_cell_, face_cell_ + 1, sd.item, false, cell, sd.face);
}

std::vector<uint32_t> Style::artist_tracks(uint32_t row, uint32_t& start) const
{
    std::vector<uint32_t> out;
    const std::vector<ArtistRow>& rows = sides_[front_].artist_rows;
    for (size_t i = 0; i < rows.size(); i++) {
        if (i == row)
            start = (uint32_t)out.size();
        if (rows[i].number)
            out.push_back(rows[i].id);
    }
    return out;
}

bool Style::find_row(int row)
{
    return row >= 0 && row < (int)std::size(kMusicScreens) && kMusicScreens[row] == Screen::Search;
}

fx Style::dev_g(const DevRun& r, int64_t now) const
{
    int ms = ms_of(tok::rail_panelMs);
    int64_t t = r.at < 0 ? ms : std::clamp<int64_t>(now - r.at, 0, ms);
    return fx_lerp(r.g0, r.dev.on ? kOne : 0, curve(Curve::Soft, fx_div(fx_int((int)t), fx_int(ms))));
}

fx Style::dev_q(int i, int64_t now) const
{
    const DevRun& r = devs_[(size_t)i];
    int ms = ms_of(tok::rail_answerMs);
    int64_t t = r.at < 0 ? ms : std::clamp<int64_t>(now - r.at, 0, ms);
    fx q = fx_lerp(r.q0, r.dev.on ? kOne : 0, curve(Curve::Level, fx_div(fx_int((int)t), fx_int(ms))));
    if (r.tap < 0)
        return q;
    int64_t d = std::clamp<int64_t>(now - r.tap, 0, 2 * ms);
    fx p = curve(Curve::Soft, fx_div(fx_int((int)(d < ms ? d : d - ms)), fx_int(ms)));
    return std::max(q, d < ms ? p : kOne - p);
}

int Style::dev_h(int i, int64_t now) const
{
    return fx_round(fx_lerp(fx_int(kDevLow), fx_int(kDevHigh), dev_g(devs_[(size_t)i], now)));
}

int Style::devs_h(int64_t now) const
{
    int h = 0;
    for (int i = 0; i < (int)devs_.size(); i++)
        h += dev_h(i, now) + kDevGap + dev_sub_h(i, now);
    return h;
}

int Style::dev_sub_h(const DevRun& r, bool last, int64_t now)
{
    int n = dev_lines(r.dev), ms = ms_of(tok::rail_panelMs);
    int to = n * px_of(tok::rail_textPitch) + (n && !last ? kDevGap : 0);
    int64_t t = r.sub_at < 0 ? ms : std::clamp<int64_t>(now - r.sub_at, 0, ms);
    return fx_round(fx_lerp(fx_int(r.sub0), fx_int(to), curve(Curve::Arrive, fx_div(fx_int((int)t), fx_int(ms)))));
}

int Style::dev_of_sub(int k) const
{
    for (DevTile DevRun::*of : {&DevRun::dev, &DevRun::subs})
        for (int i = 0; i < (int)devs_.size(); i++) {
            const DevTile& t = devs_[(size_t)i].*of;
            if (k == 0 ? t.played : k <= (int)t.verbs.size())
                return i;
        }
    return -1;
}

Rect Style::dev_sub_box(const Side& sd, int k, int64_t now) const
{
    int i = dev_of_sub(k), pitch = px_of(tok::rail_textPitch);
    if (i < 0)
        return {};
    Rect t = dev_box(sd, i, now);
    int row = k ? k - 1 + (int)devs_[(size_t)i].subs.played : 0, y = t.y1 + kDevGap + row * pitch;
    return {t.x0, y, t.x1, std::min(y + pitch, t.y1 + kDevGap + dev_sub_h(i, now))};
}

Rect Style::dev_box(const Side& sd, int i, int64_t now) const
{
    int y = px_of(tok::rail_textTop) - px64(sd.scroll);
    for (int k = 0; k < i; k++)
        y += dev_h(k, now) + kDevGap + dev_sub_h(k, now);
    return {px_of(tok::rail_contentX0), y, px_of(tok::rail_x0), y + dev_h(i, now)};
}

bool Style::devs_move(int64_t now) const
{
    return std::any_of(devs_.begin(), devs_.end(), [&](const DevRun& r) {
        return runs(r.at, now, ms_of(tok::rail_panelMs)) || runs(r.sub_at, now, ms_of(tok::rail_panelMs)) ||
               r.turn >= 0 || r.tap >= 0;
    });
}

void Style::dev_lay(const Side& sd)
{
    std::vector<DevTile> src = model(sd).tiles;
    std::stable_partition(src.begin(), src.end(), [](const DevTile& t) { return t.on; });
    devs_.clear();
    for (const DevTile& t : src)
        if ((int)devs_.size() < kDevTiles)
            devs_.push_back({t, t.on ? kOne : 0, t.on ? kOne : 0, -1, -1, t.state, -1, -1, 0, t});
}

void Style::dev_step(int64_t now)
{
    int side = dev_at();
    if (side < 0) {
        devs_.clear();
        for (std::string& s : dev_hot_)
            s.clear();
        devs_live_ = false;
        return;
    }
    bool live = std::exchange(devs_live_, primed_ && drawn_) && devs_live_, moved = false;
    std::vector<DevTile> src = model(sides_[side]).tiles;
    if (!live)
        std::stable_partition(src.begin(), src.end(), [](const DevTile& t) { return t.on; });
    std::vector<DevRun> next;
    auto find = [](auto& v, const std::string& path, auto of) {
        return std::find_if(v.begin(), v.end(), [&](const auto& t) { return of(t) == path; });
    };
    auto run_path = [](const DevRun& r) { return r.dev.path; };
    auto tile_path = [](const DevTile& t) { return t.path; };
    for (const DevRun& r : devs_)
        if (live && find(src, r.dev.path, tile_path) != src.end())
            next.push_back(r);
    for (const DevTile& t : src) {
        auto at = find(next, t.path, run_path);
        if (at == next.end()) {
            auto last = std::find_if(next.rbegin(), next.rend(), [](const DevRun& r) { return !r.dev.on; });
            DevRun r{t, t.on ? kOne : 0, t.on ? kOne : 0, -1, -1, t.state, -1, -1, 0, t};
            if ((int)next.size() < kDevTiles)
                next.push_back(std::move(r));
            else if (t.on && last != next.rend())
                *last = std::move(r);
            continue;
        }
        if (at->dev.on != t.on) {
            at->g0 = dev_g(*at, now);
            at->q0 = at->dev.on ? kOne : 0;
            at->at = now;
        }
        if (dev_lines(at->dev) != dev_lines(t)) {
            at->sub0 = dev_sub_h(*at, false, now);
            at->sub_at = now;
        }
        at->dev = t;
        if (dev_lines(t) >= dev_lines(at->subs) || at->sub_at < 0)
            at->subs = t;
    }
    int half = ms_of(tok::rail_wipeMs) / 2;
    auto wide = [&](const std::string& s) {
        return (fonts_.width64({Weight::StyleRegular, px_of(tok::rail_textValue)}, s.c_str()) + 63) / 64;
    };
    auto counts = [](const std::string& s) { return s.compare(0, 10, "Connecting") == 0; };
    for (DevRun& r : next) {
        if (r.turn < 0 && r.state != r.dev.state && counts(r.state) && counts(r.dev.state)) {
            r.state = r.dev.state;
            moved = true;
        }
        if (r.turn < 0 && r.state != r.dev.state) {
            r.turn = now;
            r.wide = std::max(wide(r.state), wide(r.dev.state));
        }
        if (r.turn >= 0 && now - r.turn >= half && now - r.turn < 2 * half)
            r.state = r.dev.state;
        if (r.turn >= 0 && now - r.turn >= 2 * half) {
            r.turn = -1;
            moved = true;
        }
    }
    int thin = dev_thin();
    for (DevRun& r : next)
        if (r.sub_at >= 0 && now - r.sub_at >= ms_of(tok::rail_panelMs)) {
            r.sub_at = -1;
            r.subs = r.dev;
            moved = true;
        }
    auto subs = [](const std::vector<DevRun>& v) {
        std::string s;
        for (const DevRun& r : v) {
            s += r.subs.played ? r.subs.song + "\n" + r.subs.artist + "\n" : std::string();
            for (const std::string& w : r.subs.verbs)
                s += w + "\t";
        }
        return s;
    };
    if (subs(next) != subs(devs_)) {
        moved = true;
        for (int s : {side, thin})
            for (int k = kDevSongSlot; s >= 0 && k <= kDevVerbSlot; k++)
                bump(pl_[pl_of((uint16_t)(kStyL0 + s))], text_slot(k));
    }
    for (size_t i = 0; i < std::max(next.size(), devs_.size()); i++) {
        bool in = i < next.size(), was = i < devs_.size();
        if (in && was && next[i].dev.name == devs_[i].dev.name && next[i].state == devs_[i].state)
            continue;
        moved = moved || in != was;
        for (int k = 0; k < 2; k++)
            for (int s : {side, thin})
                if (s >= 0)
                    bump(pl_[pl_of((uint16_t)(kStyL0 + s))], text_slot(kDevSlot + 2 * (int)i + k));
    }
    bool ran = devs_move(now);
    devs_ = std::move(next);
    for (DevRun& r : devs_)
        r.tap = r.tap >= 0 && now - r.tap >= 2 * ms_of(tok::rail_answerMs) ? -1 : r.tap;
    for (DevRun& r : devs_)
        if (r.at >= 0 && now - r.at >= ms_of(tok::rail_panelMs)) {
            r.at = -1;
            r.g0 = r.q0 = r.dev.on ? kOne : 0;
            moved = true;
        }
    bool taken[kDevHot] = {};
    for (int i = 0; i < (int)devs_.size(); i++) {
        DevRun& r = devs_[(size_t)i];
        if (!r.dev.on && dev_q(i, now) <= 0 && r.tap < 0)
            r.hot = -1;
        if (r.hot >= 0)
            taken[r.hot] = true;
    }
    for (int i = 0; i < (int)devs_.size(); i++) {
        DevRun& r = devs_[(size_t)i];
        for (int k = 0; k < kDevHot && r.hot < 0 && (r.dev.on || dev_q(i, now) > 0 || r.tap >= 0); k++)
            if (!taken[k]) {
                taken[k] = true;
                r.hot = k;
            }
        std::string text = r.dev.name + "\n" + r.state + "\n" + std::to_string(thin < 0 ? 0 : edge_of(sides_[thin]));
        if (r.hot >= 0 && dev_hot_[r.hot] != text) {
            dev_hot_[r.hot] = text;
            t_bump(kTHot + r.hot, dev_hot_rows(r.hot));
            dev_ver_ = pl_[pl_of(kStyT)].ver;
        }
    }
    if (ran || moved)
        seq_++;
    if ((ran || moved) && !busy() && side == front_)
        scroll_to_front(down_ || scroll_.pos() <= limit_of(sides_[front_]));
}

bool Style::shape(RecentMove& mv, bool heads)
{
    const Songs &o = mv.from, &n = mv.to;
    int m = 0, c = 0, first = -1, last = -1, at[kRecentCells] = {};
    bool kept[kRecentCells] = {}, grown[kRecentCells] = {};
    while (m < kRecentCells && o[m].thing != Thing::None)
        m++;
    while (c < kRecentCells && n[c].thing != Thing::None)
        c++;
    for (int j = 0, far = -1; j < c; j++) {
        at[j] = place_of(o, n[j]);
        if (at[j] < 0 || o[at[j]].top != n[j].top)
            continue;
        if (at[j] < far)
            return false;
        far = at[j];
        kept[j] = true;
    }
    for (int j = c - 1; j >= 0; j--) {
        bool same = at[j] >= 0 && !kept[j];
        for (int q = 0; q < c; q++)
            same = same && (!kept[q] || (at[q] < at[j]) == (q < j));
        kept[j] = kept[j] || same;
    }
    for (int j = 0; j < c; j++)
        if (kept[j]) {
            first = first < 0 ? j : first;
            last = j;
        }
    auto item = [&mv](const HomeArt& h, int from, int to, Way w) {
        mv.item[mv.n++] = {h, from, to, w};
        mv.r += w == Way::Shrink;
        mv.g += w == Way::Grow;
        mv.v = std::max(mv.v, std::abs(to - from));
    };
    mv.d = !heads ? 0 : first < 0 ? c : first;
    for (int j = 0; j < mv.d; j++)
        item(n[j], j - mv.d, j, Way::Slide);
    for (int j = mv.d; j < c; j++)
        grown[j] = !kept[j] && (at[j] >= 0 || j < last);
    for (int i = 0; i < m; i++) {
        int next = c, to = -1, g = 0;
        for (int q = c - 1; q >= 0; q--) {
            to = kept[q] && at[q] == i ? q : to;
            next = kept[q] && at[q] > i ? q : next;
        }
        for (int q = mv.d; q < next; q++)
            g += grown[q];
        int out = i + mv.d + g - mv.r;
        if (to >= 0)
            item(o[i], i, to, Way::Slide);
        else if (out >= kRecentCells)
            item(o[i], i, out, Way::Slide);
        else
            item(o[i], i, i, Way::Shrink);
    }
    for (int j = mv.d, g = 0; j < c; j++) {
        int in = j - mv.d - g + mv.r;
        g += grown[j];
        if (kept[j])
            continue;
        bool slides = !grown[j] && in >= kRecentCells;
        item(n[j], slides ? in : j, j, slides ? Way::Slide : Way::Grow);
        mv.t += slides;
    }
    return mv.r <= 2 && (mv.g <= 2 || !mv.v);
}

int Style::cover_plan(RecentMove& mv, bool heads, const Songs* beside, const Songs* coming) const
{
    const Songs goal = mv.to, none{};
    bool ok = shape(mv, heads), moves = mv.v || mv.r || mv.g;
    int faces = 0, pics = 0;
    for (int q = 0; ok && q < mv.n; q++) {
        const RecentItem& it = mv.item[q];
        if (it.way != Way::Slide || it.place0 < 0 || std::max(it.place0, it.place1) >= kRecentCells)
            continue;
        HomeArt& h = mv.to[it.place1];
        if (same_pic(it.art, h))
            continue;
        faces++;
        if (moves) {
            uint32_t top = h.top;
            h = it.art;
            h.top = top;
        }
    }
    const Songs* all[] = {&mv.from, &mv.to, beside ? beside : &none, coming ? coming : &none};
    for (int i = 0; i < (int)std::size(all) * kRecentCells; i++) {
        auto cell = [&all](int k) -> const HomeArt& { return (*all[k / kRecentCells])[(size_t)(k % kRecentCells)]; };
        bool seen = cell(i).thing == Thing::None;
        for (int k = 0; k < i && !seen; k++)
            seen = same_pic(cell(k), cell(i));
        pics += !seen;
    }
    mv.over = pics > kRecentPool;
    mv.still = ok && !moves;
    mv.face = mv.still && faces <= kRecentFaces;
    mv.fade = !ok || (!moves && !mv.face) || mv.over;
    if (mv.fade)
        mv.to = goal;
    return faces;
}

void Style::recent_ask(int64_t now)
{
    RecentMove mv;
    mv.on = true;
    mv.asked = now;
    mv.from = shown_.home.songs;
    mv.to = home_.songs;
    mv.linked = recent_linked();
    int faces = cover_plan(mv, true, &shown_.home.pins, pm_.on ? &pm_.to : nullptr);
    if (mv.still && fold_home()) {
        for (int i = 0; i < kRecentCells; i++)
            shown_.home.songs[i].top = home_.songs[i].top;
        return;
    }
    if (hold_at_ >= 0 && home_cover(hold_t_.hit))
        hold_clear();
    if (fold_home())
        fold_close(now);
    rm_ = mv;
    if (mv.fade)
        log_info("funeos: style move recent fade asked %lld linked %d\n", (long long)now, (int)mv.linked);
    else if (mv.face)
        log_info("funeos: style move recent face %d asked %lld linked %d\n", faces, (long long)now, (int)mv.linked);
    else
        log_info("funeos: style move recent shift d %d r %d g %d t %d v %d faces %d asked %lld linked %d\n", mv.d, mv.r,
                 mv.g, mv.t, mv.v, faces, (long long)now, (int)mv.linked);
}

bool Style::recent_ready(const Songs& s, int& cell) const
{
    for (const HomeArt& h : s) {
        if (h.thing == Thing::None)
            continue;
        cell = cell_of(h);
        if (cell < 0 || !cover_ready(cell, cell + 1, h.pic(), h.track(), cell, h.photo))
            return false;
    }
    return true;
}

bool Style::recent_moving(int64_t now) const
{
    return rm_.on && rm_.at >= 0 && rm_.frozen < 0 && (!rm_.swapped || rm_.in >= 0) && now < rm_.end;
}

void Style::recent_step(int64_t now)
{
    if (!rm_.on || rm_.frozen >= 0)
        return;
    int strip = ms_of(tok::rail_pageMs), fade = ms_of(tok::rail_answerMs), cell = -1;
    if (rm_.at < 0) {
        if (rm_.linked && tm_.at >= 0 && tm_.at >= rm_.asked) {
            rm_.at = tm_.at + ms_of(tok::rail_stripLag);
        } else if (rm_.linked && tm_.to < 0 && tm_.next < 0) {
            recent_end();
            return;
        } else if (!rm_.linked && !fold_home() && whole_(kStyArt, art_gen_) &&
                   (rm_.fade || recent_ready(rm_.to, cell) || waited(rm_.asked))) {
            rm_.at = now;
        } else if (!rm_.said && now - rm_.asked > kMoveWaitMs) {
            rm_.said = true;
            log_info("funeos: style move %s waits %lld for cell %d\n", "recent", (long long)(now - rm_.asked), cell);
        }
        if (rm_.at < 0)
            return;
        rm_.end = rm_.at + (rm_.fade || rm_.face ? fade : strip);
        seq_++;
        log_info("funeos: style move recent asked %lld at %lld end %lld\n", (long long)rm_.asked, (long long)rm_.at,
                 (long long)rm_.end);
        return;
    }
    if (rm_.fade && !rm_.swapped && now >= rm_.end) {
        fade_swap(rm_, false);
        if (rm_.to[0].thing == Thing::None)
            recent_end();
        return;
    }
    if (rm_.swapped && rm_.in < 0) {
        if (whole_(kStyArt, art_gen_) && (recent_ready(rm_.to, cell) || waited(rm_.end))) {
            rm_.in = now;
            rm_.end = now + fade;
            seq_++;
        }
        return;
    }
    if (now >= rm_.end)
        recent_end();
}

void Style::recent_end()
{
    if (!rm_.on)
        return;
    shown_.home.songs = rm_.to;
    rm_ = RecentMove{};
    home_owe();
    if (rest_at_ >= 0)
        rest_at_ = frame_now_;
    seq_++;
    log_info("funeos: style move recent landed at %lld\n", (long long)frame_now_);
}

void Style::fade_swap(RecentMove& mv, bool pin)
{
    const RecentMove& other = pin ? rm_ : pm_;
    for (int c = kCellRecent; c < kCellPool; c++)
        if (has_cell(mv.to, cells_[c]) && !has_cell(covers(!pin), cells_[c]) &&
            !(other.on && has_cell(other.to, cells_[c])))
            cells_[c] = Cell{};
    (pin ? shown_.home.pins : shown_.home.songs) = mv.to;
    home_owe();
    mv.swapped = true;
    mv.end = -1;
    seq_++;
}

void Style::pins_ask(int64_t now)
{
    PinMove mv;
    mv.on = true;
    mv.asked = now;
    mv.from = shown_.home.pins;
    mv.to = mv.want = home_.pins;
    int faces = cover_plan(mv, false, &shown_.home.songs, rm_.on ? &rm_.to : nullptr);
    mv.h0 = block_h(mv.from);
    mv.h1 = block_h(mv.to);
    if (hold_at_ >= 0 && home_cover(hold_t_.hit))
        hold_clear();
    pm_ = mv;
    log_info("funeos: style move pins %s r %d g %d t %d v %d faces %d block %d to %d asked %lld\n",
             mv.fade ? "fade" : mv.face ? "face" : "shift", mv.r, mv.g, mv.t, mv.v, faces, mv.h0, mv.h1,
             (long long)now);
}

void Style::pins_join()
{
    if (pm_.stage == PinStage::Wait) {
        int64_t asked = pm_.asked;
        pm_ = PinMove{};
        if (!(shown_.home.pins == home_.pins))
            pins_ask(asked);
        return;
    }
    if (pm_.stage != PinStage::Open)
        return;
    RecentMove mv;
    mv.on = true;
    mv.asked = pm_.asked;
    mv.end = pm_.end;
    mv.from = pm_.from;
    mv.to = home_.pins;
    cover_plan(mv, false, &shown_.home.songs, rm_.on ? &rm_.to : nullptr);
    if (mv.fade || mv.r || mv.v || !mv.g || block_h(mv.to) != pm_.h1)
        return;
    static_cast<RecentMove&>(pm_) = mv;
    pm_.want = home_.pins;
    log_info("funeos: style move pins joined g %d\n", mv.g);
}

bool Style::pins_open(int64_t now)
{
    int ms = ms_of(tok::rail_pageMs);
    bool moves = pm_.h0 != pm_.h1 && shown_.home.songs[0].thing != Thing::None;
    pm_.step = now;
    pm_.end = now + ms;
    if (pm_.h1 < pm_.h0 && !down_ && !scroll_.moving()) {
        pos64 lim = limit_of(sides_[front_]);
        moves = moves || scroll_.pos() > lim;
        scroll_.recede(lim, now, ms, Curve::Arrive);
    }
    return moves;
}

void Style::pins_step(int64_t now)
{
    if (!pm_.on || pm_.frozen >= 0 || (pm_.stage != PinStage::Wait && now < pm_.end))
        return;
    int fade = ms_of(tok::rail_answerMs), cell = -1;
    bool art = whole_(kStyArt, art_gen_), ready = art && (recent_ready(pm_.to, cell) || waited(pm_.asked));
    auto run = [&] {
        pm_.stage = PinStage::Covers;
        pm_.at = now;
        pm_.end = now + (pm_.face ? fade : ms_of(tok::rail_pageMs));
    };
    switch (pm_.stage) {
    case PinStage::Wait: {
        int foot = home_end() + std::max(pm_.h0, pm_.h1) - px64(sides_[front_].scroll);
        bool above = foot <= px_of(tok::rail_statusH);
        if (!pins_calm() || !art || !(ready || pm_.over || (pm_.fade && !above))) {
            if (!pm_.said && now - pm_.asked > kMoveWaitMs) {
                pm_.said = true;
                log_info("funeos: style move %s waits %lld for cell %d\n", "pins", (long long)(now - pm_.asked), cell);
            }
            return;
        }
        if (above) {
            pins_take();
            return;
        }
        if (pm_.fade) {
            pm_.stage = PinStage::Out;
            pm_.at = now;
            pm_.end = now + fade;
        } else if (pm_.h1 > pm_.h0 && pins_open(now)) {
            pm_.stage = PinStage::Open;
        } else {
            run();
        }
        break;
    }
    case PinStage::Open:
        if (!ready)
            return;
        run();
        break;
    case PinStage::Covers:
        if (pm_.h1 >= pm_.h0 || !pins_open(now)) {
            pins_end();
            return;
        }
        pm_.stage = PinStage::Close;
        break;
    case PinStage::Close:
        pins_end();
        return;
    case PinStage::Out:
        fade_swap(pm_, true);
        pm_.stage = pins_open(now) ? PinStage::Gap : PinStage::In;
        if (pm_.stage == PinStage::In)
            pm_.end = -1;
        break;
    case PinStage::Gap:
    case PinStage::In:
        pm_.stage = PinStage::In;
        if (pm_.in >= 0 || pm_.to[0].thing == Thing::None) {
            pins_end();
            return;
        }
        if (!ready)
            return;
        pm_.in = now;
        pm_.end = now + fade;
        break;
    }
    seq_++;
    log_info("funeos: style move pins stage %d asked %lld at %lld end %lld\n", (int)pm_.stage, (long long)pm_.asked,
             (long long)now, (long long)pm_.end);
}

void Style::pins_take()
{
    int dy = pm_.h1 - pm_.h0;
    pins_end();
    if (!drawn_)
        return;
    Side& sd = sides_[front_];
    pos64 by = (pos64)dy * kOne * kOne / ppu(), lim = limit_of(sd);
    if (by > 0)
        scroll_.set_limit(lim);
    scroll_.carry(by, by, by);
    scroll_.set_limit(lim);
    sd.scroll = scroll_.pos();
    log_info("funeos: style move pins taken above the fold, scroll by %d to %lld limit %lld\n", dy,
             (long long)sd.scroll, (long long)lim);
}

void Style::pins_end()
{
    if (!pm_.on)
        return;
    shown_.home.pins = pm_.to;
    pm_ = PinMove{};
    home_owe();
    if (rest_at_ >= 0)
        rest_at_ = frame_now_;
    seq_++;
    log_info("funeos: style move pins landed at %lld\n", (long long)frame_now_);
}

Rect Style::recent_whole(bool pin, Thing thing, uint32_t id, int64_t now) const
{
    RecentPart parts[kRecentDraws];
    Rect at;
    int hits = 0;
    for (int i = 0, n = recent_parts(pin, now, parts); i < n; i++)
        if (parts[i].art.thing == thing && parts[i].art.id == id && hits++ == 0 && !parts[i].goes)
            at = home_drawn(sides_[front_], parts[i].at);
    return hits == 1 && at.x1 - at.x0 == kRecentSide && at.y1 - at.y0 == kRecentSide ? at : Rect{};
}

int Style::copies(uint16_t* out, int cap) const
{
    bool moves = busy() && !wipes();
    int n = 0;
    if (swas_.ok && rows_wait(frame_now_)) {
        uint16_t rows = (uint16_t)(kStyL0 + scrub_side_);
        if (n < cap && whole_(rows, pl_[pl_of(rows)].ver))
            out[n++] = rows;
        if (n < cap && !(swas_.covers & covers_owed()) && whole_(kStyArt, art_gen_))
            out[n++] = kStyArt;
        return n;
    }
    int to = moves ? move_.to : front_;
    const Side& sd = sides_[to];
    uint16_t ids[] = {(uint16_t)(kStyP0 + to), (uint16_t)(kStyL0 + to), kStyT};
    if (sw_.head)
        std::swap(ids[0], ids[1]);
    int most = sd.screen == (int)Screen::Np || lyric_side(sd) || dev_page(sd) ? 3 : 2;
    for (int i = 0; moves && i < most && n < cap; i++)
        if (!(lyric_side(sd) && ids[i] == kStyL0 + to) && whole_(ids[i], pl_[pl_of(ids[i])].ver))
            out[n++] = ids[i];
    uint16_t rows = (uint16_t)(kStyL0 + front_);
    if (fm_.at == -2 && !moves && n < cap && whole_(rows, pl_[pl_of(rows)].ver))
        out[n++] = rows;
    if ((moves || tm_.to >= 0 || fm_.at == -2) && n < cap && whole_(kStyArt, art_gen_))
        out[n++] = kStyArt;
    return n;
}

void Style::side_cells(const Side& sd, std::bitset<kCells>& out) const
{
    auto add = [&](int c) {
        if (c >= 0 && cell_shows(c))
            out.set((size_t)c);
    };
    Screen sc = (Screen)sd.screen;
    bool on_np = sc == Screen::Np, on_home = sc == Screen::Home, cuts = on_home && !pull_due();
    auto all = [&](const Songs& s, bool pin) {
        for (int i = 0; i < (int)s.size(); i++)
            if (!cuts || !home_drawn(sd, cover_art(pin, i)).empty())
                add(cell_of(s[(size_t)i]));
    };
    if (on_np) {
        add(np_cell_[0]);
        add(tm_.to >= 0 ? tm_.np_from : -1);
        for (int i : {line_slot_, tm_.to, rv_.to})
            for (int k = 0, n = i < 0 ? 0 : std::min(set_rows(slots_[i].now), pull_due() ? kNextRows : kNextRest);
                 k < n; k++)
                if (row_song(slots_[i].now, k))
                    add(next_cell(slots_[i].now.ahead[k].track));
    }
    if (cuts ? !home_drawn(sd, hero_art()).empty() : on_home || (on_np && pull_due())) {
        add(hero_cell_[0]);
        add(tm_.to >= 0 ? tm_.hero_from : -1);
    }
    if (on_home || (on_np && nine_on()))
        all(shown_.home.songs, false);
    if (on_home) {
        all(shown_.home.pins, true);
        if (rm_.on)
            all(rm_.to, false);
        if (pm_.on)
            all(pm_.to, true);
    }
    if (hero_side(sd))
        add(hero_cell(sd));
    if (lyric_side(sd)) {
        add(hero_cell_[0]);
        add(tm_.to >= 0 ? tm_.hero_from : -1);
    }
    if (face_own(sd))
        add(face_cell_);
    for (int k = art_list(sd) ? first_row(sd) : 0, n = art_list(sd) ? rows_shown(sd) : 0; k < n; k++)
        if (int c = sd.cell[k % kArtSlots]; cover_row(sd, k) && c >= kCellRow)
            add(c);
    for (int i = 0, n = heard_side(sd) ? heard_count(heard_) : 0; i < n; i++)
        if (!heard_drawn(sd, i).empty())
            add(cell_of(heard_[(size_t)i]));
    if (pick_side(sd))
        for (int i = first_row(sd) * kPickAcross, n = std::min(pick_count(sd), i + kPickCells); i < n; i++)
            if (pick_[pick_slot(i)].item == i)
                add(kCellPick + pick_slot(i));
}

Rect Style::left_box(bool rows) const
{
    Rect box{}, left[kCells];
    int n = 0, top = kArtH;
    if (!copied_)
        return box;
    std::bitset<kCells> shown;
    const bool pages = !lk_.on || lock_moves() || (tm_.to >= 0 && tm_.at >= 0);
    for (int c : {hero_cell_[0], tm_.to >= 0 ? tm_.hero_from : -1})
        if (lk_.on && c >= 0 && cell_shows(c))
            shown.set((size_t)c);
    for (int i = 0; pages && i < 2; i++)
        if (rows && (i == front_ || (busy() && (i == move_.from || i == move_.to))))
            side_cells(sides_[i], shown);
        else if (int c = !rows && queue_side(sides_[i]) ? hero_cell(sides_[i]) : -1; c >= 0 && cell_shows(c))
            shown.set((size_t)c);
    if (pages && busy() && move_.pic)
        for (int c : {flight_cell(), move_.land, move_.near, move_.far})
            if (c >= 0 && cell_shows(c))
                shown.set((size_t)c);
    for (int c = 0; c < kCells; c++)
        if (Rect r = shown[(size_t)c] ? cell_box(c) : Rect{}; !r.empty() && !copied_(kStyArt, r)) {
            while (r.y1 - r.y0 > kCopyMost && copied_(kStyArt, {r.x0, r.y0, r.x1, r.y0 + kCopyMost}))
                r.y0 += kCopyMost;
            top = std::min(top, r.y0);
            left[n++] = r;
        }
    for (int i = 0; i < n; i++) {
        Rect r = left[i];
        if (r.y0 == top)
            r.y1 = std::min(r.y1, top + kCopyMost);
        if (r.y1 <= top + kCopyMost)
            box = box.empty() ? r : box.unite(r);
    }
    return box;
}

bool Style::covers_next() const
{
    const Rect left = left_box();
    return !left.empty() && (rows_wait(frame_now_) || copied_(kStyArt, {0, 0, kArtW, left.y0}));
}

bool Style::art_copied(int64_t asked) const
{
    Rect box = waited(asked) ? Rect{} : left_box(!sw_.head);
    if (!box.empty() && copy_ask_ && !copy_ask_(kStyArt, art_gen_, box) && art_whole_ != art_gen_)
        copy_ask_(kStyArt, art_whole_, box);
    return box.empty();
}

bool Style::side_whole(int side, uint16_t& id, uint32_t& v) const
{
    const uint16_t ids[] = {(uint16_t)(kStyP0 + side), (uint16_t)(kStyL0 + side), kStyT};
    bool lines = lyric_side(sides_[side]);
    int n = sides_[side].screen == (int)Screen::Np || lines || dev_page(sides_[side]) ? 3 : 2;
    for (int i = 0; i < n; i++) {
        id = lines && i == 1 ? kStyText2 : ids[i];
        v = pl_[pl_of(id)].ver;
        if (!whole_(id, v))
            return false;
    }
    if (kb_side(sides_[side]) && !keys_.ready) {
        id = (uint16_t)(kStyP0 + side);
        return false;
    }
    if (move_.kind == Kind::In || sw_.head) {
        id = kStyText2;
        v = pl_[kPlText2].ver;
        if (!whole_(id, v))
            return false;
    }
    id = kStyArt;
    v = art_gen_;
    return (!move_.pic && move_.kind != Kind::In && sides_[side].screen != (int)Screen::Np &&
            !heard_side(sides_[side]) && !artist_side(sides_[side]) && !queue_side(sides_[side])) ||
           (sw_.head && head_up()) || whole_(id, v);
}

bool Style::head_up() const
{
    const Side& q = queue_side(sides_[move_.from]) ? sides_[move_.from] : sides_[move_.to];
    for (int c : {np_cell_[0], queue_side(q) ? hero_cell(q) : hero_cell_[0]})
        if (c >= 0 && cell_shows(c) && cells_[c].ver > art_whole_)
            return false;
    const Now& n = slots_[line_slot_].now;
    for (int k = 0; k < std::min(set_rows(n), kNextRest); k++)
        if (int c = row_song(n, k) ? next_cell(n.ahead[k].track) : -1;
            c >= 0 && cell_shows(c) && cells_[c].ver > art_whole_)
            return false;
    return true;
}

bool Style::rows_wait(int64_t now) const
{
    if (scrub_since_ < 0 || scrub_at_ < 0 || busy() || front_ != scrub_side_ ||
        (!scrub_on_ && (scroll_.moving() || drag_.state() == Gesture::State::Vertical)))
        return false;
    return now - scrub_since_ < (swas_.ok ? kRowsStandMs : kRowsWaitMs) && sweep_owes();
}

bool Style::sweep_owes() const
{
    if (pl_[pl_of((uint16_t)(kStyL0 + scrub_side_))].whole < scrub_rows_ || pl_[kPlText2].whole < scrub_ver_)
        return true;
    return (swas_.covers & covers_owed()) != 0;
}

uint32_t Style::covers_owed() const
{
    const Side& sd = sides_[scrub_side_];
    uint32_t up = whole_(kStyArt, art_gen_) ? art_gen_ : art_whole_, owed = 0;
    for (int first = first_row(sd), k = first, n = art_list(sd) ? rows_shown(sd) : 0; k < n; k++)
        if (int i = sd.cell[k % kArtSlots]; i >= 0 && cover_row(sd, k))
            if (const Cell& c = cells_[i]; c.owed || (c.art && c.ver > up))
                owed |= 1u << (k - first);
    return owed;
}

void Style::whole_read(uint16_t id)
{
    int i = pl_of(id);
    if (i < 0)
        return;
    Pl& p = pl_[i];
    uint32_t h = held_(id, p.ver);
    p.whole = h > 0 && h >= p.keyed && h <= p.ver ? h : 0;
}

void Style::glyphs_ask()
{
    const Side& sd = sides_[scrub_side_];
    if (!std::exchange(glyphs_due_, false) || !art_list(sd) || artist_side(sd))
        return;
    Item it;
    for (int r = first_row(sd), n = rows_shown(sd); r < n; r++)
        if (list_item(sd, r, it) && !it.tracked) {
            RowFit rf = row_fit(sd, it, 0);
            fonts_.warm(rf.title, rf.line.c_str(), Need::Visible);
            fonts_.warm(rf.sub, rf.sub_line.c_str(), Need::Visible);
        }
}

bool Style::scrub_waits(int64_t now)
{
    swas_.shown = false;
    if (scrub_since_ < 0 || busy() || front_ != scrub_side_)
        return false;
    whole_read((uint16_t)(kStyL0 + scrub_side_));
    whole_read(kStyText2);
    if (!std::exchange(swas_.asked, true)) {
        swas_.covers = covers_owed();
        glyphs_due_ = true;
    }
    if (rows_wait(now))
        return true;
    if (now - scrub_since_ < kRowsWaitMs || !sweep_owes() || std::exchange(swas_.said, true))
        return false;
    const Side& sd = sides_[scrub_side_];
    const Pl& p = pl_[pl_of((uint16_t)(kStyL0 + scrub_side_))];
    uint32_t owed = swas_.covers & covers_owed();
    std::string rows, covers;
    for (int k = first_row(sd); k < rows_shown(sd); k++) {
        bool gone = false;
        for (int l = 0; l < row_quads(sd, k); l++)
            gone = gone || row_old(p, row_slot(sd, k, l), art_list(sd) && !artist_side(sd));
        rows += gone ? " " + std::to_string(k) : "";
        covers += owed >> (k - first_row(sd)) & 1 ? " " + std::to_string(k) : "";
    }
    log_info("funeos: style scrub shown short after %lld ms, old list %d, rows%s, covers%s, letter %d\n",
             (long long)(now - scrub_since_), (int)swas_.ok, rows.empty() ? " none" : rows.c_str(),
             covers.empty() ? " none" : covers.c_str(), (int)(pl_[kPlText2].whole < scrub_ver_));
    return false;
}

bool Style::scrub_turn()
{
    if (!swas_.ok)
        return false;
    Pl& p = pl_[pl_of((uint16_t)(kStyL0 + scrub_side_))];
    std::swap(sides_[scrub_side_], swas_.side);
    std::swap(p.ver, swas_.ver);
    std::swap(p.whole, swas_.whole);
    std::swap(p.fresh, swas_.fresh);
    std::swap(scrub_ver_, swas_.letter);
    std::swap(scrub_at_, swas_.at);
    std::swap(scrub_slot_, swas_.slot);
    std::swap(scrub_low_, swas_.low);
    swas_.shown = true;
    return true;
}

bool Style::part_waits() const
{
    if (drawn_ && rows_wait(frame_now_))
        return true;
    const Pl& d = pl_[kPlD];
    bool form = form_.kind != Form::None && form_.drawn && (form_.in_at < 0 || form_.swap);
    bool pull = pr_.on && pr_.laid && !pr_.sc.moving() && d.whole < d.ver;
    bool tab = std::any_of(std::begin(asks_), std::end(asks_), [](const TabAsk& a) { return a.wait >= 0; });
    if (lk_.on && up_)
        return form || pull || tab || d.whole < d.ver;
    if (!drawn_ || scroll_.moving() || drag_.state() == Gesture::State::Vertical)
        return false;
    bool covers = (rv_.to >= 0 && rv_.at < 0) || covers_wait();
    bool word = wt_.turned && wt_.back < 0;
    return form || pull || covers || tab || word || (kb_.on && kb_.at < 0) || text2_waits() ||
           curve_waits() || text_left_ || art_left_ || fm_.at == -2 || rows_short(sides_[front_]);
}

bool Style::covers_wait() const
{
    return (pm_.on && pm_.frozen < 0 && pm_.stage == PinStage::Wait) ||
           (rm_.on && !rm_.linked && rm_.frozen < 0 && (rm_.at < 0 || (rm_.swapped && rm_.in < 0)));
}

bool Style::wait_ids(uint16_t* out, int& n) const
{
    n = 0;
    const Pl& d = pl_[kPlD];
    if (busy() || (tm_.to >= 0 && tm_.at < 0) || (form_.kind == Form::Menu && form_.drawn && form_.in_at < 0) ||
        (pr_.on && pr_.laid && !pr_.sc.moving() && d.whole < d.ver) || (lk_.on && d.whole < d.ver) ||
        rows_wait(frame_now_))
        return true;
    bool tab = std::any_of(std::begin(asks_), std::end(asks_), [](const TabAsk& a) { return a.wait >= 0; });
    bool rows = rv_.to >= 0 && rv_.at < 0;
    bool lent = pic_.on && !pic_.up;
    bool word = wt_.turned && wt_.back < 0, np = sides_[front_].screen == (int)Screen::Np;
    if (text2_waits() || tab || form_.swap || lent || (word && !np) || (sweeps() && pl_[kPlText2].whole < scrub_ver_))
        out[n++] = kStyText2;
    if (lent)
        out[n++] = (uint16_t)(kStyL0 + pic_.side);
    else if (curve_waits())
        out[n++] = (uint16_t)(kStyP0 + front_);
    if (word && np && !rows)
        out[n++] = kStyT;
    if (rows) {
        out[n++] = kStyT;
        out[n++] = (uint16_t)(kStyL0 + front_);
        if (rv_.narrow && narrow_ >= 0)
            out[n++] = (uint16_t)(kStyL0 + narrow_);
    } else if ((text_left_ || fm_.at == -2 || rows_short(sides_[front_])) && !lent) {
        out[n++] = (uint16_t)(kStyL0 + front_);
    }
    if (rows || covers_wait() || art_left_)
        out[n++] = kStyArt;
    return false;
}

bool Style::lent_waits() const
{
    return move_.kind == Kind::Back && sides_[move_.to].screen == (int)Screen::Home && !waited(move_.asked);
}

bool Style::grow_ready(const Now& nw, int& cell) const
{
    const Side& sd = sides_[move_.to];
    if (waited(move_.asked))
        return true;
    if (queue_side(sd) && sd.lib.queue &&
        !cover_ready(kCellHero, kCellAlbum, sd.lib.queue->head.track, true, cell))
        return false;
    if (move_.kind == Kind::In) {
        const Now& hn = slots_[line_slot_].now;
        const Cell& hc = cells_[hero_cell_[0]];
        bool card = !hc.card || hc.full || hc.failed;
        if (!card)
            cell = hero_cell_[0];
        return card && cover_ready(kCellHero, kCellAlbum, hn.valid && !hn.phone ? hn.track : kNone, true, cell) &&
               recent_ready(shown_.home.songs, cell) && recent_ready(shown_.home.pins, cell);
    }
    if (heard_side(sd) && !heard_ready(sd, cell))
        return false;
    if (artist_side(sd) && !face_ready(sd, cell))
        return false;
    if (move_.face && move_.pic && move_.kind == Kind::Push)
        return true;
    if (lent_waits()) {
        for (const Songs* s : {&shown_.home.songs, &shown_.home.pins})
            for (const HomeArt& h : *s)
                if (int c = cell_of(h); c >= kCellPick && c < kCellPool &&
                                        !cover_ready(c, c + 1, h.pic(), h.track(), cell, h.photo))
                    return false;
        return true;
    }
    if (move_.pic && move_.land >= 0) {
        const Cell& c = cells_[move_.land];
        return cover_ready(move_.land, move_.land + 1, c.id, c.track, cell, c.photo);
    }
    bool np = move_.kind == Kind::Push && sd.screen == (int)Screen::Np;
    if (!move_.pic && !np)
        return true;
    np = np || move_.cell == kCellNp;
    if (np && sd.screen == (int)Screen::Album) {
        int own = -1;
        const Cell& fly = cells_[np_flight()];
        uint32_t id = tm_.to >= 0 ? (fly.card ? kNone : fly.id) : nw.valid && !nw.phone ? nw.track : kNone;
        return cover_ready(kCellNp, kCellHero, id, true, cell) &&
               cover_ready(kCellAlbum, kCellAlbum + 1, sd.item, false, own);
    }
    bool pl = sd.screen == (int)Screen::Playlist && sd.lib.snap && sd.lib.lists &&
              sd.item < sd.lib.lists->lists.size();
    uint32_t id = np                                ? (nw.valid && !nw.phone ? nw.track : kNone)
                  : sd.screen == (int)Screen::Album ? sd.item
                  : pl                              ? list_album(*sd.lib.snap, sd.lib.lists->lists[sd.item])
                                                    : kNone;
    if (np && !nw.valid && nine_on() && nine_rect(np_art(), 1).empty())
        id = lone_track();
    if (np)
        return cover_ready(kCellNp, kCellHero, id, true, cell);
    return cover_ready(kCellAlbum, kCellAlbum + 1, id, false, cell);
}

void Style::two_covers()
{
    int np = sides_[move_.from].screen == (int)Screen::Np ? move_.from : move_.to;
    const Side& o = sides_[1 - np];
    if (!move_.pic || sides_[np].screen != (int)Screen::Np)
        return;
    bool hero = o.screen == (int)Screen::Album ||
                (o.screen == (int)Screen::Playlist && same_rect(move_.rest, hero_art()));
    bool row = art_list(o) && o.screen != (int)Screen::Songs && !queue_list(o) && o.rings && o.ring_row >= 0;
    int song = np_flight(), album = hero ? kCellAlbum : row ? o.cell[o.ring_row % kArtSlots] : -1;
    const Cell& c = cells_[song];
    if (album < 0 || !c.track || c.key || !cell_shows(song) || !cell_shows(album) || !tiles_.own_art(c.id))
        return;
    move_.near = np == grow_from() ? song : album;
    move_.far = np == grow_from() ? album : song;
}

bool Style::cover_none(int cell, bool late) const
{
    if (cell < 0 || cells_[cell].owed || !cells_[cell].track || cells_[cell].key)
        return false;
    const Image* img = nullptr;
    uint64_t key = 0;
    int thumb = cell < kCellHero ? std_px(kNpArt) : cell >= kCellRow ? std_px(kGridTile) : std_px(tok::tileL);
    CoverTile is = tiles_.cover(cells_[cell].id, thumb, false, img, key);
    return is == CoverTile::None || (late && is == CoverTile::Wait);
}

bool Style::cover_ready(int c0, int c1, uint32_t id, bool track, int& cell, uint64_t photo) const
{
    if (id == kNone)
        return true;
    for (int c = c0; c < c1; c++) {
        const Cell& cl = cells_[c];
        if (cl.id != id || cl.track != track || cl.photo != photo || cl.card || cl.owed)
            continue;
        cell = c;
        return cl.art || cl.lost || cl.failed || cl.bare ||
               ((!art_owed_ || art_holds_) && !tiles_.visible_pending());
    }
    return false;
}

bool Style::flight_veiled() const
{
    return sides_[grow_from()].screen == (int)Screen::Home && move_.hit == Hit::Hero;
}

int Style::length(Kind k) const
{
    if (k == Kind::In)
        return ms_of(tok::rail_answerMs) + bands_ms();
    if (k == Kind::Out)
        return ms_of(tok::rail_bandLead) + ms_of(tok::rail_bandMs) + ms_of(tok::rail_answerMs);
    return k == Kind::Rows ? li_.end : ms_of(tok::rail_pageMs);
}

int Style::come_lat(int64_t now) const
{
    if (move_.tile >= 0)
        return move_.tile;
    Rect r = move_.src;
    bool row = !r.empty() || (press_.carry && press_.side == move_.from && press_band(now, r));
    return row ? std::clamp((r.y0 + r.y1) / 2, px_of(tok::rail_statusH), kPortraitH - 1)
               : px_of(tok::rail_headerBaseline);
}

void Style::ask(Kind k, int64_t now)
{
    if (lyr_.on && lyric_side(sides_[front_])) {
        lyric_unhold();
        if (tm_.at >= 0)
            track_land(now);
        lyric_pay(now);
    }
    sk_.at = -1;
    hold_clear();
    if (scrub_on_)
        drag_.reset();
    scrub_end(now);
    map_end(now);
    curve_land(now);
    if (k == Kind::In || k == Kind::Out || !quest_wants() || valuing())
        pull_close(now);
    if (side_warm(now))
        narrow_drop();
    if (narrow_ >= 0) {
        sides_[narrow_].narrow = false;
        narrow_ = -1;
        menu_out(now);
    }
    if (k == Kind::Push && press_.side == front_ && press_.row >= 0 && !press_.keep)
        press_drop();
    move_ = PageMove{};
    bool answers = pr_.ask || runs(ans_end_, now, ms_of(tok::rail_pageMs));
    if (int y = std::exchange(ans_y_, -1); answers && k != Kind::Back && k != Kind::In && k != Kind::Out)
        move_.tile = y;
    move_.kind = k;
    move_.asked = now;
    move_.from = front_;
    move_.to = wipes() ? front_ : 1 - front_;
    bar_t_ = rest_at_ >= 0 ? now - rest_at_ : -1;
    rest_at_ = -1;
    if (tm_.at >= 0)
        track_land(now);
    rows_land(now);
    drag_stop(now, false);
    if (rm_.on && rm_.frozen < 0)
        rm_.frozen = now;
    if (pm_.on && pm_.frozen < 0)
        pm_.frozen = now;
}

void Style::screen_out(uint32_t ground, int64_t now)
{
    land(now);
    scroll_.stop();
    ask(Kind::Out, now);
    move_.ground = ground;
    due_ = VolDue{};
    if (form_next_.kind != Form::None)
        form_out(now);
    form_out(now);
    if (line_span_ >= 0 && line_at_ >= 0 && line_fade_ < 0) {
        line_left_ = line_left(board::kKeySpans[(size_t)line_span_], false);
        line_fade_ = now;
        line_own_ = false;
    }
    if (sb_.span >= 0 && sb_.gone < 0)
        sb_.gone = now;
    int64_t from = tb_.turn >= 0 ? tb_.turn + ms_of(tok::rail_wipeMs) : tb_.out >= 0 ? tb_.out : now;
    int64_t gone = tb_.now.kind == Tab::None ? now : from + ms_of(tok::rail_panelMs);
    tab_out(now);
    for (TabAsk& a : asks_)
        a = TabAsk{};
    move_.at = std::max(now, gone - (length(Kind::Out) - ms_of(tok::rail_answerMs)));
    move_.end = move_.at + length(Kind::Out);
    seq_++;
    log_info("funeos: style move %s %d to %d asked %lld at %lld end %lld\n", kKindName[(int)Kind::Out],
             sides_[front_].screen, sides_[front_].screen, (long long)move_.asked, (long long)move_.at,
             (long long)move_.end);
}

void Style::screen_in(uint32_t ground, int64_t now)
{
    land(now);
    ask(Kind::In, now);
    move_.ground = ground;
    in_by_.clear();
    seq_++;
}

int64_t Style::in_wake(int64_t now) const
{
    int64_t at = -1;
    auto add = [&](bool waits, int64_t asked) {
        if (int64_t end = asked + kMoveWaitMs + 1; waits && asked >= 0 && now < end && (at < 0 || end < at))
            at = end;
    };
    add((move_.kind == Kind::In || busy()) && move_.at < 0, move_.asked);
    add(tm_.to >= 0 && tm_.at < 0, tm_.asked);
    add(pr_.given, pr_.last);
    add(rv_.to >= 0 && rv_.at < 0, rv_.asked);
    add(rm_.on && rm_.at < 0, rm_.asked);
    add(rm_.on && rm_.swapped && rm_.in < 0, rm_.end);
    add(pm_.on && pm_.stage == PinStage::Wait, pm_.asked);
    auto wake = [&](int64_t t) { at = at < 0 ? t : std::min(at, t); };
    if (kb_.on && kb_.at < 0 && kb_.held >= 0 && keys_.ready)
        wake(std::max(now + 1, kb_.held + kCopyRest));
    if (find_narrow(sides_[front_]))
        wake(std::max(now + 1, find_rest_));
    return at;
}

bool Style::finger_leads() const
{
    return scrub_on_ || rd_.on || mp_.on || qu_.slides || (down_ && cdrag_.on);
}

const char* Style::motion_term(int64_t now, bool shown, bool* idle) const
{
    bool form = form_.kind != Form::None && form_.drawn && form_.in_at >= 0 &&
                (now < form_land(form_) || (now >= form_out_at(form_) && now < form_end(form_)));
    form = form || tab_moves(now);
    bool follows = sw_.on && (sw_.at >= 0 || sw_.asked >= 0 || (sw_.goal >= 0 && !sw_.seen) ||
                              runs(sw_.moved, now, kSwipeStill));
    follows = follows || (lk_.on && (lk_.at >= 0 || lk_.due || runs(lk_.moved, now, kSwipeStill)));
    if ((running() && !sw_.on && now < move_.end) || follows || (tm_.at >= 0 && now < tm_.end) ||
        glass_moves(now) || (rv_.at >= 0 && now < rv_.end) || lyric_moves(now) || cover_runs(now) || form ||
        recent_moving(now) || pins_moving(now))
        return "style move";
    if (runs(turn_at_, now, px_of(tok::rail_answerMs)) || runs(veil_at_, now, px_of(tok::rail_panelMs)) ||
        runs(mark_at_, now, ms_of(tok::rail_pageMs)) || answering(now) || scroll_.moving() || press_moving(now) ||
        devs_move(now) || runs(dragged_, now, kSwipeStill) || finger_leads() || wt_.step >= 0 || wt_.box >= 0 ||
        key_leads())
        return "style answer";
    if (kb_.at >= 0 && kb_moving(now))
        return "style keys";
    if (shown && rest_at_ >= 0 && !busy() &&
        ((idles() && !menu_full(now)) || (!held_still_ && busy_side(sides_[front_]))) && !bar_rests(now)) {
        if (idle)
            *idle = true;
        return "style idle";
    }
    return nullptr;
}

#if FD_DEVCTL || !defined(FD_ALSA)
std::string Style::state_line(int64_t now) const
{
    static const char* const kScreenName[] = {"home",     "music",      "albums", "artists",      "songs",
                                              "genres",   "folders",    "playlists", "audiobooks", "album",
                                              "np",       "shared",     "artistalbums", "genrealbums", "playlist",
                                              "queue",    "search",     "lyrics", "view"};
    static_assert(std::size(kScreenName) == (size_t)Screen::View + 1, "every screen has a name");
    static_assert(std::size(kKindName) == (size_t)Kind::Rows + 1, "every move kind has a name");
    std::string s = "style";
    for (size_t i = 0; i < stack_.size(); i++)
        s += (i ? "," : " ") + std::string(kScreenName[(int)stack_[i].screen]);
    bool settled =
        !busy() && tm_.to < 0 && rv_.to < 0 && !rm_.on && !pm_.on && !devs_move(now) &&
        !scroll_.moving() && !answering(now);
    char b[224];
    snprintf(b, sizeof b, " move %s at %lld end %lld track at %lld end %lld answer %d scroll %lld moving %d settled %d",
             kKindName[(int)move_.kind], (long long)move_.at, (long long)move_.end, (long long)tm_.at,
             (long long)tm_.end, (int)answering(now), (long long)scroll_.pos(), (int)scroll_.moving(), (int)settled);
    return s + b + (viewing() ? " view " + std::to_string(vent_.key) : std::string()) +
           (bshow_.on ? " bar " + std::to_string(bshow_.key) : std::string());
}
#endif

std::string Style::keys_line() const
{
    const Roles& r = roles_;
    char pick[16] = "none";
    for (const KeyPick& p : picks_)
        if (tint_art_ && p.seen && p.art == tint_art_ && !p.absent)
            snprintf(pick, sizeof pick, "%06x", (unsigned)key_hex(p.lab));
    uint32_t fill = r.fill_a >= 256 ? r.fill : mix(r.fill, (r.fill_a * 100 + 128) / 256, r.rail);
    char b[384];
    snprintf(b, sizeof b,
             "%s %s %s cover %016llx pick %s dark %06x text2 %06x line %06x track %06x key %06x rail %06x card %06x "
             "toast %06x accent %06x lit %06x onkey %06x artist %06x fill %06x seek %06x onkey/fill %.2f "
             "seek/accent %.2f seek/dark %.2f",
             scheme_ == ColorScheme::Teal ? "teal" : "red", black_ ? "black" : "gray", dynamic_ ? "on" : "off",
             (unsigned long long)tint_art_, pick, (unsigned)r.dark, (unsigned)r.text2, (unsigned)r.line,
             (unsigned)r.track, (unsigned)r.key, (unsigned)r.rail, (unsigned)r.card, (unsigned)r.toast,
             (unsigned)r.accent, (unsigned)r.on_accent, (unsigned)r.on_key, (unsigned)r.toast_sub, (unsigned)fill,
             (unsigned)r.seek_fill, key_contrast(r.on_key, fill), key_contrast(r.seek_fill, r.accent),
             key_contrast(r.seek_fill, r.dark));
    return b;
}

bool Style::idles() const
{
    Screen top = stack_.back().screen;
    return !held_still_ && !idle_out_ &&
           ((top == Screen::Home && !glass_wanted() && !glass_on()) || (top == Screen::Np && !shown_.now.valid));
}

void Style::idle_start(int64_t now)
{
    idle_rng_.seed(++idle_rest_);
    idle_.fill(IdleBand{});
    idle_next_ = now;
}

bool Style::idle_left(int64_t now) const
{
    bool shows = !held_still_ && rest_at_ >= 0 && stack_.back().screen == Screen::Home;
    return shows && std::any_of(idle_.begin(), idle_.end(),
                                [now](const IdleBand& b) { return b.at >= 0 && now < b.at + b.rise; });
}

void Style::idle_hold(bool on, int64_t now)
{
    if (!on && idle_held_)
        idle_next_ = std::max(idle_next_, now);
    bool out = on && !idle_left(now);
    seq_ += out != idle_out_;
    idle_held_ = on;
    idle_out_ = out;
}

void Style::idle_step(int64_t now)
{
    if (rest_at_ < 0 || idle_next_ < 0 || idle_held_)
        return;
    if (glass_wanted() || glass_on()) {
        idle_.fill(IdleBand{});
        idle_next_ = now;
        return;
    }
    const int hs[] = {px_of(tok::rail_idleBand0), px_of(tok::rail_idleBand1), px_of(tok::rail_idleBand2),
                      px_of(tok::rail_idleBand3)};
    std::uniform_int_distribution<int> pick(0, (int)std::size(hs) - 1);
    std::uniform_int_distribution<int> rise(ms_of(tok::rail_idleRiseMin), ms_of(tok::rail_idleRiseMax));
    std::uniform_int_distribution<int> gap(ms_of(tok::rail_idleGapMin), ms_of(tok::rail_idleGapMax));
    while (idle_next_ <= now) {
        IdleBand* slot = &idle_[0];
        for (IdleBand& b : idle_)
            if (b.at < 0 || b.at + b.rise <= idle_next_) {
                slot = &b;
                break;
            } else if (b.at < slot->at) {
                slot = &b;
            }
        slot->h = hs[pick(idle_rng_)];
        slot->rise = rise(idle_rng_);
        slot->at = idle_next_;
        idle_next_ += gap(idle_rng_);
    }
}

void Style::settle()
{
    if (viewing() && vent_.move == Move::Leaving) {
        view_out_ = (uint32_t)vent_.key;
        vent_ = Entry{};
        vback_.clear();
    }
    if (viewing() && vent_.move == Move::Entering) {
        view_in_ = (uint32_t)vent_.key;
        log_info("funeos: style view settle %u\n", (unsigned)view_in_);
    }
    vent_.move = Move::Rest;
    home_back(!sw_.taken);
    if (sw_.side == SwipeSide::Rows && !sw_.taken && sw_.goal == depth() - 1)
        stack_.pop_back();
    else if (sw_.taken)
        stack_.erase(stack_.begin() + sw_.goal + 1, stack_.end());
    else if (stack_.size() > 1 && stack_.back().move == Move::Leaving)
        stack_.pop_back();
    for (Entry& e : stack_)
        e.move = Move::Rest;
    sw_ = SwipeRun{};
}

void Style::home_back(bool kept)
{
    if (home_pos_ >= 0 && kept && !stack_.empty())
        stack_[0].scroll = home_pos_;
    home_pos_ = -1;
}

void Style::cut()
{
    scrub_arm_ = scrub_on_ = false;
    scrub_out_ = -1;
    scrub_drop();
    mp_ = MapScrub{};
    curve_land(frame_now_);
    if (side_warm(frame_now_))
        narrow_drop();
    if (narrow_ >= 0) {
        sides_[narrow_].narrow = false;
        narrow_ = -1;
        menu_out(frame_now_);
    }
    if (sides_[front_].screen < 0) {
        settle();
        move_ = PageMove{};
        key(front_, dest());
        thaw();
        return;
    }
    if (!busy()) {
        move_ = PageMove{};
        move_.from = front_;
        move_.to = 1 - front_;
    }
    move_.kind = Kind::None;
    move_.pic = false;
    move_.land = -1;
    move_.words = 0;
    move_.at = move_.end = -1;
    move_.cut = true;
    mark_at_ = -1;
    thaw();
}

void Style::thaw()
{
    for (Pl& p : pl_)
        if (!p.owed.empty()) {
            Rect r = p.owed;
            p.owed = {};
            bump(p, r);
        }
    t_flush(&TArea::held);
}

void Style::land(int64_t now)
{
    if (!busy())
        return;
    if (tm_.at >= 0)
        track_land(now);
    if (running() && move_.kind == Kind::Push &&
        sides_[move_.to].screen == (int)Screen::Np && veil_to_ > 0 && !flight_veiled()) {
        veil_from_ = 0;
        veil_at_ = now;
    }
    bool stays = sw_.goal >= 0 && !sw_.taken, rows = move_.kind == Kind::Rows;
    if (!stays)
        glass_arrive();
    settle();
    home_hold_ = HomeHold{};
    recent_end();
    pins_end();
    front_ = stays ? front_ : move_.to;
    mark_at_ = stays ? mark_at_ : -1;
    sq_src_ = -1;
    if (fold_.on && fold_.v.side != front_)
        fold_drop();
    press_drop();
    if (!stays)
        scroll_to_front(false);
    if (!lyric_keeps())
        sides_[1 - front_] = Side{};
    move_ = PageMove{};
    thaw();
    Side& sd = sides_[front_];
    if (sd.screen >= 0 && sd.shared != shared_gen_) {
        bump_page_ink(front_);
        bump_rows_ink(front_);
        sd.shared = shared_gen_;
    }
    landed_ = true;
    land_at_ = rows ? land_at_ : now;
    seq_++;
    log_info("funeos: style landed %d at %lld\n", (int)stack_.back().screen, (long long)now);
}

void Style::push_move(Screen s, uint32_t item, int64_t now, Rect from, bool ring, Hit hit, bool carry)
{
    bool lists = s == Screen::Playlists || s == Screen::Playlist;
    if ((!home_.lists && lists) || (!home_.books && s == Screen::Audiobooks))
        return;
    if (viewing()) {
        log_info("funeos: style push %d refused under view %u\n", (int)s, (unsigned)vent_.key);
        return;
    }
    land(now);
    cover(front_);
    scroll_.stop();
    stack_.push_back({s, item, key_of(s, item), PageId::Hub, false, Move::Entering});
    const Snapshot* sn = lib_.snap.get();
    bool plain = s == Screen::ArtistAlbums && !carry && sn && artist_row(*sn, lib_.artists.get(), item) &&
                 !tiles_.photo_id(artist_key(artist_name(*sn, item)));
    bool shows = false;
    Rect mid = from;
    if (carry) {
        bool song = queue_list(sides_[front_]);
        bool same = s != Screen::Np ? item == shown_.album
                                    : !prov_on_ || (song ? prov_.track == shown_.track : prov_.album == shown_.album);
        from = same ? playing_cover(front_, shows) : Rect{};
        hit = sides_[front_].screen == (int)Screen::Home ? Hit::Hero : hit;
    }
    ask(Kind::Push, now);
    if (carry)
        move_.tile = std::clamp((mid.y0 + mid.y1) / 2, px_of(tok::rail_statusH), kPortraitH - 1);
    if (from.empty() || plain)
        return;
    ring = carry ? shows : ring;
    bool np = s == Screen::Np;
    move_.pic = true;
    move_.src = from;
    move_.hit = hit;
    move_.dst = np ? np_art() : hero_art();
    move_.cell = np ? kCellNp : kCellAlbum;
    move_.face = s == Screen::ArtistAlbums && !carry;
    move_.ring = ring;
}

void Style::open(Screen s, uint32_t item, int64_t now)
{
    Screen top = stack_.back().screen;
    if (s == Screen::Np && (top == Screen::Queue || top == Screen::Lyrics) && !viewing()) {
        leave(now);
        return;
    }
    bool ring = false;
    Rect from = s == Screen::Np ? playing_cover(front_, ring) : Rect{};
    if (s == Screen::Np && from.empty()) {
        push_move(Screen::Np, kNone, now, play_span(), false, Hit::None, true);
        return;
    }
    push_move(s, item, now, from, ring, sides_[front_].screen == (int)Screen::Home ? Hit::Hero : Hit::None);
}

Rect Style::playing_cover(int side, bool& ring) const
{
    const Side& sd = sides_[side];
    ring = false;
    if (!shown_.now.valid)
        return {};
    if (sd.screen == (int)Screen::Home && nine_on())
        return {};
    if (sd.screen == (int)Screen::Home) {
        ring = !(shown_.now.phone && !shown_.now.phone_key) && !cells_[hero_cell_[0]].lost;
        return ring ? hero_art() : Rect{};
    }
    if (sd.screen == (int)Screen::Album)
        return sd.item == shown_.album ? hero_art() : Rect{};
    if (head_side(sd))
        return hero_art();
    if (!art_list(sd) || !sd.rings)
        return {};
    ring = true;
    return row_art(sd, sd.ring_row);
}

void Style::rise(int side, int row)
{
    Rect box, at;
    if (move_.kind != Kind::Push || move_.from != side)
        return;
    Rect r = label_at(side, row, box, at) ? at : row >= 0 ? press_rows(sides_[side], row) : Rect{};
    move_.tile = r.empty() || move_.tile >= 0 ? move_.tile : std::clamp((r.y0 + r.y1) / 2, 0, kPortraitH - 1);
    move_.row = row;
}

void Style::shrink()
{
    const Side &b = sides_[move_.from], &a = sides_[move_.to];
    Screen s = (Screen)a.screen;
    bool np = b.screen == (int)Screen::Np, ring = false, pin = false, face = face_side(b);
    int row = -1;
    const Cell& c = cells_[np ? np_flight() : face ? face_cell_ : hero_cell(b)];
    if (face && (!face_own(b) || face_box(b).y0 < px_of(tok::rail_statusH)))
        return;
    if (!c.art || c.lost || (np && shown_.now.phone && !shown_.now.phone_key) ||
        (b.screen == (int)Screen::Album && (c.id != b.item || c.track)))
        return;
    bool pl = a.lib.snap && a.lib.lists && a.item < a.lib.lists->lists.size();
    auto listed = [&b](const Side& sd) {
        return sd.lib.lists && b.item < sd.lib.lists->lists.size() ? sd.lib.lists->lists[b.item].source : std::string();
    };
    int land = kCellAlbum;
    auto row_cell = [&a](int r) { return a.cell[r % kArtSlots]; };
    Rect to;
    Item it;
    if (np && s == Screen::Playlist && pl && shown_.album != kNone &&
        list_album(*a.lib.snap, a.lib.lists->lists[a.item]) == shown_.album) {
        to = hero_art();
    } else if (np && (s == Screen::Songs || s == Screen::Search || s == Screen::Playlist)) {
        bool song = s == Screen::Playlist && a.rings;
        for (int r = first_row(a), n = rows_shown(a); shown_.now.valid && to.empty() && r < n; r++)
            if (list_item(a, r, it) && it.track == shown_.now.track && (!song || a.ring_row == r)) {
                to = row_art(a, r);
                ring = song;
                land = row_cell(r);
                row = r;
            }
    } else if (np) {
        to = playing_cover(move_.to, ring);
        land = s == Screen::Home ? hero_cell_[0] : ring ? row_cell(a.ring_row) : land;
    } else if (b.screen == (int)Screen::Album && (s == Screen::Albums || s == Screen::Audiobooks ||
                                                  s == Screen::ArtistAlbums || s == Screen::GenreAlbums ||
                                                  s == Screen::Search)) {
        for (int r = first_row(a), n = rows_shown(a); to.empty() && r < n; r++)
            if (list_item(a, r, it) && it.album == b.item && it.track == kNone && it.artist == kNone) {
                to = row_art(a, r);
                ring = a.rings && a.ring_row == r;
                land = row_cell(r);
                row = r;
            }
    } else if (b.screen == (int)Screen::Playlist && s == Screen::Playlists) {
        if ((int)b.item < first_row(a) || (int)b.item >= rows_shown(a) || listed(a) != listed(b))
            return;
        to = row_art(a, (int)b.item);
        land = row_cell((int)b.item);
        row = (int)b.item;
    } else if (s == Screen::Np && shown_.now.valid &&
               (head_side(b) || (b.screen == (int)Screen::Album && b.item == shown_.album))) {
        to = np_art();
        land = np_cell_[0];
    } else if (b.screen == (int)Screen::Album && lyric_side(a) && b.item == shown_.album) {
        to = hero_art();
        land = hero_cell_[0];
    } else if (b.screen == (int)Screen::Album && s == Screen::Home) {
        for (int k = 0, both = 2 * kRecentCells; k < 2 * both && to.empty(); k++) {
            int i = k % kRecentCells;
            pin = k % both < kRecentCells;
            const HomeArt& h = covers(pin)[(size_t)i];
            Rect r = home_drawn(a, cover_art(pin, i));
            if (h.thing == Thing::Album && h.id == b.item && (k >= both || same_cell(h, home_src_)) &&
                r.x1 - r.x0 == kRecentSide && r.y1 - r.y0 == kRecentSide) {
                to = r;
                land = cell_of(h);
            }
        }
    } else if (face && (s == Screen::Artists || s == Screen::Search)) {
        for (int r = first_row(a), n = rows_shown(a); to.empty() && r < n; r++)
            if (list_item(a, r, it) && it.artist == b.item) {
                to = row_art(a, r);
                land = row_cell(r);
                row = r;
            }
    } else if (face && s == Screen::Home) {
        for (int i = 0; i < kRecentCells && to.empty(); i++) {
            const HomeArt& h = shown_.home.pins[(size_t)i];
            Rect r = home_drawn(a, pin_art(i));
            pin = h.thing == Thing::Artist && h.id == b.item && cell_of(h) >= 0 &&
                  r.x1 - r.x0 == kRecentSide && r.y1 - r.y0 == kRecentSide;
            to = pin ? r : Rect{};
            land = pin ? cell_of(h) : land;
        }
    } else if (b.screen == (int)Screen::Album && heard_side(a)) {
        for (int i = 0, n = heard_count(heard_); i < n && to.empty(); i++)
            if (const HomeArt& h = heard_[(size_t)i]; h.thing == Thing::Album && h.id == b.item && cell_of(h) >= 0) {
                to = heard_whole(a, i);
                land = cell_of(h);
            }
    }
    if (to.empty())
        return;
    move_.pic = true;
    move_.land = land;
    move_.row = row;
    move_.src = to;
    move_.hit = s != Screen::Home ? Hit::None : np ? Hit::Hero : pin ? Hit::Pin : Hit::Recent;
    move_.dst = np ? np_art() : face ? face_box(b) : hero_art();
    move_.cell = np ? kCellNp : (uint32_t)hero_cell(b);
    move_.face = face;
    move_.ring = ring;
}

bool Style::fold_cover(uint32_t album) const
{
    if (!fold_.on || album == kNone)
        return false;
    const Side& sd = sides_[fold_.v.side];
    const Snapshot* s = sd.lib.snap.get();
    if (const HomeArt& h = fold_.v.held.art; fold_home())
        return !h.track() ? !h.photo && h.pic() == album
                          : s && h.id < s->tracks() && s->track(h.id).album == album;
    Item it;
    return art_list(sd) && list_item(sd, fold_.v.held.n, it) && !it.photo && it.album == album;
}

bool Style::hold_take(bool live, int64_t now, Verbs& out)
{
    Target t = hold_t_;
    hold_clear();
    out = Verbs{};
    held_set_on_ = false;
    const Side& sd = sides_[front_];
    bool cover = home_cover(t.hit);
    if (!live || !down_ || busy() || fold_.on || sd.screen < 0 || (cover && !covers_calm())) {
        log_info("funeos: style move rowfold hold cleared at %lld live %d down %d\n", (long long)now, (int)live,
                 (int)down_);
        return false;
    }
    dev_did(DevDid::Hold, DevZone::Page, now);
    int rx0 = px_of(tok::rail_x0);
    out.screen = (Screen)sd.screen;
    out.item = sd.item;
    out.held = t;
    out.lib = sd.lib;
    out.side = front_;
    out.scroll = sd.scroll;
    if (cover) {
        const HomeArt* h = cover_of(t.hit, t.n);
        if (!h || !(*h == t.art) || t.art.id == kNone)
            return false;
        Rect a = cover_art(sd, t.hit, t.n);
        int s = px64(sd.scroll);
        out.drawn = {kScreen.x0, a.y0 - s, rx0, a.y1 - s};
        out.thing = t.art.thing;
        out.id = t.art.id;
        return true;
    }
    if (t.hit == Hit::Next) {
        const Now& n = slots_[line_slot_].now;
        if (!np_side(sd) || row_heard(n, t.n) || tm_.to >= 0 || rv_.to >= 0 || t.n < 0 || t.n >= kNextRows ||
            !row_song(n, t.n) ||
            n.ahead[t.n].track != t.song)
            return false;
        out.drawn = next_drawn(t.n, now);
        out.thing = Thing::Song;
        out.id = t.song;
        out.item = (uint32_t)t.n;
        return true;
    }
    if (t.hit == Hit::Device && t.n < (int)devs_.size() && devs_[(size_t)t.n].dev.path == down_dev_) {
        held_set_ = {kDevKey, devs_[(size_t)t.n].dev.path};
        held_set_on_ = true;
        tap_ok_ = false;
        return false;
    }
    Item it;
    if (t.hit != Hit::Row || !list_item(sd, t.n, it) || (down_id_ && row_mark(sd, t.n) != down_id_))
        return false;
    out.drawn = {kScreen.x0, top_of(sd, t.n), rx0, top_of(sd, row_next(sd, t.n))};
    switch (out.screen) {
    case Screen::Albums:
    case Screen::Audiobooks:
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums:
        out.thing = it.tracked ? Thing::Song : Thing::Album;
        out.id = it.tracked ? it.track : it.album;
        break;
    case Screen::Artists:
        out.thing = Thing::Artist;
        out.id = artist_at((uint32_t)t.n);
        break;
    case Screen::Queue:
        out.thing = Thing::Song;
        out.id = it.track;
        out.item = queue_at(sd, t.n)->key;
        return true;
    case Screen::Songs:
    case Screen::Album:
    case Screen::Playlist:
        out.thing = shelf_album(it.track) ? Thing::Album : Thing::Song;
        out.id = shelf_album(it.track) ? sd.item : it.track;
        break;
    case Screen::Search:
        if (it.head || find_old(sd))
            return false;
        out.thing = it.track != kNone ? Thing::Song : it.artist != kNone ? Thing::Artist : Thing::Album;
        out.id = it.track != kNone ? it.track : it.artist != kNone ? it.artist : it.album;
        break;
    case Screen::Folders:
        if (it.tracked) {
            out.thing = Thing::Song;
            out.id = it.track;
        } else if (sd.lib.folders && sd.lib.folders->count()) {
            const Folders& f = *sd.lib.folders;
            out.thing = Thing::Folder;
            out.id = f.dir(folder_of(f, sd.item)).child + (uint32_t)t.n;
        }
        break;
    case Screen::Genres:
        out.thing = Thing::Genre;
        out.id = (uint32_t)t.n;
        break;
    case Screen::Playlists:
        out.thing = Thing::List;
        out.id = (uint32_t)t.n;
        break;
    case Screen::Shared:
        if (const std::vector<SetRow>* rows = rows_at(sd); rows && t.n >= 0 && t.n < (int)rows->size()) {
            const SetRow& r = (*rows)[(size_t)t.n];
            if (r.folds) {
                out.thing = Thing::Station;
                out.id = (uint32_t)t.n;
                out.svc = r.svc;
                break;
            }
            held_set_ = {r.key, r.svc};
            held_set_on_ = true;
        }
        break;
    default:
        break;
    }
    if (out.id == kNone)
        out.thing = Thing::None;
    return out.thing != Thing::None;
}

bool Style::play_now(const Side& sd, int row, Now& out, uint32_t track) const
{
    const Snapshot* s = sd.lib.snap.get();
    Item it;
    bool home = play_ask_.screen == Screen::Home || track != kNone;
    if (home)
        it.track = track != kNone ? track : play_ask_.item;
    if (!s || (!home && !list_item(sd, row, it)) || it.track >= s->tracks())
        return false;
    const LibTrack& tr = s->track(it.track);
    out = Now{};
    out.valid = out.playing = true;
    out.track = it.track;
    out.album = tr.album < s->albums() ? tr.album : kNone;
    out.title = s->str(tr.title);
    out.artist = name_shown(s->str(tr.artist));
    if (out.album != kNone)
        out.album_title = name_shown(s->str(s->album(out.album).title));
    out.dur_ms = tr.dur_ms;
    bool book = (Screen)sd.screen == Screen::Album && s->book_album(sd.item);
    int64_t off = 0;
    out.next_timed = tr.dur_ms > 0;
    for (int r = row + 1, k = 0, n = home ? 0 : list_size(sd); !book && !play_ask_.shuffle && k < kNextFed && r < n;
         r++) {
        if (!list_item(sd, r, it) || it.track >= s->tracks())
            continue;
        if (!k)
            out.next = it.track;
        const LibTrack& nt = s->track(it.track);
        NextRow& w = out.ahead[k++];
        w.track = it.track;
        w.title = s->str(nt.title);
        w.artist = name_shown(s->str(nt.artist));
        w.timed = off >= 0;
        w.offset = std::max<int64_t>(off, 0);
        off = off >= 0 && nt.dur_ms > 0 ? off + nt.dur_ms : -1;
        out.next_n = k;
    }
    return true;
}

void Style::open_play(uint32_t id, int64_t now, uint32_t track)
{
    const Side& sd = sides_[front_];
    prov_id_ = id;
    int row = (int)play_ask_.row;
    prov_on_ = play_now(sd, row, prov_, track);
    prov_.at = now;
    prov_from_ = now_.valid ? now_.track : kNone;
    Screen s = (Screen)sd.screen;
    if (play_ask_.thing != Thing::None && fold_side(front_) && !fold_.stay && s != Screen::Np) {
        fx g = fold_g(now);
        Rect cover = prov_on_ && fold_cover(prov_.album) ? fold_art() : Rect{}, b;
        if (!cover.empty())
            push_move(Screen::Np, kNone, now, cover, false, Hit::None);
        else if (verb_box(now, b))
            push_move(Screen::Np, kNone, now, b, false, Hit::None, true);
        if (!busy())
            return;
        fold_.g0 = g;
        fold_.stay = true;
        log_info("funeos: style move rowfold play %s track %u at %lld\n", cover.empty() ? "carry" : "grow",
                 (unsigned)track, (long long)now);
        if (s == Screen::Home && sides_[move_.from].screen == (int)Screen::Home) {
            HeroSrc h = hero_src();
            home_hold_ = {h.slot, h.cell, veil(now)};
        }
        return;
    }
    bool library = play_ask_.shuffle && play_ask_.screen == Screen::Home;
    Rect hero = hero_art(), from;
    if (s == Screen::Album)
        from = hero;
    else if (s == Screen::Playlist && prov_on_ && sd.lib.snap && sd.lib.lists && sd.item < sd.lib.lists->lists.size() &&
             prov_.album == list_album(*sd.lib.snap, sd.lib.lists->lists[sd.item]))
        from = hero;
    else if (!library &&
             (s == Screen::Songs || s == Screen::Search || (s == Screen::Playlist && prov_on_ && !play_ask_.shuffle)) &&
             row >= first_row(sd) && row < rows_shown(sd))
        from = row_art(sd, row);
    else if (!library && s == Screen::Home)
        from = recent_whole(play_ask_.pin, Thing::Song, play_ask_.item, now);
    else if (!library && play_ask_.heard && heard_side(sd))
        from = heard_whole(sd, row);
    if (std::exchange(menu_carry_, false) && menu_up(now) && s != Screen::Np) {
        Rect tile = tile_rect(wh_.lit, now);
        bool carry = library || from.empty();
        narrow_front();
        menu_out(now);
        if (carry) {
            push_move(Screen::Np, kNone, now, tile, false, Hit::None, true);
        } else {
            push_move(Screen::Np, kNone, now, from, false, Hit::None);
            move_.sq = true;
        }
    } else if (s != Screen::Np) {
        bool row_down = !library && press_.row == row && press_.side == front_ && press_.out < 0;
        Rect band = from.empty() && row_down ? press_rows(sd, row) : Rect{};
        if (!band.empty())
            push_move(Screen::Np, kNone, now, band, false, Hit::None, true);
        else
            push_move(Screen::Np, kNone, now, from, false, s == Screen::Home ? Hit::Recent : Hit::None);
        if (!library && !play_ask_.shuffle && (s == Screen::Songs || s == Screen::Album || s == Screen::Playlist ||
                                               s == Screen::Search))
            rise(move_.from, row);
    }
    if (s == Screen::Home && sides_[move_.from].screen == (int)Screen::Home) {
        HeroSrc h = hero_src();
        home_hold_ = {h.slot, h.cell, veil(now)};
    }
}

std::vector<PageId> Style::leave(int64_t now)
{
    if (viewing()) {
        log_info("funeos: style leave refused under view %u\n", (unsigned)vent_.key);
        return {};
    }
    if (busy() && stack_.back().move == Move::Leaving)
        return {};
    if (sw_.goal < 0 || sw_.goal != depth() - 2)
        land(now);
    if (stack_.size() < 2)
        return {};
    if (drawn_ || sw_.goal >= 0) {
        if (sw_.goal < 0)
            swipe_out(depth() - 2, now);
        return swipe_take(now);
    }
    Entry& top = stack_.back();
    top.move = Move::Leaving;
    ask(Kind::Back, now);
    if (!top.shared || depth_of(top.page) + 1 < depth())
        return {};
    return {top.page};
}

std::vector<PageId> Style::leave_all(int64_t now)
{
    if (!viewing() && stack_.back().shared && stack_.back().move != Move::Leaving) {
        land(now);
        PageId id = stack_.back().page;
        stack_.erase(std::remove_if(stack_.begin() + 1, stack_.end() - 1,
                                    [id](const Entry& e) { return e.shared && e.page == id; }),
                     stack_.end() - 1);
    }
    return leave(now);
}

int Style::rest_ids(uint16_t* out) const
{
    if (!on())
        return 0;
    out[0] = (uint16_t)(kStyP0 + front_);
    out[1] = (uint16_t)(kStyL0 + front_);
    out[2] = kStyT;
    out[3] = kStyText2;
    int n = 4;
    if (pr_.laid || lk_.on)
        out[n++] = kStyD;
    if (sides_[front_].screen == (int)Screen::Np)
        out[n++] = kStyArt;
    if (lyric_side(sides_[front_]))
        std::rotate(out + 1, out + 2, out + n);
    return n;
}

int Style::move_ids(uint16_t* out) const
{
    if (!on())
        return 0;
    int n = 0;
    if (busy()) {
        out[n++] = (uint16_t)(kStyP0 + move_.to);
        if (!lyric_side(sides_[move_.to]))
            out[n++] = (uint16_t)(kStyL0 + move_.to);
    } else if (int k = lyric_kept(); k >= 0) {
        out[n++] = (uint16_t)(kStyP0 + k);
        out[n++] = (uint16_t)(kStyL0 + k);
    } else if (narrow_ >= 0) {
        out[n++] = (uint16_t)(kStyP0 + narrow_);
        out[n++] = (uint16_t)(kStyL0 + narrow_);
    } else if (pic_.on) {
        out[n++] = (uint16_t)(kStyL0 + pic_.side);
    }
    bool in = move_.kind == Kind::In;
    if ((busy() && (move_.pic || sides_[move_.to].screen == (int)Screen::Np || heard_side(sides_[move_.to]) ||
                    artist_side(sides_[move_.to]))) ||
        tm_.to >= 0 || rv_.to >= 0 || in || covers_wait() || (!busy() && covers_side(sides_[front_])))
        out[n++] = kStyArt;
    if (glass_.next >= 0 || glass_on())
        out[n++] = kStyGlass;
    if (text2_waits() || in)
        out[n++] = kStyText2;
    return n;
}

int Style::drag_ids(uint16_t* out) const
{
    if (!on())
        return 0;
    int n = 0, to = busy() ? move_.to : front_;
    auto add = [&](uint16_t id) {
        if (std::find(out, out + n, id) == out + n)
            out[n++] = id;
    };
    if (pr_.laid && pr_.on)
        add(kStyD);
    if (pic_.on)
        add((uint16_t)(kStyL0 + pic_.side));
    for (int s : {to, front_}) {
        if (!lyric_side(sides_[s]))
            add((uint16_t)(kStyL0 + s));
        add((uint16_t)(kStyP0 + s));
    }
    add(kStyText2);
    if (np_side(sides_[to]) || np_side(sides_[front_]) || lyric_side(sides_[to]) || lyric_side(sides_[front_]))
        add(kStyT);
    if (int k = lyric_kept(); k >= 0)
        add((uint16_t)(kStyL0 + k));
    add(kStyArt);
    return n;
}

bool Style::text2_waits() const
{
    uint32_t whole = pl_[kPlText2].whole;
    bool press = press_.painted >= 0 && !press_.whole, sign = !sign_word_.empty() && whole < sign_ver_;
    bool cols = cols_side(sides_[front_]) && ((cols_.pick >= 0 && whole < col_.text_ver[col_.slot]) ||
                                              (col_.from >= 0 && whole < col_.text_ver[1 - col_.slot]));
    bool form = form_.kind != Form::None && form_.kind != Form::Menu && form_.drawn &&
                (form_.in_at < 0 || form_.swap);
    bool word = busy() && wt_.shown && whole < wt_.text;
    return press || sign || cols || form || word;
}

int Style::depth_of(PageId id) const
{
    int i = 0;
    while (i < depth() && !(stack_[(size_t)i].shared && stack_[(size_t)i].page == id))
        i++;
    return i;
}

bool Style::holds(Screen s) const
{
    return std::any_of(stack_.begin(), stack_.end(), [s](const Entry& e) { return e.screen == s; });
}

bool Style::holds(Screen s, uint64_t key) const
{
    return std::any_of(stack_.begin(), stack_.end(), [&](const Entry& e) { return e.screen == s && e.key == key; });
}

std::vector<PageId> Style::drop_from(size_t at)
{
    std::vector<PageId> out;
    for (size_t i = stack_.size(); i-- > at;) {
        PageId id = stack_[i].page;
        if (stack_[i].shared && (size_t)depth_of(id) >= at && std::find(out.begin(), out.end(), id) == out.end())
            out.push_back(id);
    }
    stack_.erase(stack_.begin() + (long)at, stack_.end());
    return out;
}

std::vector<PageId> Style::home(bool keep)
{
    bool was = busy();
    if (keep && !was && tops(PageId::System)) {
        Entry top = stack_.back();
        stack_.pop_back();
        std::vector<PageId> out = drop_from(1);
        stack_[0].scroll = 0;
        stack_.push_back(top);
        return out;
    }
    settle();
    bool up = stack_.size() > 1;
    std::vector<PageId> out = drop_from(1);
    if (up)
        stack_[0].scroll = 0;
    if (up)
        cancel_touch();
    if (was || up)
        cut();
    return out;
}

std::vector<PageId> Style::up_home(int64_t now)
{
    if (busy() && stack_.back().move == Move::Leaving)
        return {};
    if (sw_.goal != 0)
        land(now);
    if (stack_.size() < 2)
        return {};
    log_info("funeos: style up home from depth %d at %lld\n", depth(), (long long)now);
    if (drawn_ || sw_.goal == 0) {
        if (sw_.goal != 0)
            swipe_begin(SwipeSide::Bottom, kPortraitW / 2, 0, now);
        return swipe_take(now);
    }
    std::vector<PageId> out;
    for (size_t i = stack_.size() - 1; i-- > 1;)
        if (stack_[i].shared && std::find(out.begin(), out.end(), stack_[i].page) == out.end())
            out.push_back(stack_[i].page);
    stack_.erase(stack_.begin() + 1, stack_.end() - 1);
    std::vector<PageId> top = leave(now);
    for (PageId id : out)
        if (std::find(top.begin(), top.end(), id) == top.end())
            top.push_back(id);
    return top;
}

std::vector<PageId> Style::erase_from(PageId id)
{
    if (!holds(id))
        return {};
    settle();
    std::vector<PageId> out = drop_from((size_t)depth_of(id));
    if (!out.empty())
        cancel_touch();
    cut();
    return out;
}

std::vector<PageId> Style::remove(PageId id)
{
    auto of = [id](const Entry& e) { return e.shared && e.page == id && e.move != Move::Leaving; };
    if (sw_.goal >= 0)
        land(frame_now_);
    bool shown = of(dest());
    if (shown)
        settle();
    size_t was = stack_.size();
    stack_.erase(std::remove_if(stack_.begin() + 1, stack_.end(), of), stack_.end());
    if (stack_.size() == was)
        return {};
    if (shown) {
        cancel_touch();
        cut();
    }
    return {id};
}

void Style::push_shared(PageId id, int64_t now)
{
    if (std::find(std::begin(kSharedPages), std::end(kSharedPages), id) == std::end(kSharedPages)) {
        fprintf(stderr, "funeos: style push %d is no shared page\n", (int)id);
        return;
    }
    const Entry& top = stack_.back();
    bool leaving = busy() && top.move == Move::Leaving && top.shared && top.page == id;
    if (holds(id) && !leaving)
        return;
    int row = now >= 0 && press_.lift >= 0 && press_.out < 0 && press_.side == front_ ? press_.row : -1;
    if (viewing() && row >= 0 && vent_.move == Move::Rest && !busy()) {
        vent_ = Entry{};
        vback_.clear();
        view_.open = false;
    }
    if (now < 0 && viewing()) {
        vent_ = Entry{};
        vback_.clear();
        view_.open = false;
        kb_ = KbSlide{};
        kb_ride_ = kb_gone_ = kb_find_ = false;
    }
    if (now < 0 || viewing()) {
        settle();
        cover(front_);
        cancel_touch();
        stack_.push_back({Screen::Shared, first_item(id), 0, id, true});
        cut();
        return;
    }
    land(now);
    cover(front_);
    cancel_touch();
    stack_.push_back({Screen::Shared, first_item(id), 0, id, true, Move::Entering});
    ask(Kind::Push, now);
    if (row >= 0)
        rise(front_, row);
}

std::vector<PageId> Style::replace_shared(PageId id, int64_t now)
{
    Entry& top = stack_.back();
    if (std::find(std::begin(kSharedPages), std::end(kSharedPages), id) == std::end(kSharedPages) || !top.shared ||
        top.move == Move::Leaving || viewing() || holds(id)) {
        fprintf(stderr, "funeos: style replace %d refused over %d\n", (int)id, (int)top.page);
        return {};
    }
    int row = press_.lift >= 0 && press_.out < 0 && press_.side == front_ ? press_.row : -1;
    PageId was = top.page;
    bool last = depth_of(was) + 1 >= depth();
    land(now);
    cancel_touch();
    stack_.back() = {Screen::Shared, first_item(id), 0, id, true, Move::Entering};
    ask(Kind::Push, now);
    if (row >= 0)
        rise(front_, row);
    log_info("funeos: style replace %d by %d row %d at %lld\n", (int)was, (int)id, row, (long long)now);
    if (!last)
        return {};
    return {was};
}

void Style::push_pivot(int p, int64_t now)
{
    const Entry& top = stack_.back();
    PageId id = top.page;
    if (!top.shared || page_slot(id) < 0 || top.item != kNone || p < 0 ||
        (size_t)p >= model(id).rows.size() || viewing() || (busy() && top.move == Move::Leaving)) {
        fprintf(stderr, "funeos: style pivot push %d refused over %d item %u\n", p, (int)id, (unsigned)top.item);
        return;
    }
    int row = page_side(sides_[front_], id) && sides_[front_].item == kNone ? pivot_row((uint32_t)p, id) : -1;
    if (now < 0) {
        settle();
        cover(front_);
        cancel_touch();
        stack_.push_back({Screen::Shared, (uint32_t)p, 0, id, true});
        cut();
        return;
    }
    land(now);
    cover(front_);
    cancel_touch();
    stack_.push_back({Screen::Shared, (uint32_t)p, 0, id, true, Move::Entering});
    ask(Kind::Push, now);
    if (row >= 0)
        rise(front_, row);
    log_info("funeos: style pivot push %d row %d at %lld\n", p, row, (long long)now);
}

void Style::replace_pivot(int p, int64_t now)
{
    const Entry& top = stack_.back();
    PageId id = top.page;
    if (!top.shared || page_slot(id) < 0 || top.item == kNone || p < 0 || (size_t)p >= model(id).rows.size() ||
        top.item == (uint32_t)p || top.move == Move::Leaving || viewing()) {
        fprintf(stderr, "funeos: style pivot replace %d refused over %d item %u\n", p, (int)id, (unsigned)top.item);
        return;
    }
    land(now);
    cancel_touch();
    stack_.back() = {Screen::Shared, (uint32_t)p, 0, id, true, Move::Entering};
    ask(Kind::Push, now);
    log_info("funeos: style pivot replace %d at %lld\n", p, (long long)now);
}

void Style::enter_pivot(int p)
{
    PageId id = stack_.back().page;
    if (!stack_.back().shared || stack_.back().move != Move::Entering || page_slot(id) < 0 ||
        stack_.back().item != kNone || p < 0 || (size_t)p >= model(id).rows.size()) {
        fprintf(stderr, "funeos: style pivot enter %d refused over %d\n", p, (int)id);
        return;
    }
    stack_.back().move = Move::Rest;
    stack_.push_back({Screen::Shared, (uint32_t)p, 0, id, true, Move::Entering});
}

uint32_t Style::artist_at(uint32_t row) const
{
    const Snapshot* s = lib_.snap.get();
    if (!s || (int)row >= entries(lib_, Screen::Artists, kNone))
        return kNone;
    return lib_.artists ? lib_.artists->rows[row] : s->artist_order(row);
}

uint64_t Style::key_of(Screen s, uint32_t item) const
{
    if (s == Screen::Queue)
        return kQueueKey;
    const Snapshot* sn = lib_.snap.get();
    if (!sn)
        return 0;
    switch (s) {
    case Screen::Album:
        if (const ShelfBook* b = lib_.epub(item))
            return b->key;
        return item < sn->albums() ? album_key(*sn, item) : 0;
    case Screen::ArtistAlbums:
        return artist_row(*sn, lib_.artists.get(), item) ? artist_key(*sn, item) : 0;
    case Screen::GenreAlbums:
        return lib_.genres && item < lib_.genres->rows.size() ? hash64(sn->str(lib_.genres->rows[item].name)) : 0;
    case Screen::Playlist:
        return lib_.lists && item < lib_.lists->lists.size() ? hash64(lib_.lists->lists[item].source) : 0;
    case Screen::Folders:
        return lib_.folders && item < lib_.folders->count() ? hash64(lib_.folders->path(item)) : 0;
    default:
        return 0;
    }
}

SetRef Style::set_ref(Thing t, uint32_t id) const
{
    switch (t) {
    case Thing::Album:
    case Thing::Book:
        return {t, key_of(Screen::Album, id)};
    case Thing::Artist:
        return {t, key_of(Screen::ArtistAlbums, id)};
    case Thing::Genre:
        return {t, key_of(Screen::GenreAlbums, id)};
    case Thing::List:
        return {t, key_of(Screen::Playlist, id)};
    case Thing::Folder:
        return {t, key_of(Screen::Folders, id)};
    default:
        return {};
    }
}

uint32_t Style::item_of(Screen s, uint64_t key) const
{
    if (s == Screen::Queue)
        return kQueueItem;
    const Snapshot* sn = lib_.snap.get();
    switch (s) {
    case Screen::Album:
        for (uint32_t i = 0; i < sn->albums(); i++)
            if (album_key(*sn, i) == key)
                return i;
        return lib_.books && lib_.books->shelf ? lib_.books->shelf->find(key) : kNone;
    case Screen::ArtistAlbums:
        return artist_of_key(*sn, lib_.artists.get(), key);
    case Screen::GenreAlbums:
        for (size_t i = 0; i < lib_.genres->rows.size(); i++)
            if (hash64(sn->str(lib_.genres->rows[i].name)) == key)
                return (uint32_t)i;
        return kNone;
    case Screen::Playlist:
        for (size_t i = 0; i < lib_.lists->lists.size(); i++)
            if (hash64(lib_.lists->lists[i].source) == key)
                return (uint32_t)i;
        return kNone;
    case Screen::Folders:
        for (uint32_t i = 0; lib_.folders && i < lib_.folders->count(); i++)
            if (hash64(lib_.folders->path(i)) == key)
                return i;
        return kNone;
    default:
        return kNone;
    }
}

void Style::refind(int64_t now)
{
    for (size_t i = 1; i < stack_.size();) {
        Entry& e = stack_[i];
        bool source = lib_.snap && (e.screen != Screen::GenreAlbums || lib_.genres) &&
                      (e.screen != Screen::Playlist || lib_.lists) && (e.screen != Screen::Folders || lib_.folders) &&
                      (e.screen != Screen::ArtistAlbums || lib_.artists ||
                       e.key != artist_key(*lib_.snap, kVariousRow));
        if (!e.key || !source || key_of(e.screen, e.item) == e.key) {
            i++;
            continue;
        }
        uint32_t at = item_of(e.screen, e.key);
        if (at == kNone && i + 1 == stack_.size() && drawn_ && primed_ && !viewing()) {
            leave(now);
            log_info("funeos: style refind leaves %d at %lld\n", (int)e.screen, (long long)now);
            break;
        }
        if (at == kNone) {
            stack_.erase(stack_.begin() + (long)i);
            continue;
        }
        e.item = at;
        i++;
    }
}

bool Style::list() const
{
    Screen s = stack_.back().screen;
    return s == Screen::Music || s == Screen::Albums || s == Screen::Artists || s == Screen::Songs ||
           s == Screen::Genres || s == Screen::Folders || s == Screen::Playlists || s == Screen::Audiobooks ||
           s == Screen::ArtistAlbums || s == Screen::GenreAlbums || s == Screen::Search;
}

bool Style::art_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return sd.screen >= 0 && (s == Screen::Albums || s == Screen::Artists || s == Screen::Songs || queue_list(sd) ||
                              s == Screen::Playlists || s == Screen::Audiobooks || s == Screen::ArtistAlbums ||
                              s == Screen::GenreAlbums || s == Screen::Search);
}

bool Style::text_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return sd.screen >= 0 && (s == Screen::Music || s == Screen::Genres || s == Screen::Folders ||
                              s == Screen::Album || s == Screen::View || set_page(sd) ||
                              sign_page(sd));
}

int Style::row_top(const Side& sd, int row) const
{
    int ctl = ctl_h(sd);
    if (queue_list(sd))
        return px_of(tok::rail_trackTop) + ctl + row * kNextRowH;
    if (int n = (int)sd.artist_tops.size() - 1; artist_side(sd))
        return face_end(sd) + ctl + (n < 0 ? 0 : sd.artist_tops[(size_t)std::clamp(row, 0, n)]) +
               std::max(row - std::max(n, 0), 0) * px_of(tok::rail_textPitch);
    if (search_side(sd))
        return px_of(tok::rail_textTop) + px_of(tok::rail_textPitch) + find_top(sd, row);
    if (art_list(sd))
        return px_of(tok::rail_artTop) + ctl + row * px_of(tok::rail_artPitch);
    if (pick_side(sd))
        return px_of(tok::rail_pickTop) + row * (kPickSide + px_of(tok::rail_pickGap));
    if ((Screen)sd.screen == Screen::Album)
        return px_of(tok::rail_trackTop) + ctl + row * px_of(tok::rail_trackPitch);
    int top = cols_side(sd) ? cols_top() : px_of(tok::rail_textTop) + ctl;
    if (dev_side(sd))
        top += devs_h(frame_now_);
    const std::vector<int>* tops = tops_of(sd);
    if (int n = tops ? (int)tops->size() - 1 : -1; n >= 0)
        return top + (*tops)[(size_t)std::clamp(row, 0, n)] + std::max(row - n, 0) * px_of(tok::rail_textPitch);
    top += row * px_of(tok::rail_textPitch);
    for (int k = 0, n = find_side(sd) ? std::min(row, list_size(sd)) : 0; k < n; k++)
        top += part_h(part_of(sd, k)) - px_of(tok::rail_textPitch);
    return top;
}

const std::vector<int>* Style::tops_of(const Side& sd) const
{
    if (set_side(sd))
        return &set_tops_;
    return (Screen)sd.screen == Screen::View && sd.view && !sd.view->tops.empty() ? &sd.view->tops : nullptr;
}

int Style::rows_shown(const Side& sd) const
{
    if (const std::vector<int>* tops = tops_of(sd)) {
        int foot = kScreen.y1 + px64(sd.scroll) - row_top(sd, 0);
        int n = (int)(std::lower_bound(tops->begin(), tops->end(), foot) - tops->begin());
        return std::min(n, list_size(sd));
    }
    if (artist_side(sd)) {
        int foot = kScreen.y1 + px64(sd.scroll) + face_pull(sd) - row_top(sd, 0);
        int n = (int)(std::lower_bound(sd.artist_tops.begin(), sd.artist_tops.end(), foot) - sd.artist_tops.begin());
        return std::min(n, list_size(sd));
    }
    if (search_side(sd))
        return find_rows(sd, kScreen.y1 + px64(sd.scroll) - row_top(sd, 0));
    int p = pins(sd), y1 = p ? notes_y1(sd) : kScreen.y1;
    if (find_side(sd)) {
        int k = first_row(sd), n = list_size(sd);
        while (k < n && top_of(sd, k) < kScreen.y1)
            k++;
        return k;
    }
    int top = row_top(sd, 0), pitch = row_top(sd, 1) - top, span = y1 + px64(sd.scroll) - top;
    return std::min(list_size(sd) - p, span > 0 ? (span + pitch - 1) / pitch : 0);
}

pos64 Style::limit_of(const Side& sd) const
{
    pos64 over = 0;
    if (sd.screen == (int)Screen::Home) {
        int h = !pm_.on ? block_h(shown_.home.pins) : pm_.step < 0 ? pm_.h0 : pm_.h1;
        int rows = cover_rows(shown_.home.songs), end = home_end() + h;
        int gap = px_of(tok::rail_recentPitch) - kRecentSide;
        int foot = (rows ? recent_rect(end, kRecentAcross * (rows - 1)).y1 : end) + gap;
        over = rows || h ? std::max(home_end() - px_of(tok::rail_homeItemsTop), foot - kScreen.y1) : 0;
    } else if (pins(sd)) {
        over = std::max(0, row_top(sd, list_size(sd) - pins(sd)) - notes_y1(sd));
    } else if (heard_side(sd)) {
        int gap = px_of(tok::rail_recentPitch) - kRecentSide;
        over = std::max(0, heard_art(sd, kRecentAcross * std::max(cover_rows(heard_) - 1, 0)).y1 + gap - kScreen.y1);
    } else if (art_list(sd) || text_list(sd)) {
        over = std::max(0, row_top(sd, list_size(sd)) - kScreen.y1);
    }
    bool facts = over > 0 && (Screen)sd.screen == Screen::View && sd.view && !pins(sd);
    for (int r = 0, cut = (int)over + list_top(sd); facts && r < (int)sd.view->tight.size(); r++) {
        int base = row_top(sd, r) + (tight_row(sd, r) ? kFactDy - kTextSlotDy : 0) + px_of(tok::rail_textBaseline);
        int left = line_box(0, 1, base, px_of(tok::rail_textTitle), 0).y1 - cut;
        if (left > 0 && left <= kFactLine / 2)
            over += left;
    }
    return (over << kFxBits) * kOne / ppu();
}

void Style::home_owe()
{
    if (busy() || sides_[front_].screen != (int)Screen::Home)
        return;
    if (drawn_)
        home_lim_ = true;
    else
        scroll_to_front(true);
}

void Style::scroll_to_front(bool keep)
{
    Side& sd = sides_[front_];
    pos64 lim = limit_of(sd), live = scroll_.pos();
    if (!keep)
        scroll_.stop();
    scroll_.set_limit(lim);
    pos64 deep = std_u(tok::motion_overscrollCap), off = scroll_.pos();
    keep = keep && (off == live || scroll_.flinging()) && off >= -deep && off <= lim + deep;
    pos64 at = keep && scroll_.returning() ? scroll_.pos() : std::clamp<pos64>(sd.scroll, 0, lim);
    if (at != sd.scroll) {
        sd.scroll = at;
        bump_rows_ink(front_);
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
        ring_keys(front_, false);
        ring_find(sd);
        if (art_list(sd))
            cells_for(front_);
    }
    if (!keep)
        scroll_.set(sd.scroll);
}

void Style::cover(int side)
{
    const Side& sd = sides_[side];
    Entry& e = stack_.back();
    if (!sd.waits && sd.screen == (int)e.screen && sd.item == e.item && sd.key == e.key)
        e.scroll = sd.scroll;
}

void Style::settle_scroll()
{
    scroll_.end_drag();
    scroll_.stop();
    scroll_.set(std::clamp<pos64>(scroll_.pos(), 0, scroll_.limit()));
    drag_.reset();
    press_cancel(frame_now_);
}

void Style::rows_ahead(const Side& sd, int first, int& lo, int& hi) const
{
    rows_span(sd, first, lo, hi);
    hi = std::min(hi, find_end(sd));
    lo = std::min(lo, hi);
}

void Style::rows_span(const Side& sd, int first, int& lo, int& hi) const
{
    int n = list_size(sd), span = art_list(sd) ? kArtSlots : kTextSlots, back = art_list(sd) ? kArtAbove : kTextAbove;
    if ((Screen)sd.screen == Screen::View && sd.view && !sd.view->tight.empty())
        back = kFactAbove;
    lo = std::max(0, first - back);
    hi = std::min(n, first + span - back);
    if (!artist_side(sd))
        return;
    const std::vector<int>& at = sd.artist_lines;
    lo = hi = std::clamp(first, 0, n);
    while (lo > 0 && at[(size_t)first] - at[(size_t)lo - 1] <= kArtAbove)
        lo--;
    while (hi < n && at[(size_t)hi + 1] - at[(size_t)lo] <= kTextSlots)
        hi++;
}

void Style::rows_got(const Side& sd, int& lo, int& hi) const
{
    lo = hi = 0;
    if (sd.win >= 0 && sd.got_win == sd.win) {
        lo = sd.got_lo;
        hi = sd.got_hi;
    } else if (sd.win >= 0) {
        rows_ahead(sd, sd.win, lo, hi);
    }
}

bool Style::rows_short(const Side& sd) const
{
    int lo = 0, hi = 0;
    if (search_side(sd) && sd.win >= 0) {
        rows_ahead(sd, sd.win, lo, hi);
        while (lo < hi && find_slot(sd, lo) >= 0)
            lo++;
        return lo < hi;
    }
    if (scrub_on_ || sd.keyed || sd.win < 0 || sd.got_win != sd.win)
        return false;
    rows_ahead(sd, sd.win, lo, hi);
    return sd.got_lo > lo || sd.got_hi < hi;
}

void Style::rows_take(int side, int first, int lo, int hi)
{
    Side& sd = sides_[side];
    bool art = art_list(sd) && !artist_side(sd);
    int was_lo = 0, was_hi = 0;
    rows_got(sd, was_lo, was_hi);
    Rect in[kTextSlots];
    int n = 0;
    Pl& p = pl_[pl_of((uint16_t)(kStyL0 + side))];
    if (search_side(sd)) {
        int from = 0, all = 0;
        rows_span(sd, first, from, all);
        hi = find_fill(sd, lo, std::max(hi, all), hi, in, n);
        bool known = sd.right_ver == p.ver;
        rows_bump(p, in, n, true);
        for (int r = lo; r < hi; r++)
            if (r < was_lo || r >= was_hi)
                sd.right_w[r % kTextSlots] = sd.name_x[r % kTextSlots] = -1;
        if (known)
            sd.right_ver = p.ver;
        sd.got_win = first;
        sd.got_lo = lo;
        sd.got_hi = hi;
        return;
    }
    bool known = sd.right_ver == p.ver;
    for (int r = lo; r < hi; r++)
        for (int l = 0; (r < was_lo || r >= was_hi) && l < row_quads(sd, r); l++) {
            Rect s = row_slot(sd, r, l);
            if (s.empty() || n == kTextSlots)
                continue;
            s.x0 = (art ? art_side_x(sd) : px_of(tok::rail_contentX0)) - kRowInk;
            s.x1 = std::min(s.x1, px_of(tok::rail_x0));
            in[n++] = s;
            sd.right_w[r % kTextSlots] = sd.name_x[r % kTextSlots] = -1;
        }
    rows_bump(p, in, n, art);
    if (known)
        sd.right_ver = p.ver;
    sd.got_win = first;
    sd.got_lo = lo;
    sd.got_hi = hi;
}

Rect Style::row_slot(const Side& sd, int row, int line) const
{
    if (artist_side(sd))
        return text_slot((sd.artist_lines[(size_t)row] + line) % kTextSlots);
    if (search_side(sd)) {
        int k = find_slot(sd, row);
        return k >= 0 ? art_slot(k) : Rect{};
    }
    return art_list(sd) ? art_slot(row % kArtSlots) : text_row_slot(sd, row);
}

int Style::first_row(const Side& sd) const
{
    if (const std::vector<int>* tops = tops_of(sd)) {
        int n = (int)(std::upper_bound(tops->begin(), tops->end(), px64(sd.scroll)) - tops->begin());
        return std::clamp(n - 1, 0, list_size(sd));
    }
    if (artist_side(sd)) {
        int at = px64(sd.scroll) + list_top(sd) - row_top(sd, 0);
        int n = (int)(std::upper_bound(sd.artist_tops.begin(), sd.artist_tops.end(), at) - sd.artist_tops.begin());
        return std::clamp(n - 1, 0, list_size(sd));
    }
    if (find_side(sd)) {
        int k = 0, n = list_size(sd);
        while (k < n && top_of(sd, k + 1) <= list_top(sd))
            k++;
        return k;
    }
    if (search_side(sd))
        return std::max(find_rows(sd, px64(sd.scroll) + 1) - 1, 0);
    int pitch = row_top(sd, 1) - row_top(sd, 0);
    return std::clamp((px64(sd.scroll) - row_top(sd, 0) + list_top(sd)) / pitch, 0, list_size(sd));
}

int Style::list_size(const Side& sd) const
{
    if ((Screen)sd.screen == Screen::ArtistAlbums)
        return (int)sd.artist_rows.size();
    if (search_side(sd))
        return find_rows(sd, INT_MAX);
    if (set_page(sd) && sd.item == kNone)
        return (int)model(sd).pivots.size();
    if (set_page(sd))
        return rows_at(sd) ? (int)rows_at(sd)->size() : 0;
    if (sign_page(sd))
        return sd.sign ? (int)sd.sign->parts.size() + pins(sd) : 0;
    if (pick_side(sd))
        return (pick_count(sd) + kPickAcross - 1) / kPickAcross;
    if ((Screen)sd.screen == Screen::View)
        return sd.view ? (int)sd.view->part_item.size() : 0;
    return art_list(sd) || text_list(sd) ? entries(sd.lib, (Screen)sd.screen, sd.item) : 0;
}

std::string Style::album_info(const LibAlbum& al)
{
    std::string info = count_label(al.count, "song", "songs");
    return al.year ? std::to_string(al.year) + ", " + info : info;
}

void Style::set_value(const SetRow& r, Item& out) const
{
    out.value = r.value_given ? r.value : cased(r.value);
    out.ink = r.pos < 0 || r.pos == r.zero ? 0 : bar_ink_ == r.key ? 2 : 1;
}

void Style::set_item(const Side& sd, const SetRow& r, Item& out) const
{
    out = Item{};
    out.line = r.line;
    out.title = r.title_given ? r.title : cased(r.title);
    out.pair = r.pair;
    out.under = r.under;
    out.marked = r.now;
    set_value(r, out);
    if (set_side(sd)) {
        out.head = r.key == kRowHead;
        out.dim = !r.acts && !out.head;
    }
    if (r.value_cut)
        out.value = value_fit(sd, out.title, out.value, (size_t)r.value_keep);
}

bool Style::list_item(const Side& sd, int row, Item& out) const
{
    out = Item{};
    if (queue_side(sd)) {
        const QueueRow* q = queue_at(sd, row);
        if (!q)
            return false;
        out.title = q->title;
        out.sub = q->artist;
        out.time = q->ms > 0 ? format_time(q->ms) : std::string();
        out.album = q->album;
        out.track = q->track;
        return true;
    }
    if (sign_page(sd)) {
        if (row < 0 || row >= list_size(sd))
            return false;
        out.line = !pinned(sd, row);
        out.title = out.line ? sd.sign->parts[(size_t)row] : kWordCancel;
        return true;
    }
    if (set_page(sd) || (Screen)sd.screen == Screen::View) {
        if (row < 0 || row >= list_size(sd) || pick_side(sd))
            return false;
        if ((Screen)sd.screen == Screen::View) {
            const View& v = *sd.view;
            int i = view_item(sd, row);
            if (i < 0) {
                out.title = v.parts[(size_t)row];
                out.line = !out.title.empty();
                out.bright = tight_row(sd, row);
                return true;
            }
            out.title = v.parts[(size_t)row];
            out.value = view_row(sd, i) == row ? view_value(v, i) : std::string();
            out.line = i < v.lead || (i < (int)v.lines.size() && v.lines[(size_t)i]);
            out.bright = v.facts && !out.value.empty();
            out.marked = v.mark >= 0 && i == v.mark;
            out.edit = !v.fields && v.edit >= 0 && i == v.edit;
            if (!out.value.empty() && (size_t)i < v.value_given.size() && v.value_given[(size_t)i])
                out.value = value_fit(sd, out.title, out.value);
            const SetRow* q = set_row(sd, row);
            if (q && q->pos >= 0)
                set_value(*q, out);
            out.head = q && q->key == kRowHead;
            out.line = out.line && !out.head && !(q && q->fact);
        } else if (sd.item == kNone) {
            const SetModel& m = model(sd);
            int p = m.pivots[(size_t)row];
            out.title = p >= 0 && (size_t)p < m.words.size() ? cased(m.words[(size_t)p]) : std::string();
            if (p >= 0 && (size_t)p < m.states.size())
                out.value = value_fit(sd, out.title, m.states[(size_t)p]);
        } else {
            set_item(sd, (*rows_at(sd))[(size_t)row], out);
        }
        if (sd.bare)
            out.value.clear();
        return true;
    }
    const Lib& l = sd.lib;
    const Snapshot* s = l.snap.get();
    if (!s || row < 0 || row >= list_size(sd))
        return false;
    uint32_t i = (uint32_t)row;
    auto track_row = [&](uint32_t t, uint32_t no) {
        const LibTrack& tr = s->track(t);
        out.tracked = true;
        out.number = std::to_string(no);
        out.title = s->str(tr.title);
        out.time = format_time(tr.dur_ms);
        out.track = t;
    };
    switch ((Screen)sd.screen) {
    case Screen::Music:
        out.title = kMusicRows[i];
        if (kMusicScreens[i] != Screen::Folders && kMusicScreens[i] != Screen::Search)
            out.value = std::to_string(entries(l, kMusicScreens[i], kNone));
        break;
    case Screen::Albums: {
        uint32_t a = s->album_order(i);
        out.title = name_shown(s->str(s->album(a).title));
        out.sub = name_shown(s->str(s->album(a).artist));
        out.album = a;
        break;
    }
    case Screen::Artists: {
        uint32_t v = l.artists ? l.artists->rows[i] : s->artist_order(i);
        std::vector<uint32_t> albums = artist_albums(*s, l.artists.get(), v);
        out.title = artist_name(*s, v);
        out.sub = count_label((uint32_t)albums.size(), "album", "albums");
        out.album = albums.empty() ? kNone : albums[0];
        out.artist = v;
        out.photo = tiles_.photo_id(artist_key(out.title));
        out.title = name_shown(artist_name(*s, v));
        break;
    }
    case Screen::Songs: {
        uint32_t t = s->song_order(i);
        const LibTrack& tr = s->track(t);
        out.title = s->str(tr.title);
        out.sub = name_shown(s->str(tr.artist));
        out.album = tr.album < s->albums() ? tr.album : kNone;
        out.track = t;
        break;
    }
    case Screen::Search: {
        FindRow at = find_at(sd, row);
        if (at.head) {
            out.head = true;
            out.title = kFindHeads[at.group];
            out.value = std::to_string(find_count(sd, at.group));
            break;
        }
        uint32_t id = (*find_hits(sd, at.group))[at.i];
        if (at.group == 0) {
            const FindArtist& a = find_artist(sd, id);
            out.title = artist_name(*s, id);
            out.sub = count_label(a.albums, "album", "albums");
            out.album = a.album;
            out.artist = id;
            out.photo = tiles_.photo_id(artist_key(out.title));
            out.title = name_shown(artist_name(*s, id));
        } else if (at.group == 1) {
            out.title = name_shown(s->str(s->album(id).title));
            out.sub = name_shown(s->str(s->album(id).artist));
            out.album = id;
        } else {
            const LibTrack& tr = s->track(id);
            out.title = s->str(tr.title);
            out.sub = name_shown(s->str(tr.artist));
            out.album = tr.album < s->albums() ? tr.album : kNone;
            out.track = id;
        }
        break;
    }
    case Screen::Genres:
        out.title = s->str(l.genres->rows[i].name);
        out.value = std::to_string(l.genres->albums[i].size());
        break;
    case Screen::Folders: {
        const Folders& f = *l.folders;
        uint32_t d = folder_of(f, sd.item);
        const FolderDir& x = f.dir(d);
        if (i < x.children)
            out.title = f.name(x.child + i);
        else
            track_row(f.own_track(d, i - x.children), i - x.children + 1);
        break;
    }
    case Screen::Playlists: {
        const Playlist& p = l.lists->lists[i];
        out.title = p.name;
        out.sub = count_label((uint32_t)p.tracks.size(), "song", "songs") + list_tail(p, l.lists->counted);
        out.album = list_album(*s, p);
        break;
    }
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums: {
        bool artist = (Screen)sd.screen == Screen::ArtistAlbums;
        if (song_row(sd, row)) {
            track_row(sd.artist_rows[i].id, (uint32_t)sd.artist_rows[i].number);
            break;
        }
        uint32_t a = artist ? sd.artist_rows[i].id : l.genres->albums[sd.item][i];
        const LibAlbum& al = s->album(a);
        out.title = name_shown(s->str(al.title));
        out.sub = artist ? album_info(al) : std::string(name_shown(s->str(al.artist)));
        out.album = a;
        break;
    }
    case Screen::Playlist: {
        uint32_t t = l.lists->lists[sd.item].tracks[i];
        if (t >= s->tracks())
            return false;
        const LibTrack& tr = s->track(t);
        out.title = s->str(tr.title);
        out.sub = name_shown(s->str(tr.artist));
        out.time = format_time(tr.dur_ms);
        out.album = tr.album < s->albums() ? tr.album : kNone;
        out.track = t;
        break;
    }
    case Screen::Audiobooks: {
        uint32_t a = l.books->ids[i];
        if (const ShelfBook* b = l.epub(a)) {
            out.title = b->title;
            out.sub = shelf_sub(*b);
            out.album = a;
            break;
        }
        const LibAlbum& al = s->album(a);
        out.title = name_shown(s->str(al.title));
        out.sub = al.count ? name_shown(s->str(s->track(s->album_track(al.first)).artist)) : "";
        if (const BookPlace* b = book_at(a)) {
            out.sub = al.count > 1 ? "Chapter " + std::to_string(b->chapter + 1) + " of " + std::to_string(al.count) +
                                         ", "
                                   : "At ";
            out.sub += format_time(b->ms);
        }
        out.album = a;
        break;
    }
    case Screen::Album: {
        if (const BookToc* toc = l.toc_of(sd.item)) {
            out.tracked = true;
            out.number = std::to_string(i + 1);
            out.title = toc->label(i, true);
            if (pages_at_ && pages_at_->key == toc->key)
                out.time = pages_at_->text(i);
            out.track = kShelfAlbum | i;
            break;
        }
        const LibAlbum& al = s->album(sd.item);
        uint32_t t = s->album_track(al.first + i);
        uint16_t no = s->track(t).track_no;
        track_row(t, no && !s->book_album(sd.item) ? no : i + 1);
        break;
    }
    default:
        return false;
    }
    return true;
}

bool Style::header(const Side& sd, std::string& word, std::string& count) const
{
    const Lib& l = sd.lib;
    count.clear();
    switch ((Screen)sd.screen) {
    case Screen::Music:
        word = kWordMusic;
        return true;
    case Screen::Search:
        word = kWordSearch;
        return true;
    case Screen::View:
        if (!sd.view)
            return false;
        word = text_shown(sd.view->title, sd.view->title_given);
        return true;
    case Screen::Shared:
        if (read_side(sd)) {
            word = read_word_;
            count = read_count_;
            return !word.empty();
        }
        if (sign_page(sd) && sd.sign) {
            word = sd.sign->title_given ? sd.sign->title : cased(sd.sign->title);
            count = sign_word_;
            return true;
        }
        if (!set_page(sd) || (sd.item != kNone && sd.item >= model(sd).words.size()))
            return false;
        word = cased(sd.item != kNone ? model(sd).words[sd.item] : model(sd).title);
        if (int only = model(sd).counted; only < 0 || sd.item == (uint32_t)only)
            count = model(sd).count_given ? count_fit(sd, word, model(sd).count) : cased(model(sd).count);
        return true;
    case Screen::Albums:
        word = kWordAlbums;
        break;
    case Screen::Artists:
        word = kWordArtists;
        break;
    case Screen::Songs:
        word = kWordSongs;
        break;
    case Screen::Genres:
        word = kWordGenres;
        break;
    case Screen::Folders: {
        uint32_t d = l.folders && l.folders->count() ? folder_of(*l.folders, sd.item) : 0;
        word = d ? l.folders->name(d) : kWordFolders;
        break;
    }
    case Screen::Playlists:
        word = kWordPlaylists;
        break;
    case Screen::Audiobooks:
        word = kWordBooks;
        break;
    case Screen::GenreAlbums:
        if (!l.snap || !l.genres || sd.item >= l.genres->rows.size())
            return false;
        word = l.snap->str(l.genres->rows[sd.item].name);
        break;
    case Screen::ArtistAlbums:
        word = face_name(sd);
        count = count_label(sd.artist_n[0], "album", "albums");
        return !sd.face && !word.empty();
    default:
        return false;
    }
    count = std::to_string(list_size(sd));
    return true;
}

void Style::ring_find(Side& sd)
{
    sd.rings = 0;
    Screen s = (Screen)sd.screen;
    bool songs = queue_list(sd), queue = queue_side(sd);
    bool ringed = s == Screen::Albums || s == Screen::Audiobooks || s == Screen::ArtistAlbums ||
                  s == Screen::GenreAlbums || (s == Screen::Search && !find_old(sd));
    if (songs ? shown_.track == kNone && !queue : shown_.album == kNone || !ringed)
        return;
    Item it;
    int known = queue && sd.lib.queue ? sd.lib.queue->mark.at : -1;
    if (songs && !queue && ctl_feed_.from == SetRef{Thing::List, sd.key} && list_item(sd, ctl_feed_.row, it) &&
        it.track == shown_.track)
        known = ctl_feed_.row;
    for (int r = first_row(sd), n = rows_shown(sd); r < n; r++) {
        if (!list_item(sd, r, it) || (queue || known >= 0 ? r != known
                                      : songs             ? it.track != shown_.track
                                                          : it.album != shown_.album || it.track != kNone ||
                                                                it.artist != kNone))
            continue;
        Rect c = row_art(sd, r);
        sd.ring_box = c.grow(px_of(tok::rail_artRing));
        sd.ring[0] = {sd.ring_box.x0, sd.ring_box.y0, sd.ring_box.x1, c.y0};
        sd.ring[1] = {sd.ring_box.x0, c.y1, sd.ring_box.x1, sd.ring_box.y1};
        sd.ring[2] = {sd.ring_box.x0, c.y0, c.x0, c.y1};
        sd.ring[3] = {c.x1, c.y0, sd.ring_box.x1, c.y1};
        sd.rings = (int)std::size(sd.ring);
        sd.ring_row = r;
        return;
    }
}

bool Style::edge_down(const Event& e) const
{
    if (viewing() ? !bands_ : (stack_.size() < 2 || (stack_.back().shared && !bands_) || tops(PageId::System)))
        return false;
    Gesture::Edge b = edge_band(e.x);
    if (b == Gesture::Edge::Right && (std_event(e).px_y >> kFxBits) < kPullY1)
        b = Gesture::Edge::None;
    return b != Gesture::Edge::None || low_band(e.y);
}

bool Style::edge_drag(const Event& down, const Event& e) const
{
    Event a = std_event(down), b = std_event(e);
    int dx = (b.px_x >> kFxBits) - (a.px_x >> kFxBits), dy = (b.px_y >> kFxBits) - (a.px_y >> kFxBits);
    return edge_band(down.x) == Gesture::Edge::Left && dx >= kSwipeStart && dx > std::abs(dy);
}

int Style::swipe_in(const Event& e) const
{
    Event p = std_event(e);
    return sw_.side == SwipeSide::Left    ? p.px_x >> kFxBits
           : sw_.side == SwipeSide::Right ? -(p.px_x >> kFxBits)
                                          : -(p.px_y >> kFxBits);
}

int Style::swipe_across(const Event& e) const
{
    Event p = std_event(e);
    return (sw_.side == SwipeSide::Bottom || sw_.side == SwipeSide::Rows ? p.px_x : p.px_y) >> kFxBits;
}

bool Style::swipe_grabs(const Event& e) const
{
    if (sw_.goal < 0 || sw_.hold || sw_.at < 0 || viewing() || sw_.side == SwipeSide::Rows)
        return false;
    if (sw_.side == SwipeSide::Bottom)
        return low_band(e.y);
    Gesture::Edge b = edge_band(e.x);
    return sw_.side == SwipeSide::Left ? b == Gesture::Edge::Left
                                       : b == Gesture::Edge::Right && (std_event(e).px_y >> kFxBits) >= kPullY1;
}

bool Style::swipe_start(const Event& e, int64_t now)
{
    if (sw_.on || rd_.on)
        return false;
    Event down = e;
    down.x = down_x_;
    down.y = down_y_;
    Event a = std_event(down), b = std_event(e);
    Gesture::State st = edge_.state();
    Gesture::Edge edge = edge_.edge();
    int dx = (b.px_x >> kFxBits) - (a.px_x >> kFxBits), rise = (a.px_y >> kFxBits) - (b.px_y >> kFxBits);
    int in = edge == Gesture::Edge::Left ? dx : edge == Gesture::Edge::Right ? -dx : 0;
    bool early = st == Gesture::State::Pending;
    bool up = band_low_ && rise >= kSwipeStart && (early ? rise > std::abs(dx) : st == Gesture::State::Vertical);
    bool back = in >= kSwipeStart && (early ? in > std::abs(rise) : st == Gesture::State::Horizontal);
    if ((!up && !back) || (!up && lyric_opened()))
        return false;
    SwipeSide side = up                            ? SwipeSide::Bottom
                     : edge == Gesture::Edge::Left ? SwipeSide::Left
                                                   : SwipeSide::Right;
    bool view = viewing(), seek = rd_.armed;
    bool steps = view && vshow_.steps, over = view && !vback_.empty();
    bool parent = over && steps && vback_.back().seq == vent_.key && vback_.back().v->level + 1 == vshow_.level;
    bool soft = up     ? soft_home_
                : view ? (steps ? !parent : over && (vshow_.kb || vshow_.ask >= 0))
                       : soft_back_ || find_typed();
    if (soft && busy())
        return false;
    rush_at_ = -1;
    press_cancel(now);
    hold_clear();
    tap_ok_ = false;
    if (!soft) {
        land(now);
        if (!view && stack_.size() < 2)
            return false;
        bool under = parent && (!up || stack_.size() < 2);
        swipe_begin(side, 0, up ? 0 : view ? depth() - 1 : depth() - 2, now);
        if (under)
            vunder_ = {Screen::View, kNone, vback_.back().seq, PageId::Hub, false, Move::Rest, vback_.back().scroll};
        sw_.view = under;
        if (under)
            home_back(true);
        rd_.armed = seek;
    }
    dev_did(DevDid::Drag, up ? DevZone::Low : side == SwipeSide::Left ? DevZone::Left : DevZone::Right, now);
    sw_.on = sw_.hold = sw_.early = true;
    sw_.side = side;
    sw_.in0 = swipe_in(down);
    swipe_move(e, now);
    sw_.gap = sw_.d;
    sw_.born = now;
    log_info("funeos: style swipe side %d at %lld from %d soft %d\n", (int)side, (long long)now, sw_.lat, (int)soft);
    return true;
}

bool Style::swipe_follow(const Event& e, int64_t now)
{
    if (sw_.hold)
        swipe_move(e, now);
    else if (!swipe_start(e, now))
        return false;
    Gesture::State st = edge_.state(), own = sw_.side == SwipeSide::Bottom ? Gesture::State::Vertical
                                                                           : Gesture::State::Horizontal;
    if (st == Gesture::State::Pending)
        return false;
    if (st != own || sw_.raw <= 0) {
        swipe_turn(now);
        return false;
    }
    sw_.hold = false;
    cancel_touch_at(now);
    sw_.hold = true;
    sw_.early = false;
    return true;
}

void Style::swipe_turn(int64_t now)
{
    SwipeRun r;
    r.on = true;
    r.side = sw_.side;
    r.lat = sw_.lat;
    r.d = swipe_d(now);
    if (sw_.goal >= 0)
        land(now);
    sw_ = r;
    swipe_run(false, now);
    log_info("funeos: style swipe gives the touch back at %lld, %d in\n", (long long)now, (int)r.d);
}

void Style::swipe_begin(SwipeSide side, int lat, int goal, int64_t now)
{
    ask(Kind::Back, now);
    dip_ = Dip{};
    sw_ = SwipeRun{};
    sw_.on = true;
    sw_.side = side;
    sw_.lat = lat;
    sw_.goal = goal;
    if (side == SwipeSide::Bottom && !goal && !stack_.empty() && home_pos_ < 0)
        home_pos_ = std::exchange(stack_[0].scroll, 0);
    seq_++;
}

void Style::swipe_out(int goal, int64_t now)
{
    bool goes = sw_.on && sw_.goal < 0 && (sw_.side == SwipeSide::Left || sw_.side == SwipeSide::Right);
    double d = goes ? swipe_d(now) : 0;
    goes = goes && d > 0;
    swipe_begin(goes ? sw_.side : SwipeSide::Left, goes ? sw_.lat : px_of(tok::rail_headerBaseline), goal, now);
    sw_.d = sw_.give = d;
}

void Style::swipe_grab(const Event& e, int64_t now)
{
    sw_.base = sw_.raw = sw_.d = swipe_d(now);
    sw_.at = sw_.end = -1;
    sw_.v = 0;
    sw_.hold = true;
    sw_.in0 = swipe_in(e);
    sw_.off = sw_.lat - swipe_across(e);
    sw_.moved = now;
    sw_.vel.clear();
    sw_.vel.add(e.ms, fx_int(sw_.in0));
    move_.end = kSwipeOpen;
    if (sw_.taken && !sw_.given) {
        sw_.taken = false;
        stack_.back().move = Move::Rest;
    }
    down_ = false;
    seq_++;
    log_info("funeos: style swipe taken over at %lld, %d in\n", (long long)now, (int)sw_.d);
}

void Style::swipe_move(const Event& e, int64_t now)
{
    int in = swipe_in(e);
    sw_.raw = std::clamp(sw_.base + in - sw_.in0, 0.0, (double)swipe_span());
    bool keys = sw_.goal < 0 && sw_.side == SwipeSide::Left && find_typed();
    sw_.d = keys ? 0 : sw_.goal < 0 ? kSwipeGive * sw_.raw / (sw_.raw + kSwipeHeld) : sw_.raw;
    kb_pull_ = keys ? sw_.raw : 0;
    sw_.lat = std::clamp(swipe_across(e) + sw_.off, 0,
                         sw_.side == SwipeSide::Bottom || sw_.side == SwipeSide::Rows ? kPortraitW - 1
                                                                                      : kPortraitH - 1);
    sw_.vel.add(e.ms, fx_int(in));
    sw_.moved = now;
    seq_++;
}

bool Style::queue_rises(const Event& e) const
{
    Event down = e;
    down.x = down_x_;
    down.y = down_y_;
    Event a = std_event(down), b = std_event(e);
    int dx = (b.px_x >> kFxBits) - (a.px_x >> kFxBits), rise = (a.px_y >> kFxBits) - (b.px_y >> kFxBits);
    using St = Gesture::State;
    St st = drag_.state();
    return rise >= kSwipeStart && (st == St::Pending ? rise > std::abs(dx) : st == St::Vertical);
}

void Style::queue_early(const Event& e, int64_t now)
{
    swipe_move(e, now);
    if (drag_.state() == Gesture::State::Pending)
        return;
    sw_.early = false;
    if (drag_.state() == Gesture::State::Vertical) {
        edge_.reset();
        return;
    }
    sw_.hold = false;
    swipe_run(false, now);
    log_info("funeos: style queue gives the touch back at %lld, %d in\n", (long long)now, (int)sw_.d);
}

void Style::queue_pull(const Event& e, int64_t now)
{
    Event down = e;
    down.x = down_x_;
    down.y = down_y_;
    pos64 at = queue_open(queue_);
    queue_arm_ = tap_ok_ = false;
    rush_at_ = -1;
    press_cancel(now);
    hold_clear();
    cover(front_);
    stack_.push_back({Screen::Queue, kQueueItem, kQueueKey, PageId::Hub, false, Move::Entering, at});
    ask(Kind::Push, now);
    dip_ = Dip{};
    sw_ = SwipeRun{};
    sw_.on = sw_.hold = sw_.early = true;
    sw_.side = SwipeSide::Rows;
    sw_.goal = depth() - 1;
    sw_.in0 = swipe_in(down);
    queue_early(e, now);
    sw_.gap = sw_.d;
    sw_.born = now;
    dev_did(DevDid::Drag, DevZone::Page, now);
    log_info("funeos: style queue pull at %lld, %d songs\n", (long long)now, queue_.n);
}

void Style::queue_home(const Event& e, int64_t now)
{
    if (!sw_.hold || !running() || sw_.raw < swipe_span()) {
        sw_.home_at = -1;
        return;
    }
    if (sw_.home_at < 0)
        sw_.home_at = e.ms;
    if (!sw_.seen || e.ms - sw_.home_at < ms_of(tok::rail_answerMs))
        return;
    sw_.taken = true;
    sw_.hold = false;
    land(now);
    vel_.clear();
    vel_.add(e.ms, e.y);
    scroll_.begin(e.y, e.ms);
}

Act Style::queue_lift(const Event& e, int64_t now)
{
    swipe_move(e, now);
    sw_.v = (double)sw_.vel.per_s() / kOne;
    double over = e.bare_lift ? sw_.v * (double)(e.ms - sw_.vel.moved_at()) / 1000 : 0;
    bool home = sw_.seen && running() && sw_.raw >= swipe_span();
    bool on = home || (3 * (sw_.raw + over) >= swipe_span() && sw_.v > -kSwipeTurn);
    sw_.hold = down_ = false;
    sw_.taken = on;
    drag_.reset();
    edge_.reset();
    log_info("funeos: style queue lift at %lld, %d in, %d px a s, on %d\n", (long long)now, (int)sw_.raw,
             (int)sw_.v, (int)on);
    if (home)
        sw_.v = std::max(sw_.v, 0.0);
    swipe_run(on, now);
    return Act::None;
}

bool Style::queue_heads() const
{
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    const Side& q = queue_side(a) ? a : b;
    bool np = a.screen == (int)Screen::Np || b.screen == (int)Screen::Np;
    if (lyric_pair())
        return shown_.now.valid && !shown_.now.phone;
    return np && queue_side(q) && list_size(q) > 0 && shown_.now.valid && !shown_.now.phone;
}

void Style::queue_head()
{
    bool back = move_.kind == Kind::Back;
    move_.pic = true;
    move_.src = np_art();
    move_.dst = hero_art();
    move_.hit = Hit::None;
    move_.ring = false;
    move_.land = back ? np_cell_[0] : -1;
    move_.cell = cell_shows(np_cell_[0]) || !cell_shows(hero_cell_[0]) ? kCellNp : (uint32_t)hero_cell_[0];
    head_find();
}

Act Style::swipe_lift(const Event& e, int64_t now)
{
    if (sw_.side == SwipeSide::Rows)
        return queue_lift(e, now);
    swipe_move(e, now);
    sw_.v = (double)sw_.vel.per_s() / kOne;
    double over = e.bare_lift ? sw_.v * (double)(e.ms - sw_.vel.moved_at()) / 1000 : 0;
    bool on = sw_.raw + over >= px_of(fx_mul(tok::gesture_swipe, tok::u)) && sw_.v > -kSwipeTurn;
    bool low = sw_.side == SwipeSide::Bottom;
    sw_.hold = false;
    if (sw_.early)
        cancel_touch_at(now);
    down_ = false;
    log_info("funeos: style swipe lift at %lld, %d in, %d px a s, on %d\n", (long long)now, (int)sw_.raw, (int)sw_.v,
             (int)on);
    if (on && viewing() && sw_.goal >= 0) {
        sw_.asked = now;
        seq_++;
        return low && stack_.size() > 1 ? Act::Home : Act::Back;
    }
    bool typed = sw_.goal < 0 && !low && find_typed();
    swipe_run(sw_.given, now);
    if (typed && on) {
        find_act_ = FindAct::Shut;
        return Act::Find;
    }
    if (sw_.given || !on)
        return Act::None;
    if (low && (!viewing() || stack_.size() > 1))
        return Act::Home;
    if (viewing() || stack_.back().shared) {
        back_head_ = false;
        return Act::Back;
    }
    left_ = leave(now);
    return Act::Left;
}

double Style::swipe_d(int64_t now) const
{
    if (sw_.at < 0 && sw_.gap <= 0)
        return sw_.d;
    if (sw_.at < 0)
        return std::max(0.0, sw_.d - run_gap(sw_.gap, now - sw_.born));
    if (sw_.goal >= 0 && lyric_pair())
        return sw_.d + (sw_.to - sw_.d) * std::clamp((double)(now - sw_.at) / (double)(sw_.end - sw_.at), 0.0, 1.0);
    if (sw_.side == SwipeSide::Bottom && sw_.goal >= 0) {
        int t = (int)std::clamp<int64_t>(now - sw_.at, 0, sw_.end - sw_.at);
        double q = (double)curve(Curve::Level, fx_div(fx_int(t), fx_int((int)(sw_.end - sw_.at)))) / kOne;
        return sw_.d + (sw_.to - sw_.d) * q;
    }
    double d = run_at(sw_.d, sw_.to, sw_.v, (double)(sw_.end - sw_.at), (double)(now - sw_.at));
    return std::clamp(d, 0.0, (double)swipe_span());
}

bool Style::swipe_eases(int64_t now) const
{
    return sw_.at < 0 && sw_.gap > 0 && now - sw_.born < kSwipeEase - kSwipeStep;
}

double Style::run_at(double from, double to, double v, double ms, double t)
{
    double s = std::clamp(t / ms, 0.0, 1.0), s2 = s * s, s3 = s2 * s, m = v * ms / 1000;
    return (2 * s3 - 3 * s2 + 1) * from + (s3 - 2 * s2 + s) * m + (3 * s2 - 2 * s3) * to;
}

double Style::run_gap(double gap, int64_t t)
{
    int u = (int)std::clamp<int64_t>(t + kSwipeStep, 0, kSwipeEase);
    return gap * (1 - (double)curve(Curve::Soft, fx_int(u) / kSwipeEase) / kOne);
}

double Style::run_ms(double left, double span, double toward)
{
    double ms = ms_of(tok::rail_settleMs) + (ms_of(tok::rail_pageMs) - ms_of(tok::rail_settleMs)) * left / span;
    return toward > 0 ? std::min(ms, 3000 * left / toward) : ms;
}

fx Style::swipe_u() const { return (fx)(swipe_d(frame_now_) * kOne / swipe_span()); }

fx Style::swipe_p() const { return kOne - curve(Curve::Lift, swipe_u()); }

void Style::swipe_run(bool on, int64_t now)
{
    if (sw_.at != now) {
        sw_.d = swipe_d(now);
        sw_.v = sw_.at < 0 ? sw_.v : 0;
        sw_.gap = 0;
    }
    sw_.early = false;
    sw_.due = on && !sw_.seen;
    sw_.at = sw_.end = -1;
    if (sw_.goal >= 0)
        move_.end = kSwipeOpen;
    seq_++;
    if (sw_.due && sw_.side != SwipeSide::Rows)
        return;
    bool soft = sw_.goal < 0;
    double span = swipe_span(), left = on ? span - sw_.d : sw_.d, toward = on ? sw_.v : -sw_.v;
    double ms = run_ms(left, span, toward);
    if (soft) {
        ms = ms_of(tok::rail_panelMs);
        sw_.v = 0;
    } else if (sw_.side == SwipeSide::Bottom) {
        ms = on ? ms_of(tok::rail_pageMs) : ms_of(tok::rail_panelMs);
    } else if (lyric_pair()) {
        ms = kLyrOutMs * left / span;
        sw_.v = 0;
    }
    sw_.to = on ? span : 0;
    sw_.at = now;
    sw_.end = now + std::max<int64_t>(1, std::lround(ms));
    if (!soft && !sw_.due)
        move_.end = sw_.end;
}

std::vector<PageId> Style::swipe_take(int64_t now)
{
    std::vector<PageId> out;
    for (int i = depth(); i-- > sw_.goal + 1;) {
        PageId id = stack_[(size_t)i].page;
        if (stack_[(size_t)i].shared && depth_of(id) > sw_.goal && std::find(out.begin(), out.end(), id) == out.end())
            out.push_back(id);
    }
    sw_.taken = true;
    sw_.given = !out.empty();
    if (sw_.given)
        stack_.erase(stack_.begin() + sw_.goal + 1, stack_.end() - 1);
    kb_ride_ = viewing() ? vshow_.kb && !kb_gone_ : kb_find_ && kb_.on && kb_.in;
    if (viewing())
        vent_.move = Move::Leaving;
    if (depth() - 1 > sw_.goal)
        stack_.back().move = Move::Leaving;
    sw_.asked = -1;
    swipe_run(true, now);
    return out;
}

void Style::set_lock(bool on, const std::string& clock, const std::string& date, int64_t now)
{
    bool turns = on != lk_.on;
    if (!turns && (!on || (clock == lk_.clock && date == lk_.date)))
        return;
    if (turns) {
        if (on) {
            cancel_touch();
            tab_drop();
            pull_drop();
            narrow_drop();
            rows_land(now);
            track_land(now);
        }
        lk_ = LockRun{};
        lk_.on = on;
        unlocked_ = false;
        drawn_ = up_ && !on;
        log_info("funeos: style lock %s at %lld\n", on ? "on" : "off", (long long)now);
    }
    if (on) {
        lk_.clock = clock;
        lk_.date = date;
    }
    Pl& p = pl_[kPlD];
    bump(p, kLockWords);
    if (on && (turns || !up_))
        p.keyed = p.ver;
}

void Style::lock_touch(const Event& e, int64_t now)
{
    Event p = std_event(e);
    int y = p.px_y >> kFxBits;
    if (e.kind == Ev::TouchDown) {
        if ((p.px_x >> kFxBits) >= px_of(tok::rail_x0))
            return;
        rows_land(now);
        track_land(now);
        lk_.base = lk_.d = lock_d(now);
        lk_.pic = lock_flies();
        lk_.hold = true;
        lk_.gone = false;
        lk_.at = lk_.end = -1;
        lk_.y0 = y;
        lk_.vel.clear();
        lk_.vel.add(e.ms, fx_int(-y));
        lk_.moved = now;
        seq_++;
        return;
    }
    if (!lk_.hold)
        return;
    lk_.d = std::clamp(lk_.base + lk_.y0 - y, 0.0, (double)kUpWay);
    lk_.vel.add(e.ms, fx_int(-y));
    lk_.moved = now;
    seq_++;
    if (e.kind != Ev::TouchUp)
        return;
    double v = (double)lk_.vel.per_s() / kOne;
    double over = e.bare_lift ? v * (double)(e.ms - lk_.vel.moved_at()) / 1000 : 0;
    bool on = lk_.d + over >= px_of(fx_mul(tok::gesture_swipe, tok::u)) && v > -kSwipeTurn;
    log_info("funeos: style lock lift at %lld, %d in, %d px a s, on %d\n", (long long)now, (int)lk_.d, (int)v, (int)on);
    lock_run(on, now);
}

void Style::lock_open()
{
    if (!lock_still())
        return;
    lk_.due = true;
    seq_++;
}

void Style::lock_run(bool on, int64_t now)
{
    lk_.hold = lk_.due = false;
    lk_.gone = on;
    lk_.to = on ? kUpWay : 0;
    lk_.at = lk_.end = -1;
    seq_++;
    if (!on && lk_.d <= 0)
        return;
    lk_.at = now;
    lk_.end = now + ms_of(on ? tok::rail_pageMs : tok::rail_panelMs);
}

void Style::lock_step(int64_t now)
{
    if (lk_.due && !lk_.hold && !pr_.on) {
        rows_land(now);
        track_land(now);
        lk_.pic = lock_flies();
        lock_run(true, now);
    }
    if (!lk_.on || lk_.at < 0 || now < lk_.end)
        return;
    lk_.d = lk_.to;
    lk_.at = lk_.end = -1;
    unlocked_ = lk_.gone;
    lk_.pic = lk_.pic && lk_.gone;
    seq_++;
    log_info("funeos: style lock %s at %lld\n", lk_.gone ? "open" : "stays", (long long)now);
}

double Style::lock_d(int64_t now) const
{
    if (lk_.at < 0)
        return lk_.d;
    int span = (int)(lk_.end - lk_.at), t = (int)std::clamp<int64_t>(now - lk_.at, 0, span);
    return lk_.d + (lk_.to - lk_.d) * (double)curve(Curve::Level, fx_div(fx_int(t), fx_int(span))) / kOne;
}

fx Style::lock_part(double from, double to) const
{
    double u = std::clamp((lock_d(frame_now_) / kUpWay - from) / (to - from), 0.0, 1.0);
    return curve(Curve::Soft, (fx)std::lround(u * kOne));
}

void Style::swipe_step(const Now& nw, int64_t now)
{
    if (sw_.goal < 0 || !busy())
        return;
    if (!drawn_) {
        land(now);
        return;
    }
    if (move_.at < 0) {
        if (!quest_wants())
            pull_close(now);
        if (sg_.phase != Veil::None || pr_.on || press_owes(now))
            return;
        sw_.head = sw_.side != SwipeSide::Bottom && queue_heads();
        if (sw_.side == SwipeSide::Bottom)
            up_find();
        else if (sw_.head)
            queue_head();
        else
            shrink();
        move_.rest = move_.src;
        line_hold(now);
        move_.at = now;
        move_.end = sw_.at >= 0 && !sw_.due ? sw_.end : kSwipeOpen;
        seq_++;
        log_info("funeos: style move %s %d to %d asked %lld at %lld side %d\n", kKindName[(int)move_.kind],
                 sides_[move_.from].screen, sides_[move_.to].screen, (long long)move_.asked, (long long)move_.at,
                 (int)sw_.side);
    }
    if (sw_.seen)
        return;
    uint16_t id = 0;
    uint32_t v = 0;
    int cell = -1;
    bool whole = side_whole(move_.to, id, v) && grow_ready(nw, cell) && art_copied(move_.asked);
    if (whole && lyric_side(sides_[move_.to]) && !lyric_ready()) {
        seq_++;
        return;
    }
    if (whole && sw_.side == SwipeSide::Rows && copy_rows_ && !waited(move_.asked) &&
        copy_rows_((uint16_t)(kStyL0 + move_.to)) > kQueueCopy) {
        copies_at_ = frame_now_;
        seq_++;
        return;
    }
    if (whole) {
        sw_.seen = true;
        sw_.seen_at = now;
        sw_.late = swipe_d(now) > kPushFree + sw_.give;
        if (!sw_.late && sw_.side != SwipeSide::Bottom && !sw_.head)
            word_find();
        if (sw_.side == SwipeSide::Bottom && !move_.pic) {
            up_find();
            move_.rest = move_.src;
        }
        if (sw_.late && !sw_.head)
            move_.words = 0;
        two_covers();
        seq_++;
        log_info("funeos: style swipe page whole at %lld, %lld after the ask\n", (long long)now,
                 (long long)(now - move_.asked));
        if (sw_.due && sw_.side == SwipeSide::Rows)
            move_.end = std::max(sw_.end, now + (sw_.late ? ms_of(tok::rail_answerMs) : 0));
        else if (sw_.due)
            swipe_run(true, now);
    } else if (!move_.said && now - move_.asked > kMoveWaitMs) {
        move_.said = 1;
        log_info("funeos: style swipe waits %lld for %u %u cell %d\n", (long long)(now - move_.asked), (unsigned)id,
                 (unsigned)v, cell);
    }
}

Band Style::band() const
{
    if ((pr_.on && !pull_given_) || sw_.hold)
        return Band::Swipe;
    if (pr_.arm)
        return pr_.g.state() == Gesture::State::Pending ? Band::Pending : Band::Page;
    if (pr_.page)
        return Band::Page;
    switch (edge_.state()) {
    case Gesture::State::Idle:
        return Band::None;
    case Gesture::State::Pending:
        return Band::Pending;
    case Gesture::State::Horizontal:
        return edge_.edge() != Gesture::Edge::None ? Band::Swipe : Band::Page;
    case Gesture::State::Vertical:
        return band_low_ && band_y_ < down_y_ ? Band::Swipe : Band::Page;
    case Gesture::State::NoCommit:
        break;
    }
    return Band::Page;
}

Act Style::event(const Event& e, int64_t now)
{
    dev_touch(e, now);
    if (e.kind == Ev::TouchDown) {
        dead_ = false;
        ans_y_ = -1;
        map_end(now);
        value_lift(now);
    }
    if (lk_.on) {
        if (e.kind == Ev::TouchDown) {
            pull_given_ = false;
            down_x_ = e.x;
            down_y_ = band_y_ = e.y;
            down_at_ = now;
            hold_clear();
        }
        return pr_.on && !pull_given_ ? pull_event(e, now) : Act::None;
    }
    if (view_held(now) || dead_) {
        if (!dead_ && (down_ || sw_.hold))
            cancel_touch();
        if (!dead_)
            log_info("funeos: style touch held by view %u at %lld\n", (unsigned)view_.seq, (long long)now);
        dead_ = e.kind != Ev::TouchUp;
        down_ = false;
        return Act::None;
    }
    if (pre_touch(e, now))
        return Act::Column;
    if (sheet_.timed)
        sheet_.due = e.kind == Ev::TouchUp ? now + ms_of(tok::rail_menuHold) : -1;
    if (swipe_takes(e) && !(sw_.early && e.kind == Ev::TouchMove)) {
        if (e.kind == Ev::TouchUp)
            return swipe_lift(e, now);
        if (e.kind == Ev::TouchDown)
            swipe_grab(e, now);
        else
            swipe_move(e, now);
        if (sw_.side == SwipeSide::Rows)
            queue_home(e, now);
        return Act::None;
    }
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        pull_given_ = queue_arm_ = false;
        down_hit_ = false;
        down_x_ = e.x;
        down_y_ = band_y_ = e.y;
        down_at_ = now;
        queue_aims_ = false;
        hold_clear();
        if (menu_up(now)) {
            Event p = std_event(e);
            int tile = tile_at(p.px_x >> kFxBits, p.px_y >> kFxBits, now);
            menu_down_ = true;
            if (tile >= 0 && sq_src_ < 0 && !(tile == wh_.lit && menu_dim(tile)))
                menu_press_at(tile, false, now);
            seq_++;
            return Act::None;
        }
        if (pr_.on)
            return pull_event(e, now);
        if (fold_.on)
            return fold_event(e, now);
        edge_.reset();
        drag_.reset();
        press_cancel(now);
        tap_ok_ = true;
        band_low_ = false;
        form_down_ = form_hit(e, now);
        bool pull = pull_band(e, now);
        pr_.page = false;
        pr_.arm = pull;
        if (pull) {
            pr_.g.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
            pr_.vel.clear();
            pr_.vel.add(e.ms, e.x);
        }
        if (edge_down(e)) {
            band_low_ = low_band(e.y);
            edge_.arm(e.x, e.y, edge_band(e.x), band_low_, false, e.ms);
        }
        if (move_.kind == Kind::Rows && queue_side(sides_[front_]))
            queue_touch(e, now);
        const Side& sd = sides_[front_];
        cdrag_ = ColDrag{};
        scrub_on_ = false;
        scrub_arm_ = !busy() && edge_band(e.x) == Gesture::Edge::Right && scrub_list(sd);
        mp_.arm = !busy() && !band_low_ && form_down_ == Form::None && edge_band(e.x) == Gesture::Edge::Right &&
                  map_side(sd);
        if (!busy() && scrolls(sd)) {
            if (!band_low_)
                drag_.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
            vel_.clear();
            tap_ok_ = !scroll_.grab(e.ms);
            Event p = std_event(e);
            Target t = queue_aimed(hit(p.px_x >> kFxBits, p.px_y >> kFxBits));
            down_note(sd, t);
            if (lyric_side(sd))
                lyric_down(t, now);
            if (lyric_side(sd) && !lyr_.out && (t.hit == Hit::Hero || edge_.state() != Gesture::State::Idle))
                lyric_pay(now);
            if (t.hit == Hit::Column && form_down_ == Form::None && !band_low_ && curve_.on) {
                int x = p.px_x >> kFxBits, px = x, py = 0;
                bool point = t.n < (int)curve_.bands.size();
                if (point)
                    curve_spot(sd, t.n, now, px, py);
                if (t.n != kCurveGraph && t.n != kCurveTile)
                    cdrag_ = {t.n, p.px_y >> kFxBits, 0, false, x, px - x,
                              point ? curve_.bands[(size_t)t.n].y100 / 100.0f : 0};
            } else if (t.hit == Hit::Column && form_down_ == Form::None && !band_low_) {
                cdrag_ = {t.n, p.px_y >> kFxBits, cols_.cols[(size_t)t.n].gain10, false, p.px_x >> kFxBits};
            }
            if (!tap_ok_ && !pull && !scrub_arm_ && !mp_.arm && cdrag_.col < 0 && !sheet_on())
                drag_.caught();
            bool free = tap_ok_ && form_down_ == Form::None && !pull;
            if (free && dips(sd, t))
                dip_start(t, p.px_x >> kFxBits, p.px_y >> kFxBits, now);
            else if (free && t.hit == Hit::Row && pressable(sd, t.n))
                press_start(t.n, now, true);
            else if (free && t.hit == Hit::Tile && ctl_h(sd))
                ctl_start(t.n, now + kPressRest);
            if (free &&
                ((t.hit == Hit::Row && pressable(sd, t.n) && !sign_page(sd) && !sheet_on()) || t.hit == Hit::Item ||
                 (t.hit == Hit::Device && t.n < kDevTiles && !sheet_on()) || (home_cover(t.hit) && covers_calm())))
                hold_arm(t, now);
        }
        if (mp_.arm && (std_event(e).px_x >> kFxBits) >= px_of(tok::rail_x0))
            mp_.due = e.ms == replay_at_ ? std::max(now, e.ms + kPressRest) : now + ms_of(tok::input_keyHoldMs);
        rd_.armed = rd_.on = false;
        if (!busy() && lyric_side(sd) && form_down_ == Form::None) {
            rd_.armed = tm_.to < 0 && rv_.at < 0 && now_.seekable && !now_.seek && !low_band(e.y) &&
                        edge_band(e.x) == Gesture::Edge::Right;
            rd_.y = std_event(e).px_y >> kFxBits;
            if (rd_.armed)
                drag_.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
        }
        if (!busy() && np_side(sd) && form_down_ == Form::None) {
            Event p = std_event(e);
            Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
            rd_.armed = tm_.to < 0 && rv_.at < 0 && now_.seekable && !now_.seek && !low_band(e.y) &&
                        edge_band(e.x) == Gesture::Edge::Right;
            rd_.y = p.px_y >> kFxBits;
            down_note(sides_[front_], t);
            if (t.hit == Hit::Hero && edge_.state() == Gesture::State::Idle)
                lyric_press(now);
            queue_arm_ = queue_.n > 0 && now_.valid && !now_.phone && tm_.to < 0 && rv_.to < 0 && !low_band(e.y) &&
                         edge_band(e.x) != Gesture::Edge::Right && (p.px_x >> kFxBits) < px_of(tok::rail_x0) &&
                         rd_.y >= kNextTop && rd_.y < kNextFoot;
            if (rd_.armed || queue_arm_ || t.hit == Hit::Next || t.hit == Hit::Nine)
                drag_.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
            if (t.hit == Hit::Nine)
                dip_start(t, p.px_x >> kFxBits, p.px_y >> kFxBits, now);
            if (t.hit == Hit::Next) {
                dip_start(t, p.px_x >> kFxBits, p.px_y >> kFxBits, now);
                hold_arm(t, now);
            }
        }
        return Act::None;
    }
    if (fold_down_ != FoldDown::None)
        return fold_event(e, now);
    if (pr_.on && !pull_given_) {
        Act a = pull_event(e, now);
        if (!pull_given_) {
            down_ = down_ && e.kind != Ev::TouchUp;
            return a;
        }
    }
    if (mp_.on && e.kind == Ev::TouchMove) {
        map_move(e);
        return Act::None;
    }
    if (pr_.arm && e.kind == Ev::TouchMove) {
        pr_.g.move(e.x, e.y, e.ms);
        pr_.vel.add(e.ms, e.x);
        Gesture::State st = pr_.g.state();
        Event was = e;
        was.x = down_x_;
        was.y = down_y_;
        Event a = std_event(was), b = std_event(e);
        int in = (a.px_x >> kFxBits) - (b.px_x >> kFxBits), dy = (b.px_y >> kFxBits) - (a.px_y >> kFxBits);
        if (st != Gesture::State::Vertical && in >= kSwipeStart && in * 10 > std::abs(dy) * 14) {
            pull_start(e, now);
            return Act::None;
        }
        if (st != Gesture::State::Pending) {
            pull_disarm();
            pr_.page = true;
        }
    }
    if (lyr_.arm >= 0 && (e.kind != Ev::TouchMove || !touch_tap(down_x_, down_y_, e.x, e.y)))
        lyr_.arm = -1;
    if ((hold_at_ >= 0 || mp_.due >= 0) && e.kind == Ev::TouchMove && !touch_tap(down_x_, down_y_, e.x, e.y))
        hold_clear();
    if (mp_.due >= 0 && e.kind == Ev::TouchMove)
        band_y_ = e.y;
    if (menu_down_ && e.kind == Ev::TouchMove) {
        if (wh_.press >= 0 && !wh_.play && wh_.lift < 0 && !touch_tap(down_x_, down_y_, e.x, e.y))
            menu_lift(now);
        return Act::None;
    }
    if (e.kind == Ev::TouchMove && edge_.state() != Gesture::State::Idle) {
        edge_.move(e.x, e.y, e.ms);
        band_y_ = e.y;
        if (band_low_ && edge_.state() != Gesture::State::Pending)
            press_cancel(now);
        if (edge_.state() == Gesture::State::Horizontal && !rd_.on)
            rd_.armed = false;
        bool lets = !sw_.on && eq_held(), rows = sw_.hold && sw_.side == SwipeSide::Rows;
        bool took = !rows && swipe_follow(e, now);
        if (lets && sw_.on)
            return Act::Accept;
        if (took)
            return Act::None;
    }
    if (e.kind == Ev::TouchMove && drag_.state() != Gesture::State::Idle) {
        bool was = drag_.state() == Gesture::State::Vertical;
        drag_.move(e.x, e.y, e.ms);
        Gesture::State st = drag_.state();
        if (was && st == Gesture::State::Horizontal)
            scroll_.end_drag();
        if (st != Gesture::State::Pending)
            press_cancel(now);
        if (st == Gesture::State::Vertical && !was && sheet_on()) {
            cancel_touch();
            back_head_ = false;
            return Act::Back;
        }
        Event p = std_event(e);
        int px = p.px_x >> kFxBits, py = p.px_y >> kFxBits;
        if (sw_.hold && sw_.side == SwipeSide::Rows) {
            queue_early(e, now);
            return Act::None;
        }
        if (queue_arm_ && !busy() && queue_.n > 0 && now_.valid && !now_.phone && queue_rises(e)) {
            queue_pull(e, now);
            return Act::None;
        }
        queue_arm_ = queue_arm_ && st == Gesture::State::Pending;
        bool along = st != Gesture::State::Horizontal && !busy();
        if (st == Gesture::State::Vertical && rd_.armed && !rd_.on && !busy()) {
            rd_.pose = fill_top(now);
            rd_.pull = bar_run(rd_.pose, py, now);
            dev_did(DevDid::Drag, DevZone::Seek, now);
            rd_.on = true;
            rd_.out = -1;
            rd_.hold = -1;
            rd_.track = slots_[line_slot_].now.track;
            if (tab_stays(Tab::Volume))
                tab_out(now);
            edge_.reset();
            log_info("funeos: style seek drag at %lld from %d\n", (long long)now, rd_.pose);
        }
        if (rd_.on) {
            rd_.pull.finger = py;
            rd_.y = bar_now(rd_.pull, now);
            seq_++;
        }
        if (curve_.on && cdrag_.col >= 0 && !busy() && cols_side(sides_[front_]))
            return curve_drag(e) ? Act::Column : Act::None;
        if (cdrag_.col >= 0 && !busy() && cdrag_.col < (int)cols_.cols.size() && cols_side(sides_[front_]) &&
            (cdrag_.on || (along && bar_starts(cdrag_.y - py, px - cdrag_.x)))) {
            int lo = cols_.gain_min, hi = cols_.gain_max, span = col_y(lo) - col_y(hi);
            if (!cdrag_.on)
                cdrag_.y += py < cdrag_.y ? -kSwipeStart : kSwipeStart;
            int dy = cdrag_.y - py;
            dev_did(DevDid::Drag, DevZone::Page, now);
            cdrag_.on = true;
            tap_ok_ = false;
            col_act_ = {cdrag_.col, std::clamp(cdrag_.gain10 + dy * (hi - lo) / std::max(span, 1), lo, hi), true,
                        false};
            return Act::Column;
        }
        if (st == Gesture::State::Vertical && scrub_arm_ && !scrub_on_ && !busy())
            scrub_start(sides_[front_], now);
        if (st == Gesture::State::Vertical && mp_.arm && !busy()) {
            map_start(e.y, e.ms, now);
        } else if (st == Gesture::State::Vertical && scrub_on_ && !busy()) {
            scrub_move(e.y, now);
        } else if (st == Gesture::State::Vertical && !rd_.on && scrolls(sides_[front_])) {
            dev_did(DevDid::Drag, DevZone::Scroll, now);
            bool lets = !was && eq_held();
            find_shut_ = find_shut_ || (kb_find_ && search_side(sides_[front_]));
            if (!was && lyric_side(sides_[front_]))
                lyric_drag(now);
            if (!was)
                scroll_.begin(drag_.start_y(), drag_.start_ms());
            tap_ok_ = false;
            pos64 was_at = scroll_.pos();
            scroll_.drag(e.y, e.ms);
            if (scroll_.pos() != was_at)
                dragged_ = now;
            vel_.add(e.ms, e.y);
            seq_++;
            if (lets)
                return Act::Accept;
        }
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    hold_clear();
    if (pr_.arm) {
        pull_disarm();
        Event p = std_event(e);
        Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
        const Side& sd = sides_[front_];
        if (down_ && tap_ok_ && form_down_ == Form::None && !busy() && scrolls(sd) &&
            touch_tap(down_x_, down_y_, e.x, e.y) && (t.hit == Hit::Row || t.hit == Hit::Item) &&
            (t.hit != Hit::Row || pressable(sd, t.n)))
            press_start(t.n, now);
        if (down_ && tap_ok_ && form_down_ == Form::None && !busy() && t.hit == Hit::Tile && ctl_h(sd) &&
            touch_tap(down_x_, down_y_, e.x, e.y))
            ctl_start(t.n, now);
    }
    if (std::exchange(menu_down_, false)) {
        bool tap = down_ && touch_tap(down_x_, down_y_, e.x, e.y), keys = menu_keys(now);
        if (tap && keys)
            dev_tap(now);
        int tile = wh_.press >= 0 && !wh_.play && wh_.lift < 0 ? wh_.press : -1;
        down_ = false;
        if (tile >= 0)
            menu_lift(now);
        if (Event p = std_event(e); tap && keys && tile < 0 && menu_dim(wh_.lit) &&
                                    tile_at(p.px_x >> kFxBits, p.px_y >> kFxBits, now) == wh_.lit)
            return Act::None;
        if (!tap || tile < 0 || !keys) {
            if (keys)
                menu_out(now);
            return Act::None;
        }
        if (form_.in_at >= 0)
            form_.hold_from = now;
        if (tile != wh_.lit) {
            wh_.turn0 = menu_pos(now);
            wh_.turn_at = wheel_from(now);
            wh_.lit = tile;
            seq_++;
            return Act::None;
        }
        menu_act_ = tile;
        MenuRow k = wh_.rows.row[tile];
        menu_carry_ = k == MenuRow::Library || k == MenuRow::Play || k == MenuRow::PageShuffle;
        return Act::Menu;
    }
    if (std::exchange(cdrag_.on, false)) {
        col_act_.first = false;
        drag_.reset();
        edge_.reset();
        band_low_ = down_ = false;
        col_act_.drag = false;
        col_act_.lift = true;
        return Act::Column;
    }
    if (rd_.on) {
        seek_to_ = drag_ms(rd_.pull.finger);
        seek_of_ = rd_.track;
        rd_.out0 = drag_top(now);
        rd_.out = now;
        rd_.on = rd_.armed = false;
        drag_.reset();
        edge_.reset();
        band_low_ = down_ = false;
        log_info("funeos: style seek drag lift at %lld to %lld\n", (long long)now, (long long)seek_to_);
        return Act::Seek;
    }
    rd_.armed = false;
    bool dragged = mp_.on || drag_.state() == Gesture::State::Vertical, scrubbed = scrub_on_, mapped = mp_.arm;
    bool stops = drag_.stops();
    if (scrubbed && !busy()) {
        scrub_move(e.y, now);
        if (scrub_on_ && scrub_to_ >= 0 && scrub_to_ != scrub_at_)
            scrub_jump(now);
    }
    drag_.reset();
    scrub_end(now);
    if (!mp_.on)
        vel_.add(e.ms, e.y);
    else if (mp_.till < 0 && !set_tops_.empty())
        vel_.add(e.ms, (fx)-map_goal());
    bool ran = map_lift(now);
    map_end(now);
    if (bar_open())
        bar_last_ = now;
    if (dragged && !scrubbed && !ran && scrolls(sides_[front_])) {
        if (stops)
            scroll_.end_drag();
        else
            scroll_.release(now, vel_);
    }
    lift_press(now);
    Gesture::Edge armed = edge_.edge();
    Swipe sw = edge_.state() != Gesture::State::Idle ? edge_.up(e.x, e.y, e.ms, e.bare_lift) : Swipe::None;
    bool low = std::exchange(band_low_, false);
    edge_.reset();
    bool back =
        (armed == Gesture::Edge::Left && sw == Swipe::Right) || (armed == Gesture::Edge::Right && sw == Swipe::Left);
    bool tap = down_ && tap_ok_ && !dragged && touch_tap(down_x_, down_y_, e.x, e.y);
    down_ = false;
    if (back && (viewing() || stack_.back().shared || lyric_opened())) {
        back_head_ = false;
        return Act::Back;
    }
    if (back && find_typed()) {
        find_act_ = FindAct::Shut;
        return Act::Find;
    }
    if (back) {
        left_ = leave(now);
        return Act::Left;
    }
    if (low && sw == Swipe::Up && (!viewing() || stack_.size() > 1))
        return Act::Home;
    if (!tap)
        return Act::None;
    Event p = std_event(e);
    if (mapped && !busy() && (p.px_x >> kFxBits) >= px_of(tok::rail_x0)) {
        dev_tap(now);
        map_tap(e.y, now);
        return Act::None;
    }
    Target t = queue_aimed(hit(p.px_x >> kFxBits, p.px_y >> kFxBits));
    if (down_hit_ && (home_cover(down_t_.hit) || home_cover(t.hit)))
        t = home_cover(down_t_.hit) ? down_t_ : Target{};
    if (down_moved(sides_[front_], t)) {
        log_info("funeos: style tap left out, the list moved under it at %lld\n", (long long)now);
        return Act::None;
    }
    if ((!home_cover(t.hit) && t.hit != Hit::Next) || now - down_at_ < ms_of(tok::input_keyHoldMs))
        dev_tap(now);
    int tapped = front_;
    const Side& sd = sides_[front_];
    Screen s = (Screen)sd.screen;
    bool outside = t.hit != Hit::Header && t.hit != Hit::Row && t.hit != Hit::Field;
    if (sheet_on() && t.hit != Hit::Header && !(t.hit == Hit::Row && pressable(sd, t.n)) &&
        !(t.hit == Hit::Device && t.n > kDevTiles)) {
        form_down_ = Form::None;
        back_head_ = false;
        return Act::Back;
    }
    if (bar_typed(p.px_x >> kFxBits, p.px_y >> kFxBits)) {
        form_down_ = Form::None;
        return Act::Type;
    }
    if ((eq_held() && !eq_takes(t)) ||
        (viewing() && sd.view && sd.view->edit >= 0 && outside)) {
        form_down_ = Form::None;
        return Act::Accept;
    }
    if (form_down_ != Form::None) {
        bool card = std::exchange(form_down_, Form::None) == Form::Card, ring = false;
        Rect c = card ? tab_box(now) : Rect{};
        if (card && !c.empty() && playing_cover(front_, ring).empty())
            push_move(Screen::Np, kNone, now, c, false, Hit::None, true);
        else if (card)
            open(Screen::Np, kNone, now);
        if (card)
            tab_out(now);
        return Act::None;
    }
    if (lyric_side(sd))
        return lyric_tap(down_hit_ ? down_t_ : t, now);
    switch (t.hit) {
    case Hit::Field:
        if (search_side(sd)) {
            find_act_ = t.n ? FindAct::Clear : FindAct::Type;
            return Act::Find;
        }
        if (!sd.view || t.n < 0 || t.n >= (int)sd.view->words.size())
            return Act::None;
        act_row_ = 0;
        answer_ = {(uint32_t)vent_.key, t.n, sd.view->words[(size_t)t.n]};
        return Act::Answer;
    case Hit::Device:
        if (int k = t.n - kDevTiles; k >= 0) {
            const DevTile& d = devs_[(size_t)dev_at_hit(t.n)].dev;
            if (k > 0 && sheet_on() && k <= (int)d.verbs.size()) {
                answer_ = {view_.seq, k - 1, d.verbs[(size_t)k - 1]};
                return Act::Answer;
            }
            if (k > 0 ? k > (int)d.verbs.size() : !d.played)
                return Act::None;
            set_press_ = {kDevKey, k ? d.path : std::string(), k};
            return Act::Press;
        }
        devs_[(size_t)t.n].tap = devs_[(size_t)t.n].dev.on ? -1 : now;
        set_press_ = {kDevKey, devs_[(size_t)t.n].dev.path};
        seq_++;
        return Act::Press;
    case Hit::Column:
        if (curve_.on)
            return curve_tap(t.n, p.px_x >> kFxBits, p.px_y >> kFxBits);
        col_act_ = {t.n, 0, false, false};
        return Act::Column;
    case Hit::Tile:
        if (ctl_h(sd)) {
            if (ctl_.n != t.n || ctl_.out >= 0 || ctl_.keep)
                return Act::None;
            ctl_.at = std::min(ctl_.at, now);
            ctl_.keep = t.n == kCtlMore;
            ctl_.out = ctl_.keep ? -1 : std::max(now, ctl_.at + ms_of(tok::rail_answerMs));
            ctl_act_ = t.n;
            seq_++;
            return Act::Ctl;
        }
        answer_ = {(uint32_t)vent_.key, t.n, sd.view->words[(size_t)t.n]};
        return Act::Answer;
    case Hit::Hero:
        if (np_side(sd)) {
            lyric_open(now);
            return Act::None;
        }
        open(Screen::Np, kNone, now);
        return Act::None;
    case Hit::Item: {
        int at = home_at(t.n);
        if (at < (int)std::size(kHomeScreens)) {
            open(kHomeScreens[at], kNone, now);
            rise(tapped, t.n);
        }
        act_row_ = t.n;
        return at < (int)std::size(kHomeScreens) ? Act::None : at == kRadioRow ? Act::Radio : Act::Settings;
    }
    case Hit::Recent:
    case Hit::Pin:
    case Hit::Heard: {
        if (now - down_at_ >= ms_of(tok::input_keyHoldMs))
            return Act::None;
        bool pin = t.hit == Hit::Pin, heard = t.hit == Hit::Heard;
        Rect at = heard ? heard_whole(sd, t.n) : recent_whole(pin, t.art.thing, t.art.id, now);
        if (t.art.thing == Thing::Album) {
            push_move(Screen::Album, t.art.id, now, at, false, t.hit);
            home_src_ = t.art;
            return Act::None;
        }
        if (t.art.thing == Thing::Artist) {
            push_move(Screen::ArtistAlbums, t.art.id, now, at, false, t.hit);
            return Act::None;
        }
        play_ask_ = {Screen::Home, t.art.id, (uint32_t)t.n};
        play_ask_.pin = pin;
        play_ask_.heard = heard;
        return Act::Play;
    }
    case Hit::Nine: {
        const HomeArt& h = shown_.home.songs[(size_t)t.n];
        play_ask_ = {h.thing == Thing::Album ? Screen::Album : Screen::Home, h.id,
                     h.thing == Thing::Album ? 0 : (uint32_t)t.n};
        return Act::Play;
    }
    case Hit::Next:
        if (now - down_at_ >= ms_of(tok::input_keyHoldMs))
            return Act::None;
        if (row_heard(slots_[next_set()].now, t.n)) {
            play_ask_ = {Screen::Home, t.song, (uint32_t)t.n};
            return Act::Play;
        }
        next_t_ = t;
        press_.next = press_.next || (press_.row == t.n && press_.side == tapped);
        if (row_busy(t.n)) {
            next_at_ = now;
            log_info("funeos: style next row %d waits for the rows at %lld\n", t.n, (long long)now);
            return Act::None;
        }
        return Act::Next;
    case Hit::Header:
        if (viewing() || stack_.back().shared) {
            back_head_ = true;
            return Act::Back;
        }
        if (find_typed()) {
            find_act_ = FindAct::Shut;
            return Act::Find;
        }
        left_ = leave(now);
        return Act::Left;
    case Hit::Row:
        break;
    default:
        return Act::None;
    }
    Item it;
    if (!list_item(sd, t.n, it))
        return Act::None;
    Rect cover = row_art(sd, t.n);
    switch (s) {
    case Screen::Music:
        if (find_row(t.n)) {
            act_row_ = t.n;
            find_act_ = FindAct::Open;
            return Act::Find;
        }
        open(kMusicScreens[t.n], kNone, now);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Albums:
    case Screen::Audiobooks:
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums:
        if (it.tracked)
            break;
        if (it.album != kNone)
            push_move(Screen::Album, it.album, now, cover, sd.rings && sd.ring_row == t.n);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Artists:
        push_move(Screen::ArtistAlbums, artist_at((uint32_t)t.n), now, cover, false);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Search:
        if (it.head || find_old(sd))
            return Act::None;
        if (it.track != kNone)
            break;
        if (it.artist != kNone)
            push_move(Screen::ArtistAlbums, it.artist, now, cover, false);
        else
            push_move(Screen::Album, it.album, now, cover, sd.rings && sd.ring_row == t.n);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Genres:
        open(Screen::GenreAlbums, (uint32_t)t.n, now);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Playlists:
        push_move(Screen::Playlist, (uint32_t)t.n, now, cover, false);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Folders:
        if (!it.tracked) {
            const Folders& f = *sd.lib.folders;
            open(Screen::Folders, f.dir(folder_of(f, sd.item)).child + (uint32_t)t.n, now);
            rise(tapped, t.n);
            return Act::None;
        }
        break;
    case Screen::Queue:
        queue_tap_ = *queue_at(sd, t.n);
        return Act::Queue;
    case Screen::Album:
        if (!shelf_album(sd.item))
            break;
        act_row_ = t.n;
        return Act::Read;
    case Screen::Playlist:
    case Screen::Songs:
        break;
    case Screen::Shared:
        if ((!set_page(sd) && !sign_page(sd)) || !pressable(sd, t.n))
            return Act::None;
        act_row_ = t.n;
        if (sign_page(sd)) {
            sign_cancel_ = pinned(sd, t.n);
            return Act::Sign;
        }
        if (sd.item == kNone && (sd.page == PageId::Eq || sd.page == PageId::Bt)) {
            set_press_ = {model(sd).pivots[(size_t)t.n], {}};
            return Act::Press;
        }
        if (sd.item == kNone) {
            push_pivot(model(sd).pivots[(size_t)t.n], now);
            return Act::None;
        }
        if (const SetRow& r = (*rows_at(sd))[(size_t)t.n]; sheet_on()) {
            answer_ = {view_.seq, r.verb, r.title};
            return Act::Answer;
        } else {
            set_press_ = {r.key, r.svc, !r.pair.empty() && (p.px_x >> kFxBits) >= kMenuHalf};
        }
        return Act::Press;
    case Screen::View: {
        int i = view_item(sd, t.n);
        if (!pressable(sd, t.n))
            return Act::None;
        act_row_ = swap_row_ = t.n;
        answer_ = {(uint32_t)vent_.key, i, sd.view->words[(size_t)i], sd.view->ask};
        return Act::Answer;
    }
    default:
        return Act::None;
    }
    play_ask_ = {s, sd.item, (uint32_t)t.n};
    return Act::Play;
}

void Style::write_marks()
{
    Surface s = mark_.surface();
    auto put = [&](int x, int y, int v) { s.at(x, y) = LiveF::pack((uint32_t)v << 8); };
    for (int i = 0; i < kMarks; i++) {
        Coverage cv;
        if (i == kMarkPlay)
            path_coverage(kPlayInkCentred, true, kMarkSide, cv, kGlyphScale);
        else
            glyph_coverage(i == kMarkPrev ? "previous" : i == kMarkNext ? "next" : "pause", kMarkSide, cv, kGlyphScale);
        Rect r = mark_rect(i);
        for (int y = 0; y < cv.h; y++)
            for (int x = 0; x < cv.w; x++)
                put(r.x0 + x, r.y0 + y, cv.rot[cv.index(x, y)]);
    }
    Coverage icons[kIconOne], one, person;
    for (int i = 0; i < kIconOne; i++) {
        if (i == kIconPlay)
            path_coverage(kPlayInkCentred, true, kIconSide, icons[i]);
        else if (i == kIconPin)
            path_coverage(kPinPath, false, kIconSide, icons[i]);
        else
            glyph_coverage(i == kIconShuffle ? "shuffle" : i == kIconRepeat ? "repeat" : "album", kIconSide, icons[i]);
    }
    glyph_coverage("one", kMarkSide, one);
    glyph_coverage("person", kIconSide, person);
    auto at = [](const Coverage& cv, int x, int y) {
        return x >= 0 && y >= 0 && x < cv.w && y < cv.h ? (int)cv.rot[cv.index(x, y)] : 0;
    };
    int pad = (kOnSide - kIconSide) / 2, ox = kOnSide - kMarkSide;
    for (int i = 0; i < kIconCells; i++) {
        Rect r = icon_rect(i);
        bool on = i >= kIconOnShuffle, plain = i < kIconOne;
        const Coverage& ic = plain ? icons[i]
                             : icons[i == kIconOnShuffle ? kIconShuffle : i == kIconOnPin ? kIconPin : kIconRepeat];
        bool ones = i == kIconOne || i == kIconOnOne;
        for (int y = 0; y < r.y1 - r.y0; y++)
            for (int x = 0; x < r.x1 - r.x0; x++) {
                int v = plain ? at(ic, x, y) : at(ic, x - pad, y - pad);
                if (ones)
                    v = std::max(v, at(one, x - ox, y));
                put(r.x0 + x, r.y0 + y, on ? 255 - v : v);
            }
    }
    Coverage heart[2], hearts[2];
    auto hearted = [&](int side, Coverage* out) {
        glyph_coverage("heartOpen", side, out[0]);
        glyph_coverage("heartIn", side, out[1]);
        for (size_t i = 0; i < out[1].rot.size(); i++)
            out[1].rot[i] = std::max(out[1].rot[i], out[0].rot[i]);
    };
    hearted(kIconSide, heart);
    hearted(kCtlHeartSide, hearts);
    for (int y = 0; y < kIconSide; y++)
        for (int x = 0; x < kIconSide; x++) {
            put(kHeartOff.x0 + x, kHeartOff.y0 + y, at(heart[0], x, y));
            put(kPersonCell.x0 + x, kPersonCell.y0 + y, at(person, x, y));
        }
    for (int y = 0; y < kOnSide; y++)
        for (int x = 0; x < kOnSide; x++)
            put(kHeartOn.x0 + x, kHeartOn.y0 + y, 255 - at(heart[1], x - pad, y - pad));
    for (int y = kSolidInk.y0; y < kSolidInk.y1; y++)
        for (int x = kSolidInk.x0; x < kSolidInk.x1; x++)
            put(x, y, 255);
    for (bool plug : {false, true}) {
        Coverage sign;
        glyph_coverage(power_glyph(plug), kBatteryCellH, sign);
        Rect r = power_cell(plug);
        for (int y = 0; y < r.y1 - r.y0; y++)
            for (int x = 0; x < r.x1 - r.x0; x++)
                put(r.x0 + x, r.y0 + y, at(sign, x + (kBatteryCellH - kPowerCellW) / 2, y));
    }
    constexpr const char* kCtlGlyph[] = {"play", "shuffle", "queueNext", "queueAdd", "more",
                                         "pause", "up", "down", "cross", "heartOpen", "heartIn"};
    static_assert(sizeof kCtlGlyph / sizeof kCtlGlyph[0] == (size_t)kCtlCells,
                  "each control and each row action has its glyph");
    for (int i = 0; i < kCtlCells; i++) {
        Coverage cv, list;
        glyph_coverage(kCtlGlyph[i], kCtlSide, cv);
        if (i == kCtlNext)
            glyph_coverage("queueNextList", kCtlSide, list);
        bool own = i == kCtlHeart || i == kCtlHearted;
        const Coverage& h = hearts[i == kCtlHearted];
        int in = (kCtlHeartSide - kCtlSide) / 2;
        Rect r = ctl_rect(i);
        for (int y = 0; y < kCtlSide; y++)
            for (int x = 0; x < kCtlSide; x++)
                put(r.x0 + x, r.y0 + y, own ? at(h, x + in, y + in) : std::max(at(cv, x, y), at(list, x, y)));
    }
    for (int i = 0; i < kSignCells; i++) {
        Coverage cv;
        path_coverage(kSignPath[i], false, kCtlSide, cv);
        Rect r = sign_rect(i);
        for (int y = 0; y < kCtlSide; y++)
            for (int x = 0; x < kCtlSide; x++)
                put(r.x0 + x, r.y0 + y, at(cv, x, y));
    }
    mark_gen_++;
    seq_++;
}

void Style::write_digits()
{
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true;
    Surface m = mark_.surface();
    auto row = [&](fx size, int w, int h, Rect (*cell)(int), int* w64) {
        TextStyle st{Weight::StyleBold, px_of(size)};
        int base = (h + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
        Buffer scratch(w, h);
        for (int d = 0; d < kDigitCells; d++) {
            Canvas c(scratch.surface());
            c.fill({0, 0, w, h}, 0);
            const char t[2] = {(char)('0' + d), 0};
            w64[d] = fonts_.width64(st, t);
            ok = fonts_.draw(c, st, t, (w * 64 - w64[d]) / 2, base, 0xffffff, 256) && ok;
            Surface s = scratch.surface();
            Rect r = cell(d);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    m.at(r.x0 + x, r.y0 + y) = LiveF::pack((LiveF::unpack(s.at(x, y)) >> 8 & 255) << 8);
        }
    };
    row(tok::rail_volNumber, kDigitW, kDigitH, digit_rect, digit_w64_);
    row(tok::rail_menuNumber, kNumberW, kNumberH, number_rect, number_w64_);
    TextStyle times{Weight::StyleMedium, px_of(tok::rail_npTime)};
    times.tabular = true;
    Buffer cell(kTimeWide, kTimeH);
    for (int i = 0; i < kTimeCells; i++) {
        Canvas c(cell.surface());
        c.fill({0, 0, kTimeWide, kTimeH}, 0);
        std::string t = i == kTimeSlash  ? " / "
                        : i < kTimePairs ? std::to_string(i)
                                         : std::to_string(i - kTimePairs) + ":";
        GlyphRun g = fonts_.run(times, t, Dir::Auto);
        time_w64_[i] = g.width64;
        ok = fonts_.draw(c, g, kTimePad * 64, time_base(i), 0xffffff, 256) && ok;
        Surface s = cell.surface();
        Rect r = time_rect(i);
        for (int y = 0; y < r.y1 - r.y0; y++)
            for (int x = 0; x < r.x1 - r.x0; x++)
                m.at(r.x0 + x, r.y0 + y) = LiveF::pack((LiveF::unpack(s.at(x, y)) >> 8 & 255) << 8);
    }
    digits_ = ok && fonts_.owed_epoch() == epoch;
    if (!digits_) {
        digits_failed_ = !fonts_.owes() && fonts_.deferrals() == deferred;
        digits_rev_ = fonts_.plain_rev();
        if (digits_failed_ && !std::exchange(digits_said_, true))
            fprintf(stderr, "funeos: style volume digits not drawn, no glyph owed\n");
        return;
    }
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks digits written, 100 is %d px of 64 at %d px and %d at %d px\n",
             digit_w64_[1] + 2 * digit_w64_[0], px_of(tok::rail_volNumber), number_w64_[1] + 2 * number_w64_[0],
             px_of(tok::rail_menuNumber));
}

void Style::write_letters()
{
    TextStyle st{Weight::StyleMedium, px_of(tok::rail_statusText)};
    int base = (kLetterSide + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true;
    Buffer scratch(kLetterSide, kLetterSide);
    Surface m = mark_.surface();
    for (int i = 0; i < kSectionCount; i++) {
        Canvas c(scratch.surface());
        c.fill({0, 0, kLetterSide, kLetterSide}, 0);
        std::string t = section_letter(i);
        if (t.size() == 1 && t[0] >= 'a' && t[0] <= 'z')
            t[0] = (char)(t[0] - 'a' + 'A');
        int w64 = fonts_.width64(st, t.c_str());
        ok = fonts_.draw(c, st, t.c_str(), (kLetterSide * 64 - w64) / 2, base, 0xffffff, 256) && ok;
        Surface s = scratch.surface();
        Rect r = letter_rect(i);
        for (int y = 0; y < kLetterSide; y++)
            for (int x = 0; x < kLetterSide; x++)
                m.at(r.x0 + x, r.y0 + y) = LiveF::pack((LiveF::unpack(s.at(x, y)) >> 8 & 255) << 8);
    }
    letters_ = ok && fonts_.owed_epoch() == epoch;
    if (!letters_) {
        letters_failed_ = !fonts_.owes() && fonts_.deferrals() == deferred;
        letters_rev_ = fonts_.plain_rev();
        if (letters_failed_ && !std::exchange(letters_said_, true))
            fprintf(stderr, "funeos: style scrub letters not drawn, no glyph owed\n");
        return;
    }
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks letters written\n");
}

void Style::write_words()
{
    TextStyle st{Weight::StyleBold, px_of(tok::rail_volNumber)};
    int ascent = fonts_.ascent(st.px), descent = fonts_.descent(st.px), base = (kDigitH + ascent - descent) / 2;
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true;
    int w64[kWordCells] = {}, widest = 0;
    Buffer scratch(kWordCell, kDigitH);
    Surface m = mark_.surface();
    for (int i = 0; i < kWordCells; i++) {
        Canvas c(scratch.surface());
        c.fill({0, 0, kWordCell, kDigitH}, 0);
        w64[i] = fonts_.width64(st, kHoldWord[i]);
        widest = std::max(widest, w64[i]);
        ok = fonts_.draw(c, st, kHoldWord[i], 0, base, 0xffffff, 256) && ok;
        Surface s = scratch.surface();
        Rect r = word_rect(i);
        for (int y = 0; y < kDigitH; y++)
            for (int x = 0; x < kWordCell; x++)
                m.at(r.x0 + x, r.y0 + y) = LiveF::pack((LiveF::unpack(s.at(x, y)) >> 8 & 255) << 8);
    }
    int wide = (widest + 63) / 64;
    for (int i = 0; i < kWordCells; i++)
        hold_w_[i] = (w64[i] + 63) / 64;
    bool fits = wide <= kWordCell;
    words_ = ok && fits && fonts_.owed_epoch() == epoch;
    if (!words_) {
        words_failed_ = !fits || (!fonts_.owes() && fonts_.deferrals() == deferred);
        words_rev_ = fonts_.plain_rev();
        if (words_failed_ && !std::exchange(words_said_, true))
            fprintf(stderr, "funeos: style hold words not drawn, widest %d px of a %d px cell, %s\n", wide,
                    kWordCell, fits ? "no glyph owed" : "past the cell");
        return;
    }
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks hold words written, widths %d %d of %d px, ascent %d descent %d of %d\n",
             (w64[0] + 63) / 64, (w64[1] + 63) / 64, kWordCell, ascent, descent, kDigitH);
}

void Style::write_home_words()
{
    TextStyle st{Weight::StyleRegular, px_of(tok::rail_recentLabel)};
    int ascent = fonts_.ascent(st.px), descent = fonts_.descent(st.px);
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true;
    int w64[kMarkWords] = {}, over = 0;
    Surface m = mark_.surface();
    for (int i = 0; i < kMarkWords; i++) {
        Rect r = home_word_rect(i);
        int w = r.x1 - r.x0, h = r.y1 - r.y0, top = 0, bottom = 0;
        Buffer scratch(w, h);
        Canvas c(scratch.surface());
        c.fill({0, 0, w, h}, 0);
        fonts_.ink_rows(st, kHomeWord[i], top, bottom);
        home_word_base_[i] = (h + ascent - descent) / 2;
        w64[i] = fonts_.width64(st, kHomeWord[i]);
        over = std::max({over, (w64[i] + 63) / 64 - w, -home_word_base_[i] - top, home_word_base_[i] + bottom - h});
        ok = fonts_.draw(c, st, kHomeWord[i], 0, home_word_base_[i], 0xffffff, 256) && ok;
        Surface s = scratch.surface();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                m.at(r.x0 + x, r.y0 + y) = LiveF::pack((LiveF::unpack(s.at(x, y)) >> 8 & 255) << 8);
    }
    bool fits = over <= 0;
    home_words_ = ok && fits && fonts_.owed_epoch() == epoch;
    if (!home_words_) {
        home_words_failed_ = !fits || (!fonts_.owes() && fonts_.deferrals() == deferred);
        home_words_rev_ = fonts_.plain_rev();
        if (home_words_failed_ && !std::exchange(home_words_said_, true))
            fprintf(stderr, "funeos: style cover labels not drawn, %d px past a cell, %s\n", over,
                    fits ? "no glyph owed" : "past the cell");
        return;
    }
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks cover labels written, widths %d %d %d px, ascent %d descent %d\n",
             (w64[0] + 63) / 64, (w64[1] + 63) / 64, (w64[2] + 63) / 64, ascent, descent);
}

void Style::write_pull()
{
    static constexpr const char* kWord[] = {"Bluetooth", "Shuffle", "Bedtime timer", "Brightness"};
    static constexpr const char* kState[] = {"On", "Off", "End of track", " min left"};
    static constexpr const char* kPower[] = {"Screen off", "Sleep",   "Power off", "USB",
                                             "Recovery",   "Reboot",  "Power"};
    static_assert(std::size(kWord) == (size_t)kPullWords && std::size(kState) == (size_t)kPullStates &&
                      std::size(kPower) == (size_t)kPowerWords && (int)PullRow::Bedtime + 1 == kPullBright,
                  "every pull row, the brightness bar, every power row and the power bar have their word, every state "
                  "its cell");
    TextStyle wst{Weight::StyleSemiBold, px_of(tok::rail_toastTitle)};
    TextStyle sst{Weight::StyleRegular, px_of(tok::rail_toastArtist)};
    int room = px_of(tok::rail_contentX1) - kPullX0 - 2 * px_of(tok::rail_toastInset);
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true;
    int wa = fonts_.ascent(wst.px), wd = fonts_.descent(wst.px);
    int sa = fonts_.ascent(sst.px), sd = fonts_.descent(sst.px);
    bool fits = wa + wd <= kPullWordH && sa + sd <= kPullStateH;
    pull_word_base_ = (kPullWordH + wa - wd) / 2;
    pull_state_base_ = (kPullStateH + sa - sd) / 2;
    Surface m = mark_.surface();
    auto cell_w = [&](const TextStyle& st, const char* s) {
        return ((fonts_.width64(st, s) + 63) / 64 + kPullCellRound - 1) / kPullCellRound * kPullCellRound;
    };
    auto put = [&](const TextStyle& st, const char* s, Rect r, int x64, int base) {
        int w = r.x1 - r.x0, h = r.y1 - r.y0;
        Buffer scratch(w, h);
        Canvas c(scratch.surface());
        c.fill({0, 0, w, h}, 0);
        ok = fonts_.draw(c, st, s, x64, base, 0xffffff, 256) && ok;
        Surface sc = scratch.surface();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                m.at(r.x0 + x, r.y0 + y) = LiveF::pack((LiveF::unpack(sc.at(x, y)) >> 8 & 255) << 8);
    };
    auto row = [&](const TextStyle& st, const char* s, int& x, int y, int h, int base, int cap) {
        int w = cell_w(st, s);
        if (w > cap || x + w > (y == kPullStateY ? time_rect(kTimePairs).x0 : y >= kVerbY ? kSpeedCells.x1 : kMarkW)) {
            fits = false;
            return Rect{};
        }
        Rect r{x, y, x + w, y + h};
        x += w;
        put(st, s, r, 0, base);
        return r;
    };
    auto ink = [&](int x0, int y0, int x1, int y1, uint32_t cover) {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                m.at(kBatteryCell.x0 + x, kBatteryCell.y0 + y) = LiveF::pack(cover << 8);
    };
    int bw = px_of(tok::rail_batteryW) * 3 / 2, bk = px_of(tok::rail_batteryStroke) * 3 / 2;
    int nub = px_of(tok::rail_batteryNubW) * 3, nh = px_of(tok::rail_batteryNubH) * 3 / 2;
    int ny = (kBatteryCellH - nh) / 2;
    ink(0, 0, kBatteryCellW, kBatteryCellH, 0);
    ink(0, 0, bw, kBatteryCellH, 255);
    ink(bk, bk, bw - bk, kBatteryCellH - bk, 0);
    ink(bw, ny, bw + nub / 2, ny + nh, 255);
    ink(bw + nub / 2, ny, kBatteryCellW, ny + nh, 128);
    int x = 0;
    for (int i = 0; i < kPullWords; i++)
        pull_word_[i] = row(wst, kWord[i], x, kPullY, kPullWordH, pull_word_base_, room);
    int under = time_rect(kTimeSlash).x1;
    for (int i = 0; i < kPowerWords; i++) {
        bool low = i >= (int)PowerRow::PowerOff && i <= (int)PowerRow::Recovery;
        power_word_[i] = row(wst, kPower[i], low ? under : x, low ? kNumberY : kPullY, kPullWordH, pull_word_base_,
                             room);
    }
    pull_music_ = row(wst, "Music", x, kPullY, kPullWordH, pull_word_base_, room);
    x = 0;
    int widest = 0;
    for (int d = 0; d < kDigitCells; d++) {
        const char t[2] = {(char)('0' + d), 0};
        widest = std::max(widest, fonts_.width64(sst, t));
    }
    pull_dw64_ = (widest + 63) / 64;
    for (int i = 0; i < kPullStates; i++)
        pull_state_[i] = row(sst, kState[i], x, kPullStateY, kPullStateH, pull_state_base_,
                             i == kPullMin ? room - 3 * pull_dw64_ : room);
    auto digit = [&](int d) {
        const char t[2] = {(char)('0' + d), 0};
        if (x + pull_dw64_ > time_rect(kTimePairs).x0) {
            fits = false;
            return Rect{};
        }
        Rect r{x, kPullStateY, x + pull_dw64_, kPullStateY + kPullStateH};
        put(sst, t, r, (pull_dw64_ * 64 - fonts_.width64(sst, t)) / 2, pull_state_base_);
        x += pull_dw64_;
        return r;
    };
    for (int d = 0; d < kDigitCells; d++)
        pull_digit_[d] = digit(d);
    for (int i = 0; i < kPullTens; i++) {
        Rect one = digit(1), ten = digit(i);
        pull_ten_[i] = {one.x0, one.y0, ten.x1, ten.y1};
    }
    std::vector<int> steps = token_steps(tok::settings_brightnessSteps);
    pull_npct_ = std::min((int)steps.size(), kPullPcts);
    fits = fits && (int)steps.size() <= kPullPcts;
    for (int m : token_steps(tok::settings_sleepSteps))
        pull_sleep_max_ = std::max(pull_sleep_max_, m);
    x = 0;
    for (int j = 0; j < pull_npct_; j++) {
        std::string s = std::to_string(steps[(size_t)j]) + "%";
        pull_pct_v_[j] = steps[(size_t)j];
        pull_pct_[j] = row(sst, s.c_str(), x, kPullPctY, kPullPctH, pull_state_base_, room);
        int end = (fonts_.width64(sst, s.c_str()) + 63) / 64;
        s.pop_back();
        pull_per_ = pull_pct_[j];
        pull_per_.x1 = std::min(pull_per_.x1, pull_per_.x0 + end);
        pull_per_.x0 += (fonts_.width64(sst, s.c_str()) + 32) / 64;
    }
    x = kSpeedX;
    pull_speed_word_ = row(wst, "Speed", x, kVerbY, kPullWordH, pull_word_base_, room);
    x = kSpeedX;
    static constexpr const char* kSpeed[] = {"0.75x", "1.0x", "1.25x", "1.5x", "1.75x", "2.0x"};
    static_assert(std::size(kSpeed) == (size_t)kPullSpeeds && kSpeedSteps == kPullSpeeds, "every speed has its word");
    for (int i = 0; i < kPullSpeeds; i++)
        pull_speed_[i] = row(sst, kSpeed[i], x, kVerbY + kPullWordH, kPullStateH, pull_state_base_, room);
    pulls_ = ok && fits && fonts_.owed_epoch() == epoch;
    if (!pulls_) {
        pulls_failed_ = !fits || (!fonts_.owes() && fonts_.deferrals() == deferred);
        pulls_rev_ = fonts_.plain_rev();
        if (pulls_failed_ && !std::exchange(pulls_said_, true))
            fprintf(stderr, "funeos: style pull words not drawn, %s\n", fits ? "no glyph owed" : "past their cells");
        return;
    }
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks pull words written, word ascent %d descent %d of %d, state %d %d of %d, digit %d px, "
             "%d levels to x %d of %d\n",
             wa, wd, kPullWordH, sa, sd, kPullStateH, pull_dw64_, pull_npct_, x, kMarkW);
}

bool Style::scrub_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    bool sorted = s == Screen::Songs || s == Screen::Albums || s == Screen::Artists || s == Screen::Audiobooks ||
                  s == Screen::GenreAlbums || s == Screen::Genres || s == Screen::Folders || s == Screen::Playlists;
    return sorted && sd.lib.snap && limit_of(sd) > 0;
}

int Style::row_letter(const Side& sd, uint32_t i) const
{
    const Lib& l = sd.lib;
    const Snapshot& s = *l.snap;
    switch ((Screen)sd.screen) {
    case Screen::Songs:
        return s.track(s.song_order(i)).section;
    case Screen::Albums:
        return s.album(s.album_order(i)).section;
    case Screen::Audiobooks:
        return l.books->sections[i];
    case Screen::GenreAlbums:
        return s.album(l.genres->albums[sd.item][i]).section;
    case Screen::Artists: {
        uint32_t v = l.artists ? l.artists->rows[i] : s.artist_order(i);
        return v == kVariousRow ? l.artists->various_section : s.artist(v).section;
    }
    case Screen::Genres:
        return section_key(s.str(l.genres->rows[i].name), false).letter;
    case Screen::Playlists:
        return section_key(l.lists->lists[i].name, false).letter;
    case Screen::Folders: {
        const FolderDir& d = l.folders->dir(folder_of(*l.folders, sd.item));
        return i < d.children ? section_key(l.folders->name(d.child + i), false).letter : kSectionCount;
    }
    default:
        return kSectionCount;
    }
}

void Style::scrub_start(const Side& sd, int64_t now)
{
    int rows = list_size(sd), n = 0;
    uint64_t seen = 0;
    static_assert(kSectionCount <= 64, "a letter's bit fits the set of letters a list has shown");
    for (int i = 0; i < rows && n < kSectionCount; i++) {
        int k = row_letter(sd, (uint32_t)i);
        if (k < 0 || k >= kSectionCount || (seen >> k & 1))
            continue;
        seen |= 1ull << k;
        scrub_sec_[(size_t)n] = (uint8_t)k;
        scrub_row_[(size_t)n] = i;
        n++;
    }
    scrub_n_ = n;
    scrub_at_ = scrub_to_ = -1;
    scrub_since_ = -1;
    scrub_low_ = false;
    scrub_side_ = front_;
    scrub_rows_ = 0;
    scrub_screen_ = sd.screen;
    int lo = px_of(tok::rail_statusH), half = std::max(kScreen.y1 / 2, lo);
    int down = (int)(fx_mul(down_y_, tok::u) >> kFxBits);
    scrub_top_ = std::max(lo, std::min({half, down, kScreen.y1 - n * kLetterSide}));
    scrub_snap_ = sd.lib.snap;
    scrub_on_ = n > 1;
    scrub_arm_ = scrub_on_;
    scrub_in_ = now;
    scrub_out_ = -1;
    if (!scrub_on_)
        return;
    dev_did(DevDid::Drag, DevZone::Letters, now);
    scroll_.stop();
    press_cancel(now);
    tap_ok_ = false;
    seq_++;
}

void Style::scrub_move(fx y, int64_t now)
{
    const Side& sd = sides_[front_];
    int py = (int)(fx_mul(y, tok::u) >> kFxBits), h = kScreen.y1 - scrub_top_;
    if (!scrub_on_ || scrub_n_ <= 0 || h <= 0 || front_ != scrub_side_ || sd.screen != scrub_screen_)
        return;
    if (sd.lib.snap != scrub_snap_) {
        drag_.reset();
        scrub_end(now);
        scrub_drop();
        return;
    }
    int i = std::clamp((py - scrub_top_) * scrub_n_ / h, 0, scrub_n_ - 1);
    seq_ += std::exchange(scrub_y_, py) != py;
    scrub_to_ = i;
    scrub_step(now);
}

void Style::scrub_step(int64_t now)
{
    if (scrub_on_ && scrub_to_ >= 0 && scrub_to_ != scrub_at_ && scrub_since_ < 0 && !busy() && front_ == scrub_side_)
        scrub_jump(now);
}

void Style::scrub_jump(int64_t now)
{
    const Side& sd = sides_[front_];
    if (scrub_since_ < 0) {
        const Pl& p = pl_[pl_of((uint16_t)(kStyL0 + front_))];
        swas_.ok = p.whole > 0;
        swas_.said = false;
        std::copy(std::begin(p.fresh), std::end(p.fresh), swas_.fresh);
        swas_.side = sd;
        swas_.ver = p.ver;
        swas_.whole = p.whole;
        swas_.letter = scrub_ver_;
        swas_.at = scrub_at_;
        swas_.slot = std::exchange(scrub_slot_, 1 - scrub_slot_);
        swas_.low = scrub_low_;
        scrub_since_ = now;
    }
    swas_.asked = false;
    swas_.covers = 0;
    int i = scrub_at_ = scrub_to_;
    bump_slot(scrub_slot(scrub_slot_));
    scrub_ver_ = pl_[kPlText2].ver;
    int px = row_top(sd, scrub_row_[(size_t)i]) - list_top(sd);
    pos64 to = ((pos64)px << kFxBits) * kOne / ppu();
    scrub_low_ = to > scroll_.limit();
    scroll_.stop();
    scroll_.set(std::clamp<pos64>(to, 0, scroll_.limit()));
    seq_++;
    log_info("funeos: style scrub %s row %d\n", section_letter(scrub_sec_[(size_t)i]), scrub_row_[(size_t)i]);
}

void Style::scrub_end(int64_t now)
{
    scrub_arm_ = false;
    scrub_snap_.reset();
    if (!std::exchange(scrub_on_, false))
        return;
    if (scrub_at_ >= 0)
        log_info("funeos: style scrub lift y %d letter %s row %d\n", scrub_y_,
                 section_letter(scrub_sec_[(size_t)scrub_at_]), scrub_row_[(size_t)scrub_at_]);
    scrub_out_ = now;
    seq_++;
}

void Style::want(int cell, uint32_t id, bool track, uint64_t key, uint64_t photo)
{
    Cell& cl = cells_[cell];
    if (cl.id == id && cl.track == track && cl.key == key && cl.photo == photo && !cl.card)
        return;
    if (cell == small_.cell)
        small_ = {};
    cl = Cell{id, key, track, true, false};
    cl.photo = photo;
    art_owed_ = true;
}

void Style::want_card(int cell)
{
    Cell& cl = cells_[cell];
    if (cl.card)
        return;
    if (cell == small_.cell)
        small_ = {};
    cl = Cell{};
    cl.owed = cl.card = true;
    art_owed_ = true;
}

void Style::cell_roles(int base, int* map, const uint32_t* ids, bool phone, uint64_t key, bool card, int from,
                       bool hold)
{
    struct Want {
        uint32_t id;
        bool track, card, skip;
        uint64_t key;
    };
    Want w[3];
    for (int j = 0; j < 3; j++)
        w[j] = j        ? Want{ids[j], true, false, ids[j] == kNone, 0}
               : phone ? Want{kNone, false, false, false, key}
               : card  ? Want{kNone, false, true, false, 0}
                       : Want{ids[0], true, false, false, 0};
    bool taken[3] = {};
    int got[3] = {-1, -1, -1};
    if (base == kCellNp && face_on_) {
        taken[face_cell_ - base] = w[2].skip = true;
        w[1].skip = w[1].skip || from >= 0;
    }
    for (int j = 0; j < 3; j++)
        for (int c = 0; c < 3 && !w[j].skip && got[j] < 0; c++) {
            const Cell& cl = cells_[base + c];
            bool same = w[j].card ? cl.card
                                  : !cl.card && cl.id == w[j].id && cl.track == w[j].track && cl.key == w[j].key;
            if (!taken[c] && same) {
                got[j] = c;
                taken[c] = true;
            }
        }
    int old = from < 0 ? -1 : from - base;
    for (int j = 0; j < (hold ? 1 : 3); j++)
        for (int c = 0; c < 3 && !w[j].skip && got[j] < 0; c++)
            if (!taken[c] && c != old) {
                got[j] = c;
                taken[c] = true;
            }
    for (int j = 2; j > 0 && got[0] < 0; j--)
        if (got[j] >= 0 && got[j] != old)
            std::swap(got[0], got[j]);
    for (int j = 0; j < 3; j++) {
        map[j] = got[j] < 0 ? -1 : base + got[j];
        if (map[j] < 0)
            continue;
        if (w[j].card)
            want_card(map[j]);
        else
            want(map[j], w[j].id, w[j].track, w[j].key);
    }
}

void Style::seek_note(const Now& nw, int64_t at, int64_t now)
{
    constexpr int64_t kJump = 1500, kFresh = 2000;
    bool live = nw.valid && !nw.seek && !rd_.on;
    bool same = live && sk_.track == nw.track && sk_.phone_song == nw.phone_song && sk_.fed >= 0;
    int64_t due = sk_.pos + (sk_.playing ? now - sk_.fed : 0);
    if (same && now - sk_.fed < kFresh && std::abs(at - due) >= kJump && tm_.to < 0 && drawn_ && !busy()) {
        Count c = counting(now);
        sk_.from = c.a >= 0 ? count_at(c.second, slots_[c.b].second, c.p) : slots_[line_slot_].second;
        sk_.at = now;
        log_info("funeos: style times run at %lld from %lld to %lld s\n", (long long)now, (long long)sk_.from,
                 (long long)(at / 1000));
    } else if (!same) {
        sk_.at = -1;
    }
    sk_.track = nw.track;
    sk_.phone_song = nw.phone_song;
    sk_.pos = at;
    sk_.fed = now;
    sk_.playing = live && nw.playing;
}

void Style::track_ask(int to, int64_t now)
{
    if (tm_.to < 0) {
        tm_.from = line_slot_;
        tm_.asked = now;
        tm_.np_from = np_cell_[0];
        tm_.hero_from = hero_cell_[0];
    }
    const Now &was = slots_[tm_.from].now, &is = slots_[to].now;
    tm_.to = to;
    bool phones = was.valid && was.phone && is.phone;
    tm_.prev = !is.valid || (phones ? is.phone_no && is.phone_no < was.phone_no : was.valid && is.track == was.prev);
    tm_.said = false;
}

void Style::track_land(int64_t now)
{
    wipe_keep(now);
    if (tm_.at >= 0)
        log_info("funeos: style move track landed at %lld\n", (long long)now);
    if (tm_.at >= 0 && press_.next && press_.carry && !press_waits())
        press_drop();
    int next = tm_.next;
    if (tm_.to >= 0)
        line_slot_ = tm_.to;
    tm_ = TrackMove{};
    if (next < 0)
        return;
    const Now &was = slots_[line_slot_].now, &is = slots_[next].now;
    if (is.valid != was.valid || (is.valid && is.other_song(was)))
        track_ask(next, now);
}

bool Style::same_drawn(const Now& a, const Now& b) const
{
    if (!a.valid || !b.valid || a.track != b.track || a.title != b.title || a.artist != b.artist ||
        a.album_title != b.album_title || a.dur_ms / 1000 != b.dur_ms / 1000 || a.phone != b.phone ||
        rows_moved(a, b))
        return false;
    auto starts = [](const Now& n, int k) {
        bool timed = n.next_timed && n.ahead[k].timed && n.dur_ms > 0;
        return timed ? (n.dur_ms + n.ahead[k].offset) / 1000 : -1;
    };
    for (int k = 0, n = set_rows(a); k < n; k++)
        if (row_song(a, k) && starts(a, k) != starts(b, k))
            return false;
    return true;
}

bool Style::slot_live(int i) const
{
    return i == line_slot_ || i == home_hold_.slot || i == next_.slot ||
           (tm_.to >= 0 && (i == tm_.from || i == tm_.to || i == tm_.next)) ||
           (rv_.to >= 0 && (i == rv_.to || i == rv_.next));
}

bool Style::hero_shown() const
{
    auto home = [&](int s) {
        return s >= 0 && (sides_[s].screen == (int)Screen::Home || head_side(sides_[s]));
    };
    return lk_.on || home(front_) || home(narrow_) || pr_.on || pr_.arm || stack_.back().screen == Screen::Home ||
           (busy() && (wipes() || home(move_.from) || home(move_.to)));
}

void Style::hero_mark(Rect r)
{
    if (hero_shown())
        bump(pl_[kPlText2], r);
    else
        hero_due_ = hero_due_.empty() ? r : hero_due_.unite(r);
}

void Style::slot_mark(int slot, int bits)
{
    if (bits & kSlotNp)
        t_bump(slot, np_words(slot));
    if (bits & kSlotRows)
        bump_set(slot);
    if (bits & kSlotHero)
        hero_mark(hero_slot(slot));
}

void Style::slot_ask(int slot, int bits, int64_t now)
{
    if (late_.slot >= 0 && late_.slot != slot)
        slot_mark(late_.slot, late_.bits);
    late_ = LateSlot{};
    int seen = hero_shown() ? bits : bits & ~kSlotHero;
    if (!seen || texts_ready(slots_[slot], seen, Need::Visible))
        slot_mark(slot, bits);
    else
        late_ = {slot, bits, now};
}

void Style::late_step(int64_t now)
{
    constexpr int kGlyphWaitMs = 100;
    if (late_.slot < 0)
        return;
    int seen = hero_shown() ? late_.bits : late_.bits & ~kSlotHero;
    if (!texts_ready(slots_[late_.slot], seen, Need::Visible) && now - late_.at < kGlyphWaitMs) {
        seq_++;
        return;
    }
    slot_mark(late_.slot, late_.bits);
    late_ = LateSlot{};
}

void Style::next_step(int64_t now)
{
    constexpr int kRestMs = 50, kGapMs = 34, kTries = 30;
    bool calm = drawn_ && primed_ && !busy() && tm_.to < 0 && rv_.to < 0 && late_.slot < 0;
    calm_at_ = !calm ? -1 : calm_at_ < 0 ? now : calm_at_;
    next_wake_ = -1;
    if (!calm)
        return;
    if (!hero_due_.empty() && !lyric_rests()) {
        if (now > calm_at_) {
            bump(pl_[kPlText2], std::exchange(hero_due_, Rect{}));
            wt_.text = pl_[kPlText2].ver;
        } else {
            next_wake_ = now + 1;
        }
        return;
    }
    const Side& sd = sides_[front_];
    bool np = np_side(sd), home = sd.screen == (int)Screen::Home, lines = lyric_side(sd) && !lyr_.out;
    if ((!np && !home && !lines) || down_ || scroll_.moving() || pr_.on || fold_.on || menu_up(now) || !after_.valid ||
        !now_.valid || now_.phone)
        return;
    int slot = (line_slot_ + 1) % kNpSlots, all = np ? kSlotAll : lines ? kSlotHero : kSlotAll & ~kSlotRows;
    slot = slot == home_hold_.slot ? (slot + 1) % kNpSlots : slot;
    if (next_.slot != slot || !same_drawn(slots_[slot].now, after_)) {
        next_ = NextSlot{slot, 0, 0, calm_at_ + kRestMs - kGapMs};
        slots_[slot] = Slot{after_, card_, 0};
    }
    int left = all & ~next_.done, bit = left & -left;
    if (!left)
        return;
    if (now < next_.at + kGapMs) {
        next_wake_ = next_.at + kGapMs;
        return;
    }
    next_.at = now;
    next_wake_ = now + kGapMs;
    if (!texts_ready(slots_[slot], bit, Need::Predicted) && next_.tries++ < kTries)
        return;
    next_.done |= bit;
    next_.tries = 0;
    if (bit == kSlotHero)
        bump(pl_[kPlText2], hero_slot(slot));
    else
        slot_mark(slot, bit);
}

int Style::set_rows(const Now& n)
{
    if (!n.valid)
        return std::min(n.heard_n, kNextRows);
    if (!n.count.empty())
        return 1;
    int songs = std::min(n.next_n, kNextRows);
    return std::min(songs + (n.next_end ? 1 : 0) + n.heard_n, kNextRows);
}

bool Style::same_row(const Now& a, int i, const Now& b, int j)
{
    bool sa = row_song(a, i), sb = row_song(b, j);
    if (sa != sb)
        return false;
    if (!sa)
        return a.count == b.count && (a.heard_n > 0) == (b.heard_n > 0);
    const NextRow &x = a.ahead[i], &y = b.ahead[j];
    return x.track == y.track && x.title == y.title && x.artist == y.artist &&
           (x.timed && a.next_timed) == (y.timed && b.next_timed);
}

bool Style::same_rows(const Now& a, const Now& b)
{
    if (a.next_n != b.next_n || a.next_end != b.next_end || a.next_timed != b.next_timed || a.count != b.count ||
        a.heard_n != b.heard_n)
        return false;
    for (int k = 0; k < kNextFed; k++)
        if (row_song(a, k) && !(a.ahead[k] == b.ahead[k]))
            return false;
    return true;
}

bool Style::rows_moved(const Now& a, const Now& b)
{
    int n = set_rows(a);
    if (n != set_rows(b))
        return true;
    for (int k = 0; k < n; k++)
        if (!same_row(a, k, b, k))
            return true;
    return false;
}

int Style::next_cell(uint32_t track) const
{
    for (int c = kCellNext; c < kCells && track != kNone; c++)
        if (cells_[c].id == track && cells_[c].track && !cells_[c].card)
            return c;
    return -1;
}

void Style::next_cells()
{
    uint32_t ids[kNextCells];
    int n = 0;
    auto add = [&](uint32_t id) {
        if (id != kNone && n < kNextCells && std::find(ids, ids + n, id) == ids + n)
            ids[n++] = id;
    };
    auto rows = [&](int slot, int count) {
        const Now& s = slots_[slot].now;
        for (int k = 0; k < std::min(set_rows(s), count); k++)
            if (row_song(s, k))
                add(s.ahead[k].track);
    };
    if (tm_.to >= 0) {
        rows(tm_.from, kNextRows);
        rows(tm_.to, kNextRows);
        if (tm_.next >= 0)
            rows(tm_.next, kNextRows);
    } else {
        const Now& l = slots_[line_slot_].now;
        rows(line_slot_, kNextRows);
        if (rv_.to >= 0)
            rows(rv_.to, kNextRows);
        if (rv_.next >= 0)
            rows(rv_.next, kNextRows);
        if (l.valid && !l.phone)
            add(l.track);
        rows(line_slot_, kNextFed);
    }
    bool kept[kNextCells] = {};
    int got[kNextCells];
    for (int i = 0; i < n; i++) {
        got[i] = -1;
        for (int c = 0; c < kNextCells && got[i] < 0; c++) {
            const Cell& cl = cells_[kCellNext + c];
            if (!kept[c] && cl.id == ids[i] && cl.track && !cl.card) {
                got[i] = c;
                kept[c] = true;
            }
        }
    }
    for (int i = 0; i < n; i++)
        for (int c = 0; c < kNextCells && got[i] < 0; c++)
            if (!kept[c]) {
                got[i] = c;
                kept[c] = true;
                want(kCellNext + c, ids[i], true);
            }
}

bool Style::next_ready(const Now& n, int& cell) const
{
    for (int k = 0; n.valid && k < std::min(set_rows(n), pull_due() ? kNextRows : kNextRest); k++) {
        int c = -1;
        if (!row_song(n, k))
            continue;
        if (!cover_ready(kCellNext, kCells, n.ahead[k].track, true, c) && !cover_none(c, false)) {
            cell = c >= 0 ? c : next_cell(n.ahead[k].track);
            return false;
        }
    }
    return true;
}

void Style::bump_set(int slot)
{
    Rect r = next_slot(slot, 0).unite(next_slot(slot, kNextRows - 1));
    for (int s = 0; s < 2; s++)
        if (np_side(sides_[s]))
            bump(pl_[pl_of((uint16_t)(kStyL0 + s))], r);
    if (narrow_ < 0 || sides_[narrow_].screen != (int)Screen::Np)
        return;
    Pl& p = pl_[pl_of((uint16_t)(kStyL0 + narrow_))];
    if (slot == line_slot_)
        bump(p, next_region(sides_[narrow_], nshow_));
    if (rv_.narrow && slot == rv_.to)
        bump(p, next_region(sides_[narrow_], 1 - nshow_));
}

void Style::bump_times(int slot)
{
    if (lyric_rests()) {
        lyr_.times = true;
        seq_++;
        return;
    }
    const Slot& sl = slots_[slot];
    int x1 = px_of(tok::rail_contentX1), dy = np_slot(slot).y0 - kNpLinesTop, tw = 0, tx = np_times_x(sl);
    Rect a = line_box(kScreen.x0, x1, px_of(tok::rail_npAlbumBaseline), px_of(tok::rail_npAlbum), 0);
    t_bump(slot, {tx, a.y0 + dy, x1, a.y1 + dy});
    for (int k = 0, n = set_rows(sl.now); k < n; k++)
        tw = std::max(tw, next_time_w(sl, k));
    Rect r = next_slot(slot, 0).unite(next_slot(slot, kNextRows - 1));
    bool fresh = !side_stale();
    for (int s = 0; s < 2 && tw > 0; s++)
        if (np_side(sides_[s]))
            bump(pl_[pl_of((uint16_t)(kStyL0 + s))], {x1 - tw, r.y0, x1, r.y1});
    if (np_pressed() && tw > 0 && slot == next_set())
        bump_slot(kPressSlot);
    if (narrow_ < 0 || sides_[narrow_].screen != (int)Screen::Np)
        return;
    if (fresh)
        side_sync();
    Pl& p = pl_[pl_of((uint16_t)(kStyL0 + narrow_))];
    int nx = edge_of(sides_[narrow_]);
    if (slot == line_slot_)
        bump(p, {nx - (x1 - tx), a.y0, nx, a.y1});
    for (int g = 0; g < 2 && tw > 0; g++) {
        Rect rr = next_region(sides_[narrow_], g ? 1 - nshow_ : nshow_);
        if (g ? rv_.narrow && slot == rv_.to : slot == line_slot_)
            bump(p, {nx - tw, rr.y0, nx, rr.y1});
    }
}

void Style::rows_ask(const Now& nw, int64_t now)
{
    lyric_yield();
    int spare = (line_slot_ + 1) % kNpSlots;
    slots_[spare] = slots_[line_slot_];
    slots_[spare].now = nw;
    slots_[spare].boxes[0] = slots_[spare].boxes[1] = Boxes{};
    rv_ = RowsMove{};
    rv_.asked = now;
    rv_.to = spare;
    rv_.narrow = narrow_ >= 0 && sides_[narrow_].screen == (int)Screen::Np && sides_[narrow_].narrow != kPullX1;
    next_ = next_.slot == spare ? NextSlot{} : next_;
    slot_mark(spare, kSlotAll);
    seq_++;
    log_info("funeos: style move rows asked %d to %d at %lld\n", line_slot_, spare, (long long)now);
}

bool Style::cover_runs(int64_t now) const
{
    return runs(cl_.at, now, ms_of(tok::rail_pageMs) + ms_of(tok::rail_stripLag));
}

Style::Look Style::cover_look() const
{
    const Now& n = shown_.now;
    if (!n.valid || nine_on())
        return Look::Cover;
    if (n.phone && !n.phone_key)
        return Look::Square;
    return cells_[np_cell_[0]].lost || cell_shows(np_cell_[0]) ? Look::Cover : Look::Card;
}

void Style::art_wake(int64_t now)
{
    int c = np_cell_[0];
    if (dark_ || lk_.on || busy() || tm_.to >= 0 || page() != Screen::Np || c < 0 || cells_[c].full ||
        !tiles_.cover_slot(cells_[c].id))
        return;
    write_cells();
    cover_late(now);
}

void Style::cover_late(int64_t now)
{
    if (!drawn_ || busy() || sides_[front_].screen != (int)Screen::Np) {
        cl_ = CoverLate{};
        return;
    }
    if (tm_.to >= 0 && tm_.at < 0)
        return;
    const Now& n = shown_.now;
    uint64_t song = n.phone ? n.phone_song : n.track;
    Look is = cover_look();
    if (!cl_.known || cl_.song != song || (waking(now) && cl_.at < 0)) {
        cl_ = CoverLate{};
        cl_.known = true;
        cl_.song = song;
        cl_.look = is;
        return;
    }
    if (tm_.at >= 0)
        return;
    if (cl_.at >= 0) {
        if (!cover_runs(now)) {
            cl_.at = -1;
            cl_.look = is;
        }
        seq_++;
    } else if (is == Look::Cover && cl_.look != Look::Cover && cells_[np_cell_[0]].lost) {
        cl_.look = is;
    } else if (is == Look::Cover && cl_.look != Look::Cover) {
        cl_.at = now;
        seq_++;
        log_info("funeos: style move cover late from %d at %lld\n", (int)cl_.look, (long long)now);
    } else if (is == Look::Square || (is == Look::Card && cl_.look == Look::Cover)) {
        cl_.look = is;
    }
}

void Style::rows_plan(const Now& a, const Now& b, int n)
{
    constexpr int kUp = 80, kSpread = 40, kGone = 240, kFresh = 220;
    int slide = ms_of(tok::rail_panelMs), gap = ms_of(tok::rail_swapGap);
    int na = set_rows(a), nb = set_rows(b), pair[kNextRows], best = 0, most = -1;
    uint32_t hand = std::exchange(row_hand_, kNone);
    bool used[kNextRows] = {};
    for (int k = 0; k < kNextRows; k++) {
        pair[k] = kRowNone;
        for (int j = 0; k < na && pair[k] < 0 && j < nb; j++)
            if (!used[j] && same_row(a, k, b, j)) {
                pair[k] = j;
                used[j] = true;
            }
    }
    for (int set = 0; set < 1 << kNextRows; set++) {
        int last = -1, count = 0;
        for (int k = 0; k < kNextRows && count >= 0; k++) {
            if (!(set >> k & 1))
                continue;
            bool holds = pair[k] > last && !(hand != kNone && row_song(a, k) && a.ahead[k].track == hand);
            last = pair[k];
            count = holds ? count + 1 : -1;
        }
        if (count > most) {
            most = count;
            best = set;
        }
    }
    RowsPlan& p = rp_ = RowsPlan{};
    p.n = n;
    int left = n, into = -1, sum = 0, slid = 0;
    for (int k = 0; k < kNextRows; k++) {
        p.from[k] = k < n && k < nb ? kRowAway : kRowNone;
        p.old_at[k] = p.new_at[k] = 0;
        p.old_ms[k] = slide;
    }
    for (int k = 0; k < kNextRows; k++) {
        bool stays = best >> k & 1;
        p.to[k] = k >= n || k >= na ? kRowNone : stays && pair[k] < n ? pair[k] : kRowAway;
        if (p.to[k] >= 0)
            p.from[p.to[k]] = k;
        if (p.to[k] >= 0 && p.to[k] != k) {
            sum += p.to[k] - k;
            slid++;
        }
        if (k < n && k < na && !stays && left == n) {
            left = k;
            into = pair[k] >= 0 && pair[k] < n ? pair[k] : -1;
        }
    }
    bool moved = into >= 0, adds = slid && !moved && sum > 0;
    int far = moved ? std::abs(into - left) : n - 1 - left, turn = 0, came = 0;
    p.back = adds    ? kFresh
             : !slid ? kGone
                     : std::max(kUp + 100 + gap * std::max(0, far - 1), moved ? kGone : 0);
    for (int k = 0; k < n; k++) {
        bool rests = p.to[k] == k;
        int order = moved && into < left ? left - k - 1 : k - left - 1;
        if (!slid && !rests) {
            p.old_at[k] = gap * turn;
            p.old_ms[k] = kGone;
            p.new_at[k] = gap * turn++ + kGone;
        } else if (adds) {
            p.old_at[k] = kSpread * (n - 1 - k);
            p.old_ms[k] = p.to[k] < 0 ? kGone : slide;
        } else if (!rests && k != left) {
            p.old_at[k] = kUp + gap * std::max(0, order);
        } else if (moved) {
            p.old_ms[k] = kGone;
        }
        if (slid && p.from[k] == kRowAway)
            p.new_at[k] = p.back + gap * came++;
        if (p.to[k] != kRowNone && !rests)
            p.end = std::max(p.end, p.old_at[k] + p.old_ms[k]);
        if (p.from[k] == kRowAway)
            p.end = std::max(p.end, p.new_at[k] + slide);
    }
}

bool Style::list_turns(const Side& sd) const
{
    return (art_list(sd) || text_list(sd)) && !set_page(sd) && !sign_page(sd) && !face_side(sd) && !dev_page(sd) &&
           !fed(sd) && sd.screen != (int)Screen::View && sd.screen != (int)Screen::Music;
}

void Style::list_ask(int64_t now)
{
    const Side& sd = sides_[front_];
    if (!drawn_ || scan_ || busy() || pr_.on || pr_.arm || menu_up(now) || viewing() || down_ || scroll_.moving() ||
        sd.waits || !list_turns(sd) || sd.screen != (int)dest().screen || sd.key != dest().key || !list_size(sd))
        return;
    if (narrow_ >= 0)
        narrow_drop();
    hold_clear();
    move_ = PageMove{};
    move_.kind = Kind::Rows;
    move_.asked = now;
    move_.from = front_;
    move_.to = 1 - front_;
    sides_[move_.to] = Side{};
    bar_t_ = rest_at_ >= 0 ? now - rest_at_ : -1;
    rest_at_ = -1;
}

void Style::list_cancel()
{
    if (move_.kind != Kind::Rows || move_.at >= 0)
        return;
    sides_[move_.to] = Side{};
    move_ = PageMove{};
}

uint64_t Style::list_sign(const Side& sd, int row) const
{
    if (queue_side(sd))
        return row < 0 ? 0 : row_mark(sd, row);
    Item it;
    if (row < 0 || !list_item(sd, row, it))
        return 0;
    bool own = it.track != kNone || (it.album != kNone && it.artist == kNone && !queue_list(sd));
    std::string s = (it.head ? "h" : it.track != kNone ? "t" : "r") + it.title;
    return hash64(own && sd.screen != (int)Screen::Playlists ? s + '\n' + it.sub : s);
}

bool Style::list_plan()
{
    constexpr int kAll = kListRows + 2 * kListNear, kUp = 80, kStep = 40, kIn = 160, kMost = 8;
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    ListPlan& p = li_ = ListPlan{};
    p.a = first_row(a);
    p.b = first_row(b);
    p.na = std::clamp(rows_shown(a) - p.a, 0, kListRows);
    p.nb = std::clamp(rows_shown(b) - p.b, 0, kListRows);
    if (!list_size(a) || !list_size(b) || !p.na || !p.nb)
        return false;
    uint64_t sa[kAll], sb[kAll];
    for (int i = 0; i < kAll; i++) {
        sa[i] = i < p.na + 2 * kListNear ? list_sign(a, p.a + i - kListNear) : 0;
        sb[i] = i < p.nb + 2 * kListNear ? list_sign(b, p.b + i - kListNear) : 0;
    }
    auto near = [](const uint64_t* all, int at, uint64_t is) {
        int best = -1;
        for (int i = 0; is && i < kAll; i++)
            if (all[i] == is && (best < 0 || std::abs(i - at) < std::abs(best - at)))
                best = i;
        return best;
    };
    int gone = -1, sum = 0, slid = 0, left = 0, came = 0;
    bool moves = false, stays = false;
    for (int i = 0; i < p.na; i++) {
        int j = near(sb, i + kListNear, sa[i + kListNear]);
        p.to[i] = j < 0 ? -1 : p.b + j - kListNear;
        int by = j < 0 ? 0 : top_of(b, p.to[i]) - top_of(a, p.a + i);
        sum += by > 0 ? 1 : by < 0 ? -1 : 0;
        slid += by != 0;
        moves = moves || by || j < 0;
        stays = stays || (j >= 0 && p.to[i] >= p.b && p.to[i] < p.b + p.nb);
        gone = gone < 0 && j < 0 ? i : gone;
    }
    for (int j = 0; j < p.nb; j++) {
        int i = near(sa, j + kListNear, sb[j + kListNear]);
        p.from[j] = i < 0 ? -1 : p.a + i - kListNear;
        moves = moves || i < 0;
    }
    if (!moves || !stays)
        return false;
    bool adds = sum > 0;
    int slide = ms_of(tok::rail_panelMs);
    auto starts = [&](int i) {
        int order = adds ? p.na - 1 - i : i - gone - 1;
        return order < 0 ? 0 : (adds ? 0 : kUp) + kStep * std::min(order, kMost);
    };
    for (int i = 0; i < p.na; i++) {
        p.old_at[i] = p.to[i] < 0 ? kStep * std::min(left++, kMost) : starts(i);
        p.end = std::max(p.end, p.old_at[i] + slide);
    }
    int in = adds ? kIn : slid ? kUp + 2 * kStep : kIn + kUp;
    for (int j = 0; j < p.nb; j++) {
        p.new_at[j] = p.from[j] < 0 ? in + kStep * std::min(came++, kMost) : starts(p.from[j] - p.a);
        p.end = std::max(p.end, p.new_at[j] + slide);
    }
    log_info("funeos: style move list %d of %d rows to %d of %d, gone %d came %d slid %d\n", p.na, list_size(a), p.nb,
             list_size(b), left, came, slid);
    return true;
}

void Style::set_queue(const QueueMark& q)
{
    if (q.n > 0) {
        queue_saves_ = q.save;
        queue_shuffles_ = ctl_feed_.shuffle;
    }
    if (q == queue_)
        return;
    queue_ = q;
    seq_ += queue_side(sides_[front_]) || (busy() && queue_side(sides_[move_.to]));
}

const QueueSet* Style::queue_held() const
{
    for (const Side& sd : sides_)
        if (queue_side(sd) && sd.lib.queue)
            return sd.lib.queue.get();
    return nullptr;
}

pos64 Style::queue_end(const QueueMark& q)
{
    return px_pos(std::max(0, px_of(tok::rail_trackTop) + kCtlH + q.n * kNextRowH - kScreen.y1));
}

pos64 Style::queue_open(const QueueMark& q)
{
    return std::min(px_pos((q.next >= 0 ? q.next : q.at + 1) * kNextRowH), queue_end(q));
}

const QueueRow* Style::queue_at(const Side& sd, int row) const
{
    const QueueSet* q = sd.lib.queue.get();
    int i = q ? row - q->lo : -1;
    return i >= 0 && i < (int)q->rows.size() ? &q->rows[(size_t)i] : nullptr;
}

bool Style::queue_owed() const
{
    const Side& f = sides_[front_];
    return queue_side(f) && !busy() && dest().screen == Screen::Queue && !down_ && !fold_.on &&
           !pr_.on &&
           (queue_.n > 0 ? queue_seen_ != queue_.rev && !scroll_.moving() && !menu_up(frame_now_) : !viewing());
}

void Style::queue_tiles()
{
    if (sides_[front_].screen != (int)Screen::Np || !drawn_ || dark_ || lk_.on || pr_.on || !art_calm() ||
        !queue_read_ || queue_.n <= 0 || now_.phone || queue_asked_ == queue_.rev)
        return;
    queue_asked_ = queue_.rev;
    std::shared_ptr<const QueueSet> q = queue_read_(px64(queue_open(queue_)) / kNextRowH, kQueueTiles);
    for (const QueueRow& w : q->rows)
        if (w.track != kNone)
            tiles_.track(w.track, std_px(kGridTile), SvcArtPrio::Tile);
}

bool Style::queue_keeps() const
{
    int c = np_cell_[0];
    return head_side(sides_[front_]) && now_.valid && !now_.phone && !prov_on_ && !dark_ && art_calm() &&
           (c < 0 || !cells_[c].track || cells_[c].id != now_.track);
}

void Style::queue_step(int64_t now)
{
    if (queue_.n <= 0 && !busy() && stack_.size() > 2)
        stack_.erase(std::remove_if(stack_.begin() + 1, stack_.end() - 1,
                                    [](const Entry& e) { return e.screen == Screen::Queue; }),
                     stack_.end() - 1);
    if (dest().screen != Screen::Queue || !queue_read_)
        return;
    const Side& f = sides_[front_];
    bool rows = move_.kind == Kind::Rows, known = queue_seen_ == queue_.rev;
    bool here = queue_side(f) && !f.waits && (!busy() || rows);
    if (queue_.n <= 0) {
        if (queue_owed()) {
            log_info("funeos: style queue ran empty at %lld\n", (long long)now);
            leave(now);
        }
        return;
    }
    if (list_runs() && !known)
        rush(now);
    const Side& s = busy() && !rows ? sides_[move_.to] : f;
    if (running() ||
        (known && (rows || (queue_side(s) && !s.waits && s.lib.queue == lib_.queue))) ||
        (here && (down_ || scroll_.moving() || fold_.on || pr_.on || menu_up(now))))
        return;
    if (rows)
        list_cancel();
    std::shared_ptr<const QueueSet> was = here ? f.lib.queue : nullptr;
    bool stood = was && px64(f.scroll) == px64(queue_open(was->mark));
    pos64 at = stood ? queue_open(queue_) : std::min(here ? f.scroll : dest().scroll, queue_end(queue_));
    std::shared_ptr<const QueueSet> q =
        queue_read_(std::max(0, px64(at) / kNextRowH - kArtAbove), kArtSlots);
    queue_seen_ = queue_.rev;
    if (was && was->same(*q)) {
        lib_.queue = was;
        return;
    }
    lib_.queue = q;
    if (!here)
        return;
    cover(front_);
    if (stood)
        stack_.back().scroll = at;
    list_ask(now);
    if (stood && !busy())
        sides_[front_].scroll = at;
}

void Style::queue_fill()
{
    Side& sd = sides_[front_];
    const QueueSet* q = sd.lib.queue.get();
    int lo = 0, hi = 0;
    rows_ahead(sd, first_row(sd), lo, hi);
    if (!q || !queue_read_ || (lo >= q->lo && hi <= q->lo + (int)q->rows.size()))
        return;
    std::shared_ptr<const QueueSet> in = queue_read_(lo, hi - lo);
    int same = 0;
    for (int r = std::max(lo, q->lo); in->mark.rev != queue_seen_ && r < hi && same >= 0; r++)
        if (const QueueRow* w = queue_at(sd, r); w && r - lo < (int)in->rows.size())
            same = in->rows[(size_t)(r - lo)].key == w->key ? same + 1 : -1;
    if (same > 0 && in->mark.n == q->mark.n) {
        std::shared_ptr<QueueSet> next = std::make_shared<QueueSet>(*in);
        next->mark = q->mark;
        next->head = q->head;
        lib_.queue = sd.lib.queue = std::move(next);
        return;
    }
    lib_.queue = in;
    if (in->mark.rev == queue_seen_) {
        sd.lib.queue = in;
        return;
    }
    queue_seen_ = in->mark.rev;
    key(front_, dest());
    scroll_.set_limit(limit_of(sd));
    ring_find(sd);
    cells_for(front_);
}

void Style::queue_touch(const Event& e, int64_t now)
{
    if (!list_runs()) {
        list_cancel();
        lib_.queue = sides_[front_].lib.queue;
        queue_seen_ = 0;
        return;
    }
    const Side& b = sides_[move_.to];
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits;
    Target t = hit(b, x, y);
    const QueueRow* q = t.hit == Hit::Row && x >= list_lean(move_.to, t.n, frame_now_) ? queue_at(b, t.n) : nullptr;
    queue_aims_ = y >= list_top(b);
    queue_aim_ = q ? (int64_t)q->key : -1;
    land(now);
}

Target Style::queue_aimed(Target t) const
{
    const QueueSet* q = queue_aims_ ? sides_[front_].lib.queue.get() : nullptr;
    if (!q)
        return t;
    for (size_t i = 0; i < q->rows.size(); i++)
        if ((int64_t)q->rows[i].key == queue_aim_)
            return {Hit::Row, q->lo + (int)i};
    return {};
}

bool Style::queue_plan()
{
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    if (!queue_side(b) || !a.lib.queue || !b.lib.queue)
        return false;
    constexpr int kUp = 80, kStep = 40, kIn = 160, kMost = 8, kGone = 240;
    bool some = list_plan(), all = false;
    ListPlan& p = li_;
    const QueueSet &x = *a.lib.queue, &y = *b.lib.queue;
    bool song = x.head.track != y.head.track || x.head.title != y.head.title || x.head.artist != y.head.artist;
    int page = ms_of(tok::rail_pageMs), lag = ms_of(tok::rail_stripLag), gap = ms_of(tok::rail_swapGap), by = 0;
    int pair[2 * kListRows][2], pairs = 0, moved = -1, stay = 0;
    int64_t hand = std::exchange(queue_hand_, -1);
    auto slides = [&](int old, int row) { return top_of(b, row) - top_of(a, old); };
    auto shift = [&](int i) { return p.to[i] < 0 ? 0 : slides(p.a + i, p.to[i]); };
    bool other = some && !x.mark.order(y.mark), even = some && !other && x.head.key != y.head.key;
    for (int i = 0; i < p.na; i++) {
        int d = shift(i);
        all = all || (!some && (p.to[i] < 0 || d));
        even = even && p.to[i] >= 0 && (!i || d == by);
        by = d;
        stay += p.to[i] >= p.b && p.to[i] < p.b + p.nb;
        if (p.to[i] >= 0) {
            pair[pairs][0] = p.a + i;
            pair[pairs++][1] = p.to[i];
        }
    }
    for (int j = 0; j < p.nb; j++) {
        all = all || (!some && p.from[j] < 0);
        even = even && p.from[j] >= 0;
        if (p.from[j] >= 0 && (p.from[j] < p.a || p.from[j] >= p.a + p.na)) {
            pair[pairs][0] = p.from[j];
            pair[pairs++][1] = p.b + j;
        }
    }
    auto cross = [&](int but) {
        for (int k = 0; k < pairs; k++)
            for (int m = 0; m < k; m++)
                if (k != but && m != but && (pair[k][0] < pair[m][0]) != (pair[k][1] < pair[m][1]))
                    return true;
        return false;
    };
    if (other || (some && cross(-1))) {
        for (int k = 0, far = 0; !other && 2 * stay >= p.na && k < pairs; k++) {
            const QueueRow* q = queue_at(a, pair[k][0]);
            int is = q && (int64_t)q->key == hand ? 1 << 30 : std::abs(pair[k][1] - pair[k][0]);
            if (is > far && !cross(k)) {
                far = is;
                moved = k;
            }
        }
        all = moved < 0;
        p.end = 0;
    }
    if (even && by) {
        p.ms = page;
        std::fill(p.old_at, p.old_at + p.na, lag);
        std::fill(p.new_at, p.new_at + p.nb, lag);
        p.end = lag + page;
    }
    if (moved >= 0) {
        int i = pair[moved][0] - p.a, j = pair[moved][1] - p.b, last = 0, came = 0;
        if (i >= 0 && i < p.na)
            p.to[i] = -1;
        if (j >= 0 && j < p.nb)
            p.from[j] = -1;
        auto start = [&](int old, int d) {
            int order = 0;
            for (int k = 0; k < p.na; k++)
                order += d > 0 ? shift(k) > 0 && p.a + k > old : shift(k) < 0 && p.a + k < old;
            int at = d ? kUp + kStep * std::min(order, kMost) : 0;
            last = std::max(last, at);
            return at;
        };
        p.out = kGone;
        for (int k = 0; k < p.na; k++) {
            p.old_at[k] = p.to[k] < 0 ? 0 : start(p.a + k, shift(k));
            p.end = std::max(p.end, p.old_at[k] + p.ms);
        }
        for (int k = 0; k < p.nb; k++)
            p.new_at[k] = p.from[k] < 0 ? 0 : start(p.from[k], slides(p.from[k], p.b + k));
        for (int k = 0; k < p.nb; k++) {
            if (p.from[k] < 0)
                p.new_at[k] = std::max(last + kIn, kGone) + kStep * came++;
            p.end = std::max(p.end, p.new_at[k] + p.ms);
        }
    }
    int off = slides(p.a, p.b) ? gap : 0;
    if (all)
        p.out = kGone;
    for (int i = 0; all && i < p.na; i++) {
        if (p.to[i] >= 0 && !shift(i))
            continue;
        p.to[i] = -1;
        p.old_at[i] = gap * i;
    }
    for (int j = 0; all && j < p.nb; j++) {
        if (p.from[j] >= 0 && !slides(p.from[j], p.b + j))
            continue;
        p.from[j] = -1;
        p.new_at[j] = gap * j + off + kGone;
        p.end = std::max(p.end, p.new_at[j] + p.ms);
    }
    if (song)
        p.end = std::max({p.end, page + lag, ms_of(tok::rail_wipeMs)});
    if (x.head.key != y.head.key)
        p.end = std::max(p.end, page);
    if (x.mark.at != y.mark.at || x.mark.n != y.mark.n)
        p.end = std::max(p.end, ms_of(tok::rail_answerMs));
    log_info("funeos: style move queue %d of %d to %d of %d, song %d list %d%s\n", x.mark.at + 1, x.mark.n,
             y.mark.at + 1, y.mark.n, (int)song, (int)some,
             all ? " whole" : moved >= 0 ? " moved" : even && by ? " shift" : "");
    return p.end > 0;
}

void Style::queue_ring(int64_t now)
{
    const Side &a = sides_[move_.from], &b = sides_[move_.to];
    if (!queue_side(a) || !queue_side(b) || a.lib.queue->head.key == b.lib.queue->head.key)
        return;
    mark_rings_ = a.rings;
    mark_ring_ = a.ring_box;
    mark_row_ = a.ring_row;
    mark_top_ = a.rings ? top_of(a, a.ring_row) : 0;
    mark_at_ = a.rings || b.rings ? now : -1;
}

int Style::hero_cell(const Side& sd) const
{
    if (!queue_side(sd))
        return kCellAlbum;
    uint32_t id = sd.lib.queue ? sd.lib.queue->head.track : kNone;
    for (int c = kCellHero; c < kCellAlbum; c++)
        if (cells_[c].id == id && cells_[c].track && !cells_[c].card)
            return c;
    return hero_cell_[0];
}

void Style::rows_hurry(int64_t now)
{
    if (rv_.at < 0 || rv_.hurry >= 0 || now >= rv_.end)
        return;
    rv_.hurry = now;
    rv_.end = now + (rv_.end - now + 2) / 3;
    log_info("funeos: style move rows hurry at %lld end %lld\n", (long long)now, (long long)rv_.end);
}

int64_t Style::rows_t(int64_t now) const
{
    return rv_.hurry < 0 || now <= rv_.hurry ? now - rv_.at : rv_.hurry - rv_.at + 3 * (now - rv_.hurry);
}

void Style::rows_step(int64_t now)
{
    if (rv_.to < 0)
        return;
    if (rv_.at >= 0) {
        if (now >= rv_.end)
            rows_land(now);
        return;
    }
    if (busy() || tm_.to >= 0)
        return;
    uint16_t lid = (uint16_t)(kStyL0 + front_);
    bool whole = whole_(kStyT, pl_[pl_of(kStyT)].ver) && whole_(lid, pl_[pl_of(lid)].ver) &&
                 whole_(kStyArt, art_gen_);
    if (rv_.narrow && narrow_ >= 0)
        whole = whole && whole_((uint16_t)(kStyL0 + narrow_), pl_[pl_of((uint16_t)(kStyL0 + narrow_))].ver);
    int cell = -1;
    if (whole && (next_ready(slots_[rv_.to].now, cell) || waited(rv_.asked))) {
        int n = std::min(std::max(set_rows(slots_[line_slot_].now), set_rows(slots_[rv_.to].now)),
                         pull_due() ? kNextRows : kNextRest);
        rv_.at = now;
        rows_plan(slots_[line_slot_].now, slots_[rv_.to].now, n);
        rv_.end = now + std::max(rp_.end, ms_of(tok::rail_pageMs) + ms_of(tok::rail_stripLag));
        if (np_pressed())
            press_paint();
        seq_++;
        log_info("funeos: style move rows %d to %d asked %lld at %lld end %lld narrow %d\n", line_slot_, rv_.to,
                 (long long)rv_.asked, (long long)rv_.at, (long long)rv_.end, (int)rv_.narrow);
    } else if (!rv_.said && now - rv_.asked > kMoveWaitMs) {
        rv_.said = true;
        log_info("funeos: style move rows waits %lld whole %d for row cell %d id %u\n", (long long)(now - rv_.asked),
                 (int)whole, cell, cell < 0 ? kNone : cells_[cell].id);
    }
}

void Style::rows_land(int64_t now)
{
    if (rv_.to < 0)
        return;
    if (rv_.at >= 0)
        log_info("funeos: style move rows landed at %lld\n", (long long)now);
    line_slot_ = rv_.to;
    if (rv_.narrow)
        nshow_ = 1 - nshow_;
    else if (narrow_ >= 0 && sides_[narrow_].screen == (int)Screen::Np)
        bump_rows_ink(narrow_);
    int next = rv_.next;
    rv_ = RowsMove{};
    seq_++;
    if (next >= 0)
        track_ask(next, now);
}

int Style::fill_a(int64_t now) const
{
    auto song = [](const Side& sd) { return sd.screen == (int)Screen::Np || lyric_side(sd); };
    if (lk_.on)
        return song(sides_[front_]) ? fx_round(fx_mul(fx_int(256), lock_part(0, 1))) : 0;
    if (!running())
        return song(sides_[front_]) ? 256 : 0;
    bool to = song(sides_[move_.to]), from = song(sides_[move_.from]);
    if (to == from)
        return to ? 256 : 0;
    int a = sw_.on ? fx_round(fx_mul(fx_int(256), curve(Curve::Soft, swipe_u()))) : fade_a(now - move_.at);
    return to ? a : 256 - a;
}

int64_t Style::drag_ms(int y) const
{
    int64_t len = slots_[line_slot_].len;
    int64_t ms = len * (kPortraitH - std::clamp(y, 0, kPortraitH)) / kPortraitH;
    return std::clamp<int64_t>(ms, 0, std::max<int64_t>(0, len - ms_of(tok::seekEndMarginMs)));
}

int Style::drag_top(int64_t now) const
{
    return kPortraitH - fill_px(drag_ms(rd_.y), slots_[line_slot_].len, kPortraitH);
}

int Style::fill_top(int64_t now) const
{
    if (rd_.on)
        return drag_top(now);
    if (rd_.hold >= 0)
        return rd_.hold;
    int rest = fill_rest(slots_[line_slot_]);
    if (tm_.to >= 0 && tm_.at < 0 && tm_.fill0 >= 0)
        return tm_.fill0;
    if (tm_.at >= 0) {
        int from = tm_.fill0 >= 0 ? tm_.fill0 : fill_rest(slots_[tm_.from]), to = fill_rest(slots_[tm_.to]);
        int strip = ms_of(tok::rail_pageMs), lag = ms_of(tok::rail_stripLag);
        int64_t t = std::clamp<int64_t>(now - tm_.at - lag, 0, strip);
        return fx_round(fx_lerp(fx_int(from), fx_int(to), curve(Curve::Soft, fx_div(fx_int((int)t), fx_int(strip)))));
    }
    int out = ms_of(tok::rail_panelMs);
    if (runs(rd_.out, now, out)) {
        fx q = curve(Curve::Soft, fx_div(fx_int((int)(now - rd_.out)), fx_int(out)));
        return fx_round(fx_lerp(fx_int(rd_.out0), fx_int(rest), q));
    }
    return rest;
}

void Style::drag_stop(int64_t now, bool hold)
{
    if (!rd_.on) {
        rd_.armed = false;
        return;
    }
    int top = drag_top(now);
    rd_.on = rd_.armed = false;
    if (hold) {
        rd_.hold = top;
    } else {
        rd_.out0 = top;
        rd_.out = now;
    }
    seq_++;
    log_info("funeos: style seek drag ended at %lld %s\n", (long long)now, hold ? "held" : "eased");
}

const Now& Style::menu_now() const
{
    const Now& l = slots_[line_slot_].now;
    bool song = sides_[front_].screen == (int)Screen::Np || lyric_side(sides_[front_]);
    return song && l.valid && !same_lines(l, now_) ? l : now_;
}

bool Style::next_due(int64_t) const { return next_at_ >= 0 && !row_busy(next_t_.n); }

Target Style::next_tap()
{
    next_at_ = -1;
    return next_t_;
}

void Style::next_out(int64_t now)
{
    if (!press_.next)
        return;
    press_.next = press_.carry = false;
    if (press_.row >= 0 && press_.out < 0) {
        press_.lo = press_end_x(sides_[press_.side]);
        press_.out = std::max(now, press_.at + ms_of(tok::rail_answerMs));
    }
    seq_++;
    log_info("funeos: style next row out at %lld\n", (long long)now);
}

void Style::seek_refused(int64_t now)
{
    seq_++;
    log_info("funeos: style seek drag refused at %lld\n", (long long)now);
}

bool Style::art_calm() const
{
    return !busy() && tm_.to < 0 && !down_ && !scroll_.moving() && !due();
}

bool Style::art_soon(int cell) const
{
    constexpr int kTick = 17;
    if (tm_.to >= 0 && (tm_.at < 0 || frame_now_ + kTick < tm_.end))
        return false;
    if (tm_.next < 0)
        return cell == np_cell_[1] && next_down();
    const Now& n = slots_[tm_.next].now;
    return n.valid && cells_[cell].track && cells_[cell].id == n.track;
}

bool Style::waking(int64_t now) const
{
    return woke_at_ >= 0 && (seen_at_ < 0 || now < seen_at_);
}

bool Style::cell_first(int i) const
{
    if (lk_.on)
        return i == hero_cell_[0];
    const Side& sd = sides_[busy() ? move_.to : front_];
    if (sd.screen == (int)Screen::Np) {
        const Now& n = slots_[line_slot_].now;
        for (int k = 0; i >= kCellNext && k < std::min(set_rows(n), kNextRest); k++)
            if (row_song(n, k) && cells_[i].id == n.ahead[k].track)
                return true;
        return i == np_cell_[0];
    }
    if (lyric_side(sd))
        return i == hero_cell_[0];
    if (sd.screen == (int)Screen::Home)
        return i == hero_cell_[0] || (i >= kCellRecent && i < kCellPool);
    return (i >= kCellAlbum && i < kCellNext) || (queue_side(sd) && i == hero_cell(sd));
}

int Style::small_host(int cell) const
{
    for (int c : {np_cell_[2], np_cell_[1], kCellNp, kCellNp + 1, kCellNp + 2})
        if (c >= 0 && c != cell && !cell_shows(c) && c != tm_.np_from && !(face_on_ && c == face_cell_))
            return c;
    return -1;
}

void Style::write_cells()
{
    art_holds_ = false;
    if (!art_owed_ || dark_)
        return;
    art_owed_ = false;
    if (first_ && frame_now_ - woke_at_ >= kFirstMost) {
        first_ = false;
        seq_++;
    }
    bool waits = false, left = false;
    if (small_.cell >= 0 && small_.host == np_cell_[0]) {
        cells_[small_.cell].art = false;
        small_ = {};
    }
    const bool calm = art_calm();
    const bool keeps = queue_side(sides_[front_]) && (!busy() || move_.kind == Kind::Rows);
    Canvas c(art_.surface());
    Rect parts[DamageLog::kParts];
    int n = 0, room = kCellRoom, rows = sweeps() ? 2 * kCellRoom : kCellRoom / 2;
    bool rides = down_ || scroll_.moving() || sw_.head;
    auto step = [&] {
        art_log_.add(art_gen_, art_gen_ + 1, parts, n);
        art_gen_++;
        seq_++;
        n = 0;
    };
    for (int i = 0; i < kCells; i++) {
        Cell& cl = cells_[i];
        if (small_.cell >= 0 && i == small_.host) {
            left = true;
            continue;
        }
        std::shared_ptr<const Image> full = cl.full          ? nullptr
                                            : cl.card        ? tiles_.card_slot()
                                            : i >= kCellHero ? nullptr
                                            : cl.photo       ? tiles_.photo_slot(cl.photo)
                                                             : tiles_.cover_slot(cl.id);
        if ((cl.art && !cl.soft && !full) || (!cl.owed && cl.id == kNone && !full))
            continue;
        if (first_ && !cell_first(i)) {
            left = true;
            continue;
        }
        if (!calm && i < kCellHero && !cl.photo && !cl.card && (i != np_cell_[0] || keeps) &&
            (tm_.to < 0 || i != tm_.np_from) && !art_soon(i)) {
            art_owed_ = art_holds_ = true;
            continue;
        }
        int thumb = i < kCellHero && !cl.photo ? np_art_px()
                    : i >= kCellRow            ? std_px(kGridTile)
                                               : std_px(tok::tileL);
        const Image* img = full             ? full.get()
                           : cl.key         ? now_.phone_art
                           : cl.id == kNone ? nullptr
                           : cl.photo       ? tiles_.photo(cl.photo, thumb)
                           : cl.track       ? tiles_.track(cl.id, thumb)
                                            : tiles_.get(cl.id, thumb);
        std::shared_ptr<const Image> stand;
        bool soft = false;
        if (first_ && !img && !cl.card && !cl.key && cl.id != kNone) {
            const Image* none = nullptr;
            uint64_t key = 0;
            waits = waits || (cl.track ? tiles_.cover(cl.id, thumb, false, none, key) == CoverTile::Wait
                              : cl.photo ? !tiles_.photo_lost(cl.photo, thumb)
                                         : !tiles_.lost(cl.id, false, thumb));
        }
        if (!img && cl.track && !cl.photo && !cl.card && !cl.key && cl.id != kNone && !cl.art && i < kCellHero) {
            stand = tiles_.stand(cl.id, kNpSide);
            img = stand.get();
        } else if (!img && first_ && i == hero_cell_[0] && cl.track && !cl.key && cl.id != kNone) {
            uint64_t key = 0;
            soft = !cl.art && tiles_.cover(cl.id, np_art_px(), false, img, key) == CoverTile::Ready;
            if (!soft)
                img = nullptr;
        }
        if (!img && cl.soft) {
            cl.soft = !tiles_.lost(cl.id, cl.track, thumb);
            continue;
        }
        if (!img) {
            bool was = cl.lost;
            if ((i >= kCellHero || cl.photo) && !cl.card && !cl.key)
                cl.lost = cl.photo ? tiles_.photo_lost(cl.photo, thumb)
                                   : cl.id != kNone && tiles_.lost(cl.id, cl.track, thumb);
            if (cl.lost != was || cl.owed)
                seq_++;
            cl.owed = cl.art = false;
            continue;
        }
        int host = first_ && i == np_cell_[0] && !full && !stand && cl.track && !cl.key && img->w == img->h &&
                           img->w < kNpSide
                       ? small_host(i)
                       : -1;
        if (host >= 0) {
            Rect at = cell_rect(host);
            at = square(at.x0, at.y0, img->w);
            c.set_clip(at);
            c.blit(*img, at.x0, at.y0);
            small_ = {i, host, img->w, 0};
            cl.ver = art_gen_ + 1;
            cl.owed = false;
            cl.art = true;
            parts[n++] = at;
            if (n == DamageLog::kParts)
                step();
            continue;
        }
        Rect r = i == small_.cell ? cell_rect(i) : cell_box(i), box = r;
        if (rides && !cl.art && ((i >= kCellRow && i < kCellNext) || (i >= kCellRecent && i < kCellPool && !cl.card))) {
            int px = (r.x1 - r.x0) * (r.y1 - r.y0);
            if (rows < px || (art_lags_ && art_whole_)) {
                art_owed_ = cl.owed = true;
                seq_++;
                continue;
            }
            rows -= px;
        }
        if (full && cl.art && !cl.owed && (running() || tm_.at >= 0)) {
            int w = r.x1 - r.x0;
            if (room < w) {
                art_owed_ = true;
                continue;
            }
            r.y0 += cl.rows;
            r.y1 = std::min(r.y1, r.y0 + room / w);
            room -= (r.y1 - r.y0) * w;
        }
        cl.rows = r.y1 < box.y1 ? r.y1 - box.y0 : 0;
        c.set_clip(r);
        if (img->w == box.x1 - box.x0 && img->h == box.y1 - box.y0)
            c.blit(*img, box.x0, box.y0);
        else
            c.blit_bilinear(*img, Rect64{box.x0 * 64, box.y0 * 64, box.x1 * 64, box.y1 * 64}, 256);
        if ((i >= kCellHero || cl.photo) && !cl.card)
            cl.lost = false;
        cl.ver = cl.art && !cl.owed ? cl.ver : art_gen_ + 1;
        cl.owed = false;
        cl.art = true;
        cl.soft = soft;
        cl.full = cl.full || (full && !cl.rows);
        if (i == small_.cell && cl.full)
            small_.sharp = art_gen_ + 1;
        art_owed_ = art_owed_ || cl.rows;
        if (i >= kCellPick && i < kCellPool && !cl.card)
            log_info("funeos: style lent cell %d whole at %lld\n", i, (long long)frame_now_);
        parts[n++] = r;
        if (n == DamageLog::kParts)
            step();
    }
    if (n)
        step();
    if (first_ && !waits) {
        first_ = false;
        art_owed_ = true;
        seq_++;
    }
    art_owed_ = art_owed_ || left;
}

int Style::twin_cell(int to) const
{
    for (int c = kCellNp; c < kCellHero; c++)
        if (c != to && cells_[c].full && cells_[c].src == cells_[to].src)
            return c;
    return -1;
}

bool Style::copy_cell(int to)
{
    Cell& c = cells_[to];
    int from = twin_cell(to);
    if (from < 0)
        return false;
    Surface s = art_.surface();
    Rect a = cell_rect(from), b = cell_rect(to);
    for (int y = 0; y < b.y1 - b.y0; y++)
        for (int x = 0; x < b.x1 - b.x0; x++)
            s.at(b.x0 + x, b.y0 + y) = s.at(a.x0 + x, a.y0 + y);
    c.owed = c.lost = false;
    c.art = c.full = true;
    c.ver = to == small_.cell ? c.ver : art_gen_ + 1;
    if (to == small_.cell)
        small_.sharp = art_gen_ + 1;
    art_log_.add(art_gen_, art_gen_ + 1, b);
    art_gen_++;
    seq_++;
    log_info("funeos: style cell %d copied from cell %d\n", to, from);
    return true;
}

static bool own_layer(uint16_t id)
{
    return id >= kStyP0 && id < kStyP0 + kStyIds;
}

bool Style::StyleSrc::layer(uint16_t id, LayerRef& r) const
{
    if (!own_layer(id))
        return st->keys_src_ && st->keys_src_->layer(id, r);
    if (st->on() && id == kStyGlass && !st->glass_tiles_.pix.empty()) {
        r.s = st->glass_tiles_.surface();
        r.mask = nullptr;
        r.fmt = LayerFmt::Opaque;
        r.bind = LayerBind::Live;
        r.gen = st->glass_gen_;
        r.stale_ok = r.stale_start = st->glass_.shown >= 0;
        r.keyed = false;
        return true;
    }
    if (!st->on() || (id != kStyArt && id != kStyMark))
        return false;
    bool art = id == kStyArt;
    r.s = art ? st->art_.surface() : st->mark_.surface();
    r.mask = nullptr;
    r.fmt = art ? LayerFmt::Opaque : LayerFmt::Cover;
    r.bind = art ? LayerBind::Live : LayerBind::Still;
    r.gen = art ? st->art_gen_ : st->mark_gen_;
    r.stale_ok = art && st->art_whole_ && !st->art_late_;
    r.stale_start = r.stale_ok && !st->art_left_;
    r.keyed = false;
    r.part_copy = art;
    return true;
}

bool Style::StyleSrc::extent(uint16_t id, PaintedExt& e) const
{
    if (!own_layer(id))
        return st->keys_src_ && st->keys_src_->extent(id, e);
    int i = pl_of(id);
    if (!st->on() || i < 0)
        return false;
    e.r = extent_rect(id);
    e.version = st->pl_[i].ver;
    e.bind = PaintedBind::Twin;
    e.opaque = id == kStyP0 || id == kStyP1;
    e.overlap = true;
    e.fmt = id == kStyT ? PaintedFmt::Cover : PaintedFmt::Premul;
    e.pair = (id == kStyD && st->quest_rests()) || (id == kStyT && st->t_pair_);
    return true;
}

bool Style::StyleSrc::rects(uint16_t id, const Rect*& out, int& n) const
{
    bool run = st->running(), from = id == kStyRingFrom;
    if (!st->on() || (from && !run))
        return false;
    const Side& sd = st->sides_[from ? st->move_.from : run ? st->move_.to : st->front_];
    if ((id == kStyRing || id == kStyRingFrom) && sd.rings) {
        out = sd.ring;
        n = sd.rings;
        return true;
    }
    return false;
}

bool Style::StyleSrc::damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    if (!own_layer(id))
        return st->keys_src_ && st->keys_src_->damage(id, v0, v1, r);
    if (id == kStyArt)
        return st->on() && st->art_log_.span(v0, v1, r);
    if (id == kStyGlass)
        return st->on() && st->glass_log_.span(v0, v1, r);
    return st->painted(id) && st->pl_[pl_of(id)].log.span(v0, v1, r);
}

int Style::StyleSrc::damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const
{
    if (!own_layer(id))
        return st->keys_src_ ? st->keys_src_->damage_bands(id, v0, v1, out, cap) : -1;
    if (id == kStyArt)
        return st->on() ? st->art_log_.bands(v0, v1, out, cap, true) : -1;
    if (id == kStyGlass)
        return st->on() ? st->glass_log_.bands(v0, v1, out, cap) : -1;
    return st->painted(id) ? st->pl_[pl_of(id)].log.bands(v0, v1, out, cap) : -1;
}

Painted Style::StyleSrc::content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const
{
    if (!own_layer(id))
        return st->keys_src_ ? st->keys_src_->content(id, v, c, ox, oy, a) : Painted::Gone;
    if (!st->painted(id) || v != st->pl_[pl_of(id)].ver || a < 256)
        return Painted::Gone;
    Fonts& f = st->fonts_;
    uint32_t epoch = f.owed_epoch(), misses = f.fallback_misses(), deferred = f.deferrals();
    Canvas o = origin_canvas(c, ox, oy);
#if FD_DEVCTL
    int64_t t0 = log_frames_on() ? prof::mono_ns() : 0;
#endif
    if (id == kStyText2) {
        st->paint_hero(o);
        st->paint_form(o);
        st->paint_press(o);
        st->paint_tab(o);
        st->paint_sign_word(o);
        st->paint_scrub(o);
        st->paint_col_text(o);
    } else if (id == kStyD) {
        if (st->lk_.on)
            st->paint_lock(o);
        else if (st->pr_.ask)
            st->paint_quest(o);
        else
            st->paint_pull_list(o);
        st->paint_pull_head(o);
    } else if (id == kStyT)
        st->paint_np(o);
    else if (st->pic_.on && id == kStyL0 + st->pic_.side)
        st->paint_pic(o);
    else if (id == kStyL0 || id == kStyL1)
        st->paint_rows(o, st->sides_[side_of(id)]);
    else
        st->paint_page(o, st->sides_[side_of(id)]);
    bool owed = f.owed_epoch() != epoch || f.fallback_misses() != misses || f.deferrals() != deferred;
    Rect& late = st->pl_[pl_of(id)].late;
    Rect box = o.clip().intersect(extent_rect(id));
    if (owed)
        st->pl_owed_ |= 1u << pl_of(id);
    if (id == kStyT)
        st->t_late(box, owed);
    else if (owed)
        late = late.unite(box);
    else
        late_done(late, box);
#if FD_DEVCTL
    if (log_frames_on())
        log_info("funeos: style paint %u v %u %lld us%s\n", (unsigned)id, (unsigned)v,
                 (long long)((prof::mono_ns() - t0) / 1000), owed ? " owed" : "");
    if (log_frames_on() && owed)
        log_info("funeos: style owed %u v %u epoch %u misses %u deferrals %u owes %d\n", (unsigned)id, (unsigned)v,
                 (unsigned)(f.owed_epoch() - epoch), (unsigned)(f.fallback_misses() - misses),
                 (unsigned)(f.deferrals() - deferred), (int)f.owes());
#endif
    return owed ? Painted::Owed : Painted::Done;
}

std::string Style::fit(const TextStyle& st, const std::string& s, int w64) const
{
    if (s.empty())
        return {};
    std::shared_ptr<const TextLayout> l = fonts_.layout(st, s, Dir::Auto);
    std::string probe;
    auto width = [&](size_t b, size_t e) {
        probe.assign(s, b, e - b);
        return fonts_.width64(st, probe.c_str());
    };
    auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
    std::vector<std::pair<size_t, size_t>> rows;
    wrap_ranges(rows, s, w64, 2, width, step);
    if (rows.empty())
        return {};
    if (rows.size() == 1)
        return s.substr(rows[0].first, rows[0].second - rows[0].first);
    return ellipsis_cut(fonts_, st, *l, s, rows[0].first, w64);
}

int Style::draw_line(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                     bool right) const
{
    if (s.empty())
        return 0;
    int w64 = fonts_.width64(st, s.c_str());
    fonts_.draw(c, st, s.c_str(), right ? x * 64 - w64 : x * 64, base, rgb, 256);
    return w64;
}

void Style::draw_high(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                      int room) const
{
    TextStyle t = st;
    if (s.find('\xE0') != std::string::npos)
        if (int top64 = fonts_.run(st, s, Dir::Auto).ink_top64; top64 > (room + 1) * 64)
            t.px = st.px * room * 64 / top64;
    draw_line(c, t, s, x, base, rgb, false);
}

int Style::digit_w64(const TextStyle& st) const
{
    TextStyle t = st;
    t.tabular = true;
    int digit = 0;
    for (char d = '0'; d <= '9'; d++) {
        const char one[2] = {d, 0};
        digit = std::max(digit, fonts_.run(t, one, Dir::Auto).width64);
    }
    return digit;
}

int Style::draw_tabular(Canvas& c, const TextStyle& st, const std::string& s, int x, int base, uint32_t rgb,
                        bool right) const
{
    TextStyle t = st;
    t.tabular = true;
    GlyphRun g = fonts_.run(t, s, Dir::Auto);
    fonts_.draw(c, g, right ? x * 64 - g.width64 : x * 64, base, rgb, 256);
    return g.width64;
}

namespace {

constexpr int kGlassCols = 27, kGlassRows = 32, kGlassReach = 8, kGlassPer = kGlassW / kGlassCols;
constexpr int kGlassTaps = 140, kGlassPoll = 16, kGlassAsk = 100;
static_assert(kGlassW == kGlassPer * kGlassCols && kGlassH == kGlassPer * kGlassRows,
              "a tile of the ground holds whole cells");
constexpr double kGlassBlur = 2, kGlassWideBlur = 18.0 / 26, kGlassTallBlur = 18.0 / 20;

using GlassPx = std::array<float, 3>;
using GlassMap = std::array<GlassPx, (size_t)kGlassCols * kGlassRows>;
using GlassPic = std::array<Pix, (size_t)kGlassW * kGlassH>;

int glass_fold(int i, int n) { return i < 0 ? -1 - i : i >= n ? 2 * n - 1 - i : i; }

float glass_lin(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

float glass_srgb(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
}

void glass_blur(const GlassPx* in, int n, int step, GlassPx* out, int to, int out_step, double sigma)
{
    const double per = (double)to / n;
    for (int i = 0; i < to; i++) {
        const double at = (i + 0.5) / per - 0.5;
        const int mid = (int)std::lround(at);
        double sum = 0, v[3] = {};
        for (int k = mid - kGlassReach; k <= mid + kGlassReach; k++) {
            const double w = std::exp(-(k - at) * (k - at) / (2 * sigma * sigma));
            const GlassPx& p = in[glass_fold(k, n) * step];
            for (int c = 0; c < 3; c++)
                v[c] += w * p[(size_t)c];
            sum += w;
        }
        for (int c = 0; c < 3; c++)
            out[i * out_step][(size_t)c] = (float)(v[c] / sum);
    }
}

GlassMap glass_capped(const GlassMap& in, float lo, float hi, float chroma)
{
    GlassMap out;
    std::array<float, (size_t)kGlassCols * kGlassRows> y;
    for (size_t i = 0; i < in.size(); i++) {
        for (size_t c = 0; c < 3; c++)
            out[i][c] = glass_lin(in[i][c]);
        y[i] = 0.2126f * out[i][0] + 0.7152f * out[i][1] + 0.0722f * out[i][2];
    }
    const auto [least, most] = std::minmax_element(y.begin(), y.end());
    const float from = *least, span = *most - *least;
    for (size_t i = 0; i < in.size(); i++) {
        const float want = lo + (hi - lo) * (span > 1e-4f ? (y[i] - from) / span : 0.5f);
        const float gain = want / std::max(y[i], 1e-3f);
        float over = 0;
        for (float& v : out[i]) {
            v = want + (v * gain - want) * chroma;
            over = std::max(over, v);
        }
        const float k = over > 1 ? std::clamp((1 - want) / std::max(over - want, 1e-4f), 0.0f, 1.0f) : 1.0f;
        for (float& v : out[i])
            v = glass_srgb(want + (v - want) * k);
    }
    return out;
}

void glass_pic(const GlassMap& in, float gain, float lift, GlassPic& out)
{
    std::array<GlassPx, (size_t)kGlassW * kGlassRows> wide;
    std::array<GlassPx, kGlassH> tall;
    for (int y = 0; y < kGlassRows; y++)
        glass_blur(&in[(size_t)(y * kGlassCols)], kGlassCols, 1, &wide[(size_t)(y * kGlassW)], kGlassW, 1,
                   kGlassWideBlur);
    for (int x = 0; x < kGlassW; x++) {
        glass_blur(&wide[(size_t)x], kGlassRows, kGlassW, tall.data(), kGlassH, 1, kGlassTallBlur);
        for (int y = 0; y < kGlassH; y++) {
            uint32_t rgb = 0;
            for (float v : tall[(size_t)y])
                rgb = rgb << 8 | (uint32_t)std::clamp((int)std::lround((v * gain + lift) * 255), 0, 255);
            out[(size_t)(y * kGlassW + x)] = LiveF::pack(rgb);
        }
    }
}

}

struct Style::GlassWork {
    std::thread th;
    std::atomic<bool> done{false};
    uint64_t key = 0;
    GlassMap cell{};
    GlassPic pic[2];

    ~GlassWork()
    {
        if (th.joinable())
            th.join();
    }
    void run()
    {
        GlassMap wide, soft;
        for (int y = 0; y < kGlassRows; y++)
            glass_blur(&cell[(size_t)(y * kGlassCols)], kGlassCols, 1, &wide[(size_t)(y * kGlassCols)], kGlassCols, 1,
                       kGlassBlur);
        for (int x = 0; x < kGlassCols; x++)
            glass_blur(&wide[(size_t)x], kGlassRows, kGlassCols, &soft[(size_t)x], kGlassRows, kGlassCols, kGlassBlur);
        glass_pic(glass_capped(soft, 0.005f, 0.052f, 1.15f), 1, 0, pic[0]);
        glass_pic(glass_capped(soft, 0.055f, 0.185f, 1), 0.86f, 0.055f, pic[1]);
    }
};

int Style::glass_depth() const
{
    const Entry& e = dest();
    const int under = (int)(stack_.size() + vback_.size());
    return &e == &vent_ ? under : &e == &vunder_ ? under - 1 : (int)(&e - stack_.data());
}

void Style::glass_make(int cell, uint64_t key)
{
    auto w = std::make_shared<GlassWork>();
    const Surface s = art_.surface();
    const Rect r = cell_box(cell);
    const int side = r.x1 - r.x0, step = std::max(side / kGlassTaps, 1);
    std::array<int, (size_t)kGlassCols * kGlassRows> n{};
    for (int y = 0; y < side; y += step)
        for (int x = 0; x < side; x += step) {
            const uint32_t c = LiveF::unpack(s.at(r.x0 + x, r.y0 + y));
            const size_t i = (size_t)(y * kGlassRows / side * kGlassCols + x * kGlassCols / side);
            for (int k = 0; k < 3; k++)
                w->cell[i][(size_t)k] += (float)(c >> (16 - 8 * k) & 255);
            n[i]++;
        }
    for (size_t i = 0; i < n.size(); i++)
        for (float& v : w->cell[i])
            v /= (float)std::max(n[i], 1) * 255;
    w->key = key;
    w->th = std::thread([p = w.get()] {
        lower_priority(10, false);
        p->run();
        p->done.store(true, std::memory_order_release);
    });
    plat::name_thread(w->th.native_handle(), "fd-glass");
    glass_.work = std::move(w);
}

void Style::glass_land()
{
    GlassRun& g = glass_;
    const std::shared_ptr<GlassWork> w = std::move(g.work);
    g.key = w->key;
    const int slot = g.shown == 0 ? 1 : 0;
    if (glass_tiles_.pix.empty()) {
        glass_tiles_ = Buffer(kGlassW, kGlassSheetH);
        mem_note();
    }
    const Surface s = glass_tiles_.surface();
    auto each = [&](int of, auto to) {
        for (int k = 0; k < 2; k++) {
            const Rect r = glass_rect(2 * of + k);
            for (int y = 0; y < kGlassH; y++)
                for (int x = 0; x < kGlassW; x++)
                    to(s.at(r.x0 + x, r.y0 + y), w->pic[k][(size_t)(y * kGlassW + x)]);
        }
    };
    bool moved = g.shown < 0;
    if (!moved)
        each(g.shown, [&](Pix& p, Pix v) { moved = moved || p != v; });
    if (!moved)
        return;
    each(slot, [](Pix& p, Pix v) { p = v; });
    glass_log_.add(glass_gen_, glass_gen_ + 1, glass_rect(2 * slot).unite(glass_rect(2 * slot + 1)));
    glass_gen_++;
    g.next = slot;
    seq_++;
}

double Style::glass_level(int64_t now) const
{
    const GlassRun& g = glass_;
    const double gone = g.level_at < 0 ? 0 : (double)std::max<int64_t>(now - g.level_at, 0) / kGlassMs;
    return std::clamp(g.level + (g.rise ? gone : -gone), 0.0, 1.0);
}

void Style::glass_turn(bool rise, int64_t now)
{
    GlassRun& g = glass_;
    if (rise == g.rise)
        return;
    g.level = glass_level(now);
    g.rise = rise;
    g.level_at = now;
    seq_++;
    if (rise)
        bump(pl_[pl_of(kStyD)], extent_rect(kStyD));
    if (rise && curve_.on)
        curve_bump(false, true);
    log_info("funeos: style ground %s at %lld\n", rise ? "in" : "out", (long long)now);
}

Style::GlassGo Style::glass_go() const
{
    if (!running() || (move_.kind != Kind::Push && move_.kind != Kind::Back))
        return {};
    const bool swipes = sw_.on && sw_.goal >= 0;
    if (swipes && (sw_.side == SwipeSide::Bottom || sw_.side == SwipeSide::Rows))
        return {0, kGlassRise};
    const bool left = move_.kind == Kind::Push || (swipes && sw_.side == SwipeSide::Right);
    return {left ? kGlassShift : -kGlassShift, 0};
}

void Style::glass_arrive()
{
    const GlassGo go = glass_go();
    GlassRun& g = glass_;
    g.moved = g.moved || go.x || go.y;
    g.x = std::fmod(g.x + go.x + 2 * kGlassWide, 2 * kGlassWide);
    g.y = std::fmod(g.y + go.y, 2.0 * kPortraitH);
}

int64_t Style::glass_wake(int64_t now) const
{
    const GlassRun& g = glass_;
    if (!glass_wanted())
        return -1;
    if (g.work)
        return now + kGlassPoll;
    if (g.next >= 0)
        return now + (ground_made_ && ground_made_(glass_on() && !g.slept) ? kGlassPoll : kGlassAsk);
    return g.at < 0 ? -1 : std::max(now + 1, g.end);
}

void Style::glass_step(int64_t now)
{
    if constexpr (!board::kStyleUi)
        return;
    GlassRun& g = glass_;
    if (!g.moved && !busy())
        g.x = kGlassShift * glass_depth();
    if (tm_.to >= 0)
        g.back = tm_.prev;
    if (dark_ || !black_) {
        g.rise = g.rise && black_;
        g.level = g.rise ? 1 : 0;
        g.at = g.end = g.level_at = -1;
        g.slept = true;
        return;
    }
    if (g.at >= 0 && now >= g.end) {
        g.at = g.end = -1;
        seq_++;
    }
    if (const double level = glass_level(now); g.level_at >= 0 && level == (g.rise ? 1 : 0)) {
        g.level = level;
        g.level_at = -1;
        seq_++;
        if (!g.rise)
            bump(pl_[pl_of(kStyD)], extent_rect(kStyD));
        if (!g.rise && curve_.on)
            curve_bump(false, true);
    }
    if (!glass_wanted()) {
        glass_turn(false, now);
        return;
    }
    if (g.work && g.work->done.load(std::memory_order_acquire))
        glass_land();
    const bool two = glass_on() && !g.slept;
    if (g.next >= 0 && g.at < 0 && whole_(kStyGlass, glass_gen_) && (tm_.to < 0 || tm_.at >= 0) &&
        ground_made_ && ground_made_(two)) {
        if (two) {
            g.at = now;
            g.end = now + kGlassMs;
        }
        g.shown = std::exchange(g.next, -1);
        g.turn++;
        seq_++;
        log_info("funeos: style ground tile %d at %lld from the %s\n", g.shown, (long long)now,
                 g.at < 0 ? "start" : g.back ? "left" : "right");
    }
    if (g.work || g.next >= 0)
        return;
    const int cell = hero_cell_[0];
    const Cell& cl = cells_[std::max(cell, 0)];
    const uint64_t key = cl.card          ? std::hash<std::string>{}(shown_.card.picture) | 1
                         : cl.key         ? cl.key
                         : cl.id != kNone ? (uint64_t)cl.id + 1
                                          : 0;
    if (cell >= 0 && (cl.lost || (!key && !shown_.now.phone))) {
        g.key = 0;
        g.slept = false;
        glass_turn(false, now);
        return;
    }
    if (cell >= 0 && cl.art && !cl.owed && key && key != g.key) {
        if (g.at >= 0)
            return;
        glass_make(cell, key);
#ifndef FD_ALSA
        g.work->th.join();
        glass_land();
#endif
        if (g.work || g.next >= 0)
            return;
    }
    g.slept = false;
    if (g.shown >= 0)
        glass_turn(true, now);
}

}
