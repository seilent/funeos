#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* fd_arena_alloc(size_t n);
size_t fd_arena_left(void);

#ifdef __cplusplus
}

namespace fd {

class Arena {
public:
    ~Arena();
    bool init(size_t bytes);
    void* alloc(size_t n);
    void* realloc(void* p, size_t n);
    size_t left() const { return cap_ - used_; }
    size_t used() const { return used_; }
    size_t peak() const { return peak_; }
    size_t cap() const { return cap_; }
    void reset();
    void bind();
    static void unbind();

private:
    unsigned char* base_ = nullptr;
    size_t cap_ = 0, used_ = 0, peak_ = 0, map_ = 0;
};

}
#endif
