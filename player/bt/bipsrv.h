#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "bip.h"

namespace fd {

struct BipImage {
    std::shared_ptr<const std::vector<uint8_t>> jpg;
    int side = 0;
};

class BipServer {
public:
    using Find = std::function<BipImage(const std::string& handle)>;

    BipServer(uint16_t max_packet, size_t cap) : max_(max_packet), cap_(cap) {}
    std::vector<uint8_t> answer(const uint8_t* p, size_t n, const Find& find);
    bool closed() const { return closed_; }

private:
    std::vector<uint8_t> connect(const ObexPacket& r);
    std::vector<uint8_t> get(const ObexPacket& r, bool final, const Find& find);
    std::vector<uint8_t> body();

    uint16_t max_;
    size_t cap_;
    uint16_t peer_max_ = 0;
    bool connected_ = false, closed_ = false;
    std::string type_, handle_, desc_;
    std::shared_ptr<const std::vector<uint8_t>> body_;
    size_t sent_ = 0;
};

}
