#pragma once
#include <string>
#include <sys/types.h>
#include <vector>

#include "../board/board.h"
#include "fat.h"
#include "uevent.h"

namespace fd {

enum class SdState { Mounted, Unmounted, CardOut, Exported, Formatting };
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
    NotChecked
};
enum class DevMatch { Same, Different, Unknown };

const char* sd_state_name(SdState s);
const char* sd_step_name(SdStep s);

struct SdPaths {
    std::string root, present, block, mounts, filesystems, proc, mnt, dev, lun, marker;
    std::string check_marker, check_out, check_seen, record;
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
std::string read_small(const std::string& path);

class SysOps {
public:
    virtual ~SysOps() {}
    virtual int mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
                      const std::string& data) = 0;
    virtual int umount(const std::string& dst) = 0;
    virtual int detach(const std::string& dst) = 0;
    virtual int claim(const std::string& path, int* fd) = 0;
    virtual void drop(int fd) = 0;
    virtual int rereadpt(const std::string& disk) = 0;
    virtual int mknod(const std::string& path, unsigned major, unsigned minor) = 0;
    virtual int rdev(const std::string& path, unsigned* major, unsigned* minor) = 0;
    virtual int put(const std::string& path, const std::string& data) = 0;
    virtual int mkdir(const std::string& path) = 0;
    virtual int symlink(const std::string& target, const std::string& path) = 0;
    virtual int unlink(const std::string& path) = 0;
    virtual int rename(const std::string& from, const std::string& to) = 0;
    virtual void sync() = 0;
    virtual void syncfs(const std::string& path) = 0;
    virtual pid_t spawn(const std::vector<std::string>& argv, int keep) = 0;
    virtual bool reap(pid_t pid, int* code) = 0;
    virtual void kill(pid_t pid) = 0;
    virtual void stop(pid_t pid) = 0;
    virtual int open_ro(const std::string& path, int* fd) = 0;
    virtual int remount(const std::string& dst, unsigned long flags, const std::string& data) = 0;
    virtual int volume(const std::string& part, FatVolume* v) = 0;
    virtual int64_t now_ms() = 0;
};

class RealOps : public SysOps {
public:
    int mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
              const std::string& data) override;
    int umount(const std::string& dst) override;
    int detach(const std::string& dst) override;
    int claim(const std::string& path, int* fd) override;
    void drop(int fd) override;
    int rereadpt(const std::string& disk) override;
    int mknod(const std::string& path, unsigned major, unsigned minor) override;
    int rdev(const std::string& path, unsigned* major, unsigned* minor) override;
    int put(const std::string& path, const std::string& data) override;
    int mkdir(const std::string& path) override;
    int symlink(const std::string& target, const std::string& path) override;
    int unlink(const std::string& path) override;
    int rename(const std::string& from, const std::string& to) override;
    void sync() override;
    void syncfs(const std::string& path) override;
    pid_t spawn(const std::vector<std::string>& argv, int keep) override;
    bool reap(pid_t pid, int* code) override;
    void kill(pid_t pid) override;
    void stop(pid_t pid) override;
    int open_ro(const std::string& path, int* fd) override;
    int remount(const std::string& dst, unsigned long flags, const std::string& data) override;
    int volume(const std::string& part, FatVolume* v) override;
    int64_t now_ms() override;
};

class SdHooks {
public:
    virtual ~SdHooks() {}
    virtual void quiesce() = 0;
    virtual void resume() = 0;
    virtual void rescan() = 0;
    virtual void drain() = 0;
    virtual void step(SdStep s) = 0;
    virtual void note(SdNote n) = 0;
    virtual void card_dir(const std::string& name) = 0;
    virtual void append_ok(bool ok) = 0;
};

class SdMachine {
public:
    SdMachine(const SdPaths& p, SysOps& ops, SdHooks& hooks);
    SdState state() const { return state_; }
    const SdPaths& paths() const { return p_; }
    void reconcile();
    bool mount();
    int release(bool force);
    bool export_card();
    bool unexport(bool remount, bool quiet);
    void check();
    void uevent(const Uevent& e);
    void retry();
    int format();
    void child();
    bool formattable() const;
    bool checking() const { return check_ > 0; }
    bool checkable() const { return formattable() && !checking(); }
    int check_card();
    void stop_check();
    void closed();
    std::string card_id() const;
    void park() { parked_ = true; }
    std::string disk() const;
    bool present(const std::string& disk) const;
    bool lun_empty(std::string* value = nullptr) const;
    bool mounted(MountLine* m = nullptr) const;
    bool busy() const;
    void resolve();
    const char* card_dir() const { return dir_; }

private:
    bool observe();
    void set(SdState s);
    int dir_kind() const;
    void tidy();
    void pull();
    void lost();
    void resolve(const MountLine& m, bool live);
    void dead_retry(bool present);
    int try_mount(const std::string& src, unsigned long flags);
    bool part_ready(const std::string& disk);
    bool part_node(const std::string& disk, unsigned* maj, unsigned* min) const;
    bool mount_dev(unsigned* maj, unsigned* min) const;
    DevMatch dev_match(const std::string& disk) const;
    bool is_child(pid_t pid, const char* bin, const std::string& part) const;
    pid_t find_child(const char* bin, const std::string& part) const;
    bool is_mkfs(pid_t pid, const std::string& part) const { return is_child(pid, board::kMkfs, part); }
    bool wants_check(const std::string& disk, const std::string& part);
    bool start_check(const std::string& part);
    void reap_checks();
    void check_end();
    bool remount_rw();
    void opened();
    bool appendable() const;
    void record(const std::string& rest);
    std::string record_line() const;
    int seen(const std::string& what) const;
    void see(const std::string& what);
    void check_note(SdNote n, bool always);
    bool orphan();
    void formatted(int code);
    bool board_label() const;

    SdPaths p_;
    SysOps& ops_;
    SdHooks& hooks_;
    SdState state_ = SdState::CardOut;
    std::string disk_, last_disk_, dir_key_;
    const char* dir_;
    MountLine cap_;
    bool have_cap_ = false, parked_ = false, kick_ = false, last_present_ = false, mount_failed_ = false;
    bool busy_logged_ = false, ro_noted_ = false, ro_by_check_ = false, forced_ = false, check_own_ = false;
    bool have_vol_ = false;
    FatVolume vol_;
    pid_t mkfs_ = 0, orphan_ = 0, check_ = 0;
    int64_t check_until_ = 0;
    std::vector<pid_t> stopped_;
};

}
