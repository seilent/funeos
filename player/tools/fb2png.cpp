#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../gfx/png.h"

using namespace fd;

namespace {

struct Panel {
    const char* name;
    int w, h;
};

const Panel kPanels[] = {{"ap80", 360, 480}, {"v1", 240, 320}, {"r1", 480, 800}};

bool slurp(const char* path, std::vector<uint8_t>& out)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.insert(out.end(), buf, buf + n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

}

int main(int argc, char** argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: funeos-fb2png BOARD IN OUT (BOARD ap80, v1 or r1)\n");
        return 2;
    }
    const Panel* p = nullptr;
    for (const Panel& k : kPanels)
        if (!strcmp(k.name, argv[1]))
            p = &k;
    if (!p) {
        fprintf(stderr, "funeos-fb2png: BOARD %s, want ap80, v1 or r1\n", argv[1]);
        return 2;
    }
    std::vector<uint8_t> raw;
    if (!slurp(argv[2], raw)) {
        perror(argv[2]);
        return 1;
    }
    size_t n = (size_t)p->w * p->h;
    bool ok;
    if (raw.size() == n * 4) {
        std::vector<uint32_t> px(n);
        memcpy(px.data(), raw.data(), raw.size());
        ok = write_png(argv[3], SurfaceT<X888, Rot>{px.data(), p->h, p->w, p->h});
    } else if (raw.size() == n * 2) {
        std::vector<uint16_t> px(n);
        memcpy(px.data(), raw.data(), raw.size());
        ok = write_png(argv[3], SurfaceT<R565, Rows>{px.data(), p->w, p->w, p->h});
    } else {
        fprintf(stderr, "funeos-fb2png: %s is %zu bytes, want %zu (X888 rotated) or %zu (RGB565 rows) for %s\n", argv[2],
                raw.size(), n * 4, n * 2, p->name);
        return 1;
    }
    if (!ok) {
        perror(argv[3]);
        return 1;
    }
    return 0;
}
