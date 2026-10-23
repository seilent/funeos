#include <cstring>

#include "clock.h"

namespace fd {

namespace {

uint64_t be64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}

}

void sntp_request(uint8_t out[kSntpBytes], uint64_t xmit)
{
    memset(out, 0, kSntpBytes);
    out[0] = 0 << 6 | 4 << 3 | 3;
    for (int i = 0; i < 8; i++)
        out[40 + i] = (uint8_t)(xmit >> (56 - 8 * i));
}

bool sntp_parse(const uint8_t* p, size_t n, uint64_t xmit, int64_t& unix_ms, std::string& why)
{
    if (n < (size_t)kSntpBytes) {
        why = "short";
        return false;
    }
    int li = p[0] >> 6, vn = p[0] >> 3 & 7, mode = p[0] & 7, stratum = p[1];
    if (mode != 4) {
        why = "mode";
        return false;
    }
    if (vn < 3 || vn > 4) {
        why = "version";
        return false;
    }
    if (stratum == 0) {
        why = "kiss of death";
        return false;
    }
    if (li == 3 || stratum > 15) {
        why = "unsynchronized";
        return false;
    }
    if (be64(p + 24) != xmit) {
        why = "originate";
        return false;
    }
    uint64_t tx = be64(p + 40);
    if (tx == 0) {
        why = "zero transmit";
        return false;
    }
    int64_t s = (int64_t)(tx >> 32);
    if (s < 0x80000000LL)
        s += 0x100000000LL;
    unix_ms = (s - kNtpUnixS) * 1000 + (int64_t)((tx & 0xffffffffu) * 1000 >> 32);
    return true;
}

}
