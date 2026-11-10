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
    int want = kept_text(role::listCount).style().px;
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
        for (const Keyboard::Cell& c : kb.petal_cells())
            in = in && in_canvas(c.k.x, c.k.y, c.k.w, c.k.h);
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
        for (const Keyboard::Cell& c : kb.petal_cells())
            if (!in_canvas(c.k.x, c.k.y, c.k.w, c.k.h))
                fail("the key " + std::to_string(code) + " petal leaves the canvas");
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
    int right = (px(fx_int(128)) - px(tok::kb_fieldPad)) * 64;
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

}

}

int main(int argc, char** argv)
{
    using namespace fd;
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
    bool pal = argc == 6 && !strcmp(argv[4], "--palette");
    if ((argc != 4 && !pal) || strcmp(argv[1], "--shot")) {
        fprintf(stderr, "usage: funeos-kbland --shot STATE PNG [--palette FILE] | --check\n");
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
