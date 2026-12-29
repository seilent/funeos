#include "steps.h"

#include <cctype>
#include <cstdlib>

namespace fd {

bool parse_int(const std::string& s, int& out)
{
    if (s.empty() || s.size() > 9)
        return false;
    char* end = nullptr;
    long v = strtol(s.c_str(), &end, 10);
    if (*end)
        return false;
    out = (int)v;
    return true;
}

int step_nearest(const std::vector<int>& steps, int v)
{
    int best = steps.empty() ? v : steps[0];
    for (int s : steps)
        if (std::abs(s - v) < std::abs(best - v))
            best = s;
    return best;
}

std::vector<int> token_steps(const char* list)
{
    std::vector<int> out;
    const char* p = list;
    while (*p) {
        out.push_back(atoi(p));
        while (*p && *p != ',')
            p++;
        if (*p)
            p++;
    }
    return out;
}

int step_in(const std::vector<int>& steps, int value, int delta, bool wrap)
{
    int n = (int)steps.size();
    if (n == 0)
        return value;
    int i = -1;
    for (int k = 0; k < n; k++)
        if (steps[(size_t)k] == value)
            i = k;
    if (i < 0) {
        int v = step_nearest(steps, value);
        for (int k = 0; k < n; k++)
            if (steps[(size_t)k] == v)
                i = k;
    }
    i += delta;
    if (wrap)
        i = (i % n + n) % n;
    return steps[(size_t)(i < 0 ? 0 : i >= n ? n - 1 : i)];
}

std::string row_upper(std::string s)
{
    for (char& c : s)
        c = (char)std::toupper((unsigned char)c);
    return s;
}

std::string wait_word(int s) { return s < 5 ? "connecting" : "connecting " + std::to_string(s) + " s"; }

std::string row_minutes(int s)
{
    return s <= 0 ? "off" : s < 60 ? std::to_string(s) + " s" : std::to_string((s + 30) / 60) + " min";
}

std::string percent_word(int v) { return std::to_string(v) + "%"; }

}
