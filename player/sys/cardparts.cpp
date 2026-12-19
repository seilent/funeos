#include "cardlayout.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <dirent.h>

#include "../lib/util.h"

namespace fd {

namespace {

bool number(const std::string& s, uint64_t* v)
{
    if (s.empty() || s.size() > 19 || s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    *v = strtoull(s.c_str(), nullptr, 10);
    return true;
}

}

std::vector<CardPart> card_parts(const std::string& block, const std::string& disk)
{
    std::vector<CardPart> out;
    std::string sys = block + "/" + disk, pre = disk + "p";
    DIR* d = disk.empty() ? nullptr : opendir(sys.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        uint64_t n = 0;
        CardPart p;
        if (name.compare(0, pre.size(), pre) != 0 || !number(name.substr(pre.size()), &n) || !n ||
            n > 256 || !number(trim(read_small(sys + "/" + name + "/start")), &p.start) ||
            !number(trim(read_small(sys + "/" + name + "/size")), &p.sectors))
            continue;
        p.n = (unsigned)n;
        out.push_back(p);
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const CardPart& a, const CardPart& b) { return a.n < b.n; });
    return out;
}

int card_layout(FatReader& r, const std::string& block, const std::string& disk, CardLayout* out, std::string* why,
                int64_t prefer, const std::function<bool(const std::string& node)>& music)
{
    *out = CardLayout{};
    why->clear();
    uint64_t total = 0, lbs = 512;
    if (disk.empty() || !number(trim(read_small(block + "/" + disk + "/size")), &total)) {
        *why = block + "/" + disk + "/size";
        return ENOENT;
    }
    if (!number(trim(read_small(block + "/" + disk + "/queue/logical_block_size")), &lbs))
        lbs = 512;
    return card_layout(r, card_parts(block, disk), total, lbs, disk, out, why, prefer, music);
}

bool card_recovery_reads(FatReader& r, const std::string& block, const std::string& disk, const CardLayout& l,
                         bool* covered)
{
    return card_recovery_reads(r, card_parts(block, disk), l, covered);
}

}
