#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "../../player/lib/nwaset.h"
#include "../../player/sys/ext4.h"

namespace fd::inst {

inline std::string a30_conf_read(Ext4& x, uint64_t size, std::vector<uint8_t>& out)
{
    auto why = [&](const char* w) { return x.why ? std::string(w) + " (" + x.why + ")" : std::string(w); };
    uint32_t dir = 0, ino = 0;
    std::vector<uint8_t> node;
    std::string f;
    out.clear();
    if (!ext_open(x))
        return why("no ext4");
    if (!ext_find(x, 2, "stock", dir) || !dir)
        return why("no stock");
    if (!ext_find(x, dir, "conf_bk", ino) || !ino)
        return why("no conf_bk");
    if (!ext_inode(x, ino, node) || !ext_kind(x, node, 0x8000, "no regular file"))
        return why("not a file");
    if (!ext_file(x, node, size, f))
        return why("not read");
    std::string bad = a30_conf_bytes(f, size);
    if (!bad.empty())
        return bad;
    out.assign(f.begin(), f.end());
    return "";
}

struct A30Pick {
    std::vector<std::string> todo;
    std::string stop, part;
};

inline A30Pick a30_restore_pick(const std::vector<std::pair<std::string, std::string>>& journal,
                                const std::vector<std::pair<std::string, std::string>>& saved,
                                const std::vector<std::pair<std::string, std::string>>& now,
                                const std::vector<std::string>& parts, bool all, bool other, const std::string& from)
{
    auto sum = [](const std::vector<std::pair<std::string, std::string>>& s, const std::string& p) {
        for (const auto& x : s)
            if (x.first == p)
                return x.second;
        return std::string();
    };
    std::vector<std::string> begun;
    for (const auto& l : journal) {
        if (l.first == "done" || (l.first == "stop" && l.second.compare(0, 11, "rolled_back") == 0 &&
                                  (l.second.size() == 11 || l.second[11] == ' ')))
            begun.clear();
        for (const std::string& p : parts)
            if (l.first == "write" && l.second.compare(0, p.size() + 6, p + " begin") == 0 &&
                (l.second.size() == p.size() + 6 || l.second[p.size() + 6] == ' '))
                begun.push_back(p);
    }
    A30Pick r;
    if (other && from.compare(0, 7, "conf_bk") == 0) {
        r.stop = "other_set";
        return r;
    }
    for (const std::string& p : parts) {
        std::string got = sum(now, p);
        if (!all && !got.empty() && got == sum(saved, p))
            continue;
        if (!all && !other && std::find(begun.begin(), begun.end(), p) == begun.end()) {
            r.todo.clear();
            r.stop = "newer";
            r.part = p;
            return r;
        }
        r.todo.insert(r.todo.begin(), p);
    }
    return r;
}

}
