#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum : uint8_t {
    kObexConnect = 0x80,
    kObexDisconnect = 0x81,
    kObexGet = 0x83,
    kObexAbort = 0xFF,
    kObexContinue = 0x90,
    kObexOk = 0xA0,
    kObexBadRequest = 0xC0,
    kObexForbidden = 0xC3,
    kObexNotFound = 0xC4,
    kObexNotAcceptable = 0xCC,
    kObexNotImplemented = 0xD1,
    kObexImgHandle = 0x30,
    kObexType = 0x42,
    kObexTarget = 0x46,
    kObexBody = 0x48,
    kObexEndOfBody = 0x49,
    kObexWho = 0x4A,
    kObexImgDescription = 0x71,
    kObexLength = 0xC3,
    kObexConnectionId = 0xCB,
};

extern const uint8_t kBipTarget[16];

const size_t kBipBuffer = 32768;
const size_t kBipBodyCap = 128 * 1024;

struct ObexHeader {
    uint8_t id = 0;
    uint32_t value = 0;
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct ObexPacket {
    uint8_t code = 0, version = 0, flags = 0;
    uint16_t max_packet = 0;
    std::vector<ObexHeader> headers;
    const ObexHeader* find(uint8_t id) const;
};

bool obex_parse(const uint8_t* p, size_t n, bool connect, ObexPacket& out);
void obex_put16(std::vector<uint8_t>& v, uint16_t x);
void obex_put32(std::vector<uint8_t>& v, uint32_t x);
std::vector<uint8_t> obex_done(std::vector<uint8_t> v);
std::vector<uint8_t> obex_connect(uint16_t max_packet);
std::vector<uint8_t> obex_get(const uint32_t* conn, const std::string& handle);
std::vector<uint8_t> obex_abort(const uint32_t* conn);
std::vector<uint8_t> obex_disconnect(const uint32_t* conn);
bool bip_handle_ok(const std::string& h);

struct BipTimes {
    int response_ms = 3000, get_ms = 8000, disconnect_ms = 300;
};

class BipSession {
public:
    enum Step { More, Done, Woken, Fail };

    BipSession(int fd, size_t max_packet, BipTimes t = {}, int stop = -1);
    bool connect();
    bool start(const std::string& handle);
    Step step(int wake = -1);
    bool next();
    bool abort();
    void disconnect();
    Step get(const std::string& handle);

    bool alive() const { return alive_; }
    bool busy() const { return busy_; }
    bool outstanding() const { return outstanding_; }
    bool oversize() const { return oversize_; }
    uint8_t code() const { return code_; }
    uint16_t peer_max() const { return peer_max_; }
    uint16_t max_packet() const { return max_; }
    bool has_conn() const { return has_conn_; }
    uint32_t conn() const { return conn_; }
    const std::vector<uint8_t>& body() const { return body_; }
    const std::string& error() const { return error_; }

private:
    bool send(const std::vector<uint8_t>& p);
    bool request(const std::vector<uint8_t>& p);
    int receive(int wake, ObexPacket& out, bool connect);
    bool fail(const char* why);
    const uint32_t* id() const { return has_conn_ ? &conn_ : nullptr; }

    int fd_, stop_;
    uint16_t max_;
    BipTimes t_;
    bool alive_ = true, busy_ = false, outstanding_ = false, oversize_ = false, has_conn_ = false;
    uint8_t code_ = 0;
    uint16_t peer_max_ = 0;
    uint32_t conn_ = 0;
    int64_t response_at_ = 0, get_at_ = 0;
    std::vector<uint8_t> buf_, body_;
    std::string error_;
};

}
