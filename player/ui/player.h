#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../audio/src/engine.h"
#include "../audio/src/queue.h"
#include "../audio/src/session.h"
#include "../core/fx.h"
#include "../lib/index.h"
#include "tokens.h"

namespace fd {

class Persist;

int volume_percent(int control);
int volume_step(int control, int detents, int pct);

class Player {
public:
    explicit Player(fa::Engine* eng);
    void attach(Persist* persist, const std::string& data_dir, const std::string& root);
    void start_volume(bool headphones);
    bool restore();
    void set_library(std::shared_ptr<const Snapshot> s);

    bool play(const std::vector<uint32_t>& tracks, uint32_t start, bool shuffle = false);
    bool play_source(const std::vector<uint32_t>& tracks, bool shuffle);
    int add(const std::vector<uint32_t>& tracks, bool next);
    void toggle();
    void pause();
    void next();
    void prev();
    void toggle_shuffle();
    void cycle_repeat();
    void step_volume(int detents, int64_t now);
    void set_volume_step(int pct) { step_pct_ = pct; }
    void seek_ms(int64_t ms);
    int64_t duration_ms() const;
    bool output(uint32_t& rate, fa::OutFormat& format) const;

    bool tick(int64_t now);
    void save_now();

    bool empty() const { return q_.empty(); }
    uint32_t slots() const { return q_.count(); }
    uint32_t slot() const { return q_.current_slot(); }
    uint32_t track_at(uint32_t slot) const { return slot < q_.count() ? track_of_row(q_.row_at(slot)) : kNone; }
    uint32_t key_at(uint32_t slot) const { return slot < q_.count() ? q_.key(q_.row_at(slot)) : 0; }
    int slot_of_key(uint32_t key) const;
    uint32_t queue_rev() const { return q_.rev(); }
    void play_at(uint32_t slot);
    bool remove_at(uint32_t slot);
    bool move_at(uint32_t slot, int dir);
    bool play_next_at(uint32_t slot);
    bool playing() const;
    bool shuffle() const { return q_.shuffle(); }
    fa::Repeat repeat() const { return q_.repeat(); }
    int volume() const { return vol_; }
    int percent() const { return volume_percent(vol_); }
    uint32_t track() const;
    uint32_t next_track() const;
    int64_t position_ms() const;
    std::shared_ptr<const Snapshot> library() const { return snap_; }

private:
    uint32_t track_of_row(uint32_t row) const;
    void paths_of(const std::vector<uint32_t>& tracks, std::vector<std::string>& paths, std::vector<uint32_t>& rows) const;
    bool move_one(uint32_t slot, int dir);
    uint32_t resolve(uint32_t row) const;
    uint32_t current_key() const;
    void save_state();
    void save_queue();

    fa::Engine* eng_ = nullptr;
    Persist* persist_ = nullptr;
    std::string dir_, root_;
    fa::PlayQueue q_;
    fa::Session session_;
    std::shared_ptr<const Snapshot> snap_;
    mutable std::vector<uint32_t> rows_;
    fa::Session::Status shown_ = fa::Session::Status::Stopped;
    int vol_ = fa::kSafeVolume;
    int step_pct_ = (int)(tok::volume_stepDefault >> kFxBits);
    uint32_t rate_ = 0, rate_key_ = 0, last_key_ = 0;
    fa::OutFormat out_format_ = fa::OutFormat::S16;
    uint32_t rng_ = 1;
    uint32_t saved_rev_ = 0;
    bool queue_saved_ = false;
    int64_t now_ = 0, last_save_ = 0, vol_changed_ = -1;
    fa::Session::Status last_status_ = fa::Session::Status::Stopped;
};

}
