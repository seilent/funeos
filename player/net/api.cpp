#include "api.h"

#include <algorithm>
#include <cstdlib>

#include "../lib/util.h"

namespace fd {

namespace {

std::string enc(const std::string& s, bool form)
{
    static const char* x = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
            c == '_' || (form ? c == '~' : c == '*')) {
            out += (char)c;
        } else if (form && c == ' ') {
            out += '+';
        } else {
            out += '%';
            out += x[c >> 4];
            out += x[c & 15];
        }
    }
    return out;
}

}

std::string api_enc(const std::string& s) { return enc(s, false); }

std::string api_form(const std::string& s) { return enc(s, true); }

int64_t api_wait_s(const HttpResponse& r, bool lb)
{
    int64_t w = 0;
    if (const std::string* h = r.header("retry-after"))
        w = std::max<int64_t>(w, strtoll(h->c_str(), nullptr, 10));
    if (lb) {
        const std::string* rem = r.header("x-ratelimit-remaining");
        const std::string* in = r.header("x-ratelimit-reset-in");
        if (in && (r.status == 429 || (rem && trim(*rem) == "0")))
            w = std::max<int64_t>(w, strtoll(in->c_str(), nullptr, 10));
    }
    return std::max<int64_t>(0, std::min<int64_t>(w, 3600));
}

}
