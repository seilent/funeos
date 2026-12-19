#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>

namespace fd {

constexpr const char* kSeedDir = "kseed";
constexpr int kSeedTries = 3;
constexpr size_t kSeedsMax = 3;

struct KJob {
    std::string card, dir, cid, cidf, root, run, data;
    uint32_t seq = 0;
    bool prep = false, mounted = false, older = false, screen = false, rec = false;
};

enum class KEnd : uint8_t { Seed, Neither, Unwritten, Placed, Dropped, Kept, Cut };

struct KDone {
    bool prep = false, fresh = false;
    KEnd end = KEnd::Cut;
    std::string twin, why;
    int err = 0;
};

bool kseed_held(const std::string& dir, const std::string& cid);
bool kseed_bind(const std::string& dir, const std::string& cid, uint32_t serial);
bool kseed_bound(const std::string& dir, const std::string& cid, uint32_t serial);
void kseed_drop(const std::string& dir, const std::string& cid);
void kseed_prune(const std::string& dir, const std::string& run, size_t keep, const std::string& own = "");

class KKeeper {
public:
    ~KKeeper();
    bool start(const KJob& j);
    void cancel() { cancel_ = true; }
    void set_power(bool ok) { power_ = ok; }
    bool running() const { return th_.joinable(); }
    bool take(KDone& d);
    void stop();

private:
    std::thread th_;
    std::atomic<bool> done_{false}, cancel_{false}, power_{true};
    KJob job_;
    KDone out_;
};

}
