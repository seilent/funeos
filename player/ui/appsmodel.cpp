#include "appsmodel.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace fd {

std::string apps_home_sub(const std::vector<AppsRow>& rows, int max64,
                          const std::function<int(const std::string&)>& width64)
{
    std::vector<const AppsRow*> in;
    for (const AppsRow& r : rows)
        if (r.installed)
            in.push_back(&r);
    std::stable_sort(in.begin(), in.end(), [](const AppsRow* a, const AppsRow* b) { return a->order < b->order; });
    std::string out;
    for (const AppsRow* r : in) {
        std::string n = r->name;
        for (char& c : n)
            c = (char)tolower((unsigned char)c);
        std::string more = out.empty() ? n : out + " " + n;
        if (!out.empty() && width64(more) > max64)
            break;
        out = more;
    }
    return out.empty() ? "no apps" : out;
}

std::string apps_version_word(uint32_t version) { return "version " + std::to_string(version); }

std::string apps_progress_word(uint64_t done, uint64_t total)
{
    uint64_t pct = total ? std::min<uint64_t>(100, done * 100 / total) : 0;
    return "installing " + std::to_string(pct) + " %";
}

const char* apps_error_word(const std::string& code)
{
    static const struct {
        const char* code;
        const char* word;
    } kWords[] = {{"signature", "bad signature"},
                  {"statement", "bad signature"},
                  {"older", "older than installed"},
                  {"no room", "no room"},
                  {"board", "wrong board"},
                  {"fit", "update needed"},
                  {"busy", "app is busy"},
                  {"io", "storage error"},
                  {"gone", "not on the card"},
                  {"removing", "app is being removed"}};
    for (const auto& w : kWords)
        if (code == w.code)
            return w.word;
    return "damaged package";
}

}
