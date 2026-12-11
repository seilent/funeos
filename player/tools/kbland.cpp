#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

#include "../gfx/canvas.h"
#include "../gfx/font.h"
#include "../gfx/png.h"
#include "../gfx/rscratch.h"
#include "../gfx/shape.h"
#include "../lib/util.h"
#include "../ui/accent.h"
#include "../ui/hud.h"
#include "../ui/keyboard.h"
#include "../ui/roles.h"
#include "../ui/size.h"

namespace fd {

namespace {

constexpr fx kW = fx_int(480), kH = fx_int(360);
constexpr uint32_t kKa = 0x304B;
constexpr int64_t kToastAt = 1000;
const char* const kStates[] = {"text",       "textnokana", "petal",  "petal:accentoff", "petal:light", "pass",
                               "passhidden", "passhex",    "number", "refused",         "refused:key2"};
const std::string kSsid = "Apartment 4B Guest Network 5 GHz";

KbRequest text_req(const std::string& initial)
{
    KbRequest r;
    r.title = "keyboard test";
    r.initial = initial;
    r.min = 1;
    return r;
}

KbRequest pass_req(const std::string& title, const std::string& initial)
{
    KbRequest r;
    r.target = KbTarget::WifiPassword;
    r.title = title;
    r.kind = KbKind::Password;
    r.initial = initial;
    r.min = 8;
    r.max = 64;
    return r;
}

std::string hex_of(const std::string& s)
{
    const char* digits = "0123456789abcdef";
    std::string out;
    for (unsigned char ch : s) {
        out += digits[ch >> 4];
        out += digits[ch & 15];
    }
    return out;
}

bool stage(Keyboard& kb, Toast& toast, const std::string& state)
{
    kb.set_canvas(kW, kH);
    kb.set_live_done(true);
    kb.set_kana(state != "textnokana");
    set_accent_off(state == "petal:accentoff");
    if (state == "text" || state == "textnokana") {
        kb.open(text_req("Hello, funeos 42"));
    } else if (state.rfind("petal", 0) == 0) {
        kb.open(text_req("Hello"));
        kb.focus_on(7);
        kb.pad(KbPad::Accept, false, 0);
        kb.pad(KbPad::Left, false, 0);
    } else if (state == "pass" || state == "passhex") {
        kb.open(pass_req(state == "pass" ? kSsid : hex_of(kSsid), ""));
    } else if (state == "passhidden") {
        std::string key;
        while (key.size() < 64)
            key += "correct horse 42 ";
        key.resize(64);
        kb.open(pass_req(kSsid, key));
        kb.focus_on(Keyboard::Toggle);
        kb.pad(KbPad::Accept, false, 0);
    } else if (state == "number") {
        KbRequest r;
        r.title = "frequency";
        r.kind = KbKind::Number;
        r.initial = "1000";
        r.min = 1;
        r.max = 5;
        r.unit = "hz";
        kb.open(r);
    } else if (state == "refused" || state == "refused:key2") {
        KbRequest r = text_req("");
        r.target = KbTarget::WifiSsid;
        r.title = "other network";
        r.max = 32;
        kb.open(r);
        if (state == "refused:key2")
            kb.focus_on(2);
        if (kb.pad(KbPad::Start, false, 0) != Keyboard::Act::Refused)
            return false;
        toast.show(0, kb.request().title, kb.refusal());
        toast.set_place(Toast::Top, 0);
    } else {
        return false;
    }
    return true;
}

void paint(Keyboard& kb, Toast& toast, Fonts& fonts, Buffer& b)
{
    Canvas c(b.surface());
    fonts.begin_frame(-1);
    bool shown = toast.visible(kToastAt);
    kb.render(c, fonts, false, shown);
    if (kb.fan()) {
        struct Src : FrameSources {
            const Keyboard* kb = nullptr;
            bool layer(uint16_t id, LayerRef& r) const override
            {
                int k = id - 1;
                if (k < 0 || k > 1 || !kb->fan_cov(k))
                    return false;
                r.s = Keyboard::fan_view(k);
                r.mask = kb->fan_cov(k);
                r.fmt = LayerFmt::Cover;
                r.keyed = false;
                return true;
            }
        } src;
        kb.fan_prep(fonts);
        src.kb = &kb;
        Frame fr;
        fr.reset(kb.ground(), "kbd", 0, 0, 0);
        kb.fan_ops(fr, kb.fan_look(kToastAt), 1, 1, 2);
        FrameScratch scratch;
        c.set_clip(kScreen);
        frame_draw_ops(fr, 0, fr.n, c, src, scratch);
    }
    if (shown)
        toast.draw(c, fonts, kToastAt);
}

bool read_palette(const char* path, KbPalette& p)
{
    struct Field {
        const char* name;
        uint32_t KbPalette::*at;
    };
    const Field fields[] = {{"ground", &KbPalette::ground},
                            {"key", &KbPalette::key},
                            {"key_pressed", &KbPalette::key_pressed},
                            {"key_text", &KbPalette::key_text},
                            {"dim", &KbPalette::dim},
                            {"field", &KbPalette::field},
                            {"accent", &KbPalette::accent},
                            {"pick_text", &KbPalette::pick_text}};
    FILE* f = fopen(path, "r");
    if (!f)
        return false;
    char name[32];
    unsigned v = 0;
    int got = 0;
    while (fscanf(f, "%31s #%6x", name, &v) == 2)
        for (size_t i = 0; i < std::size(fields); i++)
            if (!strcmp(name, fields[i].name)) {
                p.*fields[i].at = v;
                got |= 1 << i;
            }
    fclose(f);
    return got == (1 << std::size(fields)) - 1;
}

bool kana_key(const Keyboard& kb, const std::string& state)
{
    return kb.request().kind == KbKind::Text && state != "textnokana";
}

bool in_canvas(fx x, fx y, fx w, fx h) { return x >= 0 && y >= 0 && x + w <= kW && y + h <= kH; }

bool fan_in(const Keyboard& kb)
{
    const KbFan& f = kb.fan_layout();
    fx h = tok::kb_fieldH / 2;
    bool in = true;
    for (int i = 0; kb.fan() && i < f.n; i++) {
        const KbFan::Place& p = f.place[f.at[i]];
        in = in && in_canvas(f.x[i] - h, f.row_y - h, 2 * h, 2 * h) &&
             in_canvas(p.x - p.side / 2, p.y - p.side / 2, p.side, p.side);
    }
    return in;
}

uint32_t rgb(Buffer& b, int x, int y) { return LiveF::unpack(b.surface().at(x, y)) & 0xFFFFFF; }

bool ring_at(Buffer& b, Rect r)
{
    int mx = (r.x0 + r.x1) / 2, my = (r.y0 + r.y1) / 2;
    return rgb(b, r.x0, my) == kWhite && rgb(b, r.x1 - 1, my) == kWhite && rgb(b, mx, r.y0) == kWhite &&
           rgb(b, mx, r.y1 - 1) == kWhite && rgb(b, r.x0 - 1, my) != kWhite && rgb(b, r.x1, my) != kWhite &&
           rgb(b, mx, r.y0 - 1) != kWhite && rgb(b, mx, r.y1) != kWhite;
}

Rect px_of(const Keyboard::Key& k) { return {px(k.x), px(k.y), px(k.x + k.w), px(k.y + k.h)}; }

bool on_toggle(Keyboard& kb, fx x, fx y)
{
    kb.focus_on(1);
    kb.event({Ev::TouchDown, 0, x, y}, 0);
    bool on = kb.focus_code() == Keyboard::Toggle;
    kb.cancel_touch();
    return on;
}

bool word_at(Keyboard& kb, Fonts& fonts, int& x64, int& w64)
{
    Buffer b;
    Toast none;
    std::vector<Fonts::DrawRec> recs;
    fonts.record_draws(&recs);
    paint(kb, none, fonts, b);
    fonts.record_draws(nullptr);
    int want = role::listCount.style().px;
    for (const Fonts::DrawRec& d : recs)
        if (d.px == want && d.base > px(tok::kb_fieldTop) && d.base < px(tok::kb_fieldTop + tok::kb_fieldH)) {
            x64 = d.x64;
            w64 = d.w64;
            return true;
        }
    return false;
}

void hide(Keyboard& kb, bool on)
{
    if (kb.hidden() == on)
        return;
    kb.focus_on(Keyboard::Toggle);
    kb.pad(KbPad::Accept, false, 0);
    kb.focus_on(1);
}

int check(Fonts& fonts)
{
    int bad = 0;
    auto fail = [&](const std::string& what) {
        fprintf(stderr, "kbland: %s\n", what.c_str());
        bad = 1;
    };
    const KbPalette test{0x101010, 0x202020, 0x303030, 0x00FF00, 0xFF00FF, 0x808000, 0xFF0000, 0x0000FF};
    for (const char* st : kStates) {
        Keyboard kb;
        Toast toast;
        if (!strcmp(st, "petal:light"))
            kb.set_palette(&test);
        if (!stage(kb, toast, st)) {
            fail(std::string(st) + " does not stage");
            continue;
        }
        Buffer b;
        paint(kb, toast, fonts, b);
        if (kana_key(kb, st) && !fonts.covers(kKa))
            fail(std::string(st) + " draws the kana key with no face for it");
        bool in = true;
        for (const Keyboard::Key& k : kb.keys())
            in = in && in_canvas(k.x, k.y, k.w, k.h);
        in = in && fan_in(kb);
        if (!in)
            fail(std::string(st) + " lays out past 480 x 360 u");
        std::string name = st;
        if (name == "text" && !ring_at(b, px_of(kb.keys()[0])))
            fail("text: the focus ring is not on the edges of key 1");
        if (name == "passhidden" && !ring_at(b, {154, 32, 256, 106}))
            fail("passhidden: the focus ring is not on the toggle, 154 to 256 by 32 to 106 px");
        if (name.rfind("refused", 0) == 0) {
            Buffer bare;
            Canvas c(bare.surface());
            fonts.begin_frame(-1);
            kb.render(c, fonts, false, true);
            int low = -1;
            for (int y = 0; y < kPortraitH; y++)
                for (int x = 0; x < kPortraitW; x++)
                    if (rgb(b, x, y) != rgb(bare, x, y))
                        low = y;
            if (low < 0 || low >= px(tok::toastHeight))
                fail(name + ": the toast ink is not inside the strip, 0 to " + std::to_string(px(tok::toastHeight)) +
                     " px (last row " + std::to_string(low) + ")");
        }
    }
    set_accent_off(false);
    Keyboard kb;
    kb.set_canvas(kW, kH);
    kb.open(pass_req(kSsid, "secret12"));
    Rect r{};
    if (!kb.secret(r) || r.x0 != 32 || r.y0 != 32 || r.x1 != 256 || r.y1 != 106)
        fail("the field and secret() are not 32 to 256 by 32 to 106 px (16 to 128 by 16 to 53 u)");
    fx x0 = kW, y0 = kH, x1 = 0, y1 = 0;
    for (const Keyboard::Key& k : kb.keys()) {
        x0 = std::min(x0, k.x);
        y0 = std::min(y0, k.y);
        x1 = std::max(x1, k.x + k.w);
        y1 = std::max(y1, k.y + k.h);
    }
    if (px(x0) != 272 || px(y0) != 32 || px(x1) != 928 || px(y1) != 688)
        fail("the pad is not 272 to 928 by 32 to 688 px (136 to 464 by 16 to 344 u)");
    fx tl = fx_int(128) - tok::kb_toggleLandW, cx = 0, cy = 0;
    if (!kb.center(Keyboard::Toggle, cx, cy) || cx != tl + tok::kb_toggleLandW / 2 || !on_toggle(kb, tl, fx_int(16)) ||
        on_toggle(kb, tl - 1, cy) || !on_toggle(kb, fx_int(128) - 1, cy) || on_toggle(kb, fx_int(128), cy))
        fail("the hide toggle is not kb.toggleLandW wide at the field's right end");
    for (int code = 0; code <= 9; code++) {
        kb.focus_on(code);
        kb.pad(KbPad::Accept, false, 0);
        if (!kb.fan() || !fan_in(kb))
            fail("the key " + std::to_string(code) + " fan leaves the canvas");
        kb.pad(KbPad::Back, false, 0);
    }
    Keyboard port;
    port.set_canvas(fx_int(240), fx_int(320));
    port.open(pass_req(kSsid, ""));
    hide(port, true);
    hide(kb, true);
    int px64 = 0, pw64 = 0, lx64 = 0, lw64 = 0;
    if (!word_at(port, fonts, px64, pw64) || !word_at(kb, fonts, lx64, lw64)) {
        fail("no SHOW drawn in the field");
        return bad;
    }
    int gap = px64 - px(fx_int(240) - tok::edge - tok::kb_keyW) * 64;
    int right = (px(fx_int(128)) - px(tok::searchBoxInset)) * 64;
    for (bool on : {true, false}) {
        hide(kb, on);
        if (!word_at(kb, fonts, lx64, lw64) || lx64 + lw64 != right || lx64 - px(tl) * 64 < gap)
            fail(std::string(on ? "SHOW" : "HIDE") + " is not right aligned clear of the toggle edge");
    }
    return bad;
}

std::string font_dir()
{
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    std::string exe = n > 0 ? std::string(buf, (size_t)n) : std::string("./funeos-kbland");
    return exe.substr(0, exe.rfind('/') + 1) + "../fonts";
}

int glyphs(Fonts& fonts, const char* list, const char* weight, int size, const char* out)
{
    static const std::pair<const char*, Weight> kWeights[] = {{"light", Weight::Light},
                                                              {"regular", Weight::Regular},
                                                              {"bold", Weight::Bold},
                                                              {"semilight", Weight::SemiLight}};
    TextStyle st;
    st.px = size;
    bool known = false;
    for (const auto& w : kWeights)
        if (!strcmp(weight, w.first)) {
            st.weight = w.second;
            known = true;
        }
    FILE* in = fopen(list, "r");
    if (!known || size <= 0 || !in) {
        if (in)
            fclose(in);
        fprintf(stderr, "kbland: --glyphs wants a list file, light, regular, bold or semilight, and a size\n");
        return 2;
    }
    FILE* o = fopen(out, "w");
    if (!o) {
        fclose(in);
        fprintf(stderr, "kbland: cannot write %s\n", out);
        return 1;
    }
    std::string lines;
    char word[32];
    while (fscanf(in, "%31s", word) == 1) {
        const char* hex = "0123456789ABCDEFabcdef";
        size_t a = strspn(word, hex), z = word[a] == '-' ? strspn(word + a + 1, hex) : 0;
        bool form = a > 0 && a <= 6 && (!word[a] || (word[a] == '-' && z > 0 && z <= 6 && !word[a + 1 + z]));
        uint32_t lo = form ? (uint32_t)strtoul(word, nullptr, 16) : 0;
        uint32_t hi = form && word[a] == '-' ? (uint32_t)strtoul(word + a + 1, nullptr, 16) : lo;
        if (!form || lo > hi || hi > 0x10FFFF) {
            fprintf(stderr, "kbland: %s in %s is no code point or range\n", word, list);
            fclose(in);
            fclose(o);
            return 1;
        }
        for (uint32_t cp = lo; cp <= hi; cp++) {
            std::string s;
            utf8_put(s, cp);
            GlyphRun r = fonts.run(st, s, Dir::Ltr);
            Buffer b(size * 4, size * 3);
            Canvas c(b.surface());
            fonts.begin_frame(-1);
            if (!fonts.draw(c, r, size * 64, size * 2, kWhite, 256)) {
                fprintf(stderr, "kbland: U+%04X did not draw\n", cp);
                fclose(in);
                fclose(o);
                return 1;
            }
            uint64_t h = hash64(std::string_view((const char*)b.pix.data(), b.pix.size() * sizeof(b.pix[0])));
            char line[64];
            snprintf(line, sizeof line, "%04X %d %016llx\n", cp, r.g.empty() ? -1 : (int)r.g[0].face,
                     (unsigned long long)h);
            lines += line;
        }
    }
    fclose(in);
    for (int i = 0; i < (int)fonts.face_count(); i++) {
        int upem, top, bottom, ascent, descent, gap;
        if (fonts.face_metrics(i, upem, top, bottom, ascent, descent, gap))
            fprintf(o, "face %d upem %d top %d bottom %d ascent %d descent %d gap %d\n", i, upem, top, bottom, ascent,
                    descent, gap);
    }
    fputs(lines.c_str(), o);
    return fclose(o) == 0 ? 0 : 1;
}

}

}

int main(int argc, char** argv)
{
    using namespace fd;
    RasterScratch scratch;
    if (!scratch.ok())
        return 1;
    scratch.bind();
    Fonts fonts;
    std::string dir = font_dir();
    const char* fe = getenv("FUNEOS_FALLBACK_DIR");
    std::string fall = fe && *fe ? fe : "/usr/resource/fonts";
    if (!fonts.open(dir, {fall + "/default.otf", fall + "/Korean.ttf"})) {
        fprintf(stderr, "kbland: no fonts in %s\n", dir.c_str());
        return 1;
    }
    if (argc == 2 && !strcmp(argv[1], "--check")) {
        int bad = check(fonts);
        if (!bad)
            printf("kbland: check ok\n");
        return bad;
    }
    if (argc == 6 && !strcmp(argv[1], "--glyphs"))
        return glyphs(fonts, argv[2], argv[3], atoi(argv[4]), argv[5]);
    bool pal = argc == 6 && !strcmp(argv[4], "--palette");
    if ((argc != 4 && !pal) || strcmp(argv[1], "--shot")) {
        fprintf(stderr,
                "usage: funeos-kbland --shot STATE PNG [--palette FILE] | --check | --glyphs LIST WEIGHT PX OUT\n");
        return 2;
    }
    if (pal != !strcmp(argv[2], "petal:light")) {
        fprintf(stderr, "kbland: petal:light takes --palette FILE and no other state does\n");
        return 2;
    }
    Keyboard kb;
    Toast toast;
    KbPalette p{};
    if (pal && !read_palette(argv[5], p)) {
        fprintf(stderr, "kbland: %s wants the eight palette lines, name #RRGGBB\n", argv[5]);
        return 2;
    }
    if (pal)
        kb.set_palette(&p);
    if (!stage(kb, toast, argv[2])) {
        fprintf(stderr, "kbland: no state %s\n", argv[2]);
        return 2;
    }
    Buffer b;
    paint(kb, toast, fonts, b);
    if (kana_key(kb, argv[2]) && !fonts.covers(kKa)) {
        fprintf(stderr, "kbland: no kana face in %s (FUNEOS_FALLBACK_DIR)\n", fall.c_str());
        return 1;
    }
    if (!write_png(argv[3], b.surface())) {
        fprintf(stderr, "kbland: cannot write %s\n", argv[3]);
        return 1;
    }
    return 0;
}
