#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace fd {

constexpr int64_t kLateWaitMs = 30000;
constexpr int64_t kLatePollMs = 1000;

struct AicRadio {
    bool on = false;
    std::string soc, id, chip;
};

class LateGate {
public:
    ~LateGate() { close(); }
    void start(const std::string& run_dir, bool staged, int64_t wait_ms);
    int fd() const { return fd_; }
    void read();
    void home(int64_t now);
    bool radios(int64_t now);
    bool audio(int64_t now);
    int64_t next_at() const;
    bool late() const { return late_; }
    bool over() const { return radios_ && audio_; }
    bool audio_marked() const { return audio_mark_; }
    AicRadio aic_radio() const;

private:
    enum class Mark { Missing, Waits, Done };
    Mark mark(const char* name) const;
    void check();
    void close();
    bool due(int64_t now, const bool& seen, const char* what);

    std::string dir_;
    bool staged_ = false, late_ = false, audio_mark_ = false, radios_ = false, audio_ = false;
    int64_t home_ = -1, wait_ms_ = 0, poll_at_ = 0;
    int fd_ = -1;
};

class SoundGate {
public:
    ~SoundGate() { close(); }
    void start(const char* dir, std::function<bool()> absent, int64_t now, int64_t wait_ms);
    int fd() const { return fd_; }
    void read();
    bool waits(int64_t now);
    int64_t next_at() const { return fd_ < 0 ? -1 : until_; }

private:
    void close();

    std::function<bool()> absent_;
    int64_t from_ = 0, until_ = 0;
    int fd_ = -1;
};

}
