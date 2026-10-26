#pragma once
#include <cstdint>
#include <vector>

namespace fd {

using FbIoctl = int (*)(int fd, unsigned long req, void* arg);

struct FbLogoFb {
    int fd;
    FbIoctl io;
    uint8_t* mem;
    bool (*busy)();
};

enum class FbLogo { Drawn, Failed, Skipped };

constexpr size_t kFbLogoMaxFile = (size_t)4 << 20;
constexpr unsigned kFbLogoMaxSide = 4096;
constexpr int kFbLogoChunkRows = 64;

FbLogo fblogo_show(const std::vector<uint8_t>& jpeg, const FbLogoFb& fb);
int fblogo_run(const char* path, const FbLogoFb& fb, int kmsg);

}
