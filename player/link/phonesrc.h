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
#include "../audio/src/waker.h"
#include "../board/board.h"
#include "phonelist.h"

namespace fa {
class Engine;
}

namespace fd {

constexpr uint32_t kPhoneChunks = board::kPhoneRingKb > 0 ? uint32_t(board::kPhoneRingKb) / 64 : 0;
constexpr uint32_t kPhoneNextCap = kPhoneChunks ? board::kPhoneNextChunks : 0;
constexpr uint32_t kPhoneCurrentCap = kPhoneChunks ? kPhoneChunks - board::kPhoneNextChunks - 1 : 0;
constexpr int64_t kPhoneSlot = proto::streamChunk;
constexpr int kPhoneSlots = 4;
constexpr int64_t kPhoneChunkBytes = kPhoneSlot * kPhoneSlots;
constexpr int64_t kPhoneSideBytes = fa::kPoolChunk;
constexpr int kPhoneSideSlots = int((kPhoneSideBytes + kPhoneSlot - 1) / kPhoneSlot);
constexpr int64_t kPhoneKeepBehind = 256 << 10;
constexpr uint32_t kPhoneSlowRead = 4096;
constexpr int64_t kPhoneStartRate = 192000;
constexpr int64_t kPhoneBusyMs = 1000;
constexpr int kPhoneTries = 2;
constexpr int64_t kPhoneMissGap = 64 << 10;
constexpr int64_t kPhoneRateMs = 10000;
constexpr int64_t kPhoneRateGapMs = 2000;
constexpr uint32_t kPhoneArtMax = 256 << 10;
constexpr int64_t kPhoneLongRefillMs = 60000;

struct PhoneMarks {
    int64_t refill_at = 20000, hold_on = 10000, hold_off = 20000;
};

PhoneMarks phone_marks(uint32_t cap_chunks, int64_t byte_rate, const PhoneMarks& want = PhoneMarks());
std::vector<std::string> phone_mime();
std::string phone_path(const std::string& address, uint64_t file);
bool phone_parse(const std::string& path, std::string& address, uint64_t& file);
std::string phone_address(const std::string& device);

class PhonePort {
public:
    virtual ~PhonePort() {}
    virtual uint16_t read(uint64_t file, uint64_t rev, uint64_t off, uint32_t len, int64_t now) = 0;
    virtual void cancel(const std::vector<uint16_t>& seqs, int64_t now) = 0;
    virtual size_t reads_open() const = 0;
    virtual bool held() const = 0;
    virtual void pause(bool on, int64_t now) = 0;
    virtual void close(const std::string& why) = 0;
};

class LinkSource;

struct PhoneSegStat {
    int64_t lo = 0, hi = 0, read_hi = 0, side_lo = 0, side_hi = 0, side_req = 0, side_end = 0, refill_at = 0;
    uint32_t id = 0, chunks = 0, cap = 0, gen = 0, sources = 0;
    fa::StreamRole role = fa::StreamRole::Next;
    bool claimed = false, closed = false, failed = false, topped = false, slow = false, side = false;
    uint8_t code = 0;
};

struct PhoneSeg {
    struct Chunk {
        uint8_t* p = nullptr;
        uint16_t fill[kPhoneSlots] = {0, 0, 0, 0};
        bool open[kPhoneSlots] = {false, false, false, false};
    };
    struct Want {
        const LinkSource* src = nullptr;
        fa::Waker* waker = nullptr;
        int64_t off = 0, n = 0;
        bool ask = false, claim = false;
    };

    std::mutex mu;
    uint32_t id = 0;
    std::string path, address;
    PhoneItem item;
    int64_t size = 0;
    fa::StreamRole role = fa::StreamRole::Next;
    int sources = 0;
    bool claimed = false, closed = false, failed = false, format_bad = false, topped = false, told = false,
         freed = false, base = false;
    uint8_t code = 0;
    uint32_t cap = 0;
    int64_t lo = 0, hi = 0, read_hi = 0, max_hi = 0, refill_at = 0;
    std::deque<Chunk> chunks;
    uint32_t gen = 1;
    int slow = 0;
    bool slow_open = false;
    std::vector<Want> wants;
    bool side = false;
    uint8_t* side_p = nullptr;
    int64_t side_lo = 0, side_top = 0, side_want = -1;
    uint16_t side_fill[kPhoneSideSlots] = {};
    bool side_open[kPhoneSideSlots] = {};
    int64_t side_req = -1, side_end = -1, away = -1, move_to = 0;
    std::deque<std::pair<int64_t, int64_t>> fills;
    uint64_t landed = 0;
    uint32_t measured = 0;

    int64_t byte_rate() const;
    int64_t side_hi() const;
    int64_t slot_len(int64_t at) const;
    bool full_locked(uint32_t cap) const;
    fa::Ready ready_locked(int64_t off, int64_t n) const;
    int64_t copy_locked(uint8_t* dst, int64_t n, int64_t off) const;
    void wake_locked();
    void advance_locked();
};

struct PhoneStat {
    uint32_t reads = 0, side_reads = 0, slow_reads = 0, moves = 0, cancels = 0, sides = 0, side_yields = 0, dropped = 0,
             retries = 0, timeouts = 0, failed = 0, reaped = 0, freed = 0, closes = 0;
    uint64_t landed = 0, refetched = 0;
    long free_tid = 0;
};

class PhoneHub : public std::enable_shared_from_this<PhoneHub> {
public:
    PhoneHub(fa::ChunkPool& pool, uint32_t next_cap, uint32_t current_cap, const PhoneMarks& marks = PhoneMarks());
    ~PhoneHub();
    PhoneHub(const PhoneHub&) = delete;
    PhoneHub& operator=(const PhoneHub&) = delete;

    int fd() const { return efd_; }
    void poke();
    std::shared_ptr<fa::StreamSource> open(const std::string& path, fa::StreamSource* replaces = nullptr);
    std::shared_ptr<fa::StreamSource> reader(const std::string& path);
    void offer(const std::string& address, const std::vector<PhoneItem>& items);
    void queued(std::map<std::string, PhoneItem> items);
    void keep(const std::vector<std::string>& paths);
    void attach(const std::string& address, PhonePort* port, int64_t now);
    void detach(PhonePort* port, int64_t now);
    bool attached(const std::string& address) const { return ports_.count(address) != 0; }
    bool reply(PhonePort* port, const LinkRead& r, int64_t now);
    void tick(int64_t now);
    int64_t next_at() const;
    void set_paused(bool on, int64_t now);
    void set_screen_off(bool off);
    void set_long(std::function<bool()> f) { long_ = std::move(f); }
    void set_engine(const fa::Engine* e);
    void set_base_flag(std::string path) { base_flag_ = std::move(path); }
    void set_toast(std::function<void(const char*)> f) { toast_ = std::move(f); }
    size_t segments() const;
    size_t items() const;
    std::vector<PhoneSegStat> seg_stats() const;
    PhoneStat stat() const { return stat_; }
    uint32_t next_cap() const { return next_cap_; }
    uint32_t current_cap() const { return current_cap_; }
    const PhoneMarks& want_marks() const { return want_; }
    bool img_hold() const { return img_hold_; }
    uint32_t ahead_ms() const { return cur_ahead_ms_; }
    uint32_t img_flips() const { return img_flips_; }
    bool art_ready(std::string& address, std::string& art) const;

private:
    friend class LinkSource;
    struct Issued {
        uint16_t seq = 0;
        PhonePort* port = nullptr;
        uint32_t seg = 0, gen = 0, side_epoch = 0;
        int64_t off = 0;
        uint32_t len = 0;
        bool side = false, cancelled = false;
        int tries = 0;
    };
    struct Retry {
        std::string address;
        uint32_t seg = 0, gen = 0, side_epoch = 0;
        int64_t off = 0, due = 0;
        uint32_t len = 0;
        bool side = false, busy = false;
        int tries = 0;
    };

    std::vector<std::shared_ptr<PhoneSeg>> snapshot() const;
    std::shared_ptr<PhoneSeg> find(uint32_t id) const;
    std::shared_ptr<PhoneSeg> make_locked(const std::string& path, const PhoneItem& item, const std::string& address);
    const PhoneItem* item_locked(const std::string& path) const;
    uint32_t cap_of(const PhoneSeg& s, uint32_t tail) const;
    PhoneMarks want_of(const PhoneSeg& s, bool lng) const;
    bool lead(fa::StreamRole r) const;
    void close_seg(const std::shared_ptr<PhoneSeg>& s, int64_t now);
    void free_chunks_locked(PhoneSeg& s, size_t from);
    void cancel_seg(uint32_t id, bool side, bool window, int64_t now);
    void fail(PhoneSeg& s, uint8_t code, int64_t now);
    void move_locked(PhoneSeg& s, int64_t to);
    void trim_locked(PhoneSeg& s);
    void asks(const std::shared_ptr<PhoneSeg>& s, int64_t now);
    bool side_take(const std::shared_ptr<PhoneSeg>& s, int64_t now);
    void issue(PhonePort& port, const std::shared_ptr<PhoneSeg>& s, int64_t now);
    bool issue_side(PhonePort& port, const std::shared_ptr<PhoneSeg>& s, size_t window, int64_t now);
    void yield_main(PhonePort& port, const std::vector<uint32_t>& spare, int64_t now);
    bool send(PhonePort& port, PhoneSeg& s, int64_t off, uint32_t len, bool side, int tries, int64_t now);
    void retries(PhonePort& port, const std::string& address, const std::vector<uint32_t>* hold, int64_t now);
    void holds();
    void commit(PhoneSeg& s, const Issued& is, const LinkRead& r, int64_t now);
    void toast(const char* t)
    {
        if (toast_)
            toast_(t);
    }

    fa::ChunkPool& pool_;
    uint32_t next_cap_, current_cap_;
    PhoneMarks want_;
    int efd_ = -1;
    mutable std::mutex mu_;
    std::vector<std::shared_ptr<PhoneSeg>> segs_;
    std::map<std::string, PhoneItem> items_, queued_;
    uint32_t next_id_ = 0;
    std::map<std::string, PhonePort*> ports_;
    std::vector<Issued> issued_;
    std::vector<Retry> retry_;
    uint8_t* side_p_ = nullptr;
    uint32_t side_owner_ = 0, side_epoch_ = 0;
    bool side_held_ = false;
    bool paused_ = false, img_hold_ = false, cur_done_ = false, screen_off_ = false;
    uint32_t locked_told_ = 0, img_flips_ = 0, cur_id_ = 0, cur_ahead_ms_ = 0;
    std::string cur_address_, cur_art_;
    std::function<void(const char*)> toast_;
    std::function<bool()> long_;
    std::string base_flag_;
    PhoneStat stat_;
};

std::shared_ptr<PhoneHub> phone_hub_start(fa::ChunkPool& pool);
void phone_hub_stop();

class LinkSource : public fa::StreamSource {
public:
    LinkSource(std::shared_ptr<PhoneHub> hub, std::shared_ptr<PhoneSeg> seg, bool claim);
    ~LinkSource() override;

    int64_t size() const override { return seg_->size; }
    fa::Ready ready_at(int64_t off, int64_t n) override;
    int64_t copy_at(void* dst, int64_t n, int64_t off) override;
    void want_at(int64_t off, int64_t n, fa::Waker* w) override;
    bool in_window(int64_t) const override { return true; }
    bool timed() const override { return false; }
    uint64_t ahead() const override;
    bool full() const override;
    uint32_t rate() const override;
    void set_role(fa::StreamRole r) override;
    bool container_ok(fa::Container c) const override;
    bool format_ok(const fa::PcmFormat& f, fa::Container c) const override;
    void refuse() const override;
    bool side_reads() const override { return true; }
    std::shared_ptr<fa::StreamSource> side_reader() override;
    bool budgeted() const override { return true; }
    uint32_t stream_id() const override { return seg_->id; }
    bool failed() const override;
    bool window_readable(uint64_t& lo, uint64_t at, uint64_t& hi) const override;

    bool claims() const { return claim_; }
    PhoneSegStat seg_stat() const;
    const PhoneHub* hub() const { return hub_.get(); }
    const std::shared_ptr<PhoneSeg>& seg() const { return seg_; }

private:
    std::shared_ptr<PhoneHub> hub_;
    std::shared_ptr<PhoneSeg> seg_;
    bool claim_;
};

}
