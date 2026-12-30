#include "lrcform.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <utility>

#include "../core/log.h"
#include "../core/prof.h"
#include "util.h"

namespace fd {

namespace {

constexpr int64_t kLast = 100LL * 3600 * 1000 - 1;
constexpr size_t kDepth = 48, kWords = 512, kRows = 1024, kKeyMax = 64;

struct Piece {
    int64_t at = -1, end = -1;
    bool gap = false;
    std::string text;
};

enum class Gap : uint8_t { None, Fold, Space };

bool wide(uint32_t c) { return c >= 0x2E80 && !(c >= 0xAC00 && c < 0xD7B0); }

struct Voice {
    std::vector<Piece> v;
    Gap gap = Gap::None;
    uint32_t last = 0;

    void clear()
    {
        v.clear();
        gap = Gap::None;
        last = 0;
    }

    bool empty() const { return last == 0; }

    void open(int64_t at, int64_t end)
    {
        if (!v.empty() && v.back().text.empty())
            v.pop_back();
        if (v.size() < kWords)
            v.push_back({at, end, false, {}});
    }

    void text(std::string_view s)
    {
        const char *p = s.data(), *e = p + s.size();
        while (p < e) {
            const char* from = p;
            uint32_t c = utf8_next(p, e);
            if (c == '\n' || c == '\r') {
                gap = gap == Gap::None ? Gap::Fold : gap;
                continue;
            }
            if (c <= ' ' || c == 0x7F) {
                if (gap != Gap::Fold)
                    gap = Gap::Space;
                continue;
            }
            if (v.empty())
                v.push_back({});
            bool space = last && (gap == Gap::Space || (gap == Gap::Fold && !(wide(last) && wide(c))));
            if (space && v.back().text.empty())
                v.back().gap = true;
            else if (space)
                v.back().text += ' ';
            v.back().text.append(from, (size_t)(p - from));
            gap = Gap::None;
            last = c;
        }
    }
};

void put_stamp(std::string& out, int64_t ms, char open)
{
    char b[48];
    ms = std::clamp<int64_t>(ms, 0, kLast);
    snprintf(b, sizeof b, "%c%02d:%02d.%03d%c", open, (int)(ms / 60000), (int)(ms / 1000 % 60), (int)(ms % 1000),
             open == '[' ? ']' : '>');
    out += b;
}

void put_voice(std::string& out, const Voice& s, int64_t end)
{
    int64_t open = -1;
    for (const Piece& w : s.v) {
        if (w.text.empty())
            continue;
        if (w.at >= 0 && open >= 0 && open < w.at)
            put_stamp(out, open, '<');
        if (w.gap)
            out += ' ';
        if (w.at >= 0) {
            put_stamp(out, w.at, '<');
            open = w.end;
        }
        out += w.text;
    }
    if (open < 0)
        open = end;
    if (open >= 0)
        put_stamp(out, open, '<');
}

int64_t first_of(const Voice& s)
{
    for (const Piece& w : s.v)
        if (w.at >= 0 && !w.text.empty())
            return w.at;
    return -1;
}

bool opens(const Voice& s)
{
    for (const Piece& w : s.v)
        if (!w.text.empty())
            return w.at < 0 && w.text[0] == '[';
    return false;
}

struct Row {
    int64_t at = -1, end = -1;
    Voice main, back, roman, other;
    std::string key;

    void clear()
    {
        at = end = -1;
        for (Voice* s : {&main, &back, &roman, &other})
            s->clear();
        key.clear();
    }
};

class Sheet {
public:
    explicit Sheet(std::string& out) : out_(out) {}
    bool full() const { return cut_; }
    bool any() const { return timed_ || !plain_.empty(); }

    void keep(bool roman, std::string key, const Voice& s)
    {
        std::string t;
        put_voice(t, s, -1);
        if (key.empty() || s.empty() || held_ + t.size() > kLrcCap || kept_.size() >= 2 * kRows)
            return;
        held_ += t.size() + key.size();
        kept_.push_back({std::move(key), std::move(t), roman});
    }

    void put(Row& r)
    {
        Voice& lead = r.main.empty() ? r.back : r.main;
        if (lead.empty() || cut_)
            return;
        int64_t at = first_of(lead), back = first_of(r.back);
        if (at >= 0 && back >= 0 && back < at)
            at = back;
        if (r.at >= 0 && (at < 0 || r.at < at))
            at = r.at;
        std::string t;
        if (at < 0) {
            put_voice(t, lead, -1);
            if (!timed_ && plain_.size() + t.size() < kLrcCap)
                plain_ += t + "\n";
            return;
        }
        put_stamp(t, at, '[');
        if (opens(lead))
            t += ' ';
        put_voice(t, lead, r.end);
        t += '\n';
        if (&lead == &r.main && !r.back.empty())
            role(t, "[bg:]", r.back);
        const std::string* roman = r.roman.empty() ? find(r.key, true) : nullptr;
        const std::string* other = r.other.empty() ? find(r.key, false) : nullptr;
        if (roman)
            t += "[ro:]" + *roman + "\n";
        else if (!r.roman.empty())
            role(t, "[ro:]", r.roman);
        if (other)
            t += "[tr:]" + *other + "\n";
        else if (!r.other.empty())
            role(t, "[tr:]", r.other);
        if (rows_ >= kRows || out_.size() + t.size() > kLrcCap) {
            cut_ = true;
            return;
        }
        out_ += t;
        rows_++;
        timed_ = true;
        plain_.clear();
    }

    void shift(int64_t ms)
    {
        if (ms && out_.empty())
            out_ = "[offset:" + std::to_string(ms) + "]\n";
    }

    bool end()
    {
        if (!timed_)
            out_ = std::move(plain_);
        return !out_.empty();
    }

private:
    struct Kept {
        std::string key, text;
        bool roman = false;
    };

    static void role(std::string& t, const char* tag, const Voice& s)
    {
        t += tag;
        put_voice(t, s, -1);
        t += '\n';
    }

    const std::string* find(const std::string& key, bool roman)
    {
        for (size_t i = 0; !key.empty() && i < kept_.size(); i++) {
            size_t k = (from_ + i) % kept_.size();
            if (kept_[k].roman == roman && kept_[k].key == key) {
                from_ = k;
                return &kept_[k].text;
            }
        }
        return nullptr;
    }

    std::string& out_;
    std::string plain_;
    std::vector<Kept> kept_;
    size_t held_ = 0, from_ = 0, rows_ = 0;
    bool cut_ = false, timed_ = false;
};

bool number(std::string_view s, size_t most, int64_t& v)
{
    if (s.empty() || s.size() > most)
        return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + (c - '0');
    }
    return true;
}

bool decimal(std::string_view s, double& v)
{
    size_t dot = s.find('.');
    int64_t whole = 0, part = 0;
    if (!number(s.substr(0, dot), 9, whole))
        return false;
    v = (double)whole;
    if (dot == std::string_view::npos)
        return true;
    std::string_view f = s.substr(dot + 1, 6);
    if (!number(f, 6, part))
        return false;
    double by = 1;
    for (size_t i = 0; i < f.size(); i++)
        by *= 10;
    v += (double)part / by;
    return true;
}

struct Rates {
    double frame = 30, tick = 0;
    bool framed = false;
};

int64_t clip(double ms) { return ms >= 0 && ms <= (double)kLast ? (int64_t)(ms + 0.5) : -1; }

int64_t ttml_time(std::string_view s, const Rates& r)
{
    s = trim_view(s);
    double v = 0;
    if (s.empty())
        return -1;
    if (s.find(':') == std::string_view::npos) {
        size_t n = s.find_first_not_of("0123456789.");
        std::string_view unit = n == std::string_view::npos ? std::string_view("s") : s.substr(n);
        if (!decimal(s.substr(0, n), v))
            return -1;
        double by = unit == "h"    ? 3600000
                    : unit == "m"  ? 60000
                    : unit == "s"  ? 1000
                    : unit == "ms" ? 1
                    : unit == "f"  ? 1000 / r.frame
                    : unit == "t"  ? 1000 / (r.tick > 0 ? r.tick : r.framed ? r.frame : 1)
                                   : -1;
        return clip(v * by);
    }
    std::string_view part[4];
    size_t n = 0;
    for (;; n++) {
        size_t c = s.find(':');
        if (n == 4)
            return -1;
        part[n] = s.substr(0, c);
        if (c == std::string_view::npos)
            break;
        s.remove_prefix(c + 1);
    }
    n++;
    double frames = 0, total = 0;
    if (n == 4 && !decimal(part[3], frames))
        return -1;
    for (size_t i = 0; i < std::min<size_t>(n, 3); i++) {
        if (!decimal(part[i], v))
            return -1;
        total = total * 60 + v;
    }
    return clip(total * 1000 + frames * 1000 / r.frame);
}

void unescape(std::string_view s, std::string& out)
{
    out.clear();
    for (size_t i = 0; i < s.size(); i++) {
        size_t e = s[i] == '&' ? s.substr(i, 12).find(';') : std::string_view::npos;
        if (e == std::string_view::npos) {
            out += s[i];
            continue;
        }
        std::string_view n = s.substr(i + 1, e - 1);
        uint32_t c = n == "amp" ? '&' : n == "lt" ? '<' : n == "gt" ? '>' : n == "quot" ? '"' : n == "apos" ? '\'' : 0;
        if (n.size() > 1 && n[0] == '#') {
            bool hex = n[1] == 'x' || n[1] == 'X';
            for (char d : n.substr(hex ? 2 : 1)) {
                int k = d >= '0' && d <= '9' ? d - '0' : hex ? (d | 32) - 'a' + 10 : -1;
                c = k < 0 || k > (hex ? 15 : 9) || c > 0x10FFFF ? 0x110000 : c * (hex ? 16 : 10) + (uint32_t)k;
            }
            if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
                c = 0;
        }
        if (!c) {
            out += s[i];
            continue;
        }
        utf8_put(out, c);
        i += e;
    }
}

std::string_view local(std::string_view name)
{
    size_t c = name.rfind(':');
    return c == std::string_view::npos ? name : name.substr(c + 1);
}

struct Xml {
    enum Kind : uint8_t { Open, Close, Text, Raw, End };

    std::string_view s;
    size_t at = 0;
    std::string_view name, body;
    bool shut = false;

    static bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

    size_t past(std::string_view what, size_t from) const
    {
        size_t e = s.find(what, from);
        return e == std::string_view::npos ? s.size() : e + what.size();
    }

    Kind next()
    {
        while (at < s.size()) {
            if (s[at] != '<') {
                size_t e = std::min(s.find('<', at), s.size());
                body = s.substr(at, e - at);
                at = e;
                return Text;
            }
            std::string_view h = s.substr(at);
            if (h.substr(0, 4) == "<!--") {
                at = past("-->", at + 4);
            } else if (h.substr(0, 9) == "<![CDATA[") {
                size_t e = std::min(s.find("]]>", at + 9), s.size());
                body = s.substr(at + 9, e - at - 9);
                at = std::min(e + 3, s.size());
                return Raw;
            } else if (h.substr(0, 2) == "<?") {
                at = past("?>", at + 2);
            } else if (h.substr(0, 2) == "<!") {
                int in = 0;
                for (at += 2; at < s.size() && (s[at] != '>' || in > 0); at++)
                    in += s[at] == '[' ? 1 : s[at] == ']' ? -1 : 0;
                at = std::min(at + 1, s.size());
            } else {
                return tag();
            }
        }
        return End;
    }

    bool attr(std::string_view& key, std::string_view& value)
    {
        size_t i = 0;
        while (i < body.size() && (blank(body[i]) || body[i] == '/'))
            i++;
        size_t a = i;
        while (i < body.size() && !blank(body[i]) && body[i] != '=')
            i++;
        key = body.substr(a, i - a);
        while (i < body.size() && blank(body[i]))
            i++;
        if (key.empty() || i >= body.size() || body[i] != '=')
            return false;
        for (i++; i < body.size() && blank(body[i]);)
            i++;
        if (i >= body.size() || (body[i] != '"' && body[i] != '\''))
            return false;
        size_t e = body.find(body[i], i + 1);
        if (e == std::string_view::npos)
            return false;
        value = body.substr(i + 1, e - i - 1);
        body.remove_prefix(e + 1);
        return true;
    }

private:
    Kind tag()
    {
        bool close = at + 1 < s.size() && s[at + 1] == '/';
        size_t a = at + 1 + close, i = a;
        while (i < s.size() && !blank(s[i]) && s[i] != '>' && s[i] != '/')
            i++;
        name = s.substr(a, i - a);
        size_t b = i;
        char in = 0;
        for (; i < s.size() && (in || s[i] != '>'); i++)
            if (in ? s[i] == in : s[i] == '"' || s[i] == '\'')
                in = in ? 0 : s[i];
        if (i >= s.size()) {
            at = s.size();
            return End;
        }
        shut = i > b && s[i - 1] == '/';
        body = s.substr(b, i - b - shut);
        at = i + 1;
        return close ? Close : Open;
    }
};

enum class El : uint8_t { Other, Row, Span, Text, Skip };
enum class To : uint8_t { None, Main, Back, Roman, Other };

struct Node {
    El el = El::Other;
    To to = To::None;
    bool timed = false, seq = false;
    int64_t at = 0, end = -1, next = 0, raw = -1;
};

class Ttml {
public:
    Ttml(std::string_view s, Sheet& out) : s_(s), out_(out) {}

    bool run()
    {
        inner_ = false;
        walk(true);
        inner_ = inside_ > outside_ || (chained_ && !outside_);
        walk(false);
        return seen_;
    }

private:
    void walk(bool count)
    {
        Xml x{s_};
        std::vector<Node> up;
        size_t over = 0;
        std::string t;
        row_.clear();
        rates_ = Rates{};
        roman_ = row_open_ = listed_ = false;
        lists_[0] = lists_[1] = 0;
        up.reserve(kDepth);
        for (Xml::Kind k = x.next(); k != Xml::End && (count || !out_.full()); k = x.next()) {
            if (k == Xml::Text || k == Xml::Raw) {
                if (count || up.empty() || up.back().to == To::None)
                    continue;
                if (k == Xml::Text)
                    unescape(x.body, t);
                voice(up.back().to).text(k == Xml::Text ? std::string_view(t) : x.body);
                continue;
            }
            if (k == Xml::Close) {
                if (over) {
                    over--;
                    continue;
                }
                if (local(x.name) == "p" &&
                    std::any_of(up.begin(), up.end(), [](const Node& n) { return n.el == El::Row; }))
                    while (up.back().el != El::Row)
                        close(up, count);
                if (!up.empty())
                    close(up, count);
                continue;
            }
            bool shut = x.shut;
            if (up.size() >= kDepth) {
                over += !shut;
                continue;
            }
            open(x, up, count);
            if (shut)
                close(up, count);
        }
    }

    Voice& voice(To to)
    {
        return to == To::Back ? row_.back : to == To::Roman ? row_.roman : to == To::Other ? row_.other : row_.main;
    }

    void open(Xml& x, std::vector<Node>& up, bool count)
    {
        std::string_view name = local(x.name), key, value, begin, end, dur, role, id, of, ruby;
        bool seq = false;
        double mul = 1;
        while (x.attr(key, value)) {
            std::string_view k = local(key);
            if (k == "begin")
                begin = value;
            else if (k == "end")
                end = value;
            else if (k == "dur")
                dur = value;
            else if (k == "role")
                role = value;
            else if (k == "key" || (k == "id" && id.empty()))
                id = value;
            else if (k == "ruby")
                ruby = value;
            else if (k == "for")
                of = value;
            else if (k == "timeContainer")
                seq = value == "seq";
            else if (k == "frameRate")
                rates_.framed = decimal(value, rates_.frame);
            else if (k == "tickRate")
                decimal(value, rates_.tick);
            else if (k == "frameRateMultiplier")
                mul = ratio(value);
        }
        rates_.frame = std::max(1.0, rates_.frame * mul);
        if (up.empty() && name == "tt")
            seen_ = true;
        Node top = up.empty() ? Node{} : up.back(), n;
        n.seq = seq;
        n.to = top.to;
        int64_t b = ttml_time(begin, rates_), e = ttml_time(end, rates_), d = ttml_time(dur, rates_);
        bool head = top.el == El::Text || top.el == El::Skip;
        if (top.el == El::Skip || (n.to != To::None && (ruby.substr(0, 4) == "text" || ruby == "delimiter"))) {
            n.el = El::Skip;
            n.to = To::None;
        } else if (name == "p" && !row_open_) {
            n.el = El::Row;
            n.to = To::Main;
        } else if (name == "span" && n.to != To::None) {
            n.el = El::Span;
            if (role == "x-bg" && n.to == To::Main)
                n.to = To::Back;
            else if (role == "x-roman" || role == "x-translation")
                n.to = n.to == To::Back ? To::None : role == "x-roman" ? To::Roman : To::Other;
            if (top.to == To::Main && (n.to == To::Roman || n.to == To::Other) && !voice(n.to).empty())
                n.to = To::None;
        } else if (name == "translation" || name == "transliteration") {
            roman_ = name == "transliteration";
            listed_ = !lists_[roman_]++;
        } else if (name == "text" && !of.empty() && !row_open_) {
            n.el = El::Text;
            n.to = To::Main;
        } else if (name == "br" && n.to != To::None && !count) {
            voice(n.to).text(" ");
        } else if (n.to != To::None && (name == "rt" || name == "rp" || name == "metadata" || name == "title" ||
                                        name == "desc")) {
            n.el = El::Skip;
            n.to = To::None;
        }
        n.raw = b >= 0 ? b : top.raw;
        if (count && b >= 0 && top.raw > 0 && !head)
            (b < top.raw ? inside_ : outside_)++;
        int64_t base = !inner_ ? 0 : top.seq ? top.next : top.at;
        const bool chain = top.seq && b < 0 && (d >= 0 || e >= 0);
        chained_ = chained_ || (count && chain);
        n.timed = b >= 0 || (inner_ && chain);
        n.at = b >= 0 ? std::min(base + b, kLast) : inner_ ? base : top.at;
        n.end = e >= 0 ? std::min(base + e, kLast) : -1;
        if (d >= 0 && (n.end < 0 || n.at + d < n.end))
            n.end = std::min(n.at + d, kLast);
        n.next = n.at;
        if (!count && (n.el == El::Row || n.el == El::Text)) {
            row_.clear();
            unescape((n.el == El::Row ? id : of).substr(0, kKeyMax), row_.key);
            row_.at = n.timed || (inner_ && b < 0 && n.at > 0) ? n.at : -1;
            row_.end = n.end;
        } else if (!count && n.el == El::Span && n.timed && n.to != To::None) {
            voice(n.to).open(n.at, n.end);
        }
        row_open_ = row_open_ || n.el == El::Row || n.el == El::Text;
        up.push_back(n);
    }

    void close(std::vector<Node>& up, bool count)
    {
        Node n = up.back();
        up.pop_back();
        if (!up.empty())
            up.back().next = std::max({up.back().next, n.end, n.next});
        if (n.el != El::Row && n.el != El::Text)
            return;
        row_open_ = false;
        if (count)
            return;
        if (n.el == El::Row)
            out_.put(row_);
        else if (listed_)
            out_.keep(roman_, row_.key, row_.main);
        row_.clear();
    }

    static double ratio(std::string_view v)
    {
        size_t c = v.find_first_of(" :");
        double a = 0, b = 0;
        bool ok = c != std::string_view::npos && decimal(v.substr(0, c), a) && decimal(v.substr(c + 1), b);
        return ok && a > 0 && b > 0 ? a / b : 1;
    }

    std::string_view s_;
    Sheet& out_;
    Row row_;
    Rates rates_;
    size_t inside_ = 0, outside_ = 0;
    bool inner_ = false, roman_ = false, row_open_ = false, seen_ = false, listed_ = false, chained_ = false;
    int lists_[2] = {};
};

bool group(std::string_view s, size_t at, char open, size_t want, int64_t* v, size_t& past)
{
    if (at >= s.size() || s[at] != open)
        return false;
    size_t i = at + 1;
    for (size_t k = 0; k < want; k++) {
        size_t a = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9')
            i++;
        char end = k + 1 < want ? ',' : open == '(' ? ')' : ']';
        if (i >= s.size() || s[i] != end || !number(s.substr(a, i - a), 9, v[k]))
            return false;
        i++;
    }
    past = i;
    return true;
}

bool offset_of(std::string_view s, int64_t& ms)
{
    constexpr std::string_view kTag = "[offset:";
    if (s.substr(0, kTag.size()) != kTag || s.back() != ']')
        return false;
    s = trim_view(s.substr(kTag.size(), s.size() - kTag.size() - 1));
    bool neg = !s.empty() && s[0] == '-';
    if (!s.empty() && (neg || s[0] == '+'))
        s.remove_prefix(1);
    if (!number(s, 7, ms))
        return false;
    ms = neg ? -ms : ms;
    return true;
}

void rows_of(std::string_view s, bool after, Sheet& out)
{
    Row r;
    while (!s.empty() && !out.full()) {
        size_t e = s.find_first_of("\r\n");
        std::string_view line = trim_view(s.substr(0, e));
        s.remove_prefix(e == std::string_view::npos ? s.size() : e + 1);
        int64_t v[3], ms;
        size_t i = 0;
        if (line.empty())
            continue;
        if (offset_of(line, ms)) {
            out.shift(ms);
            continue;
        }
        if (!group(line, 0, '[', 2, v, i))
            continue;
        r.clear();
        r.at = v[0];
        r.end = v[0] + v[1];
        size_t from = i, past = 0;
        while (i < line.size()) {
            if (!group(line, i, '(', after ? 2 : 3, v, past)) {
                i++;
                continue;
            }
            if (after) {
                r.main.open(v[0], v[0] + v[1]);
                r.main.text(line.substr(from, i - from));
            } else {
                r.main.text(line.substr(from, i - from));
                r.main.open(v[0], v[0] + v[1]);
            }
            from = i = past;
        }
        r.main.text(line.substr(from));
        out.put(r);
    }
}

bool qrc(std::string_view s, Sheet& out)
{
    if (s.find("LyricContent") == std::string_view::npos) {
        rows_of(s, true, out);
        return true;
    }
    Xml x{s};
    for (Xml::Kind k = x.next(); k != Xml::End; k = x.next()) {
        std::string_view key, value;
        while (k == Xml::Open && x.attr(key, value))
            if (key == "LyricContent" && !trim_view(value).empty()) {
                std::string t;
                unescape(value, t);
                rows_of(t, true, out);
                return true;
            }
    }
    return false;
}

bool untold(uint64_t id)
{
    static std::mutex mu;
    static std::set<uint64_t> told;
    std::lock_guard<std::mutex> l(mu);
    return told.size() < 256 && told.insert(id).second;
}

}

bool lyric_words(const std::vector<LrcLine>& lines)
{
    return std::any_of(lines.begin(), lines.end(), [](const LrcLine& l) { return l.words.size() > 1; });
}

bool lyric_text(int form, const uint8_t* p, size_t n, std::string& lrc, bool* cut)
{
    lrc.clear();
    std::string own;
    std::string_view s((const char*)p, n);
    if (n >= 2 && ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF)))
        s = own = utf16_to_utf8(p + 2, n - 2, p[0] == 0xFE);
    else if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)
        s.remove_prefix(3);
    if (own.empty() && !utf8_valid(s.data(), s.size()))
        return false;
    Sheet out(lrc);
    bool ok = form == kLyricTtml ? Ttml(s, out).run() : form == kLyricQrc ? qrc(s, out) : true;
    if (form == kLyricYrc)
        rows_of(s, false, out);
    if (cut)
        *cut = out.full();
    return ok && out.any() && out.end();
}

LyricsBeside lyrics_beside(const std::string& lrc, bool any, uint64_t id)
{
    LyricsBeside best;
    for (int k = 0; k < kLyricExts; k++) {
        std::string path = lyric_path(lrc, k), text;
        std::vector<uint8_t> b;
        LyricsBeside one;
        size_t cap = k == kLyricLrc ? kLrcCap : kLyricFileCap;
        int64_t from = prof::mono_ns();
        struct stat st;
        if (k != kLyricLrc && (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)))
            continue;
        if (k != kLyricLrc && (uint64_t)st.st_size > cap) {
            if (untold(id))
                fprintf(stderr, "funeos: lyrics %016llx: the %s file has %lld KiB, more than %zu, not read\n",
                        (unsigned long long)id, kLyricExt[k], (long long)st.st_size >> 10, cap >> 10);
            continue;
        }
        if (!read_file(path, b, cap))
            continue;
        if (k != kLyricLrc) {
            bool cut = false;
            if (!lyric_text(k, b.data(), b.size(), text, &cut)) {
                if (untold(id))
                    fprintf(stderr, "funeos: lyrics %016llx: no lyrics in readable form in the %s file, not used\n",
                            (unsigned long long)id, kLyricExt[k]);
                continue;
            }
            one.cut = cut;
            std::vector<uint8_t>().swap(b);
        }
        bool over = false;
        one.lines = k == kLyricLrc ? lrc_parse(b.data(), b.size(), &one.plain, &over)
                                   : lrc_parse((const uint8_t*)text.data(), text.size(), &one.plain, &over);
        one.cut = one.cut || over;
        one.words = lyric_words(one.lines);
        if (k != kLyricLrc)
            log_info("funeos: lyrics %016llx: %s, %lld bytes, read as %zu bytes of lrc in %lld us, %zu lines, "
                     "words %d\n",
                     (unsigned long long)id, kLyricExt[k], (long long)st.st_size, text.size(),
                     (long long)((prof::mono_ns() - from) / 1000), one.lines.size(), (int)one.words);
        bool up = one.lines.empty() ? best.lines.empty() && best.plain.empty() && !one.plain.empty()
                                    : best.lines.empty() || (one.words && !best.words);
        if (up)
            best = std::move(one);
        if (best.words || (any && !best.lines.empty()))
            break;
    }
    return best;
}

}
