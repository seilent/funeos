#pragma once
#include <cstddef>
#include <cstdint>

namespace fd::board {

enum class VolumeLaw { Attenuation, Index };
enum class Gadget { AndroidUsb, Configfs };
enum class UacKind { None, Vendor, Uac2, Sony, Bridge };
enum class BridgeState { Off, Going, On, Failed };
enum class UpdateKind { Ap80Iso, V1Ota, A105Ab, NwRec, InitUpt, RkRec, None };
enum class KeyMap { Nav, Icons };
enum class JackKind { None, Switch, Extcon };
enum class Display { Fbdev, Drm, Wayland };
enum class LedKind { Pattern, Pwm2, Regs };
enum class BackendKind { Cpu, Gl };
enum class SetupForm { None, Split, Format };
enum class LogCopy { None, Cardfw, Datafw };
enum class ColorScheme : uint8_t { Teal, Red };

constexpr bool no_image_install(UpdateKind k)
{
    return k == UpdateKind::None || k == UpdateKind::RkRec;
}
constexpr bool staged_image(UpdateKind k)
{
    return k == UpdateKind::NwRec || k == UpdateKind::InitUpt || k == UpdateKind::RkRec;
}
constexpr bool card_image(UpdateKind k)
{
    return k == UpdateKind::A105Ab || k == UpdateKind::NwRec || k == UpdateKind::InitUpt || k == UpdateKind::RkRec;
}
constexpr bool lists_image(UpdateKind k) { return card_image(k) || k == UpdateKind::Ap80Iso; }
constexpr bool a105_card(UpdateKind k)
{
    return k == UpdateKind::A105Ab || k == UpdateKind::NwRec || k == UpdateKind::RkRec;
}
constexpr bool net_inside(UpdateKind k) { return k == UpdateKind::A105Ab; }
constexpr bool card_stage(UpdateKind k) { return staged_image(k) && card_image(k) && k != UpdateKind::InitUpt; }
constexpr bool image_intake(UpdateKind k, bool writer) { return !no_image_install(k) && (!card_stage(k) || writer); }

struct EqCost {
    double band, pcm, dsd[4], out[5], pipe[5], codec[5], budget;
    double phone = 0, pipe_budget = 0, dsd_budget = 0;
};

struct WvCost {
    double base, term, dsd[3], dop, line, flt = 0;
};

struct MemPlay {
    long plateau_kb, excursion_kb;
};

struct ArtPin {
    size_t art, bt_art;
};

struct LedPwm {
    int red = 0, blue = 0;
    bool breathe = false;
};

struct LedLight {
    int base, lamp;
};

struct LedPick {
    const char* key;
    const char* word;
    int id;
};

struct KeySpan {
    int key, top, bottom;
};

struct Span {
    int top, bottom;
};

struct CodecTable {
    const char* file;
    const char* port;
    size_t bytes;
};

struct NvpSet {
    const char* name;
    uint64_t mid;
    const char* kas;
};

struct IdleNodes {
    const char* dpidle;
    const char* cpulimit;
};

enum class GateMode { Total, Net };

struct MemBudget {
    GateMode gate;
    long gate_total_kb, gate_net_kb;
    bool ledger;
    size_t tiles, glyphs, glyphs_scaled, search, search_bytes;
    uint32_t read_ahead, read_chunk;
    size_t prefetch, art_source, bt_art_source;
    long ram_kb;
    size_t copies = 0;
};

constexpr uint64_t kTileShare = 8, kGlyphShare = 256, kSearchShare = 512;
static_assert(kGlyphShare % kTileShare == 0 && kSearchShare % kTileShare == 0,
              "the glyph and search shares step in whole tile share steps");

constexpr long budget_floor_kb(long net_kb)
{
    constexpr long step = long(kTileShare) * 1024;
    return net_kb / step * step;
}

constexpr MemBudget ram_budget(MemBudget base, long cma_kb, long outside_kb)
{
    constexpr uint64_t kMiB = 1 << 20;
    uint64_t u = uint64_t(base.ram_kb - cma_kb) * 1024;
    auto share = [u](uint64_t d) { return size_t(u / d / kMiB * kMiB); };
    MemBudget m = base;
    m.tiles = share(kTileShare);
    m.prefetch = share(kTileShare);
    m.glyphs = share(kGlyphShare);
    m.glyphs_scaled = m.glyphs / 4;
    m.search_bytes = share(kSearchShare);
    uint64_t sum = uint64_t(m.tiles) + m.glyphs + m.glyphs_scaled + m.search_bytes + m.art_source + m.bt_art_source +
                   m.copies + uint64_t(m.read_ahead) * 2 + uint64_t(outside_kb + base.gate_net_kb) * 1024;
    m.gate_total_kb = long((sum + kMiB - 1) / kMiB * 1024);
    return m;
}

struct Kernel {
    Gadget gadget;
    const char* gadget_path;
    const char* gadget_lun;
    const char* gadget_inquiry;
    const char* card_present;
    const char* backlight;
    unsigned long fb_sleep;
    unsigned long fb_wait;
    const char* flip_marker;
    const char* panel_irq;
};

}
