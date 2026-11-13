#include "gpt.h"

#include <cstring>

#include "../lib/util.h"

namespace fd {

const uint8_t kLinuxDataType[16] = {0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
                                    0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4};

namespace {

const StockPart kStockLayout[] = {
#include "a105-stock.inc"
};
constexpr size_t kStockRows = sizeof kStockLayout / sizeof *kStockLayout;
static_assert(kStockRows > 0 && kStockRows % kStockParts == 0, "a105-stock.txt: 28 parts per model");

constexpr uint32_t kHeaderSize = 92, kRevision = 0x00010000, kRecordVersion = 1;
constexpr uint64_t kGiB = 2097152, kAndroidFloor = kGiB, kFuneosFloor = kGiB;
constexpr char kRecordMagic[8] = {'F', 'U', 'N', 'E', 'O', 'S', 'S', 'R'};
constexpr uint32_t kTableBytes = kGptEntrySectors * kSector;

uint64_t get64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void put64(uint8_t* p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

uint32_t header_crc(const uint8_t* h)
{
    uint8_t c[kHeaderSize];
    memcpy(c, h, kHeaderSize);
    memset(c + 16, 0, 4);
    return crc32(c, kHeaderSize);
}

void seal(uint8_t* h, const uint8_t* entries)
{
    put32(h + 88, crc32(entries, kTableBytes));
    put32(h + 16, header_crc(h));
}

bool zero(const uint8_t* p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i])
            return false;
    return true;
}

std::string name_of(const uint8_t* e)
{
    std::string s;
    for (int i = 0; i < 36; i++) {
        uint16_t c = (uint16_t)(e[56 + 2 * i] | e[57 + 2 * i] << 8);
        if (!c)
            break;
        s += c < 0x80 ? (char)c : '?';
    }
    return s;
}

void set_name(uint8_t* e, const char* n)
{
    memset(e + 56, 0, 72);
    for (int i = 0; n[i] && i < 36; i++)
        e[56 + 2 * i] = (uint8_t)n[i];
}

Sectors assemble(const uint8_t* header, const uint8_t* entries, bool primary)
{
    Sectors s((size_t)kGptCopySectors * kSector);
    uint8_t* h = s.data() + (primary ? 0 : kTableBytes);
    uint8_t* e = s.data() + (primary ? kSector : 0);
    memcpy(h, header, kSector);
    memcpy(e, entries, kTableBytes);
    return s;
}

std::string shape_of(GptCopy& c)
{
    const std::vector<GptPart>& p = c.parts;
    const uint8_t* e = c.entries();
    for (int i = 0; i < kStockParts; i++) {
        if (zero(p[(size_t)i].type, 16))
            return "entry " + std::to_string(i + 1) + " missing";
        if (p[(size_t)i].name != stock_name(i))
            return "entry " + std::to_string(i + 1) + " renamed";
    }
    bool split = !zero(e + kStockParts * kGptEntrySize, kGptEntrySize);
    if (split && (p[kStockParts].name != kFuneosPart || memcmp(p[kStockParts].type, kLinuxDataType, 16) != 0))
        return "entry 29 present";
    int n = split ? kStockParts + 1 : kStockParts;
    if (!zero(e + (size_t)n * kGptEntrySize, (size_t)(kGptParts - n) * kGptEntrySize))
        return "entry " + std::to_string(n + 1) + " present";
    for (int i = 0; i < n; i++) {
        const GptPart& a = p[(size_t)i];
        if (a.first > a.last || a.first < c.first_usable || a.last > c.last_usable)
            return "entry " + std::to_string(i + 1) + " outside";
        for (int j = 0; j < i; j++) {
            const GptPart& b = p[(size_t)j];
            if (a.first <= b.last && b.first <= a.last)
                return "entry " + std::to_string(i + 1) + " overlaps";
        }
    }
    const GptPart& u = p[kStockParts - 1];
    for (int i = 0; i < kStockParts - 1; i++)
        if (p[(size_t)i].last >= u.first)
            return "userdata not last";
    if (split) {
        const GptPart& f = p[kStockParts];
        if (f.first <= u.last || f.first % kGptAlign || (f.last + 1) % kGptAlign)
            return "funeos placement";
    }
    if (!stock_model(c))
        return "not stock layout";
    c.shape = split ? GptShape::New : GptShape::Old;
    return "";
}

}

bool Split::operator==(const Split& o) const
{
    return userdata_last == o.userdata_last && funeos_first == o.funeos_first && funeos_last == o.funeos_last &&
           memcmp(guid, o.guid, 16) == 0;
}

bool gpt_mbr_ok(const uint8_t* lba0)
{
    if (lba0[510] != 0x55 || lba0[511] != 0xaa)
        return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t* e = lba0 + 446 + 16 * i;
        if (e[4] == 0xee && get32(e + 8) == 1)
            return true;
    }
    return false;
}

const char* stock_name(int i) { return i >= 0 && i < kStockParts ? kStockLayout[i].name : ""; }

const char* stock_model(const GptCopy& c)
{
    if (c.parts.size() < (size_t)kStockParts)
        return nullptr;
    for (size_t m = 0; m < kStockRows; m += kStockParts) {
        bool ok = true;
        for (int i = 0; i < kStockParts && ok; i++) {
            const StockPart& s = kStockLayout[m + (size_t)i];
            const GptPart& p = c.parts[(size_t)i];
            ok = strcmp(s.model, kStockLayout[m].model) == 0 && p.name == s.name && p.first == s.start &&
                 (i == kStockParts - 1 || p.last - p.first + 1 == s.size);
        }
        if (ok)
            return kStockLayout[m].model;
    }
    return nullptr;
}

GptCopy gpt_parse(Sectors raw, bool primary, uint64_t sectors)
{
    GptCopy c;
    c.raw = std::move(raw);
    c.primary = primary;
    if (c.raw.size() != (size_t)kGptCopySectors * kSector || sectors < 2 * kGptCopySectors + 2) {
        c.why = "short read";
        return c;
    }
    const uint8_t* h = c.header();
    if (memcmp(h, "EFI PART", 8) != 0) {
        c.why = "signature";
        return c;
    }
    if (get32(h + 8) != kRevision || get32(h + 12) != kHeaderSize) {
        c.why = "header size";
        return c;
    }
    if (get32(h + 16) != header_crc(h)) {
        c.why = "header crc";
        return c;
    }
    c.my_lba = get64(h + 24);
    c.alternate = get64(h + 32);
    c.first_usable = get64(h + 40);
    c.last_usable = get64(h + 48);
    c.entries_lba = get64(h + 72);
    if (c.my_lba != (primary ? 1 : sectors - 1)) {
        c.why = primary ? "my lba" : "sector count";
        return c;
    }
    if (c.first_usable < 2 + kGptEntrySectors || c.first_usable > c.last_usable ||
        c.last_usable >= sectors - 1 - kGptEntrySectors) {
        c.why = "usable range";
        return c;
    }
    if (c.entries_lba != (primary ? 2 : sectors - kGptCopySectors)) {
        c.why = "entries lba";
        return c;
    }
    if (get32(h + 80) != kGptParts || get32(h + 84) != kGptEntrySize) {
        c.why = "entry count";
        return c;
    }
    if (get32(h + 88) != crc32(c.entries(), kTableBytes)) {
        c.why = "entry crc";
        return c;
    }
    c.valid = true;
    c.parts.resize(kGptParts);
    for (uint32_t i = 0; i < kGptParts; i++) {
        const uint8_t* e = c.entries() + (size_t)i * kGptEntrySize;
        GptPart& p = c.parts[i];
        memcpy(p.type, e, 16);
        memcpy(p.guid, e + 16, 16);
        p.first = get64(e + 32);
        p.last = get64(e + 40);
        p.attrs = get64(e + 48);
        p.name = name_of(e);
    }
    c.why = shape_of(c);
    return c;
}

GptCopy gpt_read(BlockDev& d, bool primary)
{
    uint64_t n = d.sectors();
    Sectors raw((size_t)kGptCopySectors * kSector);
    if (n < 2 * kGptCopySectors + 2 || !d.read(primary ? 1 : n - kGptCopySectors, raw.data(), kGptCopySectors)) {
        GptCopy c;
        c.primary = primary;
        c.why = "read error";
        return c;
    }
    return gpt_parse(std::move(raw), primary, n);
}

bool gpt_same(const GptCopy& a, const GptCopy& b)
{
    return a.valid && b.valid && a.shape == b.shape && memcmp(a.entries(), b.entries(), kTableBytes) == 0 &&
           memcmp(a.header() + 56, b.header() + 56, 16) == 0 && a.first_usable == b.first_usable;
}

Sectors gpt_mirror(const GptCopy& from, uint64_t sectors)
{
    uint8_t h[kSector];
    memcpy(h, from.header(), kSector);
    if (from.primary) {
        put64(h + 24, sectors - 1);
        put64(h + 32, from.my_lba);
        put64(h + 48, sectors - 1 - kGptCopySectors);
        put64(h + 72, sectors - kGptCopySectors);
    } else {
        put64(h + 24, 1);
        put64(h + 32, from.my_lba);
        put64(h + 72, 2);
    }
    seal(h, from.entries());
    return assemble(h, from.entries(), !from.primary);
}

Split gpt_split_of(const GptCopy& c)
{
    Split s;
    if (c.shape != GptShape::New)
        return s;
    s.userdata_last = c.parts[kStockParts - 1].last;
    s.funeos_first = c.parts[kStockParts].first;
    s.funeos_last = c.parts[kStockParts].last;
    memcpy(s.guid, c.parts[kStockParts].guid, 16);
    return s;
}

bool gpt_split(const GptCopy& old_primary, const Split& s, uint64_t sectors, Sectors& primary, Sectors& backup)
{
    if (old_primary.shape != GptShape::Old || !old_primary.primary)
        return false;
    const GptPart& u = old_primary.parts[kStockParts - 1];
    if (s.userdata_last < u.first || s.funeos_first != s.userdata_last + 1 || s.funeos_first % kGptAlign ||
        s.funeos_last < s.funeos_first || s.funeos_last >= record_lba(sectors))
        return false;
    uint8_t h[kSector], e[kTableBytes];
    memcpy(h, old_primary.header(), kSector);
    memcpy(e, old_primary.entries(), kTableBytes);
    put64(e + (kStockParts - 1) * kGptEntrySize + 40, s.userdata_last);
    uint8_t* f = e + kStockParts * kGptEntrySize;
    memset(f, 0, kGptEntrySize);
    memcpy(f, kLinuxDataType, 16);
    memcpy(f + 16, s.guid, 16);
    put64(f + 32, s.funeos_first);
    put64(f + 40, s.funeos_last);
    set_name(f, kFuneosPart);
    put64(h + 32, sectors - 1);
    put64(h + 48, sectors - 1 - kGptCopySectors);
    seal(h, e);
    primary = assemble(h, e, true);
    GptCopy p = gpt_parse(primary, true, sectors);
    if (p.shape != GptShape::New)
        return false;
    backup = gpt_mirror(p, sectors);
    return true;
}

bool gpt_unsplit(const GptCopy& any_new, uint64_t sectors, Sectors& primary, Sectors& backup)
{
    if (any_new.shape != GptShape::New)
        return false;
    uint8_t h[kSector], e[kTableBytes];
    memcpy(h, any_new.header(), kSector);
    memcpy(e, any_new.entries(), kTableBytes);
    memset(e + kStockParts * kGptEntrySize, 0, kGptEntrySize);
    put64(e + (kStockParts - 1) * kGptEntrySize + 40, sectors - 1 - kGptCopySectors);
    put64(h + 24, 1);
    put64(h + 32, sectors - 1);
    put64(h + 48, sectors - 1 - kGptCopySectors);
    put64(h + 72, 2);
    seal(h, e);
    primary = assemble(h, e, true);
    GptCopy p = gpt_parse(primary, true, sectors);
    if (p.shape != GptShape::Old)
        return false;
    backup = gpt_mirror(p, sectors);
    return true;
}

uint64_t record_lba(uint64_t sectors)
{
    uint64_t end = sectors - kGptCopySectors, at = end - end % kGptAlign;
    return end - at < kRecordGapMin ? at - kGptAlign : at;
}

std::vector<SizeChoice> gpt_sizes(const GptCopy& old_copy, uint64_t sectors)
{
    if (old_copy.shape != GptShape::Old)
        return {};
    return split_sizes(old_copy.parts[kStockParts - 1].first, sectors);
}

std::vector<SizeChoice> split_sizes(uint64_t first, uint64_t sectors)
{
    std::vector<SizeChoice> out;
    uint64_t rec = record_lba(sectors);
    for (uint64_t android : {kAndroidFloor, 2 * kGiB, 3 * kGiB, 4 * kGiB}) {
        uint64_t f = first + android;
        f += (kGptAlign - f % kGptAlign) % kGptAlign;
        if (f + kFuneosFloor > rec)
            continue;
        SizeChoice c;
        c.android = android;
        c.split.userdata_last = f - 1;
        c.split.funeos_first = f;
        c.split.funeos_last = rec - 1;
        c.initial = android == 2 * kGiB;
        out.push_back(c);
    }
    return out;
}

const char* setup_state_name(SetupState s)
{
    switch (s) {
    case SetupState::None:
        return "none";
    case SetupState::SplitStarted:
        return "split started";
    case SetupState::FormatPending:
        return "format pending";
    case SetupState::Done:
        return "done";
    case SetupState::RestoreStarted:
        return "restore started";
    case SetupState::Restored:
        return "restored";
    }
    return "unknown";
}

bool put_sectors(BlockDev& d, uint64_t lba, const uint8_t* buf, uint32_t n)
{
    if (!d.write(lba, buf, n) || !d.flush())
        return false;
    Sectors back((size_t)n * kSector);
    return d.read(lba, back.data(), n) && memcmp(back.data(), buf, back.size()) == 0;
}

SetupRecord record_read(BlockDev& d)
{
    SetupRecord r;
    uint64_t n = d.sectors(), at = record_lba(n);
    Sectors raw((size_t)kRecordSectors * kSector);
    if (!d.read(at, raw.data(), (uint32_t)kRecordSectors))
        return r;
    for (int slot = 0; slot < 2; slot++) {
        const uint8_t* h = raw.data() + (size_t)slot * kSector;
        if (memcmp(h, kRecordMagic, 8) != 0 || get32(h + 8) != kRecordVersion || get64(h + 64) != n ||
            get32(h + 72) != crc32(h, 72))
            continue;
        uint32_t seq = get32(h + 12), st = get32(h + 16);
        if (st > (uint32_t)SetupState::Restored || (r.valid && seq <= r.seq))
            continue;
        r.valid = true;
        r.slot = slot;
        r.seq = seq;
        r.state = (SetupState)st;
        r.payload_crc = get32(h + 20);
        r.split.userdata_last = get64(h + 24);
        r.split.funeos_first = get64(h + 32);
        r.split.funeos_last = get64(h + 40);
        memcpy(r.split.guid, h + 48, 16);
        r.install = get32(h + 76) == 1 && get32(h + 80) == crc32(h + 76, 4);
    }
    if (!r.valid)
        return r;
    const uint8_t* p = raw.data() + 2 * kSector;
    size_t copy = (size_t)kGptCopySectors * kSector;
    if (crc32(p, 4 * copy) != r.payload_crc)
        return r;
    r.payload = true;
    r.orig_primary.assign(p, p + copy);
    r.orig_backup.assign(p + copy, p + 2 * copy);
    r.new_primary.assign(p + 2 * copy, p + 3 * copy);
    r.new_backup.assign(p + 3 * copy, p + 4 * copy);
    return r;
}

bool record_write(BlockDev& d, SetupRecord& r, bool payload)
{
    uint64_t n = d.sectors(), at = record_lba(n);
    size_t copy = (size_t)kGptCopySectors * kSector;
    uint32_t pcrc = r.payload_crc;
    if (payload) {
        if (r.orig_primary.size() != copy || r.orig_backup.size() != copy || r.new_primary.size() != copy ||
            r.new_backup.size() != copy)
            return false;
        Sectors p;
        p.reserve(4 * copy);
        for (const Sectors* s : {&r.orig_primary, &r.orig_backup, &r.new_primary, &r.new_backup})
            p.insert(p.end(), s->begin(), s->end());
        pcrc = crc32(p.data(), p.size());
        if (!put_sectors(d, at + 2, p.data(), 4 * kGptCopySectors))
            return false;
    }
    uint8_t h[kSector] = {};
    memcpy(h, kRecordMagic, 8);
    put32(h + 8, kRecordVersion);
    uint32_t seq = r.valid ? r.seq + 1 : 1;
    put32(h + 12, seq);
    put32(h + 16, (uint32_t)r.state);
    put32(h + 20, pcrc);
    put64(h + 24, r.split.userdata_last);
    put64(h + 32, r.split.funeos_first);
    put64(h + 40, r.split.funeos_last);
    memcpy(h + 48, r.split.guid, 16);
    put64(h + 64, n);
    put32(h + 72, crc32(h, 72));
    put32(h + 76, r.install ? 1 : 0);
    put32(h + 80, crc32(h + 76, 4));
    int slot = r.valid ? 1 - r.slot : 0;
    if (!put_sectors(d, at + (uint64_t)slot, h, 1))
        return false;
    r.valid = true;
    r.slot = slot;
    r.seq = seq;
    r.payload_crc = pcrc;
    r.payload = payload || r.payload;
    return true;
}

bool reliable_writes(const uint8_t* ext_csd) { return (ext_csd[167] & 1) != 0; }

}
