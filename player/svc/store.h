#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "broker.h"

namespace fd {

bool svc_store_name_ok(std::string_view n);
void svc_wipe(std::string& s);
void svc_wipe(std::vector<uint8_t>& v);
void svc_wipe(LinkBody& b);
void svc_wipe(LinkWriter& w);

class SvcStore {
public:
    bool begin(const std::string& dir, uint64_t cap_bytes);
    void end();
    bool active() const { return !dir_.empty(); }
    SvcFileReply put(const LinkBody& b);
    SvcFileReply get(const LinkBody& b);
    SvcFileReply del(const LinkBody& b);
    SvcFileReply clear();
    uint64_t total(int* files = nullptr) const;
    static bool clean(const std::string& dir);
    size_t pending_capacity() const { return pend_.capacity(); }

private:
    uint64_t size_of(const std::string& name) const;
    void drop_pending();

    std::string dir_;
    uint64_t cap_ = 0;
    std::string pend_name_;
    std::vector<uint8_t> pend_;
};

}
