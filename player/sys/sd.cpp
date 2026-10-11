#include "sd.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

#include "../lib/util.h"

namespace fd {

namespace {

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

std::string link_of(const std::string& p)
{
    char buf[4096];
    ssize_t n = readlink(p.c_str(), buf, sizeof buf - 1);
    if (n <= 0)
        return "";
    return std::string(buf, (size_t)n);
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

SdPaths SdPaths::at(const std::string& root)
{
    SdPaths p;
    p.root = root;
    p.present = root + "/sys/bus/platform/drivers/jzmmc_v1.2/jzmmc_v1.2.0/present";
    p.block = root + "/sys/block";
    p.mounts = root + "/proc/mounts";
    p.filesystems = root + "/proc/filesystems";
    p.proc = root + "/proc";
    p.mnt = root + "/mnt/sd_0";
    p.dev = root + "/dev";
    p.lun = root + "/sys/class/android_usb/android0/f_mass_storage/lun/file";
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

void RealOps::sync() { ::sync(); }

SdMachine::SdMachine(const SdPaths& p, SysOps& ops, SdHooks& hooks) : p_(p), ops_(ops), hooks_(hooks) {}

void SdMachine::set(SdState s)
{
    if (s != state_)
        fprintf(stderr, "funeos: sd %s -> %s\n", sd_state_name(state_), sd_state_name(s));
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

bool SdMachine::try_mount(const std::string& src)
{
    std::vector<std::pair<std::string, MountOpts>> tries;
    if (have_cap_)
        tries.push_back({cap_.type, mount_opts(cap_.opts)});
    tries.push_back({"vfat", MountOpts{}});
    if (read_small(p_.filesystems).find("\texfat") != std::string::npos)
        tries.push_back({"exfat", MountOpts{}});
    for (const auto& t : tries) {
        int e = ops_.mount(src, p_.mnt, t.first, t.second.flags, t.second.data);
        if (e == 0) {
            fprintf(stderr, "funeos: sd mounted %s %s%s%s\n", src.c_str(), t.first.c_str(),
                    t.second.data.empty() ? "" : " ", t.second.data.c_str());
            return true;
        }
        fprintf(stderr, "funeos: sd mount %s %s: %s\n", src.c_str(), t.first.c_str(), strerror(e));
    }
    return false;
}

bool SdMachine::part_ready(const std::string& d)
{
    std::string node = p_.dev + "/" + d + "p1", sys = p_.block + "/" + d + "/" + d + "p1";
    unsigned maj = 0, min = 0;
    for (int i = 0; i < 20; i++) {
        bool attr = sscanf(trim(read_small(sys + "/dev")).c_str(), "%u:%u", &maj, &min) == 2;
        struct stat st;
        if (exists(sys) && stat(node.c_str(), &st) == 0 &&
            (!attr || (S_ISBLK(st.st_mode) && st.st_rdev == makedev(maj, min))))
            return true;
        usleep(100000);
    }
    if (!exists(sys) || !maj || ops_.mknod(node, maj, min) != 0)
        return false;
    fprintf(stderr, "funeos: sd created %s %u:%u\n", node.c_str(), maj, min);
    return true;
}

bool SdMachine::mount()
{
    if (parked_)
        return false;
    kick_ = false;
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
    if (e)
        fprintf(stderr, "funeos: sd BLKRRPART %s: %s\n", d.c_str(), strerror(e));
    bool ok = false;
    std::string part = p_.dev + "/" + d + "p1";
    if (!part_ready(d)) {
        fprintf(stderr, "funeos: sd %s missing\n", part.c_str());
    } else if (::mkdir(p_.mnt.c_str(), 0777) != 0) {
        fprintf(stderr, "funeos: sd mkdir %s: %s\n", p_.mnt.c_str(), strerror(errno));
    } else {
        hooks_.step(SdStep::Mkdir);
        ok = try_mount(part);
        if (!ok)
            ::rmdir(p_.mnt.c_str());
    }
    disk_ = d;
    set(ok ? SdState::Mounted : SdState::Unmounted);
    if (ok) {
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
    if (state_ != SdState::Mounted) {
        if (state_ != SdState::Exported)
            hooks_.note(state_ == SdState::CardOut ? SdNote::CardOut : SdNote::CardError);
        return false;
    }
    if (release(false) != 0)
        return false;
    if (mounted() || !lun_empty()) {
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
    if (parked_)
        return;
    std::string d = disk();
    bool pres = present(d);
    bool kick = kick_ || pres != last_present_ || d != last_disk_;
    kick_ = false;
    last_present_ = pres;
    last_disk_ = d;
    MountLine m;
    bool mt = mounted(&m);
    switch (state_) {
    case SdState::Exported:
        if (lun_empty()) {
            fprintf(stderr, "funeos: sd lun empty, host eject\n");
            set(SdState::Unmounted);
            mount();
        }
        return;
    case SdState::Mounted:
        if (!pres || (mt && m.src != "/dev/" + d + "p1"))
            pull();
        else if (!mt)
            lost();
        return;
    case SdState::Unmounted:
        if (mt)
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
    }
}

void SdMachine::uevent(const Uevent& e)
{
    if (e.subsystem != "block" || e.devname.compare(0, 6, "mmcblk") != 0 || state_ == SdState::Exported)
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

void SdMachine::reconcile()
{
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
    if (mt && pres && m.src == "/dev/" + d + "p1") {
        disk_ = d;
        set(SdState::Mounted);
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
