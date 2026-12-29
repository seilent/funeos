#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../audio/src/chunks.h"
#include "../audio/src/source.h"
#include "ipc.h"

namespace fd {

constexpr uint32_t kRemoteChunk = 64u << 10;
constexpr uint32_t kRemoteNextChunks = 16;
constexpr uint32_t kRemoteCurrentChunks = 40;
constexpr uint32_t kRemoteFadeChunks = 24;
constexpr int64_t kRemoteRateMs = 10000;
constexpr int64_t kRemoteFillMs = 100;
constexpr uint32_t kRemoteChunksMax = 64;
constexpr uint32_t kRemoteFloorChunks = 2;
constexpr int64_t kRemoteStaleMsg = 4096;
constexpr size_t kRemoteTombs = 16;
static_assert(kRemoteChunk == fa::kPoolChunk, "a svc ring chunk is a pool chunk");

uint64_t remote_bytes();
uint32_t remote_reserved();

class RemoteHub;

struct RemoteRing {
    std::mutex mu;
    uint32_t id = 0;
    std::string path;
    uint32_t gen = 0, want_gen = 0;
    bool asked = false, resume = false, opened = false, seeking = false, seek_out = false, ended = false, failed = false;
    bool moved = false, changed = false, timed = false, ever = false, seeked = false, held = false;
    int64_t size = -1;
    uint64_t length = 0, start = 0, delay = 0;
    uint32_t rate = 0;
    uint8_t format = 0;
    std::string identity, report;
    uint32_t seek_to = 0;
    int64_t lo = 0, hi = 0, limit = 0, read_hi = 0, credit_lo = 0;
    fa::StreamRole role = fa::StreamRole::Next;
    uint8_t wire = 0;
    bool marked = false;
    uint32_t mark_seg = 0;
    uint64_t mark_at = 0;
    int64_t exempt_until = 0;
    std::deque<uint8_t*> chunks;
    fa::Waker* waker = nullptr;
    int64_t want_off = 0, want_n = 0;
    std::deque<std::pair<int64_t, int64_t>> fills;
    uint32_t measured = 0;
    int64_t stale = 0;
    uint32_t reserved = 0;
    bool clipped = false;
    std::atomic<bool> credit_due{false};

    ~RemoteRing();
    int64_t cap_bytes() const;
    fa::Ready ready_locked(int64_t off, int64_t n) const;
    void drop_locked();
    void trim_locked();
    void wake_locked();
    void stale_locked();
    void reserve_locked();
    void fail_locked();
    void change_locked(uint32_t g);
};

class RemoteSource : public fa::StreamSource {
public:
    RemoteSource(std::shared_ptr<RemoteHub> hub, std::shared_ptr<RemoteRing> ring);
    ~RemoteSource() override;

    int64_t size() const override;
    fa::Ready ready_at(int64_t off, int64_t n) override;
    int64_t copy_at(void* dst, int64_t n, int64_t off) override;
    void want_at(int64_t off, int64_t n, fa::Waker* w) override;
    bool in_window(int64_t off) const override;
    bool timed() const override;
    uint64_t ahead() const override;
    bool full() const override;
    uint32_t rate() const override;
    int64_t seek_ms(uint32_t ms) override;
    uint64_t start_frame() const override;
    uint64_t length_frames() const override;
    uint64_t delay_frames() const override;
    void set_role(fa::StreamRole r) override;
    bool container_ok(fa::Container c) const override;
    uint32_t declared_rate() const override;
    bool budgeted() const override { return true; }
    bool failed() const override;
    bool window_readable(uint64_t& lo, uint64_t at, uint64_t& hi) const override;

    uint32_t stream_id() const override { return ring_->id; }
    size_t fill_points() const;
    const RemoteHub* hub() const { return hub_.get(); }
    std::string report() const;

private:
    std::shared_ptr<RemoteHub> hub_;
    std::shared_ptr<RemoteRing> ring_;
};

struct RemoteStat {
    uint32_t opens = 0, seeks = 0, closes = 0, credits = 0, resumes = 0, restarts = 0, faults = 0, dropped = 0;
    uint32_t misses = 0, changes = 0, failed = 0, exempt = 0;
};

class RemoteHub : public std::enable_shared_from_this<RemoteHub> {
public:
    using Send = std::function<bool(std::vector<uint8_t>)>;

    explicit RemoteHub(std::string id);
    ~RemoteHub();
    RemoteHub(const RemoteHub&) = delete;
    RemoteHub& operator=(const RemoteHub&) = delete;

    const std::string& id() const { return id_; }
    std::string prefix() const { return id_ + ":"; }
    std::shared_ptr<fa::StreamSource> open(const std::string& path, fa::StreamSource* replaces = nullptr);
    void set_notify(std::function<void()> fn)
    {
        std::lock_guard<std::mutex> g(fn_mu_);
        notify_ = std::move(fn);
    }
    void set_wake(std::function<void()> fn)
    {
        std::lock_guard<std::mutex> g(fn_mu_);
        wake_ = std::move(fn);
    }
    void set_report(std::function<void(uint32_t stream, const std::string& report)> fn)
    {
        std::lock_guard<std::mutex> g(fn_mu_);
        report_ = std::move(fn);
    }
    void attach(Send send, const void* owner, uint64_t feats);
    void detach();
    void hold(bool on);
    void rest(bool on);
    bool holding() const;
    void set_off(bool on);
    void set_failed(bool on);
    void set_timed(bool on)
    {
        std::lock_guard<std::mutex> g(mu_);
        timed_ok_ = on;
    }
    void exempt_all(int64_t now_ms);
    SvcFault handle(const SvcMessage& m, int64_t now_ms, const void* owner);
    void tick();
    size_t live() const;
    size_t wanting() const;
    bool starved(bool bulk) const;
    RemoteStat stat() const;

    void post_seek(RemoteRing& r);
    void post_role(RemoteRing& r);
    void close(uint32_t stream);
    void credit_soon() { call(wake_); }

private:
    void call(const std::function<void()>& fn)
    {
        std::lock_guard<std::mutex> g(fn_mu_);
        if (fn)
            fn();
    }
    bool send_locked(uint8_t type, const LinkWriter& w);
    void open_locked(RemoteRing& r);
    void credit_locked(RemoteRing& r, bool force);
    std::shared_ptr<RemoteRing> find(uint32_t stream);
    SvcFault handle_locked(const SvcMessage& m, int64_t now_ms, const void* owner, std::string& report);
    SvcFault opened(RemoteRing& r, const LinkBody& b);
    SvcFault data(RemoteRing& r, const LinkBody& b, int64_t now_ms);
    SvcFault seeked(RemoteRing& r, const LinkBody& b);
    SvcFault ended(RemoteRing& r, const LinkBody& b, int64_t now_ms);
    bool change_ok(int64_t now_ms);
    void fail(RemoteRing& r);
    void off_locked(RemoteRing& r);
    bool spend(int64_t& budget, int64_t cost);
    bool clipped_locked() const;

    std::string id_;
    mutable std::mutex mu_;
    std::map<uint32_t, std::shared_ptr<RemoteRing>> rings_;
    std::deque<std::pair<uint32_t, int64_t>> tombs_;
    std::deque<int64_t> changes_;
    int64_t unknown_ = 0;
    bool told_ = false;
    uint32_t next_ = 0;
    Send send_;
    bool attached_ = false, off_ = false, timed_ok_ = false, holding_ = false, failed_ = false,
         resting_ = false;
    uint64_t feats_ = 0;
    const void* owner_ = nullptr;
    std::mutex fn_mu_;
    std::function<void()> notify_, wake_;
    std::function<void(uint32_t, const std::string&)> report_;
    RemoteStat stat_;
};

}
