#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "../link/frame.h"
#include "page.h"
#include "proto.h"

namespace fd {

struct SvcManifest;

enum class SvcFault : uint8_t {
    None,
    Short,
    Oversize,
    Length,
    ReservedFlags,
    Socket,
    Direction,
    Codec,
    Magic,
    Major,
    Cap,
    Text,
    Value,
    Rights,
    Rate,
    Unasked,
    Minor,
};

const char* svc_fault_name(SvcFault f);

extern const LinkTable kSvcTable;

enum class SvcSocket : uint8_t { Control, Data };

struct SvcMessage {
    LinkFrame frame;
    LinkBody body;
    bool known = true, busy = false;
};

bool svc_data_msg(uint8_t type);
bool svc_stream_msg(uint8_t type);
bool svc_track_key(const std::string& path, std::string& id, uint64_t& key);
bool svc_art_ref_ok(const std::string& ref);
bool svc_file_msg(uint8_t type);
bool svc_store_msg(uint8_t type);
bool svc_text_ok(std::string_view s);
bool svc_rate_ok(uint32_t rate);
bool svc_samples_ok(uint64_t samples, uint32_t rate);
SvcFault svc_caps(const std::vector<LinkField>& fields);
SvcFault svc_parse(SvcSocket sock, bool from_helper, const uint8_t* p, size_t n, SvcMessage& out);
std::vector<uint8_t> svc_packet(uint8_t type, uint8_t flags, uint16_t seq, const LinkWriter& body);

struct SvcHelloInfo {
    std::string id;
    uint32_t version = 0;
    uint8_t minor = 0;
    uint64_t features = 0;
};

SvcFault svc_hello_check(const LinkBody& b, const SvcManifest& m, SvcHelloInfo& out);
bool svc_page_parse(const LinkBody& b, bool search, const std::string& node, uint32_t offset, uint16_t count,
                    SvcPageReply& out);
bool svc_login_parse(const LinkBody& b, const SvcManifest& m, int64_t now, SvcLogin& out);
std::vector<uint8_t> svc_formats();
uint64_t svc_features();
LinkWriter svc_hello_reply(const std::string& image, uint32_t image_seq, uint8_t board, uint64_t features,
                           bool last_fault = false);

class SvcRates {
public:
    enum Verdict : uint8_t { Pass, Drop, Stop };

    Verdict check(uint8_t type, int64_t now_ms);
    bool store_last(int64_t now_ms);
    Verdict strike(int64_t now_ms);

private:
    static bool over(std::deque<int64_t>& seen, int per_sec, int64_t now_ms);

    bool noticed_ = false;
    int64_t notice_at_ = 0;
    std::deque<int64_t> hold_, status_, login_, refresh_, store_, frame_, strikes_;
};

struct SvcBudget {
    int packets = (int)svcproto::readPackets;
    size_t bytes = (size_t)svcproto::readBytes;
};

struct SvcShared {
    std::atomic<int> art_asks{0};
};

struct SvcRead {
    int packets = 0;
    size_t bytes = 0;
    bool hup = false;
    bool stop = false;
    SvcFault why = SvcFault::None;
};

class SvcChannel {
public:
    SvcChannel(int fd, SvcSocket kind, SvcShared& shared);
    ~SvcChannel();
    SvcChannel(const SvcChannel&) = delete;
    SvcChannel& operator=(const SvcChannel&) = delete;

    int fd() const { return fd_; }
    SvcSocket kind() const { return kind_; }
    bool enqueue(std::vector<uint8_t> packet, int pass_fd = -1);
    bool flush();
    bool want_write() const;
    size_t queued() const;
    SvcRead read(int64_t now_ms, SvcBudget& budget, std::vector<SvcMessage>& out);
    int faults() const { return faults_; }

private:
    struct Out {
        std::vector<uint8_t> bytes;
        int fd = -1;
    };

    int fd_ = -1;
    SvcSocket kind_;
    SvcShared& shared_;
    mutable std::mutex mu_;
    std::deque<Out> out_;
    size_t queued_ = 0;
    bool broken_ = false;
    int file_seq_ = -1, store_seq_ = -1;
    int faults_ = 0;
    SvcRates rates_;
    std::vector<uint8_t> buf_;
};

}
