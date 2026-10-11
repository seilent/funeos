#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../audio/src/eq.h"

namespace fd {

class Persist;

constexpr int kEqOutputs = 2;
constexpr int kEqGrid = 61;

struct EqBandI {
    fa::BandType type = fa::BandType::Peak;
    int grid = -1;
    int32_t milli_hz = 1000000;
    int gain10 = 0;
    int q100 = 140;
};

struct EqProfileI {
    int preamp10 = 0;
    EqBandI bands[fa::kEqBands];
    bool operator==(const EqProfileI& o) const;
};

struct EqSource {
    std::string path, name;
    EqProfileI profile;
};

enum class EqField { Type, Freq, Gain, Q };

int32_t eq_grid_milli_hz(int index);
EqProfileI eq_flat();
EqProfileI eq_from(const fa::EqProfile& p);
fa::EqProfile eq_to(const EqProfileI& p);
std::string eq_custom_text(const EqProfileI& p);
bool eq_parse_custom(const std::string& text, EqProfileI& out);
std::string eq_freq_text(int32_t milli_hz);
std::string eq_gain_text(int gain10, bool plus);
std::string eq_q_text(int q100);
std::string eq_type_text(fa::BandType t, bool shortform);
std::string eq_band_text(const EqBandI& b);
std::string eq_source_name(const std::string& path);
std::vector<EqSource> eq_list(const std::string& data_dir, const std::string& root, bool card,
                              const std::atomic<bool>* cancel = nullptr);

class EqStore {
public:
    ~EqStore();
    void attach(Persist* p, const std::string& data_dir, const std::string& root);
    void load(const std::string keys[kEqOutputs]);
    void relist(bool card);
    void hold(bool on);
    bool poll();
    bool listing() const;
    void set_sources(std::vector<EqSource> list);
    const std::string& key(int out) const { return keys_[out]; }
    bool listed(int out) const;
    bool missing(int out) const;
    std::string profile_text(int out) const;
    const EqProfileI* active(int out) const;
    const EqProfileI& shown(int out) const;
    bool cycle_profile(int out, int delta, int64_t now);
    bool step_preamp(int out, int delta, bool coarse, int64_t now);
    bool step_band(int out, int band, EqField f, int delta, bool coarse, int64_t now);
    void restore(int out, const std::string& key, const EqProfileI& custom, int64_t now);
    const EqProfileI& custom(int out) const { return custom_[out]; }
    const std::vector<EqSource>& sources() const { return sources_; }
    uint32_t rev() const { return rev_; }
    bool listed_once() const { return listed_once_; }
    bool tick(int64_t now);
    void flush();
    int64_t due() const;

private:
    const EqSource* source(const std::string& path) const;
    EqProfileI& editable(int out, int64_t now);
    void changed(int out, bool store, int64_t now);
    std::string store_path(int out) const;
    void run();

    Persist* persist_ = nullptr;
    std::string dir_, root_;
    std::string keys_[kEqOutputs] = {"off", "off"};
    EqProfileI custom_[kEqOutputs];
    std::vector<EqSource> sources_;
    bool dirty_[kEqOutputs] = {false, false};
    int64_t changed_[kEqOutputs] = {0, 0};
    uint32_t rev_ = 1;
    bool listed_once_ = false;
    std::thread th_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool want_ = false, quit_ = false, card_ = false, have_ = false, busy_ = false, held_ = false, again_ = false;
    std::atomic<bool> cancel_{false};
    std::vector<EqSource> ready_;
};

}
