#include "mtp.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <utility>

#include "../board/board.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/memledger.h"
#include "../lib/cards.h"
#include "../lib/index.h"
#include "../lib/util.h"
#include "userarea.h"

namespace fd {

namespace {

constexpr int kReadyMs = 3000;
constexpr int kHoldCloseMs = 5000;
constexpr int kHoldKillMs = 7000;
constexpr int kGoneKillMs = 2000;
constexpr int kTermKillMs = 2000;
constexpr int kBatchCapMs = 30000;
constexpr long kFloorKb = 8192;
constexpr size_t kReadBytes = 65536;
constexpr int kReadLines = 512;

bool node_mode() { return board::kMtp && board::kernel().gadget == board::Gadget::AndroidUsb; }

bool private_dir(const std::string& dir)
{
    struct stat st;
    return lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022);
}

bool under(const std::string& path, const std::string& dir)
{
    return path.size() > dir.size() && strncasecmp(path.c_str(), dir.c_str(), dir.size()) == 0 &&
           path[dir.size()] == '/';
}

bool is_list(const std::string& path)
{
    return path.size() > 5 && strcasecmp(path.c_str() + path.size() - 5, ".m3u8") == 0;
}

}

MtpPaths MtpPaths::at(const std::string& root, const std::string& run_dir, const std::string& data_dir)
{
    MtpPaths p;
    p.root = root;
    p.gadget = root + board::kernel().gadget_path;
    p.ffs = p.gadget + "/functions/ffs.mtp";
    p.ffs_mount = root + "/dev/ffs-mtp";
    p.mounts = root + "/proc/mounts";
    p.dir = run_dir + "/funeos-mtp";
    p.conf = p.dir + "/umtprd.conf";
    p.pidfile = p.dir + "/umtprd.pid";
    p.bin = root + "/usr/bin/umtprd";
    p.meminfo = root + "/proc/meminfo";
    p.proc = root + "/proc";
    p.mount = root + board::kMount;
    p.area = *board::kUserArea ? root + board::kUserArea : "";
    p.data = data_dir;
    p.node = root + "/dev/mtp_usb";
    p.node_sys = root + "/sys/class/misc/mtp_usb/dev";
    return p;
}

bool CardGate::begin(int timeout_ms, const std::string& who)
{
    int64_t at = clock_ms(CLOCK_MONOTONIC);
    std::unique_lock<std::mutex> l(mu_);
    want_++;
    uint64_t g = ++asked_;
    if (!cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return granted_ >= g || !live_; })) {
        want_--;
        return false;
    }
    bool live = live_;
    l.unlock();
    if (live)
        log_event("funeos: mtp card read only for the computer after %lld ms, for %s\n",
                  (long long)(clock_ms(CLOCK_MONOTONIC) - at), who.c_str());
    return true;
}

void CardGate::end()
{
    std::lock_guard<std::mutex> l(mu_);
    if (want_ > 0)
        want_--;
}

bool CardGate::want() const
{
    std::lock_guard<std::mutex> l(mu_);
    return want_ > 0;
}

void CardGate::live(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        live_ = on;
    }
    cv_.notify_all();
}

void CardGate::grant()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (granted_ == asked_)
            return;
        granted_ = asked_;
    }
    cv_.notify_all();
}

Mtp::Mtp(const MtpPaths& p, SysOps& ops) : p_(p), ops_(ops) {}

Mtp::~Mtp() { close_fd(); }

void Mtp::close_fd()
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

void Mtp::sweep(const std::string& card_dir) const
{
    if (card_dir.empty())
        return;
    std::string dir = p_.mount + "/" + card_dir + "/mtp";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    std::vector<std::string> names;
    while (dirent* e = readdir(d))
        if (e->d_name[0] != '.' && e->d_type != DT_DIR)
            names.push_back(e->d_name);
    closedir(d);
    for (const std::string& n : names)
        if (ops_.unlink(dir + "/" + n) == 0)
            log_event("funeos: mtp part file %s removed\n", n.c_str());
}

void Mtp::sweep_at(int dfd) const
{
    int fd = ::dup(dfd);
    DIR* d = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!d) {
        if (fd >= 0)
            ::close(fd);
        return;
    }
    std::vector<std::string> names;
    while (dirent* e = readdir(d))
        if (e->d_name[0] != '.' && e->d_type != DT_DIR)
            names.push_back(e->d_name);
    closedir(d);
    for (const std::string& n : names)
        if (::unlinkat(dfd, n.c_str(), 0) == 0)
            log_event("funeos: mtp user area part file %s removed\n", n.c_str());
}

int Mtp::area_dir(int at, const std::string& path, dev_t dev) const
{
    std::string name = base_of(path);
    if (::mkdirat(at, name.c_str(), 02775) != 0 && errno != EEXIST) {
        fprintf(stderr, "funeos: user area %s not made: %s\n", path.c_str(), strerror(errno));
        return -1;
    }
    int fd = ::openat(at, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos: user area %s refused: %s\n", path.c_str(), strerror(errno));
        return -1;
    }
    struct stat st;
    gid_t gid = (gid_t)board::kMtpId;
    bool ok = fstat(fd, &st) == 0 && st.st_dev == dev;
    if (!ok)
        fprintf(stderr, "funeos: user area %s is not on the data fs, refused\n", path.c_str());
    bool own = ok && (st.st_uid != 0 || st.st_gid != gid);
    if (own && fchown(fd, 0, gid) != 0) {
        fprintf(stderr, "funeos: user area %s owner not set: %s\n", path.c_str(), strerror(errno));
        ok = false;
    }
    if (ok && (own || (st.st_mode & 07777) != 02775) && fchmod(fd, 02775) != 0) {
        fprintf(stderr, "funeos: user area %s mode not set: %s\n", path.c_str(), strerror(errno));
        ok = false;
    }
    if (!ok) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool Mtp::area_bound() const
{
    std::string mounts = read_small(p_.mounts);
    return !find_mount(mounts, p_.data, nullptr) || find_mount(mounts, board::kUserArea, nullptr);
}

bool Mtp::make_area()
{
    area_ok_ = false;
    if (p_.area.empty() || board::kMtpId <= 0)
        return false;
    std::string top = dir_of(p_.area), card = p_.area + "/" + kCardDir, part = card + "/mtp";
    if (!area_bound()) {
        fprintf(stderr, "funeos: user area %s is not mounted, refused\n", p_.area.c_str());
        return false;
    }
    int t = ::open(top.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    if (t < 0 || fstat(t, &st) != 0) {
        fprintf(stderr, "funeos: user area %s not read: %s\n", top.c_str(), strerror(errno));
        if (t >= 0)
            ::close(t);
        return false;
    }
    int a = area_dir(t, p_.area, st.st_dev);
    int c = a >= 0 ? area_dir(a, card, st.st_dev) : -1;
    int m = c >= 0 ? area_dir(c, part, st.st_dev) : -1;
    area_ok_ = m >= 0;
    if (area_ok_ && pid_ <= 0 && uid_pids().empty())
        sweep_at(m);
    for (int fd : {m, c, a, t})
        if (fd >= 0)
            ::close(fd);
    return area_ok_;
}

int Mtp::start(int64_t now, const std::string& serial, const std::string& card_dir)
{
    if (pid_ > 0)
        return 0;
    long avail = mem::available_kb(p_.meminfo.c_str());
    if (avail >= 0 && avail < kFloorKb) {
        fprintf(stderr, "funeos: mtp not started, MemAvailable %ld kB under %ld kB\n", avail, kFloorKb);
        return ENOMEM;
    }
    int e = 0;
    if (node_mode()) {
        if (left()) {
            fprintf(stderr, "funeos: mtp umtprd not started, an mtp uid process still runs\n");
            return EBUSY;
        }
        e = own_node();
    } else if (board::kernel().gadget == board::Gadget::Configfs && access(p_.ffs.c_str(), F_OK) != 0) {
        e = ops_.mkdir(p_.ffs);
    }
    if (!e && !node_mode() && !find_mount(read_small(p_.mounts), p_.ffs_mount.substr(p_.root.size()), nullptr)) {
        if (access(p_.ffs_mount.c_str(), F_OK) != 0)
            e = ops_.mkdir(p_.ffs_mount);
        std::string id = std::to_string(board::kMtpId);
        e = e ? e
              : ops_.mount("mtp", p_.ffs_mount, "functionfs", 0, "uid=" + id + ",gid=" + id + ",rmode=0550,fmode=0660");
    }
    if (e) {
        fprintf(stderr, "funeos: mtp %s setup failed: %s\n", node_mode() ? "mtp_usb" : "functionfs", strerror(e));
        return e;
    }
    std::string run = dir_of(p_.dir);
    if (!private_dir(run)) {
        fprintf(stderr, "funeos: mtp run dir %s is not a private directory, not started\n", run.c_str());
        return EPERM;
    }
    if (::mkdir(p_.dir.c_str(), 0755) != 0 && errno != EEXIST)
        return errno;
    if (!private_dir(p_.dir)) {
        fprintf(stderr, "funeos: mtp run dir %s is not a private directory, not started\n", p_.dir.c_str());
        return EPERM;
    }
    kill_strays();
    make_area();
    card_dir_ = card_dir;
    part_sent_ = card_dir;
    if (card_mounted_ && !card_ro_ && !holding_)
        sweep(card_dir);
    std::string mnt = board::kMount, area;
    if (area_ok_) {
        floor_kib_ = area_floor(p_.data) >> 10;
        area = "storage \"" + std::string(board::kUserArea) + "\" \"Internal storage\" \"rw,part=" +
               board::kUserArea + "/" + kCardDir + "/mtp,floor=" + std::to_string(floor_kib_) + "\"\n";
        log_event("funeos: mtp internal storage keeps %llu MB free\n", (unsigned long long)(floor_kib_ >> 10));
    }
    char usbbuf[16];
    snprintf(usbbuf, sizeof usbbuf, "0x%x", board::kMtpUsbBuffer);
    std::string usb = node_mode() ? "usb_functionfs_mode 0x2\n"
                                    "usb_dev_path \"/dev/mtp_usb\"\n"
                                  : "usb_functionfs_mode 0x1\n"
                                    "usb_dev_path \"/dev/ffs-mtp/ep0\"\n"
                                    "usb_epin_path \"/dev/ffs-mtp/ep1\"\n"
                                    "usb_epout_path \"/dev/ffs-mtp/ep2\"\n"
                                    "usb_epint_path \"/dev/ffs-mtp/ep3\"\n";
    std::string conf = "storage \"" + mnt + "\" \"SD card\" \"rw,removable,notmounted\"\n" + area + usb +
                       "usb_max_packet_size 0x200\n"
                       "usb_max_rd_buffer_size " + std::string(usbbuf) + "\n"
                       "usb_max_wr_buffer_size " + usbbuf + "\n"
                       "read_buffer_cache_size 0x10000\n"
                       "manufacturer \"" + std::string(board::kUsbMaker) + "\"\n"
                       "product \"" + board::kDeviceName + "\"\n"
                       "serial \"" + serial + "\"\n"
                       "firmware_version \"fune\"\n"
                       "interface \"MTP\"\n"
                       "wait 0x1\n"
                       "loop_on_disconnect 0x0\n"
                       "show_hidden_files 0x0\n"
                       "sync_when_close 0x1\n"
                       "part_dir \"" + mnt + "/" + card_dir +
                       "/mtp\"\n";
    if (!write_atomic(p_.conf, conf.data(), conf.size(), "", 0644)) {
        fprintf(stderr, "funeos: mtp config %s not written\n", p_.conf.c_str());
        return EIO;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0)
        return errno;
    std::string id = std::to_string(board::kMtpId);
    pid_t pid = ops_.spawn({p_.bin, "-user", id + ":" + id, "-conf", p_.conf, "-fd", "3"}, sv[1]);
    ::close(sv[1]);
    if (pid <= 0) {
        ::close(sv[0]);
        fprintf(stderr, "funeos: mtp umtprd did not start\n");
        return EIO;
    }
    fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
    setpriority(PRIO_PROCESS, (id_t)pid, 10);
    ops_.put(p_.proc + "/" + std::to_string(pid) + "/oom_score_adj", "0");
    std::string ps = std::to_string(pid) + "\n";
    if (!write_atomic(p_.pidfile, ps.data(), ps.size()))
        fprintf(stderr, "funeos: mtp pid file %s not written\n", p_.pidfile.c_str());
    pid_ = pid;
    fd_ = sv[0];
    area_on_ = area_ok_;
    buf_.clear();
    ready_ = stopping_ = failed_ = exited_ = false;
    store_on_ = unmounted_ = false;
    card_ro_sent_ = gate_sent_ = ro_acked_ = false;
    busy_ = 0;
    busy_after_ = -1;
    host_at_ = -1;
    start_at_ = now;
    kill_at_ = hold_close_at_ = hold_kill_at_ = -1;
    touched_eq_ = touched_art_ = art_new_ = false;
    gate_.live(true);
    log_event("funeos: mtp umtprd started, pid %d\n", (int)pid);
    return 0;
}

void Mtp::stop(int64_t now, int kill_ms)
{
    if (pid_ <= 0)
        return;
    bool first = !stopping_;
    if (first)
        log_event("funeos: mtp umtprd stop\n");
    stopping_ = true;
    read_lines(now);
    close_fd();
    if (node_mode()) {
        if (first) {
            ops_.term(pid_);
            log_event("funeos: mtp umtprd %d sent TERM\n", (int)pid_);
        }
        if (kill_ms <= 0)
            kill_ms = kTermKillMs;
    }
    int64_t at = now + kill_ms;
    if (kill_at_ < 0 || at < kill_at_)
        kill_at_ = at;
    if (kill_ms <= 0) {
        ops_.stop(pid_);
        kill_at_ = -1;
    }
}

void Mtp::off(int64_t bound_ms)
{
    if (pid_ <= 0)
        return;
    int64_t end = clock_ms(CLOCK_MONOTONIC) + bound_ms;
    stop(clock_ms(CLOCK_MONOTONIC), (int)bound_ms);
    int code = 0;
    bool reaped = false;
    while (clock_ms(CLOCK_MONOTONIC) < end && !(reaped = ops_.reap(pid_, &code)))
        usleep(20000);
    if (!reaped) {
        ops_.stop(pid_);
        if (node_mode())
            fprintf(stderr, "funeos: mtp umtprd %d still running at the exit bound, killed\n", (int)pid_);
        for (int i = 0; i < 50 && !(reaped = ops_.reap(pid_, &code)); i++)
            usleep(20000);
    }
    if (!reaped && node_mode()) {
        fprintf(stderr, "funeos: mtp umtprd still running at the exit, the usb functions stay as they are\n");
        killed_.push_back(pid_);
    } else {
        log_event("funeos: mtp umtprd stopped\n");
    }
    if (reaped || !node_mode())
        ::unlink(p_.pidfile.c_str());
    pid_ = 0;
    kill_strays();
    ready_ = stopping_ = false;
    store_on_ = false;
    gate_.live(false);
}

void Mtp::unmount()
{
    if (!find_mount(read_small(p_.mounts), p_.ffs_mount.substr(p_.root.size()), nullptr))
        return;
    if (ops_.umount(p_.ffs_mount))
        fprintf(stderr, "funeos: mtp functionfs still mounted, function kept\n");
}

void Mtp::remove()
{
    if (board::kernel().gadget != board::Gadget::Configfs)
        return;
    std::string m = read_small(p_.mounts);
    if (access(p_.ffs.c_str(), F_OK) != 0 || access((p_.gadget + "/configs/c.1/ffs.mtp").c_str(), F_OK) == 0 ||
        m.empty() || find_mount(m, p_.ffs_mount.substr(p_.root.size()), nullptr))
        return;
    if (int e = ops_.rmdir(p_.ffs))
        fprintf(stderr, "funeos: mtp function not removed: %s\n", strerror(e));
    else
        log_event("funeos: mtp function removed\n");
}

void Mtp::send(const std::string& l)
{
    if (fd_ < 0)
        return;
    std::string s = l + "\n";
    ssize_t n = ::send(fd_, s.data(), s.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n != (ssize_t)s.size())
        fprintf(stderr, "funeos: mtp command %s not sent\n", l.c_str());
    sent_ = l;
}

void Mtp::change(const std::string& path)
{
    std::string mnt = board::kMount;
    if (!under(path, mnt)) {
        if (area_on_ && under(path, board::kUserArea))
            batch(path);
        return;
    }
    std::string rel = path.substr(mnt.size());
    if (under(rel, "/EQ") || strcasecmp(rel.c_str(), "/EQ") == 0 || under(rel, "/Backup") ||
        strcasecmp(rel.c_str(), "/Backup") == 0)
        touched_eq_ = true;
    if (!card_dir_.empty())
        for (const char* tier : {"/art/artist", "/art/source"}) {
            std::string dir = "/" + card_dir_ + tier;
            if (under(rel, dir) || strcasecmp(rel.c_str(), dir.c_str()) == 0) {
                art_new_ = art_new_ || !touched_art_;
                touched_art_ = true;
            }
        }
    batch(path);
}

void Mtp::batch(const std::string& path)
{
    if (batch_all_)
        return;
    if (batch_.size() >= kBatchMax) {
        fprintf(stderr, "funeos: mtp more than %zu changes in one batch, full rescan\n", kBatchMax);
        batch_all_ = true;
        std::vector<std::string>().swap(batch_);
        return;
    }
    batch_.push_back(p_.root + path);
}

void Mtp::moved(const std::string& from, const std::string& to)
{
    std::string mnt = board::kMount, a, b;
    if (from != to && area_on_ && media_rel(mnt, board::kUserArea, from, a) && area_rel(a) &&
        media_rel(mnt, board::kUserArea, to, b) && area_rel(b)) {
        if (area_pairs_ < kMovesMax) {
            area_moves_.push_back({a, b, false});
            area_pairs_++;
            return;
        }
        if (!area_over_)
            fprintf(stderr, "funeos: mtp more than %u moves at once on the user area, the later ones not followed\n",
                    kMovesMax);
        area_over_ = true;
        return;
    }
    if (from == to || !under(to, mnt) || (!from.empty() && !under(from, mnt)))
        return;
    if (!from.empty() && pairs_ >= kMovesMax) {
        if (!over_)
            fprintf(stderr, "funeos: mtp more than %u moves in one session, the later ones not followed\n", kMovesMax);
        over_ = true;
        return;
    }
    moves_.push_back({from.empty() ? from : from.substr(mnt.size() + 1), to.substr(mnt.size() + 1), false});
    pairs_ += !from.empty();
}

void Mtp::refill(std::vector<M3uMove>& moves, std::set<size_t>& refilled, const std::string& rel, bool gone,
                 bool fold)
{
    for (size_t i = moves.size(); i-- > 0;) {
        M3uMove& m = moves[i];
        const std::string& at = gone ? m.to : m.from;
        if (m.from.empty() || (fold ? strcasecmp(at.c_str(), rel.c_str()) != 0 : at != rel))
            continue;
        if (!gone)
            refilled.insert(i);
        else if (refilled.count(i))
            m.to = m.from;
        break;
    }
}

void Mtp::wrote(const std::string& path, bool gone)
{
    std::string mnt = board::kMount, rel;
    if (area_on_ && media_rel(mnt, board::kUserArea, path, rel) && area_rel(rel)) {
        refill(area_moves_, area_refilled_, rel, gone, false);
        if (is_list(path))
            area_moves_.push_back({"", rel, false});
    }
    if (!under(path, mnt))
        return;
    refill(moves_, refilled_, path.substr(mnt.size() + 1), gone, true);
    if (is_list(path))
        moved("", path);
}

bool Mtp::quiet(int64_t now) const
{
    return pid_ <= 0 || (fd_ >= 0 && !busy_ && (host_at_ < 0 || now - host_at_ >= kBatchQuietMs));
}

void Mtp::list_written(const std::string& path)
{
    std::string mnt = board::kMount;
    if (pid_ > 0 && is_list(path) && under(path, mnt))
        moves_.push_back({"", path.substr(mnt.size() + 1), true});
}

bool Mtp::take_moves(std::vector<M3uMove>& moves)
{
    if (moves_.empty() || (pid_ > 0 && card_mounted_ && !holding_))
        return false;
    moves.swap(moves_);
    moves_.clear();
    refilled_.clear();
    over_ = false;
    return true;
}

bool Mtp::take_area(int64_t now, std::vector<M3uMove>& moves)
{
    if (area_moves_.empty() || !quiet(now))
        return false;
    moves.swap(area_moves_);
    area_moves_.clear();
    area_refilled_.clear();
    area_over_ = false;
    return true;
}

void Mtp::line(const std::string& l, int64_t now)
{
    if (l == "ready") {
        if (!ready_)
            log_event("funeos: mtp umtprd ready\n");
        ready_ = true;
        return;
    }
    if (l == "mounted" || l == "unmounted") {
        unmounted_ = l == "unmounted";
        log_event("funeos: mtp store %s\n", l.c_str());
        return;
    }
    if (l == "part") {
        log_event("funeos: mtp part dir moved\n");
        return;
    }
    if (l.compare(0, 6, "floor ") == 0)
        return;
    if (l == "ro on" || l == "ro off") {
        ro_acked_ = l == "ro on";
        busy_after_ = -1;
        return;
    }
    if (l.compare(0, 5, "busy ") == 0) {
        int was = std::exchange(busy_, atoi(l.c_str() + 5));
        host_at_ = busy_ || was ? now : host_at_;
        if (ro_acked_)
            busy_after_ = busy_;
        return;
    }
    if (l.compare(0, 4, "log ") == 0) {
        fprintf(stderr, "funeos: mtp umtprd: %s\n", l.c_str() + 4);
        return;
    }
    size_t tab = l.find('\t');
    bool any = false;
    if (l.compare(0, 4, "add ") == 0 || l.compare(0, 4, "del ") == 0) {
        change(l.substr(4));
        wrote(l.substr(4), l[0] == 'd');
        any = true;
    } else if (l.compare(0, 5, "move ") == 0 && tab != std::string::npos) {
        std::string from = l.substr(5, tab - 5), to = l.substr(tab + 1);
        change(from);
        change(to);
        moved(from, to);
        if (is_list(to) && !is_list(from))
            moved("", to);
        any = true;
    }
    if (!any) {
        fprintf(stderr, "funeos: mtp umtprd line not known: %s\n", l.c_str());
        return;
    }
    if (batch_first_ < 0)
        batch_first_ = now;
    batch_last_ = host_at_ = now;
}

void Mtp::card(bool mounted, bool ro, const std::string& card_dir)
{
    card_mounted_ = mounted;
    card_ro_ = ro;
    if (!card_dir.empty())
        card_dir_ = card_dir;
    sync_store();
}

void Mtp::sync_store()
{
    if (pid_ <= 0 || fd_ < 0 || !ready_)
        return;
    if (!card_dir_.empty() && card_dir_ != part_sent_) {
        send(std::string("part ") + board::kMount + "/" + card_dir_ + "/mtp");
        part_sent_ = card_dir_;
    }
    bool want = card_mounted_ && !holding_;
    bool gate = gate_.want();
    if (want && (!store_on_ || card_ro_sent_ != card_ro_)) {
        send(std::string("mount ") + board::kMount + (card_ro_ ? " ro" : " rw"));
        store_on_ = true;
        unmounted_ = false;
        card_ro_sent_ = card_ro_;
    } else if (!want && store_on_) {
        send("unmount");
        store_on_ = false;
    }
    if (gate != gate_sent_) {
        send(gate ? "ro on" : "ro off");
        gate_sent_ = gate;
        ro_acked_ = false;
        busy_after_ = -1;
    }
}

void Mtp::read_lines(int64_t now)
{
    size_t got = 0;
    int lines = 0;
    more_ = false;
    while (fd_ >= 0) {
        if (got >= kReadBytes || lines >= kReadLines) {
            more_ = true;
            break;
        }
        char b[1024];
        ssize_t n = ::read(fd_, b, sizeof b);
        if (n > 0) {
            got += (size_t)n;
            buf_.append(b, (size_t)n);
            size_t at;
            while ((at = buf_.find('\n')) != std::string::npos) {
                std::string l = buf_.substr(0, at);
                buf_.erase(0, at + 1);
                line(l, now);
                lines++;
            }
            if (buf_.size() > 16384)
                buf_.clear();
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            break;
        log_event("funeos: mtp channel closed by umtprd\n");
        close_fd();
    }
}

void Mtp::poll(int64_t now)
{
    if (pid_ <= 0) {
        gate_.grant();
        return;
    }
    read_lines(now);
    if (!ready_ && !stopping_ && now - start_at_ >= kReadyMs) {
        std::string base = p_.proc + "/" + std::to_string(pid_), st = read_small(base + "/stat");
        std::string w = trim(read_small(base + "/wchan"));
        size_t r = st.rfind(')');
        std::string c = r != std::string::npos && r + 2 < st.size() ? st.substr(r + 2, 1) : "?";
        why_ = "not ready in " + std::to_string(kReadyMs) + " ms, state " + c + " wchan " + (w.empty() ? "?" : w);
        fprintf(stderr, "funeos: mtp umtprd %s\n", why_.c_str());
        failed_ = true;
        stop(now, 0);
    }
    if (hold_close_at_ >= 0) {
        if (held()) {
            hold_close_at_ = hold_kill_at_ = -1;
        } else if (now >= hold_kill_at_) {
            fprintf(stderr, "funeos: mtp umtprd still on the card at the release deadline, %s\n",
                    node_mode() ? "TERM sent" : "killed");
            hold_close_at_ = hold_kill_at_ = -1;
            stop(now, 0);
        } else if (now >= hold_close_at_ && fd_ >= 0) {
            fprintf(stderr, "funeos: mtp umtprd still on the card, channel closed\n");
            stop(now, (int)(hold_kill_at_ - now));
        }
    }
    if (kill_at_ >= 0 && now >= kill_at_) {
        if (node_mode())
            fprintf(stderr, "funeos: mtp umtprd %d still running at the stop bound, killed; the usb switch waits "
                            "for its exit, after a send to the computer ends\n",
                    (int)pid_);
        ops_.stop(pid_);
        kill_at_ = -1;
    }
    int code = 0;
    if (ops_.reap(pid_, &code)) {
        log_event("funeos: mtp umtprd exited %d%s\n", code, stopping_ && !failed_ ? "" : ", unexpected");
        exit_.expected = stopping_ && !failed_;
        exit_.ready = ready_;
        exit_.why = !why_.empty() ? why_ : (ready_ ? "exited " : "exited before ready ") + std::to_string(code);
        why_.clear();
        exited_ = true;
        if (exit_.ready)
            ends_.push_back({touched_eq_ || !exit_.expected, touched_art_ || !exit_.expected, !exit_.expected});
        pid_ = 0;
        ::unlink(p_.pidfile.c_str());
        close_fd();
        ready_ = stopping_ = false;
        kill_at_ = hold_close_at_ = hold_kill_at_ = -1;
        store_on_ = false;
        more_ = false;
        gate_.live(false);
        kill_strays();
        return;
    }
    sync_store();
    if (!gate_.want())
        return;
    if (!store_on_ || (gate_sent_ && ro_acked_ && busy_after_ == 0))
        gate_.grant();
}

bool Mtp::take_exit(MtpExit& x)
{
    if (!exited_)
        return false;
    exited_ = false;
    x = exit_;
    return true;
}

void Mtp::hold(HoldKind k, int64_t now)
{
    holding_ = true;
    if (pid_ <= 0)
        return;
    if (fd_ >= 0 && store_on_) {
        send("unmount");
        store_on_ = false;
    } else if (!store_on_) {
        unmounted_ = true;
    }
    if (k == HoldKind::Gone && !area_on_) {
        stop(now, kGoneKillMs);
        return;
    }
    hold_close_at_ = now + kHoldCloseMs;
    hold_kill_at_ = now + kHoldKillMs;
}

void Mtp::card_out()
{
    if (!area_ok_)
        return;
    holding_ = false;
    card_mounted_ = card_ro_ = false;
    sync_store();
}

bool Mtp::held() const
{
    if (pid_ > 0 && fd_ >= 0 && !unmounted_)
        return false;
    std::vector<pid_t> ps = uid_pids();
    if (pid_ > 0 && std::find(ps.begin(), ps.end(), pid_) == ps.end())
        ps.push_back(pid_);
    for (pid_t p : ps)
        if (on_card(p))
            return false;
    return true;
}

bool Mtp::on_card(pid_t pid) const
{
    std::string dir = p_.proc + "/" + std::to_string(pid) + "/fd";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return false;
    bool on = false;
    std::string mnt = board::kMount;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        char t[4096];
        ssize_t n = readlink((dir + "/" + e->d_name).c_str(), t, sizeof t - 1);
        if (n <= 0)
            continue;
        t[n] = 0;
        std::string target(t);
        if (target == mnt || under(target, mnt)) {
            on = true;
            break;
        }
    }
    closedir(d);
    return on;
}

std::vector<pid_t> Mtp::uid_pids() const
{
    std::vector<pid_t> out;
    if (board::kMtpId <= 0)
        return out;
    DIR* d = opendir(p_.proc.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d)) {
        char* end = nullptr;
        long n = strtol(e->d_name, &end, 10);
        if (n <= 0 || *end)
            continue;
        std::string s = read_small(p_.proc + "/" + e->d_name + "/status");
        size_t at = s.find("\nUid:");
        if (at != std::string::npos && strtol(s.c_str() + at + 5, nullptr, 10) == board::kMtpId)
            out.push_back((pid_t)n);
    }
    closedir(d);
    return out;
}

int Mtp::own_node() const
{
    unsigned ma = 0, mi = 0;
    if (sscanf(read_small(p_.node_sys).c_str(), "%u:%u", &ma, &mi) != 2) {
        fprintf(stderr, "funeos: mtp %s names no device\n", p_.node_sys.c_str());
        return ENODEV;
    }
    int fd = ::open(p_.node.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno;
    struct stat st;
    int e = 0;
    if (fstat(fd, &st) != 0) {
        e = errno;
    } else if (!S_ISCHR(st.st_mode) || major(st.st_rdev) != ma || minor(st.st_rdev) != mi) {
        fprintf(stderr, "funeos: mtp %s is not the device %u:%u\n", p_.node.c_str(), ma, mi);
        e = ENODEV;
    } else if (fchownat(fd, "", 0, (gid_t)board::kMtpId, AT_EMPTY_PATH) != 0 ||
               chmod(("/proc/self/fd/" + std::to_string(fd)).c_str(), 0660) != 0) {
        e = errno;
    }
    ::close(fd);
    return e;
}

bool Mtp::left()
{
    if (node_mode())
        kill_strays();
    return !uid_pids().empty();
}

void Mtp::kill_strays()
{
    if (node_mode()) {
        std::vector<pid_t> seen;
        for (pid_t p : uid_pids()) {
            if (p == pid_)
                continue;
            seen.push_back(p);
            if (std::find(killed_.begin(), killed_.end(), p) != killed_.end())
                continue;
            fprintf(stderr, "funeos: mtp uid process %d killed\n", (int)p);
            ops_.stop(p);
        }
        killed_ = seen;
        return;
    }
    bool any = false;
    for (pid_t p : uid_pids()) {
        if (p == pid_)
            continue;
        fprintf(stderr, "funeos: mtp uid process %d killed\n", (int)p);
        ops_.stop(p);
        any = true;
    }
    if (any && pid_ <= 0)
        ops_.kill_uid(board::kMtpId);
}

void Mtp::resume()
{
    holding_ = false;
    hold_close_at_ = hold_kill_at_ = -1;
    sync_store();
}

bool Mtp::take_batch(int64_t now, std::vector<std::string>& paths, bool& all)
{
    if (!pending())
        return false;
    bool session = pid_ <= 0;
    if (!session && now - batch_last_ < kBatchQuietMs && now - batch_first_ < kBatchCapMs)
        return false;
    paths.swap(batch_);
    batch_.clear();
    all = batch_all_;
    batch_all_ = false;
    batch_first_ = batch_last_ = -1;
    sync_floor();
    return true;
}

void Mtp::sync_floor()
{
    if (pid_ <= 0 || fd_ < 0 || !ready_ || !area_ok_)
        return;
    uint64_t kib = area_floor(p_.data) >> 10;
    if ((kib > floor_kib_ ? kib - floor_kib_ : floor_kib_ - kib) < 1024)
        return;
    floor_kib_ = kib;
    send(std::string("floor ") + board::kUserArea + " " + std::to_string(kib));
}

bool Mtp::take_art()
{
    bool b = art_new_;
    art_new_ = false;
    return b;
}

bool Mtp::take_end(MtpEnd& e)
{
    if (ends_.empty() || pending())
        return false;
    e = ends_.front();
    ends_.pop_front();
    return true;
}

int64_t Mtp::next_at(int64_t now) const
{
    if (pid_ <= 0)
        return pending() ? now : ends_.empty() ? INT64_MAX : now + 1000;
    if (more_)
        return now;
    int64_t t = now + 1000;
    if (!ready_)
        t = std::min(t, now + 100);
    if (gate_.want() || holding_ || hold_close_at_ >= 0 || stopping_)
        t = std::min(t, now + 50);
    if (pending())
        t = std::min(t, std::min(batch_last_ + kBatchQuietMs, batch_first_ + kBatchCapMs));
    if (!area_moves_.empty() && !busy_ && fd_ >= 0)
        t = std::min(t, host_at_ + kBatchQuietMs);
    return std::max(t, now);
}

}
