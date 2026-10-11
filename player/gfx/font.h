#pragma once
#include <cstdint>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>

#include "canvas.h"

struct stbtt_fontinfo;

namespace fd {

constexpr int kGlyphCap = 24;

enum class Weight { Light, Regular, Bold };
enum class Case { Lower, Upper, Mixed };

struct TextStyle {
    Weight weight = Weight::Regular;
    int px = 12;
    int track64 = 0;
    Case tcase = Case::Mixed;
};

class Fonts {
public:
    Fonts();
    ~Fonts();
    Fonts(const Fonts&) = delete;
    Fonts& operator=(const Fonts&) = delete;

    bool open(const std::string& dir, const std::vector<std::string>& fallback);
    void begin_frame(int raster_cap) { budget_ = raster_cap; }
    int width64(const TextStyle& st, const char* utf8);
    bool draw(Canvas& c, const TextStyle& st, const char* utf8, int x64, int baseline, uint32_t rgb, int a256);
    int ascent(int px) const;
    int descent(int px) const;

private:
    struct Face {
        std::string path;
        std::vector<uint8_t> data;
        void* map = nullptr;
        size_t len = 0;
        stbtt_fontinfo* info = nullptr;
        int upem = 0;
        int state = 0;
    };
    struct Glyph {
        int w = 0, h = 0, xoff = 0, yoff = 0;
        std::vector<uint8_t> rot;
        std::list<uint64_t>::iterator lru;
    };

    bool load(Face& f, bool mapped);
    bool resolve(Weight w, uint32_t cp, int& face, int& gid);
    Face& face(int i);
    Glyph* glyph(int face, int px, int gid, bool& pending);

    Face prim_[3];
    std::vector<Face> fall_;
    std::unordered_map<uint64_t, Glyph> cache_;
    std::list<uint64_t> lru_;
    size_t bytes_ = 0;
    int budget_ = -1;
};

}
