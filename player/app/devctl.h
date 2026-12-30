#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../core/event.h"
#include "../core/input.h"
#include "../ui/app.h"
#include "../ui/devtree.h"
#include "ctl.h"

namespace fd {

constexpr size_t kDevRing = 256;
constexpr size_t kDevSlots = 8;
constexpr int64_t kDevReqMs = 1000;
constexpr long kDevWifiMaxS = 43200;
constexpr size_t kDevPathMax = 64;
constexpr int64_t kDevSoundMs = 60000;
constexpr int64_t kDevSoundLookMs = 500;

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
    Rest,
    Hit,
    Scroll,
    Ask,
    Cut,
};

enum class DevLk : uint8_t { None, Tap, Longpress, Swipe, Fling, Key, Knob };

class DevCtl {
public:
    DevCtl(App& app, Input& in, const std::string& run_dir, const std::string& dev_dir);
    ~DevCtl()
    {
        sound_ = false;
        disarm();
    }
    DevCtl(const DevCtl&) = delete;
    DevCtl& operator=(const DevCtl&) = delete;

    std::function<bool()> playing, hold, seams, jack, fixed, blocked;
    std::function<void(bool)> sound;
    std::function<void(int)> limit;
    std::function<int()> volume, period;
    std::function<bool(const std::string&)> radio_play;
    std::function<std::string()> radio_note;
#if FD_NET
    std::function<bool(const char* verb, long above, int64_t now)> update;
    std::function<std::string()> update_note;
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
    void cut(int64_t now, std::vector<Event>& evs);
    void gate(std::vector<Event>& evs, int64_t now);
    bool admit(const Event& e, int64_t now);
    void wadb();
    void blind(int64_t now);
    void hit(bool down, int64_t now, uint32_t frame);

private:
    struct Rec {
        uint32_t seq;
        DevRk kind;
        uint32_t frame;
        int64_t ms;
        int32_t a, b;
        uint64_t key;
        const char* word;
        char id[kDevIdMax];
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
        bool edit = false, qp = false, saver = false, lyrics = false, mv = false, screen = false, hold = false;
        bool playing = false;
        const char* ask = nullptr;
    };
    struct Lease {
        DevLk kind = DevLk::None;
        int fd = -1;
        char id[kDevIdMax] = {}, id2[kDevIdMax] = {};
        char path[kDevPathMax] = {}, tpath[kDevPathMax] = {}, kpath[kDevPathMax] = {};
        uint64_t sig = 0;
        uint64_t vals[kDevSigs] = {};
        int64_t at = 0, until = 0, post = -1;
        uint16_t allow = 0;
        int node = -1, code = -1, slot = -1, count = 1, steps = 0, keyh = -1;
        int tnode = -1, tslot = -1, knode = -1, kcode = -1, downs = 0;
        Ev tap = Ev::Play, ktap = Ev::Play;
        const char* why = nullptr;
        bool hold = false, first = true, down = false, dead = false, pan = false, seen = false, pair = false,
             twice = false, styled = false, sound = false;
    };

    void arm();
    void disarm();
    Seen look() const;
    void put(DevRk kind, int64_t now, int32_t a, int32_t b, uint64_t key, const char* word, const char* id = nullptr);
    void serve(int fd, char* line, int64_t now);
    void lease_ask(int fd, const char* const* w, size_t c, int64_t now);
    bool lease_el(int fd, const char* id, bool press, DevEl& e);
    bool lease_key(int fd, int code, Lease& l, int& node, const std::string*& path);
    void answer(int fd, size_t n, bool keep = false);
    void say(int fd, const char* text, bool keep = false);
    size_t head(char* at, size_t room) const;
    size_t rec_line(const Rec& r, char* at, size_t room, size_t n) const;
    size_t el_line(const DevEl& e, char* at, size_t room, size_t n) const;
    const Rec* find(DevRk kind, uint32_t after) const;
    int behind(uint32_t after) const;
    bool quiet(int64_t now) const { return quiet_until_ >= 0 && now < quiet_until_; }
    bool flagged(const char* name) const;
    int vol_cap() const;
    bool sound_fit() const;
    void drop_lease();
    void sound_on(int64_t now);
    void sound_look(int64_t now);
    void sound_end(const char* why);
    int mine(const char* id, bool scope) const;
    const char* shown(const char* id) const;
    bool has_key() const;
    bool lease_ev(const Event& e) const;
    bool lease_second(const Event& e) const;
    bool foreign_ev(const Event& e) const;
    const char* pair_want() const;
    bool pair_open() const;
    void lease_dead(const char* why);
    void lease_foreign();
    void watch_key(int64_t now, bool& down, bool& pending);
    void refuse(int64_t now, const char* why, const char* id);
    void style_note(int64_t now);
    const char* style_name(char* id) const;
    void lease_file(bool on);
    void ups(const char* path, int code, int slot, int keyh);
    void lease_ups();
    void found_lease();

    App& app_;
    Input& in_;
    std::string dir_, flag_, dev_, lease_path_, helper_;
    CtlServer srv_;
    bool armed_ = false;
    uint32_t epoch_ = 0, seq_ = 0, held_ = 0, told_ = 0;
    std::unique_ptr<Rec[]> ring_;
    std::unique_ptr<char[]> out_;
    std::unique_ptr<DevEl[]> els_;
    Wait waits_[kDevSlots];
    Seen seen_;
    Lease lease_;
    bool rest_said_ = false, cut_touch_ = false, rest_now_ = false, cut_on_ = false, foreign_ = false,
         style_up_ = false;
    uint32_t style_n_ = 0;
    int64_t last_now_ = 0;
    int64_t cut_press_ = -1;
    int cut_fd_ = -1;
    char scroll_scope_[kDevIdMax] = {};
    int64_t scroll_at_ = INT64_MIN;
    uint32_t frame_ = 0;
    int64_t quiet_until_ = -1;
    bool sound_ = false;
    int64_t sound_until_ = 0, sound_seen_ = 0;
    char sound_owner_[64] = {};
};

}
