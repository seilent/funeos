#include "stock.h"

#include <sstream>

namespace fd::inst {

namespace {

constexpr const char* kTested = "icx1293_000";

const char kBuiltin[] =
#include "stock.inc"
    ;

struct Fixed {
    const char* name;
    uint64_t bytes;
};

constexpr Fixed kRelock[] = {{"vbmeta", 4096},           {"boot", 50331648},     {"dtbo", 4194304},
                             {"system", 3145728000ull}, {"vendor", 209715200}, {"bootloader", 6963200}};

bool md5_text(const std::string& s)
{
    if (s.size() != 32)
        return false;
    for (char c : s)
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
            return false;
    return true;
}

bool number(const std::string& s, uint64_t& out)
{
    if (s.empty() || s.size() > 19)
        return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (uint64_t)(c - '0');
    }
    out = v;
    return true;
}

bool version_text(const std::string& s)
{
    bool digit = false, dot = false;
    for (char c : s) {
        if (c == '.') {
            if (!digit)
                return false;
            dot = true;
            digit = false;
        } else if (c >= '0' && c <= '9') {
            digit = true;
        } else {
            return false;
        }
    }
    return digit && dot;
}

const Fixed* relock_fixed(const std::string& name)
{
    for (const Fixed& f : kRelock)
        if (name == f.name)
            return &f;
    return nullptr;
}

std::string image_row(StockImage& img, const std::vector<std::string>& w, uint64_t bytes)
{
    if (w.size() != 3 && w.size() != 4)
        return "want <model> " + w[1] + " <md5> [bytes]";
    if (!img.md5.empty())
        return "a second " + w[1] + " row";
    if (!md5_text(w[2]))
        return "bad md5 " + w[2];
    uint64_t n = bytes;
    if (w.size() == 4 && (!number(w[3], n) || n != bytes))
        return w[1] + " of " + w[3] + " bytes, want " + std::to_string(bytes);
    img.md5 = w[2];
    img.bytes = bytes;
    return "";
}

std::string row(StockModel& m, const std::vector<std::string>& w)
{
    const std::string& kind = w[1];
    if (kind == "version") {
        if (w.size() != 3 || !version_text(w[2]))
            return "want <model> version <n.n.n>";
        if (!m.version.empty())
            return "a second version row";
        m.version = w[2];
        return "";
    }
    if (kind == "m4_os.img")
        return image_row(m.m4_os, w, kM4osBytes);
    if (kind == "vendor.img")
        return image_row(m.vendor, w, kVendorBytes);
    if (kind == "also") {
        if (w.size() != 6 || !version_text(w[2]) || !md5_text(w[3]) || !md5_text(w[4]) || !md5_text(w[5]))
            return "want <model> also <n.n.n> <vbmeta md5> <m4_os.img md5> <vendor.img md5>";
        m.also.push_back({w[2], w[3], w[4], w[5]});
        return "";
    }
    if (kind == "relock") {
        uint64_t n = 0;
        if (w.size() != 5 || !number(w[3], n) || !md5_text(w[4]))
            return "want <model> relock <name> <bytes> <md5>";
        const Fixed* f = relock_fixed(w[2]);
        if (!f)
            return "relock row for " + w[2];
        if (n != f->bytes)
            return "relock " + w[2] + " of " + w[3] + " bytes, want " + std::to_string(f->bytes);
        if (m.relock_row(w[2]))
            return "a second relock " + w[2] + " row";
        m.relock.push_back({w[2], n, w[4]});
        return "";
    }
    if (kind == "part") {
        StockPart p;
        if (w.size() != 5 || !number(w[3], p.start) || !number(w[4], p.size) || p.size == 0)
            return "want <model> part <name> <start> <size>";
        p.name = w[2];
        if (m.part(p.name))
            return "a second part " + p.name + " row";
        m.parts.push_back(p);
        return "";
    }
    if (kind == "bootb") {
        if (w.size() != 4 || !md5_text(w[2]))
            return "want <model> bootb <md5> <label>";
        m.bootb.push_back({w[2], w[3]});
        return "";
    }
    return "unknown row " + kind;
}

}

const StockRelock* StockModel::relock_row(const std::string& name) const
{
    for (const StockRelock& r : relock)
        if (r.name == name)
            return &r;
    return nullptr;
}

const StockPart* StockModel::part(const std::string& name) const
{
    for (const StockPart& p : parts)
        if (p.name == name)
            return &p;
    return nullptr;
}

bool StockModel::has(const std::string& v) const
{
    for (const StockSet& s : also)
        if (version_cmp(v, s.version) == 0)
            return true;
    return false;
}

const StockModel* StockTable::find(const std::string& id) const
{
    for (const StockModel& m : models)
        if (m.id == id)
            return &m;
    return nullptr;
}

bool model_known(const std::string& id)
{
    return id.size() == 11 && id.compare(0, 10, "icx1293_00") == 0 && id[10] >= '0' && id[10] <= '5';
}

bool model_tested(const std::string& id) { return id == kTested; }

bool version_ok(const std::string& v) { return version_text(v); }

std::string stock_parse(const std::string& text, StockTable& out)
{
    out = StockTable();
    std::istringstream in(text);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        n++;
        std::istringstream ws(line);
        std::vector<std::string> w;
        std::string word;
        while (ws >> word)
            w.push_back(word);
        if (w.empty())
            continue;
        std::string why;
        if (w.size() < 2)
            why = "want <model> <kind> ...";
        else if (!model_known(w[0]))
            why = "model " + w[0];
        if (why.empty()) {
            StockModel* m = nullptr;
            for (StockModel& x : out.models)
                if (x.id == w[0])
                    m = &x;
            if (!m) {
                out.models.push_back(StockModel());
                m = &out.models.back();
                m->id = w[0];
            }
            why = row(*m, w);
        }
        if (!why.empty()) {
            out = StockTable();
            return "stock.txt line " + std::to_string(n) + ": " + why;
        }
    }
    for (const StockModel& m : out.models) {
        std::string why;
        if (m.m4_os.md5.empty() || m.vendor.md5.empty())
            why = "no m4_os.img or vendor.img row";
        else if (!m.relock.empty() && m.relock.size() != sizeof kRelock / sizeof *kRelock)
            why = std::to_string(m.relock.size()) + " relock rows, want 6";
        else if (!m.parts.empty() && m.parts.size() != kStockPartRows)
            why = std::to_string(m.parts.size()) + " part rows, want " + std::to_string(kStockPartRows);
        if (!why.empty()) {
            std::string id = m.id;
            out = StockTable();
            return "stock.txt " + id + ": " + why;
        }
    }
    return out.models.empty() ? "stock.txt has no rows" : "";
}

const StockTable& stock_builtin(std::string* why)
{
    static StockTable t;
    static std::string err = stock_parse(kBuiltin, t);
    if (why)
        *why = err;
    return t;
}

int version_cmp(const std::string& a, const std::string& b)
{
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        uint64_t x = 0, y = 0;
        while (i < a.size() && a[i] != '.')
            x = x * 10 + (uint64_t)(a[i++] - '0');
        while (j < b.size() && b[j] != '.')
            y = y * 10 + (uint64_t)(b[j++] - '0');
        if (x != y)
            return x < y ? -1 : 1;
        i++;
        j++;
    }
    return 0;
}

std::string model_note(const std::string& id)
{
    if (!model_known(id))
        return "This NW-A105 model is not a known one.";
    if (!model_tested(id))
        return "This NW-A105 model has not been tested yet.";
    return "";
}

}
