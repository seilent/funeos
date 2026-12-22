#pragma once
#include <cstdarg>
#include <cstdio>

namespace fd {

inline void log_event(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

inline void log_event(const char* fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
}

}
