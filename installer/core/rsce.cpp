#include "rsce.h"

#include <cstring>
#include <utility>

namespace fd::inst {

namespace {

constexpr size_t kNameAt = 4, kNameEnd = 224, kHashAt = 256, kStartAt = 260, kSizeAt = 264;
constexpr const char* kLogo = "logo.bmp";
constexpr const char* kKernel = "logo_kernel.bmp";

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return an && bn && a < b + bn && b < a + an; }

}

std::string rsce_head(const uint8_t* d, size_t have, uint64_t span, uint64_t& head)
{
    head = 0;
    if (have < 16 || have > span || memcmp(d, "RSCE", 4) != 0)
        return "no RSCE header";
    uint64_t table = d[9], per = d[10], n = le32(d + 12), blocks = span / kRsceBlock;
    if (!table || !per || n > blocks / per || table + n * per > blocks)
        return "an entry table past the partition";
    head = (table + n * per) * kRsceBlock;
    return "";
}

std::string rsce_read(const uint8_t* d, size_t have, uint64_t span, Rsce& out)
{
    out = Rsce();
    std::string why = rsce_head(d, have, span, out.head);
    if (!why.empty())
        return why;
    if (out.head > have)
        return "an entry table past what was read";
    uint64_t table = d[9], per = d[10], n = le32(d + 12);
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t* e = d + (table + i * per) * kRsceBlock;
        const void* nul = memchr(e + kNameAt, 0, kNameEnd - kNameAt);
        RsceEntry x;
        x.at = (uint64_t)le32(e + kStartAt) * kRsceBlock;
        x.size = le32(e + kSizeAt);
        if (memcmp(e, "ENTR", 4) != 0 || !nul || le32(e + kHashAt))
            return "entry " + std::to_string(i) + " is no ENTR entry with a name and no hash";
        if (x.at > span || x.size > span - x.at)
            return "entry " + std::to_string(i) + " ends past the partition";
        x.name.assign((const char*)e + kNameAt, (size_t)((const uint8_t*)nul - e - kNameAt));
        out.entries.push_back(x);
    }
    return "";
}

std::string rsce_logos(Rsce& r)
{
    size_t logos = 0, kernels = 0;
    r.logos = false;
    for (size_t i = 0; i < r.entries.size(); i++) {
        if (r.entries[i].name == kLogo) {
            r.logo = i;
            logos++;
        }
        if (r.entries[i].name == kKernel) {
            r.kernel = i;
            kernels++;
        }
    }
    std::string why;
    if (logos != 1 || kernels != 1)
        why = std::to_string(logos) + " logo.bmp and " + std::to_string(kernels) + " logo_kernel.bmp entries";
    for (size_t k : {r.logo, r.kernel}) {
        if (!why.empty())
            break;
        const RsceEntry& e = r.entries[k];
        if (overlap(e.at, e.size, 0, r.head))
            why = e.name + " overlaps the header and table";
        for (size_t i = 0; i < r.entries.size() && why.empty(); i++)
            if (i != k && overlap(e.at, e.size, r.entries[i].at, r.entries[i].size))
                why = e.name + " overlaps entry " + std::to_string(i);
    }
    if (!why.empty())
        r.logo = r.kernel = 0;
    r.logos = why.empty();
    return why;
}

std::string rsce_fit(const Rsce& r, const uint8_t* at_logo, const uint8_t* at_kernel, const uint8_t* logo,
                     uint64_t logo_n, const uint8_t* kernel, uint64_t kernel_n)
{
    if (!r.logos)
        return "its logo entries were not found";
    if (r.entries[r.logo].size != logo_n || r.entries[r.kernel].size != kernel_n || logo_n < kBmpHead ||
        kernel_n < kBmpHead)
        return "its logo entries are not the new logos' sizes";
    if (memcmp(at_logo, logo, kBmpHead) != 0 || memcmp(at_kernel, kernel, kBmpHead) != 0)
        return "its logo entries' BMP headers differ from the new logos'";
    return "";
}

std::string rsce_swap(const std::vector<uint8_t>& from, const Rsce& r, const uint8_t* logo, uint64_t logo_n,
                      const uint8_t* kernel, uint64_t kernel_n, std::vector<uint8_t>& out)
{
    out.clear();
    if (!r.logos)
        return "its logo entries were not found";
    const RsceEntry& a = r.entries[r.logo];
    const RsceEntry& b = r.entries[r.kernel];
    if (r.head > from.size() || a.at + a.size > from.size() || b.at + b.size > from.size())
        return "its entries end past the copy";
    std::string why = rsce_fit(r, from.data() + a.at, from.data() + b.at, logo, logo_n, kernel, kernel_n);
    if (!why.empty())
        return why;
    out = from;
    memcpy(out.data() + a.at, logo, logo_n);
    memcpy(out.data() + b.at, kernel, kernel_n);
    if (memcmp(out.data(), from.data(), r.head) == 0 && rsce_outside(out, from, r) &&
        memcmp(out.data() + a.at, logo, logo_n) == 0 && memcmp(out.data() + b.at, kernel, kernel_n) == 0)
        return "";
    out.clear();
    return "the swap changes bytes outside the two logos";
}

bool rsce_outside(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, const Rsce& r)
{
    if (!r.logos)
        return false;
    const RsceEntry* x = &r.entries[r.logo];
    const RsceEntry* y = &r.entries[r.kernel];
    if (y->at < x->at)
        std::swap(x, y);
    uint64_t n = a.size();
    if (b.size() != n || x->at + x->size > y->at || y->at + y->size > n)
        return false;
    auto same = [&](uint64_t from, uint64_t to) {
        return from >= to || memcmp(a.data() + from, b.data() + from, (size_t)(to - from)) == 0;
    };
    return same(0, x->at) && same(x->at + x->size, y->at) && same(y->at + y->size, n);
}

RsceSpan rsce_span(const RsceEntry& e)
{
    RsceSpan s;
    s.sector = e.at / kRsceBlock;
    s.count = (e.at + e.size + kRsceBlock - 1) / kRsceBlock - s.sector;
    return s;
}

}
