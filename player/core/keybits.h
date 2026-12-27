#pragma once
#include <linux/input.h>
#include <sys/ioctl.h>
#include <vector>

namespace fd {

inline bool key_bits(int (*io)(int fd, unsigned long req, void* arg), int fd, std::vector<int>& codes)
{
    unsigned long bits[KEY_MAX / (8 * sizeof(unsigned long)) + 1] = {};
    if ((io ? io(fd, EVIOCGKEY(sizeof bits), bits) : ::ioctl(fd, EVIOCGKEY(sizeof bits), bits)) < 0)
        return false;
    codes.clear();
    for (int c = 0; c <= KEY_MAX; c++)
        if (bits[c / (8 * sizeof(unsigned long))] >> (c % (8 * sizeof(unsigned long))) & 1)
            codes.push_back(c);
    return true;
}

}
