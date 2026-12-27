#include "shelf.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <string_view>

#include "../core/ifaces.h"
#include "../read/blob.h"
#include "../read/text.h"
#include "util.h"

namespace fd {

namespace {

constexpr size_t kShelfHead = 8 + 4 + 4 + 4 + 64, kShelfTail = 4;
constexpr size_t kShelfFixed = 4 * 8 + 5 + 4 * 4;
constexpr size_t kShelfBytes =
    kShelfHead + kShelfCap * (PATH_MAX + 2 * kShownMax + kLangField + kShelfFixed) + kShelfTail;

template <class T> void put(std::vector<uint8_t>& b, T v)
{
    b.insert(b.end(), (const uint8_t*)&v, (const uint8_t*)&v + sizeof v);
}

void put_str(std::vector<uint8_t>& b, const std::string& s)
{
    put(b, (uint32_t)s.size());
    b.insert(b.end(), s.begin(), s.end());
}

struct Cut {
    const uint8_t* p;
    const uint8_t* end;

    template <class T> bool get(T& v)
    {
        if ((size_t)(end - p) < sizeof v)
            return false;
        memcpy(&v, p, sizeof v);
        p += sizeof v;
        return true;
    }
    bool str(std::string& s, size_t max)
    {
        uint32_t n;
        if (!get(n) || n > max || (size_t)(end - p) < n)
            return false;
        s.assign((const char*)p, n);
        p += n;
        return true;
    }
    bool shown(std::string& s, size_t max)
    {
        char t[kShownMax];
        return str(s, max) && utf8_strict(s.data(), s.size()) &&
               std::string_view(t, shown_cut(s.data(), s.size(), t, max)) == s;
    }
};

bool path_ok(const std::string& p)
{
    return p.size() > 5 && p[0] != '/' && p.find('\0') == std::string::npos;
}

bool row_get(Cut& c, ShelfRow& r)
{
    uint8_t state;
    if (!c.str(r.path, PATH_MAX) || !path_ok(r.path) || !c.get(r.size) || !c.get(r.mtime) || !c.get(r.hash) ||
        !c.get(r.art) || !c.get(state) || !c.get(r.part) || !c.get(r.why) || !c.get(r.mode) || !c.get(r.dir) ||
        !c.shown(r.title, kShownMax) || !c.shown(r.creator, kShownMax) || !c.shown(r.lang, kLangField))
        return false;
    r.state = (ShelfState)state;
    return r.size >= 0 && r.state < ShelfState::Count && r.part < (uint8_t)ReadPart::Count &&
           r.why < (uint8_t)ReadWhy::Count && r.mode < (uint8_t)ReadMode::Count && r.dir < (uint8_t)ReadDir::Count;
}

}

std::vector<uint8_t> shelf_bytes(const std::vector<ShelfRow>& rows, const std::string& rules)
{
    std::vector<uint8_t> b(kShelfMagic, kShelfMagic + 8);
    put(b, kShelfVersion);
    put_str(b, rules);
    put(b, (uint32_t)rows.size());
    for (const ShelfRow& r : rows) {
        put_str(b, r.path);
        put(b, r.size);
        put(b, r.mtime);
        put(b, r.hash);
        put(b, r.art);
        for (uint8_t v : {(uint8_t)r.state, r.part, r.why, r.mode, r.dir})
            put(b, v);
        put_str(b, r.title);
        put_str(b, r.creator);
        put_str(b, r.lang);
    }
    put(b, crc32(b.data(), b.size()));
    return b;
}

std::string shelf_name(const ShelfRow& r)
{
    if (!r.title.empty())
        return r.title;
    size_t slash = r.path.rfind('/');
    std::string name = r.path.substr(slash == std::string::npos ? 0 : slash + 1);
    name.resize(name.size() - 5);
    char t[kShownMax];
    return std::string(t, shown_cut(name.data(), name.size(), t, sizeof t));
}

bool load_shelf(const std::string& dir, const std::string& rules, std::vector<ShelfRow>& out)
{
    out.clear();
    std::vector<uint8_t> b;
    if (!read_file(dir + "/" + kShelfFile, b, kShelfBytes) || b.size() < 24 || memcmp(b.data(), kShelfMagic, 8) != 0)
        return false;
    uint32_t crc, ver, n;
    memcpy(&crc, b.data() + b.size() - 4, 4);
    if (crc32(b.data(), b.size() - 4) != crc)
        return false;
    Cut c{b.data() + 8, b.data() + b.size() - 4};
    std::string by;
    if (!c.get(ver) || ver != kShelfVersion || !c.str(by, 64) || !c.get(n) || n > kShelfCap)
        return false;
    std::vector<ShelfRow> rows(n);
    for (size_t i = 0; i < rows.size(); i++) {
        if (!row_get(c, rows[i]) || (i && rows[i].path <= rows[i - 1].path))
            return false;
        if (by != rules)
            rows[i].state = ShelfState::New;
    }
    if (c.p != c.end)
        return false;
    out = std::move(rows);
    return true;
}

}
