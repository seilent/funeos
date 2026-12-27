#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "abdata.h"

namespace fd {

constexpr const char* kScreenArt = "/etc/funeos/bootscreen.bmp.gz";

enum class ScreenPicture : uint8_t { Unread, Unlike, Stock, Copying, Fune, Partial, Bare, Damaged };
enum class ScreenOrder : uint8_t { Whole, HeadLast };
enum class ScreenEnd : uint8_t { Done = 0, Refused = 2, Kept = 3, PictureUnproven = 4, LowBattery = 5 };

struct ScreenIo {
    MiscIo io;
    std::string sys_block = "/sys/class/block", dev_dir = "/dev";
    std::vector<uint8_t> art;
    std::function<void(const std::string&)> say;
};

struct ScreenPlace {
    size_t file = 0, size = 0, bytes = 0, copy = 0, after = 0;
    bool stock = false, copied = false;
};

struct ScreenBoard {
    const char *part, *word, *whose, *data;
    size_t bytes, room;
    ScreenOrder order;
    std::string (*node)(const ScreenIo& s);
    bool (*place)(const std::vector<uint8_t>& part, ScreenPlace& out);
    bool (*spare)(const ScreenIo& s);
    std::vector<uint8_t> (*art)();
    std::vector<std::string> (*facts)(const ScreenIo& s, const std::vector<uint8_t>& part, const ScreenPlace& at);
    std::string_view stop = {};
    bool (*unpacks)(const std::vector<uint8_t>& part, const std::vector<uint8_t>& file) = nullptr;
};

extern const ScreenBoard kScreenBoard;

const char* screen_picture_name(ScreenPicture p);
bool screen_place(const std::vector<uint8_t>& part, ScreenPlace& out);
ScreenPicture screen_picture(const std::vector<uint8_t>& part, const std::vector<uint8_t>& art, const ScreenPlace& at);
std::vector<std::string> screen_facts(const ScreenIo& s);
ScreenEnd screen_fune(const ScreenIo& s);
ScreenEnd screen_stock(const ScreenIo& s);
ScreenEnd screen_run(bool fune, std::function<void(const std::string&)> say);
int screen_verb(const std::string& op);
ScreenIo screen_io();

std::string screen_md5(const uint8_t* p, size_t n);
bool screen_blank(const uint8_t* p, size_t n);
bool screen_read(const std::string& dev, size_t bytes, std::vector<uint8_t>& out, const MiscIo& io);
bool screen_cut_slot(const uint8_t* slot, const uint8_t* file, size_t bytes, size_t room);

}
