#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../core/monocond.h"

namespace fd {

class Snapshot;
class SearchIndex;

struct MemRegion {
    std::string name;
    const void* p;
    size_t n;
};

template <class V> void mem_region(std::vector<MemRegion>& out, const std::string& name, const V& v)
{
    if (v.capacity())
        out.push_back({name, v.data(), v.capacity() * sizeof(v[0])});
}

void snapshot_regions(const Snapshot& s, std::vector<MemRegion>& out);
void search_regions(const SearchIndex& x, std::vector<MemRegion>& out);

class MemRes {
public:
    static constexpr size_t kLineMax = 900;
    static constexpr double kOverMs = 20.0;

    struct Run {
        uint64_t off;
        size_t pages;
    };
    static void run_add(std::vector<Run>& runs, uint64_t off, size_t page);
    static std::vector<std::string> run_lines(uint32_t seq, const std::string& mapping, bool in,
                                              const std::vector<Run>& runs);

    void set_on(bool on);
    bool on() const { return on_; }
    void ask(int64_t now);
    bool due() const { return asked_ >= 0; }
    void defer() { deferred_ = true; }
    uint32_t seq() const { return seq_; }
    std::vector<std::string> probe(const std::function<void(std::vector<MemRegion>&)>& named, int64_t now);
    std::vector<std::string> pass(bool rest, const std::function<void(std::vector<MemRegion>&)>& named, int64_t now);

private:
    struct Span {
        uintptr_t a, b;
        size_t at;
    };

    bool on_ = false, deferred_ = false;
    int new_kernel_ = -1;
    int64_t asked_ = -1;
    uint32_t seq_ = 0;
    uintptr_t bias_ = 0;
    std::vector<Span> last_;
    std::vector<uint8_t> last_vec_;
};

class EnterPages {
public:
    explicit EnterPages(std::string file) : file_(std::move(file)) {}
    EnterPages(const EnterPages&) = delete;
    EnterPages& operator=(const EnterPages&) = delete;
    ~EnterPages();
    void ahead();
    void begin();
    void end();
    bool recording() const { return recording_; }
    bool reading() const { return reading_.load(std::memory_order_acquire); }

private:
    friend class FirstPages;
    using Offs = std::map<std::string, std::vector<uint64_t>>;
    struct Map {
        uintptr_t a, b;
        uint64_t off, ino;
        std::string path;
        std::vector<uint8_t> res;
    };
    struct Fill {
        std::string path;
        uint64_t off;
        size_t pages;
    };
    static std::vector<Map> maps();
    static std::string exe_key();
    static Offs fresh(const std::vector<Map>& from, size_t& opened, size_t& dropped);
    static size_t run_text(Offs& offs, const std::string& lead, std::string& out, size_t& runs);
    static void fill(std::vector<Fill> list);

    std::string file_, key_;
    std::vector<Map> start_;
    double start_ms_ = 0;
    bool asked_ = false, unlisted_ = false, recording_ = false;
    std::atomic<bool> reading_{false};
    std::thread th_;
};

class FirstPages {
public:
    enum Kind { Pull, Settings, Music, Volume, kKinds };
    static constexpr long kRoomKb = 3072;
    explicit FirstPages(std::string file) : file_(std::move(file)) {}
    FirstPages(const FirstPages&) = delete;
    FirstPages& operator=(const FirstPages&) = delete;
    ~FirstPages();
    void still(bool on, bool np);
    bool pending() const { return !started_ || (!still_.load() && (left_.load() || records_.load())); }
    void begin(int k, bool np);
    void end(int k, bool opened);
    void give_back();
    bool holds() const { return holds_.load(); }

private:
    using Maps = std::vector<EnterPages::Map>;
    struct Snap {
        Maps maps;
        int64_t at_us;
        bool np;
    };
    struct Part {
        EnterPages::Offs offs;
        int tries = 0;
        bool again = true;
    };
    struct Done {
        int kind;
        long reads;
        bool opened, full;
        std::shared_ptr<const Snap> from;
    };
    static constexpr int kTries = 5, kSnapMs = 15000, kSnapOldMs = 20000;
    static constexpr size_t kStepPages = 8, kMostPages = 1536, kMostHeld = 768, kFewPages = 8;
    static constexpr uint64_t kHoldBytes = 128ull << 20;
    static const char* name(int k);
    void load();
    void save();
    std::vector<EnterPages::Fill> list(size_t& listed) const;
    void work();
    bool ahead();
    size_t hold(const Maps& in, const EnterPages::Fill& f, int& why);
    void let_go();
    bool owed() const { return back_.load() && !held_.empty(); }
    void watch();
    void snap();
    void finish(Done d);
    bool wait();

    std::string file_, key_;
    std::array<Part, kKinds> parts_;
    std::array<std::shared_ptr<const Snap>, kKinds> from_;
    std::shared_ptr<const Snap> snap_;
    std::array<long, kKinds> reads_{};
    std::array<bool, kKinds> want_{};
    std::vector<std::pair<void*, size_t>> held_;
    std::atomic<bool> left_{true}, still_{false}, np_{false}, records_{false}, back_{false}, holds_{false};
    bool started_ = false, stop_ = false, stilled_ = false, slept_ = false;
    std::vector<Done> done_;
    std::mutex mu_;
    MonoCond cv_;
    std::thread th_;
};

}
