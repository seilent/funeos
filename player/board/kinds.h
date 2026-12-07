#pragma once
#include <cstddef>
#include <cstdint>

namespace fd::board {

enum class VolumeLaw { Attenuation, Index };
enum class Gadget { AndroidUsb, Configfs };
enum class UpdateKind { Ap80Iso, V1Ota, A105Ab, None };
enum class KeyMap { Nav, Icons };
enum class JackKind { None, Switch, Extcon };
enum class Display { Fbdev, Drm, Wayland };
enum class LedKind { Pattern, Pwm2 };
enum class BackendKind { Cpu, Gl };
enum class SetupForm { None, Split, Format };
enum class LogCopy { None, Cardfw, Datafw };

struct EqCost {
    double band, pcm, dsd[4], out[5], pipe[5], ldac, budget;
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

struct CodecTable {
    const char* file;
    const char* port;
    size_t bytes;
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
};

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
