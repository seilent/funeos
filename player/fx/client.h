#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>

#include "../audio/src/fxport.h"
#include "proto.h"

namespace fd {

constexpr int64_t kFxStartMs = 3000;
constexpr int64_t kFxAnswerMs = 1000;
constexpr uint64_t kFxAs = 32ull << 20;

struct FxPaths {
    std::string exe, root, lib, tables, vinyl, run_dir;
    int id = 0;
};

std::string fx_lib_build(const std::string& path);

class FxClient : public fa::FxPort {
public:
    explicit FxClient(FxPaths p) : p_(std::move(p)) {}
    ~FxClient() override { stop(); }
    FxClient(const FxClient&) = delete;
    FxClient& operator=(const FxClient&) = delete;

    bool start(int nice) override;
    void stop() override;
    bool running() const override { return pid_ > 0; }
    bool has_vinyl() const override { return !p_.vinyl.empty(); }
    int fd() const override { return ctl_; }
    int64_t answer_ms() const override { return ready_ ? kFxAnswerMs : kFxStartMs; }
    bool set(const fa::FxFacts& f) override;
    bool run(uint32_t frames) override;
    fa::FxAnswer take() override;
    void cut() override;
    float* in() override { return area_->in; }
    const float* out() const override { return area_->out; }
    void nice(int n) override;
    const std::string& why() const override { return why_; }

private:
    bool area_open();
    bool tables_read();
    bool vinyl_read(uint32_t type);
    bool ask(FxAsk& a);
    bool fail(const char* step);

    FxPaths p_;
    pid_t pid_ = -1;
    int ctl_ = -1, area_fd_ = -1;
    FxArea* area_ = nullptr;
    uint32_t seq_ = 0, frames_ = 0, vinyl_ = 0;
    FxOp op_ = FxOp::Ready;
    FxAsk set_;
    bool ready_ = false, due_ = false;
    int nice_ = 0;
    std::string why_;
};

}
