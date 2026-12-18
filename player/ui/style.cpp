#include "style.h"

#include <algorithm>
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
constexpr Screen kHomeScreens[] = {Screen::Music, Screen::Playlists, Screen::Audiobooks};
constexpr PageId kSharedPages[] = {PageId::Bt, PageId::CompanionPair, PageId::Wifi, PageId::SvcLogin, PageId::UsbDac,
                                   PageId::Web, PageId::Settings, PageId::Service, PageId::SvcArtist, PageId::SvcAlbum};
constexpr const char* kKindName[] = {"none", "bands", "back", "grow", "shrink"};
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
    std::fill(std::begin(slots_), std::end(slots_), Slot{});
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
        digits_ = false;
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
    if (!digits_)
        write_digits();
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
        refind();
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
    if (shown_.home.music != home_.music || (shown_.home.recent[0] != kNone) != (home_.recent[0] != kNone)) {
        shared_gen_++;
        bump(page, kScreen);
    }
    shown_.home = home_;
    bool lines = !same_lines(shown_.now, nw);
    bool name = shown_.now.phone != nw.phone || shown_.now.phone_key != nw.phone_key ||
                shown_.now.phone_name != nw.phone_name;
    if (lines || name || shown_.now.queue[0] != nw.queue[0] || shown_.now.queue[1] != nw.queue[1]) {
        shown_.now = nw;
        slots_[newest()].now = nw;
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
            int span = art ? kArtSlots : kTextSlots, back = art ? 3 : 6;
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
    }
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
        if (whole && cover_ready(on_np ? kCellNp : kCellHero, on_np ? kCellHero : kCellAlbum,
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
    if (!cn.phone && hero_card && !cells_[hero_cell_[0]].card)
        tiles_.cover_unfail();
    cell_roles(kCellHero, hero_cell_, ids, cn.phone, cn.phone_key, hero_card, tm_.to >= 0 ? tm_.hero_from : -1);
    if (shows(Screen::Np))
        cell_roles(kCellNp, np_cell_, ids, cn.phone, cn.phone_key, card, tm_.to >= 0 ? tm_.np_from : -1);
    for (int i = 0; i < kRecentCells; i++)
        want(kCellRecent + i, home_.recent[i], false);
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
            whole = side_whole(move_.to, id, v);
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
    return sides_[grow_from()].screen == (int)Screen::Home &&
           same_rect(move_.src, hero_art());
}

int Style::length(Kind k) const
{
    const Side& sd = sides_[k == Kind::Shrink ? move_.from : move_.to];
    if (k == Kind::Grow || k == Kind::Shrink) {
        Rect b[kNpBoxes];
        int row = -1, lines = 0, rows = 0;
        if (sd.screen == (int)Screen::Np) {
            lines = np_boxes(slots_[line_slot_], b, row);
        } else {
            std::string title, artist, third;
            lines = album_text(sd, title, artist, third) ? hero_boxes(title, artist, third, true, b) : 0;
            rows = rows_shown(sd);
        }
        int last = px_of(tok::rail_riseFrom) + px_of(tok::rail_riseGap) * std::max(lines - 1, 0);
        if (rows)
            last += px_of(tok::rail_rowRiseLag) + px_of(tok::rail_rowRiseGap) * (rows - 1);
        return std::max(px_of(tok::rail_growMs), last + px_of(tok::rail_riseMs));
    }
    int gap = ms_of(tok::rail_bandGap), bands = 3 * gap + ms_of(tok::rail_bandLead) + ms_of(tok::rail_bandMs);
    int rows = k == Kind::Bands ? rows_shown(sd) : 0;
    return rows ? std::max(bands, ms_of(tok::rail_rowsFrom) + ms_of(tok::rail_rowsGap) * (rows - 1) +
                                      ms_of(tok::rail_rowsMs))
                : bands;
}

void Style::ask(Kind k, int64_t now)
{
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
}

const char* Style::motion_term(int64_t now, bool shown) const
{
    if ((running() && now < move_.end) || (tm_.at >= 0 && now < tm_.end))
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
    std::string s = "style";
    for (size_t i = 0; i < stack_.size(); i++)
        s += (i ? "," : " ") + std::string(kScreenName[(int)stack_[i].screen]);
    bool settled = !busy() && tm_.to < 0 && !scroll_.moving() && !answering(now);
    char b[224];
    snprintf(b, sizeof b, " move %s at %lld end %lld track at %lld end %lld answer %d scroll %lld moving %d settled %d",
             kKindName[(int)move_.kind], (long long)move_.at, (long long)move_.end, (long long)tm_.at,
             (long long)tm_.end, (int)answering(now), (long long)scroll_.pos(), (int)scroll_.moving(), (int)settled);
    return s + b;
}

const std::vector<MotionCase>& Style::motion_cases()
{
    constexpr MotionAct kEdge = MotionAct::Edge, kKey = MotionAct::Key;
    constexpr const char *kHome = "home", *kMusic = "home,music", *kAlbums = "home,music,albums",
                         *kAlbum = "home,music,albums,album", *kNp = "home,np", *kAlbumsNp = "home,music,albums,np",
                         *kSongs = "home,music,songs", *kSongsNp = "home,music,songs,np", *kLists = "home,playlists",
                         *kList = "home,playlists,playlist";
    static const std::vector<MotionCase> cases = {
        {"rest", 1000, {Screen::Home, 0, kHome}, {}},
        {"nav", 8600, {Screen::Home, 0, kHome},
         {{600, {Hit::Item, 0}, kMusic},
          {1800, {Hit::Row, 0}, kAlbums},
          {3100, {Hit::Row, 1}, kAlbum},
          {4700, {}, kAlbums, kEdge},
          {6400, {}, kMusic, kEdge},
          {7600, {Hit::Header, 0}, kHome}}},
        {"homenp", 3000, {Screen::Home, 1, kHome, true}, {{600, {Hit::Hero, 0}, kNp}, {1800, {}, kHome, kEdge}}},
        {"idle", 9000, {Screen::Home, 0, kHome}, {}},
        {"fling", 4200, {Screen::Albums, 0, kAlbums},
         {{600, {}, "", MotionAct::Fling}, {2712, {}, kAlbum, MotionAct::Stop}}},
        {"bar", 10300, {Screen::Home, 0, kHome, false, false, false, true},
         {{4200, {Hit::Item, 0}, kMusic}, {5400, {Hit::Header, 0}, kHome}, {9200, {Hit::Recent, 0}, "home,album"}}},
        {"album", 6910, {Screen::Albums, 0, kAlbums},
         {{600, {Hit::Row, 1}, kAlbum},
          {2200, {Hit::Row, 1}, "home,music,albums,album,np"},
          {3800, {}, kAlbum, kEdge},
          {5410, {Hit::Header, 0}, kAlbums}}},
        {"keys", 18260, {Screen::Albums, 1, kAlbums, false, true},
         {{0, {}, kAlbumsNp, kKey, Ev::PlayDouble},
          {1800, {}, kAlbumsNp, kKey, Ev::Next},
          {3300, {}, kAlbumsNp, kKey, Ev::Next},
          {4600, {}, kAlbumsNp, kKey, Ev::Prev},
          {5900, {}, kAlbumsNp, kKey, Ev::Play},
          {7100, {}, kAlbumsNp, kKey, Ev::Play},
          {8300, {}, kAlbums, kKey, Ev::PlayDouble},
          {9510, {}, kAlbums, kKey, Ev::Next},
          {12310, {Hit::Header, 0}, kMusic},
          {13110, {Hit::Header, 0}, kHome},
          {13910, {}, kHome, kKey, Ev::Next},
          {15110, {}, kHome, kKey, Ev::PlayDown},
          {16310, {}, "", kKey, Ev::VolUp},
          {16410, {}, "", kKey, Ev::VolUpRelease},
          {16460, {}, "", kKey, Ev::VolUp},
          {16560, {}, kHome, kKey, Ev::VolUpRelease}}},
        {"rapid", 3840, {Screen::Np, 1, kNp, false, true},
         {{500, {}, "", kKey, Ev::Next},
          {620, {}, "", kKey, Ev::Next},
          {740, {}, "", kKey, Ev::Next},
          {960, {}, "", kKey, Ev::Next},
          {2240, {}, "", kKey, Ev::Prev},
          {2340, {}, kNp, kKey, Ev::Prev}}},
        {"homerapid", 3840, {Screen::Home, 1, kHome, false, true},
         {{500, {}, "", kKey, Ev::Next},
          {620, {}, "", kKey, Ev::Next},
          {740, {}, "", kKey, Ev::Next},
          {960, {}, "", kKey, Ev::Next},
          {2240, {}, "", kKey, Ev::Prev},
          {2340, {}, kHome, kKey, Ev::Prev}}},
        {"volume", 12100, {Screen::Np, 0, kAlbumsNp, false, false, true},
         {{500, {}, "", kKey, Ev::VolUp},     {600, {}, "", kKey, Ev::VolUpRelease},
          {650, {}, "", kKey, Ev::VolUp},     {750, {}, "", kKey, Ev::VolUpRelease},
          {800, {}, "", kKey, Ev::VolUp},     {900, {}, "", kKey, Ev::VolUpRelease},
          {950, {}, "", kKey, Ev::VolUp},     {1050, {}, "", kKey, Ev::VolUpRelease},
          {1100, {}, "", kKey, Ev::VolUp},    {1200, {}, "", kKey, Ev::VolUpRelease},
          {1250, {}, "", kKey, Ev::VolUp},    {1350, {}, "", kKey, Ev::VolUpRelease},
          {1800, {}, "", kKey, Ev::VolDown},  {1900, {}, "", kKey, Ev::VolDownRelease},
          {3350, {}, "", kKey, Ev::VolDown},  {3450, {}, "", kKey, Ev::VolDownRelease},
          {3530, {}, "", kKey, Ev::VolDown},  {3630, {}, "", kKey, Ev::VolDownRelease},
          {3710, {}, "", kKey, Ev::VolDown},  {3810, {}, "", kKey, Ev::VolDownRelease},
          {3890, {}, "", kKey, Ev::VolDown},  {3990, {}, "", kKey, Ev::VolDownRelease},
          {5590, {}, "", kKey, Ev::PlayDouble},
          {6190, {}, "", kKey, Ev::VolUp},    {6290, {}, "", kKey, Ev::VolUpRelease},
          {6340, {}, "", kKey, Ev::VolUp},    {6440, {}, "", kKey, Ev::VolUpRelease},
          {6490, {}, "", kKey, Ev::VolUp},    {6590, {}, "", kKey, Ev::VolUpRelease},
          {6900, {}, "", kKey, Ev::PlayDown}, {7300, {}, "", kKey, Ev::PlayHold},
          {8900, {}, "", kKey, Ev::PlayDown}, {9300, {}, "", kKey, Ev::PlayHold},
          {10600, {}, "", kKey, Ev::VolUp},   {10700, {}, kAlbums, kKey, Ev::VolUpRelease}}},
        {"homekey", 3000, {Screen::Home, 1, kHome}, {{600, {}, kNp, kKey, Ev::PlayDouble}, {1800, {}, kHome, kEdge}}},
        {"plnp", 3000, {Screen::Playlist, 0, kList},
         {{600, {Hit::Row, 0}, "home,playlists,playlist,np"}, {1800, {}, kList, kEdge}}},
        {"songsnp", 3000, {Screen::Songs, 0, kSongs}, {{600, {Hit::Row, 1}, kSongsNp}, {1800, {}, kSongs, kEdge}}},
        {"songsoff", 5500, {Screen::Songs, 0, kSongs},
         {{600, {Hit::Row, 1}, kSongsNp},
          {1800, {}, "", kKey, Ev::Next},
          {1920, {}, "", kKey, Ev::Next},
          {2040, {}, "", kKey, Ev::Next},
          {2160, {}, "", kKey, Ev::Next},
          {2280, {}, "", kKey, Ev::Next},
          {2400, {}, "", kKey, Ev::Next},
          {2520, {}, "", kKey, Ev::Next},
          {2640, {}, kSongsNp, kKey, Ev::Next},
          {4000, {}, kSongs, kEdge}}},
        {"ringnp", 3000, {Screen::Albums, 1, kAlbums, true},
         {{600, {}, kAlbumsNp, kKey, Ev::PlayDouble}, {1800, {}, kAlbums, kEdge}}},
        {"recentback", 3500, {Screen::Home, 0, kHome},
         {{600, {Hit::Recent, 0}, "home,album"}, {1800, {}, kHome, kEdge}}},
        {"plback", 3470, {Screen::Playlists, 0, kLists}, {{600, {Hit::Row, 0}, kList}, {1800, {}, kLists, kEdge}}},
        {"npnone", 3000, {Screen::Home, 0, kHome, false, false, false, true},
         {{600, {}, kNp, kKey, Ev::PlayDouble}, {1800, {}, kHome, kEdge}}},
        {"settings", 3000, {Screen::Home, 0, kHome}, {{600, {Hit::Item, 3}, "home,shared"}, {1800, {}, kHome, kEdge}}},
    };
    return cases;
}
#endif

bool Style::idles() const
{
    Screen top = stack_.back().screen;
    return !held_still_ && (top == Screen::Home || (top == Screen::Np && !shown_.now.valid));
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

void Style::push_move(Screen s, uint32_t item, int64_t now, Rect from, bool ring)
{
    land(now);
    cover(front_);
    scroll_.stop();
    stack_.push_back({s, item, key_of(s, item), PageId::Hub, false, Move::Entering});
    ask(from.empty() ? Kind::Bands : Kind::Grow, now);
    if (from.empty())
        return;
    bool np = s == Screen::Np;
    move_.src = from;
    move_.dst = np ? np_art() : hero_art();
    move_.cell = np ? kCellNp : kCellAlbum;
    move_.ring = ring;
}

void Style::open(Screen s, uint32_t item, int64_t now)
{
    bool ring = false;
    Rect from = s == Screen::Np ? playing_cover(front_, ring) : Rect{};
    push_move(s, item, now, from, ring);
}

Rect Style::playing_cover(int side, bool& ring) const
{
    const Side& sd = sides_[side];
    ring = false;
    if (!shown_.now.valid)
        return {};
    if (sd.screen == (int)Screen::Home) {
        ring = !(shown_.now.phone && !shown_.now.phone_key) && !cells_[hero_cell_[0]].lost;
        return ring ? hero_art() : Rect{};
    }
    if (sd.screen == (int)Screen::Album)
        return sd.item == shown_.album ? hero_art() : Rect{};
    if (!art_list(sd) || !sd.rings)
        return {};
    ring = true;
    return row_art(sd, sd.ring_row);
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
    } else if (b.screen == (int)Screen::Album && s == Screen::Home) {
        for (int i = 0; to.empty() && i < kRecentCells; i++)
            if (shown_.home.recent[i] == b.item)
                to = recent_art(i);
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
    move_.dst = np ? np_art() : hero_art();
    move_.cell = np ? kCellNp : kCellAlbum;
    move_.ring = ring;
}

bool Style::play_now(const Side& sd, int row, Now& out) const
{
    const Snapshot* s = sd.lib.snap.get();
    Item it;
    if (!s || !list_item(sd, row, it) || it.track >= s->tracks())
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
    for (int r = row + 1, k = 0, n = list_size(sd); !book && k < 2 && r < n; r++) {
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
    push_move(Screen::Np, kNone, now, from, false);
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
        cancel_touch();
    if (was || up)
        cut();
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
        log_info("funeos: style push %d is no shared page\n", (int)id);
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

void Style::refind()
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
    int n = 0, size = list_size(sd), dy = px64(sd.scroll);
    while (n < size && row_top(sd, n) - dy < kScreen.y1)
        n++;
    return n;
}

pos64 Style::limit_of(const Side& sd) const
{
    if (!art_list(sd) && !text_list(sd))
        return 0;
    pos64 over = std::max(0, row_top(sd, list_size(sd)) - kScreen.y1);
    return (over << kFxBits) * kOne / ppu();
}

void Style::scroll_to_front(bool keep)
{
    Side& sd = sides_[front_];
    pos64 lim = limit_of(sd), live = scroll_.pos();
    if (!keep)
        scroll_.stop();
    scroll_.set_limit(lim);
    keep = keep && (scroll_.pos() == live || scroll_.flinging());
    pos64 at = std::clamp<pos64>(sd.scroll, 0, lim);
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
    int r = 0, n = list_size(sd), top = list_top(sd), dy = px64(sd.scroll);
    while (r < n && row_top(sd, r + 1) - dy <= top)
        r++;
    return r;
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

Act Style::event(const Event& e, int64_t now)
{
    if (e.kind == Ev::TouchDown) {
        down_ = true;
        down_x_ = e.x;
        down_y_ = e.y;
        edge_.reset();
        drag_.reset();
        press_row_ = -1;
        tap_ok_ = true;
        if (edge_down(e))
            edge_.arm(e.x, e.y, Gesture::Edge::Left, false, false, e.ms);
        const Side& sd = sides_[front_];
        bool list = art_list(sd) || text_list(sd);
        if (!busy() && (list || sd.screen == (int)Screen::Home)) {
            drag_.arm(e.x, e.y, Gesture::Edge::None, false, false, e.ms);
            vel_.clear();
            tap_ok_ = !list || !scroll_.grab(e.ms);
            Event p = std_event(e);
            Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
            if (tap_ok_ && (t.hit == Hit::Row || t.hit == Hit::Item)) {
                press_row_ = t.n;
                press_out_ = -1;
                seq_++;
            }
        }
        return Act::None;
    }
    if (e.kind == Ev::TouchMove && edge_.state() != Gesture::State::Idle)
        edge_.move(e.x, e.y, e.ms);
    if (e.kind == Ev::TouchMove && drag_.state() != Gesture::State::Idle) {
        bool was = drag_.state() == Gesture::State::Vertical;
        drag_.move(e.x, e.y, e.ms);
        Gesture::State st = drag_.state();
        if (st != Gesture::State::Pending && press_row_ >= 0 && press_out_ < 0) {
            press_row_ = -1;
            seq_++;
        }
        if (st == Gesture::State::Vertical && (art_list(sides_[front_]) || text_list(sides_[front_]))) {
            if (!was)
                scroll_.begin(e.y);
            tap_ok_ = false;
            scroll_.drag(e.y);
            vel_.add(e.ms, e.y);
            seq_++;
        }
    }
    if (e.kind != Ev::TouchUp)
        return Act::None;
    bool dragged = drag_.state() == Gesture::State::Vertical;
    drag_.reset();
    if (dragged && (art_list(sides_[front_]) || text_list(sides_[front_])))
        scroll_.release(now, vel_);
    if (press_row_ >= 0 && press_out_ < 0)
        press_out_ = now;
    bool back = edge_.state() != Gesture::State::Idle && edge_.up(e.x, e.y, e.ms, e.bare_lift) == Swipe::Right;
    edge_.reset();
    bool tap = down_ && tap_ok_ && !dragged && touch_tap(down_x_, down_y_, e.x, e.y);
    down_ = false;
    if (back) {
        left_ = leave(now);
        return Act::Left;
    }
    if (!tap)
        return Act::None;
    Event p = std_event(e);
    Target t = hit(p.px_x >> kFxBits, p.px_y >> kFxBits);
    const Side& sd = sides_[front_];
    Screen s = (Screen)sd.screen;
    switch (t.hit) {
    case Hit::Hero:
        open(Screen::Np, kNone, now);
        return Act::None;
    case Hit::Item:
        if (t.n < (int)std::size(kHomeScreens))
            open(kHomeScreens[t.n], kNone, now);
        return t.n == (int)std::size(kHomeScreens) ? Act::Settings : Act::None;
    case Hit::Recent:
        push_move(Screen::Album, shown_.home.recent[t.n], now, target_rect(t), false);
        return Act::None;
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
        return Act::None;
    case Screen::Genres:
        open(Screen::GenreAlbums, (uint32_t)t.n, now);
        return Act::None;
    case Screen::Playlists:
        push_move(Screen::Playlist, (uint32_t)t.n, now, cover, false);
        return Act::None;
    case Screen::Folders:
        if (!it.tracked) {
            const Folders& f = *sd.lib.folders;
            open(Screen::Folders, f.dir(folder_of(f, sd.item)).child + (uint32_t)t.n, now);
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
    uint32_t epoch = fonts_.owed_epoch();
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
    if (!digits_)
        return;
    mark_gen_++;
    seq_++;
    log_info("funeos: style marks digits written\n");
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
    const Side& sd = st->sides_[st->running() ? st->move_.to : st->front_];
    if (id != kStyRing || !st->on() || !sd.rings)
        return false;
    out = sd.ring;
    n = sd.rings;
    return true;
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
    if (id == kStyText2)
        st->paint_hero(o);
    else if (id == kStyT)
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
