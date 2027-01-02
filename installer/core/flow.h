#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "adbkey.h"
#include "backup.h"
#include "clock.h"
#include "gates.h"
#include "journal.h"
#include "log.h"
#include "release.h"
#include "slots.h"
#include "stock.h"
#include "unit.h"
#include "usb.h"

namespace fd {
struct CardLayout;
}

namespace fd::inst {

class Adb;
enum class UnitLock;
class Fastboot;
struct FbReply;
struct FState;
class Mtk;
struct MtkError;
struct A30Source;
struct A30Stage;
enum class A30Put;
class Rkusb;
struct RkError;
struct DxSource;
struct DxStage;
enum class DxPut;

constexpr uint64_t kSpaceMs = 5000, kSpaceSpare = 1ull << 30, kDX160WindowMs = 60000;
constexpr int kBatteryMin = 30;

enum class Ask {
    Erase,
    EraseFirst,
    NoInternal,
    NoParts,
    Unreadable,
    Restore,
    Relock,
    Battery,
    Finish,
    Unit,
    LastUnit,
    OwnSet,
    Again
};

const char* part_set_name(PartSet p);
bool part_set_parse(const std::string& s, PartSet& p);

struct Choices {
    bool internal = true, dx160 = false, m500 = false;
    PartSet parts = PartSet::Small;
    std::string folder;
    uint64_t dx160_all = 0, dx160_small = 0;
};

enum class VersionPick { None, Newest, Older };

enum class DriverRun { None, Runs, Failed };

class Ui {
public:
    virtual ~Ui() = default;
    virtual void gate(Gate g, const std::string& text) = 0;
    virtual void say(const std::string& line) = 0;
    virtual bool ask(Ask a, const std::string& text) = 0;
    virtual bool choose(Choices& c, const std::vector<std::string>& notes) = 0;
    virtual std::string pick(const std::vector<std::string>& players) = 0;
    virtual int version(const std::string& text, const std::vector<std::string>& rows) = 0;
    virtual int unit(const std::string& text, const std::vector<std::string>& rows, int plugged, bool matched) = 0;
    virtual bool cancelled() = 0;
    virtual std::string rerun(bool install) = 0;
    virtual std::string retry(bool install) = 0;
    virtual std::string restore_android() = 0;
    virtual std::string restore_locked() = 0;
    virtual std::string start_over(bool install) = 0;
    virtual std::string other_folder(bool stopped) = 0;
    virtual std::string release_folder() = 0;
    virtual std::string install_funeos() = 0;
    virtual std::string restore_sony(bool again) = 0;
    virtual std::string set_folder() = 0;
    virtual std::string restore_ibasso(bool again) = 0;
    virtual std::string restore_hiby(bool again) = 0;
    virtual void tick() {}
    virtual void gate_off() {}
    virtual void clear_note() {}
    virtual void driver(const UsbDevice&) {}
    virtual DriverRun driver_run() { return DriverRun::None; }
};

enum class Outcome { Done, Stopped, Cancelled, Failed };

const char* outcome_name(Outcome o);

struct FlowResult {
    Outcome outcome = Outcome::Failed;
    std::string code, text, state;
};

using A30Fetch = std::function<std::string(const UptBoard&, const std::string&, A30Release&)>;

struct FlowIo {
    Transport& usb;
    Clock& clock;
    Log& log;
    const AdbKey& key;
    const StockTable& stock;
    Ui& ui;
    const A105Set* a105 = nullptr;
    const A30Release* release_sony[kSonyCount] = {};
    const DX160Release* release_dx160 = nullptr;
    const M500Release* release_m500 = nullptr;
    std::string pick;
    VersionPick version_pick = VersionPick::None;
    bool a105_bad = false;
    std::string data, folder, gpt_file, dev_boot_stock, a105_why, sony_why[kSonyCount], awake_why, version = "dev";
    std::string logs_dir;
    std::function<bool(const std::string&, uint64_t&, std::string*)> free;
    A30Fetch fetch_sony[kSonyCount];
    std::function<std::string(const std::string&, DX160Release&)> fetch_dx160;
    std::function<std::string(M500Release&)> fetch_m500;
    std::function<std::string()> mtk_inf, rk_inf, m500_inf;
    std::function<bool()> rk_bare, m500_bare;
    std::function<void(const std::string&)> release_say;

    bool sony_release() const
    {
        for (const A30Release* r : release_sony)
            if (r)
                return true;
        return false;
    }

    bool sony_fetch_set() const
    {
        for (const A30Fetch& f : fetch_sony)
            if (f)
                return true;
        return false;
    }
};

struct A30Known {
    std::string key, flow, series, folder, release, bad;
    std::vector<std::string> serials;
    int64_t last = 0;
    std::string ran;
    bool cut = false, open = false, no_band = false;
};

std::vector<A30Known> a30_known(const std::string& data);
void a30_status(const std::string& data, UnitStatus& st);

struct DX160Known {
    std::string key, label, serial, bad, release;
    bool cut = false, open = false;
};

std::vector<DX160Known> dx160_known(const std::string& data);
std::string dx160_cut(const std::string& data);
void dx160_records(const std::string& data, UnitStatus& st);

struct SetDrop {
    std::string folder;
    const char* tag = "";
    bool (*form)(const std::string&) = nullptr;
    std::string (*name)(const std::string&) = nullptr;
    bool (*drop)(const std::string&) = nullptr;
    std::vector<std::string> others;
};

struct OwnRun {
    const Release* rel = nullptr;
    const UptBoard* board = nullptr;
    const char* supply = "";
    UnitKind kind = UnitKind::None;
    bool off = false, said = false, sent = false, gone = false, back = false;
    uint64_t at = 0;
    std::string disk, id, boot;
};

struct DxRun {
    DX160Release rel;
    std::vector<uint8_t> logo;
    std::string fw, debuggable, serial, cid, cache, key, expect, layout, why, depart, head, dir, note, wait, inf;
    std::string sys, set_fw, newest, cut;
    const char* words = "";
    uint64_t emmc = 0, bare_at = 0, left_at = 0, boot_at = 0, total = 0, done = 0, said = 0;
    bool on = false, checked = false, props = false, keyed = false, bound = false, root = false, unroot = false;
    bool gone = false, battery = false, android = false, loader = false, offered = false, other = false;
    bool reset = false, staged = false, sys_read = false, older = false, looked = false;
};

constexpr int kM500CutsMax = 5;

struct M5Slots {
    int hiby = -1, live = -1, put = -1;
    bool seen = false, touched = false, ran = false;
};

struct M5Run {
    M500Release rel;
    std::string model, slot, read_fw, inode, wait, inf, init, idle, boot_id;
    uint64_t left_at = 0, boot_at = 0, cut_at = 0, cut_from = 0, seen_at = 0;
    bool on = false, checked = false, props = false, bound = false, battery = false, fune = false;
    bool home = false, wiped = false, staged = false, loader = false;
    int before = -1, runs = -1, cuts = 0;
    uint8_t addr = 0;
};

struct Seen {
    std::string state, why;
    UsbDevice dev;
    UnitKind kind = UnitKind::None;
    int others = 0;
};

class WatchedUsb : public Transport {
public:
    explicit WatchedUsb(Transport& t) : t_(t) {}
    int lost = 0;
    std::vector<UsbDevice> list() override { return t_.list(); }
    UsbError open(const std::string& id) override { return seen(t_.open(id)); }
    UsbError claim(uint8_t iface) override { return seen(t_.claim(iface)); }
    UsbError bulk_out(uint8_t ep, const void* data, size_t n, unsigned timeout_ms) override
    {
        return seen(t_.bulk_out(ep, data, n, timeout_ms));
    }
    UsbError bulk_in(uint8_t ep, void* data, size_t cap, size_t& got, unsigned timeout_ms) override
    {
        return seen(t_.bulk_in(ep, data, cap, got, timeout_ms));
    }
    UsbError control_out(uint8_t type, uint8_t request, uint16_t value, uint16_t index, const void* data, size_t n,
                         unsigned timeout_ms) override
    {
        return seen(t_.control_out(type, request, value, index, data, n, timeout_ms));
    }
    UsbError reset() override { return seen(t_.reset()); }
    void stay_awake() override { t_.stay_awake(); }
    void rest() override { t_.rest(); }
    void close() override { t_.close(); }

private:
    UsbError seen(UsbError e)
    {
        if (e == UsbError::NoDevice)
            lost++;
        return e;
    }

    Transport& t_;
};

std::string seq_words(uint64_t seq);

class Flow {
public:
    explicit Flow(FlowIo& io) : io_(io), usb_(io.usb) { j_.set_log(&io.log); }
    FlowResult install();
    FlowResult restore(const std::string& how);
    FlowResult backup();
    FlowResult a30_check(const std::string& what);
    FlowResult logs();
    const std::string& key() const { return key_; }
    const Journal& journal() const { return j_; }
    bool own_installs() const { return ow_.rel != nullptr; }
    const std::vector<std::string>& reads() const { return reads_; }
    const std::string& folder() const { return folder_; }
    const std::string& chosen() const { return io_.folder; }

private:
    struct Step {
        int kind = 0;
        uint64_t ms = 0;
        FlowResult res;
    };

    struct StockProps {
        std::string model, version, slot, serial, locked, oem, lost;
        bool failed = false;
    };

    struct RecView {
        bool read = false, record = false, writing = false, kept = false, seq_ok = false;
        std::string bcb, kind, state, target, sha, install, why, text, adb, result;
        uint64_t seq = 0;
    };

    struct Readback {
        std::string part, got, want, unread;
        bool upt = false;
    };

    FlowResult run();
    std::vector<UsbDevice> bus_list();
    Seen look();
    Step dispatch(const Seen& s);
    Step wait_state(const Seen& s);
    bool bind(const std::string& key, Step& w);
    bool pin(Step& w);
    bool pending_start(std::string& why);
    bool begin(const Seen& s, const std::string& mode, Step& w);
    void start_flow(const std::string& kind, const std::string& series = "");
    std::string base_folder() const;
    std::string refusal(const std::string& folder, const char* held, const std::string& tag, const std::string& bad);
    void settle();
    bool a105_unit(Step& w);
    bool again_used() const;
    Step unstarted(const Seen& s, const std::string& mode);
    Step fb_later(const Seen& s);
    Step rec_later(Adb& a);
    Step rec_restore(Adb& a);
    bool handed_last() const;
    Step setup_told(Adb& a);
    Step journal_failed();
    void end_cleanup();
    bool lost() const { return usb_.lost != lost_at_; }
    Board flow_board() const;
    std::vector<std::string> offered() const;
    Board run_board() const;
    bool flow_wrote() const { return j_.has("write") || journal_broken(j_); }
    Step reconnect();

    Step again(uint64_t ms = 1000);
    Step bounded_wait(const std::string& name, uint64_t ms, const std::string& words, const std::string& text);
    Step loader_wait(const std::string& text);
    void wait_done(const std::string& name);
    void mode_seen(const std::string& mode);
    Step flow_fail(const std::string& text);
    Step mode_unread(Adb& a, const std::string& mode);
    Step mode_hold(Adb& a, const std::string& mode);
    Step now();
    Step stop(const std::string& code, const std::string& text);
    Step begin_again(const std::string& code, const std::string& text);
    Step fail(const std::string& text);
    Step fail(const std::string& text, const char* code);
    Step fb_fault(Fastboot& fb, const std::string& part = "");
    Step done(const std::string& key, const std::string& text = "");
    Step told(Outcome o, const std::string& code, const std::string& text, const std::string& state);
    Step cancelled();
    void show(Gate g, const std::vector<std::string>& args = {});
    void present(Gate g, const std::string& text);
    void drop(Gate g);
    void opened();
    void wait_line(const std::string& text);
    void note(const std::string& text);
    void version_line(const std::string& version);
    void none_line(const std::string& text);
    bool own_restart() const;
    void nap(uint64_t ms);
    std::string state_name() const;
    std::string rerun_word(bool hand = false) const;
    std::string silent_what() const;

    bool adb_up(const Seen& s, Adb& a, Step& w, bool auth);
    bool adb_ours(Adb& a, const Seen& s, Step& w, std::string* got = nullptr);
    Step session_lost(const Seen& s, bool restore = false);
    Step restore_wait(const UsbDevice& d);
    bool fb_ours(Fastboot& fb, const Seen& s, Step& w);
    Step power_off();
    Step desync(Fastboot& fb, const std::string& what, bool flush);
    Step leave_fastboot(Fastboot& fb);
    bool leave_loader(Fastboot& fb);
    std::string loader_end(Fastboot& fb);
    Step leave_blocked(Fastboot& fb);
    bool gone(const std::string& id, uint64_t ms, UnitKind kind = UnitKind::Fastboot);
    bool m5_left(uint64_t ms);
    bool cut_off(const UsbDevice& d, uint64_t ms);
    bool fb_blocked() const;
    int64_t flash_until() const;
    bool seen_outside(Step& w, Adb* a);
    Step open_failed(UsbError e, const UsbDevice& d, const std::string& step = "the USB open");
    void no_driver(const UsbDevice& d);
    StockProps props(Adb& a);
    Orientation recorded() const;
    bool flash_done() const;
    bool stock_seen(const Orientation& o) const;
    bool after_wipe() const;
    std::string unix_text();
    std::string model() const;
    const StockModel* rows() const;

    Step stock_step(const Seen& s);
    Step preflight(Adb& a, const StockProps& p, const Orientation& run);
    Step card_step(Adb& a, bool funeos);
    std::string card_dir(Adb& a, bool funeos, bool& ready, bool& stuck, std::string& type, bool& exrw);
    static std::string card_names(const Release& r);
    Step card_push(Adb& a, const std::string& dir);
    std::string card_files(Adb& a, const std::string& dir);
    std::string send_files(Adb& a, const std::string* dest, const std::string* src, int n, uint32_t mode, size_t chunk,
                           const std::function<void(uint64_t)>& sent);
    bool sig_missing(Adb& a, const Release& r, const UptBoard& b, const char* seq_file, Step& w);
    static std::string move_files(const std::string* from, const std::string* to, int n);
    std::string check_files(Adb& a, const std::string* path, const uint64_t* size, const std::string* sha, int n,
                            const std::function<void(uint64_t)>& read);
    Step fastboot_step(const Seen& s);
    Step busy_unlock(Fastboot& fb, const Seen& s);
    Step unlock(Fastboot& fb, const Orientation& o);
    Step flash_f(Fastboot& fb, const Orientation& o);
    Step bounce_step(Fastboot& fb, const Orientation& o);
    Step slot_state(const std::string& why);
    bool rearm(Fastboot& fb, const Orientation& o, Step& w);
    bool f_vars(Fastboot& fb, const Orientation& o, FState* got = nullptr);
    std::string misc_sector() const;
    bool write(Fastboot& fb, const std::string& part, const std::string& data, Step& w, bool* refused = nullptr);
    bool allowed(const std::string& part) const;
    std::string sony_logo(const std::string& dir) const;
    bool put_sony_logo(Fastboot& fb, std::string& left, Step& w);
    Step funeos_step(const Seen& s);
    Step past_handoff(Adb& a, const Orientation& o, const std::string& mode);
    void hand(const Orientation& o);
    std::string hand_page() const;
    RecView rec_view(Adb& a);
    std::string misc_words(const RecView& v) const;
    bool rec_busy(const RecView& v) const;
    bool rec_mine(const RecView& v, const Orientation& f) const;
    bool live_split(Adb& a, bool& split, std::string& why);
    Step rec_dispatch(Adb& a, const Orientation& f);
    Step recovery_step(Adb& a, const Orientation& o, const RecView& v);
    Step recovery_run(Adb& a, const Orientation& o);
    std::string save_gpt(Adb& a, std::string& why);
    bool keep_gpt(const std::vector<std::pair<std::string, std::string>>& files, std::string& why);
    bool dump_to(Adb& a, const std::string& cmd, uint64_t bytes, std::string& out);
    std::string loader_line(Adb& a, const StockModel& m, const std::string& part);
    Step parts_step(Adb& a, const Orientation& o, PartSet set);
    Step reinstall(Adb& a, const Orientation& o, bool rec);
    Step rec_card(Adb& a, const Orientation& o);
    int card_volume(Adb& a, const std::string& disk, fd::CardLayout& lay, std::string& why);
    bool rec_unmount(Adb& a, std::string& why);
    bool crash_net(Adb& a, Step& w);
    bool gl_up(Adb& a, Step& w, std::string& off);
    Step to_fastboot(Adb& a);
    UnitLock lock_take(Adb& a, std::string& why);
    bool unit_lock(Adb& a, Step& w);
    bool battery_ok(int pct, const std::string& read, Step& w);
    bool space_gate(uint64_t need, bool& read, std::string& why);
    bool model_check(Adb& a, Step& w, bool rec = false);
    bool parts_present(Fastboot& fb, bool unlocked, Step& w);
    void unit_unlock(Adb& a);
    Step parts_run(Adb& a, const Orientation& o, PartSet set);
    bool pull_gpt(Adb& a, std::string& why);
    Readback readback(Adb& a, const Orientation& o);

    Step a30_step(const Seen& s);
    bool a30_enter(const Seen& s, Mtk& m, Step& w);
    void a30_scan();
    A30Known a30_pick(const std::string& mode, bool finish, std::vector<A30Known>& several) const;
    bool a30_offer();
    bool a30_driver(Step& w);
    FlowResult a30_end(FlowResult r);
    bool dx_driver(Step& w);
    FlowResult dx_end(FlowResult r);
    bool a30_open(const Seen& s, Step& w);
    A30Known a30_select(const Seen& s);
    bool a30_pre(const Seen& s, Step& w);
    bool a30_own(const Seen& s, Step& w);
    bool a30_erase(const char* text, Step& w);
    int a30_battery(const Seen& s, std::string& cid);
    bool a30_level_tie(const std::string& cid, Step& w);
    bool a30_first_set(Step& w);
    Step a30_boot(const Seen& s);
    bool a30_expect(const std::string& cid, Step& w);
    bool a30_name(Mtk& m, const std::string& cid, std::string& key, Step& w);
    bool a30_folder(Step& w);
    Step a30_session(Mtk& m);
    bool a30_guard(Mtk& m, Step& w, bool check = false);
    bool a30_ext4(Mtk& m, uint64_t at, bool& ext, Step& w);
    bool a30_kind(Mtk& m, Step& w);
    bool a30_version(Mtk& m, Step& w);
    bool a30_hashes(Mtk& m, std::string& done, Step& w);
    bool a30_logs(Mtk& m, bool out, std::string& done, Step& w);
    bool a30_log_read(Mtk& m, std::vector<std::pair<std::string, std::string>>& files, std::string& skipped,
                      Step& w);
    bool a30_read(Mtk& m, uint64_t at, uint64_t n, const std::string& what, std::vector<uint8_t>& out, Step& w);
    Step a30_read_failed(const MtkError& e, const std::string& what, const std::string& area,
                         const std::string& dir = "");
    bool a30_save(Mtk& m, const std::string& dir, const std::vector<std::string>& parts, const std::string& list,
                  std::vector<std::pair<std::string, std::string>>& sums, Step& w);
    std::string a30_kept(const std::vector<std::pair<std::string, std::string>>& sums) const;
    bool a30_unit(bool* refused = nullptr);
    void a30_cleanup();
    SetDrop a30_sets() const;
    SetDrop dx_sets() const;
    bool before_mine(const SetDrop& d, const std::string& sub) const;
    void drop_before(const SetDrop& d, const std::string& sub);
    std::string a30_whole(const std::string& series, const std::string& cut, bool no_band);
    bool a30_kept(const std::string& series, const std::string& sha);
    const A30Release* a30_release(const std::string& series) const;
    std::string a30_cut_words(const std::string& version, const std::string& file, bool no_band) const;
    bool a30_no_band_journal() const;
    std::string a30_out();
    std::string a30_other_series(const std::string& read) const;
    bool a30_mode(bool wrote, Step& w);
    bool a30_confirmed(Step& w);
    bool a30_stage(A30Stage& st, const std::string& sub, const std::string& list, Step& w);
    void a30_tick(A30Stage& st, uint64_t n);
    void a30_let_go_off();
    A30Put a30_put(Mtk& m, A30Stage& st, const std::string& step, const std::string& part, const A30Source& src,
                   std::string& why);
    bool a30_layout_same(Mtk& m, Step& w);
    bool a30_misc_clear(Mtk& m, Step& w);
    Step a30_forward(Mtk& m, A30Stage& st, const std::vector<std::string>& todo, bool blank);
    Step a30_back(Mtk& m, A30Stage& st, const std::vector<std::string>& todo, const std::string& cause);
    bool a30_sums(Mtk& m, A30Stage& st, const std::string& part, std::vector<uint64_t> at,
                  std::vector<std::pair<std::string, std::string>>& out, Step& w);
    Step a30_resume(Mtk& m);
    Step a30_restore(Mtk& m);
    std::string a30_state() const;

    Step copy_internal(Adb& a);
    bool walk_internal(Adb& a, Step& w);

    Step dx160_step(const Seen& s);
    Step dx_none(const Seen& s);
    Step dx_boot(const Seen& s);
    Step dx_android(const Seen& s);
    Step dx_funeos(const Seen& s);
    Step dx_loader(const Seen& s);
    Step dx_head_session(const Seen& s);
    Step dx_session(const Seen& s);
    Step dx_enter(Adb& a, bool android);
    Step dx_close(Rkusb& rk, Step w);
    Step dx_rk_fail(Rkusb& rk, const RkError& e, const std::string& what);
    Step dx_work(Rkusb& rk);
    Step dx_resume(Rkusb& rk);
    Step dx_restore(Rkusb& rk);
    Step dx_forward(Rkusb& rk, DxStage& st, const std::vector<std::string>& todo, bool misc, bool blank);
    Step dx_back(Rkusb& rk, DxStage& st, const std::vector<std::string>& todo, const std::string& cause);
    Step dx_exit(Step w);
    Step dx_stop(const std::string& code, const std::string& text);
    bool dx_release(Step& w);
    bool dx_props(Adb& a, const Seen& s, Step& w);
    bool dx_fw_ok(const std::string& fw, Step& w);
    bool dx_reads(Adb& a, Step& w);
    std::string dx_head(Adb& a, bool& refused);
    bool dx_bind(const Seen& s, Step& w);
    bool dx_mode(Step& w);
    bool dx_swap(const std::string& line, Step& w);
    Step dx_cut_stop(const std::string& line);
    bool dx_asks(Adb* a, Step& w);
    bool dx_battery(Adb* a, Step& w);
    bool dx_restore_asks(Step& w);
    void dx_sys(const std::string& fw, const std::string& why);
    bool dx_sys_loader(Rkusb& rk, Step& w);
    bool dx_open(Rkusb& rk, const Seen& s, Step& w);
    bool dx_save(Rkusb& rk, const std::string& dir, const std::vector<std::string>& parts, const std::string& list,
                 std::vector<std::pair<std::string, std::string>>& sums, Step& w);
    bool dx_stage(DxStage& st, Step& w);
    bool dx_keep_recovery(Rkusb& rk, DxStage& st, Step& w);
    std::string dx_rehash(DxStage& st, const std::vector<std::string>& parts) const;
    bool dx_formatted(Rkusb& rk, bool& formatted, Step& w);
    RkError dx_read(Rkusb& rk, uint64_t lba, uint64_t n, std::vector<uint8_t>& out);
    RkError dx_sums(Rkusb& rk, const std::string& part, std::vector<uint64_t> at,
                    std::vector<std::pair<std::string, std::string>>& out);
    DxPut dx_put(Rkusb& rk, const std::string& step, const std::string& part, const DxSource& src, std::string& why);
    void dx_tick(uint64_t n);
    void dx_label(const std::string& key, const std::string& value);
    bool dx_unit(Step& w);
    void dx_cleanup();
    void dx_leave();
    bool dx_offer();
    std::string dx_set_dir(const std::string& key) const;
    bool dx_recovery(std::string& dir, std::vector<uint8_t>& out, std::string& sha) const;
    std::string dx_lacks(const std::string& set, const std::string& dir) const;
    std::string dx_kept(const std::vector<std::pair<std::string, std::string>>& sums) const;
    std::string dx_known() const;
    std::string dx_state() const;

    Step m500_step(const Seen& s);
    Step m5_none(const Seen& s);
    bool m5_before();
    Step m5_android(const Seen& s);
    Step m5_fastboot(const Seen& s);
    Step m5_init(const Seen& s);
    Step m5_funeos(const Seen& s);
    bool m5_late() const;
    Step m5_boot(const Seen& s);
    Step m5_check(const Seen& s, bool over);
    Step m5_enter(Adb& a, const Seen& s);
    Step m5_back(Adb& a, const Seen& s);
    Step m5_push(Adb& a, const Seen& s);
    Step m5_restart(Adb& a, const Seen& s);
    std::string m5_record() const;
    bool m5_armed(Adb& a);
    Step m5_write(Fastboot& fb, int slot);
    Step m5_restore(Fastboot& fb, int slot);
    Step m5_leave(Fastboot& fb, int slot);
    Step m5_fb_fail(Fastboot& fb, const std::string& what, const FbReply& r);
    Step m5_stop(const std::string& code, const std::string& text);
    bool m5_release(Step& w);
    bool m5_props(Adb& a, const Seen& s, Step& w);
    bool m5_ours(Adb& a, const Seen& s, Step& w);
    bool m5_fb_ours(Fastboot& fb, const Seen& s, Step& w);
    bool m5_bind(const Seen& s, Step& w);
    void m5_mode(bool android);
    bool m5_driver(Step& w);
    bool m5_known(Adb& a, const Seen& s, Step& w);
    bool m5_idle(Adb& a, const Seen& s, Step& w);
    void m5_touch(Adb& a);
    std::string m5_reads(Fastboot& fb, const std::string& var);
    bool m5_cut(Fastboot& fb, Step& w);
    bool m5_put_in(int slot) const;
    bool m5_spent(Fastboot& fb, int slot);
    bool m5_whole(Fastboot& fb, int slot);
    bool m5_hiby(Fastboot& fb, int slot);
    int m5_signs(Fastboot& fb, int slot);
    bool m5_home(Fastboot& fb, int slot, const M5Slots& k, bool live, int& to, Step& w);
    bool m5_slots(Fastboot& fb, int slot, int& to, Step& w);
    bool m5_asks(Adb* a, bool android, Step& w);
    bool m5_battery(Adb* a, bool android, Step& w);
    bool m5_restore_asks(Step& w);
    bool m5_fits(Fastboot& fb, const std::vector<std::string>& parts, const std::vector<uint64_t>& sizes, Step& w);
    bool m5_put(Fastboot& fb, const std::string& part, const std::vector<uint8_t>& data, const std::string& sha,
                Step& w);
    bool m5_erase(Fastboot& fb, const std::string& part, Step& w);
    bool m5_clear(Fastboot& fb, const std::string& part, Step& w);
    bool m5_mark(Fastboot& fb, Step& w);
    bool m5_blank(Fastboot& fb, Step& w);
    std::string m5_state() const;

    void own_unread(const char* text);
    enum class Own { Yes, No, Unread, Starting };
    Own own_ready(Adb& a, const Seen& s, const Release& r, const UptBoard& b);
    Step own_ask(Adb& a, const Seen& s, Own own);
    const char* own_words() const;
    Step own_unseen();
    Step own_cut(Adb& a, const Seen& s);
    Step own_turn(const Seen& s);
    Step own_after(const FuneosRead& f, const std::string& boot, bool home, bool over);
    Step own_install(Adb& a, const Seen& s, const std::string& boot);
    Step own_undo(Adb& a);
    Step own_refused(const std::string& why);
    Step own_leave(const std::string& why);
    Step own_arm(Adb& a, const Seen& s, const std::string& boot);
    bool may_go_older(uint64_t on, const Release& r);
    std::string older_stop(const Release& r, uint64_t on);
    void left_mark(Adb& a, uint64_t on);
    bool own_version(const FuneosRead& f, const Release& r, const char* needs, bool card, Step& w);
    bool up_tried() const;
    bool up_armed() const;
    bool up_gave_up() const;
    bool up_open() const;
    bool up_choose(Step& w);
    Step up_step(const Seen& s);
    Step up_stop(const std::string& code, const std::string& text, const std::string& state);
    Step up_unseen();
    Step up_funeos(const Seen& s, bool over);
    Step up_recovery(Adb& a, bool over);
    Step up_push(Adb& a, const Seen& s, const Release& r, const UptBoard& b);
    Step up_arm(Adb& a, const Seen& s, const std::string& boot);
    Step up_restart(Adb& a, const Seen& s, const std::string& boot, const std::string& cmd);

    Step restore_dispatch(const Seen& s);
    Step r1_step(const Seen& s);
    Step r2_step(const Seen& s);
    Step r3_step(const Seen& s);
    Step r2_fastboot(Fastboot& fb, const Orientation& o);
    Step r3_funeos(Adb& a, const Orientation& o);
    Step r3_fastboot(Fastboot& fb, const Orientation& o);
    Step lock_wait(Fastboot& fb, const Seen& s);
    std::string gpt_source(std::string& data);

    FlowIo& io_;
    WatchedUsb usb_;
    const A105Release* rel_ = nullptr;
    A30Release sony_rel_[kSonyCount];
    std::string a30_set_, a30_class_, a30_chip_, a30_from_, a30_conf_why_;
    uint64_t a30_span_ = 0;
    std::vector<uint8_t> a30_head_, a30_conf_;
    std::vector<A30Known> a30_known_;
    A30Known a30_tie_;
    FlowResult a30_done_;
    std::string a30_dir_, a30_after_, a30_inf_, a30_battery_said_;
    bool a30_cuts_ = false, a30_ready_ = false, a30_armed_ = false, a30_mtk_ = false, a30_let_go_ = false;
    bool a30_offered_ = false, a30_staged_ = false, a30_sony_ask_ = false, a30_older_ = false, a30_start_ = false;
    bool a30_ours_ask_ = false;
    bool a30_erase_ = false, a30_fune_ = false;
    uint64_t a30_boot_at_ = 0, a30_access_at_ = 0, a30_driver_at_ = 0;
    UsbError a30_need_ = UsbError::Ok;
    UsbDevice a30_need_dev_;
    DxRun dx_;
    M5Run m5_;
    FuneosRead fune_;
    OwnRun ow_;
    std::string up_kind_ = "reinstall";
    uint64_t up_at_ = 0, own_home_at_ = 0;
    bool again_asked_ = false, up_back_ = false, older_said_ = false, own_read_ = false, own_told_ = false, up_met_ = false;
    std::string own_dev_, own_boot_;
    int own_tries_ = 0, own_asks_ = 0;
    int lost_at_ = 0;
    std::vector<std::string> bus_;
    std::vector<UnitKind> a30_modes_;
    bool bus_download_ = false;
    uint64_t none_since_ = 0;
    Journal j_, pending_;
    std::string want_, kind_, key_, serial_, folder_, run_id_, gate_text_, none_;
    Gate gate_ = Gate::None;
    UnitKind restore_kind_ = UnitKind::None;
    std::string pick_;
    bool others_said_ = false;
    bool bound_ = false, seen_ = false, oem_wait_ = false, end_cleared_ = false, relock_checked_ = false;
    bool screen_asked_ = false, sony_noted_ = false;
    bool r2_refused_ = false, r3_back_ = false, unlock_wait_ = false, other_set_ = false, rec_keys_ = false,
         r2_kicked_ = false;
    std::vector<std::string> reads_;
    std::string noserial_id_, fb_known_, restore_id_;
    uint64_t noserial_at_ = 0;
    std::vector<DeviceFile> walk_;
    bool walked_ = false, hb_moved_ = false;
    std::string hb_, lock_owner_, lock_boot_, loader_boot_, unread_id_, boot_, pid_, net_, relock_boot_;
    uint64_t hb_at_ = 0, progress_at_ = 0, alive_at_ = 0, beat_at_ = 0, polled_at_ = 0, read_at_ = 0;
    int unread_ = 0, unanswered_ = 0, left_blocked_ = 0, boots_ = 0;
    bool oem_trip_ = false;
    uint64_t boot_wait_at_ = 0, loader_at_ = 0, restore_at_ = 0, restart_at_ = 0;
    std::string gl_pid_;
    uint64_t gl_at_ = 0, gl_seen_ = 0;
    bool model_checked_ = false;
    std::vector<std::string> begun_again_;
    std::string wait_name_;
    uint64_t wait_at_ = 0;
};

}
