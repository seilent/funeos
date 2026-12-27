#include <cstring>
#include <zlib.h>

#include "../board/board.h"
#include "../lib/md5.h"
#include "../lib/util.h"
#include "bootscreen.h"
#include "gpt.h"

namespace fd {

namespace {

constexpr size_t kPartBytes = 0x300000, kCopyAt = 0x100000, kCopyBytes = 0x4000, kPictureAt = 676;
constexpr size_t kFileAt = 2 * kSector, kKept = kFileAt - kPictureAt, kPixelBytes = 480 * 854 * 2;
constexpr const char* kArt = "/etc/funeos/bootscreen.z";

struct Stock {
    const char* name;
    std::string_view stop;
    size_t bytes, size;
    const char *whole, *rest;
};

constexpr Stock kStockA30 = {"a30", {"\xff\x1f", 2}, 286720, 6373, "b4d59a4241d0c588528da73548f529ce",
                             "81ea86209335a3555616e8cbcfbe49e1"};
constexpr Stock kStockA50 = {"a40 a50", {"\xfc\x7f", 2}, 278528, 13856, "8d68dabf9664a7e6f7215c4c840c5a1e",
                             "8c1d2dd5638a9f2585027c4b55668703"};
constexpr Stock kStock = std::string_view(board::kName) == "a30" ? kStockA30 : kStockA50;
constexpr size_t kEnd = kPictureAt + kStock.size, kFileBytes = (kEnd + kSector - 1) / kSector * kSector - kFileAt;

static_assert(kPictureAt < kFileAt && kCopyAt + kCopyBytes <= kPartBytes);
static_assert(kFileBytes <= kCopyBytes && kStock.bytes <= kCopyAt);

bool sony_rest(const std::vector<uint8_t>& part)
{
    Md5 m;
    m.update(part.data(), kFileAt);
    m.update(part.data() + kEnd, kStock.bytes - kEnd);
    return m.hex() == kStock.rest;
}

bool sony_picture(const std::vector<uint8_t>& part, size_t at)
{
    size_t end = kFileAt + kFileBytes;
    Md5 m;
    m.update(part.data(), kFileAt);
    m.update(part.data() + at, kFileBytes);
    m.update(part.data() + end, kStock.bytes - end);
    return m.hex() == kStock.whole;
}

bool place(const std::vector<uint8_t>& part, ScreenPlace& out)
{
    if (!sony_rest(part))
        return false;
    const uint8_t* copy = part.data() + kCopyAt;
    out.file = kFileAt, out.size = kStock.size - kKept, out.bytes = kFileBytes, out.after = out.bytes - out.size;
    out.stock = sony_picture(part, kFileAt);
    out.copied = sony_picture(part, kCopyAt) && screen_blank(copy + out.bytes, kCopyBytes - out.bytes);
    if (out.copied || screen_blank(copy, kCopyBytes) ||
        (out.stock && screen_cut_slot(copy, part.data() + kFileAt, out.bytes, kCopyBytes)))
        out.copy = kCopyAt;
    return true;
}

bool unpacks(const std::vector<uint8_t>& part, const std::vector<uint8_t>& file)
{
    std::vector<uint8_t> z(part.begin() + kPictureAt, part.begin() + kFileAt), out(kPixelBytes + 1);
    z.insert(z.end(), file.begin(), file.begin() + (long)(kStock.size - kKept));
    z_stream s{};
    if (inflateInit(&s) != Z_OK)
        return false;
    s.next_in = z.data(), s.avail_in = (uInt)z.size(), s.next_out = out.data(), s.avail_out = (uInt)out.size();
    int r = inflate(&s, Z_FINISH);
    bool ok = r == Z_STREAM_END && s.total_out == kPixelBytes;
    inflateEnd(&s);
    return ok;
}

std::vector<uint8_t> art()
{
    std::vector<uint8_t> z;
    if (!read_file(kArt, z, kStock.size - kKept))
        z.clear();
    return z;
}

std::vector<std::string> facts(const ScreenIo&, const std::vector<uint8_t>& part, const ScreenPlace& at)
{
    return {"facts logo " + (part.empty() ? std::string("unread") : screen_md5(part.data(), part.size())),
            std::string("facts pictures ") + (part.empty() ? "unread" : at.file ? kStock.name : "other"),
            std::string("facts copy ") + (!at.file ? "unread" : at.copied ? "whole" : at.copy ? "none" : "other")};
}

std::string node(const ScreenIo& s) { return dumchar_part("logo", "/proc/dumchar_info", s.sys_block); }

}

const ScreenBoard kScreenBoard = {"logo", "sony", "Sony's", "/data/funeos", kPartBytes, kCopyBytes,
                                  ScreenOrder::HeadLast, node, place, nullptr, art, facts, kStock.stop, unpacks};

}
