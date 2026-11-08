#include "lrc.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

#include "util.h"

namespace fd {

namespace {

constexpr int64_t kMaxStampMs = 100LL * 3600 * 1000;
constexpr int64_t kMaxOffsetMs = 3600 * 1000;
constexpr size_t kMaxLines = 1024;

bool digits(std::string_view s, size_t lo, size_t hi, int64_t& v)
{
    if (s.size() < lo || s.size() > hi)
        return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (c - '0');
    }
    return true;
}

bool stamp(std::string_view t, int64_t& ms)
{
    size_t c = t.find(':');
    if (c == std::string_view::npos)
        return false;
    std::string_view rest = t.substr(c + 1);
    size_t f = rest.find_first_of(".:");
    int64_t m, s, frac = 0;
    if (!digits(t.substr(0, c), 1, 4, m) || !digits(rest.substr(0, f), 1, 2, s) || s >= 60)
        return false;
    if (f != std::string_view::npos) {
        std::string_view fs = rest.substr(f + 1);
        if (!digits(fs, 1, 3, frac))
            return false;
        for (size_t i = fs.size(); i < 3; i++)
            frac *= 10;
    }
    ms = (m * 60 + s) * 1000 + frac;
    return true;
}

bool offset(std::string_view t, int64_t& ms)
{
    if (t.size() < 7)
        return false;
    for (size_t i = 0; i < 7; i++)
        if (std::tolower((unsigned char)t[i]) != "offset:"[i])
            return false;
    std::string_view v = t.substr(7);
    while (!v.empty() && v.front() == ' ')
        v.remove_prefix(1);
    bool neg = !v.empty() && v.front() == '-';
    if (!v.empty() && (v.front() == '-' || v.front() == '+'))
        v.remove_prefix(1);
    int64_t n;
    if (!digits(v, 1, 7, n))
        return false;
    ms = std::clamp<int64_t>(neg ? -n : n, -kMaxOffsetMs, kMaxOffsetMs);
    return true;
}

size_t next_stamp(std::string_view line, size_t i)
{
    size_t j = i;
    while (j < line.size() && (unsigned char)line[j] <= ' ')
        j++;
    if (j == i || j >= line.size() || line[j] != '[')
        return i;
    size_t e = line.find(']', j);
    int64_t v;
    return e != std::string_view::npos && stamp(line.substr(j + 1, e - j - 1), v) ? j : i;
}

bool word_stamp(std::string_view s, size_t k, size_t& e, int64_t& ms)
{
    char close = s[k] == '<' ? '>' : ']';
    size_t j = k + 1;
    while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == ':' || s[j] == '.'))
        j++;
    if (j >= s.size() || s[j] != close || !stamp(s.substr(k + 1, j - k - 1), ms))
        return false;
    e = j + 1;
    return true;
}

int32_t strip(std::string_view s, const std::vector<int64_t>& stamps, std::string& text, std::vector<LrcWord>& words)
{
    std::vector<std::pair<uint32_t, int64_t>> at;
    std::string gap;
    int64_t first = -1, last = -1;
    bool pend = false;
    size_t k = 0;
    while (k < s.size() && (unsigned char)s[k] <= ' ')
        k++;
    while (k < s.size()) {
        unsigned char c = (unsigned char)s[k];
        size_t e = 0;
        int64_t v = 0;
        if ((c == '<' || c == '[') && word_stamp(s, k, e, v)) {
            if (first < 0)
                first = v;
            last = v;
            pend = true;
            k = e;
            continue;
        }
        if (c <= ' ') {
            gap += (char)c;
            k++;
            continue;
        }
        if (!pend)
            text += gap;
        else if (!text.empty() && !gap.empty())
            text += ' ';
        gap.clear();
        if (pend)
            at.push_back({(uint32_t)text.size(), last});
        pend = false;
        text += (char)c;
        k++;
    }
    if (first < 0)
        return -1;
    int64_t base = -1;
    for (int64_t v : stamps)
        if (v <= first && v > base)
            base = v;
    if (base < 0)
        base = stamps[0];
    auto rel = [base](int64_t v) { return (int32_t)std::clamp<int64_t>(v - base, 0, INT32_MAX); };
    int32_t prev = 0;
    for (const auto& w : at) {
        prev = std::max(prev, rel(w.second));
        words.push_back({w.first, prev});
    }
    return pend ? std::max(prev, rel(last)) : -1;
}

void rebase(LrcLine& l, int64_t by)
{
    std::vector<LrcWord> kept;
    for (const LrcWord& w : l.words)
        if (w.ms + by >= 0)
            kept.push_back({w.byte, (int32_t)(w.ms + by)});
    l.words = std::move(kept);
    if (l.end_ms >= 0)
        l.end_ms = l.end_ms + by >= 0 ? (int32_t)(l.end_ms + by) : -1;
}

bool id_tag(std::string_view t)
{
    size_t c = t.find(':');
    if (c == 0 || c == std::string_view::npos)
        return false;
    for (size_t i = 0; i < c; i++)
        if (!std::isalpha((unsigned char)t[i]))
            return false;
    return true;
}

}

std::string lrc_path(const std::string& audio)
{
    size_t slash = audio.rfind('/'), dot = audio.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return audio + ".lrc";
    return audio.substr(0, dot) + ".lrc";
}

std::vector<LrcLine> lrc_parse(const uint8_t* p, size_t n, std::vector<std::string>* plain)
{
    std::vector<LrcLine> out;
    if (plain)
        plain->clear();
    if (!p || n > kLrcCap)
        return out;
    size_t skip = n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF ? 3 : 0;
    const char* s = (const char*)p + skip;
    size_t len = n - skip;
    std::string text = utf8_valid(s, len) ? std::string(s, len) : latin1_to_utf8(s, len);
    int64_t shift = 0;
    std::vector<int64_t> stamps;
    size_t a = 0, kept = 0;
    while (a < text.size()) {
        size_t b = text.find_first_of("\r\n", a);
        std::string_view line = std::string_view(text).substr(a, b == std::string::npos ? std::string::npos : b - a);
        a = b == std::string::npos ? text.size() : b + 1 + (text.compare(b, 2, "\r\n") == 0);
        stamps.clear();
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
            i++;
        size_t tags = 0, ids = 0;
        while (i < line.size() && line[i] == '[') {
            size_t e = line.find(']', i);
            if (e == std::string_view::npos)
                break;
            std::string_view tag = line.substr(i + 1, e - i - 1);
            int64_t v;
            bool timed = stamp(tag, v);
            if (timed)
                stamps.push_back(v);
            else if (offset(tag, v))
                shift = v;
            i = e + 1;
            tags++;
            ids += id_tag(tag);
            if (timed)
                i = next_stamp(line, i);
        }
        if (stamps.empty()) {
            std::string rest = trim(line.substr(i));
            if (plain && (rest.size() || ids < tags || !tags) && plain->size() < kMaxLines)
                plain->push_back(tags ? trim(line) : rest);
            continue;
        }
        std::string line_text;
        std::vector<LrcWord> words;
        int32_t end_ms = strip(line.substr(i), stamps, line_text, words);
        size_t cost = line_text.size() + words.size() * sizeof(LrcWord);
        for (int64_t v : stamps) {
            if (out.size() >= kMaxLines || kept + cost > kLrcCap)
                break;
            kept += cost;
            out.push_back({v, line_text, words, end_ms});
        }
    }
    if (plain && !out.empty())
        plain->clear();
    while (plain && !plain->empty() && plain->back().empty())
        plain->pop_back();
    if (plain)
        plain->erase(plain->begin(), std::find_if(plain->begin(), plain->end(), [](const std::string& t) { return !t.empty(); }));
    for (LrcLine& l : out)
        l.ms = std::min<int64_t>(l.ms - shift, kMaxStampMs);
    std::stable_sort(out.begin(), out.end(), [](const LrcLine& x, const LrcLine& y) { return x.ms < y.ms; });
    return out;
}

int lrc_at(const std::vector<LrcLine>& lines, int64_t ms)
{
    auto it = std::upper_bound(lines.begin(), lines.end(), ms, [](int64_t v, const LrcLine& l) { return v < l.ms; });
    return (int)(it - lines.begin()) - 1;
}

int64_t lrc_due(const std::vector<LrcLine>& lines, int64_t pos, int64_t seen_at, int64_t now)
{
    int i = lrc_at(lines, pos);
    if (i + 1 >= (int)lines.size())
        return -1;
    int64_t due = seen_at + std::max<int64_t>(1, lines[(size_t)i + 1].ms - pos);
    if (due > now)
        return due;
    return due + kLrcWakeSlackMs > now ? due + kLrcWakeSlackMs : -1;
}

LrcHave lrc_have(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain)
{
    return !lines.empty() ? LrcHave::Synced : !plain.empty() ? LrcHave::Plain : LrcHave::None;
}

std::string_view lrc_cut(std::string_view text)
{
    if (text.size() <= kLrcLineMax)
        return text;
    size_t n = kLrcLineMax;
    while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80)
        n--;
    return text.substr(0, n ? n : kLrcLineMax);
}

std::vector<LrcLine> lyrics_shift(const std::vector<LrcLine>& lines, int64_t ms)
{
    std::vector<LrcLine> out = lines;
    for (LrcLine& l : out) {
        int64_t at = l.ms - ms;
        l.ms = std::clamp<int64_t>(at, 0, kMaxStampMs);
        if (at < 0)
            rebase(l, at);
    }
    return out;
}

std::vector<LrcLine> lyrics_span(const std::vector<LrcLine>& lines, int64_t begin, int64_t end)
{
    std::vector<LrcLine> out;
    for (const LrcLine& l : lines)
        if (l.ms >= begin && (end <= 0 || l.ms < end)) {
            out.push_back(l);
            out.back().ms -= begin;
        }
    int carry = lrc_at(lines, begin);
    if (carry >= 0 && lines[(size_t)carry].ms < begin && (out.empty() || out[0].ms > 0)) {
        LrcLine c = lines[(size_t)carry];
        rebase(c, c.ms - begin);
        c.ms = 0;
        out.insert(out.begin(), std::move(c));
    }
    return out;
}

uint32_t lyrics_crc(const std::vector<LrcLine>& lines, const std::vector<std::string>& plain)
{
    LrcHave have = lrc_have(lines, plain);
    uint8_t kind = have == LrcHave::Synced ? 0 : 1;
    uint32_t crc = crc32(&kind, 1);
    auto line = [&crc](std::string_view text) {
        text = lrc_cut(text);
        crc = crc32(text.data(), text.size(), crc);
        crc = crc32("\n", 1, crc);
    };
    if (have == LrcHave::Synced)
        for (const LrcLine& l : lines) {
            uint32_t ms = (uint32_t)l.ms;
            uint8_t le[4] = {(uint8_t)ms, (uint8_t)(ms >> 8), (uint8_t)(ms >> 16), (uint8_t)(ms >> 24)};
            crc = crc32(le, 4, crc);
            line(l.text);
        }
    else
        for (const std::string& t : plain)
            line(t);
    return crc;
}

}
