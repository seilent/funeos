#pragma once
#include <cstddef>
#include <cstdint>

#include "../core/fx.h"
#include "../gfx/canvas.h"

namespace fd {

class App;

constexpr size_t kDevIdMax = 96;
constexpr size_t kDevTextMax = 80;
constexpr size_t kDevEls = 192;
constexpr size_t kDevSigs = 11;

enum DevCls : uint16_t {
    kClsPower = 1,
    kClsUsb = 2,
    kClsFw = 4,
    kClsData = 8,
    kClsNet = 16,
    kClsBt = 32,
    kClsVol = 64,
    kClsChg = 128,
    kClsLock = 256,
    kClsSys = 512,
    kClsAsk = 1024,
    kClsUnclassed = 32768,
};

constexpr uint8_t kElClip = 1, kElOn = 2, kElOff = 4, kElFocus = 8, kElNoHit = 16, kElNoPress = 32;

struct DevEl {
    char id[kDevIdMax];
    char text[kDevTextMax];
    Rect rect;
    fx px, py;
    uint16_t cls;
    uint8_t flags;
};

struct DevOff {
    int dir = 0;
    int rows = 0;
};

struct DevTree {
    static size_t tree(App& app, const char* scope, DevEl* out, size_t cap, bool check);
    static int find(App& app, const char* id, DevEl& out, DevOff& off);
    static int at(App& app, fx x, fx y, DevEl& out);
    static bool pressed(App& app, char* id, size_t cap);
    static int style_did(App& app, uint32_t& n, char* id, size_t cap);
    static int style_first(App& app);
    static uint64_t sig(App& app);
    static void sig_vals(App& app, uint64_t (&v)[kDevSigs]);
    static const char* sig_word(size_t i);
    static const char* scope_of(App& app);
    static bool styled(App& app);
    static bool still(App& app, const char* scope, int64_t now);
    static int64_t scroll(App& app, const char* scope);
    static uint16_t key_cls(App& app, int ev_kind);
    static bool secret(App& app);
    static const char* ask(App& app);
    static void touch_cut(App& app, int64_t since);

    static uint16_t cls_setting(int key);
    static uint16_t cls_dialog(int kind, const char* item);
    static uint16_t cls_pull(int item);
    static uint16_t cls_vol(int part);
    static uint16_t cls_sheet(const char* verb);
    static uint16_t cls_page(int page, int act);
    static uint16_t cls_kbd(int target);

private:
    struct Surf;
};

}
