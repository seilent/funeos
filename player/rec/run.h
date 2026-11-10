#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "exec.h"
#include "state.h"

namespace fd::rec {

constexpr int64_t kChildMs = 10000;

enum class Tool : uint8_t { Abctl, Dd, Flush, Cmp };

struct Step {
    Tool tool = Tool::Abctl;
    std::vector<std::string> argv;
};

std::vector<std::string> abctl_argv(const std::string& abctl, const std::string& misc, const char* verb);
std::vector<Step> input_steps(const std::string& abctl, const std::string& misc, bool refresh);
std::vector<Step> row_steps(Row r, const std::string& abctl, const std::string& misc, const std::string& bb,
                            const std::string& userdata, bool hold, bool unproven);
std::string fail_reason(Tool t, const std::string& err);

enum class JobKind : uint8_t { Show, Input, Row, State, Tool, Unmount };

struct Job {
    JobKind kind = JobKind::Show;
    Row row = Row::PowerOff;
    std::vector<Step> steps;
    size_t at = 0;
};

struct Ended {
    Job job;
    bool ok = false, timeout = false, unstarted = false;
    int rc = 0;
    std::string out, err;
};

class Run {
public:
    Run(Runner& r, std::function<int64_t()> now) : runner_(r), now_(std::move(now)) {}
    void set_build(std::function<std::vector<Step>(Row)> f) { build_ = std::move(f); }
    void set_hold(std::function<bool(const Job&)> f) { hold_ = std::move(f); }
    void drop(JobKind k);
    void push(Job j) { q_.push_back(std::move(j)); }
    bool idle() const { return q_.empty() && !runner_.live(); }
    bool live() const { return runner_.live(); }
    bool queued(JobKind k) const
    {
        return std::any_of(q_.begin(), q_.end(), [k](const Job& j) { return j.kind == k; });
    }
    bool stuck() const { return zombie_ && runner_.live(); }
    bool held() const
    {
        return !q_.empty() && !runner_.live() && hold_ && std::all_of(q_.begin(), q_.end(), hold_);
    }
    void stop();
    int64_t deadline() const { return runner_.live() && !zombie_ ? deadline_ : -1; }
    bool step(Ended& e);

private:
    bool start(Ended& e);

    Runner& runner_;
    std::function<int64_t()> now_;
    std::function<std::vector<Step>(Row)> build_;
    std::function<bool(const Job&)> hold_;
    std::deque<Job> q_;
    bool started_ = false, zombie_ = false;
    int64_t t0_ = 0, deadline_ = 0;
};

}
