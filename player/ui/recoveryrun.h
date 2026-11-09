#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "../sys/boottarget.h"
#include "recoverypage.h"

namespace fd {

class RecoveryRun {
public:
    RecoveryRun(RecoveryPage& page, std::function<std::string(BootTarget)> write, std::string run_dir)
        : page_(page), write_(std::move(write)), run_(std::move(run_dir))
    {
    }
    void act(RecoveryPage::Act a, int64_t now);
    bool finish(int64_t now);
    bool busy() const { return done_ != nullptr; }

private:
    RecoveryPage& page_;
    std::function<std::string(BootTarget)> write_;
    std::string run_;
    const char* done_ = nullptr;
};

}
