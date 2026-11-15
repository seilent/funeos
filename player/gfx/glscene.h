#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "../board/board.h"
#include "glcmd.h"

namespace fd {

constexpr int kGlsW = board::kScreenW, kGlsH = board::kScreenH;
constexpr int kGlsFillMax = 1, kGlsBlendMax = 2, kGlsLinearMax = 12, kGlsEdgeMax = 12;
constexpr int kGlsMenuRingMax = 18;
constexpr int gls_menu_ring_max(int a) { return (kGlsMenuRingMax * a + 255) / 256; }
constexpr double kGlsLinearShare = 99.4;
constexpr uint32_t kGlsTexIds = 48, kGlsTarget = 100, kGlsTexCapW = 2 * kGlsW, kGlsTexCapH = kGlsH + 2;
constexpr size_t kGlsText = 64;
constexpr uint32_t kGlsDirtyKept = 1;

enum GlsClass : uint8_t { kGlsExact = 0, kGlsFill = 1, kGlsBlend = 2, kGlsLinear = 3, kGlsEdge = 4 };
constexpr int kGlsClasses = 5;
constexpr int kGlsStackShift = 3, kGlsStackCap = 31, kGlsBlendStackMax = 5;

enum class GlsRec { Family, Tex, Frame, End, Bad };

struct GlsHead {
    uint32_t proto = 0, draw = 0, w = 0, h = 0, tex_w = 0, tex_h = 0, flags = 0;
    std::string board, version;
};

struct GlsTex {
    uint32_t id = 0;
    int w = 0, h = 0;
    std::vector<uint32_t> px;
};

struct GlsFrame {
    GlFrameCmd cmd;
    std::vector<uint32_t> cpu;
    std::vector<uint8_t> cls;
};

GlsHead gls_head(uint32_t tex_w, uint32_t tex_h, const std::string& version);
std::string gls_mismatch(const GlsHead& set, const GlsHead& build);
std::string gls_head_line(const GlsHead& h);
void gls_dirty(GlFrameCmd& cmd, std::vector<uint32_t>& pend);

class GlsWriter {
public:
    GlsWriter() = default;
    GlsWriter(const GlsWriter&) = delete;
    GlsWriter& operator=(const GlsWriter&) = delete;
    ~GlsWriter();
    bool open(const std::string& path, const GlsHead& head, int level);
    bool family(const std::string& name);
    bool tex(const GlsTex& t);
    bool frame(const GlsFrame& f);
    void drop();
    bool close();
    uint64_t bytes() const { return bytes_; }

private:
    bool put(uint32_t type, const std::vector<uint8_t>& raw, std::vector<uint8_t>& to);
    bool flush();

    FILE* f_ = nullptr;
    int level_ = 6;
    uint64_t bytes_ = 0;
    bool ok_ = false, fam_on_ = false;
    GlsHead head_;
    std::string fam_;
    uint32_t frames_ = 0;
    std::vector<uint8_t> pend_;
};

class GlsReader {
public:
    GlsReader() = default;
    GlsReader(const GlsReader&) = delete;
    GlsReader& operator=(const GlsReader&) = delete;
    ~GlsReader();
    bool open(const std::string& path);
    GlsRec next();
    const std::string& why() const { return why_; }

    GlsHead head;
    std::string name;
    uint32_t frames = 0;
    GlsTex tex;
    GlsFrame frame;

private:
    GlsRec bad(const std::string& why);
    bool read(uint32_t& type, uint32_t& raw);

    FILE* f_ = nullptr;
    std::vector<uint8_t> raw_, packed_;
    std::string why_;
};

struct GlsScore {
    int frames = 0, want = 0, max[kGlsClasses] = {}, worst = -1, wf = -1, wx = -1, wy = -1, wc = kGlsExact;
    uint64_t px[kGlsClasses] = {}, over[kGlsClasses] = {}, off = 0, xset = 0, lin2 = 0, edge2 = 0, lin_draws = 0;
    uint64_t blend_over = 0;
    int blend_stack = 0;
    double low = 100, elow = 100;
    uint32_t wcpu = 0, wgot = 0;

    void add(const uint32_t* got, int stride, const GlsFrame& f);
    double share(int k) const;
    bool pass() const;
    std::string line(const std::string& family) const;
};

struct GlsRun {
    int families = 0, passed = 0, frames = 0;
    std::string err;

    bool pass() const { return err.empty() && families > 0 && passed == families; }
    std::string line() const;
};

using GlsTexFn = std::function<bool(const GlsTex&)>;
using GlsDrawFn = std::function<const uint32_t*(const GlsFrame&, int* stride)>;

GlsRun gls_replay(GlsReader& rd, const GlsTexFn& tex, const GlsDrawFn& draw);

}
