#pragma once
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace fd {

constexpr uint64_t kNvpTable = 0x2000, kNvpCluster = 0x2000, kNvpSector = 512;
constexpr uint32_t kNvpSmallFirst = 64, kNvpFupSet = 0x70555766, kNvpStore = 1;

struct NvpNode {
    const char* name;
    uint32_t area, index;
    size_t size;
    bool sectored;
};

inline constexpr NvpNode kNvpMid{"mid", 1, 0, 64, false}, kNvpSer{"ser", 1, 2, 16, false},
    kNvpFpi{"fpi", 3, 15, 64, false}, kNvpFup{"fup", 0, 2, 4, true}, kNvpKas{"kas", 1, 4, 64, false};

enum class NvpAt { Unwritten, At, Bad };

inline NvpAt nvp_at(const uint8_t* tab, uint64_t nvp_size, const NvpNode& n, uint64_t& off)
{
    const uint8_t* p = tab + n.area * 0x200 + n.index * (n.sectored ? 4 : 2);
    uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8;
    if (n.sectored)
        v |= (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    uint64_t unit = n.sectored ? kNvpSector : kNvpCluster;
    off = (uint64_t)v * unit;
    if (!v)
        return NvpAt::Unwritten;
    return v < (n.sectored ? kNvpSmallFirst : 4) || v >= nvp_size / unit ? NvpAt::Bad : NvpAt::At;
}

inline bool nvp_fpi_is(const std::vector<uint8_t>& fpi, const std::string& want)
{
    size_t n = want.size();
    return n <= fpi.size() && memcmp(fpi.data(), want.data(), n) == 0 && (n == fpi.size() || fpi[n] == 0);
}

inline bool nvp_fup_set(const std::vector<uint8_t>& fup)
{
    return fup.size() >= 4 && ((uint32_t)fup[0] | (uint32_t)fup[1] << 8 | (uint32_t)fup[2] << 16 |
                               (uint32_t)fup[3] << 24) == kNvpFupSet;
}

inline constexpr const char* kHeadParts[] = {"bootimg", "tee1", "tee2", "android"};
inline constexpr const char* kRowChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._+-";

struct HeadRow {
    std::string row, kind, part, sha;
    uint64_t seq = 0, length = 0;
};

inline bool sha_form(const std::string& s)
{
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

inline bool table_num(const std::string& s, uint64_t& v, int base = 0)
{
    bool hexed = base == 0 && s.size() > 2 && s[0] == '0' && s[1] == 'x';
    const char* from = s.data() + (hexed ? 2 : 0);
    auto r = std::from_chars(from, s.data() + s.size(), v, hexed ? 16 : base ? base : 10);
    return from != s.data() + s.size() && r.ec == std::errc() && r.ptr == s.data() + s.size();
}

inline std::vector<std::string> spaced(const std::string& line)
{
    std::vector<std::string> w;
    size_t at = 0;
    for (size_t sp; (sp = line.find(' ', at)) != std::string::npos; at = sp + 1)
        w.push_back(line.substr(at, sp - at));
    w.push_back(line.substr(at));
    return w;
}

inline std::string heads_check(const std::vector<HeadRow>& rows,
                               const std::function<uint64_t(const std::string&)>& part_size)
{
    std::vector<std::string> ids;
    uint64_t last = 0;
    bool fune = false;
    if (rows.size() % 4)
        return "the rows do not come four per id";
    for (size_t i = 0; i < rows.size(); i++) {
        const HeadRow& h = rows[i];
        const HeadRow& first = rows[i - i % 4];
        if (h.part != kHeadParts[i % 4] || h.row != first.row || h.kind != first.kind || h.seq != first.seq)
            return "row " + h.row + " is not four lines in the order bootimg, tee1, tee2, android";
        if (h.length < 1 || h.length > part_size(h.part))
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

inline std::string heads_rows(const std::string& text, std::vector<HeadRow>& out)
{
    if (!text.empty() && text.back() != '\n')
        return "the last heads line has no newline";
    for (size_t at = 0, nl; at < text.size(); at = nl + 1) {
        nl = text.find('\n', at);
        std::vector<std::string> w = spaced(text.substr(at, nl - at));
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
    return out.size() < 4 ? "the heads entry holds no row" : "";
}

inline const HeadRow* heads_match(const std::vector<HeadRow>& rows, const std::string& kind,
                                  const std::function<std::string(const HeadRow&)>& sha_of)
{
    for (size_t i = 0; i + 4 <= rows.size(); i += 4) {
        bool all = rows[i].kind == kind;
        for (size_t k = i; all && k < i + 4; k++)
            all = sha_of(rows[k]) == rows[k].sha;
        if (all)
            return &rows[i];
    }
    return nullptr;
}

}
