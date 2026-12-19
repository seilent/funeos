#include "scrub.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "journal.h"
#include "os.h"
#include "unit.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pwd.h>
#include <unistd.h>
#endif

namespace fd::inst {

namespace {

constexpr const char* kFffd = "\xef\xbf\xbd";
const char* const kKinds[] = {"internal", "gpt", "parts", "releases", "logs"};
const char* const kShared[] = {"/sdcard/", "/storage/emulated/", "/data/media/"};
constexpr const char* kNvpSer = "nvp ser ";
constexpr const char* kNvpName = "nvp fpi ";
const char* const kStockReads[] = {"read android ", "read bootimg ", "read tee1 ", "read tee2 "};
const char* const kStockParts[] = {"bootloader", "boot", "dtbo", "vbmeta", "vendor", "system", "m4_os"};
const char* const kUnitSums[] = {"parts done ", "internal done ", "gpt_written "};
const char* const kChunkSums[] = {" sent ", " got ", " unit '"};
constexpr const char* kUnusable = "that cannot be used (";
constexpr const char* kBatteryLine = ": battery ";
constexpr const char* kStaleLog = "stale ";
constexpr const char* kStaleFolder = ": folder ";
constexpr const char* kSecret = "<secret>";
constexpr const char* kMail = "<mail>";
const char* const kSecretKeys[] = {"psk",          "passphrase",    "password",      "passwd", "pwd",    "secret",
                                   "api_key",      "apikey",        "access_token",  "refresh_token", "token",
                                   "authorization", "cookie",        "presharedkey", "key"};
constexpr size_t kPemRun = 16;
#ifdef _WIN32
const char* const kOwnWords[] = {"administrator", "default", "owner", "player", "public"};
#else
const char* const kUserDirs[] = {"/media/", "/run/media/", "/home/", "/var/home/"};
#endif

bool word_char(char c) { return isalnum((unsigned char)c) != 0; }

bool is_sep(char c) { return c == '\\' || c == '/'; }

bool bounded(const std::string& l, size_t at, size_t n)
{
    return (!at || !word_char(l[at - 1])) && (at + n >= l.size() || !word_char(l[at + n]));
}

bool stock_part(std::string_view n)
{
    for (const char* p : kStockParts) {
        size_t k = strlen(p);
        if (n.size() == k + 2 && n.compare(0, k, p) == 0 && n[k] == '_' && (n[k + 1] == 'a' || n[k + 1] == 'b'))
            return true;
    }
    return false;
}

void mask_tail(std::string& l, size_t n, const char* mark)
{
    size_t at = l.rfind(' ') + 1;
    if (l.size() - at == n && l.find_first_not_of("0123456789abcdef", at) == std::string::npos)
        l.replace(at, n, mark);
}

size_t find_ci(const std::string& l, std::string_view low, size_t from)
{
    for (size_t at = from; at + low.size() <= l.size(); at++) {
        size_t i = 0;
        while (i < low.size() && tolower((unsigned char)l[at + i]) == low[i])
            i++;
        if (i == low.size())
            return at;
    }
    return std::string::npos;
}

size_t path_end(const std::string& l, size_t at, size_t from)
{
    char q = at ? l[at - 1] : 0;
    size_t end = q == '"' || q == '\'' ? l.find(q, from) : std::string::npos;
    return end == std::string::npos ? l.size() : end;
}

void put_folder(std::string& l, const std::pair<std::string, std::string>& f, bool below)
{
    for (size_t at = find_ci(l, f.first, 0), next = 0; at != std::string::npos; at = find_ci(l, f.first, next)) {
        size_t after = at + f.first.size();
        next = at + 1;
        if (at && word_char(l[at - 1]))
            continue;
        if (below && after + 1 < l.size() && is_sep(l[after]) && l[after + 1] != ' ' && l[after + 1] != '"' &&
            l[after + 1] != '\'') {
            size_t end = path_end(l, at, after);
            std::string_view kind;
            for (std::string_view k : kKinds)
                for (size_t d = find_ci(l, k, after); kind.empty() && d < end; d = find_ci(l, k, d + 1))
                    if (is_sep(l[d - 1]) && (d + k.size() == end || is_sep(l[d + k.size()])))
                        kind = k;
            std::string mark = "<" + std::string(kind) + (kind.empty() ? "" : " ") + "file>";
            l.replace(at, end - at, mark);
            next = at + mark.size();
        } else if (after >= l.size() || !(word_char(l[after]) || l[after] == '_' || l[after] == '-')) {
            l.replace(at, f.first.size(), f.second);
            next = at + f.second.size();
        }
    }
}

void harvest(const std::string& l, const char* mark, bool any, bool ci, std::vector<std::string>& keys)
{
    size_t n = strlen(mark);
    auto next = [&](size_t from) { return ci ? find_ci(l, mark, from) : l.find(mark, from); };
    for (size_t at = next(0); at != std::string::npos; at = next(at + n)) {
        size_t e = at + n;
        while (e < l.size() && (word_char(l[e]) || l[e] == '.' || l[e] == '_' || l[e] == '-'))
            e++;
        while (e > at + n && l[e - 1] == '.')
            e--;
        std::string w = l.substr(at + n, e - at - n);
        if (any || (w.find_first_of("0123456789") != std::string::npos && w.rfind("0x", 0) != 0))
            keys.push_back(w);
    }
}

size_t past_quotes(const std::string& l, size_t at)
{
    while (at < l.size() && (l[at] == ' ' || l[at] == '\t' || l[at] == '"' || l[at] == '\'' || l[at] == '\\'))
        at++;
    return at;
}

bool jwt_char(char c) { return word_char(c) || c == '_' || c == '-'; }

bool mail_char(char c, bool local)
{
    return jwt_char(c) || (unsigned char)c >= 0x80 || c == '<' || c == '>' || (local && (c == '.' || c == '+'));
}

std::string key_body(const std::string& k)
{
    std::string c = key_cid(k);
    if (!c.empty())
        return c;
    std::string m = kM500Prefix;
    return k.rfind(m, 0) == 0 && unit_key_ok(k) ? k.substr(m.size()) : k;
}

}

std::string scrub_clean(const std::string& s) { return clean_text(s, kFffd, "\t"); }

size_t stamp_end(const std::string& l)
{
    return l.size() > 21 && l[4] == '-' && l[10] == 'T' && l[19] == 'Z' && l[20] == ' ' ? 21 : 0;
}

bool marked(const std::string& l, const char* key) { return l.compare(stamp_end(l), strlen(key), key) == 0; }

bool hex32(const std::string& s)
{
    return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string log_tag(const std::string& key, const std::vector<std::string>& units)
{
    std::string k = lower(key);
    if (k.rfind("player-", 0) == 0)
        return k;
    if (k.size() < 5)
        return kNoUnitTag;
    std::string me = key_body(k);
    size_t n = 4;
    for (const std::string& u : units) {
        std::string o = lower(u);
        if (o == k || !unit_key_ok(o) || key_body(o) == me)
            continue;
        while (n < k.size() && o.size() >= n && o.compare(o.size() - n, n, k, k.size() - n, n) == 0)
            n++;
    }
    return "player-" + k.substr(k.size() - n);
}

std::string name_tag(const std::string& name, int* seq)
{
    if (seq)
        *seq = 1;
    if (name.size() < 16 || name.compare(name.size() - 4, 4, ".log") != 0)
        return "";
    for (size_t i = 0; i < 11; i++)
        if (i == 4 || i == 7 || i == 10 ? name[i] != '-' : !isdigit((unsigned char)name[i]))
            return "";
    std::string tag = name.substr(11, name.size() - 15);
    size_t dot = tag.rfind('.');
    if (dot != std::string::npos && dot + 1 < tag.size() && dot + 6 > tag.size() &&
        tag.find_first_not_of("0123456789", dot + 1) == std::string::npos &&
        ((dot >= 11 && tag.rfind("player-", 0) == 0) || tag.compare(0, dot, kNoUnitTag) == 0)) {
        if (seq)
            *seq = atoi(tag.c_str() + dot + 1);
        tag.erase(dot);
    }
    return tag;
}

bool folder_line(const std::string& l, const char* key, std::string& dir)
{
    if (!marked(l, key))
        return false;
    std::string d = l.substr(stamp_end(l) + strlen(key));
    while (!d.empty() && is_sep(d.back()))
        d.pop_back();
    if (d.find_first_of("\\/") == std::string::npos)
        return false;
    dir = d;
    return true;
}

bool stale_folder(const std::string& l, std::string& dir)
{
    size_t at = marked(l, kStaleLog) ? l.find(kStaleFolder) : std::string::npos;
    if (at == std::string::npos)
        return false;
    std::string d = l.substr(at + strlen(kStaleFolder));
    while (!d.empty() && is_sep(d.back()))
        d.pop_back();
    if (d.find_first_of("\\/") == std::string::npos)
        return false;
    dir = d;
    return true;
}

void seed_line(const std::string& key, const std::string& value, ScrubSeed& s)
{
    bool label = (key == "cid" || key == "cache") && hex32(value);
    std::string last = value.substr(value.find_last_of(' ') + 1);
    if (key == "unit" || key == "serial" || key == "expect" || label)
        s.keys.push_back(value);
    if (key == "battery" && hex32(last))
        s.keys.push_back(last);
    if (key == "folder")
        s.backups.push_back(value);
}

void seed_journal(const Journal& j, ScrubSeed& s)
{
    for (const auto& l : j.lines())
        seed_line(l.first, l.second, s);
}

void seed_keys(ScrubSeed& s)
{
    std::vector<std::string> keys = s.keys;
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    for (const std::string& k : keys) {
        if (!unit_key_ok(k))
            continue;
        Journal j;
        std::string at = path_join(unit_dir(s.data, k), kJournalFile), why;
        s.backups.push_back(default_folder(k));
        if (!s.data.empty() && file_exists(at) && j.open(at, why, false))
            seed_journal(j, s);
    }
}

std::string scrubbed(const std::string& line, const Scrub& s)
{
    std::string l = scrub_clean(line);
    for (size_t i = 0; i < s.folders.size(); i++)
        if (s.folders[i].first.size() >= 2)
            put_folder(l, s.folders[i], i < s.below);
    for (const char* p : kShared)
        for (size_t at = l.find(p); at != std::string::npos; at = l.find(p, at + 1)) {
            size_t after = at + strlen(p);
            if (after < l.size() && l[after] != ' ' && l[after] != '"' && l[after] != '\'')
                l.replace(at, path_end(l, at, after) - at, "<file>");
        }
    for (size_t at = l.find("/storage/"); at != std::string::npos; at = l.find("/storage/", at + 1)) {
        size_t b = at + 9, e = b;
        while (e < l.size() && (word_char(l[e]) || l[e] == '-'))
            e++;
        if (e > b && l.compare(b, e - b, "emulated") != 0 && l.compare(b, e - b, "self") != 0)
            l.replace(b, e - b, "<card>");
    }
    for (const auto& k : s.serials)
        for (size_t at = find_ci(l, k.first, 0), next = 0; at != std::string::npos; at = find_ci(l, k.first, next)) {
            size_t mask = l.rfind("player-", at), end = 0;
            if (mask != std::string::npos)
                end = std::min(l.size(), l.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz", mask + 7));
            bool inside = mask != std::string::npos && end >= mask + 11 && at < end;
            next = at + 1;
            if (!inside && (k.first.size() >= 8 || bounded(l, at, k.first.size()))) {
                l.replace(at, k.first.size(), k.second);
                next = at + k.second.size();
            }
        }
    for (const char* m : {kNvpSer, kNvpName})
        for (size_t at = l.find(m); at != std::string::npos; at = l.find(m, at + 1)) {
            size_t b = at + strlen(m), e = b, keep = b;
            while (e < l.size() && isxdigit((unsigned char)l[e]))
                e++;
            for (size_t i = b; m == kNvpName && keep == b && i + 1 < e; i += 2)
                if (l[i] == '0' && l[i + 1] == '0')
                    keep = i + 2;
            if (m == kNvpSer ? e > keep : l.find_first_not_of('0', keep) < e)
                l.replace(keep, e - keep, "<nvp>");
        }
    size_t s0 = stamp_end(l);
    if (l.compare(s0, 5, "read ") == 0) {
        bool stock = false;
        for (const char* p : kStockReads)
            stock = stock || l.compare(s0, strlen(p), p) == 0;
        if (!stock)
            mask_tail(l, 64, "<sha256>");
    }
    if (l.rfind("item ", 0) == 0) {
        size_t e = l.find(' ', 5);
        if (e == std::string::npos || !stock_part(std::string_view(l).substr(5, e - 5)))
            mask_tail(l, 32, "<md5>");
    }
    for (const char* p : kUnitSums)
        if (l.compare(s0, strlen(p), p) == 0) {
            mask_tail(l, 64, "<sha256>");
            mask_tail(l, 32, "<md5>");
        }
    size_t bg = l.rfind(" begin ");
    if (bg != std::string::npos && bg + 6 == l.rfind(' '))
        mask_tail(l, 64, "<sha256>");
    for (const char* m : kChunkSums)
        for (size_t at = l.find(m); at != std::string::npos; at = l.find(m, at + 1)) {
            size_t b = at + strlen(m);
            if (b + 32 <= l.size() && bounded(l, b, 32) &&
                l.find_first_not_of("0123456789abcdef", b) >= b + 32)
                l.replace(b, 32, "<md5>");
        }
#ifdef _WIN32
    for (size_t at = find_ci(l, "\\users\\", 0); at != std::string::npos; at = find_ci(l, "\\users\\", at + 7)) {
        size_t b = at + 7, e = l.find('\\', b);
        if (e != std::string::npos && e > b && e - b <= 64)
            l.replace(b, e - b, "<user>");
    }
#else
    for (const char* p : kUserDirs)
        for (size_t at = l.find(p); at != std::string::npos; at = l.find(p, at + 1)) {
            size_t b = at + strlen(p), e = l.find('/', b);
            bool start = !at || !(word_char(l[at - 1]) || l[at - 1] == '/' || l[at - 1] == '.');
            if (start && e != std::string::npos && e > b && e - b <= 64)
                l.replace(b, e - b, "<user>");
        }
#endif
    for (const std::string& n : s.users) {
        bool word = false;
#ifdef _WIN32
        size_t chars = 0;
        for (char c : n)
            chars += ((unsigned char)c & 0xc0) != 0x80;
        word = chars >= 6;
        for (const char* w : kOwnWords)
            word = word && n != w;
#endif
        for (size_t at = find_ci(l, n, 0); at != std::string::npos; at = find_ci(l, n, at + 1)) {
            size_t after = at + n.size(), b = at;
            if (!bounded(l, at, n.size()) || (at && (l[at - 1] == '%' || l[at - 1] == '<')))
                continue;
            while (b && (l[b - 1] == ' ' || l[b - 1] == ':' || l[b - 1] == '='))
                b--;
            bool form = b >= 4 && find_ci(l, "user", b - 4) == b - 4 && (b == 4 || !word_char(l[b - 5]));
            bool path = (at && is_sep(l[at - 1])) || (after < l.size() && is_sep(l[after]));
            if (path || form || word)
                l.replace(at, n.size(), "<user>");
        }
    }
    for (size_t at = 0; at + 47 <= l.size(); at++) {
        bool fp = (!at || (!isxdigit((unsigned char)l[at - 1]) && l[at - 1] != ':')) &&
                  (at + 47 == l.size() || (!isxdigit((unsigned char)l[at + 47]) && l[at + 47] != ':'));
        for (size_t i = 0; fp && i < 47; i++)
            fp = i % 3 == 2 ? l[at + i] == ':' : isxdigit((unsigned char)l[at + i]) != 0;
        if (fp)
            l.erase(at, 39);
    }
    for (size_t at = 0; at + 36 <= l.size(); at++) {
        bool guid = bounded(l, at, 36);
        for (size_t i = 0; guid && i < 36; i++)
            guid = i == 8 || i == 13 || i == 18 || i == 23 ? l[at + i] == '-' : isxdigit((unsigned char)l[at + i]) != 0;
        if (guid)
            l.replace(at, 36, l.rfind("disk ", 0) == 0 ? "<disk>" : "<guid>");
    }
    for (size_t at = find_ci(l, "bearer", 0); at != std::string::npos; at = find_ci(l, "bearer", at + 1)) {
        size_t v = past_quotes(l, at + 6), e = std::min(l.find_first_of(" \t\"'\\", v), l.size());
        if (v > at + 6 && v < l.size() && l.compare(v, e - v, kSecret) != 0)
            l.replace(v, e - v, kSecret);
    }
    for (const char* k : kSecretKeys) {
        bool link = strcmp(k, "key") == 0, word = link || strcmp(k, "token") == 0;
        for (size_t at = find_ci(l, k, 0); at != std::string::npos; at = find_ci(l, k, at + 1)) {
            size_t e = past_quotes(l, at + strlen(k));
            bool joined = link && at && word_char(l[at - 1]) && l.compare(at, 3, "Key") != 0;
            if (joined || e >= l.size() || (l[e] != '=' && l[e] != ':'))
                continue;
            size_t v = past_quotes(l, e + 1);
            size_t end = word ? std::min(l.find_first_of(" \t\"'\\", v), l.size()) : l.size();
            if (v < l.size() && l.compare(v, end - v, kSecret) != 0)
                l.replace(v, end - v, kSecret);
        }
    }
    for (size_t at = l.find("eyJ"); at != std::string::npos;) {
        size_t e = at + 3;
        while (e < l.size() && jwt_char(l[e]))
            e++;
        if (l.compare(e, 4, ".eyJ") != 0) {
            at = l.find("eyJ", e);
            continue;
        }
        for (e += 4; e < l.size() && jwt_char(l[e]);)
            e++;
        if (e + 1 < l.size() && l[e] == '.' && jwt_char(l[e + 1]))
            for (e++; e < l.size() && jwt_char(l[e]);)
                e++;
        l.replace(at, e - at, kSecret);
        at = l.find("eyJ", at + strlen(kSecret));
    }
    for (size_t at = find_ci(l, "sk", 0); at != std::string::npos; at = find_ci(l, "sk", at + 1)) {
        if (at && word_char(l[at - 1]))
            continue;
        size_t b = past_quotes(l, at + 2), e = 0;
        if (b < l.size() && (l[b] == ':' || l[b] == '='))
            b = past_quotes(l, b + 1);
        for (e = b; e < l.size() && isxdigit((unsigned char)l[e]);)
            e++;
        if (e - b >= 32)
            l.replace(b, e - b, kSecret);
    }
    for (size_t at = find_ci(l, "-----begin ", 0); at != std::string::npos; at = find_ci(l, "-----begin ", at + 1)) {
        size_t b = at + 11, e = l.find("-----", b);
        if (find_ci(l.substr(b, e == std::string::npos ? e : e - b), "private key", 0) == std::string::npos)
            continue;
        size_t end = find_ci(l, "-----end ", b);
        end = end == std::string::npos ? end : l.find("-----", end + 9);
        l.replace(at, end == std::string::npos ? end : end + 5 - at, kSecret);
    }
    size_t pb = stamp_end(l), pe = 0, up = 0, low = 0, hex = 0;
    while (pb < l.size() && (l[pb] == ' ' || l[pb] == '\t'))
        pb++;
    for (pe = pb; pe < l.size() && (word_char(l[pe]) || l[pe] == '+' || l[pe] == '/'); pe++) {
        up += isupper((unsigned char)l[pe]) != 0;
        low += islower((unsigned char)l[pe]) != 0;
        hex += isxdigit((unsigned char)l[pe]) || l[pe] == 'x' || l[pe] == 'X';
    }
    size_t run = pe - pb;
    while (pe < l.size() && pe < pb + run + 2 && l[pe] == '=')
        pe++;
    size_t pt = pe;
    while (pt < l.size() && (l[pt] == ' ' || l[pt] == '\t'))
        pt++;
    if (run >= kPemRun && pt == l.size() && up && low && run > up + low && run > hex)
        l.replace(pb, pe - pb, kSecret);
    for (size_t a = l.find_first_of("@%"); a != std::string::npos; a = l.find_first_of("@%", a + 1)) {
        size_t at_len = l[a] == '@' ? 1 : l.compare(a, 3, "%40") == 0 ? 3 : 0;
        if (!at_len)
            continue;
        size_t s = a, e = a + at_len, end = 0, dots = 0;
        while (s && mail_char(l[s - 1], true))
            s--;
        for (size_t f = e;; f = ++e) {
            while (e < l.size() && mail_char(l[e], false))
                e++;
            if (e == f)
                break;
            end = e;
            if (e + 1 >= l.size() || l[e] != '.' || !mail_char(l[e + 1], false))
                break;
            dots++;
        }
        if (s == a || !dots)
            continue;
        l.replace(s, end - s, kMail);
        a = s + strlen(kMail) - 1;
    }
    return l;
}

std::string scrubbed_name(const std::string& name, const Scrub& s)
{
    std::string l = scrubbed(name, s);
    for (const std::string& n : s.users)
        for (size_t at = find_ci(l, n, 0), next = 0; at != std::string::npos; at = find_ci(l, n, next)) {
            next = at + 1;
            if (bounded(l, at, n.size()) && !(at && (l[at - 1] == '%' || l[at - 1] == '<'))) {
                l.replace(at, n.size(), "<user>");
                next = at + 6;
            }
        }
    return l;
}

namespace {

constexpr size_t kMaskNodes = 96, kNoPos = std::string_view::npos, kMaskSteps = 1 << 26;

struct MaskNode {
    char kind = 0, c = 0;
    uint16_t from = 0, to = 0, min = 1, max = 1;
    uint8_t group = 0;
    bool neg = false;
};

struct MaskRule {
    std::string_view pat, rep;
    std::array<MaskNode, kMaskNodes> nodes{};
    size_t n = 0;
    uint8_t groups = 0;
    bool global = false, ok = false, anchor = false;
};

constexpr size_t rule_part(std::string_view l, size_t at)
{
    while (at < l.size() && l[at] != '/')
        at += l[at] == '\\' ? 2 : 1;
    return at < l.size() ? at : kNoPos;
}

constexpr size_t rule_count(std::string_view p, size_t& i)
{
    size_t j = i + 2, n = 0;
    while (j < p.size() && p[j] >= '0' && p[j] <= '9' && n < 1000)
        n = n * 10 + (size_t)(p[j++] - '0');
    if (j == i + 2 || p.substr(j, 2) != "\\}" || n == 0 || n > 255)
        return 0;
    i = j + 2;
    return n;
}

constexpr bool rule_add(MaskRule& r, const MaskNode& x)
{
    if (r.n == kMaskNodes)
        return false;
    r.nodes[r.n++] = x;
    return true;
}

constexpr MaskRule mask_rule(std::string_view l)
{
    MaskRule r;
    size_t pe = l.size() > 2 && l[0] == 's' && l[1] == '/' ? rule_part(l, 2) : kNoPos;
    size_t re = pe == kNoPos ? kNoPos : rule_part(l, pe + 1);
    if (re == kNoPos || (l.substr(re + 1) != "" && l.substr(re + 1) != "g"))
        return r;
    r.pat = l.substr(2, pe - 2);
    r.rep = l.substr(pe + 1, re - pe - 1);
    r.global = l.substr(re + 1) == "g";
    std::string_view p = r.pat;
    size_t open = kNoPos, i = 0;
    bool fixed = false;
    while (i < p.size()) {
        MaskNode x;
        char c = p[i];
        if (c == '^' && i == 0) {
            r.anchor = true;
            i++;
            continue;
        }
        if (p.substr(i, 2) == "\\(") {
            if (open != kNoPos || r.groups == 9)
                return r;
            x.kind = '(';
            x.group = ++r.groups;
            open = r.n;
            if (!rule_add(r, x))
                return r;
            i += 2;
            continue;
        }
        if (p.substr(i, 2) == "\\)") {
            x.kind = ')';
            x.group = r.groups;
            if (open == kNoPos || !rule_add(r, x))
                return r;
            i += 2;
            size_t from = open, to = r.n, times = p.substr(i, 2) == "\\{" ? rule_count(p, i) : 1;
            open = kNoPos;
            if (times == 0 || (i < p.size() && p[i] == '*'))
                return r;
            for (size_t k = 1; k < times; k++)
                for (size_t j = from; j < to; j++)
                    if (!rule_add(r, r.nodes[j]))
                        return r;
            continue;
        }
        if (c == '$') {
            x.kind = '$';
            if (i + 1 != p.size() || !rule_add(r, x))
                return r;
            i++;
            continue;
        }
        if (c == '[') {
            size_t j = i + 1;
            x.neg = j < p.size() && p[j] == '^';
            j += x.neg ? 1 : 0;
            x.from = (uint16_t)j;
            if (j < p.size() && p[j] == ']')
                return r;
            while (j < p.size() && p[j] != ']' && p[j] != '[' && p[j] != '\\')
                j++;
            if (j == p.size() || p[j] != ']')
                return r;
            x.kind = '[';
            x.to = (uint16_t)j;
            i = j + 1;
        } else if (c == '\\') {
            if (i + 1 >= p.size() || (p[i + 1] != '.' && p[i + 1] != '/'))
                return r;
            x.kind = 'c';
            x.c = p[i + 1];
            i += 2;
        } else if (c == '*' || c == '^' || c == ']') {
            return r;
        } else {
            x.kind = c == '.' ? '.' : 'c';
            x.c = c;
            i++;
        }
        if (i < p.size() && p[i] == '*') {
            x.min = 0;
            x.max = 0xffff;
            i++;
        } else if (p.substr(i, 2) == "\\{") {
            size_t n = rule_count(p, i);
            if (n == 0)
                return r;
            x.min = x.max = (uint16_t)n;
        }
        fixed = fixed || x.min > 0;
        if (!rule_add(r, x))
            return r;
    }
    for (size_t k = 0; k < r.rep.size(); k++) {
        char c = r.rep[k], d = k + 1 < r.rep.size() ? r.rep[k + 1] : 0;
        if (c == '&' || (c == '\\' && d != '/' && (d < '1' || d > '0' + r.groups)))
            return r;
        k += c == '\\' ? 1 : 0;
    }
    r.ok = open == kNoPos && fixed;
    return r;
}

#define FD_LOGMASK(n, s)                                                                                               \
    static_assert(mask_rule(s).ok, "build/rootfs/usr/libexec/funeos-logmask.sed line " #n                              \
                                   " uses a form the installer's log mask does not read");
#include "logmask.inc"
#undef FD_LOGMASK

#define FD_LOGMASK(n, s) s,
constexpr std::string_view kMaskLines[] = {
#include "logmask.inc"
};
#undef FD_LOGMASK

class MaskRun {
public:
    MaskRun(const MaskRule& r, std::string_view t, size_t& left) : r_(r), t_(t), left_(left)
    {
        for (size_t g = 0; g < 10; g++)
            b[g] = e[g] = kNoPos;
    }

    bool run(size_t k, size_t at, size_t& end)
    {
        if (!left_)
            return false;
        left_--;
        if (k == r_.n) {
            end = at;
            return true;
        }
        const MaskNode& x = r_.nodes[k];
        if (x.kind == '(' || x.kind == ')') {
            size_t& slot = x.kind == '(' ? b[x.group] : e[x.group];
            size_t old = slot;
            slot = at;
            if (run(k + 1, at, end))
                return true;
            slot = old;
            return false;
        }
        if (x.kind == '$')
            return at == t_.size() && run(k + 1, at, end);
        size_t most = 0;
        while (most < x.max && at + most < t_.size() && left_ && one(x, t_[at + most])) {
            most++;
            left_--;
        }
        for (size_t c = most + 1; c-- > x.min;)
            if (run(k + 1, at + c, end))
                return true;
        return false;
    }

    size_t b[10], e[10];

private:
    bool one(const MaskNode& x, char c) const
    {
        if (x.kind != '[')
            return x.kind == '.' || c == x.c;
        bool in = false;
        for (size_t k = x.from; k < x.to; k++) {
            bool range = k + 2 < x.to && r_.pat[k + 1] == '-';
            in = in || (range ? c >= r_.pat[k] && c <= r_.pat[k + 2] : c == r_.pat[k]);
            k += range ? 2 : 0;
        }
        return in != x.neg;
    }

    const MaskRule& r_;
    std::string_view t_;
    size_t& left_;
};

std::string mask_apply(const MaskRule& r, const std::string& line, size_t& left)
{
    std::string out;
    size_t at = 0;
    for (size_t s = 0; s < line.size() && left && (!r.anchor || s == 0); s++) {
        MaskRun m(r, line, left);
        size_t end = 0;
        if (!m.run(0, s, end))
            continue;
        out.append(line, at, s - at);
        for (size_t k = 0; k < r.rep.size(); k++) {
            char c = r.rep[k];
            if (c != '\\') {
                out += c;
                continue;
            }
            char d = r.rep[++k];
            size_t g = (size_t)(d - '0');
            if (d == '/')
                out += d;
            else if (m.b[g] != kNoPos && m.e[g] != kNoPos && m.e[g] >= m.b[g])
                out.append(line, m.b[g], m.e[g] - m.b[g]);
        }
        at = end;
        if (!r.global)
            break;
        s = end - 1;
    }
    return out.append(line, at, std::string::npos);
}

}

std::string logmask(const std::string& line)
{
    static const std::vector<MaskRule> rules = [] {
        std::vector<MaskRule> v;
        for (std::string_view l : kMaskLines)
            v.push_back(mask_rule(l));
        return v;
    }();
    if (line.size() > 0xffff)
        return "xx";
    std::string l = line;
    size_t left = kMaskSteps;
    for (const MaskRule& r : rules)
        l = mask_apply(r, l, left);
    return left ? l : "xx";
}

void serial_words(const std::string& l, std::vector<std::string>& keys, const std::string& data)
{
    harvest(l, "serial ", l.find(" open ") != std::string::npos, false, keys);
    harvest(l, "serial number ", false, false, keys);
    harvest(l, "emmc cid ", false, true, keys);
    harvest(l, "/device/cid: ", false, false, keys);
    for (size_t at = l.find("dx160 key "); at != std::string::npos; at = l.find("dx160 key ", at + 10)) {
        size_t nl = l.find('\n', at), cid = l.find(" cid ", at), w = l.find_first_of(" \n", at + 10);
        size_t e = cid < nl ? l.find_first_not_of("0123456789abcdef", cid + 5) : cid;
        if (l.compare(at + 10, strlen(kDX160Prefix), kDX160Prefix) == 0)
            keys.push_back(l.substr(at + 10, w - at - 10));
        if (cid < nl && hex32(l.substr(cid + 5, e - cid - 5)))
            keys.push_back(l.substr(cid + 5, 32));
    }
    harvest(l, "expect ", false, false, keys);
    harvest(l, "serialno OKAY ", true, false, keys);
    harvest(l, "drained OKAY", false, false, keys);
    for (size_t u = l.find(kUnusable); u != std::string::npos; u = l.find(kUnusable, u + 1)) {
        size_t b = u + strlen(kUnusable), e = l.rfind(')', l.find('\n', b));
        std::string w = e != std::string::npos && e > b ? l.substr(b, e - b) : "";
        if (w.find_first_of("0123456789") != std::string::npos && w.rfind("0x", 0) != 0)
            keys.push_back(w);
    }
    for (size_t at = l.find(kBatteryLine); at != std::string::npos; at = l.find(kBatteryLine, at + 1)) {
        size_t b = at + strlen(kBatteryLine), e = l.find('\n', b);
        std::string v = l.substr(b, e == std::string::npos ? std::string::npos : e - b);
        std::string c = v.substr(v.find_last_of(' ') + 1);
        if (std::count(v.begin(), v.end(), ' ') == 2 && hex32(c))
            keys.push_back(c);
    }
    std::string units = lower(path_join(data, "units"));
    for (size_t at = data.empty() ? std::string::npos : find_ci(l, units, 0); at != std::string::npos;
         at = find_ci(l, units, at + 1)) {
        size_t b = at + units.size() + 1, e = b;
        if (b > l.size() || !is_sep(l[b - 1]))
            continue;
        while (e < l.size() && (word_char(l[e]) || l[e] == '.' || l[e] == '_' || l[e] == '-'))
            e++;
        if (unit_key_ok(l.substr(b, e - b)))
            keys.push_back(l.substr(b, e - b));
    }
#ifdef _WIN32
    for (size_t at = find_ci(l, "usb\\vid_", 0); at != std::string::npos; at = find_ci(l, "usb\\vid_", at + 8)) {
        size_t b = l.find('\\', at + 4), e = b;
        if (b == std::string::npos || l.find_first_of(" '\"", at + 4) < b)
            continue;
        while (e + 1 < l.size() && word_char(l[e + 1]))
            e++;
        if (e > b && (e + 1 >= l.size() || l[e + 1] != '&'))
            keys.push_back(l.substr(b + 1, e - b));
    }
#endif
}

Scrub scrub_make(const ScrubSeed& in)
{
    Scrub s;
    std::vector<std::string> keys = in.keys, units;
    if (!in.data.empty())
        unit_serials(in.data, units, nullptr);
    for (size_t i = 0; i < keys.size(); i++) {
        std::string k = lower(keys[i]);
        bool ok = unit_key_ok(k), plain = k.find_first_of("0123456789") == std::string::npos || k.rfind("0x", 0) == 0;
        bool had = k.size() < 2 || (!ok && plain);
        for (const auto& h : s.serials)
            had = had || h.first == k;
        if (had)
            continue;
        std::string tag = ok && k.size() >= 5 ? log_tag(k, units) : "<serial>";
        s.serials.push_back({k, tag == "player-" + k ? "<serial>" : tag});
        if (ok && !key_cid(k).empty())
            keys.push_back(key_cid(k));
    }
    for (const std::string& d : in.backups)
        s.folders.push_back({d, "%BACKUP%"});
    s.below = s.folders.size();
    s.folders.push_back({in.data, "%DATA%"});
    for (const std::string& d : in.releases)
        s.folders.push_back({d, "%RELEASE%"});
    std::string home = home_dir(), name;
    while (!home.empty() && is_sep(home.back()))
        home.pop_back();
#ifdef _WIN32
    s.folders.push_back({narrow(_wgetenv(L"LOCALAPPDATA")), "%LOCALAPPDATA%"});
    s.folders.push_back({home, "%USERPROFILE%"});
    wchar_t user[257] = {};
    DWORD n = 257;
    if (GetUserNameW(user, &n))
        name = lower(narrow(user));
#else
    s.folders.push_back({home, "~"});
    const struct passwd* pw = getpwuid(getuid());
    if (pw && pw->pw_name)
        name = lower(pw->pw_name);
#endif
    size_t cut = home.find_last_of("\\/");
    std::string base = cut == std::string::npos ? "" : lower(home.substr(cut + 1));
    if (!name.empty())
        s.users.push_back(name);
    if (!base.empty() && base != name)
        s.users.push_back(base);
    std::sort(s.users.begin(), s.users.end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    std::vector<std::pair<std::string, std::string>> forms;
    size_t below = 0;
    for (size_t i = 0; i < s.folders.size(); i++) {
        std::string a = lower(scrub_clean(s.folders[i].first)), b = lower(clean_text(s.folders[i].first, " ", ""));
        for (std::string* f : {&a, &b})
            while (!f->empty() && is_sep(f->back()))
                f->pop_back();
        for (const std::string* f : {&a, &b}) {
            bool had = false;
            for (const auto& x : forms)
                had = had || x.first == *f;
            if (!had)
                forms.push_back({*f, s.folders[i].second});
        }
        if (i + 1 == s.below)
            below = forms.size();
    }
    s.folders.swap(forms);
    s.below = below;
    return s;
}

}
