#include "m500fit.h"

#include <algorithm>
#include <cstring>
#include <elf.h>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <zlib.h>

namespace fd {

namespace {

constexpr std::string_view kTableMagic = "FNKSUM01", kVendorMagic = "VNDRBOOT";
constexpr std::string_view kModuleDir = "lib/modules/", kLoadList = "lib/modules/modules.load.recovery";
constexpr size_t kPageMin = 4096, kPageMax = 65536;
constexpr size_t kHeadV3 = 2112, kHeadV4 = 2128, kFragment = 108, kFragments = 16;
constexpr size_t kUnpackedMax = 64u << 20;
constexpr uint32_t kLz4Legacy = 0x184c2102;
constexpr size_t kLz4Block = 8u << 20;
constexpr size_t kCpioHead = 110, kCpioName = 4096, kCpioFields = 13;
constexpr uint32_t kTypeMask = 0170000, kTypeFile = 0100000;
constexpr size_t kVersion = 64, kVersionName = 56;
constexpr size_t kNamed = 5, kNameShown = 64;

struct Spare {
    std::string_view file;
    const char* why;
};

constexpr Spare kSpares[] = {
    {"sw7203_charger.ko", "no device tree of the M500 names its chip, only those of the HiBy R6IV do"},
};

uint32_t le32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

size_t up(size_t n, size_t to) { return (n + to - 1) / to * to; }

bool starts(std::string_view s, std::string_view head) { return s.substr(0, head.size()) == head; }

bool ends(std::string_view s, std::string_view tail)
{
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

bool zeros(const uint8_t* p, size_t n)
{
    return std::all_of(p, p + n, [](uint8_t b) { return b == 0; });
}

std::string shown(std::string_view s)
{
    std::string out(s.substr(0, kNameShown));
    for (char& c : out) {
        bool plain = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
                     c == '.' || c == '-' || c == '/';
        c = plain ? c : '?';
    }
    return out;
}

std::string_view base(std::string_view path) { return path.substr(path.rfind('/') + 1); }

class KernelSums {
public:
    bool parse(const std::string& raw)
    {
        std::string_view s = raw;
        if (!starts(s, kTableMagic) || s.size() < kTableMagic.size() + 4)
            return false;
        size_t count = le32((const uint8_t*)s.data() + kTableMagic.size());
        s.remove_prefix(kTableMagic.size() + 4);
        if (!word(s, form_) || form_.empty())
            return false;
        while (!s.empty()) {
            std::string_view name;
            if (!word(s, name) || name.empty() || s.size() < 4 || (!rows_.empty() && name <= rows_.back().first))
                return false;
            rows_.emplace_back(name, le32((const uint8_t*)s.data()));
            s.remove_prefix(4);
        }
        return count && rows_.size() == count;
    }

    const uint32_t* of(std::string_view name) const
    {
        auto it = std::lower_bound(rows_.begin(), rows_.end(), name,
                                   [](const auto& r, std::string_view n) { return r.first < n; });
        return it != rows_.end() && it->first == name ? &it->second : nullptr;
    }

    std::string_view form() const { return form_; }

private:
    static bool word(std::string_view& s, std::string_view& out)
    {
        size_t e = s.find('\0');
        if (e == s.npos)
            return false;
        out = s.substr(0, e);
        s.remove_prefix(e + 1);
        return true;
    }

    std::string_view form_;
    std::vector<std::pair<std::string_view, uint32_t>> rows_;
};

struct Unpacked {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
};

bool lz4_length(const uint8_t*& s, const uint8_t* end, size_t& len)
{
    if (len != 15)
        return true;
    uint8_t b = 255;
    while (b == 255) {
        if (s == end)
            return false;
        b = *s++;
        len += b;
    }
    return true;
}

bool lz4_block(const uint8_t* s, size_t n, uint8_t* out, size_t room, size_t& made)
{
    const uint8_t* end = s + n;
    size_t at = 0;
    while (s < end) {
        uint8_t token = *s++;
        size_t plain = token >> 4, again = token & 15;
        if (!lz4_length(s, end, plain) || plain > (size_t)(end - s) || plain > room - at)
            return false;
        memcpy(out + at, s, plain);
        s += plain;
        at += plain;
        if (s == end) {
            made = at;
            return true;
        }
        if (end - s < 2)
            return false;
        size_t back = s[0] | (size_t)s[1] << 8;
        s += 2;
        if (!lz4_length(s, end, again) || !back || back > at || again + 4 > room - at)
            return false;
        for (again += 4; again; again--, at++)
            out[at] = out[at - back];
    }
    return false;
}

std::string unlz4(const uint8_t* p, size_t n, Unpacked& out)
{
    size_t block = 0;
    for (size_t at = 4; at < n;) {
        if (n - at < 4)
            return zeros(p + at, n - at) ? "" : "lz4 data cut after block " + std::to_string(block);
        size_t size = le32(p + at);
        at += 4;
        if (size == kLz4Legacy)
            continue;
        if (!size)
            return zeros(p + at, n - at) ? "" : "lz4 data goes on behind its end";
        block++;
        if (size > n - at)
            return "lz4 block " + std::to_string(block) + " is cut";
        size_t made = 0;
        if (!lz4_block(p + at, size, out.data.get() + out.size, std::min(kLz4Block, kUnpackedMax - out.size), made))
            return "lz4 block " + std::to_string(block) + " does not unpack";
        out.size += made;
        at += size;
    }
    return block ? "" : "lz4 data has no block";
}

std::string gunzip(const uint8_t* p, size_t n, Unpacked& out)
{
    z_stream z{};
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return "gzip did not start";
    z.next_in = const_cast<Bytef*>(p);
    z.avail_in = (uInt)n;
    z.next_out = out.data.get() + out.size;
    z.avail_out = (uInt)(kUnpackedMax - out.size);
    bool ok = inflate(&z, Z_FINISH) == Z_STREAM_END && zeros(z.next_in, z.avail_in);
    out.size += z.total_out;
    inflateEnd(&z);
    return ok ? "" : "gzip data does not unpack";
}

struct Entry {
    const uint8_t* data = nullptr;
    size_t size = 0;
    bool file = false;
};

using Entries = std::map<std::string_view, Entry>;

bool hex8(const uint8_t* p, uint32_t& v)
{
    v = 0;
    for (int i = 0; i < 8; i++) {
        uint8_t c = p[i];
        uint32_t d = c >= '0' && c <= '9'   ? c - '0'
                     : c >= 'a' && c <= 'f' ? c - 'a' + 10
                     : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                            : 16;
        if (d > 15)
            return false;
        v = v << 4 | d;
    }
    return true;
}

std::string read_cpio(const uint8_t* p, size_t n, Entries& out)
{
    bool over = true, any = false;
    for (size_t at = 0; at < n;) {
        if (over && !p[at]) {
            at++;
            continue;
        }
        std::string where = "cpio entry at " + std::to_string(at);
        uint32_t f[kCpioFields] = {};
        bool ok = n - at >= kCpioHead && (!memcmp(p + at, "070701", 6) || !memcmp(p + at, "070702", 6));
        for (size_t i = 0; ok && i < kCpioFields; i++)
            ok = hex8(p + at + 6 + 8 * i, f[i]);
        if (!ok)
            return where + " has no newc header";
        uint32_t mode = f[1], links = f[4], size = f[6], name = f[11];
        size_t from = at + kCpioHead;
        if (!name || name > kCpioName || name > n - from || p[from + name - 1])
            return where + " has a bad name";
        std::string_view path((const char*)p + from, name - 1);
        size_t body = up(from + name, 4);
        if (body > n || size > n - body)
            return where + " is cut";
        at = up(body + size, 4);
        over = path == "TRAILER!!!";
        if (over)
            continue;
        any = true;
        out[path] = Entry{p + body, size, (mode & kTypeMask) == kTypeFile && links <= 1};
    }
    return !over ? "cpio data has no end" : any ? "" : "cpio data is empty";
}

std::string read_vendor(const uint8_t* p, size_t n, Unpacked& raw, Entries& out)
{
    if (n < kPageMin || memcmp(p, kVendorMagic.data(), kVendorMagic.size()))
        return "no vendor_boot header";
    uint32_t version = le32(p + 8), head = le32(p + 2096);
    size_t page = le32(p + 12), packed = le32(p + 24);
    if (version != 3 && version != 4)
        return "vendor_boot header version " + std::to_string(version);
    if (page < kPageMin || page > kPageMax || (page & (page - 1)) || head != (version == 3 ? kHeadV3 : kHeadV4))
        return "vendor_boot header of another form";
    size_t at = up(head, page);
    if (at > n || packed > n - at || !packed)
        return "ramdisk of " + std::to_string(packed) + " bytes does not fit its partition";
    std::vector<std::pair<size_t, size_t>> parts = {{0, packed}};
    if (version == 4) {
        size_t table = le32(p + 2112), count = le32(p + 2116), each = le32(p + 2120);
        size_t from = at + up(packed, page) + up(le32(p + 2100), page);
        if (!count || count > kFragments || each < kFragment || each > kPageMin || table != count * each || from > n ||
            table > n - from)
            return "ramdisk table of another form";
        parts.clear();
        for (size_t i = 0; i < count; i++) {
            const uint8_t* e = p + from + i * each;
            size_t size = le32(e), off = le32(e + 4);
            if (!size || size > packed || off > packed - size)
                return "ramdisk " + std::to_string(i + 1) + " lies outside the ramdisks";
            parts.emplace_back(off, size);
        }
    }
    for (const auto& [off, size] : parts) {
        const uint8_t* s = p + at + off;
        size_t from = raw.size;
        std::string why = size > 4 && le32(s) == kLz4Legacy          ? unlz4(s, size, raw)
                          : size > 2 && s[0] == 0x1f && s[1] == 0x8b ? gunzip(s, size, raw)
                                                                     : "ramdisk packed in an unknown way";
        if (why.empty())
            why = read_cpio(raw.data.get() + from, raw.size - from, out);
        if (!why.empty())
            return why;
    }
    return "";
}

struct Module {
    std::string_view file, form;
    std::vector<std::pair<std::string_view, uint64_t>> wants;
    std::vector<std::pair<std::string_view, uint32_t>> gives;
    std::vector<std::string_view> open, loose;
    bool sums = false;
};

bool text_at(std::string_view tab, size_t at, std::string_view& out)
{
    size_t e = at < tab.size() ? tab.find('\0', at) : tab.npos;
    if (e == tab.npos)
        return false;
    out = tab.substr(at, e - at);
    return true;
}

const char* read_versions(std::string_view s, Module& m)
{
    if (s.size() % kVersion)
        return "a cut table of sums";
    m.sums = true;
    for (; !s.empty(); s.remove_prefix(kVersion)) {
        const uint8_t* e = (const uint8_t*)s.data();
        std::string_view name;
        if (!text_at(s.substr(kVersion - kVersionName, kVersionName), 0, name) || name.empty())
            return "a bad name in its sums";
        m.wants.emplace_back(name, le32(e) | (uint64_t)le32(e + 4) << 32);
    }
    return nullptr;
}

const char* read_symbols(std::string_view s, std::string_view names, Module& m)
{
    constexpr std::string_view kSum = "__crc_", kExport = "__ksymtab_";
    std::unordered_map<std::string_view, uint32_t> sums;
    std::vector<std::string_view> exports;
    if (s.size() % sizeof(Elf64_Sym))
        return "a cut symbol table";
    for (; !s.empty(); s.remove_prefix(sizeof(Elf64_Sym))) {
        Elf64_Sym y;
        memcpy(&y, s.data(), sizeof y);
        std::string_view name;
        if (!text_at(names, y.st_name, name))
            return "a bad symbol name";
        int bind = ELF64_ST_BIND(y.st_info);
        if (name.empty())
            continue;
        if (y.st_shndx == SHN_UNDEF)
            (bind == STB_WEAK ? m.loose : m.open).push_back(name);
        else if (starts(name, kSum) && y.st_shndx == SHN_ABS)
            sums[name.substr(kSum.size())] = (uint32_t)y.st_value;
        else if (starts(name, kExport))
            exports.push_back(name.substr(kExport.size()));
    }
    for (std::string_view name : exports) {
        auto it = sums.find(name);
        if (it == sums.end())
            return "an export with no sum";
        m.gives.emplace_back(name, it->second);
    }
    return nullptr;
}

const char* read_module(const uint8_t* p, size_t n, Module& m)
{
    Elf64_Ehdr h;
    if (n < sizeof h)
        return "no module";
    memcpy(&h, p, sizeof h);
    if (memcmp(h.e_ident, ELFMAG, SELFMAG) || h.e_ident[EI_CLASS] != ELFCLASS64 ||
        h.e_ident[EI_DATA] != ELFDATA2LSB || h.e_type != ET_REL || h.e_machine != EM_AARCH64 ||
        h.e_shentsize != sizeof(Elf64_Shdr))
        return "no module for this processor";
    if (h.e_shoff > n || h.e_shnum > (n - h.e_shoff) / sizeof(Elf64_Shdr) || h.e_shstrndx >= h.e_shnum)
        return "a cut section table";
    std::vector<Elf64_Shdr> s(h.e_shnum);
    memcpy(s.data(), p + h.e_shoff, s.size() * sizeof(Elf64_Shdr));
    for (const Elf64_Shdr& x : s)
        if (x.sh_type != SHT_NOBITS && (x.sh_offset > n || x.sh_size > n - x.sh_offset))
            return "a section past its end";
    auto bytes = [&](const Elf64_Shdr& x) {
        return x.sh_type == SHT_NOBITS ? std::string_view()
                                       : std::string_view((const char*)p + x.sh_offset, (size_t)x.sh_size);
    };
    std::string_view names = bytes(s[h.e_shstrndx]);
    bool symbols = false;
    for (const Elf64_Shdr& x : s) {
        std::string_view name, all = bytes(x);
        const char* why = nullptr;
        if (x.sh_type == SHT_NULL)
            continue;
        if (!text_at(names, x.sh_name, name))
            return "a bad section name";
        if (name == "__versions" && !m.sums)
            why = read_versions(all, m);
        else if (x.sh_type == SHT_SYMTAB && !symbols) {
            symbols = true;
            why = x.sh_link < s.size() ? read_symbols(all, bytes(s[x.sh_link]), m) : "a symbol table with no names";
        } else if (name == ".modinfo" && m.form.empty()) {
            constexpr std::string_view kForm = "vermagic=";
            std::string_view row;
            for (size_t at = 0; m.form.empty() && text_at(all, at, row); at += row.size() + 1)
                if (starts(row, kForm))
                    m.form = row.substr(std::min(row.find(' '), row.size()));
        }
        if (why)
            return why;
    }
    return symbols ? nullptr : "no symbol table";
}

struct Tally {
    const char* what;
    size_t n = 0;
    std::vector<std::string> names = {};

    void add(std::string_view file, std::string_view symbol = {})
    {
        if (n++ < kNamed)
            names.push_back(symbol.empty() ? shown(base(file)) : shown(symbol) + " in " + shown(base(file)));
    }
};

using Gifts = std::unordered_map<std::string_view, uint32_t>;

FitResult told(Fit fit, std::string why)
{
    FitResult r;
    r.fit = fit;
    r.why = std::move(why);
    return r;
}

}

FitResult vendor_fits(const uint8_t* img, size_t size, const std::string& kernel, const std::vector<FitFile>& own)
{
    KernelSums sums;
    if (!sums.parse(kernel))
        return told(Fit::Fault, "our kernel's sums are not read");
    std::vector<Module> ours;
    for (const FitFile& f : own) {
        Module m;
        m.file = f.name;
        if (const char* why = read_module((const uint8_t*)f.data.data(), f.data.size(), m))
            return told(Fit::Fault, "our " + f.name + ": " + why);
        ours.push_back(std::move(m));
    }

    Unpacked raw;
    raw.data.reset(new (std::nothrow) uint8_t[kUnpackedMax]);
    if (!raw.data)
        return told(Fit::Fault, "no memory for the ramdisk");
    Entries files;
    std::string why = read_vendor(img, size, raw, files);
    if (!why.empty())
        return told(Fit::No, why);

    FitResult r;
    r.own = ours.size();
    std::set<std::string_view> left_out;
    for (const Module& m : ours)
        left_out.insert(m.file);
    for (const Spare& s : kSpares)
        left_out.insert(s.file);
    std::vector<Module> set;
    for (const auto& [path, e] : files) {
        if (!ends(path, ".ko"))
            continue;
        if (left_out.count(base(path))) {
            auto s = std::find_if(std::begin(kSpares), std::end(kSpares),
                                  [name = base(path)](const Spare& x) { return x.file == name; });
            r.notes.push_back(shown(base(path)) + " not checked, " +
                              (s != std::end(kSpares) ? s->why : "our own copy is loaded in its place"));
            continue;
        }
        Module m;
        m.file = path;
        const char* bad = e.file ? read_module(e.data, e.size, m) : "no plain file";
        if (bad)
            return told(Fit::No, shown(path) + ": " + bad);
        r.sums += m.wants.size();
        set.push_back(std::move(m));
    }
    r.mods = set.size();
    auto list = files.find(kLoadList);
    if (set.empty() || list == files.end() || !list->second.file || !list->second.size)
        return told(Fit::No, set.empty() ? "no modules in the ramdisk" : "no " + std::string(kLoadList));

    Tally kern{"symbols with another sum than our kernel's"}, peer{"symbols with another sum than their module's"},
        nobody{"symbols that nobody exports"}, twice{"symbols exported twice"},
        form{"modules for a kernel of another form"}, bare{"modules with no sums"},
        gone{"modules of the load list not in the ramdisk"}, ours_sum{"symbols of our modules with another sum"},
        ours_open{"symbols of our modules that nobody exports"}, ours_twice{"symbols that our modules export too"};

    std::string_view lines((const char*)list->second.data, list->second.size);
    while (!lines.empty()) {
        size_t e = std::min(lines.find('\n'), lines.size());
        std::string_view line = lines.substr(0, e);
        lines.remove_prefix(std::min(e + 1, lines.size()));
        if (line.empty() || left_out.count(line))
            continue;
        auto it = files.find(std::string(kModuleDir) + std::string(line));
        if (it == files.end() || !it->second.file)
            gone.add(line);
    }

    Gifts gifts, own_gifts;
    for (const Module& m : set)
        for (const auto& [name, sum] : m.gives)
            if (sums.of(name) || !gifts.emplace(name, sum).second)
                twice.add(m.file, name);
    for (const Module& m : ours)
        for (const auto& [name, sum] : m.gives)
            if (sums.of(name) || gifts.count(name) || !own_gifts.emplace(name, sum).second)
                ours_twice.add(m.file, name);

    auto check = [&](const Module& m, const Gifts* more, Tally& off_kernel, Tally& off_peer, Tally& open) {
        auto sum_of = [&](std::string_view name, bool& from_kernel) -> const uint32_t* {
            const uint32_t* k = sums.of(name);
            from_kernel = k != nullptr;
            if (k)
                return k;
            for (const Gifts* from : {(const Gifts*)&gifts, more}) {
                if (!from)
                    continue;
                auto it = from->find(name);
                if (it != from->end())
                    return &it->second;
            }
            return nullptr;
        };
        bool from_kernel = false;
        if (!m.sums)
            bare.add(m.file);
        if (m.form != sums.form())
            form.add(m.file);
        for (const auto& [name, sum] : m.wants) {
            const uint32_t* have = sum_of(name, from_kernel);
            if (have && *have != sum)
                (from_kernel ? off_kernel : off_peer).add(m.file, name);
            else if (!have && std::find(m.loose.begin(), m.loose.end(), name) == m.loose.end())
                open.add(m.file, name);
        }
        for (std::string_view name : m.open) {
            if (!sum_of(name, from_kernel) &&
                std::find_if(m.wants.begin(), m.wants.end(), [&](const auto& w) { return w.first == name; }) ==
                    m.wants.end())
                open.add(m.file, name);
        }
    };
    for (const Module& m : set)
        check(m, nullptr, kern, peer, nobody);
    for (const Module& m : ours)
        check(m, &own_gifts, ours_sum, ours_sum, ours_open);

    size_t left = kNamed;
    for (const Tally* t : {&ours_sum, &ours_open, &ours_twice, &kern, &peer, &nobody, &twice, &form, &bare, &gone}) {
        if (!t->n)
            continue;
        r.why += (r.why.empty() ? "" : ", ") + std::to_string(t->n) + " " + t->what;
        for (size_t i = 0; i < t->names.size() && left; i++, left--)
            r.why += (i ? ", " : ": ") + t->names[i];
    }
    r.fit = r.why.empty() ? Fit::Yes : Fit::No;
    return r;
}

}
