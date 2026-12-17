#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "../core/event.h"
#include "../ui/app.h"
#include "ctl.h"

namespace fd {

constexpr size_t kDevRing = 256;
constexpr size_t kDevSlots = 8;
constexpr int64_t kDevReqMs = 1000;

enum class DevRk : uint8_t {
    Page,
    Phase,
    Overlay,
    Qp,
    Saver,
    Lyrics,
    Mv,
    Screen,
    Hold,
    Play,
    Pause,
    Key,
#ifdef FD_BOARD_A105
    Step,
#endif
    Rest
};

class DevCtl {
public:
    DevCtl(App& app, const std::string& run_dir, const std::string& dev_dir);
    ~DevCtl() { disarm(); }
    DevCtl(const DevCtl&) = delete;
    DevCtl& operator=(const DevCtl&) = delete;

    std::function<bool()> playing, hold;
#ifdef FD_BOARD_A105
    int step_go = 0;
    void step_rec(int n, int64_t now) { put(DevRk::Step, now, n, 0, 0, nullptr); }
#endif

    bool flag();
    bool armed() const { return armed_; }
    int fd() const { return srv_.fd(); }
    bool owns(int fd) const { return srv_.owns(fd); }
    int accept(int64_t now) { return srv_.accept(now); }
    void read(int fd, int64_t now);
    void expire(int64_t now);
    int64_t next_at() const;
    void key(const Event& e, int64_t now, uint32_t frame);
    void pass(int64_t now, uint32_t frame, bool blind);

private:
    struct Rec {
        uint32_t seq;
        DevRk kind;
        uint32_t frame;
        int64_t ms;
        int32_t a, b;
        uint64_t key;
        const char* word;
    };
    struct Wait {
        int fd = -1;
        DevRk kind = DevRk::Rest;
        uint32_t after = 0;
    };
    struct Seen {
        Phase phase = Phase::Home;
        PageId top = PageId::Hub;
        size_t depth = 0;
        Over over = Over::None;
        bool qp = false, saver = false, lyrics = false, mv = false, screen = false, hold = false, playing = false;
    };

    void arm();
    void disarm();
    Seen look() const;
    void put(DevRk kind, int64_t now, int32_t a, int32_t b, uint64_t key, const char* word);
    void serve(int fd, const char* line, size_t n, int64_t now);
    void answer(int fd, size_t n);
    void say(int fd, const char* text);
    size_t head(char* at, size_t room) const;
    size_t rec_line(const Rec& r, char* at, size_t room, size_t n) const;
    const Rec* find(DevRk kind, uint32_t after) const;
    int behind(uint32_t after) const;
    bool quiet(int64_t now) const { return quiet_until_ >= 0 && now < quiet_until_; }

    App& app_;
    std::string dir_, flag_;
    CtlServer srv_;
    bool armed_ = false;
    uint32_t epoch_ = 0, seq_ = 0;
    std::unique_ptr<Rec[]> ring_;
    std::unique_ptr<char[]> out_;
    Wait waits_[kDevSlots];
    Seen seen_;
    bool rest_said_ = false;
    uint32_t frame_ = 0;
    int64_t quiet_until_ = -1;
};

}
