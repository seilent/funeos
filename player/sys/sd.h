#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "../board/board.h"
#include "../lib/hold.h"
#include "../lib/util.h"
#include "cardlayout.h"
#include "fat.h"
#include "uevent.h"

namespace fd {

enum class SdState { Mounted, Unmounted, CardOut, Exported, Formatting, Releasing, Mounting };
enum class SdThen { Export, Format, Check, Eject };
enum class FormatFs { Fat32, Exfat };
enum class SdStep { Rmdir, LunWrite, LunClear, Mkdir, Poweroff };
enum class SdNote {
    Busy,
    CardOut,
    CardError,
    EjectFirst,
    ExportFailed,
    Formatted,
    FormatFailed,
    ReadOnly,
    CheckErrors,
    Checked,
    NotChecked,
    Repaired,
    RepairBattery,
    MtpUnavailable,
    FormatUnitFull,
    FormatUnitReadOnly,
    FormatCapped,
    FormatUnfinished,
    StorageWaits,
    Ejected,
    JoinOver,
    ErrorsCheck,
    ErrorsComputer,
    ReadOnlyCheck,
    CardForeign,
    BatteryHot,
    BatteryHeld
};
enum class DevMatch { Same, Different, Unknown };
constexpr int kNotWritten = 0, kWriteSent = 1, kWritten = 2;
enum class RunTrigger { Insert, BootAdopt, BootMount, ExportEnd, FormatEnd, CheckCard, Kept, KnownGood };
enum class RunStep { Mount, Repair, Handover, Index, Scan, Scanning, KnownGood };
enum class CardStep { Index, Scan, Scanning, Done };

struct SdRun {
    uint32_t id = 0;
    bool live = false, known = false, stalled = false;
    RunTrigger trigger = RunTrigger::Insert;
    RunStep step = RunStep::Mount;
    std::string phase;
    uint32_t k = 0, n = 0;
    uint64_t done = 0, total = 0;
    int64_t start = 0;
};

const char* sd_state_name(SdState s);
const char* sd_step_name(SdStep s);
const char* sd_then_name(SdThen t);
const char* run_step_name(RunStep s);

struct SdPaths {
    std::string root, present, block, mounts, filesystems, proc, mnt, dev, lun, marker;
    std::string check_marker, check_out, check_seen, record, release, fail, holders, proven, stray;
    std::string fix_marker, fix_out, fix_prog, fix_want, card_rw, fix_fold, fix_log, fix_pend, fix_cut, fix_side;
    std::string card_cid, run_off, writer, menu, fmt_pend, fmt_out, uevent_seq, mdev_seq;
    std::string mnt_name = board::kMount;
    static SdPaths at(const std::string& root, const std::string& run_dir, const std::string& data_dir);
};

struct MountLine {
    std::string src, dst, type, opts;
};

struct MountOpts {
    unsigned long flags = 0;
    std::string data;
};

bool find_mount(const std::string& text, const std::string& dst, MountLine* out);
MountOpts mount_opts(const std::string& opts);
bool mount_masked(const std::string& opts);
std::string names_key(const MountLine& m);
const char* exfat_tree_why(const std::string& opts, bool* utf8);
bool exfat_any_hash(const std::string& version);
bool exfat_tree_covered(const std::string& opts, const std::string& version);
uint8_t part_type(const uint8_t* s, unsigned num, uint64_t start, uint64_t size, const FatVolume& v, bool wide);
unsigned format_spc(uint64_t sectors);

class SysOps {
public:
    virtual ~SysOps() {}
    virtual int mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
                      const std::string& data) = 0;
    virtual int umount(const std::string& dst) = 0;
    virtual int detach(const std::string& dst) = 0;
    virtual int claim(const std::string& path, int* fd) = 0;
    virtual int claim_rw(const std::string& path, int* fd) = 0;
    virtual void drop(int fd) = 0;
    virtual int read_at(int fd, uint64_t off, void* buf, size_t n) = 0;
    virtual int write_sector(int fd, uint64_t off, const uint8_t* was, const uint8_t* want, uint8_t* got,
                             int* wrote) = 0;
    virtual int rereadpt(const std::string& disk) = 0;
    virtual int mknod(const std::string& path, unsigned major, unsigned minor) = 0;
    virtual int rdev(const std::string& path, unsigned* major, unsigned* minor) = 0;
    virtual int put(const std::string& path, const std::string& data) = 0;
    virtual int insmod(const std::string& path, const std::string& args) = 0;
    virtual int rmmod(const char* module) = 0;
    virtual int mkdir(const std::string& path) = 0;
    virtual int rmdir(const std::string& path) = 0;
    virtual int symlink(const std::string& target, const std::string& path) = 0;
    virtual int unlink(const std::string& path) = 0;
    virtual void sync() = 0;
    virtual void syncfs(const std::string& path) = 0;
    virtual int flush(const std::string& part) = 0;
    virtual pid_t spawn(const std::vector<std::string>& argv, int keep, bool oom = false, bool idle = false) = 0;
    virtual bool reap(pid_t pid, int* code) = 0;
    virtual void stop(pid_t pid) = 0;
    virtual void term(pid_t pid) = 0;
    virtual void kill_uid(int uid) { (void)uid; }
    virtual void kill_group(pid_t pid) { (void)pid; }
    virtual int open_ro(const std::string& path, int* fd) = 0;
    virtual int remount(const std::string& dst, unsigned long flags, const std::string& data) = 0;
    virtual int volume(const std::string& part, FatVolume* v) = 0;
    virtual int backup_volume(const std::string& part, FatVolume* v) = 0;
    virtual void volume_rearm() = 0;
    virtual int64_t now_ms() = 0;
};

class RealOps : public SysOps {
public:
    int mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
              const std::string& data) override;
    int umount(const std::string& dst) override;
    int detach(const std::string& dst) override;
    int claim(const std::string& path, int* fd) override;
    int claim_rw(const std::string& path, int* fd) override;
    void drop(int fd) override;
    int read_at(int fd, uint64_t off, void* buf, size_t n) override;
    int write_sector(int fd, uint64_t off, const uint8_t* was, const uint8_t* want, uint8_t* got, int* wrote) override;
    int rereadpt(const std::string& disk) override;
    int mknod(const std::string& path, unsigned major, unsigned minor) override;
    int rdev(const std::string& path, unsigned* major, unsigned* minor) override;
    int put(const std::string& path, const std::string& data) override;
    int insmod(const std::string& path, const std::string& args) override;
    int rmmod(const char* module) override;
    int mkdir(const std::string& path) override;
    int rmdir(const std::string& path) override;
    int symlink(const std::string& target, const std::string& path) override;
    int unlink(const std::string& path) override;
    void sync() override;
    void syncfs(const std::string& path) override;
    int flush(const std::string& part) override;
    pid_t spawn(const std::vector<std::string>& argv, int keep, bool oom, bool idle) override;
    bool reap(pid_t pid, int* code) override;
    void stop(pid_t pid) override;
    void term(pid_t pid) override;
    void kill_uid(int uid) override;
    void kill_group(pid_t pid) override;
    int open_ro(const std::string& path, int* fd) override;
    int remount(const std::string& dst, unsigned long flags, const std::string& data) override;
    int volume(const std::string& part, FatVolume* v) override;
    int backup_volume(const std::string& part, FatVolume* v) override;
    void volume_rearm() override;
    int64_t now_ms() override;

private:
    std::atomic<uint32_t> vol_fail_{0};
};

struct SdJob {
    const char* name = "";
    std::function<void(SysOps&, SdJob&)> run;
    std::vector<int> rc;
    std::vector<bool> ok;
    FatVolume vol, vol2;
    CardLayout lay;
    std::string text, cid;
    int fd = -1;
    int part_err = 0;
    int64_t seq = -1;
    uint8_t part_was = 0, part_to = 0, part_got = 0;
    unsigned part_n = 0;
    int gpt_step = -1;
    const char* part_why = "";
    int part_wrote = kNotWritten;
    bool part_old = false, part_logical = false;
    bool failed = false, rec = false, cover = false;
    std::atomic<bool> done{false};
};

class SdIo {
public:
    enum class Mode { Thread, Inline, Parked };
    using Spawn = std::function<std::thread(std::function<void()>)>;
    explicit SdIo(SysOps& ops, std::string fail = "", Spawn spawn = nullptr);
    ~SdIo();
    SdIo(const SdIo&) = delete;
    SdIo& operator=(const SdIo&) = delete;
    bool ok() const { return ok_; }
    const std::string& error() const { return err_; }
    void set_mode(Mode m) { mode_ = m; }
    Mode mode() const { return mode_; }
    void start(const std::shared_ptr<SdJob>& j);
    bool busy() const { return job_ != nullptr; }
    bool running() const { return job_ && !job_->done.load(); }
    std::shared_ptr<SdJob> take();
    const char* name() const { return job_ ? job_->name : ""; }
    bool unpark();
    bool parked() const { return parked_; }
    pid_t worker_tid() const { return w_ ? w_->tid.load() : 0; }
    std::shared_ptr<SdJob> job() const { return job_; }
    void set_hold(std::function<void()> f);

private:
    struct Worker {
        std::mutex mu;
        std::condition_variable cv;
        std::shared_ptr<SdJob> slot;
        bool running = false, quit = false;
        SysOps* ops = nullptr;
        std::function<void()> hold;
        std::atomic<pid_t> tid{0};
    };
    static void loop(const std::shared_ptr<Worker>& w);

    SysOps* ops_;
    std::string fail_, err_;
    Mode mode_ = Mode::Thread;
    std::shared_ptr<SdJob> job_;
    bool parked_ = false, ok_ = true;
    std::shared_ptr<Worker> w_;
    std::thread th_;
};

struct SdTask {
    std::string name;
    pid_t tid = 0;
};

class SdHooks {
public:
    virtual ~SdHooks() {}
    virtual void hold(HoldKind k) = 0;
    virtual bool held() = 0;
    virtual std::vector<SdTask> unheld() = 0;
    virtual void resume(bool left) = 0;
    virtual void rescan() = 0;
    virtual void drain() = 0;
    virtual void step(SdStep s) = 0;
    virtual void note(SdNote n) = 0;
    virtual void append(AppendKind a) = 0;
    virtual void card_writable(bool on) { (void)on; }
    virtual void raw_ok(bool ok) { (void)ok; }
    virtual bool power_ok() { return true; }
    virtual void card_ident(const FatVolume* v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
    virtual void card_mounted(const std::string& names) { (void)names; }
    virtual void card_masked(bool on) { (void)on; }
    virtual void card_formatted(const FatVolume& v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
    virtual void format_end(bool spawned, bool ok)
    {
        (void)spawned;
        (void)ok;
    }
    virtual void card_made(const FatVolume& v, const std::string& cid)
    {
        (void)v;
        (void)cid;
    }
    virtual void card_out() {}
    virtual void card_formatting() {}
    virtual void card_error() {}
};

class SdMachine {
public:
    SdMachine(const SdPaths& p, SysOps& ops, SdHooks& hooks, SdIo::Spawn spawn = nullptr);
    SdState state() const { return state_; }
    bool loose() const { return loose_; }
    const SdPaths& paths() const { return p_; }
    SdIo& io() { return io_; }
    void set_clock(std::function<int64_t()> c) { clock_ = std::move(c); }
    void reconcile();
    void settle();
    bool mount();
    bool export_card();
    bool eject_card();
    bool remount_card();
    bool held_out() const { return out_; }
    const std::string& check_named() const { return named_; }
    bool unmounted_export() const;
    bool unexport(bool remount, bool quiet);
    bool clearing() const { return clearing_; }
    bool take_eject()
    {
        bool e = ejected_;
        ejected_ = false;
        return e;
    }
    bool clear_refused() const { return clear_refused_; }
    void check();
    void poll();
    bool pending() const { return state_ == SdState::Releasing || state_ == SdState::Mounting || io_.busy(); }
    void uevent(const Uevent& e);
    void retry();
    int format(FormatFs fs);
    void child();
    bool formattable() const;
    bool format_too_large() const;
    bool format_too_small() const;
    bool format_capped() const;
    FormatFs card_fs() const;
    bool checking() const { return check_ > 0 || !due_.empty(); }
    bool checkable() const { return formattable() && !checking() && foreign_.empty(); }
    bool returning() const { return back_due_ != 0; }
    bool card_ro_check() const;
    bool errors_held() const;
    int check_card();
    void stop_check();
    void cancel();
    void abort();
    void power_release(int64_t bound_ms, bool repair = false, bool recovery = false);
    bool repairing() const { return fix_ > 0; }
    bool card_repairing() const { return fix_card_ && state_ == SdState::Mounting && mstep_ == Mstep::Repair; }
    std::string card_id() const;
    std::function<std::string()> card_cid() const;
    void park() { parked_ = true; }
    std::string disk() const;
    bool present(const std::string& disk) const;
    bool lun_empty(std::string* value = nullptr) const;
    bool mounted(MountLine* m = nullptr) const;
    bool take_mount(MountLine* m);
    bool busy() const;
    bool releasing() const;
    SdThen releasing_then() const { return then_; }
    uint32_t mounts() const { return mounts_; }
    const SdRun& run() const { return run_; }
    bool card_run() const { return run_.live; }
    bool run_busy() const { return run_.live && !run_.stalled; }
    void card_step(uint32_t id, CardStep s);
    void card_live(uint32_t id);
    void keep_begin();
    void keep_end(const char* why);
    bool keeping() const { return keep_; }
    bool card_unfinished() const { return held_; }
    bool recovery_card() const { return rec_; }
    const std::string& foreign() const { return foreign_; }
    bool reads_exfat() const;
    bool format_whole() const { return board::kRecoveryCard && cover_; }

private:
    enum class Phase { Hold, Flush, Tail, Lun };
    enum class Mstep { Wait, Probe, Seq, Node, Volume, Repair, Mount, Tail, Drop, Pend };
    enum class Adopt { None, Boot, Check, Kept };

    bool observe();
    void observe_mount(const MountLine& m, bool boot);
    void set(SdState s);
    int dir_kind() const;
    void tidy();
    bool free_point();
    void pull();
    void lost();
    void io(const char* name, std::function<void(SysOps&, SdJob&)> run, std::function<void(SdJob&)> after);
    void io_done();
    void abandon();
    void stray_lun();
    int64_t now() const { return clock_(); }
    bool begin_release(SdThen t);
    void advance_release();
    void release_timeout();
    void flush_done(SdJob& j);
    void release_tail();
    void release_mark(SdThen t);
    void lun_begin();
    void lun_done(SdJob& j, const std::string& v);
    int format_tail();
    int format_table(const std::string& d, const std::string& cid, uint64_t bound, bool ex);
    void table_done(SdJob& j, const std::string& d, uint64_t start);
    void back_mounted();
    void then_note();
    void begin_mount(Adopt a = Adopt::None, RunTrigger t = RunTrigger::Insert);
    RunTrigger then_trigger() const;
    void run_begin(RunTrigger t);
    void run_step(RunStep s);
    void run_end(const char* why);
    void run_tick();
    void run_progress();
    void advance_mount();
    void mount_prepare();
    void probe_done(SdJob& j);
    void seq_poll();
    void node_ready();
    void disk_target();
    void volume_done(SdJob& j);
    void mount_now(bool need, bool ro_only);
    void mount_done(SdJob& j, const std::vector<std::pair<std::string, MountOpts>>& tries, bool need, bool ro_only,
                    bool wp);
    int repair_wanted(SdJob& j);
    bool repair_due(const FatVolume& v) const;
    void read_volume();
    void repair_claimed(SdJob& j);
    void repair_poll();
    void stop_where(const std::string& pd, std::string* on) const;
    void repair_end();
    int fold(const std::string& res, const FatVolume& v, bool* ro_only, bool* need, bool* card = nullptr);
    void stop_fix(bool ask = false);
    void kill_fatck(pid_t pid);
    void fold_launcher();
    void fold_cut();
    void lend();
    bool hw_ro() const;
    bool adopt_fix();
    bool pend_has(const FatVolume& v) const;
    void pend_drop();
    bool fix_child(pid_t pid, std::string* cmd = nullptr) const;
    void adopt_done(SdJob& j, bool rw, bool mode, bool wp);
    void format_note(bool ok);
    void format_over(bool ok);
    void finish_mount();
    bool ident_same(const SdJob& j) const;
    void landed(SdJob& j);
    void mount_exit(SdState s);
    bool reader_in_d();
    void dead_retry(bool present);
    bool ours(const MountLine& m) const;
    void refuse(const MountLine& m);
    void held_state(const std::string& line, const std::string& what);
    bool holding(const MountLine* m, bool present);
    bool node_mounted() const;
    void drop_mount(const MountLine& m);
    void made_umount();
    void dropped(int e, const std::string& key, bool drop);
    std::string holders(std::vector<std::string>* links = nullptr) const;
    bool under_mnt(const std::string& l) const;
    bool self_maps() const;
    bool made_held() const;
    std::string vol_node() const;
    bool part_node(const std::string& disk, const std::string& node, unsigned* maj, unsigned* min) const;
    bool mount_dev(unsigned* maj, unsigned* min) const;
    DevMatch dev_match(const std::string& disk, const std::string& node) const;
    bool is_child_as(pid_t pid, const char* bin, const std::string& want, const std::string& part) const;
    bool is_child(pid_t pid, const char* bin, const std::string& part) const;
    pid_t find_child(const char* bin, const std::string& part) const;
    bool is_mkfs(pid_t pid, const std::string& part) const
    {
        return is_child(pid, board::kMkfs, part) || (*board::kMkfsExfat && is_child(pid, board::kMkfsExfat, part));
    }
    bool wants_check(const std::string& disk, int vol_rc, const FatVolume& v);
    bool start_check(const std::string& part);
    bool spawn_check(const std::string& part);
    void due_run();
    void reap_checks();
    void check_end(char stopped = 0);
    void remount_rw(std::function<void(bool)> after);
    void turned_ro(const MountLine& m);
    bool known_single() const;
    void mode_ro();
    void menu_over();
    bool unclose();
    bool unclose_all() const;
    void opened();
    std::string rw_line(std::string* cid) const;
    bool rw_marked() const;
    void rw_mark();
    void writable(bool on);
    bool appendable(const std::string& line) const;
    AppendKind adopt_kind(const SdJob& j) const;
    void append(AppendKind a);
    void hold(HoldKind k);
    void record(const std::string& rest);
    void rec(const FatVolume& v, const std::function<void(FatRecord&)>& edit);
    void count_fail(const FatVolume& v);
    std::string record_line() const;
    int seen(const std::string& what) const;
    void see(const std::string& what);
    void check_note(SdNote n, bool always);
    void artfix_end();
    bool orphan();
    void formatted(int code);
    bool capped(const std::string& cid, std::string* held) const;
    void capped_note(const std::string& held);
    int fmt_write(const std::string& cid, const std::string& start);
    void fmt_drop(const std::string& cid);
    bool fmt_gate(SdJob& j);
    void pend_begin(const SdJob& j, const FatFmtLine& l);
    void pend_poll();
    void pend_end(bool pass, bool seen, const std::string& why);
    void stop_pend();
    void held_end(const std::string& why);

    SdPaths p_;
    SysOps& ops_;
    SdHooks& hooks_;
    SdIo io_;
    std::function<int64_t()> clock_;
    std::function<void(SdJob&)> after_;
    std::deque<std::pair<std::shared_ptr<SdJob>, std::function<void(SdJob&)>>> waiting_;
    int64_t io_at_ = 0;
    bool io_late_ = false, io_failed_ = false;
    SdState state_ = SdState::CardOut;
    std::string disk_, last_disk_, dir_key_;
    MountLine cap_;
    bool have_cap_ = false, parked_ = false, kick_ = false, last_present_ = false, mount_failed_ = false;
    bool seen_ = false;
    MountLine seen_mount_;
    bool busy_logged_ = false, ro_noted_ = false, ro_by_check_ = false, forced_ = false, check_own_ = false;
    bool loose_ = false;
    std::string closed_was_;
    bool have_vol_ = false, left_ = true, clearing_ = false, clear_refused_ = false, detaching_ = false;
    bool ejected_ = false;
    bool detached_present_ = false, held_logged_ = false;
    std::string refused_, made_, named_;
    std::vector<std::string> made_links_;
    bool reused_ = false, reuse_wait_ = false, noted_ = false, made_drop_ = false, made_try_ = false;
    bool busy_noted_ = false;
    FatVolume vol_;
    pid_t mkfs_ = 0, orphan_ = 0, check_ = 0;
    std::string due_;
    int64_t check_until_ = 0;
    bool restart_check_ = false, settled_ = false;
    AppendKind mount_kind_ = AppendKind::Restart;
    std::vector<pid_t> stopped_;
    SdThen then_ = SdThen::Export;
    Phase phase_ = Phase::Hold;
    int64_t deadline_ = 0;
    bool ui_end_ = false, cancel_ = false;
    Mstep mstep_ = Mstep::Wait;
    Adopt adopt_ = Adopt::None;
    pid_t boot_run_ = 0;
    int64_t mount_at_ = 0, d_at_ = 0, node_at_ = 0, seq_ = 0, seq_at_ = 0;
    bool seq_missing_logged_ = false;
    bool d_logged_ = false, d_wait_ = false, mount_logged_ = false, label_ok_ = false, boot_end_ = false;
    int part_tries_ = 0;
    int fmt_note_ = -1;
    bool fmt_type_ = false, fmt_wide_ = false, fmt_live_ = false, fmt_spawned_ = false, fmt_table_ = false;
    bool fmt_disk_ = false, fmt_whole_ = false, fmt_ident_ = false;
    std::string fmt_cid_;
    FormatFs fmt_fs_ = FormatFs::Fat32;
    std::string part_, mount_type_;
    std::string foreign_;
    bool rec_ = false, cover_ = false;
    FatVolume ident_;
    std::string ident_cid_;
    bool ident_on_ = false, ident_quiet_ = false, absent_ = false;
    uint32_t mounts_ = 0;
    pid_t fix_ = 0;
    bool fix_own_ = false, fix_card_ = false, fix_need_ = false, fix_adopted_ = false, pend_tried_ = false;
    bool fix_prog_ = false, fix_killed_ = false, fix_counted_ = false, ioend_pending_ = false, fix_launcher_ = false;
    pid_t ioend_check_ = 0;
    FatVolume ioend_vol_;
    bool reread_ = false, reread_need_ = false, reread_ro_ = false, rerun_ = false, artfix_ = false;
    int64_t fix_until_ = 0, fix_ms_ = 0;
    FatVolume fix_vol_;
    SdRun run_;
    bool keep_ = false, out_ = false;
    pid_t pend_ = 0;
    int64_t pend_until_ = 0;
    FatFmtLine pend_line_;
    std::string pend_hash_, fmt_hash_, fmt_serial_, fmt_hcid_;
    bool held_ = false, pend_ok_ = false, fmt_added_ = false;
    uint32_t run_ids_ = 0;
    int64_t run_moved_ = 0, prog_at_ = 0;
    int64_t back_due_ = 0, back_at_ = 0;
    int backs_ = 0;
    bool single_ = false;
};

}
