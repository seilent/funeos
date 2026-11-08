#pragma once
#include <cstdint>

namespace fa {

enum class HostStep { Written, Moved, Failed };

struct CtlOps {
    int (*open)(void** ctl, const char* name);
    void (*close)(void* ctl);
    bool (*ext)(void* ctl);
    int (*range)(void* ctl, long* lo, long* hi);
    int (*get)(void* ctl, long* value, bool* on);
    int (*set)(void* ctl, long value);
    int (*fd)(void* ctl);
    int (*events)(void* ctl);
};

class HostVolume {
public:
    HostVolume(const char* name, const CtlOps* ops) : name_(name), ops_(ops) {}
    ~HostVolume() { close(); }
    bool open();
    void close();
    bool ok() const { return ctl_ != nullptr; }
    int fd() const { return ctl_ ? fd_ : -1; }
    bool pump();
    int percent() const { return percent_; }
    bool muted() const { return !on_; }
    bool set_percent(int n);
    HostStep step(int n);
    uint32_t opens() const { return opens_; }
    const char* error() const { return error_; }

private:
    bool read();
    int to_percent(long v) const;

    const char* name_;
    const CtlOps* ops_;
    void* ctl_ = nullptr;
    long lo_ = 0, hi_ = 0, value_ = 0;
    int fd_ = -1;
    bool on_ = true;
    int percent_ = 0;
    uint32_t opens_ = 0;
    const char* error_ = "";
};

}
