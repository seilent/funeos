#include "style.h"

#include <algorithm>
#include <cctype>
#include <iterator>

#include "hub.h"
#include "nowplaying.h"

namespace fd::style {

namespace {

constexpr uint16_t kOpPage = 0, kOpHeroText = 1, kOpHeroCell = 2, kOpTrack = 3, kOpFill = 4, kOpHairlines = 5,
                   kOpRecent = 9, kOpRail = 90, kOpTicks = 91, kOpGlyphs = 93;
constexpr uint16_t kOpRows = 1, kOpAlbumCell = 1, kOpAlbumRows = 2, kOpRing = 30;
constexpr uint16_t kOpNpLines = 1, kOpNpCell = 2, kOpNpTrack = 3, kOpNpFill = 4;
constexpr const char* kHomeItems[] = {"Music", "Playlists", "Audiobooks", "Settings"};
constexpr int kHomeRows = (int)std::size(kHomeItems);
constexpr const char* kRecent = "Recent";
constexpr TextStyle kTrackNumber{Weight::StyleRegular, px_of(tok::rail_trackNumber)};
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

constexpr int kTickKeys[] = {board::kKeyVolUp, board::kKeyVolDown};
constexpr int kGlyphKeys[] = {board::kKeyNext, board::kKeyPlay, board::kKeyPrev};

constexpr bool spans_listed()
{
    for (int k : kTickKeys)
        if (span_at(k) < 0)
            return false;
    for (int k : kGlyphKeys)
        if (span_at(k) < 0)
            return false;
    return true;
}

static_assert(spans_listed(), "the board's key span table holds every key the rail marks");

constexpr int rows_fit(fx top, fx pitch) { return (kPortraitH - px_of(top) + px_of(pitch) - 1) / px_of(pitch); }
constexpr bool in_slot(fx base, fx size, int dy) { return px_of(base) - px_of(size) >= dy; }

constexpr int kArtRowsFit = rows_fit(tok::rail_artTop, tok::rail_artPitch);
constexpr int kTextRowsFit = rows_fit(tok::rail_textTop, tok::rail_textPitch);
constexpr int kTrackRowsFit = rows_fit(tok::rail_trackTop, tok::rail_trackPitch);

static_assert(kArtRowsFit <= kArtSlots && kArtRowsFit <= kRowCells && kTextRowsFit <= kTextSlots &&
                  kTrackRowsFit <= kTextSlots,
              "every shown row has its own slot and cover cell");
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
static_assert(kOpRows + 3 * kArtRowsFit <= kOpRing && kOpRows + 2 * kTextRowsFit < kOpRail &&
                  kOpAlbumRows + 2 * kTrackRowsFit < kOpRail,
              "the row ops end before the ring and the rail");
static_assert(kNpLinesTop + kNpSlotH <= kPortraitH && px_of(tok::rail_npNext1Baseline) < kNpLinesTop + kNpSlotH,
              "the Now Playing lines fit one StyT slot on the screen");

}

void Style::ops(Frame& f, uint16_t first) const
{
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpPage))) {
        o->layer = (uint16_t)(kStyP0 + p_front_);
        o->version = pl_[p_front_].ver;
        o->src = kScreen;
    }
    if (shown_.screen == (int)Screen::Home)
        home_ops(f, first);
    else if (shown_.screen == (int)Screen::Np)
        np_ops(f, first);
    else if (art_list() || text_list())
        list_ops(f, first);
    rail_ops(f, first);
}

void Style::np_ops(Frame& f, uint16_t first) const
{
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpNpLines))) {
        Rect s = np_slot(0);
        o->layer = kStyT;
        o->version = pl_[pl_of(kStyT)].ver;
        o->src = s;
        o->xf = Xform::at(fx_int(-s.x0), fx_int(kNpLinesTop - s.y0));
        o->clip = {kScreen.x0, kNpLinesTop, px_of(tok::rail_x0), kNpLinesTop + kNpSlotH};
    }
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpNpCell))) {
        Rect s = cell_rect(kCellNp);
        o->layer = kStyArt;
        o->version = art_gen_;
        o->src = s;
        o->xf = Xform::at(fx_int(x0 - s.x0), fx_int(px_of(tok::rail_npCoverY) - s.y0));
    }
    if (!shown_.now.valid)
        return;
    int y = px_of(tok::rail_npProgressY), h = px_of(tok::rail_npProgressH);
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNpTrack))) {
        o->src = {x0, y, x1, y + h};
        o->rgb = r.line;
    }
    if (shown_.fill > 0)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpNpFill))) {
            o->src = {x0, y, x0 + shown_.fill, y + h};
            o->rgb = r.key;
        }
}

void Style::list_ops(Frame& f, uint16_t first) const
{
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), line = px_of(tok::rail_hairline);
    bool art = art_list(), album = (Screen)shown_.screen == Screen::Album;
    uint16_t at = (uint16_t)(first + (album ? kOpAlbumRows : kOpRows)), layer = (uint16_t)(kStyL0 + l_front_);
    if (album)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpAlbumCell))) {
            Rect s = cell_rect(kCellAlbum);
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = s;
            o->xf = Xform::at(fx_int(x0 - s.x0), fx_int(px_of(tok::rail_homeCoverY) - s.y0));
        }
    auto hairline = [&](uint16_t id, int y) {
        if (Op* o = f.add(OpKind::Fill, id)) {
            o->src = {x0, y, x1, y + line};
            o->rgb = r.line;
        }
    };
    int n = rows_shown(), per = art ? 3 : 2;
    for (int k = 0; k < n; k++) {
        int top = row_top(k), bottom = row_top(k + 1);
        uint16_t id = (uint16_t)(at + per * k);
        Rect s = art ? art_slot(k % kArtSlots) : text_slot(k % kTextSlots);
        if (Op* o = f.add(OpKind::Quad, id)) {
            o->layer = layer;
            o->version = pl_[pl_of(layer)].ver;
            o->src = s;
            o->xf = Xform::at(fx_int(-s.x0), fx_int(top + (art ? kArtSlotDy : kTextSlotDy) - s.y0));
            o->clip = {kScreen.x0, top, kScreen.x1, bottom};
        }
        if (!art) {
            hairline((uint16_t)(id + 1), top);
            continue;
        }
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(id + 1))) {
            Rect c = cell_rect(kCellRow + k % kRowCells);
            o->layer = kStyArt;
            o->version = art_gen_;
            o->src = c;
            o->xf = Xform::at(fx_int(x0 - c.x0), fx_int(top + px_of(tok::rail_artCoverTop) - c.y0));
        }
        if (k)
            hairline((uint16_t)(id + 2), top);
    }
    if (!art && n && n == list_size() && row_top(n) < kScreen.y1)
        hairline((uint16_t)(at + per * n), row_top(n));
    if (art && rings_)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRing))) {
            o->layer = kStyRing;
            o->src = ring_box_;
            o->rgb = r.accent;
        }
}

void Style::home_ops(Frame& f, uint16_t first) const
{
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), tx = px_of(tok::rail_homeTextX);
    int top = px_of(tok::rail_homeCoverY);
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpHeroText))) {
        Rect s = hero_slot(0);
        o->layer = kStyText2;
        o->version = pl_[pl_of(kStyText2)].ver;
        o->src = s;
        o->xf = Xform::at(fx_int(tx - s.x0), fx_int(top - s.y0));
        o->clip = {tx, top, tx + s.x1 - s.x0, top + s.y1 - s.y0};
    }
    if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpHeroCell))) {
        Rect s = cell_rect(kCellHero);
        o->layer = kStyArt;
        o->version = art_gen_;
        o->src = s;
        o->xf = Xform::at(fx_int(x0 - s.x0), fx_int(top - s.y0));
    }
    if (shown_.now.valid) {
        int y = px_of(tok::rail_homeProgressY), h = px_of(tok::rail_homeProgressH);
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpTrack))) {
            o->src = {tx, y, x1, y + h};
            o->rgb = r.line;
        }
        if (shown_.fill > 0)
            if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpFill))) {
                o->src = {tx, y, tx + shown_.fill, y + h};
                o->rgb = r.key;
            }
    }
    int rows = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH), line = px_of(tok::rail_hairline);
    for (int i = 0; i < kHomeRows; i++)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpHairlines + i))) {
            o->src = {x0, rows + i * pitch, x1, rows + i * pitch + line};
            o->rgb = r.line;
        }
    const int xs[kRecentCells] = {px_of(tok::rail_recent0X), px_of(tok::rail_recent1X), px_of(tok::rail_recent2X)};
    for (int i = 0; i < kRecentCells; i++)
        if (shown_.home.recent[i] != kNone)
            if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpRecent + i))) {
                Rect s = cell_rect(kCellRecent + i);
                o->layer = kStyArt;
                o->version = art_gen_;
                o->src = s;
                o->xf = Xform::at(fx_int(xs[i] - s.x0), fx_int(px_of(tok::rail_recentTop) - s.y0));
            }
}

void Style::rail_ops(Frame& f, uint16_t first) const
{
    const Roles& r = *roles_;
    if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpRail))) {
        o->src = {px_of(tok::rail_x0), kScreen.y0, px_of(tok::rail_x1), kScreen.y1};
        o->rgb = r.rail;
    }
    for (size_t i = 0; i < std::size(kTickKeys); i++)
        if (Op* o = f.add(OpKind::Fill, (uint16_t)(first + kOpTicks + i))) {
            const board::KeySpan& s = board::kKeySpans[(size_t)span_at(kTickKeys[i])];
            o->src = {px_of(tok::rail_tickX0), s.top, px_of(tok::rail_tickX1), s.bottom};
            o->rgb = r.key;
        }
    const int marks[] = {kMarkNext, shown_.playing ? kMarkPause : kMarkPlay, kMarkPrev};
    for (size_t i = 0; i < std::size(kGlyphKeys); i++)
        if (Op* o = f.add(OpKind::Quad, (uint16_t)(first + kOpGlyphs + i))) {
            const board::KeySpan& s = board::kKeySpans[(size_t)span_at(kGlyphKeys[i])];
            Rect m = mark_rect(marks[i]);
            int y = (s.top + s.bottom) / 2 - kMarkSide / 2;
            o->layer = kStyMark;
            o->version = mark_gen_;
            o->src = m;
            o->xf = Xform::at(fx_int(px_of(tok::rail_glyphX0) - m.x0), fx_int(y - m.y0));
            o->rgb = r.key;
            o->sample = Sample::Nearest;
        }
}

void Style::paint_page(Canvas& c) const
{
    c.fill(kScreen, roles_->dark);
    paint_status(c);
    if (shown_.screen == (int)Screen::Home)
        paint_home(c);
    else if (shown_.screen == (int)Screen::Album)
        paint_album(c);
    else
        paint_header(c);
}

void Style::paint_header(Canvas& c) const
{
    std::string word, count;
    if (!header(word, count))
        return;
    const Roles& r = *roles_;
    TextStyle head{Weight::StyleBold, px_of(tok::rail_header)};
    TextStyle sub{Weight::StyleRegular, px_of(tok::rail_headerCount)};
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), base = px_of(tok::rail_headerBaseline);
    int cw = draw_line(c, sub, count, x1, base, r.text2, true);
    std::vector<std::string> lines;
    fit(head, word, x1 * 64 - x0 * 64 - (cw ? cw + px_of(tok::rail_trackTitleGap) * 64 : 0), 1, lines);
    if (!lines.empty())
        draw_line(c, head, lines[0], x0, base, r.light, false);
    if (!count.empty() && !list_size()) {
        bool art = art_list();
        TextStyle none{Weight::StyleRegular, px_of(art ? tok::rail_artSub : tok::rail_textValue)};
        int y = row_top(0) + px_of(art ? tok::rail_artTitleBaseline : tok::rail_textBaseline);
        draw_line(c, none, empty_word((Screen)shown_.screen), x0, y, r.text2, false);
    }
}

void Style::paint_album(Canvas& c) const
{
    const Snapshot* s = shown_.lib.snap.get();
    if (!s || shown_.item >= s->albums())
        return;
    const LibAlbum& al = s->album(shown_.item);
    std::string info = count_label(al.count, "song", "songs");
    if (al.year)
        info = std::to_string(al.year) + ", " + info;
    hero_text(c, px_of(tok::rail_homeTextX), 0, s->str(al.title), s->str(al.artist), info);
}

int Style::track_title_x() const
{
    size_t digits = 0;
    Item it;
    for (int row = 0, n = text_list() ? list_size() : 0; row < n; row++)
        if (list_item(row, it) && it.tracked)
            digits = std::max(digits, it.number.size());
    int w = ((int)digits * digit_w64(kTrackNumber) + 63) >> 6;
    return std::max(px_of(tok::rail_trackTitleX), px_of(tok::rail_contentX0) + w + px_of(tok::rail_trackTitleGap));
}

void Style::paint_rows(Canvas& c) const
{
    bool art = art_list();
    if (!art && !text_list())
        return;
    const Roles& r = *roles_;
    TextStyle title{Weight::StyleSemiBold, px_of(art ? tok::rail_artTitle : tok::rail_textTitle)};
    TextStyle sub{Weight::StyleRegular, px_of(tok::rail_artSub)};
    TextStyle value{Weight::StyleRegular, px_of(tok::rail_textValue)};
    TextStyle track{Weight::StyleSemiBold, px_of(tok::rail_trackTitle)};
    TextStyle times{Weight::StyleRegular, px_of(tok::rail_trackTime)};
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), gap = px_of(tok::rail_trackTitleGap);
    std::vector<std::string> lines;
    Item it;
    for (int row = 0, n = rows_shown(); row < n; row++) {
        Rect s = art ? art_slot(row % kArtSlots) : text_slot(row % kTextSlots);
        if (c.clip().intersect(s).empty() || !list_item(row, it))
            continue;
        if (art) {
            int oy = s.y0 - kArtSlotDy, tx = px_of(tok::rail_artTextX), w64 = (x1 - tx) * 64;
            fit(title, it.title, w64, 1, lines);
            if (!lines.empty())
                draw_line(c, title, lines[0], tx, oy + px_of(tok::rail_artTitleBaseline), r.light, false);
            fit(sub, it.sub, w64, 1, lines);
            if (!lines.empty())
                draw_line(c, sub, lines[0], tx, oy + px_of(tok::rail_artSubBaseline), r.text2, false);
            continue;
        }
        int base = s.y0 - kTextSlotDy + px_of(tok::rail_textBaseline);
        if (it.tracked) {
            draw_tabular(c, kTrackNumber, it.number, x0, base, r.text2, false);
            int tw = draw_tabular(c, times, it.time, x1, base, r.text2, true);
            fit(track, it.title, x1 * 64 - tw - gap * 64 - track_x_ * 64, 1, lines);
            if (!lines.empty())
                draw_line(c, track, lines[0], track_x_, base, it.track == shown_.track ? r.key : r.light, false);
            continue;
        }
        int vw = draw_line(c, value, it.value, x1, base, r.text2, true);
        fit(title, it.title, x1 * 64 - x0 * 64 - (vw ? vw + gap * 64 : 0), 1, lines);
        if (!lines.empty())
            draw_line(c, title, lines[0], x0, base, r.light, false);
    }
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
    TextStyle label{Weight::StyleBold, px_of(tok::rail_homeLabel)};
    TextStyle count{Weight::StyleRegular, px_of(tok::rail_homeCount)};
    TextStyle recent{Weight::StyleRegular, px_of(tok::rail_recentLabel)};
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1);
    int rows = px_of(tok::rail_homeItemsTop), pitch = px_of(tok::rail_homeItemH);
    int base = px_of(tok::rail_homeLabelBaseline);
    for (int i = 0; i < kHomeRows; i++)
        draw_line(c, label, kHomeItems[i], x0, rows + i * pitch + base, r.light, false);
    draw_line(c, count, shown_.home.music, x1, rows + base, r.text2, true);
    if (shown_.home.recent[0] != kNone)
        draw_line(c, recent, kRecent, x0, px_of(tok::rail_recentLabelBaseline), r.text2, false);
}

void Style::paint_hero(Canvas& c) const
{
    Rect s = hero_slot(0);
    const Now& n = shown_.now;
    if (!n.valid || c.clip().intersect(s).empty())
        return;
    const Roles& r = *roles_;
    int oy = s.y0 - px_of(tok::rail_homeCoverY);
    hero_text(c, s.x0, oy, n.title, n.artist, n.album_title);
    TextStyle times{Weight::StyleMedium, px_of(tok::rail_homeTime)};
    int base = px_of(tok::rail_homeTimeBaseline) + oy;
    draw_tabular(c, times, format_time(shown_.second * 1000), s.x0, base, r.text2, false);
    draw_tabular(c, times, format_time(n.dur_ms), s.x1, base, r.text2, true);
}

void Style::hero_text(Canvas& c, int x, int oy, const std::string& title, const std::string& artist,
                      const std::string& third) const
{
    const Roles& r = *roles_;
    int w64 = kHeroSlotW * 64;
    TextStyle head{Weight::StyleBold, px_of(tok::rail_homeTitle)}, sub{Weight::StyleRegular, px_of(tok::rail_homeSub)};
    int line = px_of(tok::rail_homeTitleLine);
    std::vector<std::string> lines;
    fit(head, title, w64, 2, lines);
    for (size_t i = 0; i < lines.size(); i++)
        draw_line(c, head, lines[i], x, px_of(tok::rail_homeTitleBaseline) + (int)i * line + oy, r.light, false);
    int base = px_of(tok::rail_homeArtistBaseline) + (lines.size() > 1 ? line : 0) + oy;
    fit(sub, artist, w64, 1, lines);
    if (!lines.empty())
        draw_line(c, sub, lines[0], x, base, r.text2, false);
    fit(sub, third, w64, 1, lines);
    if (!lines.empty())
        draw_line(c, sub, lines[0], x, base + px_of(tok::rail_homeSubLine), r.text2, false);
}

void Style::paint_np(Canvas& c) const
{
    Rect s = np_slot(0);
    const Now& n = shown_.now;
    if (!n.valid || c.clip().intersect(s).empty())
        return;
    const Roles& r = *roles_;
    int x0 = px_of(tok::rail_contentX0), x1 = px_of(tok::rail_contentX1), oy = s.y0 - kNpLinesTop;
    int w64 = (x1 - x0) * 64;
    TextStyle title{Weight::StyleBold, px_of(tok::rail_npTitle)};
    TextStyle artist{Weight::StyleMedium, px_of(tok::rail_npArtist)};
    TextStyle album{Weight::StyleRegular, px_of(tok::rail_npAlbum)};
    TextStyle times{Weight::StyleMedium, px_of(tok::rail_npTime)};
    TextStyle next{Weight::StyleRegular, px_of(tok::rail_npNext)};
    std::vector<std::string> lines;
    auto one = [&](const TextStyle& st, const std::string& text, fx base, uint32_t rgb) {
        fit(st, text, w64, 1, lines);
        if (!lines.empty())
            draw_line(c, st, lines[0], x0, px_of(base) + oy, rgb, false);
    };
    one(title, n.title, tok::rail_npTitleBaseline, r.light);
    one(artist, n.artist, tok::rail_npArtistBaseline, r.key);
    one(album, n.album_title, tok::rail_npAlbumBaseline, r.text2);
    int base = px_of(tok::rail_npTimeBaseline) + oy;
    draw_tabular(c, times, format_time(shown_.second * 1000), x0, base, r.text2, false);
    draw_tabular(c, times, format_time(n.dur_ms), x1, base, r.text2, true);
    one(next, n.queue[0], tok::rail_npNext0Baseline, r.text2);
    one(next, n.queue[1], tok::rail_npNext1Baseline, r.text2);
}

}
