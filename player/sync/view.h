#pragma once
#include <algorithm>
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

struct SyncOffer {
    uint32_t gen = 0;
    bool first = false, more = false;
    uint32_t songs = 0, replace = 0, lists = 0, rows = 0, hearts = 0, dislikes = 0, pins = 0, offsets = 0, places = 0;
    uint32_t history = 0, lyrics = 0, photos = 0, chosen = 0, presets = 0, eq = 0, settings = 0;
    uint32_t order_new = 0, offsets_new = 0, places_new = 0, lyrics_new = 0, covers_new = 0, photos_new = 0,
             chosen_new = 0;

    uint32_t removes() const
    {
        return songs + lists + rows + hearts + dislikes + pins + offsets + places + history + lyrics + photos + chosen;
    }
    uint32_t all() const
    {
        return removes() + replace + presets + eq + settings + order_new + offsets_new + places_new +
               lyrics_new + covers_new + photos_new + chosen_new;
    }
};

struct SyncDiffer {
    uint32_t gen = 0, count = 0;
    std::vector<std::string> names;
};

enum class SyncPairEnd : uint8_t { None, Cancelled, Lost, Late, Failed, OtherGroup, Full, Clocks, Refused, Busy, Newer, Older };

struct SyncServe {
    bool on = false, open = false, page = false, visible = false, front = false, grouped = false, to_area = false;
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

constexpr const char *kSyncNotKept = "old state not saved", *kSyncTrashFull = "trash full",
                      *kSyncNoStamp = "no stamp", *kSyncNoCheck = "could not check changes";

struct SyncNot {
    std::string name;
    uint8_t code = 0;
    std::string text;
};

struct SyncMemberView {
    WebKey key{};
    std::string name, board, waits;
    const char* fault = "";
    bool me = false, linked = false, stranger = false, newer = false, older = false, counted = false, told = false;
    int64_t seen = 0;
    SyncPhase phase = SyncPhase::Away;
    SyncClash clash = SyncClash::None;
    SyncTime time;
    SyncCounts mine, theirs;
    uint32_t songs = 0, landed = 0, missed = 0;
    uint64_t lacks = 0;
    std::vector<SyncNot> nots;
    SyncOffer offer;
    SyncDiffer differ;
    SyncSet set;
};

inline const char* sync_fault_words(const SyncMemberView& m)
{
    return m.linked && m.phase == SyncPhase::Failed ? kSyncNoCheck
           : m.fault == std::string(kSyncNoStamp)   ? "changes not saved"
                                                    : "connection failed";
}

inline std::string sync_left_words(const SyncMemberView& m)
{
    auto why = [&m](const char* text) {
        return std::any_of(m.nots.begin(), m.nots.end(), [text](const SyncNot& n) { return n.text == text; });
    };
    std::string s = m.missed ? std::to_string(m.missed) + " not copied" : std::string();
    auto put = [&s](const char* what) { s += (s.empty() ? "" : ", ") + std::string(what); };
    if (m.lacks)
        put("card full");
    if (why(kSyncTrashFull))
        put("trash full");
    if (why(kSyncNotKept))
        put("backup failed");
    return s;
}

struct SyncPairView {
    bool open = false, out = false, pressed = false;
    uint32_t digits = 0;
    uint64_t id = 0;
    std::string name, ip;
    SyncPairEnd end = SyncPairEnd::None;
    SyncTime time;
    uint32_t gen = 0;
};

enum class SyncNo : uint8_t { None, GroupFull, OutsFull, CardsFull, NoStamp, NotSaved, Match };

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
    StartOver,
    Take,
    Keep,
    UseTheirs,
    SendMine,
    Set
};

struct SyncOrder {
    SyncAct act = SyncAct::Serve;
    SyncServe serve;
    SyncMode mode = SyncMode::Fill;
    WebKey key{};
    std::string text;
    uint64_t storage = 0, pair = 0;
    uint32_t digits = 0;
    bool busy = false;
    bool on = false, has_mode = false, has_removes = false;
    std::vector<std::string> outs, backs;
};

class SyncSend {
public:
    virtual ~SyncSend() {}
    virtual void order(SyncOrder c) = 0;
};

}
