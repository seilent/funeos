#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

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

}
