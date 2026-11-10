#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

constexpr int64_t kGuardFileMs = 60000;
constexpr int64_t kGuardStartMs = 660000;
constexpr int64_t kCloseExitMs = 3000;
constexpr int64_t kBlankStaleMs = 2000;
constexpr int64_t kPauseOwedMs = 2000;

class KeepMarker {
public:
    void open(const std::string& run_dir, const std::string& boot_id = "/proc/sys/kernel/random/boot_id");
    bool write();
    bool valid() const;
    void remove();
    const std::string& path() const { return path_; }

private:
    std::string boot() const;

    std::string path_, boot_path_;
};

class SwitchGuard {
public:
    ~SwitchGuard();
    void set_file(const std::string& path) { path_ = path; }
    void start(const std::string& target, int64_t now);
    void end();
    bool pending() const { return on_; }
    const std::string& target() const { return target_; }
    int fd() const { return ino_; }
    void read(int64_t now);
    bool expired(int64_t now);
    int64_t next_at() const;
    bool started() const { return step2_ >= 0; }
    uint32_t starts() const { return starts_; }

private:
    void look(int64_t now);

    std::string path_, target_;
    int ino_ = -1;
    bool on_ = false;
    int64_t left_ = 0, from_ = -1, step2_ = -1;
    uint32_t starts_ = 0;
};

std::vector<std::string> leave_argv(const std::string& cmd, const std::string& target);
pid_t leave_spawn(const std::vector<std::string>& argv);

}
