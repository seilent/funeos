#include "style.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "../core/gesture.h"
#include "../core/log.h"
#include "../core/memledger.h"
#include "../core/prof.h"
#include "../gfx/glyph.h"
#include "../gfx/wrap.h"
#include "../lib/library.h"
#include "../lib/thumbs.h"
#include "app.h"
#include "tiles.h"

namespace fd::style {

namespace {

constexpr int kGlyphBox = 32, kGlyphInk = 22;
constexpr fx kGlyphScale = (fx)((int64_t)kOne * kGlyphBox / kGlyphInk);
constexpr const char* kPlayInkCentred = "M 7 5 L 25 16 L 7 27 Z";
constexpr const char* kEllipsis = "\xE2\x80\xA6";
constexpr const char* kBreaks = " -";
constexpr const char* kWideSpace = "\xE3\x80\x80";
struct ScriptRange {
    uint32_t lo, hi;
    uint8_t script;
};
constexpr uint8_t kOther = (uint8_t)Script::Other, kLatin = (uint8_t)Script::Latin, kDigits = UINT8_MAX;
constexpr ScriptRange kFitScripts[] = {{'0', '9', kDigits}, {0xFF10, 0xFF19, kDigits}, {0xFF21, 0xFF3A, kLatin},
                                       {0xFF41, 0xFF5A, kLatin}};
constexpr uint32_t kFollows[] = {0x30FB, 0x30FC, 0xFF70};
constexpr uint32_t kNoLineStart[] = {0xBB, 0x203A, 0xFF9E, 0xFF9F};
constexpr uint32_t kNoLineEnd[] = {0xAB, 0x201A, 0x201E, 0x2039};

template <size_t N>
bool in_set(const uint32_t (&set)[N], uint32_t c)
{
    return std::find(std::begin(set), std::end(set), c) != std::end(set);
}
constexpr int kTimesTop = px_of(tok::rail_homeProgressY) + px_of(tok::rail_homeProgressH) - px_of(tok::rail_homeCoverY);
constexpr int kNpTimesTop = px_of(tok::rail_npProgressY) + px_of(tok::rail_npProgressH) - kNpLinesTop;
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
constexpr const char* kMusicRows[] = {kWordAlbums, kWordArtists, kWordSongs, kWordGenres, kWordFolders};
constexpr Screen kMusicScreens[] = {Screen::Albums, Screen::Artists, Screen::Songs, Screen::Genres, Screen::Folders};
static_assert(std::size(kMusicRows) == std::size(kMusicScreens), "a Music row for each list it opens");
static_assert(kHomeScreens[kListsRow] == Screen::Playlists && kHomeScreens[kBooksRow] == Screen::Audiobooks,
              "each switch hides its own home row");
constexpr PageId kSharedPages[] = {PageId::Bt, PageId::CompanionPair, PageId::Wifi, PageId::SvcLogin, PageId::UsbDac,
                                   PageId::Web, PageId::Settings, PageId::Service, PageId::SvcArtist, PageId::SvcAlbum,
                                   PageId::Eq, PageId::Rescan};
constexpr const char* kKindName[] = {"none", "bands", "back", "grow", "shrink", "rise", "fall"};
constexpr int64_t kMoveWaitMs = 300;

uint32_t folder_of(const Folders& f, uint32_t item) { return item < f.count() ? item : 0; }

uint32_t list_album(const Snapshot& s, const Playlist& p)
{
    uint32_t t = p.tracks.empty() ? kNone : p.tracks[0];
    return t < s.tracks() && s.track(t).album < s.albums() ? s.track(t).album : kNone;
}

int entries(const Lib& l, Screen screen, uint32_t item)
{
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
        return (int)(s->albums() - s->music_albums());
    case Screen::Album:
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
    return a.clock == b.clock && a.battery == b.battery && a.percent == b.percent && a.charging == b.charging;
}

bool same_lib(const Lib& a, const Lib& b)
{
    return a.snap == b.snap && a.artists == b.artists && a.folders == b.folders && a.lists == b.lists &&
           a.genres == b.genres;
}

bool same_lines(const Now& a, const Now& b)
{
    return a.valid == b.valid && a.title == b.title && a.artist == b.artist && a.album_title == b.album_title &&
           a.dur_ms == b.dur_ms;
}

bool same_card(const Card& a, const Card& b)
{
    return a.picture == b.picture && a.text == b.text && a.subtext == b.subtext;
}

Rect extent_rect(uint16_t id)
{
    return id == kStyText2 ? Rect{0, 0, kText2W, kText2H}
           : id == kStyT   ? Rect{0, 0, kPortraitW, kNpSlots * kNpSlotH}
                           : kScreen;
}

}

Style::Style(Fonts& fonts, TileCache& tiles) : fonts_(fonts), tiles_(tiles), roles_(&roles(scheme_)) {}

Style::~Style()
{
    if constexpr (board::kMem.ledger)
        mem::drop(this);
}

void Style::choose(UiStyle s, ColorScheme c)
{
    style_ = s;
    stack_.assign(1, Entry{});
    shown_ = Keys{};
    sides_[0] = sides_[1] = Side{};
    front_ = 0;
    move_ = PageMove{};
    for (Pl& p : pl_)
        p.owed = {};
    pl_owed_ = 0;
    landed_ = prov_on_ = primed_ = prov_cut_ = false;
    turn_at_ = veil_at_ = mark_at_ = line_at_ = line_fade_ = tab_in_ = tab_last_ = tab_move_ = roll_at_ =
        level_at_ = -1;
    key_at_.fill(-1);
    rest_at_ = bar_t_ = press_out_ = -1;
    press_row_ = -1;
    scroll_.stop();
    scroll_.set(0);
    line_span_ = tab_span_ = tab_from_ = vol_ = vol_from_ = -1;
    veil_from_ = veil_to_ = mark_rings_ = line_slot_ = 0;
    tm_ = TrackMove{};
    home_hold_ = HomeHold{};
    rm_ = RecentMove{};
    std::fill(std::begin(slots_), std::end(slots_), Slot{});
    form_ = form_next_ = FormRun{};
    toast_title_.clear();
    toast_artist_.clear();
    notice_line_.clear();
    hold_title_.clear();
    hold_artist_.clear();
    form_down_ = Form::None;
    form_ph_ = 0;
    down_ = false;
    edge_.reset();
    if (!on()) {
        scheme_ = c;
        roles_ = &roles(c);
        if (art_.pix.empty())
            return;
        art_ = Buffer(0, 0);
        mark_ = Buffer(0, 0);
        for (Cell& cl : cells_)
            cl = Cell{};
        if constexpr (board::kMem.ledger)
            mem::set(this, mem::Class::Style, 0, 0);
        return;
    }
    if (art_.pix.empty()) {
        art_ = Buffer(kArtW, kArtH);
        mark_ = Buffer(kMarkW, kMarkH);
        art_gen_++;
        write_marks();
        digits_ = digits_failed_ = digits_said_ = letters_ = letters_failed_ = letters_said_ = false;
        if constexpr (board::kMem.ledger) {
            size_t n = (art_.pix.size() + mark_.pix.size()) * sizeof(Pix);
            mem::set(this, mem::Class::Style, n, n);
        }
    }
    set_scheme(c);
}

void Style::set_scheme(ColorScheme c)
{
    scheme_ = c;
    roles_ = &roles(c);
    for (Cell& cl : cells_)
        cl.owed = true;
    art_owed_ = true;
    for (uint16_t id = kStyP0; id <= kStyText2; id++)
        if (pl_of(id) >= 0)
            bump(pl_[pl_of(id)], extent_rect(id));
}

void Style::prepare(int64_t now)
{
    if (!on())
        return;
    frame_now_ = now;
    if (!digits_ && (!digits_failed_ || fonts_.plain_rev() != digits_rev_) && !fonts_.owes())
        write_digits();
    if (!letters_ && (!letters_failed_ || fonts_.plain_rev() != letters_rev_) && !fonts_.owes())
        write_letters();
    if (pl_owed_ && !fonts_.owes()) {
        uint32_t owed = std::exchange(pl_owed_, 0u);
        for (int i = 0; i < kPls; i++)
            if (owed & (1u << i))
                bump(pl_[i], extent_rect(i == kPlText2 ? kStyText2 : (uint16_t)(kStyP0 + i)));
        log_info("funeos: style rebump owed layers %x\n", (unsigned)owed);
    }
    bool answer = answering(now) || runs(turn_at_, now, ms_of(tok::rail_turnMs)) ||
                  runs(veil_at_, now, ms_of(tok::rail_veilMs)) || runs(mark_at_, now, ms_of(tok::rail_markFade)) ||
                  runs(press_out_, now, ms_of(tok::rail_focusOut));
    if (answered_ && !answer)
        seq_++;
    answered_ = answer;
    line_hold(now);
    if (line_fade_ >= 0 && now >= line_fade_ + ms_of(tok::rail_veilMs))
        line_at_ = line_fade_ = -1;
    if (running() && now >= move_.end)
        land(now);
    if (line_fade_ >= 0 && held_left() >= px_of(tok::rail_x0))
        line_at_ = line_fade_ = -1;
    if (tm_.at >= 0 && now >= tm_.end) {
        track_land(now);
        seq_++;
    }
    if (!same_lib(found_, lib_)) {
        land(now);
        cover(front_);
        found_ = lib_;
        refind(now);
    }
    int ks = busy() ? move_.to : front_;
    const Side& f = sides_[front_];
    bool keep = !f.waits && f.screen == (int)dest().screen && f.key == dest().key;
    pos64 place = f.scroll;
    bool listed = key(ks, dest());
    if (listed && ks == front_ && !busy())
        scroll_to_front(keep && f.scroll == place);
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
    if (track != shown_.track) {
        Screen top = stack_.back().screen;
        bool skip = !(tapped && track == prov_.track) && !prov_cut_;
        if (primed_ && drawn_ && skip && (busy() || top == Screen::Home || top == Screen::Np)) {
            static_assert(kNpSlots == 3, "the pending slot is the one neither from nor to");
            int to = tm_.at >= 0 ? 3 - tm_.from - tm_.to : tm_.to >= 0 ? tm_.to : (line_slot_ + 1) % kNpSlots;
            slots_[to] = Slot{nw, card_, -1};
            bump(hero, hero_slot(to));
            bump(np, np_slot(to));
            if (tm_.at >= 0) {
                tm_.next = to;
                log_info("funeos: style move track next %d at %lld\n", to, (long long)now);
            } else {
                track_ask(to, now);
            }
        } else {
            tm_.next = -1;
            track_land(now);
            if (home_hold_.slot == line_slot_) {
                int spare = (line_slot_ + 1) % kNpSlots;
                slots_[spare] = Slot{nw, card_, -1};
                bump(hero, hero_slot(spare));
                bump(np, np_slot(spare));
                line_slot_ = spare;
            }
        }
        shown_.track = track;
        shared_gen_++;
        bump(rows, kScreen);
    }
    prov_cut_ = false;
    bool ringed = album != shown_.album;
    shown_.album = album;
    const Side& fs = sides_[front_];
    bool mark = ringed && primed_ && drawn_ && !busy() && fs.screen >= 0 && art_list(fs);
    if (mark) {
        mark_rings_ = fs.rings;
        std::copy(fs.ring, fs.ring + fs.rings, mark_ring_);
    }
    for (int s = 0; s < 2; s++) {
        Side& sd = sides_[s];
        if (sd.screen < 0 || !(ringed || (listed && s == ks)))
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
    }
    bool homes = busy() && (sides_[move_.from].screen == (int)Screen::Home ||
                            sides_[move_.to].screen == (int)Screen::Home);
    if (songs_gen_ != lib_gen_ && !rm_.on) {
        songs_gen_ = lib_gen_;
        if (shown_.home.songs != home_.songs) {
            shown_.home.songs = home_.songs;
            shared_gen_++;
            for (int s = 0; s < 2; s++)
                if (sides_[s].screen == (int)Screen::Home)
                    bump(pl_[s], kScreen);
        }
    }
    if (!homes) {
        bool label = recent_label();
        bool rows = shown_.home.lists != home_.lists || shown_.home.books != home_.books;
        if (shown_.home.music != home_.music || rows) {
            shared_gen_++;
            bump(page, kScreen);
        }
        if (shown_.home.music != home_.music)
            shown_.home.music = home_.music;
        shown_.home.lists = home_.lists;
        shown_.home.books = home_.books;
        if (rows && !busy() && sides_[front_].screen == (int)Screen::Home)
            scroll_to_front(true);
        if (!rm_.on && shown_.home.songs != home_.songs) {
            if (primed_ && drawn_ && !busy() && sides_[front_].screen == (int)Screen::Home &&
                stack_.back().screen == Screen::Home)
                recent_ask(now);
            else
                shown_.home.songs = home_.songs;
        }
        if (recent_label() != label) {
            shared_gen_++;
            bump(page, kScreen);
        }
    }
    bool lines = !same_lines(shown_.now, nw);
    bool name = shown_.now.phone != nw.phone || shown_.now.phone_key != nw.phone_key ||
                shown_.now.phone_name != nw.phone_name;
    if (lines || name || shown_.now.queue[0] != nw.queue[0] || shown_.now.queue[1] != nw.queue[1]) {
        shown_.now = nw;
        slots_[newest()].now = nw;
        slots_[newest()].boxes[0] = slots_[newest()].boxes[1] = Boxes{};
        if (lines)
            bump(hero, hero_slot(newest()));
        if (name) {
            shared_gen_++;
            bump(rows, text_slot(0));
        }
        bump(np, np_slot(newest()));
    }
    sides_[front_].shared = shared_gen_;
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
            bump(hero, hero_slot(newest()));
            bump(np, np_slot(newest()));
        }
    }
    int64_t at = std::max<int64_t>(0, nw.pos_ms + (nw.playing ? now - nw.at : 0));
    if (nw.dur_ms > 0)
        at = std::min(at, nw.dur_ms);
    int64_t second = nw.valid ? at / 1000 : -1;
    if (second != shown_.second || second != slots_[newest()].second) {
        Rect s = hero_slot(newest()), t = np_slot(newest());
        shown_.second = second;
        slots_[newest()].second = second;
        bump(hero, {s.x0, s.y0 + kTimesTop, s.x1, s.y1});
        bump(np, {t.x0, t.y0 + kNpTimesTop, t.x1, t.y1});
    }
    int64_t pos = nw.valid && nw.dur_ms > 0 ? at : 0, len = nw.valid && nw.dur_ms > 0 ? nw.dur_ms : 0;
    bool moved = fill_px(pos, len, kHomeSpan) != fill_px(shown_.pos, shown_.len, kHomeSpan) ||
                 fill_px(pos, len, kNpSpan) != fill_px(shown_.pos, shown_.len, kNpSpan);
    if (moved || nw.playing != shown_.playing)
        seq_++;
    bool turn = primed_ && drawn_ && nw.playing != shown_.playing;
    if (nw.playing != shown_.playing) {
        turn_from_ = in_pose(now);
        turn_at_ = turn ? now : -1;
    }
    int veil_to = nw.valid && !nw.playing ? fx_round(fx_mul(fx_int(256), tok::rail_veilA)) : 0;
    if (veil_to != veil_to_) {
        veil_from_ = veil(now);
        veil_at_ = turn ? now : -1;
        veil_to_ = veil_to;
    }
    primed_ = true;
    shown_.pos = pos;
    shown_.len = len;
    slots_[newest()].pos = pos;
    slots_[newest()].len = len;
    shown_.playing = nw.playing;
    for (uint16_t id = kStyP0; id <= kStyText2; id++) {
        int i = pl_of(id);
        if (i < 0)
            continue;
        Pl& p = pl_[i];
        uint32_t h = held_(id, p.ver);
        p.whole = h > 0 && h >= p.keyed && h <= p.ver ? h : 0;
    }
    Side& fr = sides_[front_];
    if (!busy() && scroll_.moving()) {
        scroll_.step(now);
        if (!scroll_.moving())
            log_info("funeos: style scroll rest %lld limit %lld\n", (long long)scroll_.pos(),
                     (long long)scroll_.limit());
    }
    if (!busy() && fr.scroll != scroll_.pos()) {
        int dy = px64(fr.scroll) - px64(scroll_.pos());
        fr.scroll = scroll_.pos();
        seq_++;
        int first = first_row(fr), end = rows_shown(fr);
        bool art = art_list(fr);
        if (first != fr.win) {
            int span = art ? kArtSlots : kTextSlots, back = art ? kArtAbove : kTextAbove;
            int lo = std::max(0, first - back), hi = std::min(list_size(fr), first + span - back);
            for (int r = lo; r < hi; r++)
                if (fr.win < 0 || r < fr.win - back || r >= fr.win + span - back)
                    bump(rows, art ? art_slot(r % kArtSlots) : text_slot(r % kTextSlots));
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
    if (!drawn_ || busy()) {
        rest_at_ = -1;
    } else if (rest_at_ < 0) {
        rest_at_ = now;
        bar_t_ = -1;
        idle_start(now);
    }
    idle_step(now);
    Screen top = stack_.back().screen;
    if (tm_.to >= 0 && tm_.at < 0 && !busy() && (!drawn_ || (top != Screen::Home && top != Screen::Np)))
        track_land(now);
    if (tm_.to >= 0 && tm_.at < 0 && !busy()) {
        bool on_np = top == Screen::Np;
        uint16_t id = on_np ? kStyT : kStyText2;
        uint32_t v = pl_[pl_of(id)].ver;
        const Now& tn = slots_[tm_.to].now;
        int cell = -1;
        bool whole = whole_(id, v) && whole_(kStyArt, art_gen_);
        int rc = -1;
        bool lab = !rm_.label || whole_((uint16_t)(kStyP0 + front_), pl_[front_].ver);
        bool recent = !rm_.on || !rm_.linked || rm_.fade || (lab && recent_ready(rm_.to, rc));
        if (whole && recent &&
            cover_ready(on_np ? kCellNp : kCellHero, on_np ? kCellHero : kCellAlbum,
                        tn.valid && !tn.phone ? tn.track : kNone, true, cell)) {
            Rect b[kNpBoxes];
            int row = -1, rows_in = std::max(track_boxes(slots_[tm_.from], on_np, b, row),
                                             track_boxes(slots_[tm_.to], on_np, b, row));
            tm_.at = now;
            tm_.end = now + std::max(px_of(tok::rail_stripMs) + px_of(tok::rail_stripLag),
                                     px_of(tok::rail_swapGap) * (rows_in - 1) + px_of(tok::rail_swapMs));
            seq_++;
            log_info("funeos: style move track %d to %d asked %lld at %lld end %lld\n", tm_.from, tm_.to,
                     (long long)tm_.asked, (long long)tm_.at, (long long)tm_.end);
        } else if (!tm_.said && now - tm_.asked > kMoveWaitMs) {
            tm_.said = true;
            if (whole)
                log_info("funeos: style move %s waits %lld for cell %d id %u, written %d art %d owed %d pending %d\n",
                         "track", (long long)(now - tm_.asked), cell, cell < 0 ? kNone : cells_[cell].id, cell >= 0,
                         cell >= 0 && cells_[cell].art, (int)art_owed_, (int)tiles_.visible_pending());
            else
                log_info("funeos: style move %s waits %lld for %u %u\n", "track", (long long)(now - tm_.asked),
                         (unsigned)id, (unsigned)v);
        }
    }
    int to = busy() ? move_.to : front_;
    auto shows = [&](Screen s) { return sides_[front_].screen == (int)s || sides_[to].screen == (int)s; };
    const Now& cn = tm_.at >= 0 ? slots_[tm_.to].now : nw;
    bool card = !cn.valid && !card_.picture.empty();
    const uint32_t ids[kNpCells] = {cn.valid ? cn.track : kNone, cn.valid ? cn.next : kNone,
                                    cn.valid ? cn.prev : kNone};
    bool hero_card = card && shows(Screen::Home);
    cell_roles(kCellHero, hero_cell_, ids, cn.phone, cn.phone_key, hero_card,
               home_hold_.cell >= 0 ? home_hold_.cell : tm_.to >= 0 ? tm_.hero_from : -1);
    if (shows(Screen::Np))
        cell_roles(kCellNp, np_cell_, ids, cn.phone, cn.phone_key, card, tm_.to >= 0 ? tm_.np_from : -1);
    recent_step(now);
    recent_cells();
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
    if (listed && art_list(sides_[ks]))
        cells_for(ks);
    write_cells();
    if (busy() && move_.at < 0) {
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
        if (whole && move_.kind == Kind::Back) {
            shrink();
            if (move_.kind == Kind::Back)
                fall();
            whole = side_whole(move_.to, id, v);
        }
        if (whole && move_.kind == Kind::Rise) {
            move_.dst = header_box(sides_[move_.to]);
            move_.count = count_box(sides_[move_.to]);
            move_.empty = empty_box(sides_[move_.to]);
            if (move_.dst.empty())
                move_.kind = Kind::Bands;
        }
        if (whole && grow_ready(nw, cell)) {
            if (move_.cut) {
                land(now);
            } else {
                move_.at = now;
                line_hold(now);
                move_.end = now + length(move_.kind);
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
    for (Side& sd : sides_) {
        sd.hairs = 0;
        bool art = art_list(sd);
        if (sd.screen < 0 || (!art && !text_list(sd)))
            continue;
        int line = px_of(tok::rail_hairline), n = rows_shown(sd), end = !art && n && n == list_size(sd) ? n + 1 : n;
        for (int k = art ? std::max(1, first_row(sd)) : first_row(sd); k < end && sd.hairs < (int)std::size(sd.hair);
             k++) {
            int top = top_of(sd, k);
            sd.hair[sd.hairs++] = {px_of(tok::rail_contentX0), top, px_of(tok::rail_contentX1), top + line};
        }
    }
    form_step(now);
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
    int j = 0;
    for (; on_np && j < kNpCells; j++) {
        if (np_cell_[j] < 0)
            continue;
        Cell& c = cells_[np_cell_[j]];
        if (c.id == kNone || c.full || c.failed || c.bare)
            continue;
        if (tiles_.cover_ask(c.id, kNpSide))
            break;
        c.bare = true;
    }
    if (on_np && j < kNpCells) {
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
    return id == kStyText2 ? kPlText2 : -1;
}

void Style::bump_page()
{
    if (sides_[front_].screen == (int)Screen::Shared)
        bump(pl_[front_], kScreen);
}

void Style::bump(Pl& p, Rect r)
{
    if (running()) {
        p.owed = p.owed.empty() ? r : p.owed.unite(r);
        return;
    }
    p.log.add(p.ver, p.ver + 1, r);
    p.ver++;
    seq_++;
}

void Style::bump_form(Form k)
{
    Pl& p = pl_[kPlText2];
    p.log.add(p.ver, p.ver + 1, form_slot(form_slot_of(k)));
    p.ver++;
    seq_++;
}

void Style::form_clear(Form k)
{
    if (k == Form::Card) {
        toast_title_.clear();
        toast_artist_.clear();
    } else if (k == Form::Hold) {
        hold_title_.clear();
        hold_artist_.clear();
    } else {
        notice_line_.clear();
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
    if (!drawn_) {
        form_drop();
        form_.kind = k;
        form_.span = span;
        form_.asked = form_.in_at = now;
        form_.drawn = false;
        return;
    }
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
        int a = 0, b = 0;
        form_pose(form_, now, a, b);
        form_.a0 = a;
        form_.b0 = b;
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
    if (now < form_out_at(form_)) {
        int a = 0, b = 0;
        form_pose(form_, now, a, b);
        form_.a0 = a;
        form_.b0 = b;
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
    Screen to = dest().screen;
    if (to == Screen::Home || to == Screen::Np) {
        if (form_next_.kind == Form::Card) {
            form_clear(Form::Card);
            form_next_ = FormRun{};
        }
        if (form_.kind == Form::Card && form_.drawn && form_next_.kind == Form::None)
            form_out(now);
    }
    const char* name = form_.kind == Form::Card ? "toast" : form_.kind == Form::Hold ? "hold" : "notice";
    uint32_t v = pl_[kPlText2].ver;
    if (form_.kind != Form::None && form_.drawn && form_.in_at < 0) {
        if (whole_(kStyText2, v)) {
            form_.in_at = now;
            form_.a0 = form_.b0 = from_rail(form_.kind) ? px_of(tok::rail_toastShift)
                                                        : px_of(tok::rail_noticeY0) - px_of(tok::rail_noticeY1);
            log_info("funeos: style move %s asked %lld at %lld end %lld\n", name, (long long)form_.asked,
                     (long long)now, (long long)form_end(form_));
        } else if (!form_.said && now - form_.asked > kMoveWaitMs) {
            form_.said = true;
            log_info("funeos: style move %s waits %lld for %u %u\n", name, (long long)(now - form_.asked),
                     (unsigned)kStyText2, (unsigned)v);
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
    int a = 0, b = 0;
    form_pose(form_, now, a, b);
    form_.a0 = a;
    form_.b0 = b;
    form_.out_at = now;
    form_.swap = false;
}

int64_t Style::form_land(const FormRun& r) const
{
    bool card = from_rail(r.kind);
    return r.in_at + (card ? ms_of(tok::rail_toastLead) + ms_of(tok::rail_toastIn) : ms_of(tok::rail_noticeIn));
}

int64_t Style::form_out_at(const FormRun& r) const
{
    if (r.out_at >= 0)
        return r.out_at;
    bool card = from_rail(r.kind);
    return std::max(form_land(r), r.hold_from) + (card ? ms_of(tok::rail_toastHold) : ms_of(tok::rail_noticeHold));
}

int64_t Style::form_end(const FormRun& r) const
{
    bool card = from_rail(r.kind);
    int out = card ? ms_of(tok::rail_toastLead) + ms_of(tok::rail_toastOut) : ms_of(tok::rail_noticeOut);
    return form_out_at(r) + out;
}

bool Style::form_up(int64_t now) const
{
    const FormRun& r = form_last();
    return r.kind != Form::None && (r.in_at < 0 || now < form_end(r));
}

bool Style::form_showing(int64_t now) const
{
    const FormRun& r = form_last();
    return r.kind != Form::None && (r.in_at < 0 || now < form_out_at(r));
}

int64_t Style::form_hold_end(int64_t now) const
{
    const FormRun& r = form_last();
    return r.kind == Form::None || r.in_at < 0 || now < form_land(r) ? INT64_MAX : form_out_at(r);
}

int64_t Style::form_wake(int64_t now) const
{
    if (form_.kind == Form::None || form_.in_at < 0)
        return -1;
    int64_t hold = form_out_at(form_), end = form_end(form_);
    return now < hold ? hold : now < end ? end : -1;
}

bool Style::form_at(const Event& e, int64_t now) const
{
    Rect r = form_rect(now);
    Event p = std_event(e);
    int x = p.px_x >> kFxBits, y = p.px_y >> kFxBits;
    return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
}

const Entry& Style::dest() const
{
    if (busy() && stack_.size() > 1 && stack_.back().move == Move::Leaving)
        return stack_[stack_.size() - 2];
    return stack_.back();
}

bool Style::key(int side, const Entry& e)
{
    Side& sd = sides_[side];
    bool hold = e.screen == Screen::Playlist && !lib_.lists && sd.screen == (int)e.screen && sd.item == e.item;
    Lib held;
    if (hold) {
        held = lib_;
        held.lists = sd.lib.lists;
    }
    const Lib& lib = hold ? held : lib_;
    bool page = sd.screen != (int)e.screen || sd.item != e.item || sd.page != e.page;
    if (!page && same_lib(sd.lib, lib))
        return false;
    if (side == front_ && sd.screen >= 0 && (sd.screen != (int)e.screen || sd.key != e.key))
        cancel_touch();
    sd.screen = (int)e.screen;
    sd.item = e.item;
    sd.key = e.key;
    sd.page = e.page;
    sd.lib = lib;
    sd.lines = Boxes{};
    sd.info = sd.ink_row[0] = sd.ink_row[1] = -1;
    sd.artist_albums.clear();
    if (e.screen == Screen::ArtistAlbums && lib_.snap && artist_row(*lib_.snap, lib_.artists.get(), e.item))
        sd.artist_albums = artist_albums(*lib_.snap, lib_.artists.get(), e.item);
    bool empty = (art_list(sd) || text_list(sd)) && list_size(sd) == 0;
    if (page || sd.waits || empty) {
        pos64 was = sd.scroll;
        bool back = sd.waits && !empty;
        sd.waits = empty;
        sd.scroll = empty ? 0 : std::clamp<pos64>(e.scroll, 0, limit_of(sd));
        if (side == front_ && (back || sd.scroll != was))
            drag_.reset();
    }
    sd.track_x = track_title_x(sd);
    Pl& p = pl_[side];
    Pl& l = pl_[pl_of((uint16_t)(kStyL0 + side))];
    bump(p, kScreen);
    bump(l, kScreen);
    sd.win = first_row(sd);
    sd.end = rows_shown(sd);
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
    const Side& other = sides_[1 - side];
    bool listed = other.screen >= 0 && art_list(other);
    int from = listed ? first_row(other) : 0, theirs = listed ? rows_shown(other) : 0, first = first_row(sd);
    Item it;
    for (int r = first, n = rows_shown(sd); r < n; r++) {
        uint32_t album = list_item(sd, r, it) ? it.album : kNone;
        auto taken = [&](int c) {
            for (int k = from; k < theirs; k++)
                if (other.cell[k % kArtSlots] == c)
                    return true;
            for (int k = first; k < r; k++)
                if (sd.cell[k % kArtSlots] == c)
                    return true;
            return false;
        };
        int c = kCellRow;
        while (c < kCellPick && (cells_[c].id != album || cells_[c].track))
            c++;
        for (int k = kCellRow; c == kCellPick && k < kCellPick; k++)
            if (!taken(k))
                c = k;
        sd.cell[r % kArtSlots] = c;
        want(c, album, false);
    }
}

int Style::cell_of(uint32_t song) const
{
    for (int c = kCellRecent; c < kCellRow && song != kNone; c++)
        if (cells_[c].id == song && cells_[c].track)
            return c;
    return -1;
}

void Style::recent_cells()
{
    auto in = [](const Songs& s, uint32_t id) { return std::find(s.begin(), s.end(), id) != s.end(); };
    auto held = [&](uint32_t id) {
        return id != kNone && (in(shown_.home.songs, id) || (rm_.on && !rm_.swapped && in(rm_.to, id)));
    };
    auto place = [&](uint32_t id) {
        for (int c = kCellRecent; c < kCellRow && id != kNone && cell_of(id) < 0; c++)
            if (!held(cells_[c].id))
                want(c, id, true);
    };
    for (uint32_t id : shown_.home.songs)
        place(id);
    for (uint32_t id : rm_.to)
        if (rm_.on && !rm_.swapped)
            place(id);
}

bool Style::shape(const Songs& o, const Songs& n, int& d, int& k, bool& tail)
{
    auto in = [](const Songs& s, uint32_t id) { return std::find(s.begin(), s.end(), id) != s.end(); };
    int m = (int)(std::find(o.begin(), o.end(), kNone) - o.begin());
    int c = (int)(std::find(n.begin(), n.end(), kNone) - n.begin());
    for (d = 0; d <= c; d++) {
        if (d > 0 && in(o, n[d - 1]))
            return false;
        k = -1;
        for (int i = 0; i < m && k < 0; i++)
            if (!in(n, o[i]))
                k = i;
        if (k >= 0 && k + d > kRecentCells - 1)
            k = -1;
        Songs e = no_songs();
        int len = 0;
        for (int q = 0; q < d && len < kRecentCells; q++)
            e[len++] = n[q];
        for (int i = 0; i < m && len < kRecentCells; i++)
            if (i != k)
                e[len++] = o[i];
        tail = false;
        if (e == n)
            return true;
        if (d == 0 && k >= 0 && c == len + 1 && !in(o, n[c - 1]) && std::equal(e.begin(), e.begin() + len, n.begin())) {
            tail = true;
            return true;
        }
    }
    return false;
}

void Style::recent_ask(int64_t now)
{
    auto in = [](const Songs& s, uint32_t id) { return std::find(s.begin(), s.end(), id) != s.end(); };
    rm_ = RecentMove{};
    rm_.on = true;
    rm_.asked = now;
    rm_.from = shown_.home.songs;
    rm_.to = home_.songs;
    rm_.linked = (tm_.to >= 0 && tm_.at < 0) || tm_.next >= 0;
    rm_.label = rm_.from[0] == kNone && rm_.to[0] != kNone;
    int d = 0, k = -1, m = 0, c = 0, all = 0;
    bool tail = false;
    for (uint32_t id : rm_.from)
        m += id != kNone;
    for (uint32_t id : rm_.to) {
        c += id != kNone;
        all += id != kNone && !in(rm_.from, id);
    }
    rm_.fade = !shape(rm_.from, rm_.to, d, k, tail) || m + all > kRecentPool;
    auto item = [&](uint32_t id, int from, int to) {
        rm_.song[rm_.n] = id;
        rm_.place0[rm_.n] = from;
        rm_.place1[rm_.n++] = to;
    };
    for (int q = 0; !rm_.fade && q < d; q++)
        item(rm_.to[q], q - d, q);
    for (int i = 0; !rm_.fade && i < m; i++) {
        int j = (int)(std::find(rm_.to.begin(), rm_.to.begin() + c, rm_.from[i]) - rm_.to.begin());
        if (i == k)
            rm_.shrink = rm_.n;
        item(rm_.from[i], i, i == k ? k : j < c ? j : i + d);
    }
    if (!rm_.fade && tail)
        item(rm_.to[c - 1], c, c - 1);
    rm_.rate = 2 * std::max(1, d);
    if (rm_.fade)
        log_info("funeos: style move recent fade asked %lld linked %d\n", (long long)now, (int)rm_.linked);
    else
        log_info("funeos: style move recent shift d %d k %d tail %d asked %lld linked %d\n", d, k, (int)tail,
                 (long long)now, (int)rm_.linked);
}

bool Style::recent_ready(const Songs& s, int& cell) const
{
    for (uint32_t id : s) {
        if (id == kNone)
            continue;
        cell = cell_of(id);
        if (cell < 0 || !cover_ready(cell, cell + 1, id, true, cell))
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
    int strip = ms_of(tok::rail_stripMs), fade = ms_of(tok::rail_markFade), cell = -1;
    if (rm_.at < 0) {
        bool page = !rm_.label || whole_((uint16_t)(kStyP0 + front_), pl_[front_].ver);
        if (rm_.linked && tm_.at >= 0 && tm_.at >= rm_.asked) {
            rm_.at = tm_.at + ms_of(tok::rail_stripLag);
        } else if (rm_.linked && tm_.to < 0 && tm_.next < 0) {
            recent_end();
            return;
        } else if (!rm_.linked && page && whole_(kStyArt, art_gen_) &&
                   (rm_.fade || recent_ready(rm_.to, cell))) {
            rm_.at = now;
        } else if (!rm_.said && now - rm_.asked > kMoveWaitMs) {
            rm_.said = true;
            log_info("funeos: style move %s waits %lld for cell %d page %d\n", "recent", (long long)(now - rm_.asked),
                     cell, (int)page);
        }
        if (rm_.at < 0)
            return;
        rm_.end = rm_.at + (rm_.fade ? fade : strip);
        seq_++;
        log_info("funeos: style move recent asked %lld at %lld end %lld\n", (long long)rm_.asked, (long long)rm_.at,
                 (long long)rm_.end);
        return;
    }
    if (rm_.fade && !rm_.swapped && now >= rm_.end) {
        bool label = recent_label();
        for (int c = kCellRecent; c < kCellRow; c++)
            if (cells_[c].id != kNone && std::find(rm_.to.begin(), rm_.to.end(), cells_[c].id) != rm_.to.end())
                cells_[c] = Cell{};
        shown_.home.songs = rm_.to;
        rm_.swapped = true;
        rm_.end = -1;
        seq_++;
        if (recent_label() != label && sides_[front_].screen == (int)Screen::Home) {
            shared_gen_++;
            bump(pl_[front_], kScreen);
        }
        if (rm_.to[0] == kNone)
            recent_end();
        return;
    }
    if (rm_.swapped && rm_.in < 0) {
        if (whole_(kStyArt, art_gen_) && recent_ready(rm_.to, cell)) {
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
    bool label = recent_label();
    shown_.home.songs = rm_.to;
    rm_ = RecentMove{};
    if (recent_label() != label && sides_[front_].screen == (int)Screen::Home) {
        shared_gen_++;
        bump(pl_[front_], kScreen);
    }
    if (rest_at_ >= 0)
        rest_at_ = frame_now_;
    seq_++;
    log_info("funeos: style move recent landed at %lld\n", (long long)frame_now_);
}

bool Style::side_whole(int side, uint16_t& id, uint32_t& v) const
{
    const uint16_t ids[] = {(uint16_t)(kStyP0 + side), (uint16_t)(kStyL0 + side), kStyT};
    int n = sides_[side].screen == (int)Screen::Np ? 3 : 2;
    for (int i = 0; i < n; i++) {
        id = ids[i];
        v = pl_[pl_of(id)].ver;
        if (!whole_(id, v))
            return false;
    }
    id = kStyArt;
    v = art_gen_;
    return (move_.kind != Kind::Grow && move_.kind != Kind::Shrink) || whole_(id, v);
}

bool Style::grow_ready(const Now& nw, int& cell) const
{
    if (move_.kind != Kind::Grow)
        return true;
    const Side& sd = sides_[move_.to];
    bool np = move_.cell == kCellNp;
    bool pl = sd.screen == (int)Screen::Playlist && sd.lib.snap && sd.lib.lists &&
              sd.item < sd.lib.lists->lists.size();
    uint32_t id = np                                ? (nw.valid && !nw.phone ? nw.track : kNone)
                  : sd.screen == (int)Screen::Album ? sd.item
                  : pl                              ? list_album(*sd.lib.snap, sd.lib.lists->lists[sd.item])
                                                    : kNone;
    if (np)
        return cover_ready(kCellNp, kCellHero, id, true, cell);
    return cover_ready(kCellAlbum, kCellAlbum + 1, id, false, cell);
}

bool Style::cover_ready(int c0, int c1, uint32_t id, bool track, int& cell) const
{
    if (id == kNone)
        return true;
    for (int c = c0; c < c1; c++) {
        const Cell& cl = cells_[c];
        if (cl.id != id || cl.track != track || cl.card || cl.owed)
            continue;
        cell = c;
        return cl.art || cl.lost || cl.failed || cl.bare || (!art_owed_ && !tiles_.visible_pending());
    }
    return false;
}

bool Style::flight_veiled() const
{
    return sides_[grow_from()].screen == (int)Screen::Home && move_.hit == Hit::Hero;
}

int Style::length(Kind k) const
{
    const Side& sd = sides_[k == Kind::Shrink ? move_.from : move_.to];
    if (k == Kind::Grow || k == Kind::Shrink) {
        Rect b[kNpBoxes];
        int row = -1, lines = 0, rows = 0;
        if (sd.screen == (int)Screen::Np) {
            lines = track_boxes(slots_[line_slot_], true, b, row);
        } else {
            lines = page_boxes(sd, b);
            rows = rows_shown(sd) - first_row(sd);
        }
        int last = px_of(tok::rail_riseFrom) + px_of(tok::rail_riseGap) * std::max(lines - 1, 0);
        if (rows)
            last += px_of(tok::rail_rowRiseLag) + px_of(tok::rail_rowRiseGap) * (rows - 1);
        return std::max(px_of(tok::rail_growMs), last + px_of(tok::rail_riseMs));
    }
    if (k == Kind::Rise || k == Kind::Fall) {
        const Side& ls = sides_[k == Kind::Rise ? move_.to : move_.from];
        int rows = rows_shown(ls) - first_row(ls);
        return ms_of(tok::rail_growMs) + ms_of(tok::rail_rowsGap) * std::max(rows - 1, 0) + ms_of(tok::rail_rowsMs);
    }
    int rows = k == Kind::Bands ? rows_shown(sd) - first_row(sd) : 0;
    return rows ? std::max(bands_ms(), ms_of(tok::rail_rowsFrom) + ms_of(tok::rail_rowsGap) * (rows - 1) +
                                           ms_of(tok::rail_rowsMs))
                : bands_ms();
}

void Style::ask(Kind k, int64_t now)
{
    if (scrub_on_)
        drag_.reset();
    scrub_end(now);
    move_ = PageMove{};
    move_.kind = k;
    move_.asked = now;
    move_.from = front_;
    move_.to = 1 - front_;
    mark_at_ = -1;
    bar_t_ = rest_at_ >= 0 ? now - rest_at_ : -1;
    rest_at_ = -1;
    if (tm_.at >= 0)
        track_land(now);
    if (rm_.on && rm_.frozen < 0)
        rm_.frozen = now;
}

const char* Style::motion_term(int64_t now, bool shown) const
{
    bool form = form_.kind != Form::None && form_.drawn && form_.in_at >= 0 &&
                (now < form_land(form_) || (now >= form_out_at(form_) && now < form_end(form_)));
    if ((running() && now < move_.end) || (tm_.at >= 0 && now < tm_.end) || form || recent_moving(now))
        return "style move";
    if (runs(turn_at_, now, px_of(tok::rail_turnMs)) || runs(veil_at_, now, px_of(tok::rail_veilMs)) ||
        runs(mark_at_, now, px_of(tok::rail_markFade)) || answering(now) || scroll_.moving() ||
        runs(press_out_, now, ms_of(tok::rail_focusOut)))
        return "style answer";
    if (shown && rest_at_ >= 0 && !busy() && idles() && !bar_rests(now))
        return "style idle";
    return nullptr;
}

#if FD_DEVCTL || !defined(FD_ALSA)
std::string Style::state_line(int64_t now) const
{
    static const char* const kScreenName[] = {"home",     "music",      "albums", "artists",      "songs",
                                              "genres",   "folders",    "playlists", "audiobooks", "album",
                                              "np",       "shared",     "artistalbums", "genrealbums", "playlist"};
    static_assert(std::size(kScreenName) == (size_t)Screen::Playlist + 1, "every screen has a name");
    static_assert(std::size(kKindName) == (size_t)Kind::Fall + 1, "every move kind has a name");
    std::string s = "style";
    for (size_t i = 0; i < stack_.size(); i++)
        s += (i ? "," : " ") + std::string(kScreenName[(int)stack_[i].screen]);
    bool settled = !busy() && tm_.to < 0 && !rm_.on && !scroll_.moving() && !answering(now);
    char b[224];
    snprintf(b, sizeof b, " move %s at %lld end %lld track at %lld end %lld answer %d scroll %lld moving %d settled %d",
             kKindName[(int)move_.kind], (long long)move_.at, (long long)move_.end, (long long)tm_.at,
             (long long)tm_.end, (int)answering(now), (long long)scroll_.pos(), (int)scroll_.moving(), (int)settled);
    return s + b;
}
#endif

bool Style::idles() const
{
    Screen top = stack_.back().screen;
    return !held_still_ && (top == Screen::Home || (top == Screen::Np && !shown_.now.valid));
}

void Style::idle_start(int64_t now)
{
    idle_rng_.seed(++idle_rest_);
    idle_.fill(IdleBand{});
    idle_next_ = now;
}

void Style::idle_step(int64_t now)
{
    if (rest_at_ < 0 || idle_next_ < 0)
        return;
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
    if (stack_.size() > 1 && stack_.back().move == Move::Leaving)
        stack_.pop_back();
    for (Entry& e : stack_)
        e.move = Move::Rest;
}

void Style::cut()
{
    scrub_arm_ = scrub_on_ = false;
    scrub_out_ = -1;
    scrub_snap_.reset();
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
}

void Style::land(int64_t now)
{
    if (!busy())
        return;
    if (tm_.at >= 0)
        track_land(now);
    if (running() && move_.kind == Kind::Grow && sides_[move_.to].screen == (int)Screen::Np && veil_to_ > 0 &&
        !flight_veiled()) {
        veil_from_ = 0;
        veil_at_ = now;
    }
    settle();
    home_hold_ = HomeHold{};
    recent_end();
    front_ = move_.to;
    press_row_ = -1;
    scroll_to_front(false);
    sides_[1 - front_] = Side{};
    move_ = PageMove{};
    thaw();
    Side& sd = sides_[front_];
    if (sd.screen >= 0 && sd.shared != shared_gen_) {
        bump(pl_[front_], kScreen);
        bump(pl_[pl_of((uint16_t)(kStyL0 + front_))], kScreen);
        sd.shared = shared_gen_;
    }
    landed_ = true;
    seq_++;
    log_info("funeos: style landed %d at %lld\n", (int)stack_.back().screen, (long long)now);
}

void Style::push_move(Screen s, uint32_t item, int64_t now, Rect from, bool ring, Hit hit)
{
    bool lists = s == Screen::Playlists || s == Screen::Playlist;
    if ((!home_.lists && lists) || (!home_.books && s == Screen::Audiobooks))
        return;
    land(now);
    cover(front_);
    scroll_.stop();
    stack_.push_back({s, item, key_of(s, item), PageId::Hub, false, Move::Entering});
    ask(from.empty() ? Kind::Bands : Kind::Grow, now);
    if (from.empty())
        return;
    bool np = s == Screen::Np;
    move_.src = from;
    move_.hit = hit;
    move_.dst = np ? np_art() : hero_art();
    move_.cell = np ? kCellNp : kCellAlbum;
    move_.ring = ring;
}

void Style::open(Screen s, uint32_t item, int64_t now)
{
    bool ring = false;
    Rect from = s == Screen::Np ? playing_cover(front_, ring) : Rect{};
    push_move(s, item, now, from, ring, sides_[front_].screen == (int)Screen::Home ? Hit::Hero : Hit::None);
}

Rect Style::playing_cover(int side, bool& ring) const
{
    const Side& sd = sides_[side];
    ring = false;
    if (!shown_.now.valid)
        return {};
    if (sd.screen == (int)Screen::Home) {
        Rect a = hero_art(), at = home_drawn(sd, a);
        ring = !(shown_.now.phone && !shown_.now.phone_key) && !cells_[hero_cell_[0]].lost &&
               at.y1 - at.y0 == a.y1 - a.y0;
        return ring ? at : Rect{};
    }
    if (sd.screen == (int)Screen::Album)
        return sd.item == shown_.album ? hero_art() : Rect{};
    if (!art_list(sd) || !sd.rings)
        return {};
    ring = true;
    return row_art(sd, sd.ring_row);
}

void Style::rise(int side, int row)
{
    Rect box, at;
    if (move_.kind != Kind::Bands || move_.from != side || !label_at(side, row, box, at))
        return;
    move_.kind = Kind::Rise;
    move_.layer = (uint16_t)(kStyL0 + side);
    move_.box = box;
    move_.src = at;
}

void Style::fall()
{
    const Side &b = sides_[move_.from], &a = sides_[move_.to];
    Screen s = (Screen)b.screen, under = (Screen)a.screen;
    int row = -1;
    if (under == Screen::Home) {
        for (int i = 0; i < home_rows(); i++)
            if (home_at(i) < (int)std::size(kHomeScreens) && kHomeScreens[home_at(i)] == s)
                row = i;
    } else if (under == Screen::Music) {
        for (int i = 0; i < (int)std::size(kMusicScreens); i++)
            if (kMusicScreens[i] == s)
                row = i;
    } else if (under == Screen::Artists && s == Screen::ArtistAlbums) {
        for (int r = first_row(a), n = rows_shown(a); r < n; r++)
            if (artist_at((uint32_t)r) == b.item)
                row = r;
    } else if (under == Screen::Genres && s == Screen::GenreAlbums) {
        row = (int)b.item;
    } else if (under == Screen::Folders && s == Screen::Folders && a.lib.folders && a.lib.folders->count()) {
        const Folders& f = *a.lib.folders;
        row = (int)(b.item - f.dir(folder_of(f, a.item)).child);
    }
    Rect head = header_box(b), box, at;
    if (row < 0 || head.empty() || !label_at(move_.to, row, box, at))
        return;
    move_.kind = Kind::Fall;
    move_.layer = (uint16_t)(kStyL0 + move_.to);
    move_.box = box;
    move_.src = at;
    move_.dst = head;
    move_.count = count_box(b);
    move_.empty = empty_box(b);
}

void Style::shrink()
{
    const Side &b = sides_[move_.from], &a = sides_[move_.to];
    Screen s = (Screen)a.screen;
    bool np = b.screen == (int)Screen::Np, ring = false;
    const Cell& c = cells_[np ? np_cell_[0] : kCellAlbum];
    if (!c.art || c.lost || (np && shown_.now.phone && !shown_.now.phone_key) ||
        (b.screen == (int)Screen::Album && (c.id != b.item || c.track)))
        return;
    bool pl = a.lib.snap && a.lib.lists && a.item < a.lib.lists->lists.size();
    Rect to;
    Item it;
    if (np && s == Screen::Playlist) {
        if (pl && shown_.album != kNone && list_album(*a.lib.snap, a.lib.lists->lists[a.item]) == shown_.album)
            to = hero_art();
    } else if (np && s == Screen::Songs) {
        for (int r = first_row(a), n = rows_shown(a); shown_.now.valid && to.empty() && r < n; r++)
            if (list_item(a, r, it) && it.track == shown_.now.track)
                to = row_art(a, r);
    } else if (np) {
        to = playing_cover(move_.to, ring);
    } else if (b.screen == (int)Screen::Album && (s == Screen::Albums || s == Screen::Audiobooks ||
                                                  s == Screen::ArtistAlbums || s == Screen::GenreAlbums)) {
        for (int r = first_row(a), n = rows_shown(a); to.empty() && r < n; r++)
            if (list_item(a, r, it) && it.album == b.item) {
                to = row_art(a, r);
                ring = a.rings && a.ring_row == r;
            }
    } else if (b.screen == (int)Screen::Playlist && s == Screen::Playlists && (int)b.item >= first_row(a) &&
               (int)b.item < rows_shown(a)) {
        to = row_art(a, (int)b.item);
    }
    if (to.empty())
        return;
    move_.kind = Kind::Shrink;
    move_.src = to;
    move_.hit = s == Screen::Home ? Hit::Hero : Hit::None;
    move_.dst = np ? np_art() : hero_art();
    move_.cell = np ? kCellNp : kCellAlbum;
    move_.ring = ring;
}

bool Style::play_now(const Side& sd, int row, Now& out) const
{
    const Snapshot* s = sd.lib.snap.get();
    Item it;
    bool home = sd.screen == (int)Screen::Home;
    if (home)
        it.track = play_ask_.item;
    if (!s || (!home && !list_item(sd, row, it)) || it.track >= s->tracks())
        return false;
    const LibTrack& tr = s->track(it.track);
    out = Now{};
    out.valid = out.playing = true;
    out.track = it.track;
    out.album = tr.album < s->albums() ? tr.album : kNone;
    out.title = s->str(tr.title);
    out.artist = s->str(tr.artist);
    if (out.album != kNone)
        out.album_title = s->str(s->album(out.album).title);
    out.dur_ms = tr.dur_ms;
    bool book = (Screen)sd.screen == Screen::Album && s->book_album(sd.item);
    for (int r = row + 1, k = 0, n = home ? 0 : list_size(sd); !book && k < 2 && r < n; r++) {
        if (!list_item(sd, r, it) || it.track >= s->tracks())
            continue;
        if (!k)
            out.next = it.track;
        out.queue[k++] = it.title;
    }
    return true;
}

void Style::open_play(uint32_t id, int64_t now)
{
    const Side& sd = sides_[front_];
    prov_id_ = id;
    int row = (int)play_ask_.row;
    prov_on_ = play_now(sd, row, prov_);
    prov_.at = now;
    prov_from_ = now_.valid ? now_.track : kNone;
    Screen s = (Screen)sd.screen;
    Rect hero = hero_art(), from;
    if (s == Screen::Album)
        from = hero;
    else if (s == Screen::Playlist && prov_on_ && sd.lib.snap && sd.lib.lists && sd.item < sd.lib.lists->lists.size() &&
             prov_.album == list_album(*sd.lib.snap, sd.lib.lists->lists[sd.item]))
        from = hero;
    else if (s == Screen::Songs && row >= first_row(sd) && row < rows_shown(sd))
        from = row_art(sd, row);
    else if (s == Screen::Home) {
        RecentPart parts[kRecentDraws];
        int hits = 0;
        for (int i = 0, n = recent_parts(now, parts); i < n; i++)
            if (parts[i].song == play_ask_.item && hits++ == 0)
                from = parts[i].scale == kOne ? home_drawn(sd, parts[i].at) : Rect{};
        if (hits != 1 || from.x1 - from.x0 != kRecentSide || from.y1 - from.y0 != kRecentSide)
            from = {};
    }
    push_move(Screen::Np, kNone, now, from, false, s == Screen::Home ? Hit::Recent : Hit::None);
    if (s == Screen::Home && sides_[move_.from].screen == (int)Screen::Home) {
        HeroSrc h = hero_src();
        home_hold_ = {h.slot, h.cell, veil(now)};
    }
}

std::vector<PageId> Style::leave(int64_t now)
{
    if (busy() && stack_.back().move == Move::Leaving)
        return {};
    land(now);
    if (stack_.size() < 2)
        return {};
    Entry& top = stack_.back();
    top.move = Move::Leaving;
    ask(Kind::Back, now);
    if (!top.shared)
        return {};
    return {top.page};
}

int Style::rest_ids(uint16_t* out) const
{
    if (!on())
        return 0;
    out[0] = (uint16_t)(kStyP0 + front_);
    out[1] = (uint16_t)(kStyL0 + front_);
    out[2] = kStyT;
    out[3] = kStyText2;
    return 4;
}

int Style::move_ids(uint16_t* out) const
{
    if (!on())
        return 0;
    int n = 0;
    if (busy()) {
        out[n++] = (uint16_t)(kStyP0 + move_.to);
        out[n++] = (uint16_t)(kStyL0 + move_.to);
    }
    if ((busy() && (move_.kind == Kind::Grow || move_.kind == Kind::Shrink)) || tm_.to >= 0)
        out[n++] = kStyArt;
    return n;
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

std::vector<PageId> Style::drop_from(size_t at)
{
    std::vector<PageId> out;
    for (size_t i = at; i < stack_.size(); i++)
        if (stack_[i].shared)
            out.push_back(stack_[i].page);
    stack_.erase(stack_.begin() + (long)at, stack_.end());
    return out;
}

std::vector<PageId> Style::home()
{
    bool was = busy();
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
    land(now);
    if (stack_.size() < 2)
        return {};
    log_info("funeos: style up home from depth %d at %lld\n", depth(), (long long)now);
    std::vector<PageId> out;
    for (size_t i = 1; i + 1 < stack_.size(); i++)
        if (stack_[i].shared)
            out.push_back(stack_[i].page);
    stack_.erase(stack_.begin() + 1, stack_.end() - 1);
    std::vector<PageId> top = leave(now);
    out.insert(out.end(), top.begin(), top.end());
    return out;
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
    size_t at = (size_t)depth_of(id);
    if (at == stack_.size() || stack_[at].move == Move::Leaving)
        return {};
    bool shown = &stack_[at] == &dest();
    if (shown)
        settle();
    stack_.erase(stack_.begin() + (long)at);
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
    if (now < 0) {
        settle();
        cover(front_);
        cancel_touch();
        stack_.push_back({Screen::Shared, kNone, 0, id, true});
        cut();
        return;
    }
    land(now);
    cover(front_);
    cancel_touch();
    stack_.push_back({Screen::Shared, kNone, 0, id, true, Move::Entering});
    ask(Kind::Bands, now);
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
    const Snapshot* sn = lib_.snap.get();
    if (!sn)
        return 0;
    switch (s) {
    case Screen::Album:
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

uint32_t Style::item_of(Screen s, uint64_t key) const
{
    const Snapshot* sn = lib_.snap.get();
    switch (s) {
    case Screen::Album:
        for (uint32_t i = 0; i < sn->albums(); i++)
            if (album_key(*sn, i) == key)
                return i;
        return kNone;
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
        if (at == kNone && i + 1 == stack_.size() && drawn_ && primed_) {
            e.move = Move::Leaving;
            ask(Kind::Back, now);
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
           s == Screen::ArtistAlbums || s == Screen::GenreAlbums;
}

bool Style::art_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return sd.screen >= 0 && (s == Screen::Albums || s == Screen::Artists || s == Screen::Songs ||
                              s == Screen::Playlists || s == Screen::Audiobooks || s == Screen::ArtistAlbums ||
                              s == Screen::GenreAlbums);
}

bool Style::text_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return sd.screen >= 0 && (s == Screen::Music || s == Screen::Genres || s == Screen::Folders ||
                              s == Screen::Album || s == Screen::Playlist);
}

int Style::row_top(const Side& sd, int row) const
{
    if (art_list(sd))
        return px_of(tok::rail_artTop) + row * px_of(tok::rail_artPitch);
    if ((Screen)sd.screen == Screen::Album || (Screen)sd.screen == Screen::Playlist)
        return px_of(tok::rail_trackTop) + row * px_of(tok::rail_trackPitch);
    return px_of(tok::rail_textTop) + row * px_of(tok::rail_textPitch);
}

int Style::rows_shown(const Side& sd) const
{
    int top = row_top(sd, 0), pitch = row_top(sd, 1) - top, span = kScreen.y1 + px64(sd.scroll) - top;
    return std::min(list_size(sd), span > 0 ? (span + pitch - 1) / pitch : 0);
}

pos64 Style::limit_of(const Side& sd) const
{
    pos64 over = 0;
    if (sd.screen == (int)Screen::Home)
        over = home_end() - px_of(tok::rail_statusH);
    else if (art_list(sd) || text_list(sd))
        over = std::max(0, row_top(sd, list_size(sd)) - kScreen.y1);
    return (over << kFxBits) * kOne / ppu();
}

void Style::scroll_to_front(bool keep)
{
    Side& sd = sides_[front_];
    pos64 lim = limit_of(sd), live = scroll_.pos();
    if (!keep)
        scroll_.stop();
    scroll_.set_limit(lim);
    pos64 deep = std_u(tok::motion_overscrollCapList), off = scroll_.pos();
    keep = keep && (off == live || scroll_.flinging()) && off >= -deep && off <= lim + deep;
    pos64 at = keep && scroll_.returning() ? scroll_.pos() : std::clamp<pos64>(sd.scroll, 0, lim);
    if (at != sd.scroll) {
        sd.scroll = at;
        bump(pl_[pl_of((uint16_t)(kStyL0 + front_))], kScreen);
        sd.win = first_row(sd);
        sd.end = rows_shown(sd);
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
    press_row_ = -1;
}

int Style::first_row(const Side& sd) const
{
    int pitch = row_top(sd, 1) - list_top(sd);
    return std::clamp(px64(sd.scroll) / pitch, 0, list_size(sd));
}

int Style::list_size(const Side& sd) const
{
    if ((Screen)sd.screen == Screen::ArtistAlbums)
        return (int)sd.artist_albums.size();
    return art_list(sd) || text_list(sd) ? entries(sd.lib, (Screen)sd.screen, sd.item) : 0;
}

std::string Style::album_info(const LibAlbum& al)
{
    std::string info = count_label(al.count, "song", "songs");
    return al.year ? std::to_string(al.year) + ", " + info : info;
}

bool Style::list_item(const Side& sd, int row, Item& out) const
{
    out = Item{};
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
        if (kMusicScreens[i] != Screen::Folders)
            out.value = std::to_string(entries(l, kMusicScreens[i], kNone));
        break;
    case Screen::Albums: {
        uint32_t a = s->album_order(i);
        out.title = s->str(s->album(a).title);
        out.sub = s->str(s->album(a).artist);
        out.album = a;
        break;
    }
    case Screen::Artists: {
        uint32_t v = l.artists ? l.artists->rows[i] : s->artist_order(i);
        std::vector<uint32_t> albums = artist_albums(*s, l.artists.get(), v);
        out.title = artist_name(*s, v);
        out.sub = count_label((uint32_t)albums.size(), "album", "albums");
        out.album = albums.empty() ? kNone : albums[0];
        break;
    }
    case Screen::Songs: {
        uint32_t t = s->song_order(i);
        const LibTrack& tr = s->track(t);
        out.title = s->str(tr.title);
        out.sub = s->str(tr.artist);
        out.album = tr.album < s->albums() ? tr.album : kNone;
        out.track = t;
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
        out.sub = count_label((uint32_t)p.tracks.size(), "song", "songs");
        out.album = list_album(*s, p);
        break;
    }
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums: {
        bool artist = (Screen)sd.screen == Screen::ArtistAlbums;
        uint32_t a = artist ? sd.artist_albums[i] : l.genres->albums[sd.item][i];
        const LibAlbum& al = s->album(a);
        out.title = s->str(al.title);
        out.sub = artist ? album_info(al) : s->str(al.artist);
        out.album = a;
        break;
    }
    case Screen::Playlist: {
        uint32_t t = l.lists->lists[sd.item].tracks[i];
        if (t >= s->tracks())
            return false;
        track_row(t, i + 1);
        break;
    }
    case Screen::Audiobooks: {
        uint32_t a = s->album_order(s->music_albums() + i);
        const LibAlbum& al = s->album(a);
        out.title = s->str(al.title);
        out.sub = al.count ? s->str(s->track(s->album_track(al.first)).artist) : "";
        out.album = a;
        break;
    }
    case Screen::Album: {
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
    case Screen::ArtistAlbums:
        if (!l.snap || !artist_row(*l.snap, l.artists.get(), sd.item))
            return false;
        word = artist_name(*l.snap, sd.item);
        break;
    case Screen::GenreAlbums:
        if (!l.snap || !l.genres || sd.item >= l.genres->rows.size())
            return false;
        word = l.snap->str(l.genres->rows[sd.item].name);
        break;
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
    if (shown_.album == kNone || (s != Screen::Albums && s != Screen::Audiobooks && s != Screen::ArtistAlbums &&
                                  s != Screen::GenreAlbums))
        return;
    Item it;
    for (int r = first_row(sd), n = rows_shown(sd); r < n; r++) {
        if (!list_item(sd, r, it) || it.album != shown_.album)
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
    if (stack_.size() < 2 || (stack_.back().shared && !bands_))
        return false;
    return edge_band(e.x) != Gesture::Edge::None || low_band(e.y);
}

Band Style::band() const
{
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
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        down_x_ = e.x;
        down_y_ = band_y_ = e.y;
        edge_.reset();
        drag_.reset();
        press_row_ = -1;
        tap_ok_ = true;
        band_low_ = false;
        form_down_ = form_at(e, now) ? form_.kind : Form::None;
        if (edge_down(e)) {
            band_low_ = low_band(e.y);
            edge_.arm(e.x, e.y, edge_band(e.x), band_low_, false, e.ms);
        }
        const Side& sd = sides_[front_];
        scrub_on_ = false;
        scrub_arm_ = !busy() && edge_band(e.x) == Gesture::Edge::Right && scrub_list(sd);
        if (!busy() && scrolls(sd)) {
            if (!band_low_)
                drag_.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
            vel_.clear();
            tap_ok_ = !scroll_.grab(e.ms);
            Event p = std_event(e);
            Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
            if (tap_ok_ && form_down_ == Form::None && (t.hit == Hit::Row || t.hit == Hit::Item)) {
                press_row_ = t.n;
                press_out_ = -1;
                seq_++;
            }
        }
        return Act::None;
    }
    if (e.kind == Ev::TouchMove && edge_.state() != Gesture::State::Idle) {
        edge_.move(e.x, e.y, e.ms);
        band_y_ = e.y;
        if (band_low_ && edge_.state() != Gesture::State::Pending && press_row_ >= 0 && press_out_ < 0) {
            press_row_ = -1;
            seq_++;
        }
    }
    if (e.kind == Ev::TouchMove && drag_.state() != Gesture::State::Idle) {
        bool was = drag_.state() == Gesture::State::Vertical;
        drag_.move(e.x, e.y, e.ms);
        Gesture::State st = drag_.state();
        if (st != Gesture::State::Pending && press_row_ >= 0 && press_out_ < 0) {
            press_row_ = -1;
            seq_++;
        }
        if (st == Gesture::State::Vertical && scrub_arm_ && !scrub_on_ && !busy())
            scrub_start(sides_[front_], now);
        if (st == Gesture::State::Vertical && scrub_on_ && !busy()) {
            scrub_move(e.y, now);
        } else if (st == Gesture::State::Vertical && scrolls(sides_[front_])) {
            if (!was)
                scroll_.begin(e.y, e.ms);
            tap_ok_ = false;
            scroll_.drag(e.y, e.ms);
            vel_.add(e.ms, e.y);
            seq_++;
        }
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    bool dragged = drag_.state() == Gesture::State::Vertical, scrubbed = scrub_on_;
    drag_.reset();
    scrub_end(now);
    if (dragged && !scrubbed && scrolls(sides_[front_]))
        scroll_.release(now, vel_);
    if (press_row_ >= 0 && press_out_ < 0)
        press_out_ = now;
    Gesture::Edge armed = edge_.edge();
    Swipe sw = edge_.state() != Gesture::State::Idle ? edge_.up(e.x, e.y, e.ms, e.bare_lift) : Swipe::None;
    bool low = std::exchange(band_low_, false);
    edge_.reset();
    bool back =
        (armed == Gesture::Edge::Left && sw == Swipe::Right) || (armed == Gesture::Edge::Right && sw == Swipe::Left);
    bool tap = down_ && tap_ok_ && !dragged && touch_tap(down_x_, down_y_, e.x, e.y);
    down_ = false;
    if (back) {
        left_ = leave(now);
        return Act::Left;
    }
    if (low && sw == Swipe::Up)
        return Act::Home;
    if (!tap)
        return Act::None;
    if (form_down_ != Form::None) {
        if (std::exchange(form_down_, Form::None) == Form::Card)
            open(Screen::Np, kNone, now);
        return Act::None;
    }
    Event p = std_event(e);
    Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
    int tapped = front_;
    const Side& sd = sides_[front_];
    Screen s = (Screen)sd.screen;
    switch (t.hit) {
    case Hit::Hero:
        open(Screen::Np, kNone, now);
        return Act::None;
    case Hit::Item: {
        int at = home_at(t.n);
        if (at < (int)std::size(kHomeScreens)) {
            open(kHomeScreens[at], kNone, now);
            rise(tapped, t.n);
        }
        return at == (int)std::size(kHomeScreens) ? Act::Settings : Act::None;
    }
    case Hit::Recent:
        play_ask_ = {Screen::Home, t.song, (uint32_t)t.n};
        return Act::Play;
    case Hit::Header:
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
        open(kMusicScreens[t.n], kNone, now);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Albums:
    case Screen::Audiobooks:
    case Screen::ArtistAlbums:
    case Screen::GenreAlbums:
        if (it.album != kNone)
            push_move(Screen::Album, it.album, now, cover, sd.rings && sd.ring_row == t.n);
        return Act::None;
    case Screen::Artists:
        open(Screen::ArtistAlbums, artist_at((uint32_t)t.n), now);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Genres:
        open(Screen::GenreAlbums, (uint32_t)t.n, now);
        rise(tapped, t.n);
        return Act::None;
    case Screen::Playlists:
        push_move(Screen::Playlist, (uint32_t)t.n, now, cover, false);
        return Act::None;
    case Screen::Folders:
        if (!it.tracked) {
            const Folders& f = *sd.lib.folders;
            open(Screen::Folders, f.dir(folder_of(f, sd.item)).child + (uint32_t)t.n, now);
            rise(tapped, t.n);
            return Act::None;
        }
        break;
    case Screen::Album:
    case Screen::Playlist:
    case Screen::Songs:
        break;
    default:
        return Act::None;
    }
    play_ask_ = {s, sd.item, (uint32_t)t.n};
    return Act::Play;
}

void Style::write_marks()
{
    Surface s = mark_.surface();
    for (int i = 0; i < kMarks; i++) {
        Coverage cv;
        if (i == kMarkPlay)
            path_coverage(kPlayInkCentred, true, kMarkSide, cv, kGlyphScale);
        else
            glyph_coverage(i == kMarkPrev ? "previous" : i == kMarkNext ? "next" : "pause", kMarkSide, cv, kGlyphScale);
        Rect r = mark_rect(i);
        for (int y = 0; y < cv.h; y++)
            for (int x = 0; x < cv.w; x++)
                s.at(r.x0 + x, r.y0 + y) = LiveF::pack((uint32_t)cv.rot[cv.index(x, y)] << 8);
    }
    mark_gen_++;
    seq_++;
}

void Style::write_digits()
{
    TextStyle st{Weight::StyleBold, px_of(tok::rail_volNumber)};
    int base = (kMarkH + fonts_.ascent(st.px) - fonts_.descent(st.px)) / 2;
    uint32_t epoch = fonts_.owed_epoch(), deferred = fonts_.deferrals();
    bool ok = true;
    Buffer scratch(kDigitW, kMarkH);
    Surface m = mark_.surface();
    for (int d = 0; d < kDigitCells; d++) {
        Canvas c(scratch.surface());
        c.fill({0, 0, kDigitW, kMarkH}, 0);
        const char t[2] = {(char)('0' + d), 0};
        digit_w64_[d] = fonts_.width64(st, t);
        ok = fonts_.draw(c, st, t, (kDigitW * 64 - digit_w64_[d]) / 2, base, 0xffffff, 256) && ok;
        Surface s = scratch.surface();
        Rect r = digit_rect(d);
        for (int y = 0; y < kMarkH; y++)
            for (int x = 0; x < kDigitW; x++)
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
    log_info("funeos: style marks digits written\n");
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

bool Style::scrub_list(const Side& sd) const
{
    Screen s = (Screen)sd.screen;
    return (s == Screen::Songs || s == Screen::Albums) && sd.lib.snap && limit_of(sd) > 0;
}

void Style::scrub_start(const Side& sd, int64_t now)
{
    const Snapshot* s = sd.lib.snap.get();
    int rows = list_size(sd), n = 0;
    bool songs = (Screen)sd.screen == Screen::Songs;
    for (int i = 0; i < rows && n < kSectionCount; i++) {
        uint32_t at = (uint32_t)i;
        uint8_t k = songs ? s->track(s->song_order(at)).section : s->album(s->album_order(at)).section;
        if (k >= kSectionCount || (n > 0 && scrub_sec_[(size_t)n - 1] == k))
            continue;
        scrub_sec_[(size_t)n] = k;
        scrub_row_[(size_t)n] = i;
        n++;
    }
    scrub_n_ = n;
    scrub_at_ = -1;
    scrub_side_ = front_;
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
    scroll_.stop();
    press_row_ = -1;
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
        return;
    }
    int i = std::clamp((py - scrub_top_) * scrub_n_ / h, 0, scrub_n_ - 1);
    if (i == scrub_at_)
        return;
    scrub_at_ = i;
    int px = row_top(sd, scrub_row_[(size_t)i]) - list_top(sd);
    scroll_.stop();
    scroll_.set(std::clamp<pos64>(((pos64)px << kFxBits) * kOne / ppu(), 0, scroll_.limit()));
    seq_++;
    log_info("funeos: style scrub %s row %d\n", section_letter(scrub_sec_[(size_t)i]), scrub_row_[(size_t)i]);
}

void Style::scrub_end(int64_t now)
{
    scrub_arm_ = false;
    scrub_snap_.reset();
    if (!std::exchange(scrub_on_, false))
        return;
    scrub_out_ = now;
    seq_++;
}

void Style::want(int cell, uint32_t id, bool track, uint64_t key)
{
    Cell& cl = cells_[cell];
    if (cl.id == id && cl.track == track && cl.key == key && !cl.card)
        return;
    cl = Cell{id, key, track, true, false};
    art_owed_ = true;
}

void Style::want_card(int cell)
{
    Cell& cl = cells_[cell];
    if (cl.card)
        return;
    cl = Cell{};
    cl.owed = cl.card = true;
    art_owed_ = true;
}

void Style::cell_roles(int base, int* map, const uint32_t* ids, bool phone, uint64_t key, bool card, int from)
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
    for (int j = 0; j < 3; j++)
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
    tm_.prev = !is.valid || (was.valid && is.track == was.prev);
    tm_.said = false;
}

void Style::track_land(int64_t now)
{
    if (tm_.at >= 0)
        log_info("funeos: style move track landed at %lld\n", (long long)now);
    int next = tm_.next;
    if (tm_.to >= 0)
        line_slot_ = tm_.to;
    tm_ = TrackMove{};
    if (next < 0)
        return;
    const Now &was = slots_[line_slot_].now, &is = slots_[next].now;
    if (is.valid != was.valid || (is.valid && is.track != was.track))
        track_ask(next, now);
}

void Style::write_cells()
{
    if (!art_owed_)
        return;
    art_owed_ = false;
    Canvas c(art_.surface());
    Rect parts[DamageLog::kParts];
    int n = 0;
    auto step = [&] {
        art_log_.add(art_gen_, art_gen_ + 1, parts, n);
        art_gen_++;
        seq_++;
        n = 0;
    };
    for (int i = 0; i < kCells; i++) {
        Cell& cl = cells_[i];
        std::shared_ptr<const Image> full = cl.full         ? nullptr
                                            : cl.card       ? tiles_.card_slot()
                                            : i < kCellHero ? tiles_.cover_slot(cl.id)
                                                            : nullptr;
        if ((cl.art && !full) || (!cl.owed && cl.id == kNone && !full))
            continue;
        int thumb = i < kCellHero                    ? std_px(kNpArt)
                    : i >= kCellRow && i < kCellPick ? std_px(kGridTile)
                                                     : std_px(tok::tileL);
        const Image* img = full             ? full.get()
                           : cl.key         ? now_.phone_art
                           : cl.id == kNone ? nullptr
                           : cl.track       ? tiles_.track(cl.id, thumb)
                                            : tiles_.get(cl.id, thumb);
        if (!img && !cl.owed)
            continue;
        Rect r = cell_rect(i);
        c.set_clip(r);
        c.fill(r, roles_->card);
        if (img)
            c.blit_bilinear(*img, Rect64{r.x0 * 64, r.y0 * 64, r.x1 * 64, r.y1 * 64}, 256);
        cl.owed = false;
        cl.art = img != nullptr;
        cl.full = cl.full || full != nullptr;
        parts[n++] = r;
        if (n == DamageLog::kParts)
            step();
    }
    if (n)
        step();
}

bool Style::StyleSrc::layer(uint16_t id, LayerRef& r) const
{
    if (!st->on() || (id != kStyArt && id != kStyMark))
        return false;
    bool art = id == kStyArt;
    r.s = art ? st->art_.surface() : st->mark_.surface();
    r.mask = nullptr;
    r.fmt = art ? LayerFmt::Opaque : LayerFmt::Cover;
    r.bind = art ? LayerBind::Live : LayerBind::Still;
    r.gen = art ? st->art_gen_ : st->mark_gen_;
    r.keyed = false;
    return true;
}

bool Style::StyleSrc::extent(uint16_t id, PaintedExt& e) const
{
    if (!st->painted(id))
        return false;
    e.r = extent_rect(id);
    e.version = st->pl_[pl_of(id)].ver;
    e.bind = PaintedBind::Twin;
    e.opaque = id == kStyP0 || id == kStyP1;
    e.overlap = id == kStyL0 || id == kStyL1;
    return true;
}

bool Style::StyleSrc::rects(uint16_t id, const Rect*& out, int& n) const
{
    bool run = st->running(), from = id == kStyRingFrom || id == kStyHairFrom;
    if (!st->on() || (from && !run))
        return false;
    const Side& sd = st->sides_[from ? st->move_.from : run ? st->move_.to : st->front_];
    if ((id == kStyRing || id == kStyRingFrom) && sd.rings) {
        out = sd.ring;
        n = sd.rings;
        return true;
    }
    if ((id == kStyHair || id == kStyHairFrom) && sd.hairs) {
        out = sd.hair;
        n = sd.hairs;
        return true;
    }
    return false;
}

bool Style::StyleSrc::damage(uint16_t id, uint32_t v0, uint32_t v1, Rect& r) const
{
    if (id == kStyArt)
        return st->on() && st->art_log_.span(v0, v1, r);
    return st->painted(id) && st->pl_[pl_of(id)].log.span(v0, v1, r);
}

int Style::StyleSrc::damage_bands(uint16_t id, uint32_t v0, uint32_t v1, Rect* out, int cap) const
{
    if (id == kStyArt)
        return st->on() ? st->art_log_.bands(v0, v1, out, cap) : -1;
    return st->painted(id) ? st->pl_[pl_of(id)].log.bands(v0, v1, out, cap) : -1;
}

Painted Style::StyleSrc::content(uint16_t id, uint32_t v, Canvas& c, int ox, int oy, int a) const
{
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
    } else if (id == kStyT)
        st->paint_np(o);
    else if (id == kStyL0 || id == kStyL1)
        st->paint_rows(o, st->sides_[side_of(id)]);
    else
        st->paint_page(o, st->sides_[side_of(id)]);
    bool owed = f.owed_epoch() != epoch || f.fallback_misses() != misses || f.deferrals() != deferred;
    if (owed)
        st->pl_owed_ |= 1u << pl_of(id);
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

void Style::fit(const TextStyle& st, const std::string& s, int w64, size_t lines, std::vector<std::string>& out) const
{
    out.clear();
    if (s.empty() || !lines)
        return;
    std::shared_ptr<const TextLayout> l = fonts_.layout(st, s, Dir::Auto);
    std::string probe;
    auto width = [&](size_t b, size_t e) {
        probe.assign(s, b, e - b);
        return fonts_.width64(st, probe.c_str());
    };
    auto step = [&](size_t p, size_t end) { return cluster_next(*l, p, end); };
    std::vector<std::pair<size_t, size_t>> rows;
    wrap_ranges(rows, s, w64, lines + 1, width, step);
    size_t split = 0;
    bool unbroken = s.find_first_of(kBreaks) == std::string::npos && s.find(kWideSpace) == std::string::npos;
    int total = lines >= 2 && rows.size() >= 2 && unbroken ? width(0, s.size()) : 0;
    if (total && total <= 2 * w64) {
        auto script = [](uint32_t c, uint8_t was) {
            if (in_set(kFollows, c))
                return was;
            for (const ScriptRange& r : kFitScripts)
                if (c >= r.lo && c <= r.hi)
                    return r.script;
            return (uint8_t)script_of(c);
        };
        const char* end = s.data() + s.size();
        const char* q = s.data();
        uint32_t prev = utf8_next(q, end);
        uint8_t was = script(prev, kOther);
        size_t half = 0;
        int split_d = 0, half_d = 0;
        for (size_t p = step(0, s.size()); p < s.size(); p = step(p, s.size())) {
            q = s.data() + p;
            uint32_t c = utf8_next(q, end);
            uint8_t k = script(c, was);
            int left = width(0, p), d = std::max(2 * left - total, total - 2 * left);
            if (left <= w64 && width(p, s.size()) <= w64 && !sticks(c) && !in_set(kNoLineStart, c) && !opens(prev) &&
                !in_set(kNoLineEnd, prev)) {
                if (!half || d < half_d) {
                    half = p;
                    half_d = d;
                }
                if (k != was && (!split || d < split_d)) {
                    split = p;
                    split_d = d;
                }
            }
            was = k;
            prev = c;
        }
        split = split ? split : half;
    }
    if (split) {
        rows.assign({{0, split}, {split, s.size()}});
    } else if (rows.size() == 2 && lines >= 2) {
        int lo = w64 / 2, hi = w64;
        std::vector<std::pair<size_t, size_t>> probe_rows;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            wrap_ranges(probe_rows, s, mid, 3, width, step);
            if (probe_rows.size() <= 2)
                hi = mid;
            else
                lo = mid + 1;
        }
        wrap_ranges(rows, s, hi, 3, width, step);
    }
    if (rows.size() <= lines) {
        for (const std::pair<size_t, size_t>& r : rows)
            out.push_back(s.substr(r.first, r.second - r.first));
        return;
    }
    for (size_t i = 0; i + 1 < lines; i++)
        out.push_back(s.substr(rows[i].first, rows[i].second - rows[i].first));
    size_t b = rows[lines - 1].first, cut = b;
    int room = w64 - fonts_.width64(st, kEllipsis);
    for (size_t p = b; p < s.size();) {
        size_t q = step(p, s.size());
        if (width(b, q) > room)
            break;
        cut = q;
        p = q;
    }
    while (cut > b && s[cut - 1] == ' ')
        cut--;
    out.push_back(s.substr(b, cut - b) + kEllipsis);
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

}
