#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fa {

enum class Repeat : uint8_t { Off, All, One };

constexpr uint16_t kNoOrigin = 0xFFFF;
constexpr size_t kMaxOrigins = 0xFFFE;

struct Span {
    uint32_t begin_ms = 0, end_ms = 0;
    bool operator==(const Span& o) const { return begin_ms == o.begin_ms && end_ms == o.end_ms; }
};

class PlayQueue {
public:
    explicit PlayQueue(uint32_t seed = 1) : rng_(seed ? seed : 1) {}

    PlayQueue blank() const;
    bool operator==(const PlayQueue& o) const;

    void set(const std::vector<std::string>& paths, int start, bool shuffle, const std::vector<Span>& spans = {},
             const std::string& origin = {});
    void set(std::vector<std::string>&& paths, int start, bool shuffle, const std::vector<Span>& spans = {},
             const std::string& origin = {});
    uint32_t set_blank(uint32_t n, int start, bool shuffle, const std::vector<Span>& spans = {},
                       const std::string& origin = {});
    void fill_row(uint32_t row, std::string&& path, bool ok)
    {
        entries_[row].path = std::move(path);
        if (!ok)
            entries_[row].span = Span{};
    }
    void fill_by_key(uint32_t k0, uint32_t n, std::vector<std::string>& paths, const std::vector<uint8_t>& ok);
    void set_shuffle(bool on);
    void set_repeat(Repeat r) { repeat_ = r; }
    bool set_order(const std::vector<uint32_t>& order);
    uint32_t enqueue(const std::vector<std::string>& paths, const std::vector<Span>& spans = {},
                     const std::string& origin = {});
    uint32_t play_next(const std::vector<std::string>& paths, const std::vector<Span>& spans = {},
                       const std::string& origin = {});
    uint32_t append_block(std::vector<std::string>&& paths, const std::vector<Span>& spans,
                          const std::string& origin = {});
    bool set_origins(const std::vector<std::string>& table, const std::vector<uint16_t>& per_entry);
    bool clear_origin(const std::string& origin);
    bool remove_slot(uint32_t slot);
    bool move_slot(uint32_t slot, int dir);
    bool select_slot(uint32_t slot);
    bool select_key(uint32_t key);

    int next_slot() const;
    int prev_slot() const;
    std::vector<uint32_t> follow(uint32_t slot, uint32_t n) const;
    std::vector<uint32_t> upcoming(uint32_t n) const;

    uint32_t count() const { return uint32_t(entries_.size()); }
    size_t capacity() const { return entries_.capacity(); }
    template <class Add> void mem_regions(const Add& add) const
    {
        add("queue", entries_.data(), entries_.capacity() * sizeof(Entry));
        add("queue.order", order_.data(), order_.capacity() * sizeof(uint32_t));
    }
    bool empty() const { return entries_.empty(); }
    bool shuffle() const { return shuffle_; }
    Repeat repeat() const { return repeat_; }
    uint32_t current_slot() const { return slot_; }
    uint32_t current_row() const { return empty() ? 0 : order_[slot_]; }
    uint32_t row_at(uint32_t slot) const { return order_[slot]; }
    uint32_t slot_of(uint32_t row) const;
    int row_of_key(uint32_t key) const;
    const std::string& path(uint32_t row) const { return entries_[row].path; }
    Span span(uint32_t row) const { return entries_[row].span; }
    void set_span(uint32_t row, Span s)
    {
        entries_[row].span = s;
        rev_++;
    }
    void set_path(uint32_t row, std::string path)
    {
        entries_[row].path = std::move(path);
        entries_[row].key = next_key_++;
        rev_++;
    }
    void move_path(uint32_t row, std::string path)
    {
        entries_[row].path = std::move(path);
        rev_++;
    }
    uint32_t key(uint32_t row) const { return entries_[row].key; }
    uint16_t origin_index(uint32_t row) const { return entries_[row].origin; }
    const std::string& origin(uint32_t row) const;
    const std::vector<std::string>& origins() const { return origins_; }
    const std::vector<uint32_t>& order() const { return order_; }
    uint32_t rev() const { return rev_; }
    void set_rev(uint32_t r) { rev_ = r; }
    uint32_t sets() const { return sets_; }

private:
    struct Entry {
        std::string path;
        uint32_t key;
        Span span;
        uint16_t origin;
    };
    uint32_t random(uint32_t n);
    void identity();
    uint16_t clear_for(size_t n, const std::string& origin);
    void arrange(int start, bool shuffle);
    void shuffle_after(uint32_t first);
    uint16_t intern(const std::string& origin);
    Entry make(std::string path, const std::vector<Span>& spans, size_t i, uint16_t origin)
    {
        return Entry{std::move(path), next_key_++, i < spans.size() ? spans[i] : Span{}, origin};
    }

    std::vector<Entry> entries_;
    std::vector<uint32_t> order_;
    std::vector<std::string> origins_;
    uint32_t slot_ = 0;
    bool shuffle_ = false;
    Repeat repeat_ = Repeat::Off;
    uint32_t rng_;
    uint32_t next_key_ = 1;
    uint32_t rev_ = 0;
    uint32_t sets_ = 0;
};

}
