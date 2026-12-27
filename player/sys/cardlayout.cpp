#include "cardlayout.h"

#include <cerrno>
#include <cstring>
#include <utility>

#include "../lib/crc.h"

namespace fd {

namespace {

constexpr uint8_t kEsp[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                              0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
constexpr uint8_t kMsr[16] = {0x16, 0xE3, 0xC9, 0xE3, 0x5C, 0x0B, 0xB8, 0x4D,
                              0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE};

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

constexpr uint8_t kBitLocker[16] = {0x3B, 0xD6, 0x67, 0x49, 0x29, 0x2E, 0xD8, 0x4A,
                                    0x83, 0x99, 0xF6, 0xA3, 0x39, 0xE3, 0xD0, 0x01};

const char* boot_foreign(const uint8_t* s)
{
    if (!memcmp(s + 3, "NTFS    ", 8))
        return "ntfs";
    if (!memcmp(s + 3, "-FVE-FS-", 8) || !memcmp(s + 424, kBitLocker, 16) || !memcmp(s, "LUKS\xBA\xBE", 6))
        return "encrypted";
    return "";
}

std::string kind(const uint8_t* s)
{
    std::string fs = *boot_foreign(s) ? "" : fat_fs(s);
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

}

int card_gpt_read(FatReader& r, uint64_t lba, uint64_t lbs, uint64_t last, std::vector<uint8_t>* ents, uint32_t* count)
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
    if (crc_core(h.data(), size, 0) != crc || le64(&h[24]) != lba || first > last || end > last || end < first ||
        le32(&h[84]) != 128 || !bytes || bytes > (1u << 20) || at > last || at * lbs + bytes > (last + 1) * lbs)
        return 0;
    std::vector<uint8_t> t(bytes);
    if (int e = r.read(at * lbs, t.data(), t.size()))
        return e;
    if (crc_core(t.data(), t.size(), 0) != le32(&h[88]))
        return 0;
    *ents = std::move(t);
    *count = le32(&h[80]);
    return 0;
}

int card_layout(FatReader& r, const std::vector<CardPart>& parts, uint64_t total, uint64_t lbs, const std::string& disk,
                CardLayout* out, std::string* why, int64_t prefer,
                const std::function<bool(const std::string& node)>& music)
{
    *out = CardLayout{};
    why->clear();
    uint8_t s[512], b[512];
    if (int e = r.read(0, s, sizeof s)) {
        *why = "sector 0";
        return e;
    }
    if (parts.empty()) {
        std::string fs = kind(s);
        if (fs == "none" && !*boot_foreign(s) && table(s)) {
            *why = "partition table not listed";
            return EAGAIN;
        }
        *out = CardLayout{fs, disk, 0, 0, total};
        return 0;
    }
    bool mbr = s[510] == 0x55 && s[511] == 0xAA, gpt = false;
    for (int i = 0; mbr && i < 4; i++)
        gpt = gpt || s[446 + 16 * i + 4] == 0xEE;
    if (lbs != 512 && lbs != 4096)
        lbs = 512;
    uint64_t blocks = total * 512 / lbs;
    std::vector<uint8_t> ents;
    uint32_t count = 0;
    if (gpt && blocks > 2) {
        if (int e = card_gpt_read(r, 1, lbs, blocks - 1, &ents, &count)) {
            *why = "gpt header";
            return e;
        }
        if (!count) {
            if (int e = card_gpt_read(r, blocks - 1, lbs, blocks - 1, &ents, &count)) {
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
            skip[i] = !memcmp(ent, kEsp, sizeof kEsp) || !memcmp(ent, kMsr, sizeof kMsr);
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
    std::vector<CardLayout> vols;
    for (size_t i = 0; i < parts.size() && (vols.empty() || music); i++) {
        const CardPart& p = parts[i];
        if (skip[i])
            continue;
        std::string node = disk + "p" + std::to_string(p.n), fs;
        if (int e = look(p, node, &fs)) {
            if (vols.empty()) {
                *out = CardLayout{};
                return e;
            }
            why->clear();
            break;
        }
        if (fs != "none")
            vols.push_back(CardLayout{fs, node, p.n, p.start, p.sectors});
        else if (out->node.empty())
            *out = CardLayout{fs, node, p.n, p.start, p.sectors};
    }
    if (!vols.empty())
        *out = vols.back();
    for (size_t i = 0; vols.size() > 1 && i < vols.size(); i++)
        if (music(vols[i].node)) {
            *out = vols[i];
            break;
        }
    return 0;
}

bool card_recovery_reads(FatReader& r, const std::vector<CardPart>& parts, const CardLayout& l, bool* covered)
{
    if (covered)
        *covered = false;
    if (l.node.empty())
        return false;
    bool mounts = *card_mount_type(l.fs);
    if (!l.part)
        return mounts && parts.empty();
    bool listed = false, read = true;
    uint8_t b[512];
    for (const CardPart& p : parts) {
        if (p.n == l.part)
            listed = p.start == l.start;
        if (p.n <= l.part)
            continue;
        if (r.read(p.start * 512, b, sizeof b)) {
            read = false;
            continue;
        }
        bool cover = !fat_fs(b).empty() || !memcmp(b + 3, "NTFS    ", 8) || !memcmp(b, "hsqs", 4);
        if (!cover && p.sectors > 64) {
            if (r.read((p.start + 64) * 512, b, sizeof b))
                read = false;
            else
                cover = !memcmp(b + 1, "CD001", 5);
        }
        if (cover) {
            if (covered)
                *covered = true;
            return false;
        }
    }
    return mounts && listed && read;
}

const char* card_mount_type(const std::string& fs)
{
    if (fs == "exfat")
        return "exfat";
    return fs == "fat12" || fs == "fat16" || fs == "fat32" ? "vfat" : "";
}

const char* card_foreign(FatReader& r, uint64_t start)
{
    uint8_t b[2048];
    if (r.read(start * 512, b, sizeof b))
        return "";
    if (const char* f = boot_foreign(b); *f)
        return f;
    if (!memcmp(b + 32, "NXSB", 4))
        return "apfs";
    const uint8_t* s = b + 1024;
    if (!memcmp(s, "H+\0\4", 4) || !memcmp(s, "HX\0\5", 4))
        return "hfs+";
    if (s[56] != 0x53 || s[57] != 0xEF || le32(s + 24) > 6 || le32(s + 76) > 1)
        return "";
    return le32(s + 96) & 0x40 ? "ext4" : le32(s + 92) & 0x4 ? "ext3" : "ext2";
}

std::string card_layout_line(const CardLayout& l)
{
    return l.fs + " " + (l.node.empty() ? "-" : l.node) + " " + std::to_string(l.part) + " " + std::to_string(l.start) +
           " " + std::to_string(l.sectors);
}

}
