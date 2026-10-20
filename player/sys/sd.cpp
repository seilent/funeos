#include "sd.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/log.h"
#include "../lib/util.h"
#include "carddir.h"

namespace fd {

namespace {

constexpr const auto& kMkfs = board::kMkfs;

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

bool is_dir(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string link_of(const std::string& p)
{
    char buf[4096];
    ssize_t n = readlink(p.c_str(), buf, sizeof buf - 1);
    if (n <= 0)
        return "";
    return std::string(buf, (size_t)n);
}

std::string rw_opts(const std::string& opts)
{
    std::string out;
    size_t a = 0;
    while (a <= opts.size()) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string w = opts.substr(a, b - a);
        a = b + 1;
        out += (out.empty() ? "" : ",") + (w == "ro" ? std::string("rw") : w);
    }
    return out;
}

bool numeric(const char* s)
{
    if (!*s)
        return false;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return false;
    return true;
}

}

const char* sd_state_name(SdState s)
{
    switch (s) {
    case SdState::Mounted:
        return "mounted";
    case SdState::Unmounted:
        return "unmounted";
    case SdState::CardOut:
        return "card out";
    case SdState::Exported:
        return "exported";
    case SdState::Formatting:
        return "formatting";
    }
    return "?";
}

const char* sd_step_name(SdStep s)
{
    switch (s) {
    case SdStep::Rmdir:
        return "rmdir";
    case SdStep::LunWrite:
        return "lun";
    case SdStep::LunClear:
        return "clear";
    case SdStep::Mkdir:
        return "mkdir";
    case SdStep::Poweroff:
        return "poweroff";
    }
    return "?";
}

SdPaths SdPaths::at(const std::string& root, const std::string& run_dir)
{
    SdPaths p;
    p.root = root;
    p.present = *board::kCardPresent ? root + board::kCardPresent : "";
    p.block = root + "/sys/block";
    p.mounts = root + "/proc/mounts";
    p.filesystems = root + "/proc/filesystems";
    p.proc = root + "/proc";
    p.mnt = root + board::kMount;
    p.dev = root + "/dev";
    p.lun = root + board::kGadgetLun;
    p.marker = run_dir + "/funeos.mkfs";
    return p;
}

std::string read_small(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "";
    std::string s;
    char buf[4096];
    while (s.size() < (1u << 16)) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        s.append(buf, (size_t)n);
    }
    ::close(fd);
    return s;
}

bool find_mount(const std::string& text, const std::string& dst, MountLine* out)
{
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos)
            b = text.size();
        char src[1024], d[1024], type[64], opts[1024];
        std::string line = text.substr(a, b - a);
        a = b + 1;
        if (sscanf(line.c_str(), "%1023s %1023s %63s %1023s", src, d, type, opts) != 4 || dst != d)
            continue;
        if (out)
            *out = MountLine{src, d, type, opts};
        return true;
    }
    return false;
}

MountOpts mount_opts(const std::string& opts)
{
    static const struct {
        const char* name;
        unsigned long flag;
    } table[] = {{"ro", MS_RDONLY},         {"rw", 0},
                 {"nosuid", MS_NOSUID},     {"nodev", MS_NODEV},
                 {"noexec", MS_NOEXEC},     {"sync", MS_SYNCHRONOUS},
                 {"mand", MS_MANDLOCK},     {"dirsync", MS_DIRSYNC},
                 {"noatime", MS_NOATIME},   {"nodiratime", MS_NODIRATIME},
                 {"relatime", MS_RELATIME}, {"strictatime", MS_STRICTATIME}};
    MountOpts o;
    size_t a = 0;
    while (a <= opts.size()) {
        size_t b = opts.find(',', a);
        if (b == std::string::npos)
            b = opts.size();
        std::string w = opts.substr(a, b - a);
        a = b + 1;
        if (w.empty())
            continue;
        bool flag = false;
        for (const auto& t : table)
            if (w == t.name) {
                o.flags |= t.flag;
                flag = true;
            }
        if (!flag)
            o.data += (o.data.empty() ? "" : ",") + w;
    }
    return o;
}

int RealOps::mount(const std::string& src, const std::string& dst, const std::string& type, unsigned long flags,
                   const std::string& data)
{
    return ::mount(src.c_str(), dst.c_str(), type.c_str(), flags, data.empty() ? nullptr : data.c_str()) == 0 ? 0
                                                                                                              : errno;
}

int RealOps::umount(const std::string& dst) { return umount2(dst.c_str(), 0) == 0 ? 0 : errno; }

int RealOps::detach(const std::string& dst) { return umount2(dst.c_str(), MNT_DETACH) == 0 ? 0 : errno; }

int RealOps::claim(const std::string& path, int* fd)
{
    int f = ::open(path.c_str(), O_RDONLY | O_EXCL | O_CLOEXEC);
    if (f < 0)
        return errno;
    if (fd)
        *fd = f;
    else
        ::close(f);
    return 0;
}

void RealOps::drop(int fd)
{
    if (fd >= 0)
        ::close(fd);
}

int RealOps::rereadpt(const std::string& disk)
{
    int fd = ::open(disk.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    int e = ioctl(fd, BLKRRPART) == 0 ? 0 : errno;
    ::close(fd);
    return e;
}

int RealOps::mknod(const std::string& path, unsigned major, unsigned minor)
{
    return ::mknod(path.c_str(), S_IFBLK | 0660, makedev(major, minor)) == 0 ? 0 : errno;
}

int RealOps::rdev(const std::string& path, unsigned* maj, unsigned* min)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return errno;
    if (!S_ISBLK(st.st_mode))
        return ENOTBLK;
    *maj = major(st.st_rdev);
    *min = minor(st.st_rdev);
    return 0;
}

int RealOps::put(const std::string& path, const std::string& data)
{
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    ssize_t n = write(fd, data.data(), data.size());
    int e = n == (ssize_t)data.size() ? 0 : n < 0 ? errno : EIO;
    if (::close(fd) != 0 && !e)
        e = errno;
    return e;
}

int RealOps::mkdir(const std::string& path) { return ::mkdir(path.c_str(), 0755) == 0 ? 0 : errno; }

int RealOps::symlink(const std::string& target, const std::string& path)
{
    return ::symlink(target.c_str(), path.c_str()) == 0 ? 0 : errno;
}

int RealOps::unlink(const std::string& path) { return ::unlink(path.c_str()) == 0 ? 0 : errno; }

int RealOps::rename(const std::string& from, const std::string& to)
{
    return ::rename(from.c_str(), to.c_str()) == 0 ? 0 : errno;
}

void RealOps::sync() { ::sync(); }

void RealOps::syncfs(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;
    if (::syncfs(fd) != 0)
        fprintf(stderr, "funeos: sd syncfs %s: %s\n", path.c_str(), strerror(errno));
    ::close(fd);
}

pid_t RealOps::spawn(const std::vector<std::string>& argv, int keep) { return fd::spawn(argv, -1, keep); }

bool RealOps::reap(pid_t pid, int* code)
{
    int st = 0;
    pid_t r;
    while ((r = waitpid(pid, &st, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (r == 0 || (r < 0 && errno == ECHILD &&
                   read_small("/proc/" + std::to_string(pid) + "/cmdline").compare(0, sizeof kMkfs, kMkfs,
                                                                                    sizeof kMkfs) == 0))
        return false;
    *code = r == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return true;
}

void RealOps::kill(pid_t pid)
{
    ::kill(pid, SIGKILL);
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
}

SdMachine::SdMachine(const SdPaths& p, SysOps& ops, SdHooks& hooks) : p_(p), ops_(ops), hooks_(hooks), dir_(kCardDir)
{
}

bool SdMachine::observe()
{
    if (board::kSdManaged)
        return false;
    set(mounted() ? SdState::Mounted : SdState::CardOut);
    return true;
}

void SdMachine::set(SdState s)
{
    if (s != state_)
        log_info("funeos: sd %s -> %s\n", sd_state_name(state_), sd_state_name(s));
    if (s != SdState::Mounted)
        dir_key_.clear();
    state_ = s;
}

std::string SdMachine::disk() const
{
    if (!disk_.empty() && exists(p_.block + "/" + disk_))
        return disk_;
    std::vector<std::string> names;
    if (DIR* d = opendir(p_.block.c_str())) {
        while (dirent* e = readdir(d))
            if (!strncmp(e->d_name, "mmcblk", 6) && !strstr(e->d_name, "boot") && !strstr(e->d_name, "rpmb"))
                names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    return names.empty() ? disk_ : names[0];
}

bool SdMachine::present(const std::string& d) const
{
    return !d.empty() && trim(read_small(p_.present)) == "Y" && exists(p_.block + "/" + d) && exists(p_.dev + "/" + d);
}

bool SdMachine::lun_empty(std::string* value) const
{
    std::string v = trim(read_small(p_.lun));
    if (value)
        *value = v;
    return v.empty();
}

bool SdMachine::mounted(MountLine* m) const { return find_mount(read_small(p_.mounts), p_.mnt_name, m); }

bool SdMachine::busy() const
{
    auto under = [&](const std::string& l) {
        return l == p_.mnt_name || l.compare(0, p_.mnt_name.size() + 1, p_.mnt_name + "/") == 0;
    };
    DIR* d = opendir(p_.proc.c_str());
    if (!d)
        return false;
    bool hit = false;
    while (!hit) {
        dirent* e = readdir(d);
        if (!e)
            break;
        if (!numeric(e->d_name) && strcmp(e->d_name, "self") != 0)
            continue;
        std::string base = p_.proc + "/" + e->d_name;
        if (under(link_of(base + "/cwd"))) {
            fprintf(stderr, "funeos: sd busy: %s cwd\n", e->d_name);
            hit = true;
            break;
        }
        if (DIR* f = opendir((base + "/fd").c_str())) {
            while (dirent* x = readdir(f))
                if (x->d_name[0] != '.' && under(link_of(base + "/fd/" + x->d_name))) {
                    fprintf(stderr, "funeos: sd busy: %s fd %s\n", e->d_name, x->d_name);
                    hit = true;
                    break;
                }
            closedir(f);
        }
        if (!hit && strcmp(e->d_name, "self") == 0 &&
            read_small(base + "/maps").find(" " + p_.mnt_name + "/") != std::string::npos) {
            fprintf(stderr, "funeos: sd busy: self maps\n");
            hit = true;
        }
    }
    closedir(d);
    return hit;
}

int SdMachine::dir_kind() const
{
    struct stat st;
    if (lstat(p_.mnt.c_str(), &st) != 0)
        return 0;
    if (!S_ISDIR(st.st_mode))
        return 2;
    DIR* d = opendir(p_.mnt.c_str());
    if (!d)
        return 2;
    int k = 1;
    while (dirent* e = readdir(d))
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            k = 2;
    closedir(d);
    return k;
}

void SdMachine::tidy()
{
    if (dir_kind() == 1)
        ::rmdir(p_.mnt.c_str());
}

int SdMachine::try_mount(const std::string& src)
{
    std::vector<std::pair<std::string, MountOpts>> tries;
    if (have_cap_)
        tries.push_back({cap_.type, mount_opts(cap_.opts)});
    tries.push_back({"vfat", MountOpts{}});
    if (read_small(p_.filesystems).find("\texfat") != std::string::npos)
        tries.push_back({"exfat", MountOpts{}});
    int last = EINVAL;
    bool busy = true;
    for (const auto& t : tries) {
        int e = ops_.mount(src, p_.mnt, t.first, t.second.flags, t.second.data);
        if (e == 0) {
            log_info("funeos: sd mounted %s %s%s%s\n", src.c_str(), t.first.c_str(),
                    t.second.data.empty() ? "" : " ", t.second.data.c_str());
            busy_logged_ = false;
            return 0;
        }
        last = e;
        busy = busy && e == EBUSY;
        if (e != EBUSY || !busy_logged_)
            fprintf(stderr, "funeos: sd mount %s %s: %s\n", src.c_str(), t.first.c_str(), strerror(e));
    }
    if (!busy)
        return last;
    busy_logged_ = true;
    return EBUSY;
}

bool SdMachine::part_node(const std::string& d, unsigned* maj, unsigned* min) const
{
    std::string node = p_.dev + "/" + d + "p1", sys = p_.block + "/" + d + "/" + d + "p1";
    bool attr = sscanf(trim(read_small(sys + "/dev")).c_str(), "%u:%u", maj, min) == 2;
    unsigned a = 0, b = 0;
    int e = ops_.rdev(node, &a, &b);
    return exists(sys) && (e == 0 || e == ENOTBLK) && (!attr || (e == 0 && a == *maj && b == *min));
}

bool SdMachine::mount_dev(unsigned* maj, unsigned* min) const
{
    std::string text = read_small(p_.proc + "/self/mountinfo");
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos)
            b = text.size();
        char dev[64], d[1024];
        std::string line = text.substr(a, b - a);
        a = b + 1;
        if (sscanf(line.c_str(), "%*s %*s %63s %*s %1023s", dev, d) != 2 || p_.mnt_name != d)
            continue;
        return sscanf(dev, "%u:%u", maj, min) == 2;
    }
    return false;
}

DevMatch SdMachine::dev_match(const std::string& d) const
{
    unsigned a = 0, b = 0, c = 0, e = 0;
    if (!mount_dev(&a, &b) ||
        sscanf(trim(read_small(p_.block + "/" + d + "/" + d + "p1/dev")).c_str(), "%u:%u", &c, &e) != 2)
        return DevMatch::Unknown;
    return a == c && b == e ? DevMatch::Same : DevMatch::Different;
}

bool SdMachine::part_ready(const std::string& d)
{
    std::string node = p_.dev + "/" + d + "p1", sys = p_.block + "/" + d + "/" + d + "p1";
    unsigned maj = 0, min = 0;
    for (int i = 0; i < 20; i++) {
        if (part_node(d, &maj, &min))
            return true;
        usleep(100000);
    }
    if (!exists(sys) || !maj || ops_.mknod(node, maj, min) != 0)
        return false;
    log_info("funeos: sd created %s %u:%u\n", node.c_str(), maj, min);
    return true;
}

bool SdMachine::mount()
{
    if (observe())
        return false;
    if (parked_ || state_ == SdState::Formatting)
        return false;
    kick_ = false;
    mount_failed_ = false;
    if (state_ == SdState::Mounted && mounted())
        return true;
    if (!lun_empty()) {
        set(SdState::Exported);
        return false;
    }
    if (mounted()) {
        set(SdState::Unmounted);
        return false;
    }
    std::string d = disk();
    if (!present(d)) {
        have_cap_ = false;
        tidy();
        set(SdState::CardOut);
        return false;
    }
    int k = dir_kind();
    if (k == 2) {
        fprintf(stderr, "funeos: sd %s is not an empty directory, no mount\n", p_.mnt.c_str());
        set(SdState::Unmounted);
        return false;
    }
    if (k == 1)
        ::rmdir(p_.mnt.c_str());
    int e = ops_.rereadpt(p_.dev + "/" + d);
    if (e && !busy_logged_)
        fprintf(stderr, "funeos: sd BLKRRPART %s: %s\n", d.c_str(), strerror(e));
    bool ok = false;
    std::string part = p_.dev + "/" + d + "p1";
    if (!part_ready(d)) {
        fprintf(stderr, "funeos: sd %s missing\n", part.c_str());
    } else if (::mkdir(p_.mnt.c_str(), 0777) != 0) {
        fprintf(stderr, "funeos: sd mkdir %s: %s\n", p_.mnt.c_str(), strerror(errno));
    } else {
        hooks_.step(SdStep::Mkdir);
        int te = try_mount(part);
        ok = te == 0;
        if (ok) {
            ro_noted_ = false;
        } else {
            ::rmdir(p_.mnt.c_str());
            if (te == EBUSY) {
                kick_ = true;
            } else if (trim(read_small(p_.block + "/" + d + "/ro")) == "1") {
                if (!ro_noted_) {
                    ro_noted_ = true;
                    fprintf(stderr, "funeos: sd %s is read only\n", d.c_str());
                    hooks_.note(SdNote::ReadOnly);
                }
            } else {
                mount_failed_ = true;
            }
        }
    }
    disk_ = d;
    set(ok ? SdState::Mounted : SdState::Unmounted);
    if (ok) {
        resolve();
        hooks_.resume();
        hooks_.rescan();
    }
    hooks_.drain();
    if (state_ == SdState::Mounted) {
        std::string d2 = disk();
        if (!present(d2))
            pull();
        else if (!mounted())
            lost();
    }
    return state_ == SdState::Mounted;
}

int SdMachine::release(bool force)
{
    if (observe())
        return EPERM;
    if (state_ != SdState::Mounted)
        return EINVAL;
    hooks_.quiesce();
    if (!force && busy()) {
        hooks_.resume();
        hooks_.note(SdNote::Busy);
        return EBUSY;
    }
    MountLine m;
    if (mounted(&m)) {
        cap_ = m;
        cap_.opts = rw_opts(m.opts);
        have_cap_ = true;
    }
    ops_.sync();
    int e = ops_.umount(p_.mnt);
    if (e) {
        fprintf(stderr, "funeos: sd umount: %s\n", strerror(e));
        if (!force) {
            hooks_.resume();
            hooks_.note(SdNote::Busy);
        }
        return e;
    }
    ::rmdir(p_.mnt.c_str());
    set(SdState::Unmounted);
    hooks_.step(SdStep::Rmdir);
    return 0;
}

bool SdMachine::export_card()
{
    if (observe())
        return false;
    if (state_ != SdState::Mounted) {
        if (state_ != SdState::Exported)
            hooks_.note(state_ == SdState::CardOut      ? SdNote::CardOut
                        : state_ == SdState::Formatting ? SdNote::Busy
                                                        : SdNote::CardError);
        return false;
    }
    if (release(false) != 0)
        return false;
    if (mounted() || !lun_empty()) {
        mount();
        return false;
    }
    int c = ops_.claim(p_.dev + "/" + disk(), nullptr);
    if (c) {
        fprintf(stderr, "funeos: sd export: claim %s: %s\n", disk().c_str(), strerror(c));
        hooks_.note(c == EBUSY ? SdNote::Busy : SdNote::CardError);
        mount();
        return false;
    }
    std::string v = "/dev/" + disk();
    int e = ops_.put(p_.lun, v);
    std::string back;
    lun_empty(&back);
    if (!e && back == v) {
        set(SdState::Exported);
        hooks_.step(SdStep::LunWrite);
        return true;
    }
    fprintf(stderr, "funeos: sd lun write %s: %s, read back [%s]\n", v.c_str(), e ? strerror(e) : "ok", back.c_str());
    ops_.put(p_.lun, "\n");
    hooks_.note(SdNote::ExportFailed);
    mount();
    return false;
}

bool SdMachine::unexport(bool remount, bool quiet)
{
    if (observe())
        return false;
    if (state_ != SdState::Exported)
        return lun_empty();
    int e = ops_.put(p_.lun, "\n");
    std::string back;
    if (e || !lun_empty(&back)) {
        if (!quiet) {
            fprintf(stderr, "funeos: sd lun clear: %s, read back [%s]\n", e ? strerror(e) : "ok", back.c_str());
            hooks_.note(SdNote::EjectFirst);
        }
        return false;
    }
    set(SdState::Unmounted);
    hooks_.step(SdStep::LunClear);
    if (remount)
        mount();
    else
        parked_ = true;
    return true;
}

void SdMachine::resolve()
{
    MountLine m;
    std::string d = disk();
    if (lun_empty() && mounted(&m) && present(d) && m.src == "/dev/" + d + "p1" && dev_match(d) == DevMatch::Same)
        resolve(m, false);
}

void SdMachine::resolve(const MountLine& m, bool live)
{
    bool rw = !(mount_opts(m.opts).flags & MS_RDONLY);
    std::string key = m.src + (rw ? " rw" : " ro");
    if (key == dir_key_)
        return;
    dir_key_ = key;
    std::string n = p_.mnt + "/" + kCardDir, o = p_.mnt + "/" + kOldCardDir;
    bool old = is_dir(o), only = old && !is_dir(n);
    const char* name = only && !rw ? kOldCardDir : kCardDir;
    bool hold = (only && rw) || strcmp(name, dir_) != 0;
    if (hold)
        hooks_.quiesce();
    if (only) {
        int e = rw ? ops_.rename(o, n) : EROFS;
        if (e == 0) {
            ops_.syncfs(p_.mnt);
            log_info("funeos: sd card %s renamed to %s\n", kOldCardDir, kCardDir);
        } else {
            name = kOldCardDir;
            fprintf(stderr, "funeos: sd card %s rename: %s, %s used on this mount\n", kOldCardDir, strerror(e),
                    kOldCardDir);
        }
    }
    if (strcmp(name, dir_) != 0) {
        dir_ = name;
        hooks_.card_dir(name);
    }
    if (hold && live)
        hooks_.resume();
    if (old && !only && rw) {
        int sh = card_dirs_shared(n, o);
        if (sh < 0)
            fprintf(stderr, "funeos: sd probe in %s: %s\n", n.c_str(), strerror(errno));
        else if (sh)
            fprintf(stderr, "funeos: sd card %s and %s share clusters, run a card check\n", kOldCardDir, kCardDir);
        else
            log_info("funeos: sd card %s and %s both present, %s used\n", kOldCardDir, kCardDir, kCardDir);
    }
}

void SdMachine::pull()
{
    hooks_.quiesce();
    have_cap_ = false;
    int e = ops_.umount(p_.mnt);
    if (e) {
        fprintf(stderr, "funeos: sd umount after pull: %s\n", strerror(e));
        set(SdState::Unmounted);
        return;
    }
    tidy();
    set(SdState::CardOut);
}

void SdMachine::lost()
{
    hooks_.quiesce();
    tidy();
    kick_ = true;
    set(SdState::Unmounted);
}

void SdMachine::dead_retry(bool pres)
{
    int e = ops_.umount(p_.mnt);
    if (e == EBUSY) {
        e = ops_.detach(p_.mnt);
        if (e)
            fprintf(stderr, "funeos: sd detach: %s\n", strerror(e));
        else
            fprintf(stderr, "funeos: sd dead mount detached\n");
    }
    if (e)
        return;
    tidy();
    if (pres)
        mount();
    else
        set(SdState::CardOut);
}

void SdMachine::check()
{
    if (observe())
        return;
    if (parked_)
        return;
    std::string d = disk();
    bool pres = present(d);
    bool changed = pres != last_present_ || d != last_disk_;
    bool kick = kick_ || changed;
    kick_ = false;
    if (changed)
        busy_logged_ = ro_noted_ = false;
    last_present_ = pres;
    last_disk_ = d;
    MountLine m;
    bool mt = mounted(&m);
    switch (state_) {
    case SdState::Exported:
        if (lun_empty()) {
            log_info("funeos: sd lun empty, host eject\n");
            set(SdState::Unmounted);
            mount();
        }
        return;
    case SdState::Mounted:
        if (!pres || (mt && (m.src != "/dev/" + d + "p1" || dev_match(d) == DevMatch::Different))) {
            pull();
        } else if (!mt) {
            lost();
        } else if (!ro_noted_ && (mount_opts(m.opts).flags & MS_RDONLY)) {
            ro_noted_ = true;
            fprintf(stderr, "funeos: sd %s mounted read only\n", m.src.c_str());
            hooks_.note(SdNote::ReadOnly);
        }
        if (state_ == SdState::Mounted)
            resolve(m, true);
        return;
    case SdState::Unmounted:
        if (mt && pres && m.src == "/dev/" + d + "p1" && dev_match(d) == DevMatch::Same && !exists(p_.marker)) {
            disk_ = d;
            ro_noted_ = false;
            set(SdState::Mounted);
            resolve();
            hooks_.resume();
            hooks_.rescan();
        } else if (mt)
            dead_retry(pres);
        else if (!pres) {
            tidy();
            set(SdState::CardOut);
        } else if (kick)
            mount();
        return;
    case SdState::CardOut:
        if (mt) {
            set(SdState::Unmounted);
            dead_retry(pres);
        } else if (pres)
            mount();
        return;
    case SdState::Formatting:
        child();
        return;
    }
}

void SdMachine::uevent(const Uevent& e)
{
    if (e.subsystem != "block" || e.devname.compare(0, 6, "mmcblk") != 0 || state_ == SdState::Exported ||
        state_ == SdState::Formatting)
        return;
    if (e.action == "add") {
        if (e.devtype == "disk")
            disk_ = e.devname;
        kick_ = true;
    }
    check();
}

void SdMachine::retry()
{
    kick_ = true;
    check();
}

bool SdMachine::is_mkfs(pid_t pid, const std::string& part) const
{
    std::string c = read_small(p_.proc + "/" + std::to_string(pid) + "/cmdline");
    if (c.compare(0, sizeof kMkfs, kMkfs, sizeof kMkfs) != 0)
        return false;
    return part.empty() || c.find(std::string(1, '\0') + part + std::string(1, '\0')) != std::string::npos;
}

pid_t SdMachine::find_mkfs(const std::string& part) const
{
    pid_t hit = 0;
    if (DIR* d = opendir(p_.proc.c_str())) {
        while (dirent* e = readdir(d))
            if (numeric(e->d_name) && is_mkfs((pid_t)atoi(e->d_name), part)) {
                hit = (pid_t)atoi(e->d_name);
                break;
            }
        closedir(d);
    }
    return hit;
}

bool SdMachine::orphan()
{
    std::string s = trim(read_small(p_.marker));
    pid_t pid = (pid_t)atoi(s.c_str());
    if (pid <= 0 || !is_mkfs(pid, ""))
        pid = find_mkfs(p_.dev + "/" + disk() + "p1");
    if (pid > 0) {
        orphan_ = pid;
        return true;
    }
    orphan_ = 0;
    if (!s.empty())
        ::unlink(p_.marker.c_str());
    return false;
}

bool SdMachine::formattable() const
{
    if (!board::kSdManaged)
        return false;
    if (state_ == SdState::Mounted)
        return true;
    return state_ == SdState::Unmounted && mount_failed_ && lun_empty() && present(disk()) && !mounted();
}

int SdMachine::format()
{
    if (observe())
        return EPERM;
    if (!formattable())
        return EINVAL;
    std::string d = disk(), part = p_.dev + "/" + d + "p1";
    unsigned maj = 0, min = 0;
    if (!part_node(d, &maj, &min)) {
        fprintf(stderr, "funeos: sd format: no %s\n", part.c_str());
        hooks_.note(SdNote::FormatFailed);
        return ENOENT;
    }
    if (state_ == SdState::Mounted) {
        int e = release(false);
        if (e)
            return e;
    } else {
        hooks_.quiesce();
    }
    int claim = -1;
    int ce = ops_.claim(part, board::kMkfsExcl ? nullptr : &claim);
    if (ce) {
        fprintf(stderr, "funeos: sd format: claim %s: %s\n", part.c_str(), strerror(ce));
        hooks_.note(ce == EBUSY ? SdNote::Busy : SdNote::FormatFailed);
        mount();
        return ce;
    }
    pid_t pid = ops_.spawn({kMkfs, "-F", "32", "-n", board::kMkfsLabel, part}, claim);
    ops_.drop(claim);
    if (pid <= 0) {
        fprintf(stderr, "funeos: sd format: spawn %s failed\n", kMkfs);
        hooks_.note(SdNote::FormatFailed);
        mount();
        return EIO;
    }
    std::string pd = p_.proc + "/" + std::to_string(pid);
    bool adj = is_mkfs(pid, part) && ops_.put(pd + "/oom_score_adj", "-1000\n") == 0;
    if (!adj && !read_small(pd + "/cmdline").empty())
        fprintf(stderr, "funeos: sd format: oom_score_adj of %d not set\n", (int)pid);
    std::string text = std::to_string(pid) + "\n";
    if (!write_atomic(p_.marker, text.data(), text.size())) {
        fprintf(stderr, "funeos: sd format: marker %s not written, mkfs stopped\n", p_.marker.c_str());
        ops_.kill(pid);
        hooks_.note(SdNote::FormatFailed);
        mount();
        return EIO;
    }
    mkfs_ = pid;
    disk_ = d;
    set(SdState::Formatting);
    log_info("funeos: sd format %s, pid %d\n", part.c_str(), (int)pid);
    return 0;
}

void SdMachine::child()
{
    if (state_ != SdState::Formatting)
        return;
    int code = -1;
    if (mkfs_ > 0) {
        if (!ops_.reap(mkfs_, &code))
            return;
    } else if (is_mkfs(orphan_, p_.dev + "/" + disk_ + "p1") || orphan()) {
        return;
    }
    formatted(code);
}

void SdMachine::formatted(int code)
{
    log_info("funeos: sd format ended, %s %d\n", mkfs_ > 0 ? "exit" : "orphan", code);
    bool own = mkfs_ > 0;
    ::unlink(p_.marker.c_str());
    mkfs_ = orphan_ = 0;
    set(SdState::Unmounted);
    bool ok = mount();
    hooks_.note(ok && (own ? code == 0 : board_label()) ? SdNote::Formatted : SdNote::FormatFailed);
}

bool SdMachine::board_label() const
{
    char buf[11] = {};
    int fd = ::open((p_.dev + "/" + disk_ + "p1").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    std::string want = board::kMkfsLabel;
    want.resize(sizeof buf, ' ');
    bool ok = pread(fd, buf, sizeof buf, 71) == (ssize_t)sizeof buf && memcmp(buf, want.data(), sizeof buf) == 0;
    ::close(fd);
    return ok;
}

std::string SdMachine::card_id() const
{
    std::string d = disk();
    return d + " " + trim(read_small(p_.block + "/" + d + "/device/cid"));
}

void SdMachine::reconcile()
{
    if (observe())
        return;
    if (orphan()) {
        disk_ = disk();
        set(SdState::Formatting);
        log_info("funeos: sd mkfs %d still runs, formatting\n", (int)orphan_);
        return;
    }
    std::string d = disk();
    bool pres = present(d);
    last_present_ = pres;
    last_disk_ = d;
    MountLine m;
    bool mt = mounted(&m);
    if (!lun_empty()) {
        if (mt) {
            int e = ops_.umount(p_.mnt);
            if (e) {
                fprintf(stderr, "funeos: sd lun set and mounted, umount: %s\n", strerror(e));
                hooks_.note(SdNote::CardError);
            }
        }
        if (!mounted())
            tidy();
        set(SdState::Exported);
        return;
    }
    if (mt && pres && m.src == "/dev/" + d + "p1" && dev_match(d) == DevMatch::Same) {
        disk_ = d;
        set(SdState::Mounted);
        resolve();
        return;
    }
    if (mt) {
        set(SdState::Unmounted);
        dead_retry(pres);
        return;
    }
    if (pres) {
        mount();
        return;
    }
    tidy();
    set(SdState::CardOut);
}

}
