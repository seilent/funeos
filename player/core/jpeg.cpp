#include "jpeg.h"

namespace fd {

bool jpeg_info(const uint8_t* b, size_t n, int& w, int& h, bool& progressive)
{
    if (n < 4 || b[0] != 0xFF || b[1] != 0xD8)
        return false;
    size_t i = 2;
    while (i + 4 <= n) {
        if (b[i] != 0xFF)
            return false;
        if (b[i + 1] == 0xFF) {
            i++;
            continue;
        }
        int m = b[i + 1];
        size_t len = (size_t)b[i + 2] << 8 | b[i + 3];
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (i + 10 > n)
                return false;
            h = b[i + 5] << 8 | b[i + 6];
            w = b[i + 7] << 8 | b[i + 8];
            progressive = m == 0xC2;
            return b[i + 4] == 8 && (b[i + 9] == 1 || b[i + 9] == 3);
        }
        if ((m >= 0xC3 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) || m == 0xDA)
            return false;
        i += 2 + len;
    }
    return false;
}

}
