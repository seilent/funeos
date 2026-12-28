#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "../read/blob.h"
#include "shape.h"

namespace fd {

constexpr uint32_t kFlowPiece = kBidiParaMax;
constexpr int kFlowBoxEm = 4;
constexpr uint32_t kPageGlyphs = kPageUnits;
constexpr uint32_t kRubySpread = kShownMax;
constexpr uint32_t kPagePics = 8, kPagePic = 1u << 31;
static_assert(kXhtmlMax < kPagePic, "a source byte leaves the picture page bit free");
static_assert(kShownMax < kFlowPiece, "a ruby fits a piece beside its base");

struct FlowPage {
    uint32_t src = 0, text = 0;
    uint32_t at() const { return src & ~kPagePic; }
};
static_assert(sizeof(FlowPage) == 8, "the page index row");
static_assert((size_t)kPagesMax * sizeof(FlowPage) <= kPageIndexMax, "the page index cap");

struct FlowGlyph {
    uint32_t gid = 0;
    uint16_t face = 0, px = 0;
    int16_t x = 0, y = 0, angle = 0, pad = 0;
};

struct FlowLook {
    int w = 0, h = 0, body = 0, pitch_q = fx_round(tok::readPitch * kEmQ);
    fx unit = kOne;
    bool vertical = false;
};

struct FlowPic {
    uint32_t entry = 0;
    int16_t x = 0, y = 0, w = 0, h = 0;
};

struct FlowLaid {
    FlowGlyph* g = nullptr;
    uint32_t cap = 0, n = 0, pics = 0;
    FlowPic pic[kPagePics];
};

enum class FlowStep : uint8_t { More, Done, Refused };

bool flow_vertical(const ItemRuns& r, ReadMode book);
bool flow_rtl(ReadDir dir, bool vertical);
bool flow_laid(Arena& a, FlowLaid& out);

class Flow {
public:
    explicit Flow(Fonts& fonts) : fonts_(fonts) {}
    Flow(const Flow&) = delete;
    Flow& operator=(const Flow&) = delete;

    bool begin(const ItemRuns& r, const FlowLook& look, Arena& a, ReadVec<FlowPage>& index, std::function<void()> give);
    bool reopen(const ItemRuns& r, const FlowLook& look, Arena& a, ReadVec<FlowPage>& index, uint32_t first,
                uint32_t end, std::function<void()> give);
    FlowStep paginate();
    FlowStep lay(uint32_t page, FlowLaid& out);
    void drop_lay()
    {
        lay_page_ = UINT32_MAX;
        lay_out_ = nullptr;
    }
    void paint(Canvas& c, const FlowLaid& l, int x, int y, uint32_t rgb);
    uint32_t first() const { return first_; }
    bool vertical() const { return look_.vertical; }
    uint32_t pages() const { return index_ ? (done_ ? end_ : index_->n) - first_ : 0; }
    ReadPart part() const { return part_; }
    uint32_t place(const BlobAnchor& a) const;

private:
    struct Unit {
        uint32_t b = 0, e = 0, c0 = 0, c1 = 0, g0 = 0, g1 = 0;
        int32_t len = 0, adv = 0, spread = 0;
        uint16_t px = 0;
        bool space = false, hold = false, hang = false;
    };
    struct Mark {
        uint32_t gid = 0;
        uint16_t face = 0;
        int16_t angle = 0;
        int32_t x64 = 0, y64 = 0, end64 = 0;
    };
    struct Ruby {
        uint32_t u0 = 0, u1 = 0, g0 = 0, g1 = 0;
        int32_t len = 0;
        uint16_t px = 0, rpx = 0;
    };
    struct Line {
        uint32_t u0 = 0, u1 = 0, b = 0, next = 0;
        int px = 0, pitch = 0;
    };
    struct Inset {
        int s0 = 0, len = 0, indent = 0;
    };
    struct Run {
        uint32_t block = 0, at = 0, top = 0, units = 0, glyphs = 0, pb = 0, pe = 0, seg = 0;
        uint32_t pic = 0, pics = 0, head = UINT32_MAX;
        int used = 0, gap = 0, rim = 0;
        bool open = false, laid = false, whole = true;
        std::vector<Unit> u;
        std::vector<Mark> g;
        std::vector<Ruby> ruby;
        std::vector<int64_t> pre;
        std::vector<std::pair<size_t, size_t>> rows;
    };
    struct Alone {
        uint32_t pic = 0, block = 0;
        int w = 0, h = 0;
    };
    enum class Next : uint8_t { Step, Line, Open, Page, Wait, End };

    uint32_t blocks() const { return r_->blocks + (lead_ ? 1 : 0); }
    uint32_t block_start(uint32_t i) const;
    uint32_t block_end(uint32_t i) const;
    uint32_t block_of(uint32_t t) const;
    const BlobStyle& block_style(uint32_t i) const;
    const BlobStyle& style_at(uint32_t t, uint32_t block) const;
    uint32_t run_end(uint32_t t, uint32_t to) const;
    uint32_t src_at(uint32_t t) const;
    int px_of(const BlobStyle& s) const;
    TextStyle text_style(const BlobStyle& s) const;
    int ruby_size(int px) const { return std::max(px / 2, min_px_); }
    int pitch_of(const BlobStyle& s, int px) const
    {
        return std::max(px * (s.line ? s.line : look_.pitch_q) / kEmQ, px + ruby_size(px));
    }
    int edge(uint32_t block, int side) const;
    Inset inset(uint32_t block) const;
    bool ruby_in(uint32_t t) const;
    uint32_t cut_at(uint32_t from, uint32_t seg) const;
    uint32_t unit_at(const Run& r, uint32_t t) const;
    void piece(Run& r);
    void lay_vertical(Run& r, uint32_t a, uint32_t b, const BlobStyle& s);
    void lay_horizontal(Run& r, uint32_t a, uint32_t b, const BlobStyle& s);
    void rubies(Run& r);
    void rows(Run& r);
    uint32_t column(const Run& r, uint32_t a, int64_t room64) const;
    bool line(Run& r, Line& ln);
    uint32_t line_glyphs(const Run& r, const Line& ln) const;
    void find_pics();
    Next picture(Run& r, FlowLaid* out);
    Next next(Run& r, FlowLaid* out);
    void emit(const Run& r, const Line& ln, int at, FlowLaid& out);
    void start(Run& r, const FlowPage& p);
    void close(Run& r);
    static constexpr uint32_t kAheadBytes = 256u << 10;
    bool faces_ready();

    Fonts& fonts_;
    const ItemRuns* r_ = nullptr;
    FlowLook look_;
    Arena* arena_ = nullptr;
    ReadVec<FlowPage>* index_ = nullptr;
    std::function<void()> give_;
    const FlowLaid* lay_out_ = nullptr;
    uint32_t first_ = 0, end_ = 0, lay_page_ = UINT32_MAX, prime_ = UINT32_MAX;
    int min_px_ = 1;
    uint32_t ahead_ = 0;
    bool lead_ = false, serif_ = false, done_ = false;
    ReadPart part_ = ReadPart::None;
    Run pag_, lay_;
    VerticalLine v_;
    std::vector<VerticalUnit> vu_;
    std::vector<Alone> alone_;
    GlyphRun gr_;
};

}
