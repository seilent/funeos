#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "../lib/lrc.h"

namespace fd {

class LyrSched {
public:
    enum class Cls : uint8_t { Giant, Large, Row, Small };
    enum class Kind : uint8_t { Normal, Chorus, Held, Punchy };
    enum class Entry : uint8_t { Slide, Ease };
    enum class Exit : uint8_t { Whoosh, Pass };
    enum class Break : uint8_t { None, Short, Long };
    static constexpr int kClasses = 4;

    struct Glyph {
        uint32_t byte = 0;
        double x0 = 0, x1 = 0;
    };
    struct Run {
        bool ready = false;
        double thick = 0;
        std::vector<Glyph> g;
    };
    using Measure = std::function<int64_t(std::string_view text, Cls c, bool cjk, Run& out)>;

    struct Pool {
        double lo = 0, hi = 0;
    };
    struct Span {
        double lo = 0, hi = 0;
    };
    struct Shape {
        double shift = 0;
        int64_t ms = 0;
    };
    struct Config {
        double size[kClasses] = {}, size_cjk[kClasses] = {};
        Pool diag[kClasses], up[kClasses];
        double speed_min = 0, speed_max = 0, slide = 0, gap = 0, size_sum = 0, size_sum_up = 0, dim = 0;
        int64_t lead = 0, look = 0, read = 0, slide_min = 0, brk = 0, scene = 0, section_min = 0, section_max = 0;
        int64_t whoosh = 0, gap_max = 0, gap_next = 0, lit = 0;
        Shape k1, a1, e1;
        static Config board(double hr);
    };

    struct Row {
        uint32_t part = 0, byte0 = 0, byte1 = 0;
        Cls cls = Cls::Row;
        bool cjk = false;
        double len = 0, thick = 0, across = 0, at = 0, shift = 0;
        int64_t lit = 0;
        bool dim = false;
    };
    struct Group {
        uint32_t first = 0, last = 0;
        int section = 0, angle = 0, sign = 1;
        Kind kind = Kind::Normal;
        Entry entry = Entry::Slide;
        Exit exit = Exit::Whoosh;
        double v = 0, shift = 0, size = 0, lo = 0, hi = 0;
        int64_t d = 0, s = 0, a = 0, end = 0, out = 0, shift_t = 0, fade_t = 0;
        bool late = false;
        std::vector<Row> rows;
    };
    struct Giant {
        int section = 0;
        uint32_t byte0 = 0, byte1 = 0;
        bool cjk = false, live = false;
        int angle = 0, sign = 1;
        double v = 0, len = 0, thick = 0, across = 0, at = 0, size = 0, shift = 0;
        int64_t d = 0, s = 0, a = 0, out = 0, shift_t = 0;
    };
    struct Part {
        uint32_t line = 0, byte0 = 0, byte1 = 0, glyphs = 0;
        int64_t t = 0, a = 0, end = -1;
        int section = 0, walk = 0;
        Kind kind = Kind::Normal;
        bool cjk = false;
    };
    struct Section {
        uint32_t first = 0, last = 0;
        int angle = 0;
        int64_t lead = 0, end = 0;
        Break gap = Break::None;
    };

    void set(const std::vector<LrcLine>& lines, uint32_t crc, int w, int h, double hr, const Config& c, Measure m);
    int64_t tick(int64_t s, int64_t budget_us);
    std::vector<Group> due(int64_t s);
    std::vector<Group> due(int64_t s, int section);
    const Giant* giant(int section) const;
    int section_at(int64_t s) const;
    int64_t section_out(int section) const;
    void set_gap(int64_t ms);
    int64_t wake_at(int64_t s, int section) const;
    void resync(int64_t s);

    const std::vector<Part>& parts() const { return parts_; }
    const std::vector<Section>& sections() const { return sections_; }
    const std::vector<Group>& groups() const { return groups_; }
    const std::string& text() const { return text_; }
    uint32_t measures() const { return measures_; }
    size_t measured_bytes() const;
    Span span(int angle, double d1, double d2) const;
    double width() const { return w_ds_; }

private:
    struct Line {
        uint32_t byte0 = 0, byte1 = 0, glyphs = 0, part0 = 0, parts = 0;
        int64_t t = 0, end = -1;
        int section = 0, walk = 0;
        Kind kind = Kind::Normal;
        bool cjk = false;
        std::vector<LrcWord> words;
        Run run[kClasses];
        bool measured[kClasses] = {};
    };
    enum class Probe : uint8_t { One, Top, Mid, Done, Fail };
    struct Split {
        uint32_t line = UINT32_MAX;
        int level = 0;
        size_t lo = 0, hi = 0, mid = 0, probe_i = 0;
        bool ready = false, top = false, probe_bad = false;
        Probe kind = Probe::One;
        std::vector<uint32_t> br, before;
        std::vector<Part> found, last, probe;
    };
    struct Cand {
        Cls cls = Cls::Row;
        int rows = 1;
        bool mixed = false;
    };
    static const Cand kOrder[12];

    void kinds();
    void build_sections();
    int64_t window_of(size_t j) const;
    int64_t entry_max() const;
    int64_t read_end(size_t j) const;
    double row_len(const Line& l, Cls c, uint32_t b0, uint32_t b1) const;
    std::vector<uint32_t> breaks(uint32_t b0, uint32_t b1, int level) const;
    bool wrap(const Line& l, uint32_t b0, uint32_t b1, Cls c, int rows, std::vector<Row>& out) const;
    bool rows_of(const Part& p, const Cand& c, std::vector<Row>& out) const;
    double size_of(const Row& r) const;
    Pool pool(Cls c, int angle) const;
    double speed(Kind k, Cls c, int angle, int walk_k, double cap) const;
    std::vector<const Group*> live(int section, int64_t from, int64_t to) const;
    bool giant_live(int section, int64_t from, int64_t to) const;
    bool place(Group& g, const std::vector<const Group*>& near, bool with_giant, double r_s) const;
    bool split(uint32_t j);
    std::vector<Part> make_parts(uint32_t j, const std::vector<uint32_t>& cuts) const;
    std::vector<uint32_t> cut_at(uint32_t j, size_t parts) const;
    bool take_parts(uint32_t j, const std::vector<Part>& v);
    void probe(uint32_t j, Probe kind, const std::vector<uint32_t>& cuts);
    void next_probe(uint32_t j);
    bool fits_alone(const Part& p) const;
    void decide(uint32_t i, int64_t now);
    bool join(uint32_t i, int64_t end);
    bool clash(const Group& g, const Giant& gi) const;
    bool size_ok(const Group& g, const std::vector<const Group*>& near, int section, int64_t from, int64_t to,
                 bool gl) const;
    void entry_times(Group& g, const Shape& shape) const;
    void align(Group& g) const;
    int64_t exit_at(uint32_t i, Exit e, int64_t end) const;
    void make_giant(const Part& p, int angle, int64_t start);
    void drop_measures(int64_t now);
    bool held(size_t k) const;

    std::string text_;
    std::vector<Line> lines_;
    std::vector<Part> parts_;
    std::vector<Section> sections_;
    std::vector<Group> groups_;
    std::vector<Giant> giants_;
    Split split_;
    bool face_wait_ = false;
    Config cfg_;
    Measure measure_;
    uint32_t crc_ = 0, measures_ = 0, released_ = 0, measure_at_ = 0, decide_at_ = 0, drop_at_ = 0;
    double w_ds_ = 0, h_ds_ = 480;
};

}
