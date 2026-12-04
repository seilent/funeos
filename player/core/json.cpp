#include "json.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#endif

namespace fd {

namespace {

constexpr int kOk = 1, kNeed = 0, kBad = -1;

bool ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

void put_utf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xc0 | cp >> 6);
        out += (char)(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += (char)(0xe0 | cp >> 12);
        out += (char)(0x80 | (cp >> 6 & 0x3f));
        out += (char)(0x80 | (cp & 0x3f));
    } else {
        out += (char)(0xf0 | cp >> 18);
        out += (char)(0x80 | (cp >> 12 & 0x3f));
        out += (char)(0x80 | (cp >> 6 & 0x3f));
        out += (char)(0x80 | (cp & 0x3f));
    }
}

int utf8_len(const unsigned char* p, size_t avail)
{
    unsigned char c = p[0];
    int n;
    uint32_t lo = 0x80, hi = 0xbf;
    if (c >= 0xc2 && c <= 0xdf) {
        n = 2;
    } else if (c >= 0xe0 && c <= 0xef) {
        n = 3;
        if (c == 0xe0)
            lo = 0xa0;
        if (c == 0xed)
            hi = 0x9f;
    } else if (c >= 0xf0 && c <= 0xf4) {
        n = 4;
        if (c == 0xf0)
            lo = 0x90;
        if (c == 0xf4)
            hi = 0x8f;
    } else {
        return kBad;
    }
    for (int i = 1; i < n; i++) {
        if ((size_t)i >= avail)
            return kNeed;
        unsigned char b = p[i];
        if (i == 1 ? (b < lo || b > hi) : (b < 0x80 || b > 0xbf))
            return kBad;
    }
    return n;
}

}

void JsonReader::feed(const char* p, size_t n)
{
    fed_ += n;
    if (at_ > 4096 && at_ * 2 > buf_.size()) {
        buf_.erase(0, at_);
        at_ = 0;
    }
    if (fed_ <= cap_)
        buf_.append(p, n);
}

void JsonReader::wipe()
{
    for (std::string* s : {&buf_, &text_}) {
        s->resize(s->capacity());
        if (!s->empty())
#ifdef _WIN32
            SecureZeroMemory(&(*s)[0], s->size());
#else
            explicit_bzero(&(*s)[0], s->size());
#endif
        s->clear();
    }
    at_ = 0;
}

JsonTok JsonReader::fail(const char* why)
{
    st_ = St::Error;
    error_ = why;
    return JsonTok::Error;
}

int JsonReader::string(std::string& out)
{
    out.clear();
    size_t i = at_ + 1, n = buf_.size();
    const unsigned char* b = (const unsigned char*)buf_.data();
    while (i < n) {
        unsigned char c = b[i];
        if (c == '"') {
            at_ = i + 1;
            return kOk;
        }
        if (c < 0x20)
            return kBad;
        if (c == '\\') {
            if (i + 1 >= n)
                return kNeed;
            char e = (char)b[i + 1];
            const char* m = strchr("\"\\/bfnrt", e);
            if (e && m) {
                static const char rep[] = "\"\\/\b\f\n\r\t";
                out += rep[m - "\"\\/bfnrt"];
                i += 2;
                continue;
            }
            if (e != 'u')
                return kBad;
            if (i + 6 > n)
                return kNeed;
            uint32_t cp = 0;
            for (int k = 0; k < 4; k++) {
                int h = hexval((char)b[i + 2 + k]);
                if (h < 0)
                    return kBad;
                cp = cp << 4 | (uint32_t)h;
            }
            i += 6;
            if (cp >= 0xdc00 && cp <= 0xdfff)
                return kBad;
            if (cp >= 0xd800 && cp <= 0xdbff) {
                if (i + 6 > n)
                    return kNeed;
                if (b[i] != '\\' || b[i + 1] != 'u')
                    return kBad;
                uint32_t lo = 0;
                for (int k = 0; k < 4; k++) {
                    int h = hexval((char)b[i + 2 + k]);
                    if (h < 0)
                        return kBad;
                    lo = lo << 4 | (uint32_t)h;
                }
                if (lo < 0xdc00 || lo > 0xdfff)
                    return kBad;
                cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                i += 6;
            }
            put_utf8(out, cp);
            continue;
        }
        if (c < 0x80) {
            out += (char)c;
            i++;
            continue;
        }
        int k = utf8_len(b + i, n - i);
        if (k == kNeed)
            return kNeed;
        if (k == kBad)
            return kBad;
        out.append((const char*)b + i, (size_t)k);
        i += (size_t)k;
    }
    return kNeed;
}

int JsonReader::number()
{
    size_t i = at_, n = buf_.size();
    const char* b = buf_.data();
    auto digit = [&](size_t k) { return k < n && b[k] >= '0' && b[k] <= '9'; };
    if (i < n && b[i] == '-')
        i++;
    if (i >= n)
        return done_ ? kBad : kNeed;
    if (b[i] == '0') {
        i++;
    } else if (digit(i)) {
        while (digit(i))
            i++;
    } else {
        return kBad;
    }
    if (i < n && b[i] == '.') {
        i++;
        if (!digit(i))
            return i >= n && !done_ ? kNeed : kBad;
        while (digit(i))
            i++;
    }
    if (i < n && (b[i] == 'e' || b[i] == 'E')) {
        i++;
        if (i < n && (b[i] == '+' || b[i] == '-'))
            i++;
        if (!digit(i))
            return i >= n && !done_ ? kNeed : kBad;
        while (digit(i))
            i++;
    }
    if (i >= n && !done_)
        return kNeed;
    if (i < n && digit(i))
        return kBad;
    text_.assign(b + at_, i - at_);
    at_ = i;
    return kOk;
}

int JsonReader::literal(const char* word, size_t len)
{
    size_t avail = buf_.size() - at_;
    size_t k = avail < len ? avail : len;
    if (buf_.compare(at_, k, word, k) != 0)
        return kBad;
    if (k < len)
        return done_ ? kBad : kNeed;
    at_ += len;
    return kOk;
}

JsonTok JsonReader::after_value(JsonTok t)
{
    st_ = stack_.empty() ? St::Done : St::After;
    return t;
}

JsonTok JsonReader::value()
{
    char c = buf_[at_];
    if (c == '{' || c == '[') {
        if ((int)stack_.size() >= max_depth_)
            return fail("too deep");
        stack_.push_back(c);
        at_++;
        st_ = c == '{' ? St::ObjFirst : St::ArrFirst;
        return c == '{' ? JsonTok::ObjBegin : JsonTok::ArrBegin;
    }
    int r;
    JsonTok t;
    if (c == '"') {
        r = string(text_);
        t = JsonTok::String;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        r = number();
        t = JsonTok::Number;
    } else if (c == 't') {
        r = literal("true", 4);
        t = JsonTok::True;
    } else if (c == 'f') {
        r = literal("false", 5);
        t = JsonTok::False;
    } else if (c == 'n') {
        r = literal("null", 4);
        t = JsonTok::Null;
    } else {
        return fail("unexpected character");
    }
    if (r == kNeed)
        return done_ ? fail("truncated") : JsonTok::Need;
    if (r == kBad)
        return fail(t == JsonTok::String ? "bad string" : t == JsonTok::Number ? "bad number" : "bad literal");
    return after_value(t);
}

JsonTok JsonReader::next()
{
    if (st_ == St::Error)
        return JsonTok::Error;
    if (fed_ > cap_)
        return fail("over its cap");
    for (;;) {
        while (at_ < buf_.size() && ws(buf_[at_]))
            at_++;
        if (at_ >= buf_.size()) {
            if (!done_)
                return JsonTok::Need;
            if (st_ == St::Done)
                return JsonTok::End;
            return fail("truncated");
        }
        char c = buf_[at_];
        switch (st_) {
        case St::Done:
            return fail("text after the value");
        case St::Value:
            return value();
        case St::ArrFirst:
            if (c == ']') {
                at_++;
                stack_.pop_back();
                return after_value(JsonTok::ArrEnd);
            }
            return value();
        case St::ObjFirst:
        case St::ObjKey:
            if (c == '}' && st_ == St::ObjFirst) {
                at_++;
                stack_.pop_back();
                return after_value(JsonTok::ObjEnd);
            }
            if (c != '"')
                return fail("want a key");
            {
                int r = string(text_);
                if (r == kNeed)
                    return done_ ? fail("truncated") : JsonTok::Need;
                if (r == kBad)
                    return fail("bad key");
            }
            st_ = St::Colon;
            return JsonTok::Key;
        case St::Colon:
            if (c != ':')
                return fail("want a colon");
            at_++;
            st_ = St::Value;
            continue;
        case St::After:
            if (c == ',') {
                at_++;
                st_ = stack_.back() == '{' ? St::ObjKey : St::Value;
                continue;
            }
            if ((c == '}' && stack_.back() == '{') || (c == ']' && stack_.back() == '[')) {
                at_++;
                stack_.pop_back();
                return after_value(c == '}' ? JsonTok::ObjEnd : JsonTok::ArrEnd);
            }
            return fail("want a comma or the end");
        case St::Error:
            return JsonTok::Error;
        }
    }
}

JsonTok JsonReader::skip(int& level)
{
    JsonTok t = JsonTok::End;
    while (level > 0) {
        t = next();
        if (t == JsonTok::Need || t == JsonTok::Error || t == JsonTok::End)
            return t;
        if (t == JsonTok::ObjBegin || t == JsonTok::ArrBegin)
            level++;
        else if (t == JsonTok::ObjEnd || t == JsonTok::ArrEnd)
            level--;
    }
    return t;
}

bool JsonReader::int64(int64_t& v) const
{
    const std::string& s = text_;
    if (s.empty() || s.find_first_of(".eE") != std::string::npos)
        return false;
    size_t i = s[0] == '-';
    uint64_t lim = s[0] == '-' ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX, x = 0;
    if (i >= s.size())
        return false;
    for (; i < s.size(); i++) {
        if (s[i] < '0' || s[i] > '9')
            return false;
        uint64_t d = (uint64_t)(s[i] - '0');
        if (x > (lim - d) / 10)
            return false;
        x = x * 10 + d;
    }
    v = s[0] == '-' ? (int64_t)(0 - x) : (int64_t)x;
    return true;
}

bool JsonReader::dbl(double& v) const
{
    if (text_.empty())
        return false;
    errno = 0;
    char* end = nullptr;
    double d = strtod(text_.c_str(), &end);
    if (!end || *end || errno == ERANGE)
        return false;
    v = d;
    return true;
}

}
