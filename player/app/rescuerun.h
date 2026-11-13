#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

enum class VerbKind : uint8_t { Read, Write };

std::string last_line(const std::string& s);

struct VerbDone {
    std::string verb;
    VerbKind kind = VerbKind::Read;
    int rc = -1;
    bool known = true, bound = false;
    std::string out;
};

class RescueRun {
public:
    explicit RescueRun(std::string run_dir) : run_(std::move(run_dir)) {}
    ~RescueRun();
    RescueRun(const RescueRun&) = delete;
    RescueRun& operator=(const RescueRun&) = delete;

    bool start(const std::string& verb, const std::vector<std::string>& argv, VerbKind kind, int bound_s, int64_t now,
               std::string& why);
    bool adopt(int64_t now);
    void poll(int64_t now);
    bool take(VerbDone& d);
    void stop();
    bool live() const { return pgid_ > 0; }
    bool writing() const { return live() && kind_ == VerbKind::Write; }
    VerbKind kind() const { return kind_; }
    const std::string& verb() const { return verb_; }
    int64_t started() const { return start_; }
    std::string progress() const;
    int pipe_fd() const { return out_; }
    pid_t pgid() const { return pgid_; }
    std::string record() const { return run_ + "/funeos-rescue.verb"; }
    std::string out_file() const { return run_ + "/funeos-rescue.verb.out"; }

private:
    void drain();
    bool group_live();
    void finish();

    std::string run_, verb_, buf_;
    VerbKind kind_ = VerbKind::Read;
    pid_t pid_ = -1, pgid_ = -1;
    int out_ = -1, status_ = -1, bound_ms_ = 0;
    int64_t start_ = 0, term_at_ = -1;
    bool reaped_ = false, adopted_ = false, cut_ = false, have_ = false;
    VerbDone done_;
};

}
