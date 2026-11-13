#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

constexpr int64_t kWatchQuietMs = 2000;
constexpr int64_t kWatchSlowMs = 60000;
constexpr size_t kWatchSelfMax = 64;
constexpr size_t kWatchPendingMax = 4096;

struct WatchOps {
    int (*init)() = nullptr;
    int (*add)(int fd, const char* path, uint32_t mask) = nullptr;
    int (*rm)(int fd, int wd) = nullptr;
};

class LibWatch {
public:
    explicit LibWatch(const WatchOps* ops = nullptr) : ops_(ops) {}
    ~LibWatch();
    LibWatch(const LibWatch&) = delete;
    LibWatch& operator=(const LibWatch&) = delete;

    bool start(const std::string& root, const std::string& skip, int64_t now);
    void stop();
    int fd() const { return fd_; }
    bool on() const { return on_; }
    void read(int64_t now);
    bool take(std::vector<std::string>& paths, bool& all, int64_t now);
    int64_t next_at() const;
    void wrote(const std::string& path);
    void activation(int64_t now);
    bool lost() const { return lost_; }
    bool out_of_watches() const { return full_up_; }
    size_t watches() const { return dirs_.size(); }
    dev_t root_dev() const { return root_dev_; }

private:
    struct Self {
        std::string path;
        ino_t ino;
        off_t size;
        int64_t mtime_ns;
    };

    bool skipped(const std::string& path) const;
    void watch_tree(const std::string& dir, bool count, int64_t now);
    void unwatch(const std::string& dir);
    bool watched(const std::string& dir) const;
    bool same_root() const;
    void note(const std::string& path, bool born, int64_t now);
    void lose(int64_t now);
    bool self_write(const std::string& path);
    int64_t root_mtime() const;

    const WatchOps* ops_;
    std::string root_, skip_;
    int fd_ = -1, root_wd_ = -1;
    dev_t root_dev_ = 0;
    bool on_ = false;
    std::map<int, std::string> dirs_;
    std::map<std::string, bool> pending_;
    bool all_ = false, lost_ = false, full_up_ = false;
    int64_t last_ = -1, slow_at_ = -1, mtime_ = 0;
    std::mutex mu_;
    std::vector<Self> self_;
};

}
