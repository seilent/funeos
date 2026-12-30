#pragma once
#include <stddef.h>

#ifdef __cplusplus
#include <functional>
#include <utility>

extern "C" {
#endif

void* fd_arena_alloc(size_t n);
int fd_arena_admit(size_t base, size_t more);
size_t fd_arena_left(void);
int fd_jstore_open(void);
unsigned fd_jstore_compactions(void);
size_t fd_jstore_peak(void);
size_t fd_jstore_put(const short* c, unsigned char* o);
void fd_jstore_get(const unsigned char* p, short* c);
void fd_jstore_band(int on, unsigned from, unsigned to);
size_t fd_jstore_load(unsigned* rows, unsigned n);
size_t fd_jstore_room(void);

#ifdef __cplusplus
}

namespace fd {

class Arena {
public:
    static constexpr size_t kAlign = 16;
    static constexpr size_t taken(size_t n) { return (n + kAlign + kAlign - 1) & ~(kAlign - 1); }

    ~Arena();
    bool init(size_t bytes);
    void* alloc(size_t n);
    void* realloc(void* p, size_t n);
    size_t left() const
    {
        size_t end = limit_ < cap_ ? limit_ : cap_;
        return end > used_ ? end - used_ : 0;
    }
    size_t used() const { return used_; }
    size_t peak() const { return peak_; }
    size_t cap() const { return cap_; }
    const void* base() const { return base_; }
    size_t mapped() const { return map_; }
    void set_room(std::function<size_t()> f) { room_ = std::move(f); }
    bool admit(size_t base, size_t more);
    void set_made(std::function<void(size_t)> f) { made_ = std::move(f); }
    void made(size_t n) const
    {
        if (made_)
            made_(n);
    }
    bool admitted() const { return !room_ || want_ <= used_ || room_() >= want_ - used_; }
    bool pressed() const { return limit_ != kNoLimit; }
    bool holds() const
    {
        return pressed() ? !room_ || limit_ <= used_ + kRoomStep || room_() >= limit_ - used_ - kRoomStep : admitted();
    }
    size_t want() const { return want_; }
    void want_more(size_t n) { want_ += want_ ? n : 0; }
    void reset();
    void rewind(size_t to);
    bool shift(size_t from, size_t to);
    void bind();
    static void unbind();
    static Arena* bound();

private:
    static constexpr size_t kNoLimit = ~(size_t)0, kRoomStep = 256 << 10, kRoomSlack = 16 << 10;
    unsigned char* base_ = nullptr;
    size_t cap_ = 0, used_ = 0, peak_ = 0, map_ = 0, want_ = 0, limit_ = kNoLimit;
    std::function<size_t()> room_;
    std::function<void(size_t)> made_;
};

}
#endif
