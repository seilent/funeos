#include "clock.h"

namespace fd {

int64_t clock_ms(clockid_t id)
{
    timespec t{};
    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

}
