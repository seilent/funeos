#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../audio/src/chunks.h"
#include "../audio/src/source.h"
#include "net.h"

namespace fd {

constexpr const char* kStationPrefix = "radio:";
constexpr int64_t kStationBack = 64 * 1024;
constexpr int64_t kStationRing = (int64_t)fa::kRadioChunks * fa::kPoolChunk;
constexpr int64_t kStationNext = 2048;
constexpr int64_t kStationAsk = kStationRing / 2;
constexpr int64_t kStationStartMs = 5000;
constexpr int kStationRooms = 3;
constexpr int64_t kStationHandMs = 5000;
constexpr int64_t kStationSeekSync = 256 * 1024;
constexpr size_t kStationListCap = 64 * 1024;
constexpr int kStationHops = 3;
constexpr int kStationMetaMax = 1 << 20;
constexpr size_t kStationTitleCap = 256;
constexpr size_t kStationTitles = 8;
constexpr int64_t kStationTryMs = 180000;
constexpr int64_t kStationFirstMs = 30000;
constexpr int64_t kStationSteadyMs = 10000;

struct StationFrame {
    bool aac = false;
    uint32_t len = 0, rate = 0, channels = 0, samples = 0, kind = 0;
    bool same(const StationFrame& o) const
    {
        return aac == o.aac && rate == o.rate && channels == o.channels && kind == o.kind;
    }
};

bool station_frame(const uint8_t* h, StationFrame& f);

class StationFrames {
public:
    void restart();
    void renew();
    void keep(const uint8_t* p, size_t n) { buf_.insert(buf_.end(), p, p + n); }
    bool feed(const uint8_t* p, size_t n, const std::function<void(const uint8_t*, size_t, const StationFrame&)>& out);
    bool found() const { return found_; }
    bool changed() const { return changed_; }
    size_t held() const { return buf_.size(); }
    int64_t skipped() const { return skipped_; }
    const StationFrame& format() const { return fmt_; }

private:
    std::vector<uint8_t> buf_;
    StationFrame fmt_;
    bool locked_ = false, found_ = false, changed_ = false;
    int64_t skipped_ = 0;
};

enum class StationList : uint8_t { None, Found, Hls };
StationList station_list(const std::string& text, std::string& url);
std::string station_title(const std::string& meta, bool& there);

struct StationNow {
    enum class St : uint8_t { Off, Connecting, Buffering, Playing, Waiting, Failed } st = St::Off;
    std::string url, name, title, why;
    int64_t since = 0, again = 0;
    uint32_t kbps = 0, percent = 0, rate = 0;
    bool aac = false;
};

class StationHub;

class Station : public std::enable_shared_from_this<Station> {
public:
    Station(NetService& net, std::string url, std::function<void()> told, const Station* before = nullptr);
    ~Station();
    Station(const Station&) = delete;
    Station& operator=(const Station&) = delete;

    void start();
    void stop(bool asked);
    void leave(uint32_t part);
    bool take();
    const std::string& url() const { return first_; }
    int64_t begin() const;
    uint32_t part() const;
    int64_t left_at() const;
    void tick(int64_t now);
    int64_t due() const;
    StationNow now() const;

    fa::Ready ready_at(int64_t off, int64_t n) const;
    int64_t copy_at(void* dst, int64_t n, int64_t off);
    void want_at(int64_t off, int64_t n, fa::Waker* w);
    uint64_t ahead(int64_t pos) const;
    uint64_t held_ms(int64_t pos) const;
    bool full() const;
    bool failed() const;
    int64_t end() const;

private:
    class Sink;
    enum class St : uint8_t { Off, Connecting, Playing, Waiting, Ended, Failed };

    bool room_locked();
    void connect();
    void head(uint32_t gen, const HttpResponse& r);
    size_t room(uint32_t gen);
    void put(uint32_t gen, const uint8_t* p, size_t n);
    void done(uint32_t gen, const NetDone& d);
    void sound_locked(const uint8_t* p, size_t n);
    void meta_locked();
    void cut_locked(const std::string& why, bool final);
    void fail_locked(const std::string& why);
    void wake_locked();
    void drop_locked();
    int64_t ms_locked(int64_t bytes) const;
    fa::Ready ready_locked(int64_t off, int64_t n) const;
    void tell() const;

    NetService& net_;
    const std::string first_;
    const std::function<void()> told_;

    mutable std::mutex mu_;
    St st_ = St::Off;
    std::string url_, name_, why_;
    uint32_t gen_ = 0, part_ = 0;
    uint64_t req_ = 0;
    int tries_ = 0, hops_ = 0;
    int rooms_ = 0;
    int64_t since_ = 0, again_ = 0, sound_at_ = 0, left_at_ = -1, begin_ = 0, fill_from_ = 0;
    bool asked_ = false, ever_ = false, parked_ = false, list_ = false, sniff_ = true;
    std::string text_;
    StationFrames frames_;
    int metaint_ = 0, left_ = 0, meta_want_ = -1;
    std::string meta_;
    uint64_t bytes_ = 0, samples_ = 0;
    std::deque<std::pair<int64_t, std::string>> titles_;
    std::string title_;
    uint8_t* chunk_[fa::kRadioChunks] = {};
    uint32_t reserved_ = 0;
    int64_t lo_ = 0, hi_ = 0, read_hi_ = 0;
    fa::Waker* waker_ = nullptr;
    int64_t want_off_ = 0, want_n_ = 0;
};

class StationSource : public fa::StreamSource {
public:
    explicit StationSource(std::shared_ptr<Station> s) : s_(std::move(s)), base_(s_->begin()), part_(s_->part()) {}
    ~StationSource() override { s_->leave(part_); }
    int64_t size() const override
    {
        int64_t end = s_->end();
        return end < 0 ? -1 : end - base_;
    }
    fa::Ready ready_at(int64_t off, int64_t n) override { return s_->ready_at(base_ + off, n); }
    int64_t copy_at(void* dst, int64_t n, int64_t off) override { return s_->copy_at(dst, n, base_ + off); }
    void want_at(int64_t off, int64_t n, fa::Waker* w) override { s_->want_at(base_ + off, n, w); }
    bool in_window(int64_t) const override { return true; }
    bool timed() const override { return false; }
    bool endless() const override { return true; }
    uint64_t held_ms() const override { return s_->held_ms(base_ + pos_); }
    uint64_t ahead() const override { return s_->ahead(base_ + pos_); }
    bool full() const override { return s_->full(); }
    uint32_t rate() const override { return 0; }
    bool failed() const override { return s_->failed(); }
    bool container_ok(fa::Container c) const override { return c == fa::Container::Mp3 || c == fa::Container::Adts; }

private:
    std::shared_ptr<Station> s_;
    int64_t base_;
    uint32_t part_;
};

class StationHub {
public:
    StationHub(NetService& net, std::function<void()> told);
    ~StationHub();
    StationHub(const StationHub&) = delete;
    StationHub& operator=(const StationHub&) = delete;

    int64_t tick(int64_t now);
    void pause();
    StationNow now() const;

private:
    std::shared_ptr<fa::StreamSource> open(const std::string& path);

    NetService& net_;
    const std::function<void()> told_;
    mutable std::mutex mu_;
    std::shared_ptr<Station> cur_;
    bool held_ = false;
};

}
