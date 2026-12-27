#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "abdata.h"

namespace fd {

constexpr const char* kScreenArt = "/etc/funeos/bootscreen.bmp.gz";

enum class ScreenPicture : uint8_t { Unread, Unlike, Sony, Copying, Fune, Partial, Bare, Damaged };
enum class ScreenEnd : uint8_t { Done = 0, Refused = 2, Kept = 3, PictureUnproven = 4 };

struct ScreenIo {
    MiscIo io;
    std::string sys_block = "/sys/class/block", dev_dir = "/dev";
    std::vector<uint8_t> art;
    std::function<void(const std::string&)> say;
};

struct ScreenPlace {
    size_t file = 0, size = 0, bytes = 0, copy = 0;
    bool sony = false, copied = false;
};

const char* screen_picture_name(ScreenPicture p);
bool screen_place(const std::vector<uint8_t>& logo, ScreenPlace& out);
ScreenPicture screen_picture(const std::vector<uint8_t>& logo, const std::vector<uint8_t>& art, const ScreenPlace& at);
std::vector<std::string> screen_facts(const ScreenIo& s);
ScreenEnd screen_fune(const ScreenIo& s);
ScreenEnd screen_stock(const ScreenIo& s);
ScreenEnd screen_run(bool fune, std::function<void(const std::string&)> say);
ScreenIo screen_io();

}
