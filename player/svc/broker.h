#pragma once
#include <cstdint>
#include <deque>
#include <sys/types.h>
#include <string>
#include <string_view>
#include <vector>

#include "../link/frame.h"
#include "builtin.h"

namespace fd {

class SvcOps;

constexpr const char* kSvcFatSync = "fat.sync";
constexpr int kSvcHelperFds = 64;

bool svc_rel_ok(std::string_view rel, bool root_ok);

struct SvcFileReply {
    uint8_t code = 0;
    LinkWriter body;
    int fd = -1;
};

class SvcBroker {
public:
    SvcBroker() = default;
    ~SvcBroker() { end(); }
    SvcBroker(const SvcBroker&) = delete;
    SvcBroker& operator=(const SvcBroker&) = delete;

    void begin(const std::string& card_dir, const std::string& id, uint64_t floor_bytes, SvcOps* ops,
               SvcBrokerOps* bops = nullptr);
    void end();
    bool active() const { return !card_dir_.empty(); }
    SvcFileReply handle(uint8_t type, const LinkBody& b);
    bool stat(uint64_t* growth, uint64_t* free, const std::string& fds = "");
    size_t writes() const { return tracks_.size(); }
    bool wrote() const { return wrote_; }

private:
    int root();
    int sub(int at, const char* name);
    bool fat();
    void drop(int fd);
    int parent(const std::string& rel, std::string& leaf, int& owned);
    SvcFileReply open_file(const LinkBody& b);
    SvcFileReply rename(const LinkBody& b);
    SvcFileReply unlink(const LinkBody& b);
    SvcFileReply mkdir(const LinkBody& b);
    SvcFileReply sync(const LinkBody& b);
    SvcFileReply list(const LinkBody& b);
    SvcFileReply stat_path(const LinkBody& b);
    uint64_t free_bytes();
    void track(const std::string& rel, int fd);

    std::string card_dir_, id_;
    uint64_t floor_ = 0;
    SvcOps* ops_ = nullptr;
    SvcBrokerOps* bops_ = &svc_broker_ops();
    int dir_ = -1, fat_ = -1;
    struct Track {
        std::string rel;
        dev_t dev;
        ino_t ino;
        uint64_t base, alloc;
    };
    std::deque<Track> tracks_;
    bool wrote_ = false;
};

}
