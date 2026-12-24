#pragma once
#include <cstdint>
#include <cstring>

#include "../lib/util.h"

namespace fd {

inline constexpr const char* kLetterForms[] = {
    "aáàâäãåæąăā", "cçčć",  "dđðď", "eéèêëęěėē", "gğģ", "iíìîïıīį", "kķ",        "lłľļĺ",
    "nñńňņ",       "oóòôöõøœő", "rřŕ",  "sßšśşș",    "tțťþ", "uúùûüůűūų", "yýÿ",       "zžźż",
    "AÁÀÂÄÃÅÆĄĂĀ", "CÇČĆ",  "DĐÐĎ", "EÉÈÊËĘĚĖĒ", "GĞĢ", "IÍÌÎÏİĪĮ", "KĶ",        "LŁĽĻĹ",
    "NÑŃŇŅ",       "OÓÒÔÖÕØŒŐ", "RŘŔ",  "SŠŚŞȘ",     "TȚŤÞ", "UÚÙÛÜŮŰŪŲ", "YÝŸ",       "ZŽŹŻ",
    "?¿",          "!¡"};
inline constexpr int kLetterFormsMax = 10;

inline int letter_forms(uint32_t c, uint32_t (&out)[kLetterFormsMax])
{
    int n = 0;
    for (const char* row : kLetterForms) {
        const char *p = row, *end = row + strlen(row);
        if (utf8_next(p, end) != c)
            continue;
        if (c == 'S')
            out[n++] = 0xDF;
        while (p < end && n < kLetterFormsMax)
            out[n++] = utf8_next(p, end);
        break;
    }
    return n;
}

inline uint32_t next_form(uint32_t c)
{
    for (const char* row : kLetterForms) {
        const char *p = row, *end = row + strlen(row);
        uint32_t head = utf8_next(p, end), cur = head;
        while (cur != c && p < end)
            cur = utf8_next(p, end);
        if (cur == c)
            return p < end ? utf8_next(p, end) : head;
    }
    return c;
}

}
