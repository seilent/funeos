#pragma once
#include <string>

#include "uevent.h"

namespace fd {

enum class SdState { Mounted, Unmounted, CardOut, Exported };
enum class SdStep { Rmdir, LunWrite, LunClear, Mkdir, Poweroff };
enum class SdNote { Busy, CardOut, CardError, EjectFirst, ExportFailed };

const char* sd_state_name(SdState s);
const char* sd_step_name(SdStep s);

struct SdPaths {
    std::string root, present, block, mounts, filesystems, proc, mnt, dev, lun;
    std::string mnt_name = "/mnt/sd_0";
    static SdPaths at(const std::string& root);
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
    virtual int rereadpt(const std::string& disk) = 0;
    virtual int mknod(const std::string& path, unsigned major, unsigned minor) = 0;
    virtual int put(const std::string& path, const std::string& data) = 0;
    virtual void sync() = 0;
};

class RealOps : public SysOps {
public:
    int mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
              const std::string& data) override;
    int umount(const std::string& dst) override;
    int rereadpt(const std::string& disk) override;
    int mknod(const std::string& path, unsigned major, unsigned minor) override;
    int put(const std::string& path, const std::string& data) override;
    void sync() override;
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
    void park() { parked_ = true; }
    std::string disk() const;
    bool present(const std::string& disk) const;
    bool lun_empty(std::string* value = nullptr) const;
    bool mounted(MountLine* m = nullptr) const;
    bool busy() const;

private:
    void set(SdState s);
    int dir_kind() const;
    void tidy();
    void pull();
    void lost();
    void dead_retry(bool present);
    bool try_mount(const std::string& src);
    bool part_ready(const std::string& disk);

    SdPaths p_;
    SysOps& ops_;
    SdHooks& hooks_;
    SdState state_ = SdState::CardOut;
    std::string disk_, last_disk_;
    MountLine cap_;
    bool have_cap_ = false, parked_ = false, kick_ = false, last_present_ = false;
};

}
