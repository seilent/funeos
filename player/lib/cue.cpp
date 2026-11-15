#include "cue.h"

#include <cstring>
#include <string_view>
#include <strings.h>

#include "util.h"

namespace fd {

namespace {

constexpr size_t kMaxEntries = 256;
constexpr uint64_t kMaxSeconds = 4000000;

struct Raw {
    CueTrack t;
    bool audio = true, indexed = false;
};

std::string_view word(std::string_view& s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    if (s.empty())
        return {};
    if (s.front() == '"') {
        size_t e = s.find('"', 1);
        std::string_view w = s.substr(1, e == std::string_view::npos ? std::string_view::npos : e - 1);
        s.remove_prefix(e == std::string_view::npos ? s.size() : e + 1);
        return w;
    }
    size_t e = s.find_first_of(" \t");
    std::string_view w = s.substr(0, e);
    s.remove_prefix(e == std::string_view::npos ? s.size() : e);
    return w;
}

std::string value(std::string_view s)
{
    std::string t = trim(s);
    if (!t.empty() && t.front() == '"') {
        size_t e = t.find('"', 1);
        return t.substr(1, e == std::string::npos ? std::string::npos : e - 1);
    }
    return t;
}

bool same(std::string_view a, const char* b)
{
    return a.size() == strlen(b) && strncasecmp(a.data(), b, a.size()) == 0;
}

bool digits(std::string_view s, size_t most, uint32_t& v)
{
    if (s.empty() || s.size() > most)
        return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (uint32_t)(c - '0');
    }
    return true;
}

bool stamp(std::string_view s, uint32_t& ms)
{
    size_t a = s.find(':');
    size_t b = a == std::string_view::npos ? a : s.find(':', a + 1);
    uint32_t m, sec, f;
    if (b == std::string_view::npos || !digits(s.substr(0, a), 4, m) || !digits(s.substr(a + 1, b - a - 1), 2, sec) ||
        !digits(s.substr(b + 1), 2, f) || sec >= 60 || f >= 75)
        return false;
    ms = (m * 60 + sec) * 1000 + (f * 1000 + 37) / 75;
    return true;
}

uint64_t be64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}

bool settle(std::vector<Raw>& raw, CueSheet& out)
{
    std::vector<Raw> kept;
    bool seen[100] = {};
    for (Raw& r : raw) {
        if (!r.indexed || r.t.number < 1 || r.t.number > 99 || seen[r.t.number] ||
            (!kept.empty() && r.t.begin_ms <= kept.back().t.begin_ms))
            continue;
        seen[r.t.number] = true;
        kept.push_back(std::move(r));
    }
    out.tracks.clear();
    for (size_t i = 0; i < kept.size(); i++) {
        kept[i].t.end_ms = i + 1 < kept.size() ? kept[i + 1].t.begin_ms : 0;
        if (kept[i].audio)
            out.tracks.push_back(std::move(kept[i].t));
    }
    return !out.tracks.empty();
}

}

bool parse_cue(const uint8_t* p, size_t n, CueSheet& out)
{
    out = CueSheet{};
    const char* s = (const char*)p;
    if (n >= 3 && memcmp(s, "\xEF\xBB\xBF", 3) == 0) {
        s += 3;
        n -= 3;
    }
    if (n > kCueCap)
        return false;
    std::string text = utf8_valid(s, n) ? std::string(s, n) : latin1_to_utf8(s, n);
    std::vector<Raw> raw;
    std::string_view all(text);
    while (!all.empty()) {
        size_t e = all.find_first_of("\r\n");
        std::string_view rest = all.substr(0, e);
        all.remove_prefix(e == std::string_view::npos ? all.size() : e + 1);
        std::string_view cmd = word(rest);
        Raw* cur = raw.empty() ? nullptr : &raw.back();
        if (same(cmd, "FILE")) {
            if (out.files++ == 0)
                out.file = std::string(word(rest));
        } else if (same(cmd, "TRACK")) {
            if (raw.size() >= kMaxEntries)
                break;
            uint32_t nn;
            Raw r;
            r.t.number = digits(word(rest), 3, nn) ? (int)nn : -1;
            r.audio = same(word(rest), "AUDIO");
            raw.push_back(std::move(r));
        } else if (same(cmd, "INDEX")) {
            uint32_t nn, ms;
            if (cur && !cur->indexed && digits(word(rest), 3, nn) && nn == 1 && stamp(word(rest), ms)) {
                cur->t.begin_ms = ms;
                cur->indexed = true;
            }
        } else if (same(cmd, "TITLE")) {
            (cur ? cur->t.title : out.title) = value(rest);
        } else if (same(cmd, "PERFORMER")) {
            (cur ? cur->t.performer : out.performer) = value(rest);
        } else if (same(cmd, "REM")) {
            std::string_view key = word(rest);
            std::string v = value(rest);
            if (cur) {
                if (same(key, "REPLAYGAIN_TRACK_GAIN"))
                    cur->t.gain = parse_gain(v);
                else if (same(key, "REPLAYGAIN_TRACK_PEAK"))
                    cur->t.peak = parse_peak(v);
            } else if (same(key, "GENRE")) {
                out.genre = v;
            } else if (same(key, "DATE")) {
                out.year = parse_year(v);
            } else if (same(key, "DISCNUMBER")) {
                uint32_t d;
                out.disc = digits(v, 3, d) ? (int)d : 0;
            } else if (same(key, "REPLAYGAIN_ALBUM_GAIN")) {
                out.album_gain = parse_gain(v);
            } else if (same(key, "REPLAYGAIN_ALBUM_PEAK")) {
                out.album_peak = parse_peak(v);
            }
        }
    }
    return settle(raw, out);
}

bool parse_cue_block(const uint8_t* p, size_t n, uint32_t rate, CueSheet& out)
{
    out = CueSheet{};
    out.files = 1;
    if (!rate || n < 396)
        return false;
    size_t q = 395;
    int count = p[q++];
    std::vector<Raw> raw;
    for (int i = 0; i < count && q + 36 <= n; i++) {
        uint64_t off = be64(p + q);
        Raw r;
        r.t.number = p[q + 8];
        r.audio = !(p[q + 21] & 0x80);
        int points = p[q + 35];
        q += 36;
        for (int k = 0; k < points && q + 12 <= n; k++, q += 12) {
            uint64_t at = off + be64(p + q);
            if (p[q + 8] != 1 || r.indexed || at < off || at / rate >= kMaxSeconds)
                continue;
            r.t.begin_ms = (uint32_t)(at / rate * 1000 + at % rate * 1000 / rate);
            r.indexed = true;
        }
        raw.push_back(std::move(r));
    }
    return settle(raw, out);
}

bool chapter_cue(const std::vector<Chapter>& chapters, uint32_t dur_ms, CueSheet& out)
{
    out = CueSheet{};
    out.files = 1;
    uint32_t last = 0;
    for (const Chapter& c : chapters) {
        if ((dur_ms && c.start_ms >= dur_ms) || (!out.tracks.empty() && c.start_ms <= last))
            continue;
        if (!out.tracks.empty())
            out.tracks.back().end_ms = c.start_ms;
        CueTrack t;
        t.number = (int)out.tracks.size() + 1;
        t.begin_ms = out.tracks.empty() ? 0 : c.start_ms;
        t.title = c.title;
        out.tracks.push_back(std::move(t));
        last = c.start_ms;
    }
    return out.tracks.size() >= 2;
}

}
