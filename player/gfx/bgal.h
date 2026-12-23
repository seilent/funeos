#pragma once

#include <cstddef>
#include <cstdint>

namespace bgal {

struct G2dApi {
    int (*open)(void** handle);
    int (*close)(void* handle);
    int (*make_current)(void* handle, int cap);
    int (*clear)(void* handle, void* area);
    int (*blit)(void* handle, void* src, void* dst);
    int (*blit_ex)(void* handle, void* src_rect, void* src, void* dst_rect, void* dst, int op);
    int (*finish)(void* handle);
    int (*flush)(void* handle);
    int (*alloc)(void* buf);
    int (*free)(void* buf);
    int (*cache_op)(void* buf, int op);
};

bool open_lib(const char* path);

void run_init();

void* board_shim_lookup(const char* name);

void* bionic_shim_lookup(const char* name);

struct BoardLib {
    const char* name;
    void* (*sym)(const char* name);
};

const BoardLib* board_lib();

extern uintptr_t stack_guard;

bool load(const char* gal_path, const char* g2d_path, G2dApi* api);

void* sym(const char* name);

void thread_init();

const char* last_error();

constexpr size_t kLineMax = 4096;

void log_to(void (*put)(const char* line, size_t n));

void set_at(const char* what, uint32_t id);

const char* trace();

bool tls_guard_ok(long* offset = nullptr);

}
