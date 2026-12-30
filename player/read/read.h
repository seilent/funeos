#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <time.h>

#include "../lib/arena.h"
#include "caps.h"

namespace fd {

enum class ReadStatus : uint8_t { Ok, Refused, Time, Io };

enum class ReadPart : uint8_t { None, Zip, Size, Inflate, Opf, Xml, Css, Pages, Count };

enum class ReadWhy : uint8_t {
    None,
    Arena,
    Big,
    Eocd,
    Zip64,
    Disk,
    Entries,
    Cd,
    Name,
    Extra,
    Local,
    Flags,
    Method,
    Stored,
    Range,
    Overlap,
    Repeat,
    Ratio,
    Data,
    Long,
    Short,
    Crc,
    Total,
    Entry,
    Runs,
    Container,
    Rootfile,
    Package,
    Spine,
    Manifest,
    Toc,
    Deep,
    Model,
    Depth,
    Attrs,
    Value,
    Ref,
    Doctype,
    Encoding,
    Twice,
    Unclosed,
    Mismatch,
    Syntax,
    Sheet,
    Book,
    Rules,
    Selectors,
    Parts,
    Classes,
    Decls,
    Nesting,
    Links,
    Styles,
    Link,
    Type,
    Drm,
    Count
};

inline const char* read_part_name(ReadPart p)
{
    static const char* const k[] = {"none", "zip", "size", "inflate", "opf", "xml", "css", "pages"};
    static_assert(sizeof k / sizeof k[0] == (size_t)ReadPart::Count, "read parts");
    return p < ReadPart::Count ? k[(size_t)p] : "none";
}

inline const char* read_why_name(ReadWhy w)
{
    static const char* const k[] = {
        "none",     "arena",    "big",       "eocd",     "zip64",    "disk",     "entries",  "cd",       "name",
        "extra",    "local",    "flags",     "method",   "stored",   "range",    "overlap",  "repeat",   "ratio",
        "data",     "long",     "short",     "crc",      "total",    "entry",    "runs",     "container",
        "rootfile", "package",  "spine",     "manifest", "toc",      "deep",     "model",    "depth",    "attrs",
        "value",    "ref",      "doctype",   "encoding", "twice",    "unclosed", "mismatch", "syntax",   "sheet",
        "book",     "rules",    "selectors", "parts",    "classes",  "decls",    "nesting",  "links",    "styles",
        "link",     "type",     "drm"};
    static_assert(sizeof k / sizeof k[0] == (size_t)ReadWhy::Count, "read whys");
    return w < ReadWhy::Count ? k[(size_t)w] : "none";
}

struct ReadJob {
    int fd = -1;
    uint64_t size = 0;
    Arena* book = nullptr;
    Arena* work = nullptr;
    int64_t cpu_end = 0;
    uint32_t steps = 0;
    bool first = false;
    ReadPart part = ReadPart::None;
    ReadWhy why = ReadWhy::None;

    static int64_t cpu_now()
    {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
    }
    void budget(int64_t ns)
    {
        cpu_end = cpu_now() + ns;
        steps = 0;
        part = ReadPart::None;
        why = ReadWhy::None;
    }
    bool spent() const { return cpu_now() >= cpu_end; }
    bool step(uint32_t n = 1)
    {
        steps += n;
        if (steps < kCpuCheckSteps)
            return false;
        steps = 0;
        return spent();
    }
    ReadStatus refuse(ReadPart p, ReadWhy w)
    {
        part = p;
        why = w;
        return ReadStatus::Refused;
    }
    ReadStatus no_room() { return refuse(ReadPart::Size, ReadWhy::Arena); }
};

template <class T> struct ReadVec {
    static constexpr uint32_t kFirst = 16;

    T* p = nullptr;
    uint32_t n = 0, cap = 0;

    static constexpr size_t grown(uint32_t most)
    {
        size_t b = 0;
        for (uint32_t c = kFirst;; c *= 2) {
            b += Arena::taken((size_t)c * sizeof(T));
            if (c >= most)
                return b;
        }
    }

    bool exact(Arena& a, uint32_t want)
    {
        if (want <= cap)
            return true;
        if ((size_t)want > (size_t)-1 / sizeof(T))
            return false;
        T* q = (T*)a.realloc(p, (size_t)want * sizeof(T));
        if (!q)
            return false;
        p = q;
        cap = want;
        return true;
    }
    bool reserve(Arena& a, uint32_t want)
    {
        if (want <= cap)
            return true;
        uint32_t c = cap ? cap : kFirst;
        while (c < want)
            c = c > 0x40000000u ? want : c * 2;
        return exact(a, c);
    }
    bool push(Arena& a, const T& v)
    {
        if (n == cap && !reserve(a, n + 1))
            return false;
        p[n++] = v;
        return true;
    }
    bool append(Arena& a, const T* v, uint32_t k)
    {
        if (!k)
            return true;
        if (n + k < n || !reserve(a, n + k))
            return false;
        memcpy(p + n, v, (size_t)k * sizeof(T));
        n += k;
        return true;
    }
    T& operator[](uint32_t i) { return p[i]; }
    const T& operator[](uint32_t i) const { return p[i]; }
    size_t bytes() const { return (size_t)n * sizeof(T); }
};

}
