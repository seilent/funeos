#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "../core/ifaces.h"
#include "../link/webauth.h"

namespace fd {

class WebCardOps;

constexpr uint64_t kWebSyncBytes = 262144;
constexpr int64_t kWebUploadIdleMs = 60000;
constexpr size_t kWebUpKept = 16;
constexpr uint32_t kWebUpQueue =
    (uint32_t)((proto::fileWindowBytes + proto::fileChunk - 1) / proto::fileChunk + 2);
constexpr uint64_t kWebWroteBytes = 32768;
constexpr uint32_t kWebSweepPages = 7;
constexpr const char* kWebPartExt = ".part";
constexpr const char* kWebInfGood = ".good";
constexpr const char* kWebInfNewest = ".newest";
constexpr const char* kWebPartCopy = ".copy";
constexpr size_t kWebInfHead = 56;

struct WebInf {
    uint64_t seq = 0, offset = 0, size = 0, card = 0, build = 0;
    int64_t mtime = 0;
    std::string path;
    std::array<uint8_t, kWebHashBytes> mid{};
};

std::string web_part_name(const std::string& path, uint64_t size, int64_t mtime);
bool web_part_file(const std::string& name, std::string& part);
size_t web_inf_size(size_t path_bytes);
std::vector<uint8_t> web_inf_bytes(const WebInf& r);
bool web_inf_parse(const uint8_t* p, size_t n, WebInf& out);
int web_inf_read(WebCardOps& o, int dir, const std::string& name, WebInf& out, bool& valid);
int web_inf_write(WebCardOps& o, int dir, const std::string& name, const WebInf& r);
int web_inf_make(WebCardOps& o, int dir, int fat, const std::string& name, const WebInf& r);

struct WebPart {
    std::atomic<uint32_t> closed{0};
    std::string name, path;
    uint64_t size = 0, key = 0, build = 0;
    int64_t mtime = 0;
    uint32_t mtp = 0;
    bool replace = false;
    int fd = -1, dir = -1;
    WebHash hash;
    uint64_t at = 0, synced = 0, due = 0;
    WebInf good, newest;
};

int web_part_write(WebCardOps& o, WebPart& p, int dir, int fat, const uint8_t* data, size_t n, uint64_t& durable);
bool web_part_mark(WebCardOps& o, WebPart& p, int dir, const uint8_t* sha, int& err);

}
