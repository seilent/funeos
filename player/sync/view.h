#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "clocks.h"
#include "group.h"

namespace fd {

struct SyncCounts {
    uint32_t add = 0, replace = 0, remove = 0, rename = 0;
    uint32_t lists_remove = 0, marks_remove = 0, marks_replace = 0, fetched_remove = 0, chosen = 0, eq = 0, settings = 0;
    uint32_t differ = 0, ask = 0, confirm = 0, clash = 0, held = 0, no_room = 0, other_add = 0;
    uint64_t bytes = 0;

    uint32_t songs_lost() const { return replace + ask + remove + lists_remove; }
};

enum class SyncPairEnd : uint8_t { None, Cancelled, Lost, Late, Failed, OtherGroup, Full, Clocks, Refused, Busy, Newer };

struct SyncServe {
    bool on = false, open = false, visible = false, front = false, grouped = false, to_area = false;
    std::string ip, dev, name, board;
    uint64_t unit = 0;
    SyncGroupId group{};
};

struct SyncNear {
    std::string ip, name, board;
    uint16_t port = 0;
    WebKey key{};
    bool member = false, visible = false;
    int64_t first = 0, at = 0;
};

enum class SyncPhase : uint8_t { Away, Meeting, Group, Waiting, Summing, Listing, Counted, Taking, Giving, Same, Failed };

struct SyncNot {
    std::string name;
    uint8_t code = 0;
    std::string text;
};

struct SyncMemberView {
    WebKey key{};
    std::string name, board, waits;
    bool me = false, linked = false, stranger = false, newer = false, counted = false, told = false;
    int64_t seen = 0;
    SyncPhase phase = SyncPhase::Away;
    SyncClash clash = SyncClash::None;
    SyncTime time;
    SyncCounts mine, theirs;
    uint32_t songs = 0, landed = 0, missed = 0;
    uint64_t lacks = 0;
    std::vector<SyncNot> nots;
    SyncSet set;
};

struct SyncPairView {
    bool open = false, out = false, pressed = false;
    uint32_t digits = 0;
    uint64_t id = 0;
    std::string name, ip;
    SyncPairEnd end = SyncPairEnd::None;
    SyncTime time;
    uint32_t gen = 0;
};

enum class SyncNo : uint8_t { None, GroupFull, OutsFull, CardsFull, NoStamp };

struct SyncView {
    bool ready = false, serving = false, grouped = false, whole = false, full = false, lost = false, unsaved = false, ahead = false, joined_here = false;
    std::string keys, net, waits;
    WebKey me{};
    SyncMode mode = SyncMode::Fill;
    WebKey primary{};
    SyncSet own;
    std::vector<SyncMemberView> members;
    std::vector<SyncNear> near;
    SyncPairView pair;
    uint32_t joined = 0, mode_gen = 0, no_gen = 0, scans = 0;
    uint64_t card_in = 0;
    SyncTime time;
    SyncNo no = SyncNo::None;
    std::string joined_name, stuck;
};

enum class SyncAct : uint8_t {
    Serve,
    Waits,
    Mode,
    Removes,
    Exclude,
    Lift,
    ClearLifted,
    Card,
    OtherCards,
    Forget,
    Leave,
    Pair,
    Answer,
    Now,
    Remake,
    StartOver
};

struct SyncOrder {
    SyncAct act = SyncAct::Serve;
    SyncServe serve;
    SyncMode mode = SyncMode::Fill;
    WebKey key{};
    std::string text;
    uint64_t storage = 0, pair = 0;
    uint32_t digits = 0;
    bool on = false;
};

class SyncSend {
public:
    virtual ~SyncSend() {}
    virtual void order(SyncOrder c) = 0;
};

}
