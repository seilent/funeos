#include "keystxt.h"

#include <algorithm>
#include <cstring>

#include "store.h"

namespace fd {

namespace {

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }

void trim(const std::string& t, size_t& a, size_t& b)
{
    while (a < b && space(t[a]))
        a++;
    while (b > a && space(t[b - 1]))
        b--;
}

bool value_ok(const std::string& t, size_t a, size_t b)
{
    if (b - a < 1 || b - a > 256)
        return false;
    for (size_t i = a; i < b; i++)
        if ((unsigned char)t[i] <= 0x20 || (unsigned char)t[i] >= 0x7f)
            return false;
    return true;
}

}

bool svc_keys_txt(std::string& text, const std::vector<std::string>& fields,
                  std::vector<std::pair<std::string, std::string>>& kv, int& line)
{
    for (auto& f : kv)
        svc_wipe(f.second);
    kv.clear();
    kv.reserve(fields.size());
    bool cut = text.size() > kSvcKeysTxtMax;
    size_t lim = std::min(text.size(), kSvcKeysTxtMax);
    size_t at = text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
    int n = 0;
    line = 0;
    while (!line && at < lim) {
        n++;
        size_t nl = text.find('\n', at);
        bool open = nl == std::string::npos || nl >= lim;
        if (cut && open) {
            line = n;
            break;
        }
        size_t a = at, b = open ? lim : nl;
        at = open ? lim : nl + 1;
        trim(text, a, b);
        if (a == b || text[a] == '#')
            continue;
        size_t eq = text.find('=', a);
        if (eq == std::string::npos || eq >= b) {
            line = n;
            break;
        }
        size_t na = a, nb = eq, va = eq + 1, vb = b;
        trim(text, na, nb);
        trim(text, va, vb);
        std::string name(text, na, nb - na);
        bool listed = std::find(fields.begin(), fields.end(), name) != fields.end();
        bool twice = std::any_of(kv.begin(), kv.end(), [&](const auto& f) { return f.first == name; });
        if (!listed || twice || !value_ok(text, va, vb)) {
            line = n;
            break;
        }
        kv.emplace_back(std::move(name), std::string(text, va, vb - va));
    }
    if (!line && cut)
        line = n + 1;
    if (!line && kv.empty())
        line = 1;
    if (line) {
        for (auto& f : kv)
            svc_wipe(f.second);
        kv.clear();
    }
    if (!text.empty())
        explicit_bzero(&text[0], text.size());
    return !line;
}

}
