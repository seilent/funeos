#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd::web {

constexpr size_t kHeadMax = 4096;
constexpr size_t kMsgMax = 65536;
constexpr size_t kManifestMax = 65536;
constexpr int kManifestRows = 256;
constexpr const char* kSubprotocol = "funeos-link.1";

struct Request {
    std::string method, target, host, origin, upgrade, connection, key, version, protocol, match, range;
    int minor = 0;
    bool body = false;
};

enum class Head : uint8_t { More, Done, Big, Bad };

Head head_parse(const char* p, size_t n, Request& r, size_t& used);
bool has_token(const std::string& list, const char* token);
bool etag_match(const std::string& list, const std::string& etag);

enum class Range : uint8_t { Whole, Part, Bad };

Range range_parse(const std::string& v, uint64_t size, uint64_t& from, uint64_t& to);

struct File {
    std::string name, type, etag, path;
    uint64_t size = 0;
};

bool manifest_parse(const std::string& text, std::vector<File>& out, std::string& why);

std::string base64(const uint8_t* p, size_t n);
bool ws_key_ok(const std::string& key);
std::string ws_accept(const std::string& key);

enum WsOp : uint8_t { kWsCont = 0, kWsText = 1, kWsBinary = 2, kWsClose = 8, kWsPing = 9, kWsPong = 10 };

struct WsHead {
    bool fin = false;
    uint8_t op = 0;
    uint8_t mask[4] = {};
    uint64_t len = 0;
    size_t size = 0;
};

enum class Ws : uint8_t { More, Ok, Bad };

Ws ws_head(const uint8_t* p, size_t n, WsHead& h);
size_t ws_frame(uint8_t* out, uint8_t op, size_t len);

struct WsIn {
    std::string data;
    std::vector<std::string> pings;
    bool closed = false;
    uint16_t fail = 0;
};

class WsReader {
public:
    size_t feed(const uint8_t* p, size_t n, size_t room, WsIn& in);

private:
    uint64_t left_ = 0, at_ = 0, size_ = 0;
    uint8_t mask_[4] = {};
    bool frame_ = false, message_ = false;
};

}
