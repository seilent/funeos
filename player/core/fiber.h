#pragma once
#include <algorithm>
#include <atomic>
#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <new>
#include <sys/mman.h>
#include <utility>

namespace fd {

class Fiber {
public:
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    static constexpr bool kWhole = true;
#else
    static constexpr bool kWhole = false;
#endif
    static constexpr size_t kGuard = 65536, kStack = 262144;

    static inline std::atomic<uintptr_t> side{0};
    static bool on_side(uintptr_t sp)
    {
        uintptr_t s = side.load(std::memory_order_relaxed);
        return s && sp >= s && sp - s < kGuard + kStack;
    }
    static uintptr_t past_guard(uintptr_t sp)
    {
        return on_side(sp) ? std::max(sp, side.load(std::memory_order_relaxed) + kGuard) : sp;
    }

    Fiber() = default;
    Fiber(const Fiber&) = delete;
    Fiber& operator=(const Fiber&) = delete;
    ~Fiber() { drop(); }

    static void prime()
    {
        try {
            throw Dropped{};
        } catch (const Dropped&) {
        }
    }

    void start(std::function<void()> f)
    {
        drop();
        work_ = std::move(f);
        begun_ = dropped_ = false;
        live_ = kWhole;
        if (kWhole)
            return;
        void* p = mmap(nullptr, kGuard + kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            throw std::bad_alloc();
        base_ = (char*)p;
        if (mprotect(base_, kGuard, PROT_NONE) != 0)
            throw std::bad_alloc();
        side.store((uintptr_t)base_, std::memory_order_relaxed);
        live_ = true;
    }

    bool live() const { return live_; }

    [[gnu::noinline]] void resume()
    {
        if (!live_)
            return;
        if (kWhole) {
            std::exchange(work_, nullptr)();
            live_ = false;
            return;
        }
        if (setjmp(out_))
            return;
        if (begun_)
            longjmp(in_, 1);
        begun_ = true;
        s_up = this;
        enter(base_ + kGuard + kStack - kTop);
    }

    [[gnu::noinline]] void yield()
    {
        if (kWhole)
            return;
        if (!setjmp(in_))
            longjmp(out_, 1);
        if (dropped_)
            throw Dropped{};
    }

    void drop()
    {
        if (live_ && begun_) {
            dropped_ = true;
            resume();
        }
        live_ = false;
        work_ = nullptr;
        if (base_) {
            uintptr_t own = (uintptr_t)base_;
            side.compare_exchange_strong(own, 0, std::memory_order_relaxed);
            munmap(base_, kGuard + kStack);
        }
        base_ = nullptr;
    }

    size_t depth() const
    {
        if (!base_)
            return 0;
        const uintptr_t* p = (const uintptr_t*)(base_ + kGuard);
        const uintptr_t* end = (const uintptr_t*)(base_ + kGuard + kStack);
        while (p < end && !*p)
            p++;
        return (size_t)(end - p) * sizeof(uintptr_t);
    }

private:
    struct Dropped {};
    static constexpr size_t kTop = 64;
    static inline Fiber* s_up = nullptr;

    [[noreturn, gnu::noinline]] static void run()
    {
        Fiber* f = s_up;
        try {
            f->work_();
        } catch (const Dropped&) {
        }
        f->work_ = nullptr;
        f->live_ = false;
        longjmp(f->out_, 1);
    }

    [[noreturn, gnu::noinline]] static void enter(void* top)
    {
#if defined(__aarch64__)
        __asm__ volatile("mov sp, %0\n\tmov x30, xzr\n\tbr %1" : : "r"(top), "r"(&Fiber::run) : "x30", "memory");
#elif defined(__mips__)
        __asm__ volatile(".set push\n\t.set noreorder\n\tmove $25, %1\n\tmove $29, %0\n\tmove $31, $0\n\t"
                         "jr $25\n\tnop\n\t.set pop"
                         : : "r"(top), "r"(&Fiber::run) : "$25", "$31", "memory");
#elif defined(__arm__)
        __asm__ volatile("mov sp, %0\n\tmov lr, #0\n\tbx %1" : : "r"(top), "r"(&Fiber::run) : "lr", "memory");
#elif defined(__x86_64__)
        __asm__ volatile("movq %0, %%rsp\n\tpushq $0\n\tjmp *%1" : : "r"(top), "r"(&Fiber::run) : "memory");
#else
#error "Fiber has no stack switch for this processor"
#endif
        __builtin_unreachable();
    }

    std::function<void()> work_;
    jmp_buf in_, out_;
    char* base_ = nullptr;
    bool live_ = false, begun_ = false, dropped_ = false;
};

}
