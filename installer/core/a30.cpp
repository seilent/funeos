#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory>
#include <sstream>
#include <system_error>

#include "../../player/sig/sig.h"
#include "flow.h"
#include "mtk.h"
#include "ops.h"
#include "os.h"

namespace fd::inst {

namespace {

const char kTableText[] =
#include "a30.inc"
    ;

constexpr uint64_t kChainBytes = 0x500000, kNvpTable = 0x2000, kNvpCluster = 0x2000, kListLine = 256, kWindowLine = 128;
constexpr uint64_t kProgressMs = 2000, kMb = 1000000;
constexpr size_t kEbrMax = 64;
const char* const kHeadParts[] = {"bootimg", "tee1", "tee2", "android"};
const char* const kTwice[] = {"bootimg", "tee1", "tee2"};
const char* const kSetFiles[] = {"android.windows", "backup.sha256", "before.sha256"};
constexpr const char* kWindowed = "android";
constexpr const char* kWindows = "android.windows";
constexpr const char* kRowChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._+-";

struct NvpNode {
    const char* name;
    uint32_t area, index;
    size_t size;
};

const NvpNode kNodes[] = {{"mid", 1, 0, 64}, {"ser", 1, 2, 16}, {"fpi", 3, 15, 64}};

struct LayoutRow {
    std::string name;
    int pn = 0;
    uint64_t start = 0, size = 0;
    bool sized = false;
};

struct HeadRow {
    std::string row, kind, part, sha;
    uint64_t seq = 0, length = 0;
};

struct ModelSet {
    std::string name, fpi;
    uint64_t mid = 0, lo = 0, hi = 0;
    bool ranged = false;
    std::vector<LayoutRow> layout;
    std::vector<std::string> stock, classes;
    std::vector<HeadRow> heads;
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
};

struct SizeClass {
    std::string name;
    uint64_t mid = 0, lo = 0, hi = 0, sectors = 0;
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

bool sha_form(const std::string& s)
{
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool table_num(const std::string& s, uint64_t& v, int base = 0)
{
    bool hexed = base == 0 && s.size() > 2 && s[0] == '0' && s[1] == 'x';
    const char* from = s.data() + (hexed ? 2 : 0);
    auto r = std::from_chars(from, s.data() + s.size(), v, hexed ? 16 : base ? base : 10);
    return from != s.data() + s.size() && r.ec == std::errc() && r.ptr == s.data() + s.size();
}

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

std::string heads_check(const std::vector<HeadRow>& rows, const ModelSet& s)
{
    std::vector<std::string> ids;
    uint64_t last = 0;
    bool fune = false;
    if (rows.size() % 4)
        return "the rows do not come four per id";
    for (size_t i = 0; i < rows.size(); i++) {
        const HeadRow& h = rows[i];
        const HeadRow& first = rows[i - i % 4];
        const LayoutRow* r = s.row(h.part);
        if (h.part != kHeadParts[i % 4] || h.row != first.row || h.kind != first.kind || h.seq != first.seq)
            return "row " + h.row + " is not four lines in the order bootimg, tee1, tee2, android";
        if (!r || h.length < 1 || h.length > r->size)
            return "row " + h.row + " " + h.part + " is longer than its partition";
        if (h.row.empty() || h.row.find_first_not_of(kRowChars) != std::string::npos)
            return "a row id holds a character outside A-Z a-z 0-9 . _ + -";
        if ((h.kind != "sony" && h.kind != "funeos") || !sha_form(h.sha))
            return "row " + h.row + " has a kind or sha256 of another form";
        if (i % 4)
            continue;
        if (std::find(ids.begin(), ids.end(), h.row) != ids.end())
            return "row " + h.row + " comes twice";
        ids.push_back(h.row);
        if (h.kind == "funeos" && fune && h.seq <= last)
            return "the funeos rows are not in rising seq order";
        if (h.kind == "funeos") {
            fune = true;
            last = h.seq;
        }
    }
    return "";
}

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
        n.fpi = w[3];
        t.sets.push_back(n);
        return "";
    }
    if (k == "class") {
        SizeClass c;
        uint64_t v = 0;
        bool ok = w.size() == 12 && table_num(w[2], c.mid, 16) && c.mid <= 0xff && table_num(w[3], c.lo) &&
                  table_num(w[4], c.hi) && c.lo < c.hi && table_num(w[5], c.sectors);
        for (size_t i = 6; ok && i < 11; i++)
            ok = i == 9 || table_num(w[i], v);
        if (!ok)
            return "want class <gb> <mid byte> <low> <high> <sectors> <reserved> <fat> <cluster> <label> <length> "
                   "<source>";
        c.name = w[1];
        t.classes.push_back(c);
        return "";
    }
    if (!s)
        return "no set row before this " + k + " row";
    if (k == "target")
        return w.size() == 5 ? "" : "want target <set> <entry> <part> <source>";
    if (k == "member" && w.size() == 4) {
        s->classes.push_back(w[2]);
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
        if (!s.ranged || !end || end->start != s.hi || at != s.hi)
            return "set " + s.name + " rows do not tile its range up to an unsized row";
        if (!s.row("nvp") || s.row("nvp")->size < kNvpTable * 2 || s.stock.size() != 4)
            return "set " + s.name + " has no nvp row or not four stock parts";
        for (const std::string& p : s.stock)
            if (!listed(kHeadParts, p) || !s.row(p))
                return "set " + s.name + " stock part " + p + " is not one of the four";
        for (const std::string& c : s.classes)
            if (std::none_of(t.classes.begin(), t.classes.end(), [&](const SizeClass& x) { return x.name == c; }))
                return "set " + s.name + " names no class " + c;
        std::string why = heads_check(s.heads, s);
        if (!why.empty())
            return "set " + s.name + " heads: " + why;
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

bool sony_serial(const std::string& s)
{
    return s.size() == 14 && s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") ==
                                 std::string::npos &&
           s.find_first_not_of("0123456789", 7) == std::string::npos;
}

bool label_tie(const std::string& a, const std::string& b)
{
    std::string x = lower(a), y = lower(b);
    bool fune = x.rfind("fune_", 0) == 0 || y.rfind("fune_", 0) == 0;
    return x == y || (fune && x.size() >= 4 && y.size() >= 4 && x.substr(x.size() - 4) == y.substr(y.size() - 4));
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
    for (size_t i = 0; i + 4 <= rows.size(); i += 4) {
        bool all = rows[i].kind == kind;
        for (size_t k = i; all && k < i + 4; k++)
            all = head_sha(dir, rows[k], s, sums, seen) == rows[k].sha;
        if (all)
            return &rows[i];
    }
    return nullptr;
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
    if (!text.empty() && text.back() != '\n')
        return "the last heads line has no newline";
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        std::vector<std::string> w;
        size_t at = 0;
        for (size_t sp; (sp = line.find(' ', at)) != std::string::npos; at = sp + 1)
            w.push_back(line.substr(at, sp - at));
        w.push_back(line.substr(at));
        HeadRow h;
        bool seq_form = w.size() == 6 && (w[2] == "0" || (w[2].size() <= 10 && w[2][0] >= '1' && w[2][0] <= '9'));
        bool len_form = w.size() == 6 && !w[4].empty() && w[4][0] >= '1' && w[4][0] <= '9';
        if (!seq_form || !len_form || !table_num(w[2], h.seq, 10) || !table_num(w[4], h.length, 10))
            return "a heads line is not six fields <row> <kind> <seq> <part> <length> <sha256>";
        h.row = w[0];
        h.kind = w[1];
        h.part = w[3];
        h.sha = w[5];
        out.push_back(h);
    }
    if (out.size() < 4)
        return "the heads entry holds no row";
    return heads_check(out, s);
}

std::string sony_version(const ModelSet& s)
{
    uint64_t top = 0;
    for (const HeadRow& h : s.heads)
        if (h.kind == "sony")
            top = std::max(top, h.seq);
    char b[24];
    snprintf(b, sizeof b, "%llu.%02llu", (unsigned long long)(top / 100), (unsigned long long)(top % 100));
    return b;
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

bool names_other(const std::string& path, const std::string& key, const std::string& mine)
{
    std::string text;
    if (read_file(path, text))
        for (const std::string& l : lines_of(text))
            if (head_word(l) == key && l.substr(std::min(l.size(), key.size() + 1)) != mine)
                return true;
    return false;
}

bool mtk_cut(const MtkError& e)
{
    return e.status == MtkStatus::Timeout || e.status == MtkStatus::Usb || e.status == MtkStatus::Short ||
           e.status == MtkStatus::Transfer || e.status == MtkStatus::Cut;
}

}

Flow::Step Flow::a30_step(const Seen& s)
{
    bool entry = s.kind == UnitKind::A30Download;
    if (kind_.empty()) {
        bool funeos = s.kind == UnitKind::A30Funeos || s.kind == UnitKind::A50Funeos;
        if (want_ == "a30-backup" && funeos)
            return told(Outcome::Stopped, "funeos_backup", kA30BackupFuneos, state_name());
        std::string why;
        if (!pending_start(why))
            return told(Outcome::Failed, "journal", why, state_name());
        std::string series = entry ? "" : a30_series(s.dev);
        if (want_ == "install") {
            std::string refused = a30_whole(series);
            if (!refused.empty())
                return told(Outcome::Failed, "release", refused, state_name());
        }
        start_flow(want_ != "install" ? want_ : funeos ? "a30-update" : "a30-install", series);
        if (!entry && !s.dev.serial.empty())
            j_.add("serial", s.dev.serial);
        if (!io_.folder.empty())
            j_.add("folder", io_.folder);
        if (j_.broken())
            return journal_failed();
    }
    if (!entry)
        return again();
    Mtk m(usb_, io_.clock, io_.log);
    MtkError e = m.open(s.dev);
    if (e.ok())
        e = m.load_da();
    if (!e.ok()) {
        bool opened = !m.id().empty();
        m.close();
        if (!opened)
            return open_failed(e.usb, s.dev, e.step);
        if (e.status == MtkStatus::Chip)
            return told(Outcome::Stopped, "other_device", kA30OtherDevice, state_name());
        return told(Outcome::Stopped, "no_session", fill(kA30NoSession, {mtk_error_text(e)}), state_name());
    }
    std::string why, key = a30_key(m.emmc().cid, why);
    if (key.empty())
        io_.log.line("a30 emmc cid " + hex(m.emmc().cid, kCidLen));
    Step w;
    bool begun =
        !key.empty() && a30_expect(key, w) && bind(key, w) && a30_labels(w) && a30_folder(w) && begin(s, "", w);
    bool ran = begun && j_.add("run", run_id_ + " " + unix_text());
    if (ran)
        w = a30_session(m);
    bool ended = m.finish().ok();
    if (ended)
        lost_at_ = usb_.lost;
    m.close();
    if (key.empty())
        w = told(Outcome::Stopped, "cid", why, state_name());
    else if (begun && !ran)
        w = journal_failed();
    if (!ended && !lost() && w.kind == 2)
        w.res.text += std::string(" ") + kA30NoEnd;
    return w;
}

bool Flow::a30_expect(const std::string& key, Step& w)
{
    std::string e = lower(j_.get("expect"));
    if (e.empty() || e == key || kA30Prefix + e == key)
        return true;
    io_.log.line("the player in download mode is not the one this run expects");
    w = told(Outcome::Stopped, "other_unit", kA30OtherUnit, state_name());
    return false;
}

bool Flow::a30_labels(Step& w)
{
    std::string seen = pending_.get("serial");
    bool any = false;
    a30_tied_ = false;
    for (const auto& l : j_.lines())
        if (l.first == "serial") {
            any = true;
            a30_tied_ = a30_tied_ || (!seen.empty() && label_tie(l.second, seen));
        }
    if (seen.empty() || !any || a30_tied_)
        return true;
    io_.log.line("the serial read before download mode is not one this player's journal holds");
    w = told(Outcome::Stopped, "other_unit", kA30OtherUnit, state_name());
    return false;
}

bool Flow::a30_folder(Step& w)
{
    std::string base = base_folder();
    if (!names_other(path_join(base, kJournalFile), "unit", key_) &&
        !names_other(path_join(base, "unit.txt"), "cid", key_.substr(strlen(kA30Prefix))))
        return true;
    io_.log.line(base + " holds the backup of another player");
    w = told(Outcome::Stopped, "folder", fill(kA30OtherFolder, {base}), state_name());
    return false;
}

Flow::Step Flow::a30_session(Mtk& m)
{
    char chip[48];
    snprintf(chip, sizeof chip, "0x%04x 0x%04x 0x%04x", m.chip().hw_code, m.chip().hw_version, m.chip().sw_version);
    a30_chip_ = chip;
    a30_set_.clear();
    a30_class_.clear();
    if (!j_.add("chip", a30_chip_))
        return journal_failed();
    a30_cleanup();
    std::string unit = path_join(folder_, "unit.txt");
    if (!a30_unit())
        return told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {unit}), state_name());
    Step w;
    if (!a30_guard(m, w))
        return w;
    if (!a30_unit())
        return told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {unit}), state_name());
    bool install = kind_ == "a30-install", update = kind_ == "a30-update";
    if (!install && !update && kind_ != "a30-backup")
        return told(Outcome::Stopped, "not_built", kA30NotBuilt, state_name());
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
    std::vector<std::string> parts;
    uint64_t need = kSpaceSpare;
    for (const LayoutRow& x : set.layout) {
        bool stock = std::find(set.stock.begin(), set.stock.end(), x.name) != set.stock.end();
        if (x.sized && x.start < set.hi && (stock || !update)) {
            parts.push_back(x.name);
            need += x.size + kListLine;
            if (x.name == kWindowed)
                need += (x.size / kPartChunk + 1) * kWindowLine + kListLine;
        }
    }
    for (bool read = false; !space_gate(need, read, why);) {
        if (!read)
            return told(Outcome::Stopped, "folder", fill(kA30RoomUnread, {folder_, why}), state_name());
        if (lost())
            return reconnect();
        if (io_.ui.cancelled())
            return cancelled();
        nap(kSpaceMs);
    }
    if (install && a30_ask_) {
        std::string ser = j_.get("nvp_serial"), tail = key_.substr(key_.size() - 4);
        if (!io_.ui.ask(Ask::Erase, fill(kA30EraseAgain, {tail, ser == "unread" ? "not read" : ser})))
            return cancelled();
        if (!j_.add("asked", "erase"))
            return journal_failed();
    }
    std::string sub = utc_stamp(io_.clock.unix_s()), dir = path_join(folder_, sub);
    if (file_exists(dir))
        return told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {dir}), state_name());
    if (!j_.add("sub", dir))
        return journal_failed();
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
    const char* kind = pending_.get("serial").empty() && pending_.get("series").empty() ? kA30KindHolds
                                                                                          : kA30KindDiffers;
    const HeadRow* sony = heads_row(set.heads, "sony", set, dir, sums, seen);
    const HeadRow* fune = sony ? nullptr : heads_row(rel, "funeos", set, dir, sums, seen);
    if (!j_.add("heads", sony ? sony->row : fune ? fune->row : "unknown"))
        return journal_failed();
    if (update) {
        if (!j_.add("before", "saved " + sub))
            return journal_failed();
        if (sony)
            return stop("other_kind", fill(kind, {"Sony's firmware"}));
        if (!fune)
            return stop("unknown_head", kA30FuneosUnlisted);
        if (fune->seq >= r->seq)
            return stop("newer", kA30FuneosNewer);
        return told(Outcome::Stopped, "not_built", kA30NotBuilt, state_name());
    }
    std::string kept = sony ? a30_kept(sums) : "";
    if (!kept.empty() && !drop_set(dir))
        io_.log.line("the new set " + dir + " stays beside the kept " + kept);
    if (!j_.add(sony ? "stock" : "backup", (kept.empty() ? "saved " + sub : "kept " + kept)))
        return journal_failed();
    if (!a30_unit())
        io_.log.line("cannot write " + unit);
    std::string held = kept.empty() ? dir : path_join(folder_, kept);
    if (kind_ == "a30-backup") {
        if (!j_.add("stop", "backup_only"))
            return journal_failed();
        return done("backup_only", fill(kept.empty() ? kA30BackupDone : kA30BackupKept, {held}));
    }
    if (fune)
        return stop("other_kind", fill(kind, {"funeOS"}));
    if (!sony)
        return stop("unknown_head", fill(kA30UnknownSony, {held, sony_version(set)}));
    return told(Outcome::Stopped, "not_built", kA30NotBuilt, state_name());
}

bool Flow::a30_guard(Mtk& m, Step& w)
{
    std::string why;
    const ModelTable& t = model_table(why);
    if (!why.empty()) {
        w = fail(fill(kA30Table, {why}));
        return false;
    }
    const MtkEmmc& em = m.emmc();
    io_.log.say("a30 emmc status %08x, user area %llu, emmc cid %s, firmware %s", em.status,
                (unsigned long long)em.ua_size, hex(em.cid, sizeof em.cid).c_str(),
                hex(em.fw_version, sizeof em.fw_version).c_str());
    std::vector<std::pair<const NvpNode*, std::vector<uint8_t>>> nodes;
    auto refuse = [&](const std::string& key, const std::vector<std::string>& values, const std::string& text) {
        for (const auto& n : nodes)
            io_.log.line(std::string("a30 nvp ") + n.first->name + " " + hex(n.second.data(), n.second.size()));
        for (const std::string& v : values)
            j_.add(key, v);
        w = told(Outcome::Stopped, "model", text, state_name());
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
        return refuse("layout", differ, kA30NotModel);
    auto band = std::find_if(t.classes.begin(), t.classes.end(),
                             [&](const SizeClass& x) { return em.ua_size >= x.lo && em.ua_size < x.hi; });
    if (band == t.classes.end())
        return refuse("model", {"differ user_area"}, kA30NotModel);
    const LayoutRow& contents = *std::find_if(matched[0]->layout.begin(), matched[0]->layout.end(),
                                              [](const LayoutRow& x) { return !x.sized; });
    if (band->sectors > (em.ua_size - std::min(em.ua_size, contents.start)) / kSector)
        return refuse("model", {"differ contents"}, kA30NotModel);
    const LayoutRow& nvp = *matched[0]->row("nvp");
    std::vector<uint8_t> tab;
    if (!a30_read(m, nvp.start + kNvpTable, kNvpTable, "nvp", tab, w))
        return false;
    for (const NvpNode& n : kNodes) {
        size_t at = n.area * 0x200 + n.index * 2;
        uint32_t cl = (uint32_t)tab[at] | (uint32_t)tab[at + 1] << 8;
        std::vector<uint8_t> bytes(n.size, 0xff);
        if (cl && (cl <= 3 || cl >= nvp.size / kNvpCluster))
            return refuse("model", {std::string("differ nvp ") + n.name}, kA30NotModel);
        if (cl && !a30_read(m, nvp.start + (uint64_t)cl * kNvpCluster, kSector, "nvp", bytes, w))
            return false;
        bytes.resize(n.size);
        nodes.push_back({&n, bytes});
    }
    const std::vector<uint8_t>& mid = nodes[0].second;
    const std::vector<uint8_t>& fpi = nodes[2].second;
    uint32_t id = le32(mid.data());
    auto own = std::find_if(t.sets.begin(), t.sets.end(), [&](const ModelSet& x) { return x.mid == id >> 8; });
    if (own == t.sets.end() || (id & 0xff) != band->mid)
        return refuse("model", {"differ mid"}, kA30NotModel);
    size_t len = own->fpi.size();
    if (len > fpi.size() || memcmp(fpi.data(), own->fpi.data(), len) != 0 || (len < fpi.size() && fpi[len] != 0))
        return refuse("model", {"differ fpi"}, kA30NotModel);
    size_t at = (size_t)(own - t.sets.begin());
    if (std::find(matched.begin(), matched.end(), &*own) == matched.end())
        return refuse("layout", {differ[at]}, kA30NotModel);
    const LayoutRow* mine = own->row("nvp");
    if (mine->start != nvp.start || mine->size != nvp.size)
        return refuse("model", {"differ nvp"}, kA30NotModel);
    if (std::find(own->classes.begin(), own->classes.end(), band->name) == own->classes.end())
        return refuse("model", {"differ class"}, kA30NotModel);
    std::string want = j_.get("series");
    std::istringstream line(j_.get("release"));
    std::string sha, version;
    line >> sha >> version;
    if (!want.empty() && want != own->name)
        return refuse("model", {"differ series " + own->name},
                      kind_ != "a30-resume"
                          ? kA30OtherModel
                          : fill(kA30CutRelease, {journal_shown(version),
                                                  want == kA50Board.board ? kA50Board.file : kA30Board.file}));
    const A30Release* r = a30_release(own->name);
    const char* file = own->name == kA50Board.board ? kA50Board.file : kA30Board.file;
    bool needs = kind_ == "a30-install" || kind_ == "a30-update" || kind_ == "a30-resume";
    if (kind_ == "a30-resume" && (!r || r->sha_hex != sha)) {
        w = told(Outcome::Stopped, "other_release", fill(kA30CutRelease, {journal_shown(version), file}), state_name());
        return false;
    }
    if (needs && !r) {
        w = told(Outcome::Stopped, "release", fill(kA30NoRelease, {file}), state_name());
        return false;
    }
    std::string digits = ser_digits(nodes[1].second), serial = pending_.get("serial");
    bool fresh = !a30_tied_ && sony_serial(serial) && !digits.empty();
    if (fresh && serial.substr(7) != digits) {
        for (const auto& n : nodes)
            io_.log.line(std::string("a30 nvp ") + n.first->name + " " + hex(n.second.data(), n.second.size()));
        io_.log.line("the nvp serial differs from the serial read before download mode");
        w = told(Outcome::Stopped, "other_unit", kA30OtherUnit, state_name());
        return false;
    }
    a30_ask_ = !a30_tied_ && !fresh;
    a30_set_ = own->name;
    a30_class_ = band->name;
    bool ok = j_.add("layout", "ok " + a30_set_) && j_.add("model", "ok " + a30_set_ + " " + a30_class_) &&
              (j_.has("series") || j_.add("series", a30_set_)) &&
              j_.add("nvp_serial", digits.empty() ? "unread" : digits) &&
              ((kind_ != "a30-install" && kind_ != "a30-update") || j_.has("release") ||
               j_.add("release", r->sha_hex + " " + r->version));
    if (!ok)
        w = journal_failed();
    return ok;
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
    w = a30_read_failed(e, what);
    return false;
}

Flow::Step Flow::a30_read_failed(const MtkError& e, const std::string& what, const std::string& dir)
{
    if (mtk_cut(e) || lost())
        return reconnect();
    if (!dir.empty() && !drop_set(dir))
        io_.log.line("the unsaved set " + dir + " stays for the next run");
    return told(Outcome::Stopped, "read", fill(kA30ReadFailed, {what, mtk_error_text(e)}), state_name());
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
    if (!make_dirs(dir, true)) {
        w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {dir}), state_name());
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
            w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {img}), state_name());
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
            w = !e.ok() && s.ok ? a30_read_failed(e, p, dir)
                                : told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {img}), state_name());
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
                w = a30_read_failed(e, p, dir);
                return false;
            }
            if (second.end() != sha) {
                io_.log.line("a30 " + p + " read differently twice");
                if (!drop_set(dir))
                    io_.log.line("the unsaved set " + dir + " stays for the next run");
                w = told(Outcome::Stopped, "read_twice", fill(kA30ReadTwice, {p}), state_name());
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
            w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {path}), state_name());
            return false;
        }
        windows = hex(h, sizeof h) + " " + kWindows + "\nbytes " + kWindows + " " + std::to_string(s.rows.size());
        windows += "\n";
    }
    std::string path = path_join(dir, list);
    if (!write_file(path, text + windows, true)) {
        w = told(Outcome::Stopped, "folder", fill(kA30SaveFailed, {path}), state_name());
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
        if (same)
            return sub;
    }
    return "";
}

bool Flow::a30_unit()
{
    const char* const keys[] = {"chip", "cid", "series", "class", "set"};
    std::string path = path_join(folder_, "unit.txt"), old, text;
    std::vector<std::string> v = {a30_chip_, key_.substr(strlen(kA30Prefix)), a30_set_, a30_class_, ""};
    for (const auto& l : j_.lines()) {
        std::istringstream in(l.second);
        std::string word, a, b;
        in >> word >> a >> b;
        if (l.first == "stock" && (word == "saved" || word == "kept"))
            v[4] = a;
        if (a30_set_.empty() && l.first == "model" && word == "ok") {
            v[2] = a;
            v[3] = b;
        }
    }
    if (read_file(path, old))
        for (const std::string& l : lines_of(old)) {
            std::string k = head_word(l), val = l.size() > k.size() ? l.substr(k.size() + 1) : "";
            if (k == "cid" && val != v[1]) {
                io_.log.line(path + " names another player; it stays as it is");
                return true;
            }
            for (size_t i = 2; i < v.size(); i++)
                if (k == keys[i] && v[i].empty())
                    v[i] = val;
        }
    for (size_t i = 0; i < v.size(); i++)
        if (!v[i].empty())
            text += std::string(keys[i]) + " " + v[i] + "\n";
    return make_dirs(folder_, true) && write_file(path, text, true);
}

void Flow::a30_cleanup()
{
    std::vector<std::string> names;
    if (folder_.empty() || !list_dir(folder_, names))
        return;
    for (const std::string& n : names) {
        std::string dir = path_join(folder_, n);
        bool made = false, named = false;
        for (const auto& l : j_.lines()) {
            std::istringstream in(l.second);
            std::string word, sub;
            in >> word >> sub;
            made = made || (l.first == "sub" && l.second == dir);
            named = named || ((l.first == "stock" || l.first == "backup" || l.first == "before") && sub == n);
        }
        std::vector<std::string> files;
        if (!stamp_form(n) || named || is_link(dir) || !list_dir(dir, files))
            continue;
        if (!made)
            io_.log.line("the set " + dir + " stays: this player's journal did not make it");
        else
            io_.log.line(drop_set(dir) ? "removed the unsaved set " + dir
                                       : "the unsaved set " + dir + " stays: it holds other files");
    }
}

std::string Flow::a30_whole(const std::string& series)
{
    struct File {
        const A30Release* head;
        const std::string& why;
        const UptBoard& board;
        A30Release& whole;
    };
    File files[] = {{io_.release_a30, io_.a30_why, kA30Board, a30_rel_},
                    {io_.release_a50, io_.a50_why, kA50Board, a50_rel_}};
    std::string names, refused;
    bool any = false;
    for (File& f : files) {
        if (!series.empty() && series != f.board.board)
            continue;
        names += (names.empty() ? "" : " or ") + std::string(f.board.file);
        if (!f.head) {
            if (!f.why.empty() && refused.empty())
                refused = fill(kA30ReleaseBad, {f.board.file, f.why, rerun_word()});
            continue;
        }
        wait_line(std::string("Checking ") + f.board.file + ".");
        std::string why = release_check(f.head->dir, release_policy(), f.board, f.whole);
        if (why.empty()) {
            any = true;
            continue;
        }
        io_.log.line(why + "; the " + f.board.label + " series is off for this run");
        if (refused.empty())
            refused = fill(kA30ReleaseBad, {f.whole.upt, why, rerun_word()});
    }
    return any ? "" : !refused.empty() ? refused : fill(kA30NoRelease, {names});
}

const A30Release* Flow::a30_release(const std::string& series) const
{
    bool a50 = series == kA50Board.board;
    const A30Release& r = a50 ? a50_rel_ : a30_rel_;
    const UptBoard& b = a50 ? kA50Board : kA30Board;
    return (a50 || series == kA30Board.board) && r.whole && r.board == &b ? &r : nullptr;
}

bool Flow::a30_mode(bool wrote, Step& w)
{
    bool resume = kind_ != "a30-restore" && kind_ != "a30-backup" && wrote;
    std::istringstream line(j_.get("release"));
    std::string sha, version, last = j_.flow(), series = j_.get("series"), code, why;
    line >> sha >> version;
    if (kind_ == "a30-backup" && wrote) {
        bool restore = last == "a30-restore";
        code = restore ? "restore_cut" : "install_cut";
        why = restore ? fill(kA30RestoreCut, {"back it up"}) : kA30BackupCut;
    } else if (resume && last != "a30-install" && last != "a30-update") {
        code = "restore_cut";
        why = fill(kA30RestoreCut, {"install funeOS"});
    } else if (resume && !sha_form(sha)) {
        code = "release_unread";
        why = kA30CutUnread;
        io_.log.line("the cut flow's release line reads '" + journal_shown(j_.get("release")) + "'");
    } else if (resume && pending_.has("series") && head_word(pending_.get("release")) != sha) {
        code = "other_release";
        std::string file = series == kA50Board.board   ? kA50Board.file
                           : series == kA30Board.board ? kA30Board.file
                                                       : "a30.upg or a50.upg";
        why = fill(kA30CutRelease, {journal_shown(version), file});
    }
    if (!why.empty()) {
        w = told(Outcome::Stopped, code, why, state_name());
        return false;
    }
    if (resume)
        kind_ = "a30-resume";
    return true;
}

std::string Flow::a30_state() const
{
    if (j_.has("done"))
        return j_.flow() == "a30-restore" ? kA30StateSony : kA30StateFuneos;
    if (head_word(j_.get("stop")) == "rolled_back")
        return kA30StateBack;
    if (journal_broken(j_) || j_.has("write") || j_.has("rollback"))
        return kA30StateCut;
    return "Nothing on the player was changed.";
}

}
