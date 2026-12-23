#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "../sig/sig.h"
#include "hex.h"
#include "nwa.h"

namespace fd {

struct A30SetKey {
    std::string name, kas;
    uint64_t mid = 0;
};

struct A30Series {
    std::string set, from, why;
    std::vector<std::string> values, named;
    std::vector<uint8_t> ser;
    bool need = false, band = false;
    uint8_t byte = 0;
};

inline std::string a30_conf_bytes(const std::string& f, uint64_t size)
{
    if (f.size() != size || size < kNvpTable * 2)
        return "size";
    if (f[0] != 1 || f[1] || f[2] || f[3])
        return "store version";
    return "";
}

inline A30Series a30_series(const std::vector<A30SetKey>& sets, int64_t band, const std::vector<uint8_t>& mid,
                            const std::vector<uint8_t>& kas, const std::string& conf_why,
                            const std::vector<uint8_t>& conf)
{
    auto by_mid = [&](const uint8_t* p) -> const A30SetKey* {
        uint32_t id = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        for (const A30SetKey& s : sets)
            if (s.mid == id >> 8)
                return &s;
        return nullptr;
    };
    auto by_kas = [&](const uint8_t* p) -> const A30SetKey* {
        uint8_t h[32];
        sig::sha256(p, kNvpKas.size, h);
        std::string k = hex_str(h, sizeof h);
        for (const A30SetKey& s : sets)
            if (s.kas == k)
                return &s;
        return nullptr;
    };
    A30Series r;
    auto refuse = [&](std::vector<std::string> values, const char* from, const std::string& why) {
        r.values = std::move(values);
        r.from = from;
        r.why = why;
        return r;
    };
    const A30SetKey *a = by_mid(mid.data()), *b = by_kas(kas.data());
    if (a && b && a != b) {
        r.named = {a->name, b->name};
        return refuse({"differ kas " + b->name}, "kas", "two sets");
    }
    if (a || b) {
        r.set = (a ? a : b)->name;
        r.from = a ? "mid" : "kas";
        r.band = a && band >= 0 && mid[0] != band;
        r.byte = mid[0];
        return r;
    }
    if (conf_why.empty() && conf.empty()) {
        r.need = true;
        return r;
    }
    auto off = [&](const std::string& why) {
        return refuse({"differ mid", "differ kas", "differ conf_bk " + why}, "conf_bk", why);
    };
    if (!conf_why.empty())
        return off(conf_why);
    const NvpNode* nodes[] = {&kNvpMid, &kNvpSer, &kNvpKas};
    uint64_t at[3] = {};
    for (int i = 0; i < 3; i++)
        if (conf.size() < kNvpTable * 2 ||
            nvp_at(conf.data() + kNvpTable, conf.size(), *nodes[i], at[i]) != NvpAt::At)
            return off("entry out of range");
    const uint8_t* m = conf.data() + at[0];
    a = by_mid(m);
    b = by_kas(conf.data() + at[2]);
    if (a && b && a != b) {
        r.named = {a->name, b->name};
        return off("two sets");
    }
    if (!a && !b)
        return off("no set");
    r.set = (a ? a : b)->name;
    r.from = a ? "conf_bk mid" : "conf_bk kas";
    r.band = a && band >= 0 && m[0] != band;
    r.byte = m[0];
    r.ser.assign(conf.begin() + at[1], conf.begin() + at[1] + kNvpSer.size);
    return r;
}

}
