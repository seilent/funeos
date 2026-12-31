#include <algorithm>
#include <cstring>
#include <memory>
#include <sstream>

#include "../../player/lib/nwa.h"
#include "../../player/lib/uptdata.h"
#include "../../player/sig/sig.h"
#include "../../player/sys/ext4.h"
#include "a30rule.h"
#include "fetch.h"
#include "flow.h"
#include "mtk.h"
#include "ops.h"
#include "os.h"
#include "report.h"

namespace fd::inst {

struct A30Source {
    struct Window {
        uint64_t off = 0, len = 0;
        std::string sha;
    };
    std::string sha, path;
    uint64_t size = 0, room = 0;
    std::vector<Window> windows;
    std::function<bool(size_t, std::vector<uint8_t>&)> load;
};

struct A30Stage {
    std::string dir;
    std::vector<std::pair<std::string, std::string>> saved;
    std::vector<A30Source::Window> saved_windows, windows;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> entries;
    const A30Release* r = nullptr;
    const char* words = nullptr;
    uint64_t total = 0, done = 0, said = 0;
};

enum class A30Put { Ok, Cut, Refused, Failed, Tries, Journal };

namespace {

const char kTableText[] =
#include "a30.inc"
    ;

using Window = A30Source::Window;

constexpr uint64_t kChainBytes = 0x500000, kListLine = 256, kWindowLine = 128;
constexpr uint64_t kProgressMs = 2000, kMb = 1000000, kBlank = 4ull << 20, kEntryMs = 20, kAccessMs = 2000;
constexpr uint64_t kFormatS2Ms = 600000, kBootS2Ms = 180000, kReactMs = 300000, kDriverW1Ms = 5000, kStoreMs = 2000;
constexpr uint64_t kIdleD0Ms = 300000, kAdbOpenMs = 5000, kChargeMs = 2000, kP29Reserve = 1 << 20;
constexpr size_t kEbrMax = 64;
constexpr int kTries = 2;
const char* const kWriteOrder[] = {"tee1", "tee2", "bootimg", "android"};
const char* const kTwice[] = {"bootimg", "tee1", "tee2"};
const char* const kRecovery[] = {"recovery"};
const char* const kLogo[] = {"logo"};
const char* const kA30Capacity = "/sys/class/power_supply/battery/capacity";
const char* const kA30EmmcCid = "/sys/block/mmcblk0/device/cid";
const char* const kSetFiles[] = {"android.windows", "backup.sha256", "before.sha256"};
constexpr const char* kWindowed = "android";
constexpr uint64_t kVersionMax = 4096;
constexpr const char* kWindows = "android.windows";
constexpr const char* kWindowsEntry = "windows";
constexpr const char* kContents = "contents";
constexpr const char* kCm4 = "cm4";
const uint8_t kFatHead[] = {0xf0, 0xff, 0xff, 0x0f, 0xff, 0xff, 0xff, 0x0f, 0xff, 0xff, 0xff, 0x0f};

const NvpNode kNodes[] = {kNvpMid, kNvpSer, kNvpFpi, kNvpKas};

struct A30Note {
    const char* key;
    const char* const* text;
};

const A30Note kA30Notes[] = {{"picked", &kA30PickNote},
                             {"no_band", &kA30NoBandNote},
                             {"mid_off", &kA30MidNote},
                             {"cm4", &kA30Cm4Note},
                             {"small", &kA30SmallNote},
                             {"cut_release", &kA30CutNote},
                             {"cut_unread", &kA30CutUnreadNote}};

const char* write_stopped(const std::string& cls) { return cls.empty() ? kA30WriteStoppedFinish : kA30WriteStopped; }

std::string a30_note_words(const Journal& j)
{
    std::string out;
    for (const A30Note& n : kA30Notes) {
        if (!j.has(n.key))
            continue;
        size_t holes = 0;
        for (const char* p = *n.text; *p; ++p)
            if (p[0] == '{' && p[1] >= '0' && p[1] <= '9' && p[2] == '}')
                holes = std::max(holes, (size_t)(p[1] - '0') + 1);
        std::vector<std::string> args;
        std::istringstream in(j.get(n.key));
        for (size_t i = 0; i + 1 < holes; ++i) {
            std::string a;
            if (!(in >> a))
                break;
            args.push_back(a);
        }
        std::string rest;
        std::getline(in >> std::ws, rest);
        if (holes)
            args.push_back(rest);
        out += " " + fill(*n.text, args);
    }
    return out;
}

struct LayoutRow {
    std::string name;
    int pn = 0;
    uint64_t start = 0, size = 0;
    bool sized = false;
};

struct ModelSet {
    std::string name, kas;
    uint64_t mid = 0, lo = 0, hi = 0;
    bool ranged = false;
    std::vector<LayoutRow> layout;
    std::vector<std::string> stock;
    std::vector<std::pair<std::string, std::string>> targets;
    std::vector<HeadRow> heads, cm4;
    const LayoutRow* row(const std::string& n) const
    {
        for (const LayoutRow& r : layout)
            if (r.name == n)
                return &r;
        return nullptr;
    }
    const LayoutRow* row_pn(int pn) const
    {
        for (const LayoutRow& r : layout)
            if (r.pn == pn)
                return &r;
        return nullptr;
    }
    uint64_t size_of(const std::string& n) const
    {
        const LayoutRow* r = row(n);
        return r ? r->size : 0;
    }
};

struct SizeClass {
    std::string name, label;
    uint64_t mid = 0, lo = 0, hi = 0, sectors = 0, reserved = 0, fat = 0, cluster = 0, length = 0;
};

struct ModelTable {
    std::vector<ModelSet> sets;
    std::vector<SizeClass> classes;
    const ModelSet* set(const std::string& n) const
    {
        for (const ModelSet& s : sets)
            if (s.name == n)
                return &s;
        return nullptr;
    }
    const SizeClass* size_class(const std::string& n) const
    {
        for (const SizeClass& c : classes)
            if (c.name == n)
                return &c;
        return nullptr;
    }
};

struct Entry {
    int pn = 0;
    uint64_t start = 0, size = 0;
};

struct Chain {
    uint64_t p1 = 0, bad_at = 0;
    std::vector<uint64_t> ebrs;
    std::vector<Entry> entries;
    std::string bad;
};

struct Slot {
    uint8_t type = 0;
    uint32_t start = 0, size = 0;
};

using Sums = std::vector<std::pair<std::string, std::string>>;

struct Save {
    FILE* f = nullptr;
    sig::Sha256 whole;
    std::unique_ptr<sig::Sha256> win;
    bool windowed = false, ok = true;
    uint64_t n = 0, in = 0, count = 0;
    std::string rows;

    bool add(const uint8_t* p, size_t k)
    {
        if (f && fwrite(p, 1, k, f) != k)
            ok = false;
        whole.add(p, k);
        while (windowed && k) {
            if (!win)
                win = std::make_unique<sig::Sha256>();
            size_t take = (size_t)std::min<uint64_t>(k, kPartChunk - in);
            win->add(p, take);
            p += take;
            k -= take;
            in += take;
            n += take;
            if (in == kPartChunk)
                seal();
        }
        n += k;
        return ok;
    }

    void seal()
    {
        if (!win)
            return;
        uint8_t h[32];
        win->end(h);
        rows += std::to_string(count++) + " " + std::to_string(n - in) + " " + std::to_string(in) + " " +
                hex(h, sizeof h) + "\n";
        win.reset();
        in = 0;
    }

    std::string end()
    {
        seal();
        uint8_t h[32];
        whole.end(h);
        return hex(h, sizeof h);
    }
};

std::string hex_text(uint64_t v)
{
    char b[24];
    snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
    return b;
}

bool listed(const char* const* from, size_t n, const std::string& s)
{
    return std::find(from, from + n, s) != from + n;
}

template <size_t N> bool listed(const char* const (&list)[N], const std::string& s) { return listed(list, N, s); }

std::string table_row(const std::vector<std::string>& w, ModelTable& t)
{
    const std::string& k = w[0];
    ModelSet* s = nullptr;
    for (ModelSet& x : t.sets)
        if (w.size() > 1 && x.name == w[1])
            s = &x;
    if (k == "set") {
        ModelSet n;
        if (w.size() != 5 || s || !table_num(w[2], n.mid))
            return "want set <name> <mid> <fpi> <source>";
        n.name = w[1];
        t.sets.push_back(n);
        return "";
    }
    if (k == "class") {
        SizeClass c;
        bool ok = w.size() == 12 && table_num(w[2], c.mid, 16) && c.mid <= 0xff && table_num(w[3], c.lo) &&
                  table_num(w[4], c.hi) && c.lo < c.hi && table_num(w[5], c.sectors) && table_num(w[6], c.reserved) &&
                  table_num(w[7], c.fat) && table_num(w[8], c.cluster) && w[9].size() <= 11 &&
                  table_num(w[10], c.length);
        if (!ok)
            return "want class <gb> <mid byte> <low> <high> <sectors> <reserved> <fat> <cluster> <label> <length> "
                   "<source>";
        c.name = w[1];
        c.label = w[9];
        t.classes.push_back(c);
        return "";
    }
    if (!s)
        return "no set row before this " + k + " row";
    if (k == "target" && w.size() == 5) {
        s->targets.push_back({w[3], w[2]});
    } else if (k == "range" && w.size() == 5 && table_num(w[2], s->lo) && table_num(w[3], s->hi) && s->lo < s->hi) {
        s->ranged = true;
    } else if (k == "layout" && w.size() == 7) {
        LayoutRow r;
        uint64_t pn = 0;
        r.name = w[2];
        r.sized = w[5] != "-";
        if ((w[3] != "-" && (w[3].size() < 2 || w[3][0] != 'p' || !table_num(w[3].substr(1), pn) || !pn)) ||
            !table_num(w[4], r.start) || (r.sized && !table_num(w[5], r.size)) || s->row(r.name) ||
            (pn && s->row_pn((int)pn)))
            return "want layout <set> <name> <pN or -> <start> <size or -> <source>, each name and pN once";
        r.pn = (int)pn;
        s->layout.push_back(r);
    } else if (k == "stock" && w.size() == 4) {
        s->stock.push_back(w[2]);
    } else if (k == "heads" && w.size() == 9) {
        HeadRow h;
        h.row = w[2];
        h.kind = w[3];
        h.part = w[5];
        h.sha = w[7];
        if (!table_num(w[4], h.seq) || !table_num(w[6], h.length))
            return "want heads <set> <row> <kind> <seq> <part> <length> <sha256> <source>";
        s->heads.push_back(h);
    } else if (k == "cm4" && w.size() == 6) {
        HeadRow h;
        h.row = w[2];
        h.part = kCm4;
        h.sha = w[4];
        if (!table_num(w[3], h.length))
            return "want cm4 <set> <row> <length> <sha256> <source>";
        s->cm4.push_back(h);
    } else if (k == "kas") {
        if (w.size() != 4 || !s->kas.empty() || !sha_form(w[2]))
            return "want kas <set> <sha256> <source>, once per set";
        s->kas = w[2];
    } else {
        return "a " + k + " row of another form";
    }
    return "";
}

std::string table_check(const ModelTable& t)
{
    for (const ModelSet& s : t.sets) {
        uint64_t at = s.lo;
        const LayoutRow* end = nullptr;
        for (const LayoutRow& r : s.layout) {
            if (!r.sized) {
                end = &r;
                break;
            }
            if (r.start != at)
                return "set " + s.name + " row " + r.name + " does not start where the row before it ends";
            at = r.start + r.size;
        }
        if (!s.ranged || !end || end->start != s.hi || at != s.hi || end->name != kContents)
            return "set " + s.name + " rows do not tile its range up to its contents row";
        if (!s.row("nvp") || s.row("nvp")->size < kNvpTable * 2 || s.stock.size() != 4)
            return "set " + s.name + " has no nvp row or not four stock parts";
        for (const std::string& p : s.stock)
            if (!listed(kHeadParts, p) || !s.row(p))
                return "set " + s.name + " stock part " + p + " is not one of the four";
        for (const char* p : kHeadParts) {
            auto n = std::count_if(s.targets.begin(), s.targets.end(), [&](const auto& x) { return x.first == p; });
            auto e = std::find_if(s.targets.begin(), s.targets.end(), [&](const auto& x) { return x.first == p; });
            if (n != 1 || !listed(kA30Names, e->second) || e->second == "heads" || e->second == kWindowsEntry ||
                (e->second == kWindowed) != (std::string(p) == kWindowed))
                return "set " + s.name + " has no one target row for " + p;
        }
        if (s.targets.size() != std::size(kHeadParts))
            return "set " + s.name + " has a target row for another part";
        std::string why = heads_check(s.heads, [&s](const std::string& p) { return s.size_of(p); });
        if (!why.empty())
            return "set " + s.name + " heads: " + why;
        const LayoutRow* part = s.row(kCm4);
        for (size_t i = 0; i < s.cm4.size(); i++) {
            const HeadRow& h = s.cm4[i];
            if (!part || h.length < 1 || h.length > part->size)
                return "set " + s.name + " cm4 row " + h.row + " is empty or longer than its partition";
            if (!sha_form(h.sha))
                return "set " + s.name + " cm4 row " + h.row + " has a sha256 of another form";
            if (std::any_of(s.cm4.begin(), s.cm4.begin() + i, [&](const HeadRow& x) { return x.row == h.row; }))
                return "set " + s.name + " cm4 row " + h.row + " comes twice";
        }
        if (s.kas.empty())
            return "set " + s.name + " has no kas row";
        if (std::any_of(t.sets.begin(), t.sets.end(), [&](const ModelSet& x) { return &x != &s && x.kas == s.kas; }))
            return "set " + s.name + " has the kas of another set";
    }
    if (t.classes.empty())
        return "no class rows";
    for (size_t i = 0; i < t.classes.size(); i++)
        for (size_t j = 0; j < i; j++) {
            if (t.classes[i].name == t.classes[j].name)
                return "class " + t.classes[i].name + " comes twice";
            if (t.classes[i].lo < t.classes[j].hi && t.classes[j].lo < t.classes[i].hi)
                return "class " + t.classes[i].name + " overlaps the band of class " + t.classes[j].name;
        }
    for (const SizeClass& c : t.classes) {
        uint64_t data = c.reserved + 2 * c.fat;
        if (c.reserved < 4 || !c.cluster || c.cluster > 0xff || c.length != (data + c.cluster) * kSector ||
            c.length > kMtkContentsMax || kBlank > c.sectors * kSector || c.sectors < data + c.cluster ||
            ((c.sectors - data) / c.cluster + 2) * 4 > c.fat * kSector)
            return "class " + c.name + " is not a FAT32 that fits its sectors";
    }
    return t.sets.empty() ? "no set rows" : "";
}

const ModelTable& model_table(std::string& why)
{
    static ModelTable t;
    static const std::string bad = [] {
        std::istringstream in(kTableText);
        std::string line, w;
        for (int n = 1; std::getline(in, line); n++) {
            std::vector<std::string> words;
            std::istringstream l(line);
            while (l >> w)
                words.push_back(w);
            std::string row = words.empty() ? "" : table_row(words, t);
            if (!row.empty())
                return "line " + std::to_string(n) + ": " + row;
        }
        return table_check(t);
    }();
    why = bad;
    return t;
}

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool signed_at(const std::vector<uint8_t>& b, uint64_t at)
{
    return at + kSector <= b.size() && b[at + 0x1fe] == 0x55 && b[at + 0x1ff] == 0xaa;
}

Slot slot_at(const std::vector<uint8_t>& b, uint64_t at, int i)
{
    const uint8_t* p = b.data() + at + 0x1be + 16 * i;
    return {p[4], le32(p + 8), le32(p + 12)};
}

Chain chain_read(const std::vector<uint8_t>& b)
{
    Chain c;
    auto refuse = [&](uint64_t at, const std::string& why) {
        c.bad_at = at;
        c.bad = why + " at " + hex_text(at);
        return c;
    };
    if (!signed_at(b, 0))
        return refuse(0, "no 0x55aa");
    for (int i = 0; i < 4; i++) {
        Slot s = slot_at(b, 0, i);
        bool empty = s.type == 0 && s.size == 0;
        if (i == 0 && (s.type != 0x05 || !s.size))
            return refuse(0, "p1 is not an extended entry");
        if (i == 0)
            c.p1 = (uint64_t)s.start * kSector;
        else if (!empty && (s.type == 0x05 || !s.size))
            return refuse(0, "slot " + std::to_string(i) + " is neither empty nor a data entry");
        else if (!empty)
            c.entries.push_back({i + 1, (uint64_t)s.start * kSector, (uint64_t)s.size * kSector});
    }
    int pn = 5;
    for (uint64_t at = c.p1;;) {
        if (c.ebrs.size() == kEbrMax || std::find(c.ebrs.begin(), c.ebrs.end(), at) != c.ebrs.end())
            return refuse(at, "the EBR chain comes back");
        if (!signed_at(b, at))
            return refuse(at, at + kSector > b.size() ? "an EBR past the first 5 MiB" : "no 0x55aa");
        c.ebrs.push_back(at);
        uint64_t lba = at / kSector, next = 0;
        bool link = false;
        for (int i = 0; i < 4; i++) {
            Slot s = slot_at(b, at, i);
            if (s.type == 0 && s.size == 0)
                continue;
            if (s.type == 0x05 && s.size && link)
                return refuse(at, "two links");
            if (s.type == 0x05 && s.size) {
                link = true;
                next = (c.p1 / kSector + s.start) * kSector;
                continue;
            }
            if (!s.size)
                return refuse(at, "a slot of type " + hex_text(s.type) + " and size 0");
            c.entries.push_back({pn++, (lba + s.start) * kSector, (uint64_t)s.size * kSector});
        }
        if (!link)
            return c;
        at = next;
    }
}

std::string sector_line(const std::vector<uint8_t>& b, uint64_t at)
{
    std::string l = "a30 chain " + hex_text(at) + ":";
    if (at + kSector > b.size())
        return l + " outside the first 5 MiB";
    if (!signed_at(b, at))
        l += " no 0x55aa,";
    for (int i = 0; i < 4; i++) {
        Slot s = slot_at(b, at, i);
        char t[40];
        snprintf(t, sizeof t, " %02x %08x %08x", s.type, s.start, s.size);
        l += t;
    }
    return l;
}

std::string layout_differ(const ModelSet& s, const Chain& c)
{
    if (!c.bad.empty()) {
        for (const LayoutRow& r : s.layout)
            if (r.pn <= 1 && (r.pn ? c.p1 : r.start) == c.bad_at)
                return r.name;
        return "chain";
    }
    size_t k = 1;
    for (const LayoutRow& r : s.layout) {
        if (!r.pn && !r.start)
            continue;
        if (!r.pn) {
            if (k >= c.ebrs.size() || c.ebrs[k] != r.start)
                return r.name;
            k++;
            continue;
        }
        if (r.pn == 1) {
            if (c.p1 != r.start)
                return r.name;
            continue;
        }
        auto e = std::find_if(c.entries.begin(), c.entries.end(), [&](const Entry& x) { return x.pn == r.pn; });
        if (e == c.entries.end() || e->start != r.start || (r.sized && e->size != r.size))
            return r.name;
    }
    if (k < c.ebrs.size())
        return "ebr@" + hex_text(c.ebrs[k]);
    for (const Entry& e : c.entries)
        if (!s.row_pn(e.pn))
            return "p" + std::to_string(e.pn);
    return "";
}

std::string ser_digits(const std::vector<uint8_t>& b)
{
    if (b.size() != 16)
        return "";
    for (size_t i = 0; i < b.size(); i++)
        if (i < 7 ? (b[i] < '0' || b[i] > '9') : b[i] != 0)
            return "";
    return std::string(b.begin(), b.begin() + 7);
}

std::string sum_of(const Sums& sums, const std::string& part)
{
    for (const auto& s : sums)
        if (s.first == part)
            return s.second;
    return "";
}

std::string head_sha(const std::string& dir, const HeadRow& h, const ModelSet& s, const Sums& sums, Sums& seen)
{
    if (h.length == s.row(h.part)->size)
        return sum_of(sums, h.part);
    std::string key = h.part + " " + std::to_string(h.length);
    for (const auto& x : seen)
        if (x.first == key)
            return x.second;
    FILE* f = open_file(path_join(dir, h.part + ".img"), "rb");
    std::string out;
    if (f) {
        sig::Sha256 sh;
        std::vector<uint8_t> buf(1 << 20);
        uint64_t left = h.length;
        while (left) {
            size_t n = fread(buf.data(), 1, (size_t)std::min<uint64_t>(left, buf.size()), f);
            if (!n)
                break;
            sh.add(buf.data(), n);
            left -= n;
        }
        fclose(f);
        uint8_t got[32];
        sh.end(got);
        out = left ? "" : hex(got, sizeof got);
    }
    seen.push_back({key, out});
    return out;
}

const HeadRow* heads_row(const std::vector<HeadRow>& rows, const std::string& kind, const ModelSet& s,
                         const std::string& dir, const Sums& sums, Sums& seen)
{
    return heads_match(rows, kind, [&](const HeadRow& h) { return head_sha(dir, h, s, sums, seen); });
}

std::string cm4_unproven(const ModelSet& s, const std::string& dir, const Sums& sums, Sums& seen, Log& log)
{
    std::string shown;
    for (const HeadRow& h : s.cm4) {
        std::string got = head_sha(dir, h, s, sums, seen);
        bool same = got == h.sha;
        if (got.empty())
            got = "unread";
        log.line("a30 cm4 " + h.row + " " + std::to_string(h.length) + " " + got);
        if (same)
            return "";
        if (shown.find(got) == std::string::npos)
            shown += (shown.empty() ? "" : ", ") + got;
    }
    return shown;
}

std::string release_heads(const A30Release& r, const ModelSet& s, std::vector<HeadRow>& out)
{
    const UptEntry* e = r.entry("heads");
    if (!e)
        return "no heads entry";
    std::string text(e->size, '\0');
    FILE* f = open_file(r.upt, "rb");
    bool read = f && seek_file(f, e->off) && fread(&text[0], 1, text.size(), f) == text.size();
    if (f)
        fclose(f);
    uint8_t sha[32];
    sig::sha256(text.data(), text.size(), sha);
    if (!read || memcmp(sha, e->sha, sizeof sha) != 0)
        return "the heads entry changed since it was checked";
    std::string why = heads_rows(text, out);
    return why.empty() ? heads_check(out, [&s](const std::string& p) { return s.size_of(p); }) : why;
}

bool set_file(const ModelTable& t, std::string name)
{
    if (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0)
        name.resize(name.size() - 5);
    if (listed(kSetFiles, name))
        return true;
    for (const ModelSet& s : t.sets)
        for (const LayoutRow& r : s.layout)
            if (name == r.name + ".img")
                return true;
    return false;
}

bool drop_set(const std::string& dir)
{
    std::string why;
    const ModelTable& t = model_table(why);
    std::vector<std::string> files;
    if (is_link(dir) || !list_dir(dir, files))
        return false;
    for (const std::string& f : files)
        if (set_file(t, f))
            remove_file(path_join(dir, f));
    return remove_dir(dir);
}

bool mtk_cut(const MtkError& e)
{
    return e.status == MtkStatus::Timeout || e.status == MtkStatus::Usb || e.status == MtkStatus::Short ||
           e.status == MtkStatus::Transfer || e.status == MtkStatus::Checksum || e.status == MtkStatus::Cut;
}

void le_put(uint8_t* p, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

std::string windows_parse(const std::string& text, uint64_t size, std::vector<Window>& out)
{
    out.clear();
    if (text.empty() || text.back() != '\n')
        return "the window list does not end in a newline";
    std::istringstream in(text);
    std::string line;
    uint64_t at = 0;
    while (std::getline(in, line)) {
        std::vector<std::string> w = spaced(line);
        Window x;
        uint64_t i = 0;
        if (w.size() != 4 || !table_num(w[0], i, 10) || !table_num(w[1], x.off, 10) || !table_num(w[2], x.len, 10) ||
            !sha_form(w[3]) || i != out.size() || x.off != at || at >= size ||
            x.len != std::min<uint64_t>(kPartChunk, size - at))
            return "window row " + std::to_string(out.size()) + " is not <index> <offset> <length> <sha256> in order";
        x.sha = w[3];
        out.push_back(x);
        at += x.len;
    }
    return at == size ? "" : "the windows do not cover " + std::to_string(size) + " bytes";
}

bool list_row(const std::string& list, const std::string& name, std::string& sha, uint64_t& bytes)
{
    sha.clear();
    bytes = 0;
    for (const std::string& l : lines_of(list)) {
        std::vector<std::string> w = spaced(l);
        if (w.size() == 2 && w[1] == name && sha_form(w[0]))
            sha = w[0];
        if (w.size() == 3 && w[0] == "bytes" && w[1] == name && !table_num(w[2], bytes, 10))
            bytes = 0;
    }
    return !sha.empty() && bytes;
}

bool file_bytes(const std::string& path, uint64_t at, uint64_t n, std::vector<uint8_t>& out)
{
    out.assign((size_t)n, 0);
    FILE* f = open_file(path, "rb");
    bool ok = f && seek_file(f, at) && fread(out.data(), 1, out.size(), f) == out.size();
    if (f)
        fclose(f);
    return ok;
}

std::string mem_sha(const std::vector<uint8_t>& b)
{
    uint8_t h[32];
    sig::sha256(b.data(), b.size(), h);
    return hex(h, sizeof h);
}

bool file_part(const std::string& path, uint64_t at, uint64_t n, const std::string& sha, std::vector<uint8_t>& out)
{
    return file_bytes(path, at, n, out) && mem_sha(out) == sha;
}

bool entry_part(const std::string& path, const UptEntry& e, uint64_t at, uint64_t n, const std::string& sha,
                std::vector<uint8_t>& out)
{
    out.assign((size_t)n, 0);
    FILE* f = open_file(path, "rb");
    UptData data;
    bool ok = f && data.open(e, [f](uint64_t off, uint8_t* p, size_t m) {
        return seek_file(f, off) && fread(p, 1, m, f) == m;
    }) && data.get(at, out.data(), out.size());
    if (f)
        fclose(f);
    return ok && mem_sha(out) == sha;
}

struct StockLogo {
    const char* head;
    const char* sha;
    uint64_t bytes;
    uint8_t stop[2];
};

constexpr uint64_t kLogoPicture = 1024;
constexpr StockLogo kStockLogos[] = {
    {"9ec2c05f68d6486eaf9020e656c1c842bcb4f589e4870b9f85c05cc4bedbbaf9",
     "115525599ea8a5649a050a685ae3dba29ed6d9d25fbaa5689c84e2140d26cf5c", 286720, {0xff, 0x1f}},
    {"3d5d4ed119aded6a26f96ced1fc0b9b5916545834abe9b3a88dde3661534a9e3",
     "97e9768da60620f27546c7bc097aa7b7a75b08fed91c4e02dc2251c9cc2b7b4d", 278528, {0xfc, 0x7f}},
};

const StockLogo* stock_logo_of(const std::vector<uint8_t>& head)
{
    const std::string sha = mem_sha(head);
    for (const StockLogo& l : kStockLogos)
        if (sha == l.head)
            return &l;
    return nullptr;
}

bool own_logo(const std::string& path)
{
    std::vector<uint8_t> b;
    if (!file_bytes(path, 0, kLogoPicture, b))
        return false;
    const StockLogo* l = stock_logo_of(b);
    return l && !file_part(path, 0, l->bytes, l->sha, b);
}

bool own_writer(uint64_t size, const std::function<bool(uint64_t, std::vector<uint8_t>&)>& read)
{
    constexpr char kMark[] = "funeos-writer";
    constexpr uint64_t kPage = 2048;
    std::vector<uint8_t> b;
    if (!read(0, b) || b.size() < kSector || memcmp(b.data(), "ANDROID!", 8) != 0)
        return false;
    auto u32 = [&](size_t at) {
        return (uint64_t)b[at] | (uint64_t)b[at + 1] << 8 | (uint64_t)b[at + 2] << 16 | (uint64_t)b[at + 3] << 24;
    };
    if (u32(36) != kPage)
        return false;
    uint64_t end = kPage;
    for (size_t at : {8, 16, 24})
        end += (u32(at) + kPage - 1) / kPage * kPage;
    return end + kSector <= size && read(end, b) && b.size() >= sizeof kMark &&
           memcmp(b.data(), kMark, sizeof kMark) == 0;
}

bool set_ours(const std::string& dir, const ModelSet& set)
{
    const std::string rec = kRecovery[0];
    return own_writer(set.row(rec)->size, [&](uint64_t from, std::vector<uint8_t>& out) {
        return file_bytes(path_join(dir, rec + ".img"), from, kSector, out);
    });
}

std::string set_check(const std::string& dir, const std::string& list, const ModelSet& s, A30Stage& st, Log& log,
                      bool recovery = false)
{
    std::string text, sha, rows;
    uint64_t n = 0;
    st.saved.clear();
    if (is_link(dir) || !read_file(path_join(dir, list), text))
        return "the " + list + " in that folder did not read";
    std::vector<std::string> parts = s.stock;
    if (recovery)
        parts.push_back(kRecovery[0]);
    for (const std::string& p : parts) {
        if (!list_row(text, p + ".img", sha, n) || n != s.row(p)->size)
            return "the " + list + " in that folder has no complete entry for " + p + ".img";
        if (sha256_file(path_join(dir, p + ".img")) != sha)
            return "the " + p + ".img in that folder does not match " + list;
        st.saved.push_back({p, sha});
    }
    const std::string logo = kLogo[0];
    if (recovery && list_row(text, logo + ".img", sha, n) && n == s.row(logo)->size &&
        sha256_file(path_join(dir, logo + ".img")) == sha) {
        if (own_logo(path_join(dir, logo + ".img")))
            log.line("a30 " + path_join(dir, logo + ".img") + ": not Sony's boot logo, left out");
        else
            st.saved.push_back({logo, sha});
    }
    if (!list_row(text, kWindows, sha, n) || !read_file(path_join(dir, kWindows), rows) || rows.size() != n)
        return "the " + list + " in that folder has no complete entry for " + kWindows;
    uint8_t h[32];
    sig::sha256(rows.data(), rows.size(), h);
    if (hex(h, sizeof h) != sha)
        return std::string("the ") + kWindows + " in that folder does not match " + list;
    std::string why = windows_parse(rows, s.row(kWindowed)->size, st.saved_windows);
    if (why.empty())
        return "";
    log.line("a30 " + path_join(dir, kWindows) + ": " + why);
    return std::string("the ") + kWindows + " in that folder does not match the rest of the backup";
}

std::string read_check(const Journal& j, const ModelSet& s, const A30Stage& st)
{
    Sums reads;
    for (const auto& l : j.lines()) {
        std::vector<std::string> w = spaced(l.second);
        if (l.first == "flow")
            reads.clear();
        else if (l.first == "read" && w.size() == 3)
            reads.insert(reads.begin(), {w[0] + " " + w[1], w[2]});
    }
    if (reads.empty())
        return "";
    for (const auto& x : st.saved)
        if (sum_of(reads, x.first + " " + std::to_string(s.row(x.first)->size)) != x.second)
            return "the " + x.first + ".img in that folder differs from what the installer read from the player";
    return "";
}

std::string entry_of(const ModelSet& s, const std::string& part)
{
    for (const auto& t : s.targets)
        if (t.first == part)
            return t.second;
    return "";
}

std::string release_parts(const A30Release& r, const ModelSet& s, A30Stage& st)
{
    const UptEntry* we = r.entry(kWindowsEntry);
    const UptEntry* ae = r.entry(kWindowed);
    std::vector<uint8_t> b;
    if (!we || !ae || !file_part(r.upt, we->off, we->size, hex(we->sha, sizeof we->sha), b))
        return "the windows entry";
    std::string why = windows_parse(std::string(b.begin(), b.end()), ae->full, st.windows);
    if (!why.empty())
        return "windows: " + why;
    for (const auto& t : s.targets) {
        const UptEntry* e = r.entry(t.second);
        if (!e || !e->full || e->full > s.row(t.first)->size)
            return "the " + t.second + " entry does not fit the player's " + t.first;
        if (t.second == kWindowed || std::any_of(st.entries.begin(), st.entries.end(),
                                                 [&](const auto& x) { return x.first == t.second; }))
            continue;
        if (!file_part(r.upt, e->off, e->size, hex(e->sha, sizeof e->sha), b))
            return "the " + t.second + " entry";
        st.entries.push_back({t.second, b});
    }
    return "";
}

const HeadRow* read_row(const std::vector<HeadRow>& rows, const std::string& kind, const Sums& reads, size_t n = 4)
{
    for (size_t i = 0; i + 4 <= rows.size(); i += 4) {
        bool all = rows[i].kind == kind;
        for (size_t k = i; all && k < i + n; k++)
            all = sum_of(reads, rows[k].part + " " + std::to_string(rows[k].length)) == rows[k].sha;
        if (all)
            return &rows[i];
    }
    return nullptr;
}

bool asked(const Journal& j, const std::string& what)
{
    for (const auto& l : j.lines())
        if (l.first == "asked" && l.second == what)
            return true;
    return false;
}

std::string restore_sub(const Journal& j, const std::string& folder, bool other, const std::string& key)
{
    std::string sub, unit, cid, set;
    for (const auto& l : j.lines()) {
        std::istringstream in(l.second);
        std::string word, s;
        in >> word >> s;
        if (!other && l.first == "stock" && (word == "saved" || word == "kept") && stamp_form(s))
            sub = s;
    }
    if (sub.empty() && read_file(path_join(folder, "unit.txt"), unit))
        for (const std::string& l : lines_of(unit)) {
            if (head_word(l) == "cid" && l.size() > 4)
                cid = lower(l.substr(4));
            if (head_word(l) == "set" && l.size() > 4 && stamp_form(l.substr(4)))
                set = l.substr(4);
        }
    return sub.empty() && (other || (!cid.empty() && cid == key_cid(key))) ? set : sub;
}

std::string unit_value(const std::string& folder, const std::string& key)
{
    std::string text, v;
    if (read_file(path_join(folder, "unit.txt"), text))
        for (const std::string& l : lines_of(text))
            if (head_word(l) == key && l.size() > key.size() + 1)
                v = l.substr(key.size() + 1);
    return v;
}

std::vector<std::string> save_parts(const ModelSet& set, bool update)
{
    std::vector<std::string> out;
    for (const LayoutRow& x : set.layout)
        if (x.sized && x.start < set.hi &&
            (!update || std::find(set.stock.begin(), set.stock.end(), x.name) != set.stock.end()))
            out.push_back(x.name);
    return out;
}

uint64_t save_need(const ModelSet& set, const std::vector<std::string>& parts)
{
    uint64_t need = kSpaceSpare;
    for (const std::string& p : parts) {
        uint64_t n = set.row(p)->size;
        need += n + kListLine + (p == kWindowed ? (n / kPartChunk + 1) * kWindowLine + kListLine : 0);
    }
    return need;
}

struct OlderPair {
    const char* older;
    const char* newer;
};

const OlderPair kOlderPairs[] = {{"a35-1.10", "a30-1.20"}};

bool older_ok(const std::string& older, const std::string& newer)
{
    for (const OlderPair& p : kOlderPairs)
        if (older == p.older && newer == p.newer)
            return true;
    return false;
}

std::string restore_check(const Journal& j, const ModelSet& set, A30Stage& st, const HeadRow*& row, bool own,
                          Log& log, bool& older)
{
    std::vector<const HeadRow*> held;
    for (const auto& l : j.lines())
        for (size_t i = 0; l.first == "heads" && i + 4 <= set.heads.size(); i += 4)
            if (set.heads[i].kind == "sony" && set.heads[i].row == l.second)
                held.push_back(&set.heads[i]);
    row = nullptr;
    older = false;
    std::string bad = set_check(st.dir, "backup.sha256", set, st, log, true);
    if (!bad.empty())
        return bad;
    Sums seen;
    const HeadRow* h = heads_row(set.heads, "sony", set, st.dir, st.saved, seen);
    if (!h)
        return own ? "" : "its files match no known Sony firmware";
    for (const HeadRow* x : held) {
        if (x->seq <= h->seq)
            continue;
        if (!older_ok(h->row, x->row))
            return "it is older than the player's Sony firmware";
        older = true;
        log.line("a30 restore: the backup's Sony " + h->row + " is older than the player's " + x->row +
                 "; sec_ro, logo and cm4 hold the same bytes in both firmwares, so the restore goes on");
    }
    row = h;
    return "";
}

std::string target_of(const ModelSet& s, uint64_t cap, const std::vector<uint8_t>& head, uint64_t ua,
                      const std::string& part, const A30Source& src, const Window& x, MtkAllowlist& out)
{
    const LayoutRow* r = s.row(part);
    Chain ch = chain_read(head);
    if (!r || r->pn < 2 || !ch.bad.empty())
        return "there is no checked place in the player's storage for this write";
    auto e = std::find_if(ch.entries.begin(), ch.entries.end(), [&](const Entry& y) { return y.pn == r->pn; });
    if (e == ch.entries.end() || e->start != r->start || (r->sized && e->size != r->size))
        return "part of the player's storage is not where the installer's data puts it";
    uint64_t room = r->sized ? r->size : src.room, n = (x.len + kSector - 1) / kSector * kSector;
    if (!r->sized && (room > cap || r->start > ua || room > ua - r->start))
        return "a write runs past the room for it in the player's storage";
    if (r->start < kMtkPartBase || x.off % kSector || !n || x.off > room || n > room - x.off)
        return "part of a write runs past the room for it in the player's storage";
    out.targets = {{part, r->start + x.off, n}};
    return "";
}

std::string fat32_image(const SizeClass& c, int64_t now, std::vector<uint8_t>& out)
{
    std::string id = random_hex(4), t = utc_stamp(now);
    uint64_t v = 0, y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (id.size() != 8 || !table_num(id, v, 16) || t.size() != 15 || !table_num(t.substr(0, 4), y, 10) ||
        !table_num(t.substr(4, 2), mo, 10) || !table_num(t.substr(6, 2), d, 10) || !table_num(t.substr(9, 2), h, 10) ||
        !table_num(t.substr(11, 2), mi, 10) || !table_num(t.substr(13, 2), se, 10))
        return "no volume id or clock for the FAT32";
    out.assign((size_t)c.length, 0);
    uint8_t* b = out.data();
    const uint8_t jump[] = {0xeb, 0x58, 0x90};
    memcpy(b, jump, sizeof jump);
    memcpy(b + 3, "SONY    ", 8);
    le_put(b + 11, kSector, 2);
    b[13] = (uint8_t)c.cluster;
    le_put(b + 14, c.reserved, 2);
    b[16] = 2;
    b[21] = 0xf0;
    le_put(b + 24, 16, 2);
    le_put(b + 26, 4, 2);
    le_put(b + 32, c.sectors, 4);
    le_put(b + 36, c.fat, 4);
    le_put(b + 44, 2, 4);
    le_put(b + 48, 1, 2);
    le_put(b + 50, 2, 2);
    b[66] = 0x29;
    le_put(b + 67, v, 4);
    memset(b + 71, ' ', 11);
    memcpy(b + 71, c.label.data(), c.label.size());
    memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55;
    b[511] = 0xaa;
    memcpy(b + 2 * kSector, b, kSector);
    for (uint64_t s : {1, 3}) {
        uint8_t* f = b + s * kSector;
        le_put(f, 0x41615252, 4);
        le_put(f + 484, 0x61417272, 4);
        le_put(f + 488, 0xffffffff, 4);
        le_put(f + 492, 2, 4);
        f[510] = 0x55;
        f[511] = 0xaa;
    }
    for (uint64_t k = 0; k < 2; k++)
        memcpy(b + (c.reserved + k * c.fat) * kSector, kFatHead, sizeof kFatHead);
    uint8_t* e = b + (c.reserved + 2 * c.fat) * kSector;
    memset(e, ' ', 11);
    memcpy(e, c.label.data(), c.label.size());
    e[11] = 0x28;
    le_put(e + 22, h << 11 | mi << 5 | se / 2, 2);
    le_put(e + 24, y >= 1980 ? (y - 1980) << 9 | mo << 5 | d : 0, 2);
    return "";
}

bool fat32_kept(const std::vector<uint8_t>& b, uint64_t sectors)
{
    return b.size() >= kSector && b[0] == 0xeb && b[2] == 0x90 && b[510] == 0x55 && b[511] == 0xaa &&
           memcmp(b.data() + 82, "FAT32   ", 8) == 0 && (b[11] | b[12] << 8) == (int)kSector &&
           le32(b.data() + 32) == sectors;
}

A30Source release_source(const ModelSet& s, const A30Stage& st, const std::string& part)
{
    A30Source src;
    std::string entry = entry_of(s, part);
    const UptEntry* e = st.r->entry(entry);
    src.sha = hex(e->full_sha, sizeof e->full_sha);
    src.size = e->full;
    src.path = st.r->upt;
    if (entry == kWindowed) {
        src.windows = st.windows;
        std::string path = st.r->upt;
        UptEntry item = *e;
        std::vector<Window> wins = st.windows;
        src.load = [path, item, wins](size_t k, std::vector<uint8_t>& out) {
            return entry_part(path, item, wins[k].off, wins[k].len, wins[k].sha, out);
        };
        return src;
    }
    auto held = std::find_if(st.entries.begin(), st.entries.end(), [&](const auto& x) { return x.first == entry; });
    const std::vector<uint8_t>* bytes = &held->second;
    src.windows = {{0, e->size, src.sha}};
    src.load = [bytes](size_t, std::vector<uint8_t>& out) {
        out = *bytes;
        return true;
    };
    return src;
}

A30Source saved_source(const ModelSet& s, const A30Stage& st, const std::string& part)
{
    A30Source src;
    src.sha = sum_of(st.saved, part);
    src.size = s.row(part)->size;
    src.windows = part == kWindowed ? st.saved_windows : std::vector<Window>{{0, src.size, src.sha}};
    std::string path = path_join(st.dir, part + ".img");
    std::vector<Window> wins = src.windows;
    src.path = path;
    src.load = [path, wins](size_t k, std::vector<uint8_t>& out) {
        return file_part(path, wins[k].off, wins[k].len, wins[k].sha, out);
    };
    return src;
}

A30Source blank_source()
{
    A30Source src;
    src.size = src.room = kBlank;
    src.sha = mem_sha(std::vector<uint8_t>(kBlank, 0));
    src.windows = {{0, kBlank, src.sha}};
    src.load = [](size_t, std::vector<uint8_t>& out) {
        out.assign(kBlank, 0);
        return true;
    };
    return src;
}

A30Source fat_source(const std::vector<uint8_t>& img)
{
    A30Source src;
    std::vector<uint8_t> first = img, head(img.begin(), img.begin() + 3 * kSector);
    memset(first.data(), 0, kSector);
    memset(first.data() + 2 * kSector, 0, kSector);
    src.size = src.room = img.size();
    src.sha = mem_sha(img);
    src.windows = {{0, img.size(), mem_sha(first)}, {0, head.size(), mem_sha(head)}};
    src.load = [first, head](size_t k, std::vector<uint8_t>& out) {
        out = k ? head : first;
        return true;
    };
    return src;
}

bool logo_source(const ModelSet& s, const A30Stage& st, const std::string& part, const std::vector<uint8_t>& now,
                 A30Source& src)
{
    constexpr uint64_t kStream = 676;
    std::vector<uint8_t> img;
    src = saved_source(s, st, part);
    if (!file_part(src.path, 0, src.size, src.sha, img))
        return false;
    const std::vector<uint8_t> head(img.begin(), img.begin() + kLogoPicture);
    const StockLogo* stock = stock_logo_of(head);
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> parts;
    auto add = [&](uint64_t at, uint64_t end) {
        parts.push_back({at, {img.begin() + (long)at, img.begin() + (long)end}});
    };
    if (stock && now == head) {
        std::vector<uint8_t> stop(kSector, 0);
        stop[0] = stock->stop[0];
        stop[1] = stock->stop[1];
        parts.push_back({kLogoPicture, stop});
        add(kLogoPicture + kSector, img.size());
        add(kLogoPicture, kLogoPicture + kSector);
    } else {
        std::vector<uint8_t> table(img.begin() + kSector, img.begin() + kLogoPicture);
        std::fill(table.begin() + (long)(kStream - kSector), table.end(), 0);
        parts.push_back({kSector, table});
        add(kLogoPicture, img.size());
        add(0, kSector);
        add(kSector, kLogoPicture);
    }
    src.windows.clear();
    for (const auto& x : parts)
        src.windows.push_back({x.first, x.second.size(), mem_sha(x.second)});
    src.load = [parts](size_t k, std::vector<uint8_t>& out) {
        out = parts[k].second;
        return true;
    };
    return true;
}

struct A30Disk {
    Mtk& m;
    uint64_t base;
    MtkError err;
};

bool a30_disk(void* arg, uint64_t off, uint64_t n, std::vector<uint8_t>& out)
{
    A30Disk& d = *(A30Disk*)arg;
    d.err = d.m.read(d.base + off, n, [&](const uint8_t* p, size_t k) {
        out.insert(out.end(), p, p + k);
        return true;
    });
    return d.err.ok();
}

static UnitKind sony_unit(const UptBoard& b, bool sony)
{
    if (&b == &kA30Board)
        return sony ? UnitKind::A30Sony : UnitKind::A30Funeos;
    if (&b == &kA40Board)
        return sony ? UnitKind::A40Sony : UnitKind::A40Funeos;
    if (&b == &kA50Board)
        return sony ? UnitKind::A50Sony : UnitKind::A50Funeos;
    return UnitKind::None;
}

std::string a30_label(const A30Known& k)
{
    const UptBoard* board = sony_board(k.series);
    std::string series = board ? std::string(board->label) + " series" : "series unknown";
    std::string run = k.flow == "a30-install"   ? "an install"
                      : k.flow == "a30-update"  ? "an update"
                      : k.flow == "a30-restore" ? "a restore of Sony's firmware"
                      : k.flow == "a30-backup"  ? "a backup"
                                                : "";
    std::string serial = k.serials.empty() ? "no serial number recorded"
                                           : "serial number " + journal_shown(k.serials.back());
    return series + ", " + serial + (run.empty() ? ", nothing done yet" : ", last used for " + run) +
           (k.cut ? ", interrupted" : k.open ? ", unfinished" : "");
}

std::string a30_row(const A30Known& k, size_t tail)
{
    const UptBoard* board = sony_board(k.series);
    std::string series = board ? std::string(board->label) + " series" : "Series unknown";
    std::string run = k.ran == "a30-install"   ? "an install"
                      : k.ran == "a30-update"  ? "an update"
                      : k.ran == "a30-restore" ? "a restore"
                      : k.ran == "a30-backup"  ? "a backup"
                                               : "";
    std::string serial = k.serials.empty() ? "no serial number recorded" : journal_shown(k.serials.back());
    if (!k.serials.empty())
        serial = serial.size() > tail ? "serial ending " + serial.substr(serial.size() - tail) : "serial " + serial;
    std::string when = k.last > 0 ? " " + local_date(k.last) : "";
    return series + ", " + serial + (run.empty() ? ", nothing done yet" : ", last used" + when + " for " + run) +
           (k.cut ? ", interrupted" : k.open ? ", unfinished" : "");
}

std::vector<std::string> a30_rows(const std::vector<const A30Known*>& v)
{
    std::vector<std::string> rows;
    for (size_t tail = 4;; tail++) {
        rows.clear();
        for (const A30Known* k : v)
            rows.push_back(a30_row(*k, tail));
        std::vector<std::string> sorted = rows;
        std::sort(sorted.begin(), sorted.end());
        if (std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end() || tail >= 80)
            break;
    }
    for (size_t i = 0; i < rows.size(); i++)
        if (std::count(rows.begin(), rows.end(), rows[i]) > 1)
            rows[i] += " (" + std::to_string(i + 1) + ")";
    return rows;
}

bool a30_serial_tie(const A30Known& k, const std::string& usb, const std::string& series)
{
    if (!series.empty() && !k.series.empty() && series != k.series)
        return false;
    std::string u = lower(usb);
    return std::any_of(k.serials.begin(), k.serials.end(), [&](const std::string& d) {
        bool sony = u.size() == 14 && u.substr(7) == d;
        bool fune = u.rfind("fune_", 0) == 0 && u.size() >= 4 && d.size() == 7 && u.substr(u.size() - 4) == d.substr(3);
        return d.size() == 7 && (sony || fune);
    });
}

std::string a30_kind_series(UnitKind k)
{
    switch (k) {
    case UnitKind::A30Sony:
    case UnitKind::A30Funeos:
        return kA30Board.board;
    case UnitKind::A40Sony:
    case UnitKind::A40Funeos:
        return kA40Board.board;
    case UnitKind::A50Sony:
    case UnitKind::A50Funeos:
        return kA50Board.board;
    default:
        break;
    }
    return "";
}

}

std::vector<A30Known> a30_known(const std::string& data)
{
    std::vector<A30Known> out;
    std::vector<std::string> names;
    if (!unit_serials(data, names, nullptr))
        return out;
    std::sort(names.begin(), names.end());
    for (const std::string& n : names) {
        std::string path = path_join(unit_dir(data, n), kJournalFile);
        if (key_cid(n).empty() || !file_exists(path))
            continue;
        A30Known k;
        Journal j;
        k.key = n;
        if (is_link(path) || is_link(dir_of(path)))
            k.bad = "a link";
        if (!k.bad.empty() || !j.open(path, k.bad, false)) {
            out.push_back(k);
            continue;
        }
        std::string cur;
        for (const auto& l : j.lines()) {
            std::istringstream in(l.second);
            std::string word, set, cls;
            in >> word >> set >> cls;
            if (l.first == "nvp_serial" && l.second != "unread")
                k.serials.push_back(l.second);
            if (l.first == "model" && word == "ok") {
                k.series = set;
                k.no_band = cls.empty();
            }
            if (l.first == "flow")
                cur = word;
            if (l.first == "run" && !set.empty() && set.find_first_not_of("0123456789") == std::string::npos &&
                set.size() < 12 && std::stoll(set) >= k.last) {
                k.last = std::stoll(set);
                k.ran = cur;
            }
        }
        k.folder = !j.folder().empty() ? j.folder() : default_folder(n);
        if (n.rfind(kA345Prefix, 0) == 0)
            k.series.clear();
        else if (k.series.empty())
            k.series = unit_value(k.folder, "series");
        k.flow = j.flow();
        k.release = j.get("release");
        k.open = j.flow_open();
        k.cut = journal_broken(j) || (k.open && j.has("write"));
        out.push_back(k);
    }
    return out;
}

void a30_status(const std::string& data, UnitStatus& st)
{
    bool a30 = false;
    for (const UptBoard* b : kSonyBoards)
        a30 = a30 || (sony_ships(*b) && st.state.rfind(std::string(b->board) + "-", 0) == 0);
    for (const A30Known& k : a30_known(data)) {
        bool tie = a30_serial_tie(k, st.usb_serial, "");
        if (a30 && k.cut && (tie || st.state == "a30-download"))
            st.state = "a30-broken";
        st.notes.push_back(k.key + ": " +
                           (k.bad.empty() ? a30_label(k) : "the installer's record did not read (" + k.bad + ")"));
    }
}

void Flow::a30_scan()
{
    a30_known_ = a30_known(io_.data);
    for (const A30Known& k : a30_known_) {
        if (!k.bad.empty())
            io_.log.line("a30 the journal of " + k.key + " did not read (" + k.bad + ")");
        bool mine = k.series.empty() || k.series == pick_, flow = k.flow == "a30-install" || k.flow == "a30-update";
        a30_cuts_ = a30_cuts_ || (k.bad.empty() && k.cut && mine && flow);
    }
}

A30Known Flow::a30_select(const Seen& s)
{
    std::vector<const A30Known*> v;
    for (const A30Known& k : a30_known_)
        if (k.bad.empty())
            v.push_back(&k);
    A30Known none;
    if (v.empty())
        return none;
    std::stable_sort(v.begin(), v.end(), [](const A30Known* a, const A30Known* b) { return a->last > b->last; });
    std::string series = a30_kind_series(s.kind);
    int plugged = -1;
    for (size_t i = 0; i < v.size() && plugged < 0; i++)
        if (a30_serial_tie(*v[i], s.dev.serial, series))
            plugged = (int)i;
    bool matched = plugged >= 0;
    for (size_t i = 0; i < v.size() && plugged < 0 && !series.empty(); i++)
        if (v[i]->series == series && !(!s.dev.serial.empty() && !v[i]->serials.empty()))
            plugged = (int)i;
    std::vector<std::string> rows = a30_rows(v);
    rows.push_back(kA30UnitNone);
    int at = io_.ui.unit(kA30UnitAsk, rows, plugged, matched);
    return at >= 0 && at < (int)v.size() ? *v[at] : none;
}

A30Known Flow::a30_pick(const std::string& mode, bool finish, std::vector<A30Known>& several) const
{
    bool restore = mode == "a30-restore";
    std::string series = restore && !io_.folder.empty() ? unit_value(io_.folder, "series") : "";
    std::string cid = restore && !io_.folder.empty() ? lower(unit_value(io_.folder, "cid")) : "";
    if (!sony_board(series))
        series.clear();
    std::string key = (series.empty() ? std::string(kA345Prefix) : series + "-") + cid;
    std::vector<const A30Known*> hit;
    for (const A30Known& k : a30_known_) {
        bool cut = k.cut && (k.flow == "a30-install" || k.flow == "a30-update");
        bool mine = k.series.empty() || k.series == pick_;
        if (k.bad.empty() && mode == "a30-install" && cut && finish && mine)
            hit.push_back(&k);
    }
    A30Known k;
    if (restore && unit_key_ok(key)) {
        for (const A30Known& x : a30_known_)
            if (key_cid(x.key) == cid && x.bad.empty())
                return x;
        k.key = key;
        k.folder = io_.folder;
        k.series = series;
        return k;
    }
    if (hit.size() > 1)
        for (const A30Known* x : hit)
            several.push_back(*x);
    return hit.size() == 1 ? *hit[0] : k;
}

bool Flow::a30_driver(Step& w)
{
    if (!io_.mtk_inf || !a30_inf_.empty())
        return true;
    a30_inf_ = io_.mtk_inf();
    if (!a30_inf_.empty()) {
        drop(Gate::Driver);
        return true;
    }
    a30_staged_ = true;
    UsbDevice d;
    d.vid = kMtkVid;
    d.pid = kMtkPid;
    no_driver(d);
    w = again(kStoreMs);
    return false;
}

FlowResult Flow::a30_end(FlowResult r)
{
    std::string bare = modeless_folder();
    if (!bare.empty())
        io_.log.line("no owner only modes for " + bare + ": its filesystem keeps none");
    if (!a30_inf_.empty())
        io_.log.line("driver: the download mode package is " + a30_inf_ + "; it serves every MediaTek device in "
                     "download mode on this computer, its certificate stays in the Root and TrustedPublisher stores, "
                     "and it goes by Device Manager, or by pnputil /delete-driver " + a30_inf_ +
                     " /uninstall from an administrator's prompt");
    if (a30_staged_ && !a30_inf_.empty())
        r.state += "\n" + fill(kA30Package, {a30_inf_});
    return dx_end(r);
}

bool Flow::a30_offer()
{
    if (want_ != "install" || !a30_cuts_ || !kind_.empty() || a30_offered_)
        return false;
    a30_offered_ = true;
    return io_.ui.ask(Ask::Finish, kA30FinishOffer);
}

bool Flow::a30_open(const Seen& s, Step& w)
{
    bool finish = a30_offer();
    std::string why;
    if (!pending_start(why)) {
        w = told(Outcome::Failed, "journal", why, state_name());
        return false;
    }
    std::string mode = want_ != "install" ? want_ : "a30-install", series = want_ == "install" ? pick_ : "";
    std::vector<A30Known> several;
    A30Known k = a30_pick(mode, finish, several);
    if (mode == "a30-restore" && k.key.empty()) {
        k = a30_select(s);
        if (io_.ui.cancelled()) {
            w = cancelled();
            return false;
        }
    }
    for (const A30Known& x : several)
        if (io_.ui.ask(&x == &several.back() ? Ask::LastUnit : Ask::Unit, fill(kA30PickUnit, {a30_label(x)}))) {
            k = x;
            break;
        }
    if (!several.empty() && io_.ui.cancelled()) {
        w = cancelled();
        return false;
    }
    std::string own = mode == "a30-restore" && !io_.folder.empty() ? lower(unit_value(io_.folder, "cid")) : "";
    if (!own.empty() && key_cid(k.key) == own && !io_.ui.ask(Ask::OwnSet, fill(kA30SetOwn, {io_.folder}))) {
        if (io_.ui.cancelled()) {
            w = cancelled();
            return false;
        }
        other_set_ = true;
        io_.log.line(kSetLog + io_.folder, true);
    }
    bool expect = !other_set_ && !k.key.empty() && (k.cut || mode == "a30-restore");
    if (expect && !k.series.empty())
        series = k.series;
    if (want_ == "install") {
        std::string refused = a30_whole(series, k.cut ? k.release : "", k.no_band);
        if (!refused.empty()) {
            w = io_.ui.cancelled() ? cancelled() : told(Outcome::Failed, "release", refused, state_name());
            return false;
        }
    }
    std::istringstream line(k.release);
    std::string sha, version;
    line >> sha >> version;
    const A30Release* r = a30_release(series);
    if (want_ == "install" && k.cut && r && sha_form(sha) && sha != r->sha_hex)
        io_.log.line("a30 the cut install used funeOS " + journal_shown(version) + " " + sha +
                     "; the file in hand is " + r->version + " " + r->sha_hex);
    start_flow(mode, series);
    if (!io_.folder.empty())
        j_.add("folder", io_.folder);
    if (expect || other_set_) {
        a30_tie_ = k;
        a30_tie_.cut = expect && k.cut;
    }
    if (expect)
        j_.add("expect", key_cid(k.key));
    if (j_.broken()) {
        w = journal_failed();
        return false;
    }
    return true;
}

bool Flow::a30_first_set(Step& w)
{
    std::string why;
    const ModelSet* set = model_table(why).set(a30_tie_.series);
    std::string path = path_join(unit_dir(io_.data, a30_tie_.key), kJournalFile), bad;
    if (!file_exists(path))
        path = path_join(a30_tie_.folder, kJournalFile);
    Journal j;
    if (!why.empty() || !set || (!other_set_ && file_exists(path) && !j.open(path, bad, false)))
        return true;
    std::string from = !io_.folder.empty() ? io_.folder : a30_tie_.folder;
    io_.log.add_folder(from);
    std::string sub = restore_sub(j, from, other_set_, a30_tie_.key);
    if (sub.empty()) {
        w = told(Outcome::Stopped, "no_set", fill(kA30NoSetFirst, {upper_first(io_.ui.set_folder())}),
                 state_name());
        return false;
    }
    A30Stage st;
    const HeadRow* row = nullptr;
    st.dir = path_join(from, sub);
    wait_line(fill(kA30Checking, {st.dir}));
    why = restore_check(j, *set, st, row, !other_set_, io_.log, a30_older_);
    a30_sony_ask_ = row != nullptr;
    a30_ours_ask_ = why.empty() && set_ours(st.dir, *set);
    if (why.empty())
        return true;
    io_.log.line("a30 " + st.dir + " is no restore set: " + why);
    w = told(Outcome::Stopped, "no_set", fill(kA30SetBadFirst, {st.dir, why, upper_first(io_.ui.set_folder())}),
             state_name());
    return false;
}

bool Flow::a30_own(const Seen& s, Step& w)
{
    std::string series = j_.get("series");
    if (kind_ != "a30-install" || a30_tie_.cut || own_read_ || unit_kind_name(s.kind) != series + "-funeos")
        return true;
    if (!s.dev.iface(0xff, 0x42, 0x01)) {
        own_unread(kA30NoDebug);
        return true;
    }
    if (own_dev_ == s.dev.id && own_tries_ >= 3)
        return true;
    own_tries_ = own_dev_ == s.dev.id ? own_tries_ + 1 : 1;
    own_dev_ = s.dev.id;
    const A30Release* r = a30_release(series);
    Adb a(usb_, io_.clock, io_.log);
    if (!r || a.open(s.dev) != UsbError::Ok || a.connect(nullptr, kAdbOpenMs) != AdbState::Connected)
        return true;
    FuneosRead f = funeos_read(a);
    bool back = funeos_against(f, r->seq) == Against::Newer && may_go_older(f.runs(), *r);
    Own own = back ? Own::No : own_ready(a, s, *r, *r->board);
    if (own != Own::No) {
        w = own_ask(a, s, own);
        return false;
    }
    if (back)
        left_mark(a, f.runs());
    a.close();
    return own_version(f, *r, kUpNeedsDownload, false, w);
}

bool Flow::a30_pre(const Seen& s, Step& w)
{
    if (!io_.awake_why.empty()) {
        w = told(Outcome::Stopped, "awake", fill(kA30Awake, {io_.awake_why}), state_name());
        return false;
    }
    bool restore = kind_ == "a30-restore", install = kind_ == "a30-install";
    bool finish = install && a30_tie_.cut;
    std::string why;
    if (restore && !asked(j_, "restore")) {
        if (!a30_tie_.key.empty() && !a30_first_set(w))
            return false;
        if (other_set_ && !asked(j_, "other_set")) {
            if (!io_.ui.ask(Ask::Restore, fill(kA30RestoreOther, {io_.folder}))) {
                w = cancelled();
                return false;
            }
            if (!j_.add("asked", "other_set")) {
                w = journal_failed();
                return false;
            }
        }
    }
    if (restore && !asked(j_, "restore")) {
        std::string ask = a30_older_ ? kA30RestoreAskOlder : a30_sony_ask_ ? kA30RestoreAsk : kA30RestoreAskEarlier;
        if (a30_ours_ask_)
            ask += std::string(" ") + kA30RestoreAskUpdater;
        if (!io_.ui.ask(Ask::Restore, ask)) {
            w = cancelled();
            return false;
        }
        if (!j_.add("asked", "restore")) {
            w = journal_failed();
            return false;
        }
    }
    if (!a30_own(s, w))
        return false;
    if (!restore && !finish && !j_.has("space")) {
        const ModelTable& t = model_table(why);
        if (!why.empty()) {
            w = fail(fill(kA30Table, {why}));
            return false;
        }
        std::string series = j_.get("series");
        uint64_t need = 0;
        for (const ModelSet& x : t.sets)
            if (series.empty() || x.name == series)
                need = std::max(need, save_need(x, save_parts(x, kind_ == "a30-update")));
        folder_ = !io_.folder.empty() ? io_.folder : dir_of(default_folder(kA30Pending));
        io_.log.add_folder(folder_);
        bool read = false;
        if (!space_gate(need, read, why)) {
            w = read ? again(kSpaceMs)
                     : told(Outcome::Stopped, "folder",
                            fill(kA30RoomFirst, {folder_, why, upper_first(io_.ui.other_folder(true))}), state_name());
            return false;
        }
        if (!j_.add("space", "ok")) {
            w = journal_failed();
            return false;
        }
    }
    std::istringstream had(j_.get("battery"));
    std::string last, at, last_cid;
    had >> last >> at >> last_cid;
    bool charged = asked(j_, "battery") || battery_level(last) >= kBatteryMin;
    std::string read_cid;
    int pct = charged ? -1 : a30_battery(s, read_cid), top = -1;
    for (const auto& l : j_.lines()) {
        if (l.first == "flow")
            top = -1;
        if (l.first == "battery")
            top = std::max(top, battery_level(head_word(l.second)));
    }
    bool fresh = pct > top || (pct >= kBatteryMin && read_cid != last_cid);
    if (fresh && !j_.add("battery", std::to_string(pct) + " " + unix_text() + " " + read_cid)) {
        w = journal_failed();
        return false;
    }
    if (pct >= 0 && !battery_ok(pct, std::string(kA30Capacity) + ": " + std::to_string(pct), w))
        return false;
    if (!charged && pct < 0 && !last.empty()) {
        if (s.kind == UnitKind::A30Download) {
            io_.log.line("a30 battery: the last reading on record is " + last + " %, under " +
                         std::to_string(kBatteryMin) + " %");
            w = told(Outcome::Stopped, "battery", kA30Charge, state_name());
            return false;
        }
        show(Gate::Battery, {std::to_string(kBatteryMin), last});
        w = again(kChargeMs);
        return false;
    }
    if (!charged && pct < 0) {
        if (!io_.ui.ask(Ask::Battery,
                        fill(a30_tie_.cut ? kA30BatteryDark : kA30BatteryAsk, {std::to_string(kBatteryMin)}))) {
            w = told(Outcome::Stopped, "battery", kA30Charge, state_name());
            return false;
        }
        if (!j_.add("asked", "battery")) {
            w = journal_failed();
            return false;
        }
    }
    if (install && !finish && !own_read_ && !a30_erase_ && !a30_erase(kA30EraseAsk, w))
        return false;
    a30_ready_ = true;
    return true;
}

bool Flow::a30_erase(const char* text, Step& w)
{
    if (!io_.ui.ask(Ask::EraseFirst, text)) {
        w = cancelled();
        return false;
    }
    if (!j_.add("asked", "erase")) {
        w = journal_failed();
        return false;
    }
    a30_erase_ = true;
    return true;
}

int Flow::a30_battery(const Seen& s, std::string& cid)
{
    UnitKind k = s.kind;
    bool fune = k == UnitKind::A30Funeos || k == UnitKind::A40Funeos || k == UnitKind::A50Funeos;
    if (!fune || !s.dev.iface(0xff, 0x42, 0x01)) {
        std::string line =
            std::string("a30 battery not read: ") +
            (fune ? "funeOS with USB debugging off" : k == UnitKind::None ? "no player" : unit_kind_name(k));
        if (line != a30_battery_said_)
            io_.log.line(line);
        a30_battery_said_ = line;
        return -1;
    }
    Adb a(usb_, io_.clock, io_.log);
    std::string out, got;
    int rc = -1;
    bool up = a.open(s.dev) == UsbError::Ok && a.connect(nullptr, kAdbOpenMs) == AdbState::Connected;
    std::string cmd = std::string("cat ") + kA30Capacity + "; cat " + kA30EmmcCid + " 2>/dev/null || echo unread";
    bool ran = up && sh(a, cmd, out, rc) && rc == 0;
    std::string why = up ? "exit " + std::to_string(rc) : "no USB debugging session (" + a.error() + ")";
    a.close();
    std::vector<std::string> lines = lines_of(out);
    got = lines.empty() ? "" : trimmed(lines[0]);
    cid = lines.size() > 1 ? lower(trimmed(lines[1])) : "unread";
    if (cid.empty() || cid.find(' ') != std::string::npos)
        cid = "unread";
    int pct = ran ? battery_level(got) : -1;
    io_.log.line(std::string("a30 battery ") + kA30Capacity + ": " + (ran ? got : why) + ", " + kA30EmmcCid + ": " +
                 cid + (pct < 0 ? "; no level read" : ""));
    a30_battery_said_.clear();
    return pct;
}

Flow::Step Flow::a30_boot(const Seen& s)
{
    std::string why;
    const ModelTable& t = model_table(why);
    const SizeClass* c = t.size_class(a30_class_);
    uint64_t low = c ? c->sectors : UINT64_MAX, bound = kReactMs + kBootS2Ms;
    for (const SizeClass& x : t.classes)
        low = std::min(low, x.sectors);
    if ((c || a30_span_) && j_.flow() == "a30-install" && !j_.has("set_up"))
        bound += kFormatS2Ms * (a30_span_ ? a30_span_ / kSector : c->sectors) / low;
    bool sony = j_.flow() == "a30-restore", mine = false;
    bool earlier = sony && j_.get("rehash") == "ok earlier";
    if (const UptBoard* set = sony_board(a30_set_)) {
        UnitKind own = sony_unit(*set, sony);
        bool mode = !sony && std::find(a30_modes_.begin(), a30_modes_.end(), own) != a30_modes_.end();
        mine = s.kind == own || mode || (sony && set != &kA30Board && s.kind == UnitKind::A30Sony &&
                                         s.dev.pid != kA30SonyPid);
    }
    std::string v = j_.get("release");
    v = journal_shown(v.substr(std::min(v.size(), v.find(' ') + 1)));
    if (mine) {
        a30_boot_at_ = 0;
        if (!j_.add("seen", sony ? "sony" : "funeos"))
            return journal_failed();
        if (!sony && j_.has("over"))
            return done("done", fill(kA30StartedVersion, {v}) + a30_note_words(j_));
        return done("done", sony ? fill(earlier ? kA30StartedEarlier : kA30StartedSony, {a30_dir_}) + a30_after_
                                 : std::string(kA30StartedFuneos) + a30_note_words(j_));
    }
    if (io_.clock.now_ms() + 1 - a30_boot_at_ >= bound) {
        a30_boot_at_ = 0;
        bool update = j_.flow() == "a30-update" || j_.has("set_up");
        io_.log.line(sony     ? "a30 no firmware of Sony's seen on USB in the wait after the restore"
                     : update ? "a30 no funeOS seen on USB in the wait after the update"
                              : "a30 no funeOS seen on USB in the wait after the install");
        if (sony)
            return done("done", fill(earlier ? kA30EarlierOnPlayer : kA30SonyOnPlayer, {a30_dir_}) + a30_after_);
        return done("done", fill(update ? kA30OnPlayer : kA30OnPlayerFirst, {v}) + a30_note_words(j_));
    }
    wait_line(s.kind == UnitKind::A30Download ? kA30BootDownload : a30_done_.text);
    return again();
}

bool Flow::a30_enter(const Seen& s, Mtk& m, Step& w)
{
    bool listed = bus_download_;
    w = again(kEntryMs);
    auto entry = [&] {
        if (a30_need_ == UsbError::Ok)
            show(Gate::A30Entry);
        else if (gate_ != Gate::Udev && gate_ != Gate::Busy && gate_ != Gate::Driver)
            open_failed(a30_need_, a30_need_dev_);
    };
    auto need = [&](UsbError u) {
        if (a30_need_ == u)
            return;
        a30_need_ = u;
        open_failed(u, a30_need_dev_);
    };
    auto seen = [&] { return a30_access_at_ ? UsbError::Access : UsbError::NoDriver; };
    if (s.kind != UnitKind::A30Download || !a30_armed_) {
        a30_armed_ = !listed;
        a30_mtk_ = a30_mtk_ && listed;
        if (a30_access_at_ || a30_driver_at_)
            need(seen());
        if (a30_mtk_)
            present(Gate::A30Entry, kA30OtherDevice);
        else
            entry();
        return false;
    }
    MtkError e = m.open(s.dev);
    if (e.ok()) {
        opened();
        a30_need_ = UsbError::Ok;
        a30_access_at_ = a30_driver_at_ = 0;
        e = m.load_da();
    }
    if (e.ok())
        return true;
    bool got_id = !m.id().empty();
    uint64_t t = io_.clock.now_ms() + 1;
    m.close();
    if (!got_id && (e.usb == UsbError::Access || e.usb == UsbError::NoDriver)) {
        bool access = e.usb == UsbError::Access;
        uint64_t& at = access ? a30_access_at_ : a30_driver_at_;
        at = at ? at : t;
        a30_need_dev_ = s.dev;
        if (t - at >= (access ? kAccessMs : kDriverW1Ms))
            need(e.usb);
        entry();
        return false;
    }
    if (!got_id && e.usb == UsbError::NotFound && (a30_access_at_ || a30_driver_at_ || a30_need_ != UsbError::Ok)) {
        need(a30_need_ != UsbError::Ok ? a30_need_ : seen());
        return false;
    }
    if (!got_id) {
        w = open_failed(e.usb, s.dev, e.step);
        return false;
    }
    a30_armed_ = false;
    if (e.status == MtkStatus::Chip) {
        a30_mtk_ = true;
        present(Gate::A30Entry, kA30OtherDevice);
        return false;
    }
    const char* none = a30_tie_.no_band ? kA30NoSessionCutNoBand : kA30NoSessionCut;
    w = told(Outcome::Stopped, "no_session", fill(a30_tie_.cut ? none : kA30NoSession, {mtk_error_text(e)}),
             state_name());
    return false;
}

Flow::Step Flow::a30_step(const Seen& s)
{
    if (a30_boot_at_)
        return a30_boot(s);
    Step w;
    bool asked = kind_.empty() || !a30_ready_ || (io_.mtk_inf && a30_inf_.empty());
    if (kind_.empty() && !a30_open(s, w))
        return w;
    if (!a30_ready_ && !a30_pre(s, w))
        return w;
    if (!a30_own(s, w))
        return w;
    Mtk m(usb_, io_.clock, io_.log);
    if (!a30_driver(w))
        return w;
    if (asked)
        return again(kEntryMs);
    if (!a30_enter(s, m, w))
        return w;
    std::string why, cid = a30_cid(m.emmc().cid, why), key;
    io_.log.add_key(cid);
    if (!cid.empty() && memcmp(m.emmc().cid, m.emmc().result_ids, kCidLen) != 0) {
        cid.clear();
        why = kA30CidTwice;
    }
    if (cid.empty())
        io_.log.line("a30 emmc cid " + hex(m.emmc().cid, kCidLen) + ", sync emmc cid " +
                     hex(m.emmc().result_ids, sizeof m.emmc().result_ids));
    bool begun = !cid.empty() && a30_expect(cid, w) && a30_level_tie(cid, w) && a30_name(m, cid, key, w) &&
                 bind(key, w) && a30_folder(w) && begin(s, "", w);
    bool ran = begun && j_.add("run", run_id_ + " " + unix_text());
    if (ran) {
        note(kA30LetGo);
        a30_let_go_ = true;
        w = a30_session(m);
    }
    bool cut = w.res.code == "lost", ended = !cut && m.finish().ok();
    if (ended)
        lost_at_ = usb_.lost;
    if (ended && bound_ && j_.has("done"))
        j_.add("reboot");
    m.close();
    a30_conf_.clear();
    a30_conf_why_.clear();
    if (cid.empty())
        w = told(Outcome::Stopped, "cid", why, state_name());
    else if (begun && !ran)
        w = journal_failed();
    if (!ran && !cut && w.kind == 2)
        w.res.text = std::string(kA30LetGoStop) + " " + w.res.text;
    bool finished = w.kind == 2 && w.res.outcome == Outcome::Done && j_.has("done");
    bool boot = ended && finished &&
                !(kind_ == "a30-restore" && (a30_from_ == "kas" || a30_from_.compare(0, 7, "conf_bk") == 0));
    bool half = a30_start_ || a30_state() == kA30StateCut || (!bound_ && a30_tie_.cut);
    const std::string& code = w.res.code;
    bool usable = w.res.outcome == Outcome::Done || w.res.outcome == Outcome::Cancelled || code == "cid" ||
                  code == "funeos_backup" || code == "newer" || code == "older" || code == "contents" ||
                  code == "other_set" ||
                  (code == "model" && (w.res.text.find(kA30NotModel) != std::string::npos ||
                                       w.res.text.find(kA30NotLayout) != std::string::npos ||
                                       w.res.text.find(kA30NoBandRestore) != std::string::npos ||
                                       w.res.text.find(kA30SeriesUnknown) != std::string::npos));
    if (!ended && !cut && !lost() && w.kind == 2)
        w.res.text = finished ? std::string(kA30NoEnd) + " " + w.res.text
                              : w.res.text + " " + (half ? kA30NoEndCut : kA30NoEnd);
    else if (ended && w.kind == 2 && !finished)
        w.res.text += std::string(" ") + (half ? kA30OffCut : usable ? kA30Off : kA30TurningOff);
    if (a30_start_ && w.kind == 2 && !finished && !cut && !flow_wrote() &&
        w.res.text.find("Run the installer again") == std::string::npos)
        w.res.text += " " + fill(kA30HungNext, {io_.ui.install_funeos()});
    if (!boot)
        return w;
    a30_let_go_off();
    w.res.text += std::string(" ") + kA30CableIn;
    a30_done_ = w.res;
    a30_boot_at_ = io_.clock.now_ms() + 1;
    wait_line(w.res.text);
    return again();
}

bool Flow::a30_expect(const std::string& cid, Step& w)
{
    std::string e = lower(j_.get("expect"));
    if (e.empty() || e == cid || key_cid(e) == cid)
        return true;
    io_.log.line("the player in download mode is not the one this run expects");
    bool known = false;
    for (const A30Known& k : a30_known_)
        known = known || key_cid(k.key) == cid;
    for (const UptBoard* b : kSonyBoards)
        known = known || file_exists(default_folder(b->board + ("-" + cid)));
    known = known || file_exists(default_folder(kA345Prefix + cid));
    if (kind_ == "a30-restore" && !known) {
        io_.log.line("this computer holds no record of the player in download mode");
        w = told(Outcome::Stopped, "no_set", fill(kA30NoBackupHere, {upper_first(io_.ui.set_folder())}),
                 state_name());
        return false;
    }
    w = told(Outcome::Stopped, "other_unit", kA30OtherUnit, state_name());
    return false;
}

bool Flow::a30_level_tie(const std::string& cid, Step& w)
{
    std::istringstream line(j_.get("battery"));
    std::string pct, at, read;
    line >> pct >> at >> read;
    if (asked(j_, "battery") || pct.empty() || read == cid)
        return true;
    io_.log.line("a30 battery: the level read came from the player with eMMC CID " + (read.empty() ? "unread" : read) +
                 ", not this one; the battery is asked");
    if (!io_.ui.ask(Ask::Battery, fill(kA30BatteryAsk, {std::to_string(kBatteryMin)}))) {
        w = told(Outcome::Stopped, "battery", kA30Charge, state_name());
        return false;
    }
    if (!j_.add("asked", "battery")) {
        w = journal_failed();
        return false;
    }
    return true;
}

bool Flow::a30_name(Mtk& m, const std::string& cid, std::string& key, Step& w)
{
    key.clear();
    Journal j;
    std::string bad, path = path_join(io_.folder, kJournalFile);
    if (!io_.folder.empty() && !other_set_ && file_exists(path) && j.open(path, bad, false) &&
        key_cid(j.kept("unit")) == cid)
        key = j.kept("unit");
    if (key.empty() && key_cid(a30_tie_.key) == cid &&
        file_exists(path_join(unit_dir(io_.data, a30_tie_.key), kJournalFile)))
        key = a30_tie_.key;
    std::vector<std::string> names;
    for (const UptBoard* b : kSonyBoards)
        names.push_back(b->board + ("-" + cid));
    names.push_back(kA345Prefix + cid);
    for (const std::string& n : names)
        if (key.empty() && file_exists(path_join(unit_dir(io_.data, n), kJournalFile)))
            key = n;
    for (const std::string& n : names)
        if (key.empty() && file_exists(default_folder(n)))
            key = n;
    if (!key.empty()) {
        io_.log.add_key(key);
        io_.log.line("a30 the record of this player is " + key);
        return true;
    }
    if (!a30_guard(m, w, true))
        return false;
    key = (a30_from_ == "the first set" ? std::string(kA345Prefix) : a30_set_ + "-") + cid;
    io_.log.add_key(key);
    io_.log.line("a30 no record of this player on this computer; its new record is " + key);
    return true;
}

bool Flow::a30_folder(Step& w)
{
    std::string base = base_folder();
    std::string bad;
    if (!holds_other(base, key_, &bad))
        return true;
    w = told(Outcome::Stopped, "folder", refusal(base, flow_wrote() ? kFolderOther : kA30OtherFolder, "", bad),
             state_name());
    return false;
}

Flow::Step Flow::a30_session(Mtk& m)
{
    char chip[48];
    snprintf(chip, sizeof chip, "0x%04x 0x%04x 0x%04x", m.chip().hw_code, m.chip().hw_version, m.chip().sw_version);
    a30_chip_ = chip;
    a30_set_.clear();
    a30_from_.clear();
    a30_class_.clear();
    a30_span_ = 0;
    a30_head_.clear();
    if (!j_.add("chip", a30_chip_))
        return journal_failed();
    a30_cleanup();
    std::string unit = path_join(folder_, "unit.txt");
    bool denied = false;
    auto unsaved = [&] {
        std::string other = io_.ui.other_folder(true);
        bool wrote = flow_wrote();
        return told(Outcome::Stopped, "folder",
                    denied ? fill(wrote ? kFolderSaveDenied : kA30SaveDenied, {unit, upper_first(other)})
                           : fill(wrote ? kFolderSaveFailed : kA30SaveFailed, {unit, other}),
                    state_name());
    };
    auto saved = [&] {
        if (a30_unit(&denied))
            return true;
        io_.log.line("cannot write " + unit + (denied ? " (owner only refused)" : ""));
        return kind_ == "a30-restore";
    };
    if (!saved())
        return unsaved();
    Step w;
    if (!a30_guard(m, w))
        return w;
    if (!saved())
        return unsaved();
    if (kind_ == "a30-resume")
        return a30_resume(m);
    if (kind_ == "a30-restore")
        return a30_restore(m);
    bool install = kind_ == "a30-install", update = kind_ == "a30-update";
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    const A30Release* r = a30_release(a30_set_);
    std::vector<HeadRow> rel;
    if (r && (install || update)) {
        why = release_heads(*r, set, rel);
        if (!why.empty())
            return told(Outcome::Failed, "release", fill(kA30ReleaseBad, {r->upt, "heads: " + why, rerun_word()}),
                        state_name());
    }
    std::vector<std::string> parts = save_parts(set, update);
    uint64_t need = save_need(set, parts);
    bool read = false;
    if (!space_gate(need, read, why))
        return told(Outcome::Stopped, "folder",
                    read ? why : fill(kA30RoomFirst, {folder_, why, upper_first(io_.ui.other_folder(true))}),
                    state_name());
    std::string sub = utc_stamp(io_.clock.unix_s()), dir = path_join(folder_, sub);
    if (file_exists(dir))
        return told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {dir, io_.ui.other_folder(true)}), state_name());
    Sums sums;
    if (!a30_save(m, dir, parts, update ? "before.sha256" : "backup.sha256", sums, w))
        return w;
    std::string prior, list;
    for (const auto& l : j_.lines())
        if (l.first == "stock" || l.first == "backup")
            prior = l.second.substr(std::min(l.second.size(), l.second.find(' ') + 1));
    if (!update && stamp_form(prior) && read_file(path_join(path_join(folder_, prior), "backup.sha256"), list))
        for (const auto& x : sums)
            if (("\n" + list).find("\n" + x.second + " " + x.first + ".img\n") == std::string::npos)
                io_.log.line("a30 " + x.first + " differs from the set " + prior);
    Sums seen;
    const HeadRow* sony = heads_row(set.heads, "sony", set, dir, sums, seen);
    const HeadRow* fune = sony ? nullptr : heads_row(rel, "funeos", set, dir, sums, seen);
    std::string cm4 = install ? cm4_unproven(set, dir, sums, seen, io_.log) : "";
    auto left = [&](Step s) {
        if (update && s.kind == 2 && s.res.outcome != Outcome::Done && s.res.code != "rehash" && !flow_wrote() &&
            !j_.broken())
            drop_before(a30_sets(), sub);
        return s;
    };
    if (!j_.add("heads", sony ? sony->row : fune ? fune->row : "unknown"))
        return left(journal_failed());
    if (!(update ? fune : sony)) {
        std::string got;
        for (const char* p : kWriteOrder)
            got += std::string(got.empty() ? "" : ", ") + p + " " + std::to_string(set.row(p)->size) + " " +
                   sum_of(sums, p);
        for (const auto& x : seen)
            got += ", " + x.first + " " + (x.second.empty() ? "unread" : x.second);
        io_.log.line("a30 heads match no row: " + got);
    }
    if (update) {
        if (!j_.add("before", "saved " + sub))
            return left(journal_failed());
        std::string over = !fune ? "unlisted" : fune->seq == r->seq ? "same" : fune->seq > r->seq ? "newer" : "";
        if (over == "newer" && !may_go_older(fune->seq, *r))
            return left(stop("older", fill(kUpOlderPlain, {seq_words(fune->seq), r->version})));
        if (!over.empty()) {
            io_.log.line(!fune            ? "a30 " + r->version + " over a funeOS no row lists"
                                          : "a30 reinstall of " + r->version + " over funeos " + fune->row);
            if (!j_.add("over", over))
                return left(journal_failed());
        }
        A30Stage st;
        if (!a30_stage(st, sub, "before.sha256", w))
            return left(w);
        return left(
            a30_forward(m, st, std::vector<std::string>(std::begin(kWriteOrder), std::end(kWriteOrder)), false));
    }
    bool ours = fune || a30_fune_;
    std::string kept = ours ? "" : a30_kept(sums);
    if (!kept.empty() && !drop_set(dir))
        io_.log.line("the new set " + dir + " stays beside the kept " + kept);
    if (!j_.add(ours ? "backup" : "stock", (kept.empty() ? "saved " + sub : "kept " + kept)))
        return journal_failed();
    if (!a30_unit())
        io_.log.line("cannot write " + unit);
    std::string held = kept.empty() ? dir : path_join(folder_, kept);
    if (kind_ == "a30-backup") {
        if (!j_.add("stop", "backup_only"))
            return journal_failed();
        return done("backup_only", fill(kept.empty() ? kA30BackupDone : kA30BackupKept, {held}));
    }
    if (!cm4.empty() && !j_.add("cm4", cm4))
        return journal_failed();
    A30Stage st;
    if (!a30_stage(st, kept.empty() ? sub : kept, "backup.sha256", w))
        return w;
    return a30_forward(m, st, std::vector<std::string>(std::begin(kWriteOrder), std::end(kWriteOrder)), true);
}

bool Flow::a30_guard(Mtk& m, Step& w, bool check)
{
    std::string why;
    const ModelTable& t = model_table(why);
    if (!why.empty()) {
        w = fail(fill(kA30Table, {why}));
        return false;
    }
    const MtkEmmc& em = m.emmc();
    io_.log.say("a30 emmc status %08x, user area %llu, emmc cid %s, sync emmc cid %s, firmware %s", em.status,
                (unsigned long long)em.ua_size, hex(em.cid, sizeof em.cid).c_str(),
                hex(em.result_ids, sizeof em.result_ids).c_str(), hex(em.fw_version, sizeof em.fw_version).c_str());
    std::vector<std::pair<const NvpNode*, std::vector<uint8_t>>> nodes;
    std::string tag = want_ == "a30-check" ? "a30check " : "a30 series read ";
    bool puts = want_ == "install", reads = want_ == "logs" || kind_ == "a30-backup", said = false;
    auto shown = [&] {
        said = true;
        for (const auto& n : nodes)
            if (std::string(n.first->name) != kNvpSer.name && std::string(n.first->name) != kNvpKas.name)
                io_.log.line(std::string("a30 nvp ") + n.first->name + " " + hex(n.second.data(), n.second.size()));
    };
    auto refuse = [&](const std::string& key, const std::vector<std::string>& values, const std::string& text,
                      const char* code = "model") {
        shown();
        for (const std::string& v : values)
            if (check)
                io_.log.line(tag + key + " " + v);
            else
                j_.add(key, v);
        w = told(Outcome::Stopped, code, text, state_name());
        return false;
    };
    std::vector<uint8_t> head;
    if (!a30_read(m, 0, kChainBytes, "partition table", head, w))
        return false;
    Chain c = chain_read(head);
    io_.log.line(sector_line(head, 0));
    for (uint64_t at : c.ebrs)
        io_.log.line(sector_line(head, at));
    if (!c.bad.empty()) {
        if (c.bad_at && std::find(c.ebrs.begin(), c.ebrs.end(), c.bad_at) == c.ebrs.end())
            io_.log.line(sector_line(head, c.bad_at));
        io_.log.line("a30 chain: " + c.bad);
    }
    std::vector<const ModelSet*> matched;
    std::vector<std::string> differ;
    for (const ModelSet& s : t.sets) {
        std::string d = layout_differ(s, c);
        differ.push_back("differ " + s.name + " " + d);
        if (d.empty())
            matched.push_back(&s);
    }
    if (matched.empty())
        return refuse("layout", differ, flow_wrote() ? kA30NotLayoutWrote : kA30NotLayout);
    auto band = std::find_if(t.classes.begin(), t.classes.end(),
                             [&](const SizeClass& x) { return em.ua_size >= x.lo && em.ua_size < x.hi; });
    bool banded = band != t.classes.end();
    bool writes_funeos = kind_ == "a30-install" || kind_ == "a30-update" || kind_ == "a30-resume";
    if (!banded && !reads && !writes_funeos)
        return refuse("model", {"differ user_area"},
                      kind_ == "a30-restore" ? kA30NoBandRestore
                      : flow_wrote()         ? kA30NotLayoutWrote
                                             : kA30NotLayout);
    if (!banded)
        io_.log.line(tag + "model differ user_area");
    std::vector<uint8_t> boot;
    if (!a30_read(m, matched[0]->row("misc")->start, kSector, "misc", boot, w))
        return false;
    a30_start_ = boot[0] != 0 || j_.get("misc") == "hung";
    if (boot[0] != 0)
        io_.log.line("a30 misc: a start command is set, an update of the player's own did not end");
    const LayoutRow& nvp = *matched[0]->row("nvp");
    std::vector<uint8_t> tab;
    if (!a30_read(m, nvp.start + kNvpTable, kNvpTable, "nvp", tab, w))
        return false;
    for (const NvpNode& n : kNodes) {
        uint64_t off = 0;
        NvpAt at = nvp_at(tab.data(), nvp.size, n, off);
        std::vector<uint8_t> bytes(n.size, 0xff);
        if (at == NvpAt::Bad)
            io_.log.line(std::string("a30 nvp ") + n.name + " out of range");
        if (at == NvpAt::At && !a30_read(m, nvp.start + off, kSector, "nvp", bytes, w))
            return false;
        bytes.resize(n.size);
        nodes.push_back({&n, bytes});
    }
    std::vector<A30SetKey> keys;
    for (const ModelSet& s : t.sets)
        keys.push_back({s.name, s.kas, s.mid});
    int64_t cls = banded ? (int64_t)band->mid : -1;
    A30Series rule = a30_series(keys, cls, nodes[0].second, nodes[3].second, a30_conf_why_, a30_conf_);
    const LayoutRow* opt = matched[0]->row("option2");
    if (rule.need && !opt)
        a30_conf_why_ = "no option2 row";
    if (rule.need && opt) {
        A30Disk disk{m, opt->start, MtkError()};
        Ext4 x{a30_disk, &disk, opt->size};
        x.piece = kMtkReadPacket;
        std::string why = a30_conf_read(x, nvp.size, a30_conf_);
        if (x.cut)
            io_.log.line("a30 option2: " + ext_cut(x));
        if (!why.empty() && !disk.err.ok()) {
            w = a30_read_failed(disk.err, "option2", "storage");
            return false;
        }
        a30_conf_why_ = why;
    }
    if (rule.need)
        rule = a30_series(keys, cls, nodes[0].second, nodes[3].second, a30_conf_why_, a30_conf_);
    std::vector<std::pair<std::string, std::string>> noted;
    if (rule.set.empty()) {
        io_.log.line(std::string(rule.from == "conf_bk" ? "a30 conf_bk " : "a30 series ") + rule.why);
        std::vector<std::string> may = rule.named;
        for (const ModelSet& s : t.sets)
            if (rule.named.empty())
                may.push_back(s.name);
        std::string mine = puts || want_ == "logs" ? pick_ : key_.substr(0, key_.find('-'));
        bool take = (puts || reads) && std::find(may.begin(), may.end(), mine) != may.end();
        if (!take && !reads)
            return refuse("model", rule.values, kA30SeriesUnknown);
        shown();
        for (const std::string& v : rule.values)
            io_.log.line(tag + "model " + v);
        auto fits = std::find_if(may.begin(), may.end(), [&](const std::string& n) {
            return std::any_of(matched.begin(), matched.end(), [&](const ModelSet* x) { return x->name == n; });
        });
        rule.set = take ? mine : fits != may.end() ? *fits : may[0];
        rule.from = !take ? "the first set" : reads && want_ != "logs" ? "the record" : "the pick";
        if (puts && sony_board(rule.set))
            noted.push_back({"picked", sony_board(rule.set)->label});
    }
    if (rule.band) {
        uint8_t got[] = {rule.byte, (uint8_t)band->mid};
        shown();
        io_.log.line("a30 mid " + rule.set + " class byte " + hex(got, 1) + ", the user area's class " + band->name +
                     " byte " + hex(got + 1, 1));
        if (puts)
            noted.push_back({"mid_off", band->name});
    }
    auto own = std::find_if(t.sets.begin(), t.sets.end(), [&](const ModelSet& x) { return x.name == rule.set; });
    io_.log.line("a30 series " + own->name + " from " + rule.from);
    std::string want = j_.get("series");
    auto rec = std::find_if(t.sets.begin(), t.sets.end(), [&](const ModelSet& x) { return x.name == want; });
    if (!check && kind_ == "a30-restore" && rec != t.sets.end() && rec != own) {
        io_.log.line("a30 series read " + own->name + ", the record's " + want + "; the restore uses " + want);
        own = rec;
    }
    if (!sony_board(own->name) && !reads)
        return refuse("model", {"differ series " + own->name}, kA30NotModel);
    if (!sony_board(own->name))
        io_.log.line(tag + "model differ series " + own->name);
    size_t at = (size_t)(own - t.sets.begin());
    if (std::find(matched.begin(), matched.end(), &*own) == matched.end())
        return refuse("layout", {differ[at]}, flow_wrote() ? kA30NotLayoutWrote : kA30NotLayout);
    const LayoutRow* mine = own->row("nvp");
    if (mine->start != nvp.start || mine->size != nvp.size)
        return refuse("model", {"differ nvp"}, flow_wrote() ? kA30NotLayoutWrote : kA30NotLayout);
    const LayoutRow& contents =
        *std::find_if(own->layout.begin(), own->layout.end(), [](const LayoutRow& x) { return !x.sized; });
    auto p29 = std::find_if(c.entries.begin(), c.entries.end(), [&](const Entry& x) { return x.pn == contents.pn; });
    uint64_t span = 0;
    if (p29 != c.entries.end())
        span = p29->start + p29->size <= em.ua_size ? p29->size
                                                    : em.ua_size - std::min(em.ua_size, p29->start + kP29Reserve);
    uint64_t fat = banded ? band->sectors * kSector : 0;
    bool small = span < fat;
    if (small) {
        io_.log.line("a30 contents room " + std::to_string(span) + " under the class's FAT32 of " +
                     std::to_string(fat) + ", which a restore of Sony's firmware writes");
        if (!puts && !reads)
            return refuse("layout", {"small " + own->name + " contents"}, fill(kA30SmallContents, {band->name}),
                          "contents");
    }
    if (!banded && puts && span < kBlank) {
        io_.log.line("a30 contents room " + std::to_string(span) + " under the " + std::to_string(kBlank) +
                     " bytes the install blanks");
        return refuse("layout", {"small " + own->name + " contents"}, kA30NoRoom, "contents");
    }
    auto fpi = [&] {
        if (said)
            return;
        io_.log.line(std::string("a30 nvp ") + nodes[2].first->name + " " +
                     hex(nodes[2].second.data(), nodes[2].second.size()));
    };
    if (check) {
        fpi();
        a30_set_ = own->name;
        a30_from_ = rule.from;
        a30_class_ = banded ? band->name : "";
        a30_span_ = span;
        a30_head_ = std::move(head);
        io_.log.line(tag + "layout ok " + a30_set_ + ", model ok " + a30_set_ + " " + a30_class_);
        if (!pick_.empty() && pick_ != own->name)
            io_.log.line(tag + "picked " + pick_ + ", the player reads as " + own->name);
        return true;
    }
    std::istringstream line(j_.get("release"));
    std::string sha, version;
    line >> sha >> version;
    if (want_ == "install" && !pick_.empty() && pick_ != own->name)
        return refuse("model", {"differ series " + own->name}, a30_other_series(own->name), "series");
    if (!want.empty() && want != own->name)
        return refuse("model", {"differ series " + own->name},
                      kind_ == "a30-resume" ? a30_cut_words(version, sony_file_words(want), !banded)
                                            : std::string(kA30OtherModel));
    fpi();
    const A30Release* r = a30_release(own->name);
    std::string file = sony_file_words(own->name);
    bool needs = kind_ == "a30-install" || kind_ == "a30-update" || kind_ == "a30-resume";
    if (kind_ == "a30-resume" && (!r || r->sha_hex != sha) && !a30_kept(own->name, sha)) {
        w = told(Outcome::Stopped, "other_release", a30_cut_words(version, file, !banded), state_name());
        return false;
    }
    r = a30_release(own->name);
    if (needs && !r) {
        w = told(Outcome::Stopped, "release", fill(kA30NoRelease, {file, io_.ui.release_folder()}), state_name());
        return false;
    }
    std::string digits = ser_digits(rule.ser.empty() ? nodes[1].second : rule.ser);
    a30_set_ = own->name;
    a30_from_ = rule.from;
    a30_class_ = banded ? band->name : "";
    a30_span_ = span;
    a30_head_ = std::move(head);
    if ((kind_ == "a30-install" || kind_ == "a30-backup") && !a30_kind(m, w))
        return false;
    if (small && (kind_ == "a30-install" || kind_ == "a30-update"))
        noted.push_back({"small", a30_class_});
    if (!banded && (kind_ == "a30-install" || kind_ == "a30-update"))
        noted.push_back({"no_band", "none"});
    bool ok = j_.add("layout", "ok " + a30_set_) &&
              j_.add("model", "ok " + a30_set_ + (a30_class_.empty() ? "" : " " + a30_class_)) &&
              (j_.has("series") || a30_from_ == "the first set" || j_.add("series", a30_set_)) &&
              j_.add("nvp_serial", digits.empty() ? "unread" : digits) &&
              ((kind_ != "a30-install" && kind_ != "a30-update") || j_.has("release") ||
               j_.add("release", r->sha_hex + " " + r->version));
    for (const auto& n : noted)
        ok = ok && j_.add(n.first, n.second);
    if (!ok)
        w = journal_failed();
    return ok;
}

bool Flow::a30_ext4(Mtk& m, uint64_t at, bool& ext, Step& w)
{
    A30Disk disk{m, at, MtkError()};
    std::vector<uint8_t> sb;
    ext = a30_disk(&disk, 1024, 1024, sb) && !ext4_uuid(sb.data()).empty();
    if (disk.err.ok())
        return true;
    w = a30_read_failed(disk.err, kContents, "internal storage");
    return false;
}

bool Flow::a30_kind(Mtk& m, Step& w)
{
    std::string why, last;
    const ModelSet& set = *model_table(why).set(a30_set_);
    std::vector<HeadRow> rows = set.heads, rel;
    const A30Release* r = a30_release(a30_set_);
    if (r && release_heads(*r, set, rel).empty())
        rows.insert(rows.end(), rel.begin(), rel.end());
    A30Stage st;
    Sums reads;
    st.words = kA30Reading;
    for (const char* p : kTwice)
        st.total += set.row(p)->size;
    for (const char* p : kTwice) {
        std::vector<uint64_t> at;
        for (const HeadRow& h : rows)
            if (h.part == p)
                at.push_back(h.length);
        if (!a30_sums(m, st, p, at, reads, w))
            return false;
    }
    bool held = false;
    for (const auto& l : j_.lines()) {
        if (l.first == "flow")
            last = head_word(l.second);
        if (l.first == "done")
            held = last == "a30-install" || last == "a30-update";
    }
    const HeadRow* sony = read_row(rows, "sony", reads, 3);
    const HeadRow* fune = sony ? nullptr : read_row(rows, "funeos", reads, 3);
    bool ext = false;
    a30_fune_ = false;
    const SizeClass* cls = model_table(why).size_class(a30_class_);
    if (fune && cls && kind_ == "a30-install") {
        std::vector<uint8_t> b;
        if (!a30_read(m, set.row(kContents)->start, 2048, kContents, b, w))
            return false;
        a30_fune_ = fat32_kept(b, cls->sectors) && ext4_uuid(b.data() + 1024).empty();
    }
    if (!sony && !fune && !held && !a30_ext4(m, set.row(kContents)->start, ext, w))
        return false;
    io_.log.line("a30 bootimg, tee1 and tee2 read as " +
                 (sony ? "Sony's " + sony->row : fune ? "funeOS " + fune->row : std::string("no known row")) +
                 (held ? "; this player's journal last finished a write of funeOS" : "") +
                 (ext ? "; its internal storage holds ext4, funeOS's" : "") +
                 (a30_fune_ ? "; its internal storage holds Sony's FAT32, so this is a first install" : ""));
    if (sony || a30_fune_ || (!fune && !held && !ext))
        return kind_ != "a30-install" || (a30_erase_ && sony) || a30_erase(kA30EraseLate, w);
    if (kind_ == "a30-backup") {
        w = stop("funeos_backup", kA30BackupFuneos);
        return false;
    }
    kind_ = "a30-update";
    bool ok = j_.add("stop", "update") && j_.start(kind_, run_id_, io_.clock.unix_s()) && j_.merge(pending_) &&
              j_.add("run", run_id_ + " " + unix_text()) && j_.add("chip", a30_chip_);
    if (!ok)
        w = journal_failed();
    return ok && a30_version(m, w);
}

bool Flow::a30_version(Mtk& m, Step& w)
{
    if (a30_start_) {
        io_.log.line("a30 the funeOS version in android is not used: an update on the player did not end");
        return true;
    }
    std::string why, seq, version;
    const LayoutRow& at = *model_table(why).set(a30_set_)->row(kWindowed);
    const A30Release& r = *a30_release(a30_set_);
    A30Disk disk{m, at.start, MtkError()};
    Ext4 x{a30_disk, &disk, at.size};
    x.piece = kMtkReadPacket;
    uint64_t n = 0;
    bool read = ext_open(x, false) && ext_path(x, "/etc/funeos/seq", kVersionMax, seq) &&
                ext_path(x, "/etc/funeos/version", kVersionMax, version) && table_num(trimmed(seq), n, 10) && n &&
                n <= UINT32_MAX;
    if (!disk.err.ok()) {
        w = a30_read_failed(disk.err, kWindowed, "firmware");
        return false;
    }
    if (!read) {
        io_.log.line(std::string("a30 the funeOS version in android did not read (") +
                     (x.why ? x.why : "no version in /etc/funeos/seq") + ")");
        return true;
    }
    FuneosRead f;
    f.seq = (uint32_t)n;
    f.version = journal_shown(head_word(trimmed(version)));
    f.read = true;
    if (funeos_against(f, r.seq) == Against::Newer)
        own_read_ = false;
    if (own_version(f, r, kUpAgainDark, false, w))
        return true;
    if (w.res.code == "older")
        w.res.text += " " + fill(kA30NewerAgain, {f.version.empty() ? seq_words(f.seq) : f.version});
    if (!io_.ui.cancelled() && !lost() && !j_.add("stop", w.res.code))
        w = journal_failed();
    return false;
}

bool Flow::a30_read(Mtk& m, uint64_t at, uint64_t n, const std::string& what, std::vector<uint8_t>& out, Step& w)
{
    out.clear();
    MtkError e = m.read(at, n, [&](const uint8_t* p, size_t k) {
        out.insert(out.end(), p, p + k);
        return true;
    });
    if (e.ok())
        return true;
    w = a30_read_failed(e, what, "storage");
    return false;
}

Flow::Step Flow::a30_read_failed(const MtkError& e, const std::string& what, const std::string& area,
                                 const std::string& dir)
{
    io_.log.line("a30 read " + what + ": " + mtk_error_text(e));
    if (mtk_cut(e) || lost())
        return reconnect();
    if (!dir.empty() && !drop_set(dir))
        io_.log.line("the unsaved set " + dir + " stays for the next run");
    const char* words = kind_ == "a30-restore" ? kA30RestoreRead
                        : !flow_wrote()        ? kA30ReadFailed
                        : a30_no_band_journal() ? kA30ReadCutNoBand
                                               : kA30ReadCut;
    return told(Outcome::Stopped, "read",
                fill(words, {area, mtk_error_text(e), upper_first(io_.ui.restore_sony(true))}), state_name());
}

bool Flow::a30_save(Mtk& m, const std::string& dir, const std::vector<std::string>& parts, const std::string& list,
                    std::vector<std::pair<std::string, std::string>>& sums, Step& w)
{
    std::string why, text, windows;
    const ModelSet& set = *model_table(why).set(a30_set_);
    uint64_t total = 0, done = 0, said = 0;
    for (const std::string& p : parts)
        total += set.row(p)->size * (listed(kTwice, p) ? 2 : 1);
    auto progress = [&](size_t n) {
        done += n;
        uint64_t t = io_.clock.now_ms() + 1;
        if (said && t - said < kProgressMs)
            return;
        said = t;
        wait_line(fill(kA30Copying, {std::to_string(done / kMb), std::to_string(total / kMb)}));
    };
    if (!make_dirs(dir, true, Found::Fresh)) {
        w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {dir, io_.ui.other_folder(true)}), state_name());
        return false;
    }
    if (!j_.add("sub", dir)) {
        drop_set(dir);
        w = journal_failed();
        return false;
    }
    progress(0);
    for (const std::string& p : parts) {
        if (io_.ui.cancelled()) {
            w = cancelled();
            return false;
        }
        const LayoutRow& r = *set.row(p);
        std::string img = path_join(dir, p + ".img"), part = img + ".part";
        Save s;
        s.windowed = p == kWindowed;
        s.f = open_owner(part);
        if (!s.f) {
            w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {img, io_.ui.other_folder(true)}), state_name());
            return false;
        }
        MtkError e = m.read(r.start, r.size, [&](const uint8_t* d, size_t n) {
            progress(n);
            return s.add(d, n);
        });
        bool flushed = flush_file(s.f) && s.ok;
        fclose(s.f);
        uint64_t have = 0;
        if (!e.ok() || !flushed || !file_size(part, have) || have != r.size || !rename_file(part, img)) {
            remove_file(part);
            w = !e.ok() && s.ok
                    ? a30_read_failed(e, p, "firmware", dir)
                    : told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {img, io_.ui.other_folder(true)}),
                           state_name());
            return false;
        }
        std::string sha = s.end();
        if (listed(kTwice, p)) {
            Save second;
            e = m.read(r.start, r.size, [&](const uint8_t* d, size_t n) {
                progress(n);
                return second.add(d, n);
            });
            if (!e.ok()) {
                w = a30_read_failed(e, p, "firmware", dir);
                return false;
            }
            if (second.end() != sha) {
                io_.log.line("a30 " + p + " read differently twice");
                if (!drop_set(dir))
                    io_.log.line("the unsaved set " + dir + " stays for the next run");
                w = told(Outcome::Stopped, "read_twice", kA30ReadTwice, state_name());
                return false;
            }
        }
        if (!j_.add("read", p + " " + std::to_string(r.size) + " " + sha)) {
            w = journal_failed();
            return false;
        }
        sums.push_back({p, sha});
        text += sha + " " + p + ".img\nbytes " + p + ".img " + std::to_string(r.size) + "\n";
        if (!s.windowed)
            continue;
        std::string path = path_join(dir, kWindows);
        uint8_t h[32];
        sig::sha256(s.rows.data(), s.rows.size(), h);
        if (!write_file(path, s.rows, true)) {
            w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {path, io_.ui.other_folder(true)}), state_name());
            return false;
        }
        windows = hex(h, sizeof h) + " " + kWindows + "\nbytes " + kWindows + " " + std::to_string(s.rows.size());
        windows += "\n";
    }
    std::string path = path_join(dir, list);
    if (!write_file(path, text + windows, true)) {
        w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {path, io_.ui.other_folder(true)}), state_name());
        return false;
    }
    return true;
}

std::string Flow::a30_kept(const std::vector<std::pair<std::string, std::string>>& sums) const
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    for (auto it = j_.lines().rbegin(); it != j_.lines().rend(); ++it) {
        std::istringstream in(it->second);
        std::string word, sub, list;
        in >> word >> sub;
        if (it->first != "stock" || (word != "saved" && word != "kept") || !stamp_form(sub) ||
            !read_file(path_join(path_join(folder_, sub), "backup.sha256"), list))
            continue;
        list = "\n" + list;
        bool same = true;
        for (const std::string& p : set.stock) {
            std::string want = sum_of(sums, p);
            same = same && !want.empty() && list.find("\n" + want + " " + p + ".img\n") != std::string::npos;
        }
        for (const std::string& p : set.stock)
            same = same && sha256_file(path_join(path_join(folder_, sub), p + ".img")) == sum_of(sums, p);
        uint64_t n = 0;
        for (const char* p : {kRecovery[0], kLogo[0]}) {
            const std::string img = std::string(p) + ".img";
            same = same && list_row(list, img, word, n) && sha256_file(path_join(path_join(folder_, sub), img)) == word;
        }
        if (same)
            return sub;
    }
    return "";
}

bool Flow::a30_unit(bool* refused)
{
    const char* const keys[] = {"chip", "cid", "series", "class", "set"};
    std::string path = path_join(folder_, "unit.txt"), old, text;
    std::string series = a30_from_ == "the first set" ? "a345" : a30_set_;
    std::vector<std::string> v = {a30_chip_, key_cid(key_), series, a30_class_, ""};
    for (const auto& l : j_.lines()) {
        std::istringstream in(l.second);
        std::string word, a, b;
        in >> word >> a >> b;
        if (l.first == "stock" && (word == "saved" || word == "kept"))
            v[4] = a;
        if (a30_set_.empty() && l.first == "model" && word == "ok") {
            v[2] = key_.rfind(kA345Prefix, 0) == 0 ? "" : a;
            v[3] = b;
        }
    }
    if (read_file(path, old)) {
        bool named = false;
        for (const std::string& l : lines_of(old)) {
            std::string k = head_word(l), val = l.size() > k.size() ? l.substr(k.size() + 1) : "";
            named = named || k == "cid";
            if (k == "cid" && val != v[1]) {
                io_.log.line(path + " names another player; it stays as it is");
                return true;
            }
            for (size_t i = 2; i < v.size(); i++)
                if (k == keys[i] && v[i].empty())
                    v[i] = val;
        }
        if (!named) {
            io_.log.line(path + " names no player; it stays as it is");
            return true;
        }
    }
    for (size_t i = 0; i < v.size(); i++)
        if (!v[i].empty())
            text += std::string(keys[i]) + " " + v[i] + "\n";
    return make_dirs(folder_, true, folder_ == default_folder(key_) ? Found::Own : Found::Keep, refused) &&
           write_file(path, text, true);
}

void Flow::a30_cleanup()
{
    std::vector<std::string> names;
    if (folder_.empty() || !list_dir(folder_, names))
        return;
    SetDrop d = a30_sets();
    for (const std::string& n : names) {
        std::string dir = path_join(folder_, n);
        bool made = false, named = false, before = false;
        for (const auto& l : j_.lines()) {
            std::string sub = d.name(l.second);
            made = made || (l.first == "sub" && l.second == dir);
            named = named || ((l.first == "stock" || l.first == "backup") && sub == n);
            before = before || (l.first == "before" && sub == n);
        }
        std::vector<std::string> files;
        if (!stamp_form(n) || named || (before && before_mine(d, n)) || is_link(dir) || !list_dir(dir, files))
            continue;
        if (!made)
            io_.log.line("the set " + dir + " stays: this player's journal did not make it");
        else if (before)
            drop_before(d, n);
        else
            io_.log.line(drop_set(dir) ? "removed the unsaved set " + dir
                                       : "the unsaved set " + dir + " stays: it holds other files");
    }
}

SetDrop Flow::a30_sets() const
{
    SetDrop d;
    d.folder = folder_;
    d.tag = "a30 ";
    d.form = stamp_form;
    d.name = [](const std::string& v) {
        std::istringstream in(v);
        std::string word, sub;
        in >> word >> sub;
        return sub;
    };
    d.drop = drop_set;
    for (const A30Known& k : a30_known(io_.data))
        d.others.push_back(k.key);
    return d;
}

std::string Flow::a30_whole(const std::string& series, const std::string& cut, bool no_band)
{
    std::istringstream line(cut);
    std::string sha, version;
    line >> sha >> version;
    if (io_.version_pick == VersionPick::Older)
        sha.clear();
    struct File {
        const A30Release* head;
        const std::string& why;
        const UptBoard& board;
        A30Release& whole;
        const A30Fetch& fetch;
    };
    File files[] = {{io_.release_sony[0], io_.sony_why[0], *kSonyBoards[0], sony_rel_[0], io_.fetch_sony[0]},
                    {io_.release_sony[1], io_.sony_why[1], *kSonyBoards[1], sony_rel_[1], io_.fetch_sony[1]},
                    {io_.release_sony[2], io_.sony_why[2], *kSonyBoards[2], sony_rel_[2], io_.fetch_sony[2]}};
    auto checking = [&](const char* file) {
        std::string text = std::string("Checking ") + file + ".";
        if (io_.release_say)
            io_.release_say(text);
        else
            wait_line(text);
    };
    std::string names, refused;
    bool any = false;
    for (File& f : files) {
        if (!sony_ships(f.board) || (!series.empty() && series != f.board.board))
            continue;
        names += (names.empty() ? "" : " or ") + std::string(f.board.file);
        if (!f.head && f.fetch) {
            checking(f.board.file);
            std::string why = f.fetch(f.board, sha_form(sha) ? sha : "", f.whole);
            if (why == kNotListed && sha_form(sha)) {
                io_.log.line("the cut flow's release " + sha + " is not on the feed; the newest " + f.board.file +
                             " is fetched");
                why = f.fetch(f.board, "", f.whole);
            }
            if (why.empty()) {
                any = true;
                version_line(f.whole.version);
                continue;
            }
            io_.log.line(why + "; the " + f.board.label + " series is off for this run");
            if (refused.empty() && (why != kNotListed || sha_form(sha)))
                refused = why == kNotListed ? a30_cut_words(version, f.board.file, no_band)
                                            : fill(kNotDownloaded, {why, io_.ui.retry(true)});
            continue;
        }
        if (!f.head) {
            if (!f.why.empty() && refused.empty())
                refused = fill(kA30ReleaseBad, {f.board.file, f.why, rerun_word()});
            continue;
        }
        checking(f.board.file);
        std::string why = release_check(f.head->dir, release_policy(), f.board, f.whole);
        if (why.empty()) {
            any = true;
            version_line(f.whole.version);
            continue;
        }
        io_.log.line(why + "; the " + f.board.label + " series is off for this run");
        if (refused.empty())
            refused = fill(kA30ReleaseBad, {f.whole.upt, why, rerun_word()});
    }
    return any ? "" : !refused.empty() ? refused : fill(kA30NoRelease, {names, io_.ui.release_folder()});
}

bool Flow::a30_kept(const std::string& series, const std::string& sha)
{
    const UptBoard* board = sony_board(series);
    if (!board || !sony_kept(io_.data, sha, *board))
        return false;
    const UptBoard& b = *board;
    wait_line(std::string("Checking ") + b.file + ".");
    A30Release got;
    std::string why = sony_check(io_.data, sha, b, got);
    if (!why.empty()) {
        io_.log.line(why + "; the cut flow's kept " + b.file + " is off");
        return false;
    }
    io_.log.line("the cut flow's kept " + std::string(b.file) + " " + sha + " checks");
    sony_rel_[sony_index(b)] = got;
    return true;
}

std::string Flow::a30_cut_words(const std::string& version, const std::string& file, bool no_band) const
{
    return fill(no_band ? kA30CutReleaseNoBand : kA30CutRelease,
                {journal_shown(version), file, io_.ui.release_folder(), io_.ui.restore_sony(false)});
}

bool Flow::a30_no_band_journal() const
{
    bool none = false;
    for (const auto& l : j_.lines()) {
        std::vector<std::string> w = spaced(l.second);
        if (l.first == "flow")
            none = false;
        if (l.first == "model" && !w.empty() && w[0] == "ok")
            none = w.size() == 2;
    }
    return none;
}

std::string Flow::a30_out()
{
    return a30_class_.empty() ? io_.ui.install_funeos() : upper_first(io_.ui.restore_sony(false));
}

std::string Flow::a30_other_series(const std::string& read) const
{
    const UptBoard* got = sony_board(read);
    const UptBoard* want = sony_board(pick_);
    if (!got || !want)
        return fill(kA30NoRelease, {sony_file_words(read), io_.ui.release_folder()});
    return fill(kA30OtherSeries, {got->label, want->label, upper_first(rerun_word())});
}

const A30Release* Flow::a30_release(const std::string& series) const
{
    const UptBoard* b = sony_board(series);
    if (!b)
        return nullptr;
    const A30Release& r = sony_rel_[sony_index(*b)];
    return r.whole && r.board == b ? &r : nullptr;
}

bool Flow::a30_mode(bool wrote, Step& w)
{
    bool resume = kind_ != "a30-restore" && kind_ != "a30-backup" && wrote;
    std::istringstream line(j_.get("release"));
    std::string sha, version, last = j_.flow(), series = j_.get("series"), code, why;
    line >> sha >> version;
    bool unread = resume && !sha_form(sha);
    if (kind_ == "a30-backup" && wrote) {
        bool restore = last == "a30-restore";
        code = restore ? "restore_cut" : "install_cut";
        why = restore                  ? fill(kA30RestoreCut, {"back it up", io_.ui.restore_sony(false)})
              : a30_no_band_journal() ? kA30BackupCutNoBand
                                      : kA30BackupCut;
    } else if (resume && last != "a30-install" && last != "a30-update") {
        code = "restore_cut";
        why = fill(kA30RestoreCut, {io_.ui.install_funeos(), io_.ui.restore_sony(false)});
    } else if (resume && !pick_.empty() && !series.empty() && series != pick_) {
        code = "series";
        why = a30_other_series(series);
    }
    std::string now = pending_.get("release");
    bool other = why.empty() && resume && (unread || pending_.has("series")) && head_word(now) != sha &&
                 (io_.version_pick == VersionPick::Older || !a30_kept(series, sha));
    if (other && !sha_form(head_word(now))) {
        code = "other_release";
        why = a30_cut_words(version, sony_file_words(series), a30_no_band_journal());
    }
    if (!why.empty()) {
        w = told(Outcome::Stopped, code, why, state_name());
        return false;
    }
    if (other) {
        std::string next = now.substr(std::min(now.size(), now.find(' ') + 1));
        io_.log.line(unread ? "the cut flow's release line reads '" + journal_shown(j_.get("release")) +
                                  "'; it goes on with " + now
                            : "a30 the cut install of funeOS " + journal_shown(version) + " " + sha + " goes on with " +
                                  now);
        std::string key = unread ? "cut_unread" : "cut_release";
        if (!j_.add("release", now) ||
            (!j_.has(key) && !j_.add(key, (unread ? std::string() : journal_shown(version) + " ") + next))) {
            w = journal_failed();
            return false;
        }
    }
    if (resume)
        kind_ = "a30-resume";
    return true;
}

bool Flow::a30_confirmed(Step& w)
{
    std::vector<std::string> want = {"battery"};
    if (kind_ == "a30-install")
        want.push_back("erase");
    if (kind_ == "a30-restore")
        want.push_back("restore");
    if (kind_ == "a30-restore" && other_set_)
        want.push_back("other_set");
    std::istringstream level(pending_.get("battery"));
    std::string pct, at, read;
    level >> pct >> at >> read;
    bool read_ok = battery_level(pct) >= kBatteryMin && !read.empty() && read == key_cid(key_);
    for (const std::string& a : want) {
        if (asked(pending_, a) || (a == "battery" && read_ok) || (a == "erase" && a30_erase_))
            continue;
        io_.log.line("this run's journal holds no asked " + a + " line");
        w = told(Outcome::Stopped, "unconfirmed",
                 fill(kA30Unconfirmed, {a == "battery"   ? "The battery level"
                                        : a == "erase"   ? "The erase"
                                        : a == "restore" ? "The restore"
                                                         : "The other player's backup"}),
                 state_name());
        return false;
    }
    return true;
}

bool Flow::a30_stage(A30Stage& st, const std::string& sub, const std::string& list, Step& w)
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    if (!a30_confirmed(w))
        return false;
    st.dir = path_join(folder_, sub);
    bool update = j_.flow() == "a30-update", ahead = update && kind_ == "a30-resume", named = stamp_form(sub);
    if (!named)
        io_.log.line("a30 the installer's record names no backup: '" + journal_shown(sub) + "'");
    if (!named && !ahead) {
        w = told(Outcome::Stopped, "rehash",
                 a30_class_.empty() ? std::string(kA30NoRecordCutNoBand)
                                    : fill(kA30NoRecordCut, {io_.ui.restore_sony(false), io_.ui.install_funeos()}),
                 state_name());
        return false;
    }
    if (named)
        wait_line(fill(kA30Checking, {st.dir}));
    auto bad = [&](const std::string& cause) {
        io_.log.line("a30 the saved copy " + st.dir + ": " + cause);
        const char* cut = a30_class_.empty() ? kA30SetBadCutNoBand : kA30SetBadCut;
        w = told(Outcome::Stopped, "rehash", fill(flow_wrote() ? cut : kA30SetBad, {st.dir, cause}), state_name());
        return false;
    };
    std::string heads = j_.kept("heads");
    bool sony = std::any_of(set.heads.begin(), set.heads.end(),
                            [&](const HeadRow& h) { return h.kind == "sony" && h.row == heads; });
    Sums seen;
    why = named ? set_check(st.dir, list, set, st, io_.log) : "no name on record";
    if (why.empty())
        why = read_check(j_, set, st);
    if (why.empty() && !update && sony && !heads_row(set.heads, "sony", set, st.dir, st.saved, seen))
        why = "its files match no known Sony firmware";
    if (!why.empty() && !ahead)
        return bad(why);
    if (!why.empty()) {
        io_.log.line("a30 the saved copy " + st.dir + ": " + why + "; the update goes on from the release alone");
        st.saved.clear();
        st.saved_windows.clear();
    }
    st.r = a30_release(a30_set_);
    if (!st.r) {
        w = told(Outcome::Stopped, "release",
                 fill(kA30NoRelease, {sony_file_words(a30_set_), io_.ui.release_folder()}),
                 state_name());
        return false;
    }
    if (!j_.add("rehash", st.saved.empty() ? "none" : "ok")) {
        w = journal_failed();
        return false;
    }
    why = release_parts(*st.r, set, st);
    if (why.empty())
        return true;
    io_.log.line("a30 release: " + why);
    w = told(Outcome::Failed, "release",
             fill(!flow_wrote()            ? kA30ReleaseChanged
                  : a30_class_.empty() ? kA30ReleaseCutNoBand
                                       : kA30ReleaseCut,
                  {st.r->upt, why, rerun_word(), io_.ui.restore_sony(false)}),
             state_name());
    return false;
}

void Flow::a30_tick(A30Stage& st, uint64_t n)
{
    st.done += n;
    uint64_t t = io_.clock.now_ms() + 1;
    if (st.said && t - st.said < kProgressMs)
        return;
    st.said = t;
    wait_line(fill(st.words, {std::to_string(st.done / kMb), std::to_string(st.total / kMb)}));
}

void Flow::a30_let_go_off()
{
    if (!a30_let_go_)
        return;
    a30_let_go_ = false;
    io_.ui.clear_note();
}

A30Put Flow::a30_put(Mtk& m, A30Stage& st, const std::string& step, const std::string& part, const A30Source& src,
                     std::string& why)
{
    a30_let_go_off();
    std::string err;
    const ModelTable& t = model_table(err);
    const ModelSet& set = *t.set(a30_set_);
    const SizeClass* cls = t.size_class(a30_class_);
    const uint64_t cap = cls ? cls->sectors * kSector : a30_span_;
    int tries = 0;
    std::string ran;
    for (const auto& l : j_.lines()) {
        std::istringstream in(l.second);
        std::string p, n, kind;
        in >> p >> n >> kind;
        if (l.first == "flow" || (l.first == "run" && p != ran))
            tries = 0;
        if (l.first == "run")
            ran = p;
        if (l.first == "try" && p == part && kind == step)
            tries++;
    }
    if (tries >= kTries) {
        why = "writing part of the player's storage failed " + std::to_string(kTries) + " times";
        return A30Put::Tries;
    }
    if (!j_.add("try", part + " " + std::to_string(tries + 1) + " " + step))
        return A30Put::Journal;
    std::vector<MtkAllowlist> allow(src.windows.size());
    for (size_t k = 0; k < src.windows.size(); k++) {
        why = target_of(set, cap, a30_head_, m.emmc().ua_size, part, src, src.windows[k], allow[k]);
        if (!why.empty())
            return A30Put::Failed;
    }
    std::vector<uint8_t> buf;
    for (size_t k = 0; k < src.windows.size(); k++) {
        if (!src.load(k, buf) || buf.size() != src.windows[k].len) {
            why = src.path + " changed since it was checked";
            return A30Put::Failed;
        }
        if (!k && !j_.add(step, part + " begin " + src.sha))
            return A30Put::Journal;
        const MtkTarget& to = allow[k].targets[0];
        MtkError e = m.write(allow[k], part, buf.data(), buf.size());
        if (e.ok()) {
            a30_tick(st, buf.size());
            uint64_t at = 0;
            bool same = true;
            e = m.read(to.start, to.size, [&](const uint8_t* p, size_t n) {
                size_t take = at < buf.size() ? (size_t)std::min<uint64_t>(n, buf.size() - at) : 0;
                same = same && (!take || memcmp(p, buf.data() + at, take) == 0) &&
                       std::all_of(p + take, p + n, [](uint8_t c) { return c == 0; });
                at += n;
                a30_tick(st, n);
                return true;
            });
            if (e.ok() && !same) {
                why = "part of the player's storage read back differently";
                if (step == "rollback" && !j_.add("rollback", part + " differ"))
                    return A30Put::Journal;
                return A30Put::Failed;
            }
        }
        if (!e.ok()) {
            why = mtk_error_text(e);
            bool refused = e.status == MtkStatus::WriteAck;
            if (!refused && !mtk_cut(e) && !lost())
                return A30Put::Failed;
            io_.log.line("a30 " + step + " " + part + ": " + why);
            return refused ? A30Put::Refused : A30Put::Cut;
        }
    }
    io_.log.line("a30 " + step + " " + part + " written and read back");
    return j_.add(step, part + " ok") ? A30Put::Ok : A30Put::Journal;
}

bool Flow::a30_layout_same(Mtk& m, Step& w)
{
    std::vector<uint8_t> b;
    const char* words = kind_ != "a30-restore"            ? write_stopped(a30_class_)
                        : j_.get("rehash") == "ok earlier" ? kA30RestoreStoppedEarlier
                                                           : kA30RestoreStopped;
    MtkError e = m.read(0, kSector, [&](const uint8_t* p, size_t n) {
        b.insert(b.end(), p, p + n);
        return true;
    });
    if (e.ok() && kind_ != "a30-restore" && a30_head_.size() >= kChainBytes) {
        std::string table_why;
        std::vector<uint8_t> head = a30_head_;
        if (head.size() >= b.size())
            std::copy(b.begin(), b.end(), head.begin());
        Chain now = chain_read(head);
        bool matches = false;
        for (const ModelSet& s : model_table(table_why).sets)
            matches = matches || layout_differ(s, now).empty();
        if (!matches)
            words = kA30WriteLayoutChanged;
    }
    if (!e.ok() && (mtk_cut(e) || lost())) {
        io_.log.line("a30 read partition table: " + mtk_error_text(e));
        w = reconnect();
        return false;
    }
    std::string why =
        !e.ok() ? mtk_error_text(e) : "the player's storage layout no longer reads as it did at the start";
    if (e.ok() && a30_head_.size() >= kSector && std::equal(b.begin(), b.end(), a30_head_.begin()))
        return true;
    io_.log.line("a30 the partition table after a write error: " + why);
    w = told(Outcome::Failed, "layout", fill(words, {why, upper_first(io_.ui.restore_sony(true))}), state_name());
    return false;
}

bool Flow::a30_misc_clear(Mtk& m, Step& w)
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    A30Source src;
    src.size = src.room = kMtkMiscMax;
    src.windows = {{0, kMtkMiscMax, ""}};
    MtkAllowlist allow;
    why = target_of(set, src.room, a30_head_, m.emmc().ua_size, "misc", src, src.windows[0], allow);
    if (why.empty()) {
        const MtkTarget& to = allow.targets[0];
        bool zero = true;
        auto look = [&] {
            zero = true;
            return m.read(to.start, to.size, [&](const uint8_t* p, size_t n) {
                zero = zero && std::all_of(p, p + n, [](uint8_t c) { return c == 0; });
                return true;
            });
        };
        MtkError e = look();
        if (e.ok() && zero) {
            io_.log.line("a30 misc: the first 2048 bytes are zero, nothing to clear");
            return true;
        }
        if (e.ok()) {
            if (!j_.add("misc", a30_start_ ? "hung" : "rest")) {
                w = journal_failed();
                return false;
            }
            std::vector<uint8_t> none(kMtkMiscMax, 0);
            e = m.write(allow, "misc", none.data(), none.size());
            if (e.ok())
                e = look();
        }
        if (e.ok() && zero) {
            io_.log.line("a30 misc: the first 2048 bytes were not zero, cleared and read back before any other write");
            return true;
        }
        why = e.ok() ? "the start command of an update did not clear" : mtk_error_text(e);
        if (!e.ok() && e.status != MtkStatus::WriteAck && (mtk_cut(e) || lost())) {
            io_.log.line("a30 misc: " + why);
            w = reconnect();
            return false;
        }
    }
    io_.log.line("a30 misc: " + why);
    bool back = j_.get("rehash") == "ok earlier";
    w = told(Outcome::Failed, "misc",
             kind_ == "a30-restore" ? fill(back ? kA30RestoreStoppedEarlier : kA30RestoreStopped,
                                           {why, upper_first(io_.ui.restore_sony(true))})
                                    : fill(flow_wrote() ? write_stopped(a30_class_) : kA30WriteNone, {why}),
             state_name());
    return false;
}

Flow::Step Flow::a30_forward(Mtk& m, A30Stage& st, const std::vector<std::string>& todo, bool blank)
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    if (io_.ui.cancelled())
        return cancelled();
    Step clear;
    if (!a30_misc_clear(m, clear))
        return clear;
    st.words = kA30Writing;
    st.done = st.said = 0;
    st.total = blank ? 2 * kBlank : 0;
    for (const std::string& p : todo)
        st.total += 2 * st.r->entry(entry_of(set, p))->full;
    for (const std::string& p : todo) {
        A30Put r = a30_put(m, st, "write", p, release_source(set, st, p), why);
        if (r == A30Put::Ok)
            continue;
        if (r == A30Put::Cut)
            return reconnect();
        if (r == A30Put::Refused)
            return told(Outcome::Failed, "refused", fill(write_stopped(a30_class_), {why}), state_name());
        if (r == A30Put::Journal)
            return journal_failed();
        io_.log.line("a30 write " + p + ": " + why);
        std::vector<std::string> back = journal_begun(j_);
        bool blanked = std::find(back.begin(), back.end(), kContents) != back.end();
        back.erase(std::remove(back.begin(), back.end(), std::string(kContents)), back.end());
        if (r == A30Put::Tries && !blanked)
            return told(Outcome::Stopped, "tries",
                        fill(a30_class_.empty() ? kA30TriesOutNoBand : kA30TriesOut, {a30_out()}), state_name());
        if (back.empty())
            return told(Outcome::Failed, "write", fill(kA30WriteNone, {why}), state_name());
        Step w;
        if (r == A30Put::Failed && !a30_layout_same(m, w))
            return w;
        if (st.saved.empty() || j_.has("set_up"))
            return told(Outcome::Failed, "write", fill(write_stopped(a30_class_), {why}), state_name());
        std::reverse(back.begin(), back.end());
        return a30_back(m, st, back, why);
    }
    for (std::string last; blank;) {
        A30Put r = a30_put(m, st, "write", kContents, blank_source(), why);
        if (r == A30Put::Ok)
            break;
        if (r == A30Put::Cut)
            return reconnect();
        if (r == A30Put::Refused)
            return told(Outcome::Failed, "refused", fill(write_stopped(a30_class_), {why}), state_name());
        if (r == A30Put::Journal)
            return journal_failed();
        io_.log.line("a30 write contents: " + why);
        if (r == A30Put::Tries) {
            std::vector<std::string> back = journal_begun(j_);
            back.erase(std::remove(back.begin(), back.end(), std::string(kContents)), back.end());
            std::reverse(back.begin(), back.end());
            return a30_back(m, st, back, last.empty() ? why : last);
        }
        last = why;
        Step w;
        if (!a30_layout_same(m, w))
            return w;
    }
    if (!j_.add("done", unix_text()))
        return journal_failed();
    std::istringstream before(j_.get("before"));
    std::string word, sub;
    before >> word >> sub;
    if (j_.flow() == "a30-update" && word == "saved")
        drop_before(a30_sets(), sub);
    bool update = j_.flow() == "a30-update";
    std::string text = j_.has("set_up") || (update && j_.has("over")) ? fill(kA30PutOn, {st.r->version})
                       : update                                       ? kA30Updated
                                                                      : kA30Installed;
    text += a30_note_words(j_);
    return done("done", text);
}

Flow::Step Flow::a30_back(Mtk& m, A30Stage& st, const std::vector<std::string>& todo, const std::string& cause)
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    Step clear;
    if (!a30_misc_clear(m, clear))
        return clear;
    st.words = kA30WritingBack;
    st.done = st.said = st.total = 0;
    for (const std::string& p : todo)
        st.total += 2 * set.row(p)->size;
    for (const std::string& p : todo)
        for (std::string last;;) {
            A30Put r = a30_put(m, st, "rollback", p, saved_source(set, st, p), why);
            if (r == A30Put::Ok)
                break;
            if (r == A30Put::Cut)
                return reconnect();
            bool none = a30_class_.empty();
            if (r == A30Put::Refused)
                return told(Outcome::Failed, "refused",
                            cause.empty() ? fill(none ? kA30BackCutNoBand : kA30BackCut, {why, a30_out()})
                                          : fill(none ? kA30BackFailedNoBand : kA30BackFailed, {cause, a30_out()}),
                            state_name());
            if (r == A30Put::Journal)
                return journal_failed();
            io_.log.line("a30 rollback " + p + ": " + why);
            if (r == A30Put::Tries)
                return told(Outcome::Failed, "rollback",
                            cause.empty() ? fill(none ? kA30BackCutNoBand : kA30BackCut,
                                                 {last.empty() ? why : last, a30_out()})
                                          : fill(none ? kA30BackFailedNoBand : kA30BackFailed, {cause, a30_out()}),
                            state_name());
            last = why;
            Step w;
            if (!a30_layout_same(m, w))
                return w;
        }
    std::vector<std::string> began = journal_begun(j_);
    std::string text = cause.empty() ? std::string(kA30BackFinished) : fill(kA30RolledBack, {cause});
    if (std::find(began.begin(), began.end(), kContents) != began.end())
        text += " " + (a30_class_.empty() ? fill(kA30ErasedNoBand, {io_.ui.install_funeos()})
                                          : fill(kA30Erased, {io_.ui.restore_sony(false)}));
    return stop("rolled_back", text);
}

bool Flow::a30_sums(Mtk& m, A30Stage& st, const std::string& part, std::vector<uint64_t> at,
                    std::vector<std::pair<std::string, std::string>>& out, Step& w)
{
    std::string why;
    const LayoutRow& r = *model_table(why).set(a30_set_)->row(part);
    std::sort(at.begin(), at.end());
    at.erase(std::unique(at.begin(), at.end()), at.end());
    std::vector<std::unique_ptr<sig::Sha256>> h;
    for (size_t i = 0; i < at.size(); i++)
        h.push_back(std::make_unique<sig::Sha256>());
    uint64_t n = 0;
    MtkError e = m.read(r.start, r.size, [&](const uint8_t* p, size_t k) {
        for (size_t i = 0; i < at.size(); i++)
            if (n < at[i])
                h[i]->add(p, (size_t)std::min<uint64_t>(k, at[i] - n));
        n += k;
        a30_tick(st, k);
        return true;
    });
    if (!e.ok()) {
        w = a30_read_failed(e, part, "firmware");
        return false;
    }
    for (size_t i = 0; i < at.size(); i++) {
        uint8_t d[32];
        h[i]->end(d);
        out.push_back({part + " " + std::to_string(at[i]), hex(d, sizeof d)});
    }
    return true;
}

Flow::Step Flow::a30_resume(Mtk& m)
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    bool update = j_.flow() == "a30-update";
    std::istringstream line(j_.get(update ? "before" : j_.has("stock") ? "stock" : "backup"));
    std::string word, sub;
    line >> word >> sub;
    A30Stage st;
    Step w;
    if (!a30_stage(st, sub, update ? "before.sha256" : "backup.sha256", w))
        return w;
    Sums reads;
    st.words = kA30Reading;
    for (const char* p : kWriteOrder)
        st.total += set.row(p)->size;
    for (const char* p : kWriteOrder) {
        if (io_.ui.cancelled())
            return cancelled();
        std::vector<uint64_t> at = {set.row(p)->size, st.r->entry(entry_of(set, p))->full};
        for (const HeadRow& h : set.heads)
            if (h.kind == "sony" && h.part == p)
                at.push_back(h.length);
        if (!a30_sums(m, st, p, at, reads, w))
            return w;
    }
    if (const HeadRow* sony = read_row(set.heads, "sony", reads, 3)) {
        io_.log.line("a30 the player reads as Sony's " + sony->row);
        return stop("rolled_back", fill(kA30ResumeSony, {io_.ui.retry(true)}));
    }
    std::vector<std::string> fore, behind;
    std::vector<PartState> states = j_.part_states();
    for (const char* p : kWriteOrder) {
        const UptEntry* e = st.r->entry(entry_of(set, p));
        bool rel = sum_of(reads, std::string(p) + " " + std::to_string(e->full)) ==
                   hex(e->full_sha, sizeof e->full_sha);
        bool sav = sum_of(reads, std::string(p) + " " + std::to_string(set.row(p)->size)) == sum_of(st.saved, p);
        auto s = std::find_if(states.begin(), states.end(), [&](const PartState& x) { return x.part == p; });
        bool wrote = s != states.end() && s->step == "write" && s->word == "ok";
        bool open = s != states.end() && s->open;
        if (!open && (wrote ? !rel : !sav && !st.saved.empty()))
            io_.log.line(std::string("a30 ") + p + " reads " +
                         (rel   ? "as the release"
                          : sav ? "as the saved copy"
                                : "as neither") +
                         ", its journal says " + (wrote ? "the release" : "the saved copy"));
        if (!rel)
            fore.push_back(p);
        if (!sav)
            behind.insert(behind.begin(), p);
    }
    bool ext = false, blank = false;
    const uint64_t contents = set.row(kContents)->start;
    if (!update && !a30_ext4(m, contents, ext, w))
        return w;
    if (!update && !ext) {
        const SizeClass* cls = model_table(why).size_class(a30_class_);
        std::vector<uint8_t> b;
        if (!a30_read(m, contents, kMtkWritePacket, kContents, b, w))
            return w;
        blank = (cls && fat32_kept(b, cls->sectors)) ||
                std::all_of(b.begin(), b.end(), [](uint8_t c) { return c == 0; });
        if (!blank)
            io_.log.line("a30 the internal storage starts with neither Sony's FAT32 nor zeros, so it stays");
    }
    if (ext) {
        io_.log.line("a30 the internal storage holds ext4, funeOS's, so it stays");
        if (!j_.has("set_up") && !j_.add("set_up", kContents))
            return journal_failed();
    }
    if (journal_rolling(j_) && !ext && !st.saved.empty())
        return a30_back(m, st, behind, "");
    return a30_forward(m, st, fore, blank);
}

Flow::Step Flow::a30_restore(Mtk& m)
{
    std::string why;
    const ModelTable& t = model_table(why);
    const ModelSet& set = *t.set(a30_set_);
    const SizeClass& cls = *t.size_class(a30_class_);
    const LayoutRow& contents = *set.row(kContents);
    Step w;
    if (!a30_confirmed(w))
        return w;
    A30Stage st;
    std::string from = other_set_ ? io_.folder : folder_, sub = restore_sub(j_, from, other_set_, key_);
    if (sub.empty())
        return told(Outcome::Stopped, "no_set", fill(kA30NoSetFirst, {upper_first(io_.ui.set_folder())}),
                    state_name());
    st.dir = path_join(from, sub);
    wait_line(fill(kA30Checking, {st.dir}));
    const HeadRow* row = nullptr;
    bool older = false;
    why = restore_check(j_, set, st, row, !other_set_, io_.log, older);
    if (!why.empty()) {
        io_.log.line("a30 " + st.dir + " is no restore set: " + why);
        return told(Outcome::Stopped, "no_set",
                    fill(kA30SetBadFirst, {st.dir, why, upper_first(io_.ui.set_folder())}), state_name());
    }
    io_.log.line("a30 restore from " + st.dir + (row ? ", Sony row " + row->row : ", the player's earlier firmware"));
    if (!j_.add("rehash", row ? "ok sony " + row->row : "ok earlier"))
        return journal_failed();
    std::vector<uint8_t> img;
    why = fat32_image(cls, io_.clock.unix_s(), img);
    if (!why.empty())
        return told(Outcome::Failed, "contents", fill(kA30NoFat, {why}), state_name());
    Sums heads, reads;
    auto pass = [&](const char* const* parts, size_t n, Sums& out) {
        st.done = st.said = st.total = 0;
        for (size_t i = 0; i < n; i++)
            st.total += set.row(parts[i])->size;
        for (size_t i = 0; i < n; i++) {
            if (io_.ui.cancelled()) {
                w = cancelled();
                return false;
            }
            std::vector<uint64_t> at = {set.row(parts[i])->size};
            for (const HeadRow& h : set.heads)
                if (h.kind == "sony" && h.part == parts[i])
                    at.push_back(h.length);
            if (!a30_sums(m, st, parts[i], at, out, w))
                return false;
        }
        return true;
    };
    st.words = kA30HeadsRead;
    if (!pass(kTwice, std::size(kTwice), heads))
        return w;
    const HeadRow* sony = read_row(set.heads, "sony", heads, 3);
    std::vector<uint8_t> first;
    if (!a30_read(m, contents.start, kSector, kContents, first, w))
        return w;
    bool keep = fat32_kept(first, cls.sectors);
    if (keep)
        io_.log.line("a30 contents holds a FAT32 of the class's " + std::to_string(cls.sectors) + " sectors and stays");
    std::string last, fune;
    for (const auto& l : j_.lines()) {
        if (l.first == "flow")
            last = head_word(l.second);
        if (l.first == "done" && (last == "a30-install" || last == "a30-update"))
            fune = "this player's journal last finished a write of funeOS";
        else if (l.first == "done")
            fune.clear();
    }
    if (!fune.empty() && keep) {
        io_.log.line("a30 restore: " + fune + ", and its internal storage holds a FAT32 since");
        fune.clear();
    }
    if (!sony && fune.empty()) {
        A30Disk disk{m, contents.start, MtkError()};
        Ext4 x{a30_disk, &disk, a30_span_};
        bool ext = ext_open(x, false);
        if (!disk.err.ok())
            return a30_read_failed(disk.err, kContents, "internal storage");
        if (ext)
            fune = "its internal storage holds ext4, funeOS's";
    }
    bool all = !sony && !fune.empty(), all_parts = false, mod = other_set_ && a30_from_.compare(0, 7, "conf_bk") == 0;
    Sums now;
    if (all) {
        io_.log.line("a30 restore: the player runs funeOS (bootimg, tee1 and tee2 read as no Sony row; " + fune +
                     "), so every part is written with no full read");
    } else if (!mod) {
        io_.log.line("a30 restore: bootimg, tee1 and tee2 read as " +
                     (sony ? "Sony's " + sony->row : std::string("no known row and nothing says funeOS")) +
                     ", so every part is read for the newer check and the equal part skip");
        st.words = kA30Reading;
        if (!pass(kWriteOrder, std::size(kWriteOrder), reads))
            return w;
        const HeadRow* newer = read_row(set.heads, "sony", reads);
        if (row && newer && newer->seq > row->seq) {
            if (!older_ok(row->row, newer->row))
                return told(Outcome::Stopped, "newer", kA30RestoreNewer, state_name());
            io_.log.line("a30 restore: the player holds Sony " + newer->row + ", newer than the backup's " + row->row +
                         "; sec_ro, logo and cm4 hold the same bytes in both firmwares, so the restore goes on");
            older = true;
            all_parts = true;
        }
        for (const char* p : kWriteOrder)
            now.push_back({p, sum_of(reads, std::string(p) + " " + std::to_string(set.row(p)->size))});
    }
    A30Pick pick = a30_restore_pick(j_.lines(), st.saved, now,
                                    std::vector<std::string>(std::begin(kWriteOrder), std::end(kWriteOrder)),
                                    all || all_parts, other_set_, a30_from_);
    if (pick.stop == "other_set") {
        io_.log.line("a30 restore: the series came from " + a30_from_ + ", and the set is another player's");
        return told(Outcome::Stopped, "other_set", fill(kA30RestoreOtherMod, {io_.folder}), state_name());
    }
    if (pick.stop == "newer") {
        io_.log.line("a30 restore: " + pick.part + " differs from the set, and no write of funeOS left it");
        return told(Outcome::Stopped, "newer", fill(kA30RestoreChanged, {st.dir}), state_name());
    }
    std::vector<std::string> todo = pick.todo;
    Sums third;
    if (!pass(kRecovery, std::size(kRecovery), third))
        return w;
    if (io_.ui.cancelled())
        return cancelled();
    if (older && !j_.has("older_note")) {
        if (!j_.add("older_note", row->row))
            return journal_failed();
        note(kA30OlderNote);
    }
    bool fresh = true;
    for (const auto& l : j_.lines())
        fresh = fresh && !((l.first == "write" || l.first == "rollback") && l.second.size() > 3 &&
                           l.second.compare(l.second.size() - 3, 3, " ok") == 0 && head_word(l.second) != kRecovery[0]);
    if (!keep)
        todo.insert(fresh ? todo.begin() : todo.end(), kContents);
    if (!keep && fresh)
        io_.log.line("a30 no write of this player is confirmed on record, so contents goes first");
    const std::string rec = kRecovery[0];
    const LayoutRow& at = *set.row(rec);
    bool no_updater = false;
    if (set_ours(st.dir, set)) {
        bool read = true;
        no_updater = own_writer(at.size, [&](uint64_t from, std::vector<uint8_t>& out) {
            return read = a30_read(m, at.start + from, kSector, rec, out, w);
        });
        if (!read)
            return w;
        io_.log.line("a30 restore: the backup's recovery is funeOS's and stays out, the player's is " +
                     std::string(no_updater ? "funeOS's too" : "not"));
    } else if (sum_of(third, rec + " " + std::to_string(at.size)) != sum_of(st.saved, rec)) {
        io_.log.line("a30 restore: recovery differs from the set and goes first");
        todo.insert(todo.begin(), rec);
    }
    const std::string logo = kLogo[0], stock_logo = sum_of(st.saved, logo);
    if (stock_logo.empty())
        io_.log.line("a30 restore: the backup holds no whole logo.img of Sony's, so the player's logo stays");
    else if (!pass(kLogo, std::size(kLogo), third))
        return w;
    else if (sum_of(third, logo + " " + std::to_string(set.row(logo)->size)) != stock_logo) {
        io_.log.line("a30 restore: logo differs from the set and goes last");
        todo.push_back(logo);
    }
    if (!a30_misc_clear(m, w))
        return w;
    st.words = row ? kA30Restoring : kA30WritingBack;
    st.done = st.said = 0;
    st.total = keep ? 0 : 2 * (img.size() + 3 * kSector);
    for (const std::string& p : todo)
        if (p != kContents)
            st.total += 2 * set.row(p)->size;
    for (const std::string& part : todo) {
        for (;;) {
            A30Source src;
            if (part == logo) {
                std::vector<uint8_t> now;
                MtkError e = m.read(set.row(logo)->start, 2 * kSector, [&](const uint8_t* p, size_t n) {
                    now.insert(now.end(), p, p + n);
                    return true;
                });
                if (!e.ok())
                    return a30_read_failed(e, logo, "firmware");
                if (!logo_source(set, st, logo, now, src))
                    return told(Outcome::Failed, "refused",
                                fill(row ? kA30RestoreStopped : kA30RestoreStoppedEarlier,
                                     {src.path + " changed since it was checked",
                                      upper_first(io_.ui.restore_sony(true))}),
                                state_name());
            } else {
                src = part == kContents ? fat_source(img) : saved_source(set, st, part);
            }
            A30Put r = a30_put(m, st, "write", part, src, why);
            if (r == A30Put::Ok)
                break;
            if (r == A30Put::Cut)
                return reconnect();
            if (r == A30Put::Refused)
                return told(Outcome::Failed, "refused",
                            fill(row ? kA30RestoreStopped : kA30RestoreStoppedEarlier,
                                 {why, upper_first(io_.ui.restore_sony(true))}),
                            state_name());
            if (r == A30Put::Journal)
                return journal_failed();
            io_.log.line("a30 restore " + part + ": " + why);
            if (r == A30Put::Tries)
                return told(Outcome::Failed, "tries",
                            fill(kA30RestoreTries, {upper_first(io_.ui.restore_sony(true))}), state_name());
            if (!a30_layout_same(m, w))
                return w;
        }
    }
    if (!j_.add("done", unix_text()))
        return journal_failed();
    a30_dir_ = st.dir;
    a30_after_ = (no_updater ? std::string(" ") + kA30UpdaterGone : "") +
                 (stock_logo.empty() ? std::string(" ") + kA30LogoStays : "");
    return done("done", (row ? fill(kA30Restored, {st.dir}) : fill(kA30RestoredEarlier, {st.dir}) + " " + kA30Off) +
                            a30_after_);
}

std::string Flow::a30_state() const
{
    if (j_.has("done"))
        return j_.flow() != "a30-restore"       ? kA30StateFuneos
               : j_.get("rehash") == "ok earlier" ? kA30StateBack
                                                  : kA30StateSony;
    if (head_word(j_.get("stop")) == "rolled_back")
        return kA30StateBack;
    if (journal_broken(j_) || j_.has("write") || j_.has("rollback"))
        return kA30StateCut;
    return a30_start_ ? kA30StateHung : j_.has("misc") ? kA30StateMisc : "Nothing on the player was changed.";
}

FlowResult Flow::a30_check(const std::string& what)
{
    bool out = what == "export";
    want_ = out ? "logs" : "a30-check";
    run_id_ = random_hex(8);
    for (;;) {
        lost_at_ = usb_.lost;
        if (io_.ui.cancelled())
            return a30_end(cancelled().res);
        Seen s;
        int listed = 0;
        for (const UsbDevice& d : bus_list())
            if (unit_kind(d) == UnitKind::A30Download) {
                s.kind = UnitKind::A30Download;
                s.dev = d;
                listed++;
            }
        if (listed > 1) {
            a30_armed_ = false;
            show(Gate::One);
            nap(kEntryMs);
            continue;
        }
        Step w;
        Mtk m(usb_, io_.clock, io_.log);
        bool asked = io_.mtk_inf && a30_inf_.empty();
        if (!a30_driver(w) || asked || !a30_enter(s, m, w)) {
            if (w.kind == 2)
                return a30_end(w.res);
            nap(w.ms);
            continue;
        }
        note(kA30LetGo);
        std::string done;
        bool ok = a30_guard(m, w, true);
        if (ok && what == "hashes") {
            std::vector<uint8_t> one;
            io_.log.line("a30check one 1 MiB read at 0");
            ok = a30_read(m, 0, kMtkReadPacket, "first 1 MiB", one, w);
            if (ok)
                wait_line("Waiting 5 minutes in download mode before the next read.");
            for (uint64_t t = 0; ok && t < kIdleD0Ms / 1000; t++) {
                if (io_.ui.cancelled()) {
                    w = cancelled();
                    ok = false;
                    break;
                }
                nap(1000);
            }
            ok = ok && a30_hashes(m, done, w);
        } else if (ok) {
            ok = a30_logs(m, out, done, w);
        }
        bool cut = w.res.code == "lost", ended = !cut && m.finish().ok();
        m.close();
        a30_conf_.clear();
        a30_conf_why_.clear();
        FlowResult r = w.res;
        if (ok)
            r = {Outcome::Done, out ? "logs" : "a30check", done, "Nothing was written to the player."};
        if (!ended && !cut)
            r.text += std::string(" ") + (a30_start_ ? kA30NoEndCut : kA30NoEnd);
        else if (ended)
            r.text += std::string(" ") + (a30_start_ ? kA30OffCut : kA30Off);
        if (a30_start_ && !cut)
            r.text += " " + fill(kA30HungNext, {io_.ui.install_funeos()});
        return a30_end(r);
    }
}

bool Flow::a30_hashes(Mtk& m, std::string& done, Step& w)
{
    std::string why;
    const ModelSet& set = *model_table(why).set(a30_set_);
    std::vector<std::string> parts = save_parts(set, false);
    for (const std::string& p : parts) {
        if (io_.ui.cancelled()) {
            w = cancelled();
            return false;
        }
        const LayoutRow& row = *set.row(p);
        sig::Sha256 h;
        wait_line("Reading the player's firmware.");
        MtkError e = m.read(row.start, row.size, [&](const uint8_t* b, size_t n) {
            h.add(b, n);
            return true;
        });
        if (!e.ok()) {
            w = a30_read_failed(e, p, "firmware");
            return false;
        }
        uint8_t d[32];
        h.end(d);
        std::string line = p + " " + std::to_string(row.size) + " " + hex(d, sizeof d);
        io_.log.line("read " + line);
        io_.ui.say(line);
    }
    done = "Read " + std::to_string(parts.size()) + " partitions; each line above is its name, size and sha256.";
    return true;
}

bool Flow::a30_log_read(Mtk& m, std::vector<std::pair<std::string, std::string>>& files, std::string& skipped,
                        Step& w)
{
    std::string why;
    const ModelTable& t = model_table(why);
    const ModelSet& set = *t.set(a30_set_);
    const LayoutRow& contents =
        *std::find_if(set.layout.begin(), set.layout.end(), [](const LayoutRow& x) { return !x.sized; });
    A30Disk disk{m, contents.start, MtkError()};
    Ext4 x{a30_disk, &disk, a30_span_};
    wait_line("Reading the player's crash.log and hang.log.");
    bool open = ext_open(x), ok = open && player_logs_read(x, files, skipped);
    if (x.cut)
        io_.log.line("a30 internal storage: " + ext_cut(x));
    if (!ok && !disk.err.ok()) {
        w = a30_read_failed(disk.err, "internal storage", "internal storage");
        return false;
    }
    if (!ok && !open && x.sb) {
        w = told(Outcome::Stopped, "walk",
                 std::string("The journal of the player's internal storage did not read (") + x.why +
                     "). Nothing was saved. Start the player once, then save the logs again.",
                 state_name());
        return false;
    }
    if (!ok) {
        w = told(Outcome::Stopped, "walk",
                 std::string("The player's internal storage did not read as its funeOS filesystem (") + x.why +
                     "). Nothing was saved.",
                 state_name());
        return false;
    }
    if (x.incompat & 0x4)
        io_.log.line("a30 the ext4 journal replayed in memory, " + std::to_string(x.log.size()) + " blocks");
    return true;
}

bool Flow::a30_logs(Mtk& m, bool out, std::string& done, Step& w)
{
    std::vector<std::pair<std::string, std::string>> files;
    std::string skipped;
    if (!a30_log_read(m, files, skipped, w))
        return false;
    std::string why, cid = a30_cid(m.emmc().cid, why);
    ReportIn in;
    in.version = io_.version;
    in.serial = cid.empty() ? "" : a30_set_ + "-" + cid;
    in.data = io_.data;
    in.folder = io_.folder;
    in.at = io_.clock.unix_s();
    if (files.empty() && !skipped.empty()) {
        w = told(Outcome::Stopped, "walk", skipped.substr(1) + " Nothing was saved.", state_name());
        return false;
    }
    if (files.empty()) {
        done = "No log file is on the player.";
        return true;
    }
    if (out) {
        std::string path = write_player_logs(in, files, io_.logs_dir, why);
        io_.log.line(player_logs_line(in, path, why));
        if (path.empty()) {
            w = told(Outcome::Failed, "folder", why, state_name());
            return false;
        }
        done = "The player's logs are in " + path + ".";
    } else {
        std::string dir = path_join(!io_.folder.empty() ? io_.folder : current_dir(), "a30check-" + utc_stamp(in.at));
        io_.log.add_folder(dir);
        if (!make_dirs(dir, true, Found::Fresh)) {
            w = told(Outcome::Failed, "folder", dir + " could not be made.", state_name());
            return false;
        }
        for (const auto& f : files)
            if (!write_file(path_join(dir, f.first), player_log_text(in, f.second), true)) {
                w = told(Outcome::Failed, "folder", path_join(dir, f.first) + " did not write.", state_name());
                return false;
            }
        folder_ = dir;
        done = "Saved " + (files.size() == 2 ? "crash.log and hang.log" : files[0].first) + " in " + dir + ".";
    }
    done += skipped;
    return true;
}

}
