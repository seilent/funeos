#include "cardlayout.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <utility>

#include "../lib/util.h"

namespace fd {

namespace {

constexpr uint8_t kEsp[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                              0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

bool number(const std::string& s, uint64_t* v)
{
    if (s.empty() || s.size() > 19 || s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    *v = strtoull(s.c_str(), nullptr, 10);
    return true;
}

std::string kind(const uint8_t* s)
{
    std::string fs = fat_fs(s);
    return fs.empty() ? "none" : fs;
}

bool table(const uint8_t* s)
{
    for (int i = 0; s[510] == 0x55 && s[511] == 0xAA && i < 4; i++) {
        const uint8_t* ent = s + 446 + 16 * i;
        if (ent[4] == 0xEE || (ent[4] && le32(ent + 12)))
            return true;
    }
    return false;
}

int gpt_read(FatReader& r, uint64_t lba, uint64_t lbs, uint64_t last, std::vector<uint8_t>* ents, uint32_t* count)
{
    std::vector<uint8_t> h(lbs);
    ents->clear();
    *count = 0;
    if (int e = r.read(lba * lbs, h.data(), h.size()))
        return e;
    uint32_t size = le32(&h[12]), crc = le32(&h[16]);
    if (memcmp(h.data(), "EFI PART", 8) || size < 92 || size > lbs)
        return 0;
    memset(&h[16], 0, 4);
    uint64_t first = le64(&h[40]), end = le64(&h[48]), at = le64(&h[72]), bytes = (uint64_t)le32(&h[80]) * 128;
    if (crc32(h.data(), size) != crc || le64(&h[24]) != lba || first > last || end > last || end < first ||
        le32(&h[84]) != 128 || !bytes || bytes > (1u << 20) || at > last || at * lbs + bytes > (last + 1) * lbs)
        return 0;
    std::vector<uint8_t> t(bytes);
    if (int e = r.read(at * lbs, t.data(), t.size()))
        return e;
    if (crc32(t.data(), t.size()) != le32(&h[88]))
        return 0;
    *ents = std::move(t);
    *count = le32(&h[80]);
    return 0;
}

}

std::vector<CardPart> card_parts(const std::string& block, const std::string& disk)
{
    std::vector<CardPart> out;
    std::string sys = block + "/" + disk, pre = disk + "p";
    DIR* d = disk.empty() ? nullptr : opendir(sys.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        uint64_t n = 0;
        CardPart p;
        if (name.compare(0, pre.size(), pre) != 0 || !number(name.substr(pre.size()), &n) || !n ||
            n > 256 || !number(trim(read_small(sys + "/" + name + "/start")), &p.start) ||
            !number(trim(read_small(sys + "/" + name + "/size")), &p.sectors))
            continue;
        p.n = (unsigned)n;
        out.push_back(p);
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const CardPart& a, const CardPart& b) { return a.n < b.n; });
    return out;
}

int card_layout(FatReader& r, const std::string& block, const std::string& disk, CardLayout* out, std::string* why,
                int64_t prefer)
{
    *out = CardLayout{};
    why->clear();
    uint64_t total = 0;
    if (disk.empty() || !number(trim(read_small(block + "/" + disk + "/size")), &total)) {
        *why = block + "/" + disk + "/size";
        return ENOENT;
    }
    uint8_t s[512], b[512];
    if (int e = r.read(0, s, sizeof s)) {
        *why = "sector 0";
        return e;
    }
    std::vector<CardPart> parts = card_parts(block, disk);
    if (parts.empty()) {
        std::string fs = kind(s);
        if (fs == "none" && table(s)) {
            *why = "partition table not listed";
            return EAGAIN;
        }
        *out = CardLayout{fs, disk, 0, 0, total};
        return 0;
    }
    bool mbr = s[510] == 0x55 && s[511] == 0xAA, gpt = false;
    for (int i = 0; mbr && i < 4; i++)
        gpt = gpt || s[446 + 16 * i + 4] == 0xEE;
    uint64_t lbs = 512;
    std::string queue = trim(read_small(block + "/" + disk + "/queue/logical_block_size"));
    if (!number(queue, &lbs) || (lbs != 512 && lbs != 4096))
        lbs = 512;
    uint64_t blocks = total * 512 / lbs;
    std::vector<uint8_t> ents;
    uint32_t count = 0;
    if (gpt && blocks > 2) {
        if (int e = gpt_read(r, 1, lbs, blocks - 1, &ents, &count)) {
            *why = "gpt header";
            return e;
        }
        if (!count) {
            if (int e = gpt_read(r, blocks - 1, lbs, blocks - 1, &ents, &count)) {
                *why = "gpt backup header";
                return e;
            }
        }
    }
    if (gpt && !count) {
        *why = "gpt";
        return EAGAIN;
    }
    std::vector<bool> skip(parts.size(), false);
    for (size_t i = 0; i < parts.size(); i++) {
        const CardPart& p = parts[i];
        uint64_t first = p.start;
        if (gpt && p.n <= count) {
            const uint8_t* ent = &ents[(size_t)(p.n - 1) * 128];
            skip[i] = !memcmp(ent, kEsp, sizeof kEsp);
            first = le64(ent + 32) * (lbs / 512);
        } else if (!gpt && mbr && p.n <= 4) {
            const uint8_t* ent = s + 446 + 16 * (p.n - 1);
            skip[i] = ent[4] == 0xEF || ent[4] == 0x05 || ent[4] == 0x0F || ent[4] == 0x85;
            first = (uint64_t)le32(ent + 8) * (lbs / 512);
        }
        if (first != p.start) {
            *why = "table changed";
            return EAGAIN;
        }
    }
    auto look = [&](const CardPart& p, const std::string& node, std::string* fs) {
        if (int e = r.read(p.start * 512, b, sizeof b)) {
            *why = node + " boot sector";
            return e;
        }
        *fs = kind(b);
        return 0;
    };
    for (size_t i = 0; prefer >= 0 && i < parts.size(); i++) {
        const CardPart& p = parts[i];
        if (skip[i] || p.start != (uint64_t)prefer)
            continue;
        std::string node = disk + "p" + std::to_string(p.n), fs;
        if (int e = look(p, node, &fs))
            return e;
        *out = CardLayout{fs, node, p.n, p.start, p.sectors};
        return 0;
    }
    for (size_t i = 0; i < parts.size(); i++) {
        const CardPart& p = parts[i];
        if (skip[i])
            continue;
        std::string node = disk + "p" + std::to_string(p.n), fs;
        if (int e = look(p, node, &fs)) {
            *out = CardLayout{};
            return e;
        }
        if (fs != "none" || out->node.empty())
            *out = CardLayout{fs, node, p.n, p.start, p.sectors};
        if (fs != "none")
            break;
    }
    return 0;
}

const char* card_mount_type(const std::string& fs)
{
    if (fs == "exfat")
        return "exfat";
    return fs == "fat12" || fs == "fat16" || fs == "fat32" ? "vfat" : "";
}

std::string card_layout_line(const CardLayout& l)
{
    return l.fs + " " + (l.node.empty() ? "-" : l.node) + " " + std::to_string(l.part) + " " + std::to_string(l.start) +
           " " + std::to_string(l.sectors);
}

}
