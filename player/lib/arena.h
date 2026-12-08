#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* fd_arena_alloc(size_t n);
size_t fd_arena_left(void);
int fd_jstore_open(void);
unsigned fd_jstore_compactions(void);
size_t fd_jstore_peak(void);
size_t fd_jstore_put(const short* c, unsigned char* o);
void fd_jstore_get(const unsigned char* p, short* c);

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
    size_t left() const { return cap_ - used_; }
    size_t used() const { return used_; }
    size_t peak() const { return peak_; }
    size_t cap() const { return cap_; }
    const void* base() const { return base_; }
    size_t mapped() const { return map_; }
    void reset();
    void rewind(size_t to);
    bool shift(size_t from, size_t to);
    void bind();
    static void unbind();
    static Arena* bound();

private:
    unsigned char* base_ = nullptr;
    size_t cap_ = 0, used_ = 0, peak_ = 0, map_ = 0;
};

}
#endif
