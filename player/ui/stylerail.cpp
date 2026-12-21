#include "style.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <string_view>

#include "../core/curves.h"
#include "../core/log.h"
#include "hub.h"
#include "nowplaying.h"

namespace fd::style {

namespace {

constexpr uint16_t kOpPage = 0, kOpHeroText = 1, kOpHeroCell = 2, kOpTrack = 3, kOpFill = 4, kOpHairlines = 5,
                   kOpHeroName = 12, kOpSweep = 13, kOpHeroVeil = 14, kOpRecent = 15,
                   kOpHomeBody = kOpRecent + kRecentDraws, kOpHomeGround = kOpHomeBody + 1,
                   kOpFoldGround = kOpHomeBody + 2, kOpFold = kOpHomeBody + 3, kOpGrowFade = 60, kOpBands = 61,
                   kOpRise = 65, kOpBandKeys = 66, kOpFly = 70, kOpFlyRing = 71, kOpStrip = 75, kOpStripCover = 76,
                   kOpOldLines = 77, kOpNewLines = 78, kOpStripVeil = 79, kOpRingFills = 81, kOpRail = 88;
constexpr uint16_t kRailGround = 0, kRailIdle = 1, kRailGlyphs = 5, kRailTurn = 8, kRailFill = 9, kRailOnKey = 10,
                   kRailSpans = 13, kRailOnAccent = 16, kRailTicks = 19, kRailTurnOnKey = 21, kRailTurnOnAccent = 22;
static_assert(kRailIdle + kIdleBands == kRailGlyphs, "each idle band has its own rail id");
static_assert((tok::rail_idleRiseMax + tok::rail_idleGapMin - 1) / tok::rail_idleGapMin <= kIdleBands,
              "the idle ring holds every band in flight");
static_assert(tok::rail_idleBand3 >= tok::rail_idleBand0 && tok::rail_idleBand3 >= tok::rail_idleBand1 &&
                  tok::rail_idleBand3 >= tok::rail_idleBand2,
              "the idle travel clears the tallest band");
constexpr uint16_t kOpRows = 1, kOpAlbumCell = 1, kOpAlbumRows = 2, kOpRing = 30;
constexpr uint16_t kOpNpLines = 1, kOpNpCell = 2, kOpNpTrack = 3, kOpNpFill = 4, kOpNpName = 5, kOpNpVeil = 6;
constexpr uint16_t kOpFocus = 58, kOpKeyLine = 80, kOpFlyVeil = 85, kOpTab = 86, kOpLabel = 89, kOpHide = 90,
                   kOpHeader = 91, kOpPageFade = kOpFly, kOpHeadFade = kOpFlyRing;
constexpr uint16_t kOpFormLead = 87, kOpFormGround = 92, kOpNoticeBar = 93, kOpFormText = 94, kOpScrub = 95;
static_assert(kOpScrub < board::kFrameOps && kSectionCount + 1 < board::kFrameOps,
              "the scrub's group id and its letters' ids fit the style's op ids");
static_assert(kSectionCount * kLetterSide <= kScreen.y1 - px_of(tok::rail_statusH),
              "every present letter gets a whole cell between the status line and the screen's bottom");
constexpr const char* kHomeItems[] = {"Music", "Playlists", "Audiobooks", "Settings"};
constexpr int kHomeRows = (int)std::size(kHomeItems), kHomeLines = kHomeRows + 2, kHeroBoxes = 4;
static_assert(std::string_view(kHomeItems[kListsRow]) == "Playlists" &&
                  std::string_view(kHomeItems[kBooksRow]) == "Audiobooks",
              "each switch hides its own home row");
static_assert(std::size(kHomeScreens) + 1 == std::size(kHomeItems), "every home row but the last opens a screen");
constexpr const char* kRecent = "Recent";
constexpr TextStyle kTrackNumber{Weight::StyleRegular, px_of(tok::rail_trackNumber)};
constexpr TextStyle kHeroTitle{Weight::StyleBold, px_of(tok::rail_homeTitle)};
constexpr TextStyle kHeroSub{Weight::StyleRegular, px_of(tok::rail_homeSub)};
constexpr TextStyle kNpTitle{Weight::StyleBold, px_of(tok::rail_npTitle)};
constexpr TextStyle kNpArtist{Weight::StyleMedium, px_of(tok::rail_npArtist)};
constexpr TextStyle kNpAlbum{Weight::StyleRegular, px_of(tok::rail_npAlbum)};
constexpr TextStyle kNpNext{Weight::StyleRegular, px_of(tok::rail_npNext)};
constexpr TextStyle kHomeLabel{Weight::StyleBold, px_of(tok::rail_homeLabel)};
constexpr TextStyle kHomeCount{Weight::StyleRegular, px_of(tok::rail_homeCount)};
constexpr TextStyle kRecentLabel{Weight::StyleRegular, px_of(tok::rail_recentLabel)};
constexpr TextStyle kToastTitle{Weight::StyleSemiBold, px_of(tok::rail_toastTitle)};
constexpr TextStyle kToastArtist{Weight::StyleRegular, px_of(tok::rail_toastArtist)};
constexpr TextStyle kNoticeLine{Weight::StyleRegular, px_of(tok::rail_noticeText)};
constexpr TextStyle kHeaderWord{Weight::StyleBold, px_of(tok::rail_header)};
constexpr TextStyle kHeaderCount{Weight::StyleRegular, px_of(tok::rail_headerCount)};
constexpr TextStyle kTextValue{Weight::StyleRegular, px_of(tok::rail_textValue)};

constexpr int artist_base(size_t title_lines)
{
    return px_of(tok::rail_homeArtistBaseline) + (title_lines > 1 ? px_of(tok::rail_homeTitleLine) : 0);
}
constexpr std::pair<Screen, int> kHubPivots[] = {
    {Screen::Albums, kAlbumPivot}, {Screen::Artists, kArtistPivot}, {Screen::Songs, kSongPivot},
    {Screen::Genres, kGenrePivot}, {Screen::Folders, kFolderPivot}, {Screen::Playlists, kListPivot},
};

std::string empty_word(Screen s)
{
    std::string w = s == Screen::Audiobooks ? Hub::empty_line(HubSet::Books, 0) : std::string();
    for (const std::pair<Screen, int>& p : kHubPivots)
        if (p.first == s)
            w = Hub::empty_line(HubSet::Music, p.second);
    if (!w.empty())
        w[0] = (char)std::toupper((unsigned char)w[0]);
    return w;
}

constexpr int span_at(int key)
{
    for (size_t i = 0; i < board::kKeySpans.size(); i++)
        if (board::kKeySpans[i].key == key)
            return (int)i;
    return -1;
}

constexpr int key_mid(const board::Span& s) { return (s.top + s.bottom) / 2; }

constexpr Rect toast_box(const board::Span& s)
{
    int x1 = px_of(tok::rail_contentX1), h = std::max(s.bottom - s.top, px_of(tok::rail_toastMinH));
    int y0 = key_mid(s) - h / 2;
    return {x1 - px_of(tok::rail_toastW), y0, x1, y0 + h};
}

constexpr Rect kNoticeBar{kScreen.x0, px_of(tok::rail_noticeY0), px_of(tok::rail_x0), px_of(tok::rail_noticeY1)};

fx soft(int64_t t, int span) { return curve(Curve::Soft, fx_div(fx_int((int)t), fx_int(span))); }

constexpr int kTickKeys[] = {board::kKeyVolUp, board::kKeyVolDown};
constexpr int kGlyphKeys[] = {board::kKeyNext, board::kKeyPlay, board::kKeyPrev};
constexpr bool kKnob = !board::kKnobSpan.empty();

constexpr bool spans_listed()
{
    if (board::kKnobSpan.size() > 1)
        return false;
    for (int k : kTickKeys)
        if ((span_at(k) < 0) != kKnob)
            return false;
    for (int k : kGlyphKeys)
        if (span_at(k) < 0)
            return false;
    return true;
}

static_assert(spans_listed(), "the board's key span table holds every key the rail marks");
static_assert(board::kHoldSpan.top >= 0 && board::kHoldSpan.bottom > board::kHoldSpan.top &&
                  board::kHoldSpan.bottom <= kPortraitH,
              "the board's hold span lies on the screen and is not empty");
static_assert(toast_box(board::kHoldSpan).y0 >= px_of(tok::rail_statusH) &&
                  toast_box(board::kHoldSpan).y1 <= kPortraitH,
              "the board's hold card lies on the screen below the status line");

constexpr bool in_slot(fx base, fx size, int dy) { return px_of(base) - px_of(size) >= dy; }

constexpr int kTrackRowsFit = rows_fit(tok::rail_trackTop, tok::rail_trackPitch);
constexpr Rect kHeadSlot = art_slot(kArtSlots);
constexpr int kHeadBase = kHeadSlot.y0 - kArtSlotDy + px_of(tok::rail_artTitleBaseline);
constexpr int kSetBoxes = std::max(kNpBoxes, kHomeLines);
constexpr int kLineBoxes = 2 * std::max({2 * kNpBoxes + kHomeLines + 1 + kRecentDraws,
                                         kHeroBoxes + 1 + kTrackRowsFit + 1, kTextRowsFit + 1, 2 * (kArtRowsFit + 1)});

static_assert(kArtRowsFit <= kArtSlots && kArtRowsFit <= kRowCells && kTextRowsFit <= kTextSlots &&
                  kTrackRowsFit <= kTextSlots,
              "every shown row has its own slot and cover cell");
static_assert(kArtSlots >= kArtRowsFit + 1 + 2 * kArtAbove &&
                  kTextSlots >= std::max(kTextRowsFit, kTrackRowsFit) + 1 + 2 * kTextAbove,
              "a row ring holds every row a scroll shows and as many rows below as it keeps above");
static_assert(kHeadSlot.y1 <= kPortraitH && art_slot(kArtSlots - 1).y1 <= kHeadSlot.y0 &&
                  text_slot(kTextSlots - 1).y1 <= kHeadSlot.y0 &&
                  px_of(tok::rail_header) <= px_of(tok::rail_artTitle) &&
                  in_slot(tok::rail_artTitleBaseline, tok::rail_header, kArtSlotDy),
              "the header word's slot sits below both row rings in the StyL extent and holds the word");
static_assert(all_inside(art_slot, kArtSlots, kPortraitW, kPortraitH) &&
                  all_inside(text_slot, kTextSlots, kPortraitW, kPortraitH),
              "every row slot sits inside the StyL extent");
static_assert(in_slot(tok::rail_artTitleBaseline, tok::rail_artTitle, kArtSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_textTitle, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_textValue, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_trackNumber, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_trackTitle, kTextSlotDy) &&
                  in_slot(tok::rail_textBaseline, tok::rail_trackTime, kTextSlotDy),
              "every row slot starts above its first line's glyph top");
static_assert(kOpRows + 3 * kArtRowsFit <= kOpRing && kOpRows + 2 * kTextRowsFit < kOpGrowFade &&
                  kOpAlbumRows + 2 * kTrackRowsFit < kOpGrowFade,
              "the row ops end before the ring and the moves");
static_assert(kOpHairlines + kHomeRows <= kOpHeroName && kRecentCells <= kRecentDraws && kOpFold < kOpFocus,
              "Home's op ids are apart");
static_assert(px_of(tok::rail_recent0X) == px_of(tok::rail_contentX0) &&
                  px_of(tok::rail_recent1X) - px_of(tok::rail_recent0X) == px_of(tok::rail_recentPitch) &&
                  px_of(tok::rail_recent2X) - px_of(tok::rail_recent1X) == px_of(tok::rail_recentPitch) &&
                  px_of(tok::rail_recent2X) + kRecentSide == px_of(tok::rail_contentX1),
              "the Recent covers sit on one strip at the recent pitch, its rows cut at the content edges");
static_assert(kRecentDraws >= 4 * (kRecentCells / kRecentAcross) + 1,
              "a Recent change draws at most four covers a row and the shrinking one");
static_assert(2 * kArtRowsFit <= kRowCells, "both sides' art rows fit the row cells at once");
static_assert(kBands * px_of(tok::rail_bandH) == kPortraitH, "the rail's bands cover the screen");
static_assert(ms_of(tok::rail_veilMs) <= ms_of(tok::rail_growMs), "a grow's fade is whole when its page switches");
static_assert(kNpLinesTop + kNpSlotH <= kPortraitH && px_of(tok::rail_npNext1Baseline) < kNpLinesTop + kNpSlotH,
              "the Now Playing lines fit one StyT slot on the screen");

}

void Style::ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    if (!running()) {
        side_ops(f, first, front_, kScreen, -1, true, now, live);
        track_ops(f, first, now);
    } else if (move_.kind == Kind::Grow || move_.kind == Kind::Shrink || label_move()) {
        bool fwd = move_.kind == Kind::Grow || move_.kind == Kind::Rise;
        int64_t t = fwd ? now - move_.at : move_.end - now;
        if (label_move())
            title_ops(f, first, t, now, live);
        else
            grow_ops(f, first, t, now, live);
    } else {
        bool back = move_.kind == Kind::Back;
        side_ops(f, first, back ? move_.to : move_.from, kScreen, -1, back, now, live);
        band_ops(f, first, now, live);
    }
    rail_ops(f, first, now, live);
    scrub_ops(f, first, now);
}

void Style::scrub_ops(Frame& f, uint16_t first, int64_t now) const
{
    int fade = ms_of(tok::rail_markFade), a = 256;
    if (!scrub_on_) {
        if (scrub_out_ < 0 || now >= scrub_out_ + fade)
            return;
        a = 256 - (int)((now - scrub_out_) * 256 / fade);
    }
    int h = kScreen.y1 - scrub_top_;
    if (scrub_n_ <= 0 || h <= 0 || !letters_)
        return;
    const Roles& r = *roles_;
    int cx = (px_of(tok::rail_x0) + px_of(tok::rail_x1)) / 2, half = kLetterSide / 2;
    Rect column{px_of(tok::rail_x0), scrub_top_, px_of(tok::rail_x1), kScreen.y1};
    if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpScrub)))
        o->clip = column;
    for (int k = 0; k < scrub_n_; k++) {
        int cy = scrub_top_ + (2 * k + 1) * h / (2 * scrub_n_);
        Rect cell{cx - half, cy - half, cx + half, cy + half};
        bool on = k == scrub_at_;
        if (on)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kSectionCount))) {
                o->src = cell;
                o->rgb = r.key;
                o->a = a;
            }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + k))) {
            Rect m = letter_rect(scrub_sec_[(size_t)k]);
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(cell.x0 - m.x0), fx_int(cell.y0 - m.y0));
            o->rgb = on ? r.on_key : r.text2;
            o->a = a;
        }
    }
    f.add(OpKind::End, 0);
}

void Style::side_ops(Frame& f, uint16_t first, int side, Rect band, int64_t t, bool ring, int64_t now, bool live) const
{
    const Side& sd = sides_[side];
    if (sd.screen == (int)Screen::Home)
        home_page(f, first, side, band);
    else if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpPage))) {
        o->layer = (uint16_t)(kStyP0 + side);
        o->version = pl_[side].ver;
        o->stand = pl_[side].stand();
        o->src = band;
        o->blend = Blend::Ground;
    }
    if (sd.screen == (int)Screen::Home)
        home_ops(f, first, side, now, live);
    else if (sd.screen == (int)Screen::Np)
        np_ops(f, first, side, now, live);
    else if (art_list(sd) || text_list(sd))
        list_ops(f, first, side, band, t, ring, now);
    if (side == grow_from() && flying(now) && !move_.src.intersect(band).empty())
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHide))) {
            o->src = move_.src;
            o->rgb = roles_->dark;
        }
}

void Style::band_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    bool back = move_.kind == Kind::Back;
    int64_t t = now - move_.at;
    int side = back ? move_.from : move_.to, w = kScreen.x1, h = px_of(tok::rail_bandH), n = kBands;
    int ms = ms_of(tok::rail_bandMs), lead = ms_of(tok::rail_bandLead), gap = ms_of(tok::rail_bandGap);
    auto slide = [&](int64_t at) {
        return fx_round(fx_mul(fx_int(w), curve(Curve::Sweep, fx_div(fx_int((int)at), fx_int(ms)))));
    };
    for (int k = 0; k < n; k++) {
        Rect band{kScreen.x0, std::max(h * k, px_of(tok::rail_statusH)), w, h * (k + 1)};
        int d = gap * (back ? n - 1 - k : k);
        int kx = back ? slide(t - d - lead) : w - slide(t - d), gx = back ? slide(t - d) : w - slide(t - d - lead);
        if (kx < w)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpBandKeys + k))) {
                o->src = {kx, band.y0, w, band.y1};
                o->rgb = roles_->key;
            }
        if (gx >= w)
            continue;
        if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpBands + k))) {
            o->clip = band;
            o->xf = Xform::at(fx_int(gx), 0);
        }
        side_ops(f, first, side, band, back ? -1 : t, false, now, live);
        f.add(OpKind::End, 0);
    }
}

Rect Style::line_box(int x0, int x1, int base, int px, int line) const
{
    int a = fonts_.ascent(px), d = fonts_.descent(px), h = line ? line : a + d, top = base - a - (h - a - d) / 2;
    return {x0, top, x1, top + h};
}

void Style::hero_title(const std::string& title, std::vector<std::string>& lines) const
{
    fit(kHeroTitle, title, kHeroSlotW * 64, 2, lines);
}

std::string Style::hero_sub(const std::string& s) const
{
    std::vector<std::string> lines;
    fit(kHeroSub, s, kHeroSlotW * 64, 1, lines);
    return lines.empty() ? std::string() : lines[0];
}

int Style::np_line(const TextStyle& st, const std::string& s, std::string& out) const
{
    int x0 = px_of(tok::rail_contentX0);
    std::vector<std::string> lines;
    fit(st, s, (px_of(tok::rail_contentX1) - x0) * 64, 1, lines);
    out = lines.empty() ? std::string() : lines[0];
    return x0;
}

int Style::hero_boxes(const std::string& title, const std::string& artist, const std::string& third, bool each,
                      Rect* out, int* ink) const
{
    int x0 = px_of(tok::rail_homeTextX), x1 = px_of(tok::rail_contentX1), base = px_of(tok::rail_homeTitleBaseline);
    int line = px_of(tok::rail_homeTitleLine), sub = px_of(tok::rail_homeSub), subline = px_of(tok::rail_homeSubLine);
    auto end = [&](const TextStyle& st, const std::string& s) {
        return x0 + (fonts_.width64(st, s.c_str()) + 63) / 64;
    };
    std::vector<std::string> lines;
    hero_title(title, lines);
    int n = 0;
    for (size_t i = 0; i < lines.size() && (each || i == 0); i++) {
        out[n] = line_box(x0, x1, base + (int)i * line, kHeroTitle.px, line);
        if (!each)
            out[n].y1 = out[n].y0 + (int)lines.size() * line;
        if (ink) {
            ink[n] = end(kHeroTitle, lines[i]);
            for (size_t j = i + 1; !each && j < lines.size(); j++)
                ink[n] = std::max(ink[n], end(kHeroTitle, lines[j]));
        }
        n++;
    }
    int at = artist_base(lines.size());
    if (!artist.empty()) {
        if (ink)
            ink[n] = end(kHeroSub, hero_sub(artist));
        out[n++] = line_box(x0, x1, at, sub, subline);
    }
    if (!third.empty()) {
        if (ink)
            ink[n] = end(kHeroSub, hero_sub(third));
        out[n++] = line_box(x0, x1, at + subline, sub, subline);
    }
    return n;
}

int Style::np_boxes(const Slot& sl, Rect* out, int& row, int* ink) const
{
    const Now& n = sl.now;
    int x0 = kScreen.x0, x1 = px_of(tok::rail_contentX1), k = 0;
    int base = px_of(tok::rail_npTitleBaseline), px = px_of(tok::rail_npTitle);
    auto end = [&](const TextStyle& st, const std::string& s) {
        if (!ink)
            return;
        std::string fitted;
        int x = np_line(st, s, fitted);
        ink[k] = x + (fonts_.width64(st, fitted.c_str()) + 63) / 64;
    };
    const std::string& title = n.valid ? n.title : sl.card.text;
    const std::string& artist = n.valid ? n.artist : sl.card.subtext;
    row = -1;
    if (!title.empty()) {
        int top = 0, bottom = 0;
        fonts_.ink_rows(kNpTitle, title.c_str(), top, bottom);
        out[k] = line_box(x0, x1, base, px, px_of(tok::rail_npTitleLine));
        out[k].y1 = std::max(out[k].y1, base + bottom);
        end(kNpTitle, title);
        k++;
    }
    if (!artist.empty()) {
        end(kNpArtist, artist);
        out[k++] = line_box(x0, x1, px_of(tok::rail_npArtistBaseline), px_of(tok::rail_npArtist), 0);
    }
    if (n.valid && !n.album_title.empty()) {
        end(kNpAlbum, n.album_title);
        out[k++] = line_box(x0, x1, px_of(tok::rail_npAlbumBaseline), px_of(tok::rail_npAlbum), 0);
    }
    row = k;
    if (ink)
        ink[k] = x1;
    int pad = px_of(tok::rail_npRowPad);
    out[k++] = {x0, px_of(tok::rail_npProgressY) - pad, x1, px_of(tok::rail_npTimeBaseline) + pad};
    for (int q = 0; q < 2; q++)
        if (n.valid && !n.queue[q].empty()) {
            end(kNpNext, n.queue[q]);
            out[k++] = line_box(x0, x1, px_of(q ? tok::rail_npNext1Baseline : tok::rail_npNext0Baseline),
                                px_of(tok::rail_npNext), 0);
        }
    return k;
}

int Style::track_boxes(const Slot& sl, bool on_np, Rect* out, int& row, int* ink) const
{
    Boxes& b = sl.boxes[on_np];
    if (!b.ok && on_np) {
        b.n = np_boxes(sl, b.r, b.row, b.ink);
    } else if (!b.ok) {
        const Now& n = sl.now;
        int nb = n.valid ? hero_boxes(n.title, n.artist, n.album_title, false, b.r, b.ink)
                         : hero_boxes(sl.card.text, sl.card.subtext, "", false, b.r, b.ink);
        int py = px_of(tok::rail_homeProgressY);
        b.r[nb] = {px_of(tok::rail_homeTextX), py, px_of(tok::rail_contentX1), py + px_of(tok::rail_homeRowH)};
        b.ink[nb] = px_of(tok::rail_contentX1);
        b.row = nb;
        b.n = nb + 1;
    }
    b.ok = true;
    std::copy(b.r, b.r + b.n, out);
    if (ink)
        std::copy(b.ink, b.ink + b.n, ink);
    row = b.row;
    return b.n;
}

int Style::page_boxes(const Side& sd, Rect* out, int* ink) const
{
    Boxes& b = sd.lines;
    if (!b.ok) {
        std::string title, artist, third;
        b.n = album_text(sd, title, artist, third) ? hero_boxes(title, artist, third, true, b.r, b.ink) : 0;
        b.ok = true;
    }
    std::copy(b.r, b.r + b.n, out);
    if (ink)
        std::copy(b.ink, b.ink + b.n, ink);
    return b.n;
}

void Style::grow_ops(Frame& f, uint16_t first, int64_t t, int64_t now, bool live) const
{
    int ms = px_of(tok::rail_growMs);
    if (t < ms) {
        side_ops(f, first, grow_from(), kScreen, -1, move_.kind == Kind::Shrink, now, live);
        fade_ops(f, (uint16_t)(first + kOpGrowFade), t);
    } else {
        int side = grow_to();
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpPage))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = kScreen;
            o->blend = Blend::Ground;
        }
        if (sides_[side].screen == (int)Screen::Np)
            np_cover(f, first, side, now);
        else
            album_cover(f, first);
    }
    if (t >= px_of(tok::rail_riseFrom))
        rise_ops(f, first, t);
    fx p = t < ms ? curve(Curve::Lift, fx_div(fx_int((int)t), fx_int(ms))) : kOne;
    Rect s = move_.src, d = move_.dst, c = cell_rect(move_.cell == kCellNp ? np_cell_[0] : (int)move_.cell);
    fx x = fx_lerp(fx_int(s.x0), fx_int(d.x0), p), y = fx_lerp(fx_int(s.y0), fx_int(d.y0), p);
    fx w = fx_lerp(fx_int(s.x1 - s.x0), fx_int(d.x1 - d.x0), p), scale = fx_div(w, fx_int(c.x1 - c.x0));
    if (Op* o = t < ms ? f.add(OpKind::Quad, (uint16_t)(first + kOpFly)) : nullptr) {
        o->layer = kStyArt;
        o->version = art_gen_;
        o->src = c;
        o->xf = Xform::at(x - fx_mul(scale, fx_int(c.x0)), y - fx_mul(scale, fx_int(c.y0)));
        o->xf.scale = scale;
        o->sample = Sample::Linear;
    }
    if (flight_veiled())
        if (int a = veil(now))
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFlyVeil))) {
                o->src = {fx_round(x), fx_round(y), fx_round(x) + fx_round(w), fx_round(y) + fx_round(w)};
                o->rgb = roles_->dark;
                o->a = a;
            }
    if (t >= ms || !move_.ring)
        return;
    int fade = px_of(tok::rail_ringFade), from = ms - fade, a = t < from ? 256 : (int)(256 * (ms - t) / fade);
    int rx = fx_round(x), ry = fx_round(y), rw = fx_round(w), g = px_of(tok::rail_artRing);
    Rect in{rx, ry, rx + rw, ry + rw}, out = in.grow(g);
    const Rect fills[] = {{out.x0, out.y0, out.x1, in.y0},
                          {out.x0, in.y1, out.x1, out.y1},
                          {out.x0, in.y0, in.x0, in.y1},
                          {in.x1, in.y0, out.x1, in.y1}};
    for (size_t i = 0; i < std::size(fills); i++)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFlyRing + i))) {
            o->src = fills[i];
            o->rgb = roles_->accent;
            o->a = a;
        }
}

void Style::fade_ops(Frame& f, uint16_t id, int64_t t) const
{
    int fade = ms_of(tok::rail_veilMs);
    fx p = curve(Curve::Soft, fx_div(fx_int((int)std::min<int64_t>(t, fade)), fx_int(fade)));
    if (int a = fx_round(fx_mul(fx_int(256), p)))
        if (Op* o = f.add(OpKind::Fill, id)) {
            o->src = {kScreen.x0, px_of(tok::rail_statusH), px_of(tok::rail_x0), kScreen.y1};
            o->rgb = roles_->dark;
            o->a = a;
        }
}

void Style::rise_ops(Frame& f, uint16_t first, int64_t t) const
{
    const Roles& r = *roles_;
    const Side& sd = sides_[grow_to()];
    int ms = px_of(tok::rail_riseMs), from = px_of(tok::rail_riseFrom), gap = px_of(tok::rail_riseGap);
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), line = px_of(tok::rail_hairline);
    uint16_t id = first;
    auto lift = [&](int64_t start, int h) {
        fx p = curve(Curve::Lift, fx_div(fx_int((int)(t - start)), fx_int(ms)));
        return fx_round(fx_mul(fx_int(h), kOne - p));
    };
    auto quad = [&](uint16_t layer, Rect src, int x, int y, Rect clip) {
        if (Op* o = f.add(OpKind::Quad, id++)) {
            const Pl& p = pl_[pl_of(layer)];
            o->layer = layer;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = src;
            o->xf = Xform::at(fx_int(x - src.x0), fx_int(y - src.y0));
            o->clip = clip;
        }
    };
    auto fill = [&](Rect src, uint32_t rgb, Rect clip) {
        if (Op* o = f.add(OpKind::Fill, id++)) {
            o->src = src;
            o->rgb = rgb;
            o->clip = clip;
        }
    };
    f.add(OpKind::Group, (uint16_t)(first + kOpRise));
    if (sd.screen == (int)Screen::Np) {
        Rect b[kNpBoxes];
        int row = -1, nb = track_boxes(slots_[line_slot_], true, b, row), py = px_of(tok::rail_npProgressY),
            ph = px_of(tok::rail_npProgressH);
        int sy = np_slot(line_slot_).y0 - kNpLinesTop;
        for (int i = 0; i < nb; i++) {
            int d = lift(from + gap * i, b[i].y1 - b[i].y0);
            quad(kStyT, {b[i].x0, b[i].y0 + sy, b[i].x1, b[i].y1 + sy}, b[i].x0, b[i].y0 + d, b[i]);
            if (i != row)
                continue;
            fill({x0, py + d, x1, py + ph + d}, r.line, b[i]);
            if (int w = fill_px(shown_.pos, shown_.len, kNpSpan))
                fill({x0, py + d, x0 + w, py + ph + d}, r.key, b[i]);
        }
        f.add(OpKind::End, 0);
        return;
    }
    Rect b[kNpBoxes];
    int nb = page_boxes(sd, b);
    uint16_t page = (uint16_t)(kStyP0 + grow_to()), rows = (uint16_t)(kStyL0 + grow_to());
    for (int i = 0; i < nb; i++) {
        fill(b[i], r.dark, b[i]);
        quad(page, b[i], b[i].x0, b[i].y0 + lift(from + gap * i, b[i].y1 - b[i].y0), b[i]);
    }
    int64_t start = from + gap * (nb ? nb - 1 : 0) + px_of(tok::rail_rowRiseLag);
    int n = rows_shown(sd), end = top_of(sd, n), first_r = first_row(sd);
    bool last = n && n == list_size(sd) && end < kScreen.y1;
    Rect view{kScreen.x0, list_top(sd), kScreen.x1, kScreen.y1};
    for (int i = first_r; i < n; i++) {
        int top = top_of(sd, i), bottom = top_of(sd, i + 1);
        int d = lift(start + px_of(tok::rail_rowRiseGap) * (i - first_r), bottom - top);
        Rect box = Rect{kScreen.x0, top, kScreen.x1, bottom}.intersect(view);
        quad(rows, text_slot(i % kTextSlots), kScreen.x0, row_band(sd, i).y0 + d, box);
        fill({x0, top + d, x1, top + line + d}, r.line, box);
        if (last && i == n - 1)
            fill({x0, end + d, x1, end + line + d}, r.line,
                 Rect{kScreen.x0, top, kScreen.x1, end + line}.intersect(view));
    }
    f.add(OpKind::End, 0);
}

void Style::np_ops(Frame& f, uint16_t first, int side, int64_t now, bool live) const
{
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    if (Op* o = tm_.at < 0 ? f.add(OpKind::Quad, (uint16_t)(first + kOpNpLines)) : nullptr) {
        Rect s = np_slot(line_slot_);
        o->layer = kStyT;
        o->version = pl_[pl_of(kStyT)].ver;
        o->stand = pl_[pl_of(kStyT)].stand();
        o->src = s;
        o->xf = Xform::at(fx_int(-s.x0), fx_int(kNpLinesTop - s.y0));
        o->clip = {kScreen.x0, kNpLinesTop, px_of(tok::rail_x0), kNpLinesTop + kNpSlotH};
    }
    np_cover(f, first, side, now);
    int y = px_of(tok::rail_npProgressY), h = px_of(tok::rail_npProgressH);
    if (Op* o = tm_.at < 0 ? f.add(OpKind::Fill, (uint16_t)(first + kOpNpTrack)) : nullptr) {
        o->src = {x0, y, x1, y + h};
        o->rgb = r.line;
    }
    if (tm_.at < 0 && fill_px(shown_.pos, shown_.len, kNpSpan) > 0)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNpFill))) {
            o->src = {x0, y, x0 + fill_px(shown_.pos, shown_.len, kNpSpan), y + h};
            o->rgb = r.key;
        }
    Rect track{x0, y, x1, y + h};
    if (!shown_.now.valid)
        bar_ops(f, (uint16_t)(first + kOpNpFill), track, track, live ? bar_time(side, now) : -1);
}

void Style::np_cover(Frame& f, uint16_t first, int side, int64_t now) const
{
    Rect art = np_art();
    if (shown_.now.phone && !shown_.now.phone_key)
        square_ops(f, (uint16_t)(first + kOpNpCell), (uint16_t)(first + kOpNpName), art, side);
    else if (!cells_[tm_.to >= 0 ? tm_.np_from : np_cell_[0]].lost)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpNpCell))) {
            Rect s = cell_rect(tm_.to >= 0 ? tm_.np_from : np_cell_[0]);
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = s;
            o->xf = Xform::at(fx_int(art.x0 - s.x0), fx_int(art.y0 - s.y0));
        }
    bool growing = running() && move_.kind == Kind::Grow && side == move_.to;
    if (int a = growing ? 0 : veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNpVeil))) {
            o->src = art;
            o->rgb = roles_->dark;
            o->a = a;
        }
}

void Style::track_ops(Frame& f, uint16_t first, int64_t now) const
{
    if (tm_.at < 0)
        return;
    const Roles& r = *roles_;
    bool on_np = sides_[front_].screen == (int)Screen::Np;
    int64_t t = std::min(now, tm_.end) - tm_.at;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), tx = px_of(tok::rail_homeTextX);
    Rect art = on_np ? np_art() : hero_art();
    int dy = on_np ? 0 : -px64(sides_[front_].scroll), side = art.x1 - art.x0, y0 = art.y0 + dy;
    Rect view = dy ? Rect{kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1} : kScreen;
    auto at = [&](Rect a) { return Rect{a.x0, a.y0 + dy, a.x1, a.y1 + dy}.intersect(view); };
    int strip = px_of(tok::rail_stripMs), lag = px_of(tok::rail_stripLag);
    const Slot& was = slots_[tm_.from];
    const Slot& is = slots_[tm_.to];
    auto wipe = [&](int64_t at) {
        return fx_round(fx_mul(fx_int(side), curve(Curve::Soft, fx_div(fx_int((int)at), fx_int(strip)))));
    };
    auto cut = [&](int w) {
        return tm_.prev ? Rect{x0 + side - w, y0, x0 + side, y0 + side} : Rect{x0, y0, x0 + w, y0 + side};
    };
    bool squares = (was.now.phone && !was.now.phone_key) || (is.now.phone && !is.now.phone_key);
    int cell = on_np ? np_cell_[0] : hero_cell_[0], wk = wipe(t), wc = wipe(t - lag);
    if (!squares && t < strip + lag && wk > 0)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpStrip))) {
            o->src = cut(wk);
            o->rgb = r.key;
            o->clip = view;
        }
    if (!squares && wc > 0 && !cells_[cell].lost)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpStripCover))) {
            Rect s = cell_rect(cell);
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = s;
            o->xf = Xform::at(fx_int(x0 - s.x0), fx_int(y0 - s.y0));
            o->clip = cut(wc).intersect(view);
        }
    if (!squares && wc > 0 && is.now.valid)
        if (int a = veil(now))
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpStripVeil))) {
                o->src = cut(wc);
                o->rgb = r.dark;
                o->a = a;
                o->clip = view;
            }
    int gap = px_of(tok::rail_swapGap), ms = px_of(tok::rail_swapMs);
    auto group = [&](uint16_t gid, const Slot& sl, int slot, bool out) {
        Rect b[kNpBoxes];
        int row = -1, nb = track_boxes(sl, on_np, b, row), py = 0, ph = 0, sy = 0, sx = 0;
        uint16_t layer = on_np ? kStyT : kStyText2;
        if (on_np) {
            py = px_of(tok::rail_npProgressY);
            ph = px_of(tok::rail_npProgressH);
            sy = np_slot(slot).y0 - kNpLinesTop;
        } else {
            py = px_of(tok::rail_homeProgressY);
            ph = px_of(tok::rail_homeProgressH);
            sy = hero_slot(slot).y0 - art.y0;
            sx = tx;
        }
        const Pl& pl = pl_[pl_of(layer)];
        uint16_t id = first;
        f.add(OpKind::Group, (uint16_t)(first + gid));
        for (int i = 0; i < nb; i++) {
            fx p = curve(Curve::Soft, fx_div(fx_int((int)t - gap * i), fx_int(ms)));
            int h = b[i].y1 - b[i].y0;
            int d = fx_round(fx_mul(fx_int(h), out ? -p : kOne - p)) + dy;
            Rect clip = at(b[i]);
            if (clip.empty())
                continue;
            if (Op* o = f.add(OpKind::Quad, id++)) {
                o->layer = layer;
                o->version = pl.ver;
                o->stand = pl.stand();
                o->src = {b[i].x0 - sx, b[i].y0 + sy, b[i].x1 - sx, b[i].y1 + sy};
                o->xf = Xform::at(fx_int(sx), fx_int(d - sy));
                o->clip = clip;
            }
            if (i != row)
                continue;
            if (Op* o = f.add(OpKind::Fill, id++)) {
                o->src = {on_np ? x0 : tx, py + d, x1, py + ph + d};
                o->rgb = r.line;
                o->clip = clip;
            }
            if (int w = fill_px(sl.pos, sl.len, on_np ? kNpSpan : kHomeSpan))
                if (Op* o = f.add(OpKind::Fill, id++)) {
                    o->src = {on_np ? x0 : tx, py + d, (on_np ? x0 : tx) + w, py + ph + d};
                    o->rgb = r.key;
                    o->clip = clip;
                }
        }
        f.add(OpKind::End, 0);
    };
    group(kOpOldLines, was, tm_.from, true);
    group(kOpNewLines, is, tm_.to, false);
}

Style::Pose Style::in_pose(int64_t now) const
{
    int ms = ms_of(tok::rail_turnMs);
    if (!runs(turn_at_, now, ms))
        return Pose{};
    double p = curve(Curve::Soft, fx_div(fx_int((int)(now - turn_at_)), fx_int(ms))) / 65536.0;
    double deg = tok::rail_turnDeg / 65536.0, in = tok::rail_turnIn / 65536.0;
    return Pose{deg * (1 - p), in + (1 - in) * p, (int)std::lround(256 * p)};
}

int Style::focus_a(int64_t now) const
{
    int fout = ms_of(tok::rail_focusOut);
    if (press_row_ < 0 || (press_out_ >= 0 && !runs(press_out_, now, fout)))
        return 0;
    fx q = press_out_ < 0 ? 0 : curve(Curve::Soft, fx_div(fx_int((int)(now - press_out_)), fx_int(fout)));
    return fx_round(fx_mul(fx_int(256), kOne - q));
}

Rect Style::focus_rect(const Side& sd, int row, int dy) const
{
    int inset = px_of(tok::rail_focusInset), x = px_of(tok::rail_focusX), pitch = px_of(tok::rail_homeItemH);
    bool home = sd.screen == (int)Screen::Home;
    int top = home ? px_of(tok::rail_homeItemsTop) + row * pitch : top_of(sd, row);
    int bottom = home ? top + pitch : top_of(sd, row + 1);
    Rect r{x, top + inset + dy, x + px_of(tok::rail_focusW), bottom - inset + dy};
    return home ? home_drawn(sd, r) : r;
}

int64_t Style::bar_time(int side, int64_t now) const
{
    if (held_still_)
        return -1;
    if (!busy())
        return rest_at_ >= 0 ? now - rest_at_ : -1;
    if (!running())
        return move_.kind != Kind::None && side == front_ ? bar_t_ : -1;
    return side == move_.from ? bar_t_ : -1;
}

void Style::bar_ops(Frame& f, uint16_t id, Rect track, Rect clip, int64_t t) const
{
    int ms = ms_of(tok::rail_barMs), w = track.x1 - track.x0;
    if (t < 0)
        return;
    t %= 2 * ms + ms_of(tok::rail_barRest);
    if (t >= 2 * ms)
        return;
    fx q = curve(Curve::Sweep, fx_div(fx_int((int)(t < ms ? t : t - ms)), fx_int(ms)));
    int dx = t < ms ? -w + fx_round(fx_mul(fx_int(w), q)) : fx_round(fx_mul(fx_int(w), q));
    if (Op* o = f.add(OpKind::Fill, id)) {
        o->src = {track.x0 + dx, track.y0, track.x1 + dx, track.y1};
        o->rgb = roles_->key;
        o->clip = clip;
    }
}

bool Style::answering(int64_t now) const
{
    int kms = ms_of(tok::rail_keyIn) + ms_of(tok::rail_keyHold) + ms_of(tok::rail_keyOut);
    for (int64_t at : key_at_)
        if (runs(at, now, kms))
            return true;
    if (runs(line_at_, now, ms_of(tok::rail_lineMs) + ms_of(tok::rail_lineFade)) ||
        runs(scrub_out_, now, ms_of(tok::rail_markFade)) ||
        (scrub_on_ && runs(scrub_in_, now, ms_of(tok::rail_markFade))))
        return true;
    if (tab_in_ < 0)
        return false;
    int64_t out = tab_last_ + ms_of(tok::rail_tabHold);
    return runs(tab_in_, now, std::max(ms_of(tok::rail_tabIn), ms_of(tok::rail_fillFade))) ||
           (tab_from_ >= 0 && runs(tab_move_, now, ms_of(tok::rail_tabMove))) ||
           (vol_from_ >= 0 && runs(roll_at_, now, ms_of(tok::rail_rollMs))) ||
           runs(level_at_, now, ms_of(tok::rail_fillMs)) || (now >= out && now < out + ms_of(tok::rail_tabOut));
}

int64_t Style::wake_at(int64_t now) const
{
    int64_t out = tab_last_ + ms_of(tok::rail_tabHold), w = tab_in_ >= 0 && now < out ? out : -1;
    if (recent_moving(now))
        w = w < 0 ? rm_.end : std::min(w, rm_.end);
    if (!busy() && !held_still_ && bar_rests(now)) {
        int64_t period = 2 * ms_of(tok::rail_barMs) + ms_of(tok::rail_barRest);
        int64_t next = rest_at_ + ((now - rest_at_) / period + 1) * period;
        w = w < 0 ? next : std::min(w, next);
    }
    return w;
}

void Style::tab_pose(int64_t now, int& dx, int& fade) const
{
    int tin = ms_of(tok::rail_tabIn), tout = ms_of(tok::rail_tabOut), ffade = ms_of(tok::rail_fillFade);
    int shift = px_of(tok::rail_tabShift);
    int64_t ti = now - tab_in_, to = now - tab_last_ - ms_of(tok::rail_tabHold);
    dx = std::max(fx_round(fx_mul(fx_int(tab_dx0_), kOne - soft(ti, tin))),
                  to > 0 ? fx_round(fx_mul(fx_int(shift), soft(to, tout))) : 0);
    fade = std::min(tab_fade0_ + fx_round(fx_mul(fx_int(256 - tab_fade0_), soft(ti, ffade))),
                    to > 0 ? fx_round(fx_mul(fx_int(256), kOne - soft(to, tout))) : 256);
}

void Style::tab_rect(int64_t now, int& top, int& bottom) const
{
    if constexpr (kKnob) {
        top = board::kKnobSpan[0].top;
        bottom = board::kKnobSpan[0].bottom;
        return;
    }
    const board::KeySpan& b = board::kKeySpans[(size_t)tab_span_];
    int tmove = ms_of(tok::rail_tabMove);
    top = b.top;
    bottom = b.bottom;
    if (tab_from_ < 0 || !runs(tab_move_, now, tmove))
        return;
    fx q = curve(Curve::Sweep, fx_div(fx_int((int)(now - tab_move_)), fx_int(tmove)));
    top = fx_round(fx_lerp(fx_int(tab_top0_), fx_int(b.top), q));
    bottom = fx_round(fx_lerp(fx_int(tab_bottom0_), fx_int(b.bottom), q));
}

bool Style::bar_rests(int64_t now) const
{
    int ms = ms_of(tok::rail_barMs), period = 2 * ms + ms_of(tok::rail_barRest);
    return rest_at_ >= 0 && stack_.back().screen == Screen::Np && !shown_.now.valid &&
           (now - rest_at_) % period >= 2 * ms;
}

void Style::press(int key, int64_t now)
{
    if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    int n = span_at(key);
    if (n < 0)
        return;
    int kin = ms_of(tok::rail_keyIn), khold = ms_of(tok::rail_keyHold), kout = ms_of(tok::rail_keyOut);
    int64_t& at = key_at_[(size_t)n];
    int64_t t = now - at;
    if (!runs(at, now, kin + khold + kout)) {
        at = now;
    } else if (t >= kin + khold) {
        fx left = kOne - soft(t - kin - khold, kout);
        int lo = 0, hi = kin;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (soft(mid, kin) < left)
                lo = mid + 1;
            else
                hi = mid;
        }
        at = now - lo;
    } else if (t >= kin) {
        at = now - kin;
    }
    if (n != line_span_ || !runs(line_at_, now, ms_of(tok::rail_lineMs) + ms_of(tok::rail_lineFade))) {
        line_span_ = n;
        line_at_ = now;
        line_fade_ = -1;
    }
    line_hold(now);
    seq_++;
}

void Style::volume(int dir, int pct, int64_t now)
{
    int n = kKnob ? 0 : span_at(dir < 0 ? board::kKeyVolDown : board::kKeyVolUp);
    if (n < 0)
        return;
    int out = ms_of(tok::rail_tabHold);
    if (tab_span_ < 0 || tab_in_ < 0 || now >= tab_last_ + out + ms_of(tok::rail_tabOut)) {
        tab_span_ = n;
        tab_in_ = now;
        tab_dx0_ = px_of(tok::rail_tabShift);
        tab_fade0_ = 0;
        tab_from_ = vol_from_ = -1;
        vol_ = level_to_ = pct;
        level_from_ = fx_int(pct);
        level_at_ = -1;
    } else {
        if (now >= tab_last_ + out) {
            tab_pose(now, tab_dx0_, tab_fade0_);
            tab_in_ = now;
        }
        if (dir != 0 && n != tab_span_) {
            tab_rect(now, tab_top0_, tab_bottom0_);
            tab_from_ = tab_span_;
            tab_span_ = n;
            tab_move_ = now;
        }
        if (dir != 0 && pct != vol_) {
            vol_from_ = vol_;
            vol_ = pct;
            roll_at_ = now;
        }
        if (dir != 0 && pct != level_to_) {
            int fms = ms_of(tok::rail_fillMs);
            fx q = runs(level_at_, now, fms)
                       ? curve(Curve::Level, fx_div(fx_int((int)(now - level_at_)), fx_int(fms)))
                       : kOne;
            level_from_ = fx_lerp(level_from_, fx_int(level_to_), q);
            level_to_ = pct;
            level_at_ = now;
        }
    }
    tab_last_ = now;
    if (log_info_on()) {
        int top = 0, bottom = 0;
        tab_rect(tab_move_ + ms_of(tok::rail_tabMove), top, bottom);
        log_info("funeos: style tab level %d span %d %d fill %d\n", vol_, top, bottom,
                 kScreen.y1 - kScreen.y1 * level_to_ / 100);
    }
    seq_++;
}

bool Style::toast(const std::string& title, const std::string& artist, int key, int64_t now)
{
    const Entry& to = dest();
    if (to.screen == Screen::Home || to.screen == Screen::Np ||
        (to.shared && (to.page == PageId::Bt || to.page == PageId::UsbDac)))
        return false;
    if (swap_ && (key == board::kKeyPrev || key == board::kKeyNext))
        key = key == board::kKeyPrev ? board::kKeyNext : board::kKeyPrev;
    int n = span_at(key);
    if (n < 0)
        return false;
    if (drawn_) {
        toast_title_ = title;
        toast_artist_ = artist;
    }
    const board::KeySpan& s = board::kKeySpans[(size_t)n];
    form_show(Form::Card, {s.top, s.bottom}, now);
    return true;
}

void Style::notice(const std::string& line, int64_t now)
{
    if (drawn_)
        notice_line_ = line;
    form_show(Form::Notice, {}, now);
}

void Style::hold(const std::string& title, const std::string& artist, int64_t now)
{
    if (drawn_) {
        hold_title_ = title;
        hold_artist_ = artist;
    }
    form_show(Form::Hold, board::kHoldSpan, now);
}

void Style::form_pose(const FormRun& r, int64_t now, int& a, int& b) const
{
    bool card = from_rail(r.kind);
    int away = card ? px_of(tok::rail_toastShift) : px_of(tok::rail_noticeY0) - px_of(tok::rail_noticeY1);
    int lag = card ? ms_of(tok::rail_toastLead) : 0;
    auto at = [&](int from, int to, int64_t t, int ms) {
        fx q = curve(card ? Curve::Soft : Curve::Sweep,
                     fx_div(fx_int((int)std::clamp<int64_t>(t, 0, ms)), fx_int(ms)));
        return fx_round(fx_lerp(fx_int(from), fx_int(to), q));
    };
    if (r.in_at < 0) {
        a = b = away;
        return;
    }
    int64_t out = form_out_at(r);
    if (now >= out) {
        int ms = card ? ms_of(tok::rail_toastOut) : ms_of(tok::rail_noticeOut);
        b = at(r.out_at >= 0 ? r.b0 : 0, away, now - out, ms);
        a = at(r.out_at >= 0 ? r.a0 : 0, away, now - out - lag, ms);
        return;
    }
    int ms = card ? ms_of(tok::rail_toastIn) : ms_of(tok::rail_noticeIn);
    a = at(r.a0, 0, now - r.in_at, ms);
    b = at(r.b0, 0, now - r.in_at - lag, ms);
}

Rect Style::form_rect(int64_t now) const
{
    if (form_.kind == Form::None || !form_.drawn || form_.in_at < 0 || now >= form_end(form_))
        return {};
    int a = 0, b = 0;
    form_pose(form_, now, a, b);
    if (form_.kind == Form::Notice)
        return Rect{kNoticeBar.x0, kNoticeBar.y0 + a, kNoticeBar.x1, kNoticeBar.y1 + a}.intersect(kNoticeBar);
    Rect c = toast_box(form_.span);
    Rect left{kScreen.x0, kScreen.y0, px_of(tok::rail_x0), kScreen.y1};
    return Rect{c.x0 + std::min(a, px_of(tok::rail_toastBarW) + b), c.y0, c.x1 + std::max(a, b), c.y1}.intersect(left);
}

void Style::form_ops(Frame& f, uint16_t first, int64_t now) const
{
    if (form_.kind == Form::None || !form_.drawn || form_.in_at < 0)
        return;
    const Roles& r = *roles_;
    const Pl& p = pl_[kPlText2];
    int a = 0, b = 0;
    form_pose(form_, now, a, b);
    if (form_.kind == Form::Notice) {
        Rect bar = kNoticeBar, s = form_slot(form_slot_of(Form::Notice));
        int x0 = px_of(tok::rail_contentX0), lh = fonts_.ascent(kNoticeLine.px) + fonts_.descent(kNoticeLine.px);
        int top = bar.y0 + (bar.y1 - bar.y0 - lh) / 2 + a;
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFormGround))) {
            o->src = Rect{bar.x0, bar.y0 + a, bar.x1, bar.y1 + a}.intersect(bar);
            o->rgb = r.card;
            o->clip = bar;
        }
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNoticeBar))) {
            o->src = Rect{bar.x0, bar.y0 + a, bar.x0 + px_of(tok::rail_noticeBarW), bar.y1 + a}.intersect(bar);
            o->rgb = r.accent;
            o->clip = bar;
        }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpFormText))) {
            o->layer = kStyText2;
            o->version = p.ver;
            o->stand = p.stand();
            o->src = s;
            o->xf = Xform::at(fx_int(x0 - s.x0), fx_int(top - s.y0));
            o->clip = bar;
        }
        return;
    }
    Rect c = toast_box(form_.span), s = form_slot(form_slot_of(form_.kind));
    int th = fonts_.ascent(kToastTitle.px) + fonts_.descent(kToastTitle.px);
    int ah = fonts_.ascent(kToastArtist.px) + fonts_.descent(kToastArtist.px);
    int top = c.y0 + (c.y1 - c.y0 - th - ah) / 2;
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFormLead))) {
        o->src = {c.x0 + a, c.y0, c.x1 + a, c.y1};
        o->rgb = r.accent;
    }
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFormGround))) {
        o->src = {c.x0 + px_of(tok::rail_toastBarW) + b, c.y0, c.x1 + b, c.y1};
        o->rgb = r.toast;
    }
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpFormText))) {
        int x = c.x0 + px_of(tok::rail_toastInset) + b;
        o->layer = kStyText2;
        o->version = p.ver;
        o->stand = p.stand();
        o->src = s;
        o->xf = Xform::at(fx_int(x - s.x0), fx_int(top - s.y0));
        o->clip = {c.x0 + b, c.y0, c.x1 + b, c.y1};
    }
}

int Style::veil(int64_t now) const
{
    int ms = px_of(tok::rail_veilMs);
    if (!runs(veil_at_, now, ms))
        return veil_to_;
    fx p = curve(Curve::Soft, fx_div(fx_int((int)(now - veil_at_)), fx_int(ms)));
    return fx_round(fx_lerp(fx_int(veil_from_), fx_int(veil_to_), p));
}

void Style::album_cover(Frame& f, uint16_t first) const
{
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpAlbumCell))) {
        Rect s = cell_rect(kCellAlbum), a = hero_art();
        o->layer = kStyArt;
        o->version = art_gen_;
        o->src = s;
        o->xf = Xform::at(fx_int(a.x0 - s.x0), fx_int(a.y0 - s.y0));
    }
}

void Style::list_ops(Frame& f, uint16_t first, int side, Rect band, int64_t t, bool ring, int64_t now) const
{
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), line = px_of(tok::rail_hairline);
    const Side& sd = sides_[side];
    Screen sc = (Screen)sd.screen;
    bool art = art_list(sd), album = sc == Screen::Album || sc == Screen::Playlist;
    uint16_t at = (uint16_t)(first + (album ? kOpAlbumRows : kOpRows)), layer = (uint16_t)(kStyL0 + side);
    auto meets = [&](int y0, int y1) { return y0 < band.y1 && y1 > band.y0; };
    Rect view{kScreen.x0, list_top(sd), px_of(tok::rail_x0), kScreen.y1};
    Rect ha = hero_art();
    if (album && meets(ha.y0, ha.y1))
        album_cover(f, first);
    int dx = 0, a = 256;
    auto arrive = [&](int k) {
        if (t < 0)
            return;
        int64_t from = ms_of(tok::rail_rowsFrom) + (int64_t)ms_of(tok::rail_rowsGap) * k;
        fx p = curve(Curve::Arrive, fx_div(fx_int((int)(t - from)), fx_int(ms_of(tok::rail_rowsMs))));
        dx = -fx_round(fx_mul(fx_int(px_of(tok::rail_rowsShift)), kOne - p));
        a = fx_round(fx_mul(fx_int(256), p));
    };
    auto hairline = [&](uint16_t id, int y) {
        if (Op* o = f.add(OpKind::Fill, id)) {
            o->src = {x0 + dx, y, x1 + dx, y + line};
            o->rgb = r.line;
            o->a = a;
            o->clip = view;
        }
    };
    int n = rows_shown(sd), per = art ? 3 : 2, first_r = first_row(sd);
    for (int k = first_r; k < n; k++) {
        int top = top_of(sd, k), bottom = top_of(sd, k + 1);
        arrive(k - first_r);
        if (!meets(top, bottom) || a <= 0)
            continue;
        uint16_t id = (uint16_t)(at + per * (k - first_r));
        Rect s = art ? art_slot(k % kArtSlots) : text_slot(k % kTextSlots);
        if (Op* o = f.add(OpKind::Quad, id)) {
            o->layer = layer;
            o->version = pl_[pl_of(layer)].ver;
            o->stand = pl_[pl_of(layer)].stand();
            o->src = s;
            o->xf = Xform::at(fx_int(dx - s.x0), fx_int(row_band(sd, k).y0 - s.y0));
            o->clip = Rect{kScreen.x0, top, kScreen.x1, bottom}.intersect(view);
            o->a = a;
        }
        if (!art) {
            if (t >= 0)
                hairline((uint16_t)(id + 1), top);
            continue;
        }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(id + 1))) {
            Rect c = cell_rect(sd.cell[k % kArtSlots]), ca = row_art(sd, k);
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = c;
            o->xf = Xform::at(fx_int(ca.x0 + dx - c.x0), fx_int(ca.y0 - c.y0));
            o->a = a;
            o->clip = view;
        }
        if (k && t >= 0)
            hairline((uint16_t)(id + 2), top);
    }
    if (t < 0 && sd.hairs)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(at + per - 1))) {
            o->layer = running() && side == move_.from ? kStyHairFrom : kStyHair;
            o->src = band;
            o->rgb = r.line;
            o->clip = view;
        }
    int end = top_of(sd, n);
    if (!art && t >= 0 && n && n == list_size(sd) && meets(end, end + line)) {
        arrive(n - 1 - first_r);
        if (a > 0)
            hairline((uint16_t)(at + per * (n - first_r)), end);
    }
    int fa = focus_a(now);
    if (side == front_ && press_row_ >= first_r && press_row_ < n && fa > 0)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFocus))) {
            o->src = focus_rect(sd, press_row_, 0);
            o->rgb = r.key;
            o->clip = view;
            o->a = fa;
        }
    if (!art)
        return;
    int ms = px_of(tok::rail_markFade), in = 256;
    if (ring && runs(mark_at_, now, ms)) {
        in = fx_round(fx_mul(fx_int(256), curve(Curve::Soft, fx_div(fx_int((int)(now - mark_at_)), fx_int(ms)))));
        for (int i = 0; i < mark_rings_; i++)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRingFills + i))) {
                o->src = mark_ring_[i];
                o->rgb = r.accent;
                o->a = 256 - in;
                o->clip = view;
            }
    }
    if (!sd.rings || !meets(sd.ring_box.y0, sd.ring_box.y1))
        return;
    if (ring || t < 0) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRing))) {
            o->layer = running() && side == move_.from ? kStyRingFrom : kStyRing;
            o->src = sd.ring_box;
            o->rgb = r.accent;
            o->a = in;
            o->clip = view;
        }
        return;
    }
    arrive(sd.ring_row);
    for (int i = 0; a > 0 && i < sd.rings; i++)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRingFills + i))) {
            o->src = {sd.ring[i].x0 + dx, sd.ring[i].y0, sd.ring[i].x1 + dx, sd.ring[i].y1};
            o->rgb = r.accent;
            o->a = a;
            o->clip = view;
        }
}

Style::HeroSrc Style::hero_src() const
{
    if (home_hold_.slot >= 0) {
        const Slot& s = slots_[home_hold_.slot];
        return {home_hold_.slot, home_hold_.cell, &s.now, s.pos, s.len, true};
    }
    return {line_slot_, tm_.to >= 0 ? tm_.hero_from : hero_cell_[0], &shown_.now, shown_.pos, shown_.len, false};
}

int Style::home_fold(const Side& sd, int& h) const
{
    int s = px64(sd.scroll), top = px_of(tok::rail_statusH), rows = px_of(tok::rail_homeItemsTop);
    int pitch = px_of(tok::rail_homeItemH);
    for (int i = 0; i < home_rows(); i++) {
        int a = rows + i * pitch;
        if (a - s < top && a + pitch - s > top) {
            h = a + pitch - s - top;
            return i;
        }
    }
    h = 0;
    return -1;
}

Rect Style::home_drawn(const Side& sd, Rect r) const
{
    int s = px64(sd.scroll), top = px_of(tok::rail_statusH), pitch = px_of(tok::rail_homeItemH), h = 0;
    int i = home_fold(sd, h), a = px_of(tok::rail_homeItemsTop) + i * pitch;
    if (i >= 0 && r.y0 >= a && r.y1 <= a + pitch) {
        if (256 * h / pitch == 0)
            return {};
        return Rect{r.x0, top + (r.y0 - a) * h / pitch, r.x1, top + (r.y1 - a) * h / pitch}.intersect(kScreen);
    }
    return Rect{r.x0, r.y0 - s, r.x1, r.y1 - s}.intersect({kScreen.x0, s ? top : kScreen.y0, kScreen.x1, kScreen.y1});
}

int Style::recent_parts(int64_t now, RecentPart* out) const
{
    int n = 0;
    auto rest = [&](const Songs& s, int a) {
        for (int i = 0; i < kRecentCells && n < kRecentDraws; i++)
            if (int c = cell_of(s[i]); c >= 0 && a > 0)
                out[n++] = {s[i], recent_art(i), cell_rect(c), kOne, a};
    };
    if (!rm_.on || rm_.at < 0) {
        rest(shown_.home.songs, 256);
        return n;
    }
    int64_t t = rm_.frozen >= 0 ? rm_.frozen : now;
    int strip = ms_of(tok::rail_stripMs), fade = ms_of(tok::rail_markFade);
    if (rm_.fade) {
        if (!rm_.swapped)
            rest(rm_.from, 256 - fx_round(fx_mul(fx_int(256), soft(std::clamp<int64_t>(t - rm_.at, 0, fade), fade))));
        else if (rm_.in >= 0)
            rest(rm_.to, fx_round(fx_mul(fx_int(256), soft(std::clamp<int64_t>(t - rm_.in, 0, fade), fade))));
        return n;
    }
    fx p = soft(std::clamp<int64_t>(t - rm_.at, 0, strip), strip);
    int pitch = px_of(tok::rail_recentPitch), span = px_of(tok::rail_contentX1) - px_of(tok::rail_contentX0);
    int row = kRecentAcross * pitch;
    for (int j = 0; j < rm_.n; j++) {
        int c = cell_of(rm_.song[j]);
        if (c < 0)
            continue;
        Rect cr = cell_rect(c);
        if (j == rm_.shrink) {
            fx sc = kOne - std::min(kOne, rm_.rate * p);
            if (sc > 0 && n < kRecentDraws)
                out[n++] = {rm_.song[j], recent_art(rm_.place0[j]), cr, sc, 256};
            continue;
        }
        int u = fx_round(fx_lerp(fx_int(rm_.place0[j] * pitch), fx_int(rm_.place1[j] * pitch), p));
        for (int r = 0; r < kRecentCells / kRecentAcross && n < kRecentDraws; r++) {
            int r0 = r * row, lo = std::max(u, r0), hi = std::min(u + kRecentSide, r0 + span);
            if (lo >= hi)
                continue;
            Rect a = recent_art(r * kRecentAcross);
            out[n++] = {rm_.song[j],
                        {a.x0 + lo - r0, a.y0, a.x0 + hi - r0, a.y1},
                        {cr.x0 + lo - u, cr.y0, cr.x0 + hi - u, cr.y1},
                        kOne,
                        256};
        }
    }
    return n;
}

Rect Style::part_rect(const Side& sd, const RecentPart& p) const
{
    if (p.scale == kOne)
        return home_drawn(sd, p.at);
    int w = fx_round(fx_mul(fx_int(kRecentSide), p.scale)), cx = (p.at.x0 + p.at.x1) / 2, cy = (p.at.y0 + p.at.y1) / 2;
    return home_drawn(sd, {cx - w / 2, cy - w / 2, cx - w / 2 + w, cy - w / 2 + w});
}

void Style::home_page(Frame& f, uint16_t first, int side, Rect band) const
{
    const Side& sd = sides_[side];
    int s = px64(sd.scroll), top = px_of(tok::rail_statusH), pitch = px_of(tok::rail_homeItemH), h = 0;
    auto page = [&](uint16_t id, Rect at, int dy) {
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + id))) {
            o->layer = (uint16_t)(kStyP0 + side);
            o->version = pl_[side].ver;
            o->stand = pl_[side].stand();
            o->src = {at.x0, at.y0 - dy, at.x1, at.y1 - dy};
            o->blend = Blend::Ground;
            if (dy) {
                o->xf = Xform::at(0, fx_int(dy));
                o->clip = at;
            }
        }
    };
    auto ground = [&](uint16_t id, Rect at) {
        if (Op* o = at.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + id))) {
            o->src = at;
            o->rgb = roles_->dark;
        }
    };
    if (!s) {
        page(kOpPage, band, 0);
        return;
    }
    int i = home_fold(sd, h), a = px_of(tok::rail_homeItemsTop) + i * pitch;
    int body = i >= 0 ? a + pitch - s : std::max(top, top - s);
    page(kOpPage, band.intersect({kScreen.x0, kScreen.y0, kScreen.x1, top}), 0);
    page(kOpHomeBody, band.intersect({kScreen.x0, body, kScreen.x1, kScreen.y1 - s}), -s);
    ground(kOpHomeGround, band.intersect({kScreen.x0, std::max(body, kScreen.y1 - s), kScreen.x1, kScreen.y1}));
    if (s < 0)
        ground(kOpFoldGround, band.intersect({kScreen.x0, top, kScreen.x1, body}));
    if (i < 0)
        return;
    Rect fold = band.intersect({kScreen.x0, top, kScreen.x1, body});
    ground(kOpFoldGround, fold);
    if (Op* o = fold.empty() ? nullptr : f.add(OpKind::Quad, (uint16_t)(first + kOpFold))) {
        o->layer = (uint16_t)(kStyP0 + side);
        o->version = pl_[side].ver;
        o->stand = pl_[side].stand();
        o->src = {kScreen.x0, a, kScreen.x1, a + pitch};
        o->xf = Xform::at(0, fx_int(-s));
        o->clip = fold;
        o->a = 256 * h / pitch;
        double k = (double)h / pitch;
        const double m[9] = {1, 0, 0, 0, k, top - a * k, 0, 0, 1};
        if (const Hom* hm = f.homography(m)) {
            o->xf = Xform::homography(hm);
            o->sample = Sample::Linear;
        }
    }
}

void Style::home_ops(Frame& f, uint16_t first, int side, int64_t now, bool live) const
{
    const Roles& r = *roles_;
    const Side& sd = sides_[side];
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), tx = px_of(tok::rail_homeTextX);
    int dy = -px64(sd.scroll), top = px_of(tok::rail_homeCoverY) + dy;
    Rect view = dy ? Rect{kScreen.x0, px_of(tok::rail_statusH), kScreen.x1, kScreen.y1} : kScreen;
    auto at = [&](Rect a) { return Rect{a.x0, a.y0 + dy, a.x1, a.y1 + dy}; };
    HeroSrc hs = hero_src();
    Rect slot = hero_slot(hs.slot);
    Rect text = Rect{tx, top, tx + slot.x1 - slot.x0, top + slot.y1 - slot.y0}.intersect(view);
    if (Op* o = tm_.at < 0 && !text.empty() ? f.add(OpKind::Quad, (uint16_t)(first + kOpHeroText)) : nullptr) {
        o->layer = kStyText2;
        o->version = pl_[pl_of(kStyText2)].ver;
        o->stand = pl_[pl_of(kStyText2)].stand();
        o->src = slot;
        o->xf = Xform::at(fx_int(tx - slot.x0), fx_int(top - slot.y0));
        o->clip = text;
    }
    Rect art = at(hero_art());
    if (hs.now->phone && !hs.now->phone_key)
        square_ops(f, (uint16_t)(first + kOpHeroCell), (uint16_t)(first + kOpHeroName), art, side, view);
    else if (!cells_[hs.cell].lost && !art.intersect(view).empty())
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpHeroCell))) {
            Rect s = cell_rect(hs.cell);
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = s;
            o->xf = Xform::at(fx_int(art.x0 - s.x0), fx_int(art.y0 - s.y0));
            o->clip = view;
        }
    if (int a = art.intersect(view).empty() ? 0 : hs.held ? home_hold_.veil : veil(now))
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHeroVeil))) {
            o->src = art;
            o->rgb = r.dark;
            o->a = a;
            o->clip = view;
        }
    int y = px_of(tok::rail_homeProgressY) + dy, h = px_of(tok::rail_homeProgressH);
    Rect track{tx, y, x1, y + h};
    bool seen = !track.intersect(view).empty();
    if (Op* o = tm_.at < 0 && seen ? f.add(OpKind::Fill, (uint16_t)(first + kOpTrack)) : nullptr) {
        o->src = track;
        o->rgb = r.line;
        o->clip = view;
    }
    if (tm_.at < 0 && seen && fill_px(hs.pos, hs.len, kHomeSpan) > 0)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFill))) {
            o->src = {tx, y, tx + fill_px(hs.pos, hs.len, kHomeSpan), y + h};
            o->rgb = r.key;
            o->clip = view;
        }
    if (!hs.now->valid && seen)
        bar_ops(f, (uint16_t)(first + kOpFill), track, track.intersect(view), live ? bar_time(side, now) : -1);
    int rows = px_of(tok::rail_homeItemsTop) + dy, pitch = px_of(tok::rail_homeItemH);
    int line = px_of(tok::rail_hairline);
    for (int i = 0; i < home_rows(); i++)
        if (Op* o = Rect{x0, rows + i * pitch, x1, rows + i * pitch + line}.intersect(view).empty()
                        ? nullptr
                        : f.add(OpKind::Fill, (uint16_t)(first + kOpHairlines + i))) {
            o->src = {x0, rows + i * pitch, x1, rows + i * pitch + line};
            o->rgb = r.line;
            o->clip = view;
        }
    int fa = focus_a(now);
    Rect bar = side == front_ && press_row_ >= 0 && press_row_ < home_rows() && fa > 0
                   ? focus_rect(sd, press_row_, 0)
                   : Rect{};
    if (Op* o = bar.empty() ? nullptr : f.add(OpKind::Fill, (uint16_t)(first + kOpFocus))) {
        o->src = bar;
        o->rgb = r.key;
        o->a = fa;
    }
    RecentPart parts[kRecentDraws];
    for (int i = 0, n = recent_parts(now, parts); i < n; i++) {
        const RecentPart& p = parts[i];
        Rect a = at(p.at), s = p.src;
        if (a.intersect(view).empty())
            continue;
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpRecent + i))) {
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = s;
            o->xf = Xform::at(fx_int(a.x0 - s.x0), fx_int(a.y0 - s.y0));
            o->a = p.a;
            o->clip = view;
            if (p.scale != kOne) {
                fx half = fx_mul(fx_int(kRecentSide / 2), p.scale);
                fx x = fx_int((a.x0 + a.x1) / 2) - half, y = fx_int((a.y0 + a.y1) / 2) - half;
                o->xf = Xform::at(x - fx_mul(p.scale, fx_int(s.x0)), y - fx_mul(p.scale, fx_int(s.y0)));
                o->xf.scale = p.scale;
                o->sample = Sample::Linear;
            }
        }
    }
    if (!live || held_still_ || busy() || rm_.on || rest_at_ < 0 || side != front_)
        return;
    int64_t t = now - rest_at_ - ms_of(tok::rail_sweepFirst);
    int every = ms_of(tok::rail_sweepEvery), sms = ms_of(tok::rail_sweepMs), shown[kRecentCells] = {}, count = 0;
    for (int i = 0; i < kRecentCells; i++) {
        Rect a = at(recent_art(i));
        if (shown_.home.songs[i] != kNone && same_rect(a.intersect(view), a))
            shown[count++] = i;
    }
    if (t < 0 || count == 0 || t % every >= sms)
        return;
    Rect a = at(recent_art(shown[(int)(t / every % count)]));
    fx q = curve(Curve::Level, fx_div(fx_int((int)(t % every)), fx_int(sms)));
    int sy = a.y0 + kRecentSide - fx_round(fx_mul(fx_int(2 * kRecentSide), q));
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpSweep))) {
        o->src = {a.x0, sy, a.x1, sy + px_of(tok::rail_sweepH)};
        o->rgb = r.light;
        o->a = fx_round(fx_mul(fx_int(256), tok::rail_sweepA));
        o->clip = a;
    }
}

void Style::square_ops(Frame& f, uint16_t cell, uint16_t name, Rect r, int side, Rect view) const
{
    if (Op* o = f.add(OpKind::Fill, cell)) {
        o->src = r;
        o->rgb = roles_->card;
        o->clip = view;
    }
    if (Op* o = r.intersect(view).empty() ? nullptr : f.add(OpKind::Quad, name)) {
        Rect s = text_slot(0);
        o->layer = (uint16_t)(kStyL0 + side);
        o->version = pl_[pl_of(o->layer)].ver;
        o->stand = pl_[pl_of(o->layer)].stand();
        o->src = s;
        o->xf = Xform::at(fx_int(-s.x0), fx_int((r.y0 + r.y1) / 2 - kTextSlotH / 2 - s.y0));
        o->clip = r.intersect(view);
    }
}

int Style::home_rows() const { return kHomeRows - (shown_.home.lists ? 0 : 1) - (shown_.home.books ? 0 : 1); }

int Style::home_end() const { return px_of(tok::rail_homeItemsTop) + home_rows() * px_of(tok::rail_homeItemH); }

int Style::home_at(int row) const
{
    if (!shown_.home.lists && row >= kListsRow)
        row++;
    if (!shown_.home.books && row >= kBooksRow)
        row++;
    return row;
}

int Style::home_lines(HomeLine* out) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    int rows = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH);
    int base = px_of(tok::rail_homeLabelBaseline), n = 0;
    for (int i = 0; i < home_rows(); i++)
        out[n++] = {kHomeItems[home_at(i)], kHomeLabel, x0, rows + i * pitch + base, false, false};
    out[n++] = {shown_.home.music.c_str(), kHomeCount, x1, rows + base, true, true};
    if (recent_label())
        out[n++] = {kRecent, kRecentLabel, x0, home_end() + px_of(tok::rail_recentLabelDrop), false, true};
    return n;
}

int Style::home_boxes(Rect* out, int* ink) const
{
    HomeLine ls[kHomeLines];
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), k = 0;
    for (int i = 0, n = home_lines(ls); i < n; i++) {
        if (!*ls[i].text)
            continue;
        out[k] = line_box(x0, x1, ls[i].base, ls[i].st.px, 0);
        if (ink)
            ink[k] = ls[i].right ? ls[i].x : ls[i].x + (fonts_.width64(ls[i].st, ls[i].text) + 63) / 64;
        k++;
    }
    return k;
}

bool Style::label_at(int side, int row, Rect& box, Rect& at) const
{
    const Side& sd = sides_[side];
    if (sd.screen == (int)Screen::Home) {
        HomeLine ls[kHomeLines];
        if (row < 0 || row >= std::min(home_lines(ls), home_rows() - 1))
            return false;
        const HomeLine& l = ls[row];
        int h = 0, s = px64(sd.scroll);
        box = line_box(l.x, l.x + (fonts_.width64(l.st, l.text) + 63) / 64, l.base, l.st.px, 0);
        at = {box.x0, box.y0 - s, box.x1, box.y1 - s};
        return home_fold(sd, h) != row && at.y0 >= (s ? px_of(tok::rail_statusH) : kScreen.y0) &&
               at.y1 <= kScreen.y1;
    }
    bool art = art_list(sd);
    Item it;
    if ((!art && !text_list(sd)) || row < first_row(sd) || row >= rows_shown(sd) || !list_item(sd, row, it) ||
        it.tracked)
        return false;
    Rect s = art ? art_slot(row % kArtSlots) : text_slot(row % kTextSlots);
    RowFit rf = row_fit(sd, it, art || it.value.empty() ? 0 : fonts_.width64(kTextValue, it.value.c_str()));
    int base = art ? s.y0 - kArtSlotDy + px_of(tok::rail_artTitleBaseline)
                   : s.y0 - kTextSlotDy + px_of(tok::rail_textBaseline);
    int dy = row_band(sd, row).y0 - s.y0;
    box = line_box(rf.x, rf.x + (fonts_.width64(rf.title, rf.line.c_str()) + 63) / 64, base, rf.title.px, 0);
    at = {box.x0, box.y0 + dy, box.x1, box.y1 + dy};
    return !rf.line.empty() && at.y0 >= list_top(sd) && at.y1 <= kScreen.y1;
}

std::string Style::header_fit(const std::string& word, int count64) const
{
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    std::vector<std::string> lines;
    fit(kHeaderWord, word, x1 * 64 - x0 * 64 - (count64 ? count64 + px_of(tok::rail_trackTitleGap) * 64 : 0), 1, lines);
    return lines.empty() ? std::string() : lines[0];
}

std::string Style::header_line(const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count))
        return {};
    return header_fit(word, count.empty() ? 0 : fonts_.width64(kHeaderCount, count.c_str()));
}

Rect Style::header_box(const Side& sd) const
{
    std::string line = header_line(sd);
    if (line.empty())
        return {};
    int x0 = px_of(tok::rail_contentX0), x1 = x0 + (fonts_.width64(kHeaderWord, line.c_str()) + 63) / 64;
    return line_box(x0, x1, px_of(tok::rail_headerBaseline), kHeaderWord.px, 0);
}

Rect Style::count_box(const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count) || count.empty())
        return {};
    int x1 = px_of(tok::rail_contentX1), x0 = x1 - (fonts_.width64(kHeaderCount, count.c_str()) + 63) / 64;
    return line_box(x0, x1, px_of(tok::rail_headerBaseline), kHeaderCount.px, 0);
}

Rect Style::empty_box(const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count) || count.empty() || list_size(sd))
        return {};
    bool art = art_list(sd);
    TextStyle none{Weight::StyleRegular, px_of(art ? tok::rail_artSub : tok::rail_textValue)};
    std::string empty = empty_word((Screen)sd.screen);
    int x0 = px_of(tok::rail_contentX0), x1 = x0 + (fonts_.width64(none, empty.c_str()) + 63) / 64;
    int base = row_top(sd, 0) + px_of(art ? tok::rail_artTitleBaseline : tok::rail_textBaseline);
    return line_box(x0, x1, base, none.px, 0);
}

void Style::title_ops(Frame& f, uint16_t first, int64_t t, int64_t now, bool live) const
{
    int ms = ms_of(tok::rail_growMs);
    if (t < ms) {
        side_ops(f, first, grow_from(), kScreen, -1, move_.kind == Kind::Fall, now, live);
        fade_ops(f, (uint16_t)(first + kOpPageFade), t);
        label_ops(f, first, t);
        return;
    }
    side_ops(f, first, grow_to(), kScreen, t - ms + ms_of(tok::rail_rowsFrom), false, now, live);
    fx p = curve(Curve::Arrive, fx_div(fx_int((int)(t - ms)), fx_int(ms_of(tok::rail_rowsMs))));
    int a = 256 - fx_round(fx_mul(fx_int(256), p));
    const Rect boxes[] = {move_.count, move_.empty};
    for (size_t i = 0; i < std::size(boxes); i++)
        if (Op* o = a > 0 && !boxes[i].empty() ? f.add(OpKind::Fill, (uint16_t)(first + kOpHeadFade + i)) : nullptr) {
            o->src = boxes[i];
            o->rgb = roles_->dark;
            o->a = a;
        }
}

void Style::label_ops(Frame& f, uint16_t first, int64_t t) const
{
    int len = ms_of(tok::rail_growMs);
    fx p = curve(Curve::Sweep, fx_div(fx_int((int)std::min<int64_t>(t, len)), fx_int(len)));
    Rect s = move_.src, d = move_.dst, b = move_.box;
    if (b.empty())
        return;
    int dy = kHeadBase - px_of(tok::rail_headerBaseline), in = fx_round(fx_mul(fx_int(256), p));
    fx x = fx_lerp(fx_int(s.x0), fx_int(d.x0), p), y = fx_lerp(fx_int(s.y0), fx_int(d.y0), p);
    fx h = fx_lerp(fx_int(s.y1 - s.y0), fx_int(d.y1 - d.y0), p);
    auto word = [&](uint16_t id, uint16_t layer, Rect box, int a) {
        fx scale = fx_div(h, fx_int(box.y1 - box.y0));
        if (Op* o = a > 0 ? f.add(OpKind::Quad, (uint16_t)(first + id)) : nullptr) {
            o->layer = layer;
            o->version = pl_[pl_of(layer)].ver;
            o->stand = pl_[pl_of(layer)].stand();
            o->src = box;
            o->xf = Xform::at(x - fx_mul(scale, fx_int(box.x0)), y - fx_mul(scale, fx_int(box.y0)));
            o->xf.scale = scale;
            o->sample = Sample::Linear;
            o->a = a;
        }
    };
    word(kOpLabel, move_.layer, b, 256 - in);
    word(kOpHeader, (uint16_t)(kStyL0 + grow_to()), {d.x0, d.y0 + dy, d.x1, d.y1 + dy}, in);
}

Rect Style::row_band(const Side& sd, int k) const
{
    bool art = art_list(sd);
    int y = top_of(sd, k) + (art ? kArtSlotDy : kTextSlotDy);
    return {kScreen.x0, y, kPortraitW, y + (art ? kArtSlotH : kTextSlotH)};
}

Style::RowFit Style::row_fit(const Side& sd, const Item& it, int right64) const
{
    bool art = art_list(sd), tracked = !art && it.tracked;
    int x1 = px_of(tok::rail_contentX1), gap = px_of(tok::rail_trackTitleGap);
    RowFit rf;
    rf.title = {Weight::StyleSemiBold,
                px_of(art ? tok::rail_artTitle : tracked ? tok::rail_trackTitle : tok::rail_textTitle)};
    rf.sub = {Weight::StyleRegular, px_of(tok::rail_artSub)};
    rf.x = art ? px_of(tok::rail_artTextX) : tracked ? sd.track_x : px_of(tok::rail_contentX0);
    int w64 = (x1 - rf.x) * 64 - (tracked || right64 ? right64 + gap * 64 : 0);
    std::vector<std::string> lines;
    fit(rf.title, it.title, w64, 1, lines);
    if (!lines.empty())
        rf.line = lines[0];
    if (!art)
        return rf;
    fit(rf.sub, it.sub, w64, 1, lines);
    if (!lines.empty())
        rf.sub_line = lines[0];
    return rf;
}

int Style::row_ink(const Side& sd, int row) const
{
    int& x = sd.ink_x[row & 1];
    if (std::exchange(sd.ink_row[row & 1], row) == row)
        return x;
    Item it;
    if (!list_item(sd, row, it)) {
        x = px_of(tok::rail_contentX0);
    } else if (!art_list(sd) && (it.tracked || !it.value.empty())) {
        x = px_of(tok::rail_contentX1);
    } else {
        RowFit rf = row_fit(sd, it, 0);
        int w64 = std::max(fonts_.width64(rf.title, rf.line.c_str()), fonts_.width64(rf.sub, rf.sub_line.c_str()));
        x = rf.x + (w64 + 63) / 64;
    }
    return x;
}

void Style::line_hold(int64_t now)
{
    if (!running() || line_span_ < 0 || line_fade_ >= 0 ||
        !runs(line_at_, now, ms_of(tok::rail_lineMs) + ms_of(tok::rail_lineFade)))
        return;
    const board::KeySpan& s = board::kKeySpans[(size_t)line_span_];
    bool own = move_.at - line_at_ >= ms_of(tok::rail_lineMs);
    if (!own && line_left(s, true) < px_of(tok::rail_x0))
        return;
    line_fade_ = std::max(move_.at, line_at_);
    line_left_ = line_left(s, false);
    line_own_ = own;
}

int Style::held_left() const
{
    if (running() && move_.at <= line_fade_)
        return line_left_;
    return std::max(line_left(board::kKeySpans[(size_t)line_span_], true), line_left_);
}

int Style::line_left(const board::KeySpan& s, bool both) const
{
    int h = px_of(tok::rail_lineH), n = 0, x0 = px_of(tok::rail_contentX0);
    Rect b[kLineBoxes];
    int ink[kLineBoxes] = {};
    bool arts[kLineBoxes] = {};
    auto boxes = [&](int side) {
        const Side& sd = sides_[side];
        Rect t[kSetBoxes];
        int e[kSetBoxes] = {}, row = -1;
        auto add = [&](int k) {
            for (int i = 0; i < k && n < (int)std::size(b); i++, n++) {
                b[n] = t[i];
                ink[n] = e[i];
                arts[n] = false;
            }
        };
        auto art = [&](Rect a) {
            t[0] = a;
            e[0] = a.x1;
            int at = n;
            add(1);
            if (n > at)
                arts[at] = true;
        };
        bool np = sd.screen == (int)Screen::Np, home = sd.screen == (int)Screen::Home;
        bool page = sd.screen == (int)Screen::Album || sd.screen == (int)Screen::Playlist;
        int start = n;
        if (np || home) {
            add(track_boxes(slots_[home ? hero_src().slot : line_slot_], np, t, row, e));
            if (tm_.at >= 0)
                add(track_boxes(slots_[tm_.to], np, t, row, e));
            art(np ? np_art() : hero_art());
        }
        if (home) {
            add(home_boxes(t, e));
            for (int k = start; k < n; k++)
                b[k] = home_drawn(sd, b[k]);
            RecentPart parts[kRecentDraws];
            for (int i = 0, count = recent_parts(frame_now_, parts); i < count; i++)
                art(part_rect(sd, parts[i]));
        }
        if (page) {
            add(page_boxes(sd, t, e));
            art(hero_art());
        }
        if (!art_list(sd) && !text_list(sd))
            return;
        for (int k = first_row(sd); k < rows_shown(sd); k++) {
            t[0] = row_band(sd, k);
            e[0] = x0;
            add(1);
            if (art_list(sd))
                art(row_art(sd, k));
        }
    };
    boxes(front_);
    if (both && running())
        boxes(1 - front_);
    int left = x0, g = px_of(tok::rail_x0) - px_of(tok::rail_contentX1), y0 = key_mid({s.top, s.bottom}) - h / 2;
    bool text = false;
    for (int i = 0; i < n; i++)
        if (y0 + h > b[i].y0 && y0 < b[i].y1) {
            left = std::max(left, ink[i] + g);
            text = text || !arts[i];
        }
    for (int side : {front_, both && running() ? 1 - front_ : front_}) {
        const Side& sd = sides_[side];
        if (!art_list(sd) && !text_list(sd))
            continue;
        for (int k = first_row(sd); k < rows_shown(sd); k++) {
            Rect band = row_band(sd, k);
            if (y0 + h > band.y0 && y0 < band.y1)
                left = std::max(left, row_ink(sd, k) + g);
        }
    }
    if (!text)
        left = x0;
    return left;
}

void Style::rail_ops(Frame& f, uint16_t first, int64_t now, bool live) const
{
    const Roles& r = *roles_;
    int rx0 = px_of(tok::rail_x0), rx1 = px_of(tok::rail_x1);
    int lms = ms_of(tok::rail_lineMs), lfade = ms_of(tok::rail_lineFade);
    if (line_span_ >= 0 && runs(line_at_, now, lms + lfade)) {
        const board::KeySpan& s = board::kKeySpans[(size_t)line_span_];
        int64_t t = now - line_at_;
        int left = 0, c = key_mid({s.top, s.bottom}), h = px_of(tok::rail_lineH), fade = 256;
        if (line_fade_ < 0) {
            left = line_left(s, true);
        } else {
            int vms = ms_of(tok::rail_veilMs);
            int64_t mt = std::clamp<int64_t>(now - line_fade_, 0, vms);
            if (!line_own_)
                fade = fx_round(fx_mul(fx_int(256), kOne - curve(Curve::Soft, fx_div(fx_int((int)mt), fx_int(vms)))));
            left = held_left();
        }
        fx q = curve(Curve::Sweep, fx_div(fx_int((int)t), fx_int(lms)));
        int w = fx_round(fx_mul(fx_int(std::max(rx0 - left, 0)), q));
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpKeyLine))) {
            o->src = {rx0 - w, c - h / 2, rx0, c + h / 2};
            o->rgb = r.accent;
            o->a = (t < lms ? 256 : fx_round(fx_mul(fx_int(256), kOne - soft(t - lms, lfade)))) * fade / 256;
        }
    }
    form_ops(f, first, now);
    int thold = ms_of(tok::rail_tabHold), tout = ms_of(tok::rail_tabOut), fade = 0;
    if (tab_span_ >= 0 && tab_in_ >= 0 && now < tab_last_ + thold + tout) {
        int tx0 = px_of(tok::rail_volTabX0), dx = 0, top = 0, bottom = 0;
        tab_pose(now, dx, fade);
        tab_rect(now, top, bottom);
        Rect clip{tx0, top, rx0, bottom};
        int row = (top + bottom) / 2 - kMarkH / 2;
        Rect digits = Rect{tx0, row, rx0, row + kMarkH}.intersect(clip);
        uint16_t id = first;
        if (Op* o = f.add(OpKind::Group, (uint16_t)(first + kOpTab)))
            o->clip = clip;
        if (Op* o = f.add(OpKind::Fill, id++)) {
            o->src = {tx0 + dx, top, rx0 + dx, bottom};
            o->rgb = r.rail;
        }
        auto number = [&](int v, int dy) {
            std::string s = std::to_string(v);
            int w64 = 0, y = row + dy;
            for (char ch : s)
                w64 += digit_w64_[ch - '0'];
            int pen = (px_of(tok::rail_volNumberCx) + dx) * 64 - w64 / 2;
            for (char ch : s) {
                int a = digit_w64_[ch - '0'], x = (pen - (kDigitW * 64 - a) / 2 + 32) >> 6;
                pen += a;
                if (Op* o = f.add(OpKind::Quad, id++)) {
                    Rect m = digit_rect(ch - '0');
                    o->layer = kStyMark;
                    o->version = mark_gen_;
                    o->src = m;
                    o->xf = Xform::at(fx_int(x - m.x0), fx_int(y - m.y0));
                    o->rgb = r.key;
                    o->clip = digits;
                }
            }
        };
        int rms = ms_of(tok::rail_rollMs);
        if (digits_ && vol_from_ >= 0 && runs(roll_at_, now, rms)) {
            fx q = curve(Curve::Roll, fx_div(fx_int((int)(now - roll_at_)), fx_int(rms)));
            int up = vol_ > vol_from_ ? 1 : -1, step = fx_round(fx_mul(fx_int(kMarkH), q));
            number(vol_from_, -up * step);
            number(vol_, up * (kMarkH - step));
        } else if (digits_ && vol_ >= 0) {
            number(vol_, 0);
        }
        f.add(OpKind::End, 0);
    }
    f.add(OpKind::Group, (uint16_t)(first + kOpRail));
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailGround))) {
        o->src = {rx0, kScreen.y0, rx1, kScreen.y1};
        o->rgb = r.rail;
    }
    if (live && !held_still_ && rest_at_ >= 0 && !busy() && stack_.back().screen == Screen::Home) {
        int ia = fx_round(fx_mul(fx_int(256), tok::rail_idleA));
        int64_t travel = kScreen.y1 + px_of(tok::rail_idleBand3);
        for (int j = 0; j < kIdleBands; j++) {
            const IdleBand& b = idle_[j];
            int64_t age = now - b.at;
            if (b.at < 0 || age < 0 || age >= b.rise)
                continue;
            int y = kScreen.y1 - (int)(travel * age / b.rise);
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailIdle + j))) {
                o->src = {rx0, y, rx1, y + b.h};
                o->rgb = r.key;
                o->a = ia;
            }
        }
    }
    int ms = px_of(tok::rail_turnMs), gx = px_of(tok::rail_glyphX0);
    bool turn = runs(turn_at_, now, ms);
    double p = turn ? curve(Curve::Soft, fx_div(fx_int((int)(now - turn_at_)), fx_int(ms))) / 65536.0 : 1;
    double deg = tok::rail_turnDeg / 65536.0, out = tok::rail_turnOut / 65536.0, in = tok::rail_turnIn / 65536.0;
    int64_t mfade = ms_of(tok::rail_markFade);
    int under = 256;
    if (scrub_on_ && letters_)
        under = 256 - (int)(std::clamp<int64_t>(now - scrub_in_, 0, mfade) * 256 / mfade);
    else if (letters_ && scrub_out_ >= 0 && now < scrub_out_ + mfade)
        under = (int)(std::clamp<int64_t>(now - scrub_out_, 0, mfade) * 256 / mfade);
    auto glyph = [&](uint16_t id, int mark, int y, double turn_deg, double scale, int a, uint32_t rgb, Rect clip) {
        Op* o = f.add(OpKind::Quad, (uint16_t)(first + id));
        if (!o)
            return;
        Rect m = mark_rect(mark);
        o->layer = kStyMark;
        o->version = mark_gen_;
        o->src = m;
        o->xf = Xform::at(fx_int(gx - m.x0), fx_int(y - m.y0));
        o->rgb = rgb;
        o->sample = Sample::Nearest;
        o->a = a * under / 256;
        o->clip = clip;
        if (turn_deg == 0 && scale == 1)
            return;
        double th = turn_deg * M_PI / 180, c = scale * std::cos(th), n = scale * std::sin(th);
        double cx = (m.x0 + m.x1) / 2.0, cy = (m.y0 + m.y1) / 2.0, x = gx - m.x0 + cx, yc = y - m.y0 + cy;
        const double h[9] = {c, -n, x - c * cx + n * cy, n, c, yc - n * cx - c * cy, 0, 0, 1};
        if (const Hom* hm = f.homography(h)) {
            o->xf = Xform::homography(hm);
            o->sample = Sample::Linear;
        }
    };
    int now_mark = shown_.playing ? kMarkPause : kMarkPlay, was = shown_.playing ? kMarkPlay : kMarkPause;
    const int marks[] = {swap_ ? kMarkPrev : kMarkNext, turn ? was : now_mark, swap_ ? kMarkNext : kMarkPrev};
    constexpr size_t kGlyphs = std::size(kGlyphKeys);
    int ys[kGlyphs] = {}, as[kGlyphs] = {};
    double degs[kGlyphs] = {}, scales[kGlyphs] = {};
    Rect rail{rx0, kScreen.y0, rx1, kScreen.y1}, fill;
    if (fade > 0) {
        int fms = ms_of(tok::rail_fillMs);
        fx lv = fx_int(level_to_);
        if (runs(level_at_, now, fms)) {
            fx q = curve(Curve::Level, fx_div(fx_int((int)(now - level_at_)), fx_int(fms)));
            lv = fx_lerp(level_from_, fx_int(level_to_), q);
        }
        fill = Rect{rx0, kScreen.y1 - (int)((int64_t)kScreen.y1 * lv / 100 >> kFxBits), rx1, kScreen.y1};
    }
    auto fill_op = [&] {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailFill))) {
            o->src = fill;
            o->rgb = r.fill;
            o->a = r.fill_a * fade / 256;
        }
    };
    if (kKnob && fade > 0)
        fill_op();
    auto ink = [&](int y) { return kKnob && fade > 0 && fill.y0 < y + kMarkSide / 2 ? r.on_key : r.key; };
    for (size_t i = 0; i < kGlyphs; i++) {
        const board::KeySpan& s = board::kKeySpans[(size_t)span_at(kGlyphKeys[i])];
        bool old = turn && i == 1;
        const Pose& w = turn_from_;
        ys[i] = key_mid({s.top, s.bottom}) - kMarkSide / 2;
        degs[i] = old ? w.deg + (-deg - w.deg) * p : 0;
        scales[i] = old ? w.scale + (out - w.scale) * p : 1;
        as[i] = old ? (int)std::lround(w.a * (1 - p)) : 256;
        glyph((uint16_t)(kRailGlyphs + i), marks[i], ys[i], degs[i], scales[i], as[i], ink(ys[i]), kScreen);
    }
    if (turn)
        glyph(kRailTurn, now_mark, ys[1], deg * (1 - p), in + (1 - in) * p, (int)std::lround(256 * p), ink(ys[1]),
              kScreen);
    if (!kKnob && fade > 0) {
        fill_op();
        for (size_t i = 0; i < kGlyphs; i++)
            glyph((uint16_t)(kRailOnKey + i), marks[i], ys[i], degs[i], scales[i], as[i] * fade / 256, r.on_key, fill);
        if (turn)
            glyph(kRailTurnOnKey, now_mark, ys[1], deg * (1 - p), in + (1 - in) * p,
                  (int)std::lround(256 * p) * fade / 256, r.on_key, fill);
    }
    int kin = ms_of(tok::rail_keyIn), khold = ms_of(tok::rail_keyHold), kout = ms_of(tok::rail_keyOut);
    int kshift = px_of(tok::rail_keyShift);
    for (size_t i = 0; i < kGlyphs; i++) {
        int n = span_at(kGlyphKeys[i]);
        int64_t at = key_at_[(size_t)n], t = now - at;
        if (!runs(at, now, kin + khold + kout))
            continue;
        int dx = t < kin           ? fx_round(fx_mul(fx_int(kshift), kOne - soft(t, kin)))
                 : t < kin + khold ? 0
                                   : fx_round(fx_mul(fx_int(kshift), soft(t - kin - khold, kout)));
        const board::KeySpan& s = board::kKeySpans[(size_t)n];
        Rect lit{rx0 + dx, s.top, rx1 + dx, s.bottom};
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailSpans + i))) {
            o->src = lit;
            o->rgb = r.accent;
            o->clip = rail;
        }
        glyph((uint16_t)(kRailOnAccent + i), marks[i], ys[i], degs[i], scales[i], as[i], r.on_accent,
              lit.intersect(rail));
        if (turn && i == 1)
            glyph(kRailTurnOnAccent, now_mark, ys[1], deg * (1 - p), in + (1 - in) * p, (int)std::lround(256 * p),
                  r.on_accent, lit.intersect(rail));
    }
    if constexpr (kKnob) {
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailTicks))) {
            const board::Span& s = board::kKnobSpan[0];
            o->src = {px_of(tok::rail_tickX0), s.top, px_of(tok::rail_tickX1), s.bottom};
            o->rgb = r.key;
            o->a = under;
        }
    } else {
        for (size_t i = 0; i < std::size(kTickKeys); i++)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kRailTicks + i))) {
                const board::KeySpan& s = board::kKeySpans[(size_t)span_at(kTickKeys[i])];
                o->src = {px_of(tok::rail_tickX0), s.top, px_of(tok::rail_tickX1), s.bottom};
                o->rgb = r.key;
                o->a = under;
            }
    }
    f.add(OpKind::End, 0);
}

void Style::paint_page(Canvas& c, const Side& sd) const
{
    c.fill(kScreen, roles_->dark);
    if (sd.screen == (int)Screen::Shared && page_paint_)
        page_paint_(c, sd.page);
    paint_status(c);
    if (sd.screen == (int)Screen::Home)
        paint_home(c);
    else if (sd.screen == (int)Screen::Album || sd.screen == (int)Screen::Playlist)
        paint_album(c, sd);
    else
        paint_header(c, sd);
}

void Style::paint_header(Canvas& c, const Side& sd) const
{
    std::string word, count;
    if (!header(sd, word, count))
        return;
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), base = px_of(tok::rail_headerBaseline);
    int cw = draw_line(c, kHeaderCount, count, x1, base, r.text2, true);
    draw_line(c, kHeaderWord, header_fit(word, cw), x0, base, r.light, false);
    if (!count.empty() && !list_size(sd)) {
        bool art = art_list(sd);
        TextStyle none{Weight::StyleRegular, px_of(art ? tok::rail_artSub : tok::rail_textValue)};
        int y = row_top(sd, 0) + px_of(art ? tok::rail_artTitleBaseline : tok::rail_textBaseline);
        draw_line(c, none, empty_word((Screen)sd.screen), x0, y, r.text2, false);
    }
}

bool Style::album_text(const Side& sd, std::string& title, std::string& artist, std::string& third) const
{
    const Snapshot* s = sd.lib.snap.get();
    if ((Screen)sd.screen == Screen::Playlist) {
        const PlaylistSet* ls = sd.lib.lists.get();
        if (!s || !ls || sd.item >= ls->lists.size())
            return false;
        const Playlist& p = ls->lists[sd.item];
        title = p.name;
        artist.clear();
        third = count_label((uint32_t)p.tracks.size(), "song", "songs");
        return true;
    }
    if ((Screen)sd.screen != Screen::Album || !s || sd.item >= s->albums())
        return false;
    const LibAlbum& al = s->album(sd.item);
    title = s->str(al.title);
    artist = s->str(al.artist);
    third = album_info(al);
    return true;
}

void Style::paint_album(Canvas& c, const Side& sd) const
{
    std::string title, artist, third;
    if (album_text(sd, title, artist, third))
        hero_text(c, px_of(tok::rail_homeTextX), 0, title, artist, third);
}

int Style::track_title_x(const Side& sd) const
{
    size_t digits = 0;
    Item it;
    for (int row = 0, n = text_list(sd) ? list_size(sd) : 0; row < n; row++)
        if (list_item(sd, row, it) && it.tracked)
            digits = std::max(digits, it.number.size());
    int w = ((int)digits * digit_w64(kTrackNumber) + 63) >> 6;
    return std::max(px_of(tok::rail_trackTitleX), px_of(tok::rail_contentX0) + w + px_of(tok::rail_trackTitleGap));
}

void Style::paint_rows(Canvas& c, const Side& sd) const
{
    bool art = art_list(sd);
    const Roles& r = *roles_;
    if (!art && !text_list(sd)) {
        paint_name(c, sd);
        HomeLine ls[kHomeLines];
        for (int i = 0, n = sd.screen == (int)Screen::Home ? std::min(home_lines(ls), home_rows() - 1) : 0; i < n; i++)
            draw_line(c, ls[i].st, ls[i].text, ls[i].x, ls[i].base, r.light, false);
        return;
    }
    TextStyle times{Weight::StyleRegular, px_of(tok::rail_trackTime)};
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    if (!c.clip().intersect(kHeadSlot).empty())
        draw_line(c, kHeaderWord, header_line(sd), x0, kHeadBase, r.light, false);
    Item it;
    int first = first_row(sd), back = art ? kArtAbove : kTextAbove, lo = std::max(0, first - back);
    int hi = std::min(list_size(sd), first + (art ? kArtSlots : kTextSlots) - back);
    for (int row = lo; row < hi; row++) {
        Rect s = art ? art_slot(row % kArtSlots) : text_slot(row % kTextSlots);
        if (c.clip().intersect(s).empty() || !list_item(sd, row, it))
            continue;
        if (art) {
            int oy = s.y0 - kArtSlotDy;
            RowFit rf = row_fit(sd, it, 0);
            draw_line(c, rf.title, rf.line, rf.x, oy + px_of(tok::rail_artTitleBaseline), r.light, false);
            draw_line(c, rf.sub, rf.sub_line, rf.x, oy + px_of(tok::rail_artSubBaseline), r.text2, false);
            continue;
        }
        int base = s.y0 - kTextSlotDy + px_of(tok::rail_textBaseline);
        if (it.tracked) {
            draw_tabular(c, kTrackNumber, it.number, x0, base, r.text2, false);
            RowFit rf = row_fit(sd, it, draw_tabular(c, times, it.time, x1, base, r.text2, true));
            draw_line(c, rf.title, rf.line, rf.x, base, it.track == shown_.track ? r.key : r.light, false);
            continue;
        }
        RowFit rf = row_fit(sd, it, draw_line(c, kTextValue, it.value, x1, base, r.text2, true));
        draw_line(c, rf.title, rf.line, rf.x, base, r.light, false);
    }
}

void Style::paint_name(Canvas& c, const Side& sd) const
{
    const Now& n = sd.screen == (int)Screen::Home ? *hero_src().now : shown_.now;
    Rect s = text_slot(0);
    if (!n.phone || n.phone_key || c.clip().intersect(s).empty())
        return;
    TextStyle sub{Weight::StyleRegular, px_of(tok::rail_artSub)};
    int side = sd.screen == (int)Screen::Np ? kNpSide : kHeroSide;
    std::vector<std::string> lines;
    fit(sub, n.phone_name, side * 64, 1, lines);
    if (lines.empty())
        return;
    int w64 = fonts_.width64(sub, lines[0].c_str());
    int base = s.y0 + kTextSlotH / 2 + (fonts_.ink_ascent(sub.px) - fonts_.ink_descent(sub.px)) / 2;
    fonts_.draw(c, sub, lines[0].c_str(), px_of(tok::rail_contentX0) * 64 + (side * 64 - w64) / 2, base,
                roles_->text2, 256);
}

void Style::paint_status(Canvas& c) const
{
    const Roles& r = *roles_;
    const Status& s = shown_.status;
    TextStyle st{Weight::StyleMedium, px_of(tok::rail_statusText)};
    int base = px_of(tok::rail_statusBaseline), right = px_of(tok::rail_contentX1);
    draw_line(c, st, s.clock, px_of(tok::rail_contentX0), base, r.text2, false);
    if (s.battery < 0)
        return;
    int level = std::min(s.battery, 100);
    if (s.percent) {
        draw_line(c, st, std::to_string(level) + "%", right, base, r.text2, true);
        return;
    }
    int w = px_of(tok::rail_batteryW), h = px_of(tok::rail_batteryH), k = px_of(tok::rail_batteryStroke);
    int nw = px_of(tok::rail_batteryNubW), nh = px_of(tok::rail_batteryNubH), in = px_of(tok::rail_batteryInset);
    int cy = px_of(tok::rail_statusH) / 2;
    int x1 = right - nw, x0 = x1 - w, y0 = cy - h / 2, y1 = y0 + h;
    c.fill({x0, y0, x1, y0 + k}, r.text2);
    c.fill({x0, y1 - k, x1, y1}, r.text2);
    c.fill({x0, y0 + k, x0 + k, y1 - k}, r.text2);
    c.fill({x1 - k, y0 + k, x1, y1 - k}, r.text2);
    c.fill({x1, cy - nh / 2, right, cy - nh / 2 + nh}, r.text2);
    int fw = ((x1 - x0 - 2 * in) * level + 50) / 100;
    c.fill({x0 + in, y0 + in, x0 + in + fw, y1 - in}, s.charging ? r.key : r.text2);
}

void Style::paint_home(Canvas& c) const
{
    const Roles& r = *roles_;
    HomeLine ls[kHomeLines];
    for (int i = 0, n = home_lines(ls); i < n; i++)
        draw_line(c, ls[i].st, ls[i].text, ls[i].x, ls[i].base, ls[i].dim ? r.text2 : r.light, ls[i].right);
}

void Style::paint_hero(Canvas& c) const
{
    const Roles& r = *roles_;
    for (int i = 0; i < kHeroSlots; i++) {
        Rect s = hero_slot(i);
        const Slot& sl = slots_[i];
        const Now& n = sl.now;
        if (c.clip().intersect(s).empty())
            continue;
        int oy = s.y0 - px_of(tok::rail_homeCoverY);
        if (!n.valid) {
            hero_text(c, s.x0, oy, sl.card.text, sl.card.subtext, "");
            continue;
        }
        hero_text(c, s.x0, oy, n.title, n.artist, n.album_title);
        TextStyle times{Weight::StyleMedium, px_of(tok::rail_homeTime)};
        int base = px_of(tok::rail_homeTimeBaseline) + oy;
        draw_tabular(c, times, format_time(sl.second * 1000), s.x0, base, r.text2, false);
        draw_tabular(c, times, format_time(n.dur_ms), s.x1, base, r.text2, true);
    }
}

void Style::paint_form(Canvas& c) const
{
    const Roles& r = *roles_;
    std::vector<std::string> lines;
    auto line = [&](const TextStyle& st, const std::string& s, Rect slot, int base, uint32_t rgb) {
        fit(st, s, (slot.x1 - slot.x0) * 64, 1, lines);
        if (!lines.empty())
            draw_line(c, st, lines[0], slot.x0, base, rgb, false);
    };
    auto card = [&](Rect t, const std::string& title, const std::string& artist) {
        if (c.clip().intersect(t).empty())
            return;
        int base = t.y0 + fonts_.ascent(kToastTitle.px);
        line(kToastTitle, title, t, base, r.light);
        base += fonts_.descent(kToastTitle.px) + fonts_.ascent(kToastArtist.px);
        line(kToastArtist, artist, t, base, r.text2);
    };
    card(form_slot(form_slot_of(Form::Card)), toast_title_, toast_artist_);
    card(form_slot(form_slot_of(Form::Hold)), hold_title_, hold_artist_);
    Rect n = form_slot(form_slot_of(Form::Notice));
    if (!c.clip().intersect(n).empty())
        line(kNoticeLine, notice_line_, n, n.y0 + fonts_.ascent(kNoticeLine.px), r.light);
}

void Style::hero_text(Canvas& c, int x, int oy, const std::string& title, const std::string& artist,
                      const std::string& third) const
{
    const Roles& r = *roles_;
    int line = px_of(tok::rail_homeTitleLine);
    std::vector<std::string> lines;
    hero_title(title, lines);
    for (size_t i = 0; i < lines.size(); i++)
        draw_line(c, kHeroTitle, lines[i], x, px_of(tok::rail_homeTitleBaseline) + (int)i * line + oy, r.light, false);
    int base = artist_base(lines.size()) + oy;
    draw_line(c, kHeroSub, hero_sub(artist), x, base, r.text2, false);
    draw_line(c, kHeroSub, hero_sub(third), x, base + px_of(tok::rail_homeSubLine), r.text2, false);
}

void Style::paint_np(Canvas& c) const
{
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    TextStyle times{Weight::StyleMedium, px_of(tok::rail_npTime)};
    std::string fitted;
    for (int i = 0; i < kNpSlots; i++) {
        Rect s = np_slot(i);
        const Slot& sl = slots_[i];
        const Now& n = sl.now;
        if (c.clip().intersect(s).empty())
            continue;
        int oy = s.y0 - kNpLinesTop;
        auto one = [&](const TextStyle& st, const std::string& text, fx base, uint32_t rgb) {
            int x = np_line(st, text, fitted);
            draw_line(c, st, fitted, x, px_of(base) + oy, rgb, false);
        };
        if (!n.valid) {
            one(kNpTitle, sl.card.text, tok::rail_npTitleBaseline, r.light);
            one(kNpArtist, sl.card.subtext, tok::rail_npArtistBaseline, r.key);
            continue;
        }
        one(kNpTitle, n.title, tok::rail_npTitleBaseline, r.light);
        one(kNpArtist, n.artist, tok::rail_npArtistBaseline, r.key);
        one(kNpAlbum, n.album_title, tok::rail_npAlbumBaseline, r.text2);
        int base = px_of(tok::rail_npTimeBaseline) + oy;
        draw_tabular(c, times, format_time(sl.second * 1000), x0, base, r.text2, false);
        draw_tabular(c, times, format_time(n.dur_ms), x1, base, r.text2, true);
        one(kNpNext, n.queue[0], tok::rail_npNext0Baseline, r.text2);
        one(kNpNext, n.queue[1], tok::rail_npNext1Baseline, r.text2);
    }
}

int Style::info_base(const Side& sd) const
{
    if (sd.info >= 0)
        return sd.info;
    const Snapshot* s = sd.lib.snap.get();
    const PlaylistSet* ls = sd.lib.lists.get();
    std::string title;
    if ((Screen)sd.screen == Screen::Playlist && s && ls && sd.item < ls->lists.size())
        title = ls->lists[sd.item].name;
    else if ((Screen)sd.screen == Screen::Album && s && sd.item < s->albums())
        title = s->str(s->album(sd.item).title);
    std::vector<std::string> lines;
    hero_title(title, lines);
    sd.info = artist_base(lines.size()) + px_of(tok::rail_homeSubLine);
    return sd.info;
}

Rect Style::target_rect(Target t) const { return target_rect(sides_[front_], t); }

Rect Style::target_rect(const Side& sd, Target t) const
{
    int x1 = px_of(tok::rail_contentX1), rail = px_of(tok::rail_x0);
    Screen s = (Screen)sd.screen;
    switch (t.hit) {
    case Hit::Hero:
        return home_drawn(sd, {kScreen.x0, px_of(tok::rail_homeCoverY), rail, px_of(tok::rail_homeItemsTop)});
    case Hit::Item: {
        int top = px_of(tok::rail_homeItemsTop) + t.n * px_of(tok::rail_homeItemH);
        return home_drawn(sd, {kScreen.x0, top, rail, top + px_of(tok::rail_homeItemH)});
    }
    case Hit::Recent:
        return t.n >= 0 && t.n < kRecentCells ? home_drawn(sd, recent_art(t.n)) : Rect{};
    case Hit::Row:
        return Rect{kScreen.x0, top_of(sd, t.n), rail, top_of(sd, t.n + 1)}.intersect(
            {kScreen.x0, list_top(sd), rail, kScreen.y1});
    case Hit::Header:
        if (s == Screen::Album || s == Screen::Playlist)
            return {px_of(tok::rail_homeTextX), px_of(tok::rail_statusH), x1,
                    info_base(sd) + px_of(tok::rail_titleBlockPad)};
        return {kScreen.x0, px_of(tok::rail_statusH), rail, row_top(sd, 0)};
    default:
        return {};
    }
}

Target Style::hit(int x, int y) const { return hit(sides_[front_], x, y); }

Target Style::hit(const Side& sd, int x, int y) const
{
    auto in = [&](Target t) {
        Rect r = target_rect(sd, t);
        return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
    };
    if (sd.screen == (int)Screen::Home) {
        if (hero_src().now->valid && in({Hit::Hero, 0}))
            return {Hit::Hero, 0};
        for (int i = 0; i < home_rows(); i++)
            if (in({Hit::Item, i}))
                return {Hit::Item, i};
        RecentPart parts[kRecentDraws];
        for (int i = 0, n = recent_parts(frame_now_, parts); i < n; i++) {
            Rect r = part_rect(sd, parts[i]);
            const Songs& s = shown_.home.songs;
            if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1)
                return {Hit::Recent, (int)(std::find(s.begin(), s.end(), parts[i].song) - s.begin()), parts[i].song};
        }
        return {};
    }
    if (!art_list(sd) && !text_list(sd))
        return {};
    if (in({Hit::Header, 0}))
        return {Hit::Header, 0};
    for (int r = first_row(sd), n = rows_shown(sd); r < n; r++)
        if (in({Hit::Row, r}))
            return {Hit::Row, r};
    return {};
}

}
