#include "fat.h"

#include <cstring>

namespace fd {

namespace {

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

std::string label_of(const uint8_t* p)
{
    std::string l((const char*)p, 11);
    while (!l.empty() && (l.back() == ' ' || l.back() == '\0'))
        l.pop_back();
    return l == "NO NAME" ? "" : l;
}

bool bpb_mounts(const uint8_t* s)
{
    uint32_t bps = le16(s + 11), spc = s[13];
    return le16(s + 14) && s[16] && (s[21] == 0xF0 || s[21] >= 0xF8) && bps >= 512 && bps <= 4096 &&
           !(bps & (bps - 1)) && spc && !(spc & (spc - 1));
}

}

void fat_ident(const uint8_t* s, FatVolume* v)
{
    if (!memcmp(s + 3, "EXFAT   ", 8)) {
        v->fs = "exfat";
        v->sectors = (uint64_t)le32(s + 72) | (uint64_t)le32(s + 76) << 32;
        v->bps = s[108] >= 9 && s[108] <= 12 ? 1u << s[108] : 0;
        v->serial = le32(s + 100);
        v->has_serial = true;
        return;
    }
    uint32_t bps = le16(s + 11), spc = s[13];
    if (s[510] == 0x55 && s[511] == 0xAA ? bps < 512 || !spc : !bpb_mounts(s))
        return;
    bool f32 = !le16(s + 22) && le32(s + 36);
    v->sectors = le16(s + 19) ? le16(s + 19) : le32(s + 32);
    v->bps = bps;
    if (f32) {
        v->fs = "fat32";
    } else {
        uint64_t root = ((uint64_t)le16(s + 17) * 32 + bps - 1) / bps;
        uint64_t meta = (uint64_t)le16(s + 14) + (uint64_t)s[16] * le16(s + 22) + root;
        uint64_t clusters = v->sectors > meta ? (v->sectors - meta) / spc : 0;
        v->fs = clusters < 4085 ? "fat12" : "fat16";
    }
    const uint8_t* ext = s + (f32 ? 66 : 38);
    if (ext[0] == 0x28 || ext[0] == 0x29) {
        v->has_serial = true;
        v->serial = le32(ext + 1);
        if (ext[0] == 0x29)
            v->label = label_of(ext + 5);
    }
}

std::string fat_fs(const uint8_t* s)
{
    FatVolume v;
    fat_ident(s, &v);
    if (v.fs.empty() || v.fs == "exfat")
        return v.fs;
    return bpb_mounts(s) && (v.fs != "fat32" || !(le16(s + 17) % (le16(s + 11) / 32))) ? v.fs : "";
}

}
