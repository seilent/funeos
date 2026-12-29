#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "../audio/src/eq.h"
#include "../lib/logseam.h"
#include "tokens.h"

namespace fd {

class ChgLog;
class Persist;
struct LogEntry;
struct Took;
struct PersistMade;

void eq_finds(ChgLog& log, const std::string& data_dir);

constexpr int kEqOutputs = 2;
constexpr int kEqSlots = 2 * kEqOutputs;

inline int eq_correction_slot(int out) { return out + kEqOutputs; }
constexpr int kEqGrid = 61;
constexpr int kEqGainMin10 = (tok::eq_gainMin * 10) >> 16, kEqGainMax10 = (tok::eq_gainMax * 10) >> 16;

struct EqBandI {
    fa::BandType type = fa::BandType::Peak;
    int grid = -1;
    int32_t milli_hz = 1000000;
    int gain10 = 0;
    int q100 = 140;
};

struct EqProfileI {
    int preamp10 = 0;
    EqBandI bands[fa::kEqStageBands];
    int count = fa::kEqStageBands;
    bool auto_preamp = false;
    bool operator==(const EqProfileI& o) const;
};

struct EqSource {
    std::string path, name;
    EqProfileI profile;
};

struct EqGraphicSource {
    std::string path, name;
    int gains[fa::kEqStageBands] = {};
};

enum class EqFile : uint8_t { Parametric, GraphicEq, Graphic };

struct EqImport {
    std::string path, name;
    EqFile kind = EqFile::GraphicEq;
    EqProfileI profile;
    int gains[fa::kEqStageBands] = {};
    bool graphic() const { return kind == EqFile::Graphic; }
};

struct EqFound {
    uint32_t path = 0;
    EqFile kind = EqFile::Parametric;
    std::string name;
};

struct EqRow {
    bool found = false;
    uint32_t at = 0;
    std::string title;
};

struct EqRowSet {
    std::shared_ptr<const std::vector<EqImport>> imports;
    std::shared_ptr<const std::vector<std::string>> paths;
    std::vector<EqFound> found;
    std::vector<EqRow> rows[2], own[2];
};

struct EqBackup {
    std::string name;
    int64_t seq = 0;
};

struct EqBackupRead {
    std::string name;
    bool held = false;
    std::map<std::string, std::string> files;
};

struct EqListing {
    std::vector<EqSource> sources;
    std::vector<EqGraphicSource> graphics;
    uint64_t below = 0;
    std::vector<EqImport> imports;
    bool card = false;
    std::vector<EqBackup> backups;
};

enum class EqField { Type, Freq, Gain, Q };

enum class EqRefusal { None, Busy, Name, Profile, Exists, Full, NotFound, ReadOnly };

struct EqSnap {
    std::string key, preset, origin, gorigin;
    EqProfileI custom;
    bool graphic = false, on = true, follow = false;
    int gains[fa::kEqStageBands] = {};
};

struct EqLevels {
    bool has_preamp = false, has_peak = false;
    int preamp10 = 0, peak10 = 0;
};

struct EqEar {
    std::string key = "off", preset = "off";
    bool graphic = false, on = true;
    EqProfileI custom;
    int gains[fa::kEqStageBands] = {};
};

int32_t eq_grid_milli_hz(int index);
EqProfileI eq_flat();
EqProfileI eq_fresh();
bool eq_same_sound(const EqProfileI& a, const EqProfileI& b);
bool eq_in_range(const EqProfileI& p);
bool eq_graphic_in_range(const int gains[fa::kEqStageBands]);
const char* eq_output_key(int out);
EqProfileI eq_from(const fa::EqProfile& p);
fa::EqProfile eq_to(const EqProfileI& p);
std::string eq_custom_text(const EqProfileI& p);
std::string eq_autoeq_text(const EqProfileI& p);
bool eq_name_ok(const std::string& name);
bool eq_name_less(const std::string& a, const std::string& b);
bool eq_parse_custom(const std::string& text, EqProfileI& out);
std::string eq_freq_text(int32_t milli_hz, int grid);
std::string eq_entry_text(EqField f, int value);
bool eq_parse(EqField f, bool preamp, const std::string& text, int& value);
std::string eq_range_text(EqField f, bool preamp);
bool eq_at_end(EqField f, bool preamp, int value, int dir);
int eq_units(EqField f, bool preamp, int value, int n);
std::string eq_gain_text(int gain10, bool plus);
std::string eq_q_text(int q100);
std::string eq_type_text(fa::BandType t, bool shortform);
std::string eq_band_text(const EqBandI& b);
std::string eq_source_name(const std::string& path);
std::string eq_headset_id(const std::string& addr);
std::string eq_ear_text(const std::vector<std::pair<std::string, EqEar>>& lines);
std::vector<std::pair<std::string, EqEar>> eq_parse_ear(const std::string& text);
std::string eq_import_name(const std::string& path);
EqProfileI eq_graphic(const int gains[fa::kEqStageBands]);
std::string eq_graphic_text(const int gains[fa::kEqStageBands]);
bool eq_parse_graphic(const std::string& text, int out[fa::kEqStageBands]);
std::vector<EqSource> eq_list(const std::string& data_dir, const std::string& root, bool card,
                              const std::atomic<bool>* cancel = nullptr, std::vector<EqImport>* imports = nullptr);
std::vector<EqGraphicSource> eq_list_graphic(const std::string& data_dir, const std::atomic<bool>* cancel = nullptr);
std::vector<EqImport> eq_list_card(const std::string& root, const std::atomic<bool>* cancel = nullptr);
std::vector<EqFound> eq_found(const std::vector<std::string>& paths);
std::vector<EqRow> eq_import_rows(const std::vector<EqImport>& imports, const std::vector<EqFound>& found,
                                  const std::vector<std::string>& paths, bool graphic);
std::string eq_export_base(const std::string& name);
std::pair<std::string, std::string> eq_card_note(int err, bool unfinished);
std::vector<EqBackup> eq_list_backups(const std::string& root, const std::atomic<bool>* cancel = nullptr);
EqBackupRead eq_read_backup(const std::string& root, const std::string& name, const std::atomic<bool>* cancel = nullptr);

class EqStore {
public:
    EqStore();
    ~EqStore();
    void attach(Persist* p, const std::string& data_dir, const std::string& root);
    void set_log(ChgLog* l) { log_ = l; }
    void set_by(LogBy by) { by_ = by; }
    LogBy by() const { return by_; }
    const std::string& data_dir() const { return dir_; }
    void load(const std::string keys[kEqOutputs], const bool graphic[kEqOutputs] = nullptr,
              const std::string presets[kEqOutputs] = nullptr, const bool on[kEqOutputs] = nullptr);
    bool on(int out) const { return on_[out]; }
    bool set_on(int out, bool on, int64_t now);
    void set_headset(const std::string& addr, int64_t now);
    void set_headset_name(const std::string& name) { headset_name_ = name; }
    const std::string& headset_name() const { return headset_name_; }
    void set_cap(int out, uint32_t cap)
    {
        if (cap_[out] != cap)
            rev_++;
        cap_[out] = cap;
    }
    uint32_t cap(int out) const { return cap_[out]; }
    void set_dop(int out, bool on, int trim)
    {
        if (dop_[out] != on || dop_trim_[out] != trim)
            levels_rev_++;
        dop_[out] = on;
        dop_trim_[out] = trim;
    }
    bool dop(int out) const { return dop_[out]; }
    int dop_trim(int out) const { return dop_trim_[out]; }
    void set_peaks(int out, const fa::EqPeaks& set, const fa::EqPeaks& alone);
    EqLevels levels(int out, bool alone = false) const;
    uint32_t levels_rev() const { return levels_rev_; }
    const std::string& headset() const { return headset_; }
    uint32_t target(int out) const { return out == kEqSlots - 1 ? target_ : 0; }
    bool following(int out) const { return out == kEqSlots - 1 && follow_; }
    bool own(int out) const { return out == kEqSlots - 1 && !headset_.empty() && !follow_; }
    void forget_headset(const std::string& addr, int64_t now);
    std::string default_text() const;
    std::string ear_text() const;
    void apply_ear(const std::string& name, const EqEar& e, int64_t now);
    bool ear_profile(const EqEar& e, EqProfileI& out) const;
    EqEar ear_line(const std::string& name) const;
    std::vector<std::pair<std::string, EqEar>> ear_entries() const;
    void relist(bool card);
    void hold(bool on);
    bool held() const { return holding_.load() && ack_.load() == gen_.load(); }
    pid_t tid() const { return tid_.load(); }
    bool poll();
    bool listing() const;
    void set_sources(std::vector<EqSource> list);
    void land(EqListing l);
    void set_found(std::vector<std::string> paths);
    const std::vector<std::string>& found_paths() const { return *rows_->paths; }
    const std::string& key(int out) const { return keys_[out]; }
    bool graphic(int out) const { return graphic_[out]; }
    const std::string& preset(int out) const { return presets_[out]; }
    int gain(int out, int band) const;
    std::string preset_text(int out) const;
    bool preset_missing(int out) const;
    bool device_preset(int out) const;
    std::string preset_path(int out) const;
    bool device(const std::string& path) const;
    bool presets_full(bool graphic) const;
    std::string preset_taken(bool graphic, const std::string& name, const std::string& except) const;
    bool save_preset(int out, int64_t now);
    bool save_preset(int out, const EqProfileI& p, const std::string& name, bool replace, int64_t now,
                     EqRefusal* why = nullptr);
    bool save_graphic(int out, const int gains[fa::kEqStageBands], const std::string& name, bool replace, int64_t now,
                      EqRefusal* why = nullptr);
    bool delete_preset(const std::string& path, int64_t now, EqRefusal* why = nullptr);
    std::string preset_name(const std::string& path) const;
    std::string rename_refusal(const std::string& path, const std::string& name) const;
    bool rename_preset(const std::string& path, const std::string& name, int64_t now, bool replace = false,
                       EqRefusal* why = nullptr);
    bool renaming() const;
    std::vector<std::pair<std::string, std::string>> take_notes();
    void set_card_unfinished(bool on) { unfinished_ = on; }
    const std::vector<EqGraphicSource>& graphics() const { return graphics_; }
    const std::vector<EqImport>& imports() const { return imports_; }
    const std::vector<EqRow>& import_list(bool graphic) const
    {
        return listed_card_ && !found_held_ ? rows_->rows[graphic] : rows_->own[graphic];
    }
    bool importable(bool graphic) const { return !import_list(graphic).empty(); }
    std::string import_path(const EqRow& r) const;
    uint32_t row_builds() const { return row_builds_.load(); }
    pid_t row_tid() const { return row_tid_.load(); }
    void set_rows_hook(std::function<void()> f) { rows_hook_ = std::move(f); }
    bool import(int out, const std::string& path, int64_t now);
    const std::string& importing() const { return fit_path_; }
    std::string import_name(const std::string& base, bool graphic = false) const;
    std::string adopt(bool graphic, const std::string& name, const EqProfileI& p, const int gains[fa::kEqStageBands],
                      const std::string& back, int64_t now);
    std::shared_ptr<Took> take(const LogEntry& e, const std::string& text, int64_t now, bool own, uint64_t seen,
                               std::string& why, bool& held);
    std::string find_equal(bool graphic, const EqProfileI& p, const int gains[fa::kEqStageBands]) const;
    int preset_room(bool graphic) const;
    bool snap_profile(const EqSnap& s, EqProfileI& out) const;
    uint64_t export_preset(int out);
    std::vector<PersistMade> take_exported();
    bool exporting() const { return !exports_.empty(); }
    bool card_key(const std::string& key) const;
    const std::vector<EqBackup>& backups() const { return backups_; }
    bool read_backup(const std::string& name);
    bool take_backup(EqBackupRead& out);
    fa::EqFitOptions& fit_options() { return fit_opts_; }
    const EqProfileI& graphic_profile(int out) const { return graphic_p_[out]; }
    bool listed(int out) const;
    bool missing(int out) const;
    std::string profile_text(int out) const;
    const EqProfileI* active(int out) const;
    const EqProfileI& shown(int out) const;
    std::vector<std::pair<std::string, std::string>> profile_choices(int out = 0) const;
    std::vector<std::pair<std::string, std::string>> preset_choices(int out = 0) const;
    bool set_profile(int out, const std::string& key, int64_t now);
    bool set_preset(int out, const std::string& key, int64_t now);
    bool set_mode(int out, bool graphic, int64_t now);
    bool step_preamp(int out, int delta, bool coarse, int64_t now);
    bool set_preamp(int out, int preamp10, int64_t now);
    bool step_band(int out, int band, EqField f, int delta, bool coarse, int64_t now);
    bool set_band(int out, int band, EqField f, int value, int64_t now);
    bool add_band(int out, int64_t now);
    bool remove_band(int out, int64_t now);
    bool remove_band(int out, int band, int64_t now);
    bool cycle_mode(int out, int64_t now);
    bool step_gain(int out, int band, int delta, bool coarse, int64_t now);
    bool set_gain(int out, int band, int gain10, int64_t now);
    EqSnap snapshot(int out) const;
    bool settle();
    uint32_t graphs() const { return graphs_; }
    void restore(int out, const EqSnap& s, int64_t now);
    const EqProfileI& custom(int out) const { return custom_[out]; }
    const std::vector<EqSource>& sources() const { return sources_; }
    uint32_t rev() const { return rev_; }
    bool listed_once() const { return listed_once_; }
    std::string origin(int out) const;
    bool update_preset(int out, bool graphic, const std::string& path, const std::string& name, int64_t now,
                       EqRefusal* why = nullptr);
    bool reset_custom(int out, int64_t now);
    bool keep_custom(int out, bool graphic, int64_t now);
    bool keep_pair(int out, int64_t now);
    void keep_stamp(int out);
    uint32_t forks(int out) const { return forks_[out]; }
    bool writes_held() const;
    bool tick(int64_t now);
    void flush();
    int64_t due() const;

private:
    struct Pending {
        bool save = false, graphic = false;
        int kept = 0, saver = -1, mode = -1;
        uint64_t seq = 0, wait = 0;
        LogBy by = LogBy::Unit;
        std::string name, from, to, back;
        EqProfileI profile;
        int gains[fa::kEqStageBands] = {};
        std::shared_ptr<const Pending> prior;
        int keep_slot = -1;
        uint32_t keep_fork = 0;
        std::string keep_from, keep_origin, keep_id;
        EqEar keep_ear;
        EqProfileI keep_profile;
        int keep_gains[fa::kEqStageBands] = {};
    };

    struct Stash {
        int out = 0;
        bool graphic = false;
        uint32_t fork = 0;
        std::string from, origin;
        EqProfileI profile;
        int gains[fa::kEqStageBands] = {};
    };

    struct Parked {
        std::string path, keep;
        std::vector<uint8_t> data;
        bool unlink = false, graphic = false, stash = false;
        int out = -1;
        uint64_t seq = 0;
    };

    const EqSource* source(const std::string& path) const;
    const EqGraphicSource* graphic_source(const std::string& path) const;
    bool graphic_dir(const std::string& path) const;
    std::string preset_file(bool graphic, const std::string& name) const;
    std::string next_name(bool graphic) const;
    void store_preset(int out, bool graphic, const std::string& path, const std::string& name, const EqProfileI& p,
                      const int gains[fa::kEqStageBands], int64_t now);
    struct Old {
        std::string path, text;
    };
    struct Curve {
        EqProfileI custom;
        int gains[fa::kEqStageBands] = {};
        std::string origin;
        uint32_t fork = 0;
    };

    bool keep_old(bool graphic, std::string name, const EqProfileI& p, const int gains[fa::kEqStageBands], int64_t now,
                  Old& old);
    void renewed(const std::string& path, int64_t now);
    std::shared_ptr<Took> put_taken(const std::string& path, const std::string& text, const LogEntry& e, bool own,
                                    uint64_t seen, const Old& old, uint64_t& seq);
    std::shared_ptr<Took> drop_taken(const std::string& path, const LogEntry& e, int64_t now, bool own, uint64_t seen,
                                     std::string& why);
    void turn_off(const std::string& path, bool graphic, int64_t now);
    void curve_back(int out, bool graphic, const Curve& was);
    void merge();
    void migrate();
    void touch(int out, int64_t now);
    void unfork(int64_t now);
    void ear_changed(int64_t now);
    EqEar ear_of(int out) const;
    void put_ear(int out, const EqEar& e);
    void save_slot(int out);
    void repath(const std::string& from, const std::string& to, bool graphic);
    void load_ear();
    bool unsaved(int out, bool graphic, const EqProfileI& p, const int gains[fa::kEqStageBands]) const;
    bool keep_curve(int out, bool graphic, const EqProfileI& p, const int gains[fa::kEqStageBands],
                    const std::string& from, const std::string& origin, uint32_t fork, int64_t now);
    void undo_fork(int out, bool graphic, const EqProfileI& p, const int gains[fa::kEqStageBands],
                   const std::string& from, const std::string& origin, int64_t now);
    uint64_t keep_seq(int out, bool graphic) const;
    bool stashed(int out, bool graphic) const;
    bool store_held(int out, bool graphic) const;
    void park(int out, bool graphic, const std::string& path, bool unlink);
    void unpark(const std::string& path);
    bool pick_default(int out, int64_t now);
    EqProfileI* editable(int out, int64_t now);
    void changed(int out, bool store, int64_t now);
    std::string store_path(int out) const;
    std::string graphic_path(int out) const;
    void regraph(int out);
    void run();
    void fit(std::unique_lock<std::mutex>& l);
    void read(std::unique_lock<std::mutex>& l);
    void start_thread();
    void acknowledge();
    void imported(bool read, bool parsed, fa::EqFitEnd end, const fa::EqProfile& p);
    const EqFound* found_entry(const std::string& path) const;
    bool rows(std::unique_lock<std::mutex>& l, std::shared_ptr<const std::vector<EqImport>> imports);

    uint64_t put_file(const std::string& path, std::vector<uint8_t> b) { return put_file(path, std::move(b), by_); }
    uint64_t put_file(const std::string& path, std::vector<uint8_t> b, LogBy by);
    uint64_t drop_file(const std::string& path, const std::string& keep) { return drop_file(path, keep, by_); }
    uint64_t drop_file(const std::string& path, const std::string& keep, LogBy by);
    void log_file(const std::string& path, bool gone, uint64_t size, uint32_t crc, LogBy by);

    Persist* persist_ = nullptr;
    ChgLog* log_ = nullptr;
    std::string dir_, root_;
    std::string keys_[kEqSlots] = {"off", "off", "off", "off"};
    std::string origin_[kEqSlots], gorigin_[kEqSlots];
    EqProfileI custom_[kEqSlots];
    bool graphic_[kEqSlots] = {};
    std::string presets_[kEqSlots] = {"off", "off", "off", "off"};
    int gains_[kEqSlots][fa::kEqStageBands] = {};
    EqProfileI graphic_p_[kEqSlots];
    bool gdirty_[kEqSlots] = {};
    int64_t gchanged_[kEqSlots] = {};
    bool stale_[kEqSlots] = {};
    bool on_[kEqSlots] = {true, true, true, true};
    std::string headset_, headset_name_;
    uint32_t cap_[kEqOutputs] = {};
    bool dop_[kEqOutputs] = {};
    int dop_trim_[kEqOutputs] = {};
    fa::EqPeaks peaks_[kEqOutputs], alone_[kEqOutputs];
    mutable EqLevels last_[kEqOutputs], last_alone_[kEqOutputs];
    uint32_t levels_rev_ = 1;
    uint32_t target_ = 1;
    bool follow_ = false, ear_dirty_ = false;
    int64_t ear_at_ = 0;
    EqEar bt_default_;
    std::map<std::string, EqEar> owns_;
    uint32_t graphs_ = 0;
    std::vector<EqSource> sources_, listed_;
    std::vector<EqGraphicSource> graphics_, glisted_;
    std::vector<EqImport> imports_;
    std::shared_ptr<const EqRowSet> rows_;
    bool listed_card_ = false, found_held_ = false;
    std::atomic<uint32_t> row_builds_{0};
    std::atomic<pid_t> row_tid_{0};
    std::shared_ptr<const std::vector<std::string>> found_want_;
    std::shared_ptr<const std::vector<EqImport>> rows_imports_;
    std::shared_ptr<const EqRowSet> rows_ready_;
    bool rows_want_ = false, rows_busy_ = false, rows_have_ = false;
    std::function<void()> rows_hook_;
    std::vector<EqBackup> backups_;
    EqBackupRead backup_got_, backup_ready_;
    std::string backup_want_;
    bool backup_done_ = false, backup_have_ = false;
    std::string fit_path_, fit_name_, fit_key_;
    int fit_out_ = 0;
    bool fit_graphic_ = false;
    std::map<std::string, Pending> pending_;
    std::vector<std::pair<std::string, std::string>> notes_;
    std::vector<uint64_t> exports_, lost_, later_;
    std::vector<PersistMade> exported_;
    bool full_noted_ = false;
    bool dirty_[kEqSlots] = {};
    LogBy by_ = LogBy::Unit, dirty_by_[kEqSlots] = {}, gdirty_by_[kEqSlots] = {};
    int64_t changed_[kEqSlots] = {};
    uint32_t forks_[kEqSlots] = {};
    std::vector<Stash> stash_;
    std::vector<Parked> parked_;
    std::vector<std::string> kept_now_;
    std::vector<size_t> stash_now_;
    bool flushing_ = false;
    uint32_t rev_ = 1;
    bool listed_once_ = false;
    std::thread th_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool want_ = false, quit_ = false, card_ = false, have_ = false, busy_ = false, held_ = false, again_ = false;
    bool unfinished_ = false;
    std::atomic<bool> cancel_{false}, holding_{false};
    std::atomic<uint32_t> gen_{0}, ack_{0};
    std::atomic<pid_t> tid_{0};
    EqListing ready_;
    std::string fit_want_;
    bool fit_any_ = false, fit_done_ = false, fit_read_ = false, fit_parsed_ = false;
    fa::EqFitEnd fit_end_ = fa::EqFitEnd::Done;
    fa::EqProfile fit_result_;
    fa::EqFitOptions fit_opts_;
};

enum class EqAct : uint8_t { Save, Update, Reset, Delete, Rename, Export };

struct EqPaneRows {
    bool total = false, peak = false, capped = false, has_total = false, has_peak = false, corrects = false;
    int total10 = 0, peak10 = 0;
    std::string total_off, origin;
    std::vector<EqAct> acts;
};

EqPaneRows eq_pane_rows(const EqStore& s, int out);

}
