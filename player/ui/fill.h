#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "../board/board.h"
#include "../core/memledger.h"
#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../lib/art.h"
#include "../lib/index.h"
#include "app.h"
#include "roles.h"
#include "tiles.h"

namespace fd {

struct CapFill {
    size_t tiles = 0, runs = 0, searches = 0;
    int64_t cover = 0, glyph_ms = 0;
};

inline bool fill_ready(App& app, const TileCache& tiles)
{
    return !app.library_pending() && app.search_index() && app.hub().library() &&
           tiles.library() == app.hub().library().get();
}

inline bool fill_done(const App& app, const TileCache& tiles) { return !tiles.pending() && app.search_idle(); }

inline std::string fill_done_line(int64_t ms, const App& app, const TileCache& tiles, const Fonts& fonts)
{
    char buf[320];
    snprintf(buf, sizeof buf,
             "funeos: mem fill done in %lld ms, tiles %zu of %zu kB, glyphs %zu of %zu kB, scaled glyphs %zu of %zu "
             "kB, decode %zu of %zu kB, %zu searches cached\n",
             (long long)ms, tiles.bytes() / 1024, std::min(tiles.room(), tiles.cap()) / 1024, fonts.plain_bytes() / 1024,
             board::kMem.glyphs / 1024, fonts.scaled_bytes() / 1024, board::kMem.glyphs_scaled / 1024,
             mem::g_decode_peak.load() / 1024, mem::g_decode_cap.load() / 1024, app.searches_cached());
    return buf;
}

inline CapFill fill_caps(App& app, TileCache& tiles, Fonts& fonts)
{
    CapFill f;
    mem::g_decode_peak = 0;
    mem::g_decode_cap = 0;
    std::shared_ptr<const Snapshot> snap = app.hub().library();
    size_t asked = tiles.waiting();
    uint32_t big = kNone;
    for (uint32_t a = 0; a < snap->albums(); a++) {
        const LibAlbum& al = snap->album(a);
        if (al.art_kind && al.art_size <= (int64_t)board::kMem.art_source && al.art_size > f.cover) {
            f.cover = al.art_size;
            big = a;
        }
    }
    if (big != kNone)
        tiles.get(big, kThumbMax);
    size_t album = 0;
    for (int i = 0; i < kThumbBase; i++) {
        int px = kThumbSizes[i];
        size_t b = (size_t)px * px * sizeof(Pix);
        album += board::kMem.ledger ? page_round(b) : b + 64;
    }
    size_t want = 0;
    for (uint32_t a = 0; a < snap->albums() && want < tiles.room() + album; a++) {
        if (!snap->album(a).art_kind)
            continue;
        for (int i = 0; i < kThumbBase; i++)
            tiles.get(a, kThumbSizes[i]);
        want += album;
    }
    f.tiles = tiles.waiting() - asked;
    auto t0 = std::chrono::steady_clock::now();
    Buffer scratch;
    Canvas c(scratch.surface());
    TextStyle styles[2] = {role::listPrimary.style(), role::listSecondary.style()};
    Zoom zooms[3] = {{kOne * 9 / 10, 0, 0}, {kOne * 19 / 20, 0, 0}, {kOne * 21 / 20, 0, 0}};
    std::string text;
    for (uint32_t cp = 0x4E00; cp <= 0x9FA5; cp++) {
        text += (char)(0xE0 | cp >> 12);
        text += (char)(0x80 | (cp >> 6 & 0x3F));
        text += (char)(0x80 | (cp & 0x3F));
        if (text.size() < 90 && cp < 0x9FA5)
            continue;
        fonts.begin_frame(-1);
        for (const TextStyle& st : styles) {
            fonts.draw(c, st, text.c_str(), 0, 200, kWhite, 256);
            for (const Zoom& z : zooms)
                fonts.draw(c, st, text.c_str(), 0, 200, kWhite, 256, z);
        }
        f.runs++;
        text.clear();
    }
    f.glyph_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    for (size_t i = 0; i < board::kMem.search; i++)
        if (!app.search_hits(std::string(1, (char)(i < 26 ? 'a' + i : '0' + i - 26))))
            f.searches++;
    return f;
}

}
