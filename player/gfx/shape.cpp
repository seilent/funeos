#include "shape.h"

#include <algorithm>
#include <climits>
#include <iterator>
#include <hb.h>

#include "stb_truetype.h"

#include "../core/log.h"
#include "../core/prof.h"
#include "../lib/util.h"
#include "fontkey.h"

namespace fd {

using namespace fontkey;

namespace {

int floor_px(int v64) { return v64 >= 0 ? v64 >> 6 : -((-v64 + 63) >> 6); }

int ceil_px(int v64) { return v64 >= 0 ? (v64 + 63) >> 6 : -((-v64) >> 6); }

size_t first_at(const TextLayout& l, size_t byte)
{
    return (size_t)(std::lower_bound(l.g.begin(), l.g.end(), byte,
                                     [](const TextLayout::G& g, size_t b) { return g.byte < b; }) -
                    l.g.begin());
}

enum Orient : uint8_t { kTurn, kUp, kUpOrTurn };

struct OrientRange {
    uint32_t lo, hi;
    Orient o;
};

constexpr OrientRange kOrient[] = {
    {0x00A7, 0x00A7, kUp},       {0x00A9, 0x00A9, kUp},       {0x00AE, 0x00AE, kUp},       {0x00B1, 0x00B1, kUp},
    {0x00BC, 0x00BE, kUp},       {0x00D7, 0x00D7, kUp},       {0x00F7, 0x00F7, kUp},       {0x1100, 0x11FF, kUp},
    {0x2014, 0x2015, kUpOrTurn}, {0x2016, 0x2016, kUp},       {0x2020, 0x2021, kUp},       {0x2025, 0x2026, kUpOrTurn},
    {0x2030, 0x2031, kUp},       {0x203B, 0x203C, kUp},       {0x2042, 0x2042, kUp},       {0x2047, 0x2049, kUp},
    {0x2051, 0x2051, kUp},       {0x221E, 0x221E, kUp},       {0x2460, 0x24FF, kUp},       {0x25A0, 0x2767, kUp},
    {0x2776, 0x2793, kUp},       {0x2B50, 0x2B59, kUp},       {0x2E80, 0x3007, kUp},       {0x3008, 0x3011, kUpOrTurn},
    {0x3012, 0x3013, kUp},       {0x3014, 0x301F, kUpOrTurn}, {0x3020, 0x302F, kUp},       {0x3030, 0x3030, kUpOrTurn},
    {0x3031, 0x309F, kUp},       {0x30A0, 0x30A0, kUpOrTurn}, {0x30A1, 0x30FB, kUp},       {0x30FC, 0x30FC, kUpOrTurn},
    {0x30FD, 0x9FFF, kUp},       {0xA000, 0xA4CF, kUp},       {0xA960, 0xA97F, kUp},       {0xAC00, 0xD7FF, kUp},
    {0xE000, 0xFAFF, kUp},       {0xFE10, 0xFE1F, kUp},       {0xFE30, 0xFE48, kUp},       {0xFE50, 0xFE57, kUp},
    {0xFE59, 0xFE5E, kUpOrTurn}, {0xFE5F, 0xFE6F, kUp},       {0xFF01, 0xFF07, kUp},       {0xFF08, 0xFF09, kUpOrTurn},
    {0xFF0A, 0xFF0C, kUp},       {0xFF0D, 0xFF0D, kUpOrTurn}, {0xFF0E, 0xFF19, kUp},       {0xFF1A, 0xFF1E, kUpOrTurn},
    {0xFF1F, 0xFF3A, kUp},       {0xFF3B, 0xFF3B, kUpOrTurn}, {0xFF3C, 0xFF3C, kUp},       {0xFF3D, 0xFF3D, kUpOrTurn},
    {0xFF3E, 0xFF3E, kUp},       {0xFF3F, 0xFF3F, kUpOrTurn}, {0xFF40, 0xFF5A, kUp},       {0xFF5B, 0xFF60, kUpOrTurn},
    {0xFFE0, 0xFFE2, kUp},       {0xFFE3, 0xFFE3, kUpOrTurn}, {0xFFE4, 0xFFE7, kUp},       {0x1F000, 0x1FAFF, kUp},
    {0x20000, 0x3FFFD, kUp}};

const hb_feature_t kVertFeatures[] = {{HB_TAG('v', 'r', 't', '2'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END},
                                      {HB_TAG('v', 'k', 'n', 'a'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END}};
const hb_feature_t kTabularFeatures[] = {
    {HB_TAG('t', 'n', 'u', 'm'), 1, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END},
    {HB_TAG('k', 'e', 'r', 'n'), 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END}};

Orient orient(uint32_t c)
{
    const OrientRange* r = std::upper_bound(std::begin(kOrient), std::end(kOrient), c,
                                            [](uint32_t v, const OrientRange& o) { return v < o.lo; });
    return r != std::begin(kOrient) && c <= r[-1].hi ? r[-1].o : kTurn;
}

bool blank(uint32_t c)
{
    return c == ' ' || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool closes(uint32_t c)
{
    switch (c) {
    case ')':
    case ']':
    case '}':
    case ',':
    case '.':
    case '!':
    case '?':
    case ';':
    case ':':
    case 0x2019:
    case 0x201D:
    case 0x2025:
    case 0x2026:
    case 0x3001:
    case 0x3002:
    case 0x3009:
    case 0x300B:
    case 0x300D:
    case 0x300F:
    case 0x3011:
    case 0x3015:
    case 0x3017:
    case 0x3019:
    case 0x301B:
    case 0x301E:
    case 0x301F:
    case 0xFF01:
    case 0xFF09:
    case 0xFF0C:
    case 0xFF0E:
    case 0xFF1A:
    case 0xFF1B:
    case 0xFF1F:
    case 0xFF3D:
    case 0xFF5D:
    case 0xFF60:
    case 0xFF61:
    case 0xFF63:
    case 0xFF64:
        return true;
    default:
        return false;
    }
}

bool small_kana(uint32_t c)
{
    static constexpr uint32_t k[] = {0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085,
                                     0x3087, 0x308E, 0x3095, 0x3096, 0x30A1, 0x30A3, 0x30A5, 0x30A7,
                                     0x30A9, 0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30EE, 0x30F5, 0x30F6};
    return (c >= 0x31F0 && c <= 0x31FF) || (c >= 0xFF67 && c <= 0xFF6F) ||
           std::binary_search(std::begin(k), std::end(k), c);
}

}

bool opens(uint32_t c)
{
    switch (c) {
    case '(':
    case '[':
    case '{':
    case 0x2018:
    case 0x201C:
    case 0x3008:
    case 0x300A:
    case 0x300C:
    case 0x300E:
    case 0x3010:
    case 0x3014:
    case 0x3016:
    case 0x3018:
    case 0x301A:
    case 0x301D:
    case 0xFF08:
    case 0xFF3B:
    case 0xFF5B:
    case 0xFF5F:
    case 0xFF62:
        return true;
    default:
        return false;
    }
}

bool sticks(uint32_t c)
{
    return closes(c) || small_kana(c) || c == 0x30FB || c == 0x30FC || c == 0x3005 || c == 0x303B || c == 0x309D ||
           c == 0x309E || c == 0x30FD || c == 0x30FE || (c >= 0x3099 && c <= 0x309C) || c == 0xFF65 || c == 0xFF70;
}

bool word_cp(uint32_t c) { return !blank(c) && orient(c) == kTurn; }

Script script_of(uint32_t c)
{
    if ((c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) ||
        (c >= 0x20000 && c <= 0x3FFFF) || (c >= 0x3005 && c <= 0x3007))
        return Script::Han;
    if (c >= 0x3041 && c <= 0x309F)
        return Script::Hira;
    if ((c >= 0x30A1 && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF) || (c >= 0xFF66 && c <= 0xFF9F))
        return Script::Kata;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7))
        return Script::Latin;
    return Script::Other;
}

namespace {

bool phrase(Script a, Script b) { return a != Script::Other && b != Script::Other && a != b && b != Script::Hira; }

}

bool vertical_text(std::string_view s)
{
    bool cjk = false;
    for (const char *p = s.data(), *e = p + s.size(); p < e;) {
        uint32_t c = utf8_next(p, e);
        if ((c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xAC00 && c <= 0xD7AF))
            return false;
        Script k = script_of(c);
        cjk = cjk || k == Script::Han || k == Script::Hira || k == Script::Kata;
    }
    return cjk && !bidi_first_rtl(s);
}

size_t TextLayout::bytes() const
{
    return sizeof(TextLayout) + text.capacity() + para.cp.capacity() * 4 + para.at.capacity() * 4 +
           para.type.capacity() * 4 + para.level.capacity() + g.capacity() * sizeof(G);
}

std::vector<RangedFace> ranged_faces(const std::string& dir)
{
    return {
        {dir + "/NotoSansArabic-Light.ttf",
         {{0x0600, 0x06FF}, {0x0750, 0x077F}, {0x0870, 0x08FF}, {0xFB50, 0xFDFF}, {0xFE70, 0xFEFF}, {0x10EFD, 0x10EFF}},
         (uint32_t)HB_SCRIPT_ARABIC,
         true},
        {dir + "/NotoSansHebrew-Light.ttf", {{0x0590, 0x05FF}, {0xFB1D, 0xFB4F}}, (uint32_t)HB_SCRIPT_HEBREW, false},
        {dir + "/NotoSansThai-Light.ttf", {kThaiRange}, (uint32_t)HB_SCRIPT_THAI, false, weight_bit(Weight::Light)},
        {dir + "/NotoSansThai-Regular.ttf",
         {kThaiRange},
         (uint32_t)HB_SCRIPT_THAI,
         false,
         (uint16_t)(kAllWeights & ~weight_bit(Weight::Light))},
    };
}

hb_font_t* Fonts::hb(Face& f)
{
    if (!f.hfont) {
        f.blob = hb_blob_create((const char*)f.map, (unsigned)f.len, HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        f.hface = hb_face_create(f.blob, 0);
        f.hfont = hb_font_create(f.hface);
        hb_made_++;
    }
    if (!hb_buf_) {
        hb_buf_ = hb_buffer_create();
        if (!hb_buffer_allocation_successful(hb_buf_)) {
            hb_buffer_destroy(hb_buf_);
            hb_buf_ = nullptr;
        }
    }
    return f.hfont;
}

void Fonts::drop_hb()
{
    for (Face& f : fall_) {
        if (f.hfont)
            hb_font_destroy(f.hfont);
        if (f.hface)
            hb_face_destroy(f.hface);
        if (f.blob)
            hb_blob_destroy(f.blob);
        f.hfont = nullptr;
        f.hface = nullptr;
        f.blob = nullptr;
    }
    if (hb_buf_)
        hb_buffer_destroy(hb_buf_);
    hb_buf_ = nullptr;
}

std::shared_ptr<const TextLayout> Fonts::lay(const TextStyle& st, std::string_view s, Dir d, bool ready)
{
    layouts_++;
    auto l = std::make_shared<TextLayout>();
    l->text.assign(s);
    if (!bidi_para(l->text, d, l->para)) {
        l->text.clear();
        l->para = BidiPara{};
        l->complete = false;
        return l;
    }
    l->para.cp.shrink_to_fit();
    l->para.at.shrink_to_fit();
    const BidiPara& p = l->para;
    size_t n = p.cp.size();
    auto pick = [&](size_t i, int& fi, int& gid) {
        uint32_t c = apply_case(p.cp[i], st.tcase);
        bool ok = ready ? resolve_ready(st.weight, c, fi, gid, true, st.saver, st.serif)
                        : resolve(st.weight, c, fi, gid, true, st.saver, st.serif);
        if (!ok && (ready || band_))
            l->complete = false;
        return ok || (!ready && !band_);
    };
    size_t i = 0;
    int prev_face = -1;
    uint32_t prev_cp = 0;
    while (i < n) {
        int fi, gid;
        if (bidi_ignorable(p.cp[i]) || !pick(i, fi, gid) || fi < 0) {
            i++;
            continue;
        }
        Face& f = face(fi);
        if (!f.ranged && !st.tabular) {
            uint32_t c = apply_case(p.cp[i], st.tcase);
            const char* next = l->text.c_str() + p.at[i + 1];
            const char* r = next;
            bool over = voiced(fi, prev_face, prev_cp, c, r, gid);
            int adv, lsb;
            stbtt_GetGlyphHMetrics(f.info, gid, &adv, &lsb);
            l->g.push_back({(uint16_t)fi, (uint8_t)p.level[i], (uint32_t)gid, over ? l->g.back().byte : p.at[i],
                            over ? 0 : adv, 0, 0});
            prev_face = fi;
            prev_cp = c;
            i += r == next ? 1 : 2;
            continue;
        }
        prev_face = -1;
        size_t j = i + 1;
        while (j < n) {
            int fj, gj;
            if (!bidi_ignorable(p.cp[j]) &&
                (p.level[j] != p.level[i] || (f.ranged && !in_ranges(f, p.cp[j])) || !pick(j, fj, gj) || fj != fi))
                break;
            j++;
        }
        uint8_t lv = (uint8_t)p.level[i];
        size_t b = p.at[i], e = p.at[j];
        hb_font_t* font = hb(f);
        if (!hb_buf_) {
            l->complete = false;
            i = j;
            continue;
        }
        hb_buffer_clear_contents(hb_buf_);
        hb_buffer_set_direction(hb_buf_, lv & 1 ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
        hb_buffer_set_script(hb_buf_, (hb_script_t)f.script);
        unsigned flags = HB_BUFFER_FLAG_REMOVE_DEFAULT_IGNORABLES;
        if (b == 0)
            flags |= HB_BUFFER_FLAG_BOT;
        if (e == l->text.size())
            flags |= HB_BUFFER_FLAG_EOT;
        hb_buffer_set_flags(hb_buf_, (hb_buffer_flags_t)flags);
        hb_buffer_add_utf8(hb_buf_, l->text.data(), (int)l->text.size(), (unsigned)b, (int)(e - b));
        if (st.tabular)
            hb_shape(font, hb_buf_, kTabularFeatures, (unsigned)std::size(kTabularFeatures));
        else
            hb_shape(font, hb_buf_, nullptr, 0);
        if (!hb_buffer_allocation_successful(hb_buf_)) {
            l->complete = false;
            i = j;
            continue;
        }
        unsigned gn = 0;
        hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(hb_buf_, &gn);
        hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(hb_buf_, &gn);
        size_t at = l->g.size();
        for (unsigned k = 0; k < gn; k++)
            l->g.push_back({(uint16_t)fi, lv, gi[k].codepoint, gi[k].cluster, gp[k].x_advance, gp[k].x_offset,
                            gp[k].y_offset});
        if (lv & 1)
            std::reverse(l->g.begin() + (long)at, l->g.end());
        i = j;
    }
    l->g.shrink_to_fit();
    return l;
}

std::shared_ptr<const TextLayout> Fonts::find_layout(const TextStyle& st, std::string_view s, Dir d, bool ready, int keep)
{
    if (s.size() > kBidiParaMax)
        s = bidi_pieces(s)[0];
    uint64_t h = hash64(s, (uint64_t)st.weight | (uint64_t)st.tcase << 8 | (uint64_t)d << 16 |
                               (uint64_t)st.saver << 24 | (uint64_t)st.serif << 25 | (uint64_t)st.tabular << 26);
    auto hit = lru_map_.find(h);
    if (hit != lru_map_.end())
        for (std::list<Layout>::iterator e : hit->second)
            if (e->text == s && e->weight == st.weight && e->tcase == st.tcase && e->dir == d && e->saver == st.saver &&
                e->serif == st.serif && e->tabular == st.tabular) {
                if (keep == 1)
                    lru_.splice(lru_.begin(), lru_, e);
                return e->l;
            }
    std::shared_ptr<const TextLayout> l = lay(st, s, d, ready);
    if (keep == 0 || !l->complete)
        return l;
    Layout e{std::string(s), st.weight, st.tcase, d, st.saver, st.serif, st.tabular, l->bytes() + s.size(), l};
    std::list<Layout>::iterator at = lru_.insert(keep == 1 ? lru_.begin() : lru_.end(), std::move(e));
    lru_map_[h].push_back(at);
    lru_bytes_ += at->bytes;
    while ((lru_.size() > kLayoutEntries || lru_bytes_ > kLayoutBytes) && lru_.size() > 1) {
        std::list<Layout>::iterator old = std::prev(lru_.end());
        if (old == at)
            old = std::prev(old);
        uint64_t oh = hash64(old->text, (uint64_t)old->weight | (uint64_t)old->tcase << 8 | (uint64_t)old->dir << 16 |
                                         (uint64_t)old->saver << 24 | (uint64_t)old->serif << 25 |
                                         (uint64_t)old->tabular << 26);
        std::vector<std::list<Layout>::iterator>& v = lru_map_[oh];
        v.erase(std::find(v.begin(), v.end(), old));
        if (v.empty())
            lru_map_.erase(oh);
        lru_bytes_ -= old->bytes;
        lru_.erase(old);
    }
    if (lru_bytes_ > lru_high_) {
        lru_high_ = lru_bytes_;
        log_info("text: lru %zu entries, %zu bytes\n", lru_.size(), lru_bytes_);
    }
    return l;
}

std::shared_ptr<const TextLayout> Fonts::layout(const TextStyle& st, std::string_view s, Dir d, int keep)
{
    return find_layout(st, s, d, false, keep);
}

void Fonts::visual_order(const TextLayout& l, size_t b, size_t e)
{
    order_.clear();
    bidi_runs(l.para, b, e, bidi_out_, bidi_lv_, bidi_map_);
    for (const BidiRun& br : bidi_out_) {
        size_t lo = first_at(l, br.b), hi = first_at(l, br.e);
        if (br.level & 1)
            for (size_t k = hi; k > lo; k--)
                order_.push_back((int)k - 1);
        else
            for (size_t k = lo; k < hi; k++)
                order_.push_back((int)k);
    }
}

int Fonts::place(const TextStyle& st, const TextLayout& l, const std::vector<int>& order,
                 std::vector<std::pair<int, int>>& at, std::vector<std::pair<int, int>>* starts)
{
    at.resize(order.size());
    if (starts)
        starts->resize(order.size());
    if (order.empty())
        return 0;
    auto span = std::minmax_element(order.begin(), order.end());
    size_t lo = (size_t)*span.first, hi = (size_t)*span.second;
    unit_.assign(hi - lo + 1, 0);
    for (size_t i = lo + 1; i <= hi; i++)
        unit_[i - lo] = l.g[i].byte == l.g[i - 1].byte || l.g[i].adv == 0 ? unit_[i - 1 - lo] : unit_[i - 1 - lo] + 1;
    int pen = 0, track = 0, kern_gid = 0;
    for (size_t k = 0; k < order.size(); k++) {
        const TextLayout::G& g = l.g[(size_t)order[k]];
        Face& f = face(g.face);
        int u = upem_at(f, st.px);
        bool over = false;
        if (k > 0) {
            const TextLayout::G& q = l.g[(size_t)order[k - 1]];
            over = !f.ranged && !st.tabular && g.adv == 0 && g.byte == q.byte && g.face == q.face &&
                   order[k] == order[k - 1] + 1;
            if (unit_[(size_t)order[k] - lo] != unit_[(size_t)order[k - 1] - lo] && !(f.joined && q.face == g.face))
                track += st.track64;
            if (!over && !f.ranged && owner_of(q.face) == owner_of(g.face) && !(g.level & 1) &&
                order[k] == order[k - 1] + 1)
                pen += scale64(stbtt_GetGlyphKernAdvance(f.info, kern_gid, (int)g.gid), st.px, u);
        }
        int adv = scale64(g.adv, st.px, u), x = pen + track;
        if (starts)
            (*starts)[k] = {pen, track};
        if (over) {
            int a, lsb;
            stbtt_GetGlyphHMetrics(f.info, (int)g.gid, &a, &lsb);
            adv = u != f.upem_raw ? rpx64(a, st.px, u) : scale64(a, st.px, u);
            x = at[k - 1].first + at[k - 1].second - adv;
        } else if (f.ranged) {
            pen = round64(pen);
            adv = rpx64(g.adv, st.px, u);
            x = pen + round64(track);
        } else if (u != f.upem_raw) {
            pen = round64(pen + track) - track;
            adv = rpx64(g.adv, st.px, u);
            x = pen + track;
        }
        at[k] = {x, adv};
        if (!over) {
            pen += adv;
            kern_gid = (int)g.gid;
        }
    }
    return at.back().first + at.back().second;
}

int Fonts::span64(const TextStyle& st, const TextLayout& l, size_t b, size_t e)
{
    visual_order(l, b, e);
    return place(st, l, order_, at_);
}

bool Fonts::prefix64(const TextStyle& st, const TextLayout& l, TextPrefix& p)
{
    p.g.clear();
    if (l.g.empty())
        return false;
    for (int v : l.para.level)
        if (v != (int)l.para.base)
            return false;
    visual_order(l, 0, l.text.size());
    place(st, l, order_, at_, &starts_);
    p.g.resize(l.g.size());
    for (size_t k = 0; k < order_.size(); k++) {
        size_t i = (size_t)order_[k];
        const Face& f = face(l.g[i].face);
        p.g[i] = {at_[k].first, at_[k].first + at_[k].second, starts_[k].first, starts_[k].second,
                  f.ranged || upem_at(f, st.px) != f.upem_raw};
    }
    p.rtl = l.para.base & 1;
    return true;
}

bool TextPrefix::span64(const TextLayout& l, size_t b, size_t e, int& w) const
{
    if (g.empty())
        return false;
    size_t i = first_at(l, b), j = first_at(l, e);
    if (j <= i) {
        w = 0;
        return true;
    }
    const G& s = g[rtl ? j - 1 : i];
    if (s.track % 64 != 0 || (!s.ranged && s.pen % 64 != 0))
        return false;
    w = g[rtl ? i : j - 1].end - s.x;
    return true;
}

void Fonts::run_into(GlyphRun& r, const TextStyle& st, const TextLayout& l, size_t b, size_t e)
{
    r.st = st;
    r.plain.clear();
    r.is_plain = false;
    r.g.clear();
    r.up = r.down = r.ink_top64 = r.ink_bottom64 = r.ink_right64 = 0;
    r.ranged = false;
    r.complete = l.complete;
    visual_order(l, b, e);
    r.width64 = place(st, l, order_, at_);
    r.g.reserve(order_.size());
    for (size_t k = 0; k < order_.size(); k++) {
        const TextLayout::G& g = l.g[(size_t)order_[k]];
        Face& f = face(g.face);
        GlyphRun::G o{g.face, g.gid, at_[k].first, 0, 0, g.byte};
        int u = upem_at(f, st.px);
        if (f.ranged) {
            o.dx64 = rpx64(g.dx, st.px, u);
            o.dy64 = -rpx64(g.dy, st.px, u);
            r.ranged = true;
            if (int bx[4]; table_box(f, (int)g.gid, bx)) {
                r.ink_top64 = std::max(r.ink_top64, scale64(bx[3], st.px, u) - o.dy64);
                r.ink_bottom64 = std::max(r.ink_bottom64, o.dy64 - scale64(bx[1], st.px, u));
                r.ink_right64 = std::max(r.ink_right64, o.x64 + o.dx64 + scale64(bx[2], st.px, u) - r.width64);
            }
        }
        int lift = (std::max(0, -o.dy64) >> 6) + ceil_px(rise_at(f, st.px)), drop = std::max(0, o.dy64) >> 6;
        r.up = std::max(r.up, (f.top * st.px + u - 1) / u + 1 + lift);
        r.down = std::max(r.down, (f.bottom * st.px + u - 1) / u + 1 + drop);
        r.g.push_back(o);
    }
}

GlyphRun Fonts::run(const TextStyle& st, const TextLayout& l, size_t b, size_t e)
{
    GlyphRun r;
    run_into(r, st, l, b, e);
    return r;
}

void Fonts::run_into(GlyphRun& r, const TextStyle& st, std::string_view s, Dir d)
{
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, band_, 1);
    run_into(r, st, *l, 0, l->text.size());
}

GlyphRun Fonts::run(const TextStyle& st, std::string_view s, Dir d)
{
    GlyphRun r;
    run_into(r, st, s, d);
    return r;
}

bool Fonts::ink_rows(const GlyphRun& r, int& top, int& bottom)
{
    return ink_rows(r, 0, INT_MIN, INT_MAX, top, bottom);
}

bool Fonts::ink_row(int face, int px, int gid, InkRow& out)
{
    uint64_t key = key_of(0, face, px, gid);
    InkRow& at = ink_rows_[(size_t)((key * 0x9E3779B97F4A7C15ull) >> 54)];
    if (at.key != key) {
        Rect b;
        if (!glyph_box(face, px, gid, b))
            return false;
        at = b.empty() ? InkRow{key} : InkRow{key, (int16_t)b.x0, (int16_t)b.x1, (int16_t)b.y0, (int16_t)b.y1};
    }
    out = at;
    return true;
}

bool Fonts::ink_rows(const GlyphRun& r, int x64, int x0, int x1, int& top, int& bottom)
{
    top = bottom = 0;
    bool any = false;
    for (const GlyphRun::G& g : r.g) {
        InkRow at;
        if (!ink_row(g.face, r.st.px, (int)g.gid, at))
            return false;
        int sx = (x64 + g.x64 + g.dx64 + 32) >> 6;
        if (at.y0 == at.y1 || sx + at.x1 <= x0 || sx + at.x0 >= x1)
            continue;
        int dy = g.dy64 >> 6;
        top = any ? std::min(top, at.y0 + dy) : at.y0 + dy;
        bottom = any ? std::max(bottom, at.y1 + dy) : at.y1 + dy;
        any = true;
    }
    return r.complete;
}

bool Fonts::ink_gap(const GlyphRun& up, int up64, int up_base, const GlyphRun& lo, int lo64, int lo_base, int x0,
                    int x1, int& gap)
{
    for (const GlyphRun::G& u : up.g) {
        InkRow a;
        if (!ink_row(u.face, up.st.px, (int)u.gid, a))
            return false;
        int ux = (up64 + u.x64 + u.dx64 + 32) >> 6;
        int u0 = std::max(x0, ux + a.x0), u1 = std::min(x1, ux + a.x1);
        if (a.y0 == a.y1 || u0 >= u1)
            continue;
        int bottom = up_base + a.y1 + (u.dy64 >> 6);
        for (const GlyphRun::G& l : lo.g) {
            InkRow b;
            if (!ink_row(l.face, lo.st.px, (int)l.gid, b))
                return false;
            int lx = (lo64 + l.x64 + l.dx64 + 32) >> 6;
            if (b.y0 != b.y1 && lx + b.x1 > u0 && lx + b.x0 < u1)
                gap = std::min(gap, lo_base + b.y0 + (l.dy64 >> 6) - bottom);
        }
    }
    return up.complete && lo.complete;
}

bool Fonts::ho_band(const TextStyle& st, int& top, int& bottom)
{
    uint64_t key = ((uint64_t)st.px << 8) | ((uint64_t)st.weight << 4) | ((uint64_t)st.tcase << 2) |
                   ((uint64_t)st.saver << 1) | (uint64_t)st.serif;
    InkRow& at = ho_rows_[(size_t)((key * 0x9E3779B97F4A7C15ull) >> 59)];
    if (at.key != key) {
        int t = 0, b = 0;
        if (!ink_rows(run(st, "HO", Dir::Ltr), t, b))
            return false;
        at = InkRow{key, 0, 0, (int16_t)t, (int16_t)b};
    }
    top = at.y0;
    bottom = at.y1;
    return true;
}

void Fonts::vertical_units(const TextStyle& st, std::string_view s, VertTurn turn, VerticalLine& v,
                           std::vector<VerticalUnit>& units)
{
    bool all = turn == VertTurn::All;
    v.g.clear();
    v.complete = true;
    units.clear();
    v.st = st;
    std::string text(s);
    std::vector<uint32_t> cp, at;
    for (const char *p = text.data(), *e = p + text.size(); p < e;) {
        at.push_back((uint32_t)(p - text.data()));
        cp.push_back(apply_case(utf8_next(p, e), st.tcase));
    }
    at.push_back((uint32_t)text.size());
    size_t n = cp.size();
    int px = st.px, em = px * 64;
    auto unit = [&](size_t g0, size_t i, size_t j, int len, bool space) {
        size_t last = j - 1;
        while (last > i && bidi_mark(cp[last]))
            last--;
        units.push_back(
            {g0, v.g.size(), at[i], at[j], cp[i], cp[last], len, script_of(cp[i]), script_of(cp[last]), space});
    };
    auto upright = [&](int fi, uint32_t gid, uint32_t byte) {
        Face& f = face(fi);
        int u = upem_at(f, px), adv = 0, lsb = 0, a = 0, d = 0, gap = 0;
        stbtt_GetGlyphHMetrics(f.info, (int)gid, &adv, &lsb);
        if (!stbtt_GetFontVMetricsOS2(f.info, &a, &d, &gap) || a <= d)
            stbtt_GetFontVMetrics(f.info, &a, &d, &gap);
        int top = a > d ? (int)((int64_t)a * f.upem_raw / (a - d)) : a;
        v.g.push_back({(uint16_t)fi, 0, 0, gid, byte, -scale64(adv, px, u) / 2,
                       (em - scale64(f.upem_raw, px, u)) / 2 + scale64(top, px, u) + rise_at(f, px), {}});
        return em;
    };
    int step = em * 4 / 5;
    size_t roman = SIZE_MAX;
    auto letter = [&](int fi, uint32_t gid, uint32_t byte, int y) {
        Face& f = face(fi);
        int u = upem_at(f, px), adv = 0, lsb = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphHMetrics(f.info, (int)gid, &adv, &lsb);
        bool ink = bounds(f, (int)gid, x0, y0, x1, y1);
        int cx = ink ? scale64(x0 + x1, px, u) / 2 : scale64(adv, px, u) / 2;
        int cy = ink ? scale64(y0 + y1, px, u) / 2 : 0;
        v.g.push_back({(uint16_t)fi, 0, 0, gid, byte, -cx, y + step / 2 + cy + rise_at(f, px), {}});
    };
    auto mark = [&](int fi, uint32_t gid, uint32_t byte) {
        Face& f = face(fi);
        int u = upem_at(f, px), adv = 0, lsb = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphHMetrics(f.info, (int)gid, &adv, &lsb);
        int mid = bounds(f, (int)gid, x0, y0, x1, y1) ? scale64(y0 + y1, px, u) / 2 : 0;
        v.g.push_back({(uint16_t)fi, 90, 0, gid, byte, -mid - rise_at(f, px), 0, {}});
        return scale64(adv, px, u);
    };
    for (size_t i = 0; i < n;) {
        if (bidi_ignorable(cp[i])) {
            i++;
            continue;
        }
        size_t g0 = v.g.size(), j = i + 1;
        if (blank(cp[i]) || all || orient(cp[i]) == kTurn) {
            bool space = blank(cp[i]);
            while (j < n && blank(cp[j]) == space && (space || all || orient(cp[j]) == kTurn))
                j++;
            bool tcy = !all && !space && j - i <= 2 &&
                       std::all_of(cp.begin() + (long)i, cp.begin() + (long)j, [](uint32_t c) {
                           return c >= '0' && c <= '9';
                       });
            if (space && roman == units.size() && j < n && script_of(cp[j]) == Script::Latin) {
                unit(g0, i, j, em / 2, true);
                i = j;
                continue;
            }
            if (turn == VertTurn::None && !space && !tcy &&
                std::any_of(cp.begin() + (long)i, cp.begin() + (long)j,
                            [](uint32_t c) { return script_of(c) == Script::Latin; })) {
                int len = 0;
                for (size_t k = i; k < j; k++) {
                    int fi = -1, gid = 0;
                    if (bidi_ignorable(cp[k]))
                        continue;
                    if (!resolve(st.weight, cp[k], fi, gid, true, st.saver, st.serif) && band_) {
                        v.complete = false;
                        continue;
                    }
                    if (fi < 0)
                        continue;
                    letter(fi, (uint32_t)gid, at[k], len);
                    len += step;
                }
                unit(g0, i, j, len, false);
                roman = units.size();
                i = j;
                continue;
            }
            std::shared_ptr<const TextLayout> l =
                find_layout(st, std::string_view(text).substr(at[i], at[j] - at[i]), Dir::Ltr, false, 0);
            GlyphRun r = run(st, *l, 0, l->text.size());
            v.complete = v.complete && r.complete;
            int asc = 0, desc = 0;
            if (!r.g.empty()) {
                Face& f = face(r.g[0].face);
                int a = 0, d = 0, gap = 0, u = upem_at(f, px);
                stbtt_GetFontVMetrics(f.info, &a, &d, &gap);
                asc = scale64(a, px, u);
                desc = scale64(-d, px, u);
            }
            if (!space)
                for (const GlyphRun::G& g : r.g) {
                    uint32_t byte = at[i] + g.byte;
                    if (tcy)
                        v.g.push_back({g.face, 0, 0, g.gid, byte, g.x64 + g.dx64 - r.width64 / 2,
                                       (em - asc - desc) / 2 + asc + g.dy64, {}});
                    else
                        v.g.push_back({g.face, 90, 0, g.gid, byte, (desc - asc) / 2 - g.dy64, g.x64 + g.dx64, {}});
                }
            unit(g0, i, j, tcy ? em : r.width64, space);
            i = j;
            continue;
        }
        while (j < n && !blank(cp[j]) && (orient(cp[j]) != kTurn || bidi_ignorable(cp[j])))
            j++;
        std::vector<int> fis(j - i, -1), gids(j - i, 0);
        for (size_t k = i; k < j; k++) {
            int fi = -1, gid = 0;
            if (bidi_ignorable(cp[k]))
                continue;
            if (!resolve(st.weight, cp[k], fi, gid, true, st.saver, st.serif) && band_) {
                v.complete = false;
                continue;
            }
            fis[k - i] = fi;
            gids[k - i] = gid;
        }
        for (size_t k = i; k < j;) {
            int fi = fis[k - i];
            if (fi < 0) {
                k++;
                continue;
            }
            int own = owner_of(fi);
            Face& of = face(own);
            if (!of.map) {
                size_t g = v.g.size();
                uint32_t gid = (uint32_t)gids[k - i];
                unit(g, k, k + 1, orient(cp[k]) == kUpOrTurn ? mark(fi, gid, at[k]) : upright(fi, gid, at[k]), false);
                k++;
                continue;
            }
            size_t m = k + 1;
            while (m < j && (bidi_ignorable(cp[m]) || (fis[m - i] >= 0 && owner_of(fis[m - i]) == own)))
                m++;
            hb_font_t* font = hb(of);
            if (!hb_buf_) {
                v.complete = false;
                k = m;
                continue;
            }
            hb_buffer_clear_contents(hb_buf_);
            hb_buffer_set_direction(hb_buf_, HB_DIRECTION_TTB);
            hb_buffer_set_script(hb_buf_, HB_SCRIPT_HAN);
            unsigned flags = HB_BUFFER_FLAG_REMOVE_DEFAULT_IGNORABLES;
            if (at[k] == 0)
                flags |= HB_BUFFER_FLAG_BOT;
            if (at[m] == text.size())
                flags |= HB_BUFFER_FLAG_EOT;
            hb_buffer_set_flags(hb_buf_, (hb_buffer_flags_t)flags);
            hb_buffer_add_utf32(hb_buf_, cp.data(), (int)n, (unsigned)k, (int)(m - k));
            hb_shape(font, hb_buf_, kVertFeatures, (unsigned)std::size(kVertFeatures));
            if (!hb_buffer_allocation_successful(hb_buf_)) {
                v.complete = false;
                k = m;
                continue;
            }
            unsigned gn = 0;
            hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(hb_buf_, &gn);
            for (unsigned q = 0; q < gn;) {
                uint32_t cl = gi[q].cluster;
                unsigned r = q + 1;
                while (r < gn && gi[r].cluster == cl)
                    r++;
                size_t c = cl;
                size_t ce = r < gn ? gi[r].cluster : m;
                ce = std::max(ce, c + 1);
                int f = fis[c - i] >= 0 ? fis[c - i] : own, len = 0;
                size_t g = v.g.size();
                uint32_t b = at[c];
                for (unsigned t = q; t < r; t++) {
                    uint32_t gid = gi[t].codepoint;
                    bool alt = gid != (uint32_t)gids[c - i];
                    len = std::max(len, orient(cp[c]) == kUpOrTurn && !alt ? mark(f, gid, b) : upright(f, gid, b));
                    if (t > q && v.g[g].angle == 0 && v.g.back().angle == 0) {
                        Face& ff = face(f);
                        int fu = upem_at(ff, px), ba = 0, ma = 0, lsb = 0;
                        stbtt_GetGlyphHMetrics(ff.info, (int)v.g[g].gid, &ba, &lsb);
                        stbtt_GetGlyphHMetrics(ff.info, (int)gid, &ma, &lsb);
                        v.g.back().x64 = v.g[g].x64 + scale64(ba, px, fu) - scale64(ma, px, fu);
                    }
                }
                unit(g, c, ce, len, false);
                q = r;
            }
            k = m;
        }
        i = j;
    }
}

VerticalLine Fonts::vertical(const TextStyle& st, std::string_view s, int max64, int pitch64)
{
    VerticalLine v;
    std::vector<VerticalUnit> units;
    vertical_units(st, s, VertTurn::None, v, units);
    int px = st.px, em = px * 64;
    auto span = [&](size_t a, size_t b) {
        while (a < b && units[a].blank)
            a++;
        while (b > a && units[b - 1].blank)
            b--;
        int64_t t = 0;
        for (size_t k = a; k < b; k++)
            t += units[k].len + (k > a ? st.track64 : 0);
        return t;
    };
    size_t cut = units.size();
    if (max64 > 0 && span(0, units.size()) > max64) {
        int64_t best = INT64_MAX;
        for (size_t k = 1; k < units.size(); k++) {
            const VerticalUnit &a = units[k - 1], &b = units[k];
            if ((!b.blank && sticks(b.c0)) || (!a.blank && opens(a.c1)))
                continue;
            int64_t l1 = span(0, k), l2 = span(k, units.size()), most = std::max(l1, l2);
            if (!l1 || !l2)
                continue;
            int kind = a.blank || b.blank || closes(a.c1) || opens(b.c0) ? 0 : phrase(a.s1, b.s0) ? 1 : 2;
            int64_t cost = most + (int64_t)kind * 2 * em + (most > max64 ? (int64_t)1 << 40 : 0);
            if (cost < best) {
                best = cost;
                cut = k;
            }
        }
    }
    int ncol = units.empty() ? 0 : cut < units.size() ? 2 : 1;
    v.width64 = ncol ? em + (ncol - 1) * pitch64 : 0;
    for (int c = 0; c < ncol; c++) {
        size_t a = c ? cut : 0, b = c ? units.size() : cut;
        while (a < b && units[a].blank)
            a++;
        while (b > a && units[b - 1].blank)
            b--;
        VerticalLine::Col col;
        col.x64 = v.width64 - em / 2 - c * pitch64;
        if (a < b) {
            col.b = units[a].b;
            col.e = units[b - 1].e;
        }
        int pen = 0;
        for (size_t k = a; k < b; k++) {
            if (k > a)
                pen += st.track64;
            for (size_t q = units[k].g0; q < units[k].g1; q++) {
                VerticalLine::G& o = v.g[q];
                o.col = (uint8_t)c;
                o.x64 += col.x64;
                o.y64 += pen;
            }
            pen += units[k].len;
        }
        col.len64 = pen;
        v.height64 = std::max(v.height64, pen);
        v.cols.push_back(col);
    }
    for (VerticalLine::G& o : v.g) {
        Rect b;
        if (!glyph_box(o.face, px, (int)o.gid, b) || b.empty())
            continue;
        int x = floor_px(o.x64 + 32), y = floor_px(o.y64 + 32);
        o.box = o.angle ? Rect{x - b.y1, y + b.x0, x - b.y0, y + b.x1} : Rect{x + b.x0, y + b.y0, x + b.x1, y + b.y1};
    }
    v.fits = max64 <= 0 || v.height64 <= max64;
    return v;
}

bool Fonts::draw(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a)
{
    return draw_run(c, r, x64, baseline, rgb, a, nullptr);
}

bool Fonts::draw(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a, const Zoom& z)
{
    return draw_run(c, r, x64, baseline, rgb, a, z.on() ? &z : nullptr);
}

bool Fonts::blend_puts(Canvas& c, uint32_t rgb, int a)
{
    bool all = true;
    Rect u{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
    run_glyphs_.clear();
    for (const Put& p : run_puts_) {
        Cache& cache = key_bucket(p.key) ? scaled_ : plain_;
        auto it = cache.map.find(p.key);
        const Glyph* g = it == cache.map.end() || it->second.w <= 0 ? nullptr : &it->second;
        run_glyphs_.push_back(g);
        all = all && g;
        if (g)
            u = {std::min(u.x0, p.x), std::min(u.y0, p.y), std::max(u.x1, p.x + g->w), std::max(u.y1, p.y + g->h)};
    }
    Rect clip = c.clip();
    u = u.intersect(clip);
    if (u.empty())
        return all;
#ifndef FD_ALSA
    if (puts_)
        for (size_t k = 0; k < run_puts_.size(); k++)
            if (const Glyph* g = run_glyphs_[k])
                puts_->push_back({run_puts_[k].x, run_puts_[k].y, g->w, g->h, g->rot.data()});
#endif
    auto add = [&](const Put& p, const Glyph& g, Rect s) {
        int mw = s.x1 - s.x0, mh = s.y1 - s.y0;
        for (int y = std::max(p.y, s.y0); y < std::min(p.y + g.h, s.y1); y++)
            for (int x = std::max(p.x, s.x0); x < std::min(p.x + g.w, s.x1); x++) {
                uint8_t& m = mask_[LiveL::index(mw, mh, x - s.x0, y - s.y0)];
                m = union8(m, g.rot[LiveL::index(g.w, g.h, x - p.x, y - p.y)]);
            }
    };
    size_t n = run_puts_.size();
    if (!sets_) {
        prof::Scope pu(prof::GlyphUnion);
        mask_.assign((size_t)(u.x1 - u.x0) * (u.y1 - u.y0), 0);
        for (size_t k = 0; k < n; k++)
            if (run_glyphs_[k])
                add(run_puts_[k], *run_glyphs_[k], u);
        prof::Scope pb(prof::GlyphBlend);
        c.coverage(mask_.data(), u.x1 - u.x0, u.y1 - u.y0, u.x0, u.y0, rgb, a);
        return all;
    }
    uint32_t aa_of[256];
    const uint32_t* tab = nullptr;
    if (std::is_same_v<LiveF, R565> && !c.mask()) {
        for (int v = 0; v < 256; v++)
            aa_of[v] = (uint32_t)((v + 1) * a >> 8);
        tab = aa_of;
    }
    auto box = [&](size_t k) {
        const Put& p = run_puts_[k];
        const Glyph* g = run_glyphs_[k];
        return g ? Rect{p.x, p.y, p.x + g->w, p.y + g->h}.intersect(clip) : Rect{};
    };
    run_sets_.resize(2 * n);
    int* up = run_sets_.data();
    int* ord = up + n;
    size_t shown = 0;
    for (size_t k = 0; k < n; k++) {
        up[k] = (int)k;
        if (!box(k).empty())
            ord[shown++] = (int)k;
    }
    std::sort(ord, ord + shown, [&](int i, int j) { return box((size_t)i).x0 < box((size_t)j).x0; });
    auto find = [&](int k) {
        while (up[k] != k)
            k = up[k] = up[up[k]];
        return k;
    };
    for (size_t i = 0; i < shown; i++) {
        Rect bi = box((size_t)ord[i]);
        for (size_t j = i + 1; j < shown; j++) {
            Rect bj = box((size_t)ord[j]);
            if (bj.x0 >= bi.x1)
                break;
            if (bj.y0 < bi.y1 && bi.y0 < bj.y1) {
                int ri = find(ord[i]), rj = find(ord[j]);
                if (ri != rj)
                    up[std::max(ri, rj)] = std::min(ri, rj);
            }
        }
    }
    int* joined = ord;
    std::fill_n(joined, n, 0);
    for (size_t k = 0; k < n; k++)
        if (up[k] != (int)k)
            joined[find((int)k)] = 1;
    for (size_t k = 0; k < n; k++) {
        const Glyph* g = run_glyphs_[k];
        Rect s = box(k);
        if (up[k] != (int)k || s.empty())
            continue;
        if (!joined[k]) {
            straight_++;
            prof::Scope pb(prof::GlyphBlend);
            c.coverage(g->rot.data(), g->w, g->h, run_puts_[k].x, run_puts_[k].y, rgb, a, tab);
            continue;
        }
        prof::Scope pu(prof::GlyphUnion);
        for (size_t j = k + 1; j < n; j++)
            if (find((int)j) == (int)k)
                s = s.unite(box(j));
        int mw = s.x1 - s.x0;
        mask_.assign((size_t)mw * (s.y1 - s.y0), 0);
        for (size_t j = k; j < n; j++) {
            if (find((int)j) != (int)k)
                continue;
            set_glyphs_++;
            const Put& p = run_puts_[j];
            const Glyph& q = *run_glyphs_[j];
            int x0 = std::max(p.x, s.x0), nx = std::min(p.x + q.w, s.x1) - x0;
            for (int y = std::max(p.y, s.y0); y < std::min(p.y + q.h, s.y1); y++) {
                uint8_t* m = mask_.data() + (size_t)(y - s.y0) * mw + (x0 - s.x0);
                const uint8_t* v = q.rot.data() + (size_t)(y - p.y) * q.w + (x0 - p.x);
                for (int i = 0; i < nx; i++)
                    m[i] = union8(m[i], v[i]);
            }
        }
        prof::Scope pb(prof::GlyphBlend);
        c.coverage(mask_.data(), mw, s.y1 - s.y0, s.x0, s.y0, rgb, a, tab);
    }
    return all;
}

bool Fonts::draw_run(Canvas& c, const GlyphRun& r, int x64, int baseline, uint32_t rgb, int a, const Zoom* z)
{
    if (r.is_plain)
        return z ? draw(c, r.st, r.plain.c_str(), x64, baseline, rgb, a, *z)
                 : draw(c, r.st, r.plain.c_str(), x64, baseline, rgb, a);
    prof::Scope ps(prof::Glyph);
    Rect clip = c.clip();
    int px = r.st.px;
    int bucket = z ? press_bucket(px, z->s) : 0;
    int base = z ? (z->y(baseline * 64) + 32) >> 6 : baseline;
    if (r.g.empty() || ((!z || z->s <= kOne) && (base + r.down <= clip.y0 || base - r.up >= clip.y1)))
        return true;
    bool hold = th_.joinable() && (budget_ >= 0 || band_) && a > 0;
    bool merge = a > 0;
    bool complete = r.complete || !band_, miss = false, subst = false, gap = false;
    int ay = inside(base - px / 2, clip.y0, clip.y1), x0 = INT_MAX, x1 = INT_MIN;
    run_puts_.clear();
    for (const GlyphRun::G& g : r.g) {
        int at64 = x64 + g.x64 + g.dx64;
        int sx = ((z ? z->x(at64) : at64) + 32) >> 6;
        Face& f = face(g.face);
        int lo = -px, hi = 2 * px;
        if (int bx[4]; table_box(f, (int)g.gid, bx)) {
            lo = floor_px(scale64(bx[0], px, upem_at(f, px))) - 1;
            hi = ceil_px(scale64(bx[2], px, upem_at(f, px))) + 1;
        }
        if (sx + hi <= clip.x0 || sx + lo >= clip.x1)
            continue;
        x0 = std::min(x0, sx);
        x1 = std::max(x1, sx + hi);
        if (a <= 0)
            continue;
        bool pending = false;
        int ax = inside(sx, clip.x0, clip.x1);
        uint64_t got = key_of(0, g.face, px, (int)g.gid);
        Glyph* gl = bucket ? scaled(g.face, px, (int)g.gid, bucket, ax, ay, pending, miss, subst, got)
                           : glyph(g.face, px, (int)g.gid, ax, ay, pending, miss);
        if (pending) {
            complete = false;
            gap = gap || !gl;
        }
        if (!gl || gl->w <= 0)
            continue;
        int gy = (z ? (z->y(baseline * 64 + g.dy64) + 32) >> 6 : baseline + (g.dy64 >> 6)) + gl->yoff;
        run_puts_.push_back({got, sx + gl->xoff, gy});
    }
    if (band_ && !complete)
        gap = true;
    bool show = !hold || (!miss && (z ? !gap : complete));
    if (show && merge)
        complete = blend_puts(c, rgb, a) && complete;
    if ((miss && need_ == Need::Visible) || (subst && (budget_ < 0 || need_ == Need::Visible)))
        owed_epoch_++;
    if (a > 0 && x0 <= x1)
        note(clip, x0, x1, base, px);
    return complete;
}

bool Fonts::warm(const TextStyle& st, std::string_view s, Dir d, Need n, int bucket)
{
    if (!th_.joinable())
        return false;
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, true, 2);
    for (const TextLayout::G& g : l->g) {
        uint64_t k = key_of(bucket, g.face, st.px, (int)g.gid);
        if (!(bucket ? scaled_ : plain_).map.count(k)) {
            note_src(k, src_);
            ask(k, n, false, false, -1, -1);
        }
    }
    return l->complete;
}

bool Fonts::cached(const TextStyle& st, std::string_view s, Dir d, int bucket)
{
    if (!th_.joinable())
        return true;
    std::shared_ptr<const TextLayout> l = find_layout(st, s, d, true, 1);
    if (!l->complete)
        return false;
    for (const TextLayout::G& g : l->g)
        if (!(bucket ? scaled_ : plain_).map.count(key_of(bucket, g.face, st.px, (int)g.gid)))
            return false;
    return true;
}

}
