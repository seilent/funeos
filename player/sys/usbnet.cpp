#include "usbnet.h"

#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <net/if.h>
#include <netinet/in.h>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../svc/spawn.h"
#include "../web/host.h"
#include "sd.h"
#include "usb.h"
#include "usbalias.h"

namespace fd {

namespace {

constexpr size_t kUnitIdHex = 32, kSocUidHex = 16;
constexpr uint64_t kAddrSalts = 64;
constexpr const char* kMask = "255.255.255.252";
constexpr const char* kAliasMask = "255.255.255.255";
constexpr const char* kAliasLabel = ":1";
constexpr uint64_t kDhcpAs = 4ull << 20;
constexpr uint64_t kDhcpFiles = 16;
constexpr uint64_t kDhcpFsize = 64 << 10;
constexpr int kReapTries = 1000;
constexpr useconds_t kReapStepUs = 1000;
constexpr bool kCopyJail = board::kUsbWeb && !board::kExecveat;
constexpr bool kIdMade = std::string_view(board::kUnitIdFile).substr(0, 6) == "/data/";
const std::vector<std::string> kDhcpArgv = {"udhcpd", "-f", "-a", "500", "/udhcpd.conf"};

bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }

std::string id_of(const std::string& path, std::string& why)
{
    std::string t = read_small(path);
    if (t.empty()) {
        why = "not read";
        return "";
    }
    size_t at = t.compare(0, 8, "CHIP_ID:") == 0 ? 0 : t.find("\nCHIP_ID:");
    bool chip = at != std::string::npos, soc = !chip && !*board::kUsbWebModule && !kIdMade;
    if (chip)
        at = t.find(':', at) + 1;
    std::string v = trim(chip ? t.substr(at, t.find('\n', at) - at) : t);
    char f = soc ? 'F' : 'f';
    if (v.size() != (soc ? kSocUidHex : kUnitIdHex))
        why = (soc ? "no CHIP_ID line, length " : "length ") + std::to_string(v.size());
    else if (v.find_first_not_of(soc ? "0123456789ABCDEF" : "0123456789abcdef") != std::string::npos)
        why = soc ? "not upper case hex" : "not lower case hex";
    else if (v.find_first_not_of('0') == std::string::npos || v.find_first_not_of(f) == std::string::npos)
        why = "blank";
    return why.empty() ? v : "";
}

int dir_fd(const std::string& p, mode_t m)
{
    int f = ::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (f < 0)
        return -errno;
    struct stat st;
    int e = fstat(f, &st) != 0 ? errno : st.st_uid != 0 ? EPERM : fchmod(f, m) != 0 ? errno : 0;
    if (!e)
        return f;
    ::close(f);
    return -e;
}

bool skipped(unsigned b) { return b <= 1 || b == 42 || b == 43 || b == 88 || (b >= 96 && b <= 111) || b == 244; }

int if_io(const std::string& dev, unsigned long req, ifreq& r)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return errno;
    memcpy(r.ifr_name, dev.c_str(), dev.size() + 1);
    int e = ioctl(s, req, &r) == 0 ? 0 : errno;
    ::close(s);
    return e;
}

int if_addr(const std::string& dev, unsigned long req, const std::string& ip)
{
    ifreq r{};
    sockaddr_in a{};
    a.sin_family = AF_INET;
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1)
        return EINVAL;
    memcpy(&r.ifr_addr, &a, sizeof a);
    return if_io(dev, req, r);
}

int if_up(const std::string& dev, bool up)
{
    ifreq r{};
    if (int e = if_io(dev, SIOCGIFFLAGS, r))
        return e;
    short f = (short)(up ? r.ifr_flags | IFF_UP : r.ifr_flags & ~IFF_UP);
    if (f == r.ifr_flags)
        return 0;
    r.ifr_flags = f;
    return if_io(dev, SIOCSIFFLAGS, r);
}

constexpr int kVarDepth = 16;

int clear_tree(int at, const char* name, int depth)
{
    if (unlinkat(at, name, 0) == 0)
        return 0;
    if (errno != EISDIR)
        return errno;
    if (depth <= 0)
        return ELOOP;
    int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno;
    DIR* d = fdopendir(fd);
    if (!d) {
        int e = errno;
        ::close(fd);
        return e;
    }
    std::vector<std::string> names;
    while (dirent* e = readdir(d))
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            names.push_back(e->d_name);
    int err = 0;
    for (const std::string& n : names) {
        int e = clear_tree(dirfd(d), n.c_str(), depth - 1);
        if (e != 0 && e != ENOENT && err == 0)
            err = e;
    }
    closedir(d);
    if (err != 0)
        return err;
    return unlinkat(at, name, AT_REMOVEDIR) == 0 ? 0 : errno;
}

}

UsbNet::UsbNet(const std::string& root, const std::string& run_dir, SysOps& ops)
    : root_(root), dir_(run_dir + "/usbnet"), chroot_(dir_ + "/root"), fail_(run_dir + "/funeos.fail"), ops_(ops)
{
    if (!usb_web_listed())
        return;
    stale();
    read_id();
}

std::string UsbNet::read_id()
{
    std::string why, id = id_of(root_ + board::kUnitIdFile, why);
    for (uint64_t i = 0; !id.empty() && dap_.empty() && i < kAddrSalts; i++) {
        uint64_t n = hash64(id, hash64("usbnet", i)) % (65536ull * 62);
        unsigned net = (unsigned)(n / 62), base = 4 * (unsigned)(n % 62 + 1);
        if (skipped(net >> 8))
            continue;
        std::string p = "10." + std::to_string(net >> 8) + "." + std::to_string(net & 255) + ".";
        dap_ = p + std::to_string(base + 1);
        host_ = p + std::to_string(base + 2);
    }
    if (dap_.empty())
        return why.empty() ? "no address" : why;
    id_ = id;
    return "";
}

void UsbNet::stale()
{
    std::string rec = dir_ + "/spawned";
    unsigned long long p = 0, t = 0;
    if (sscanf(read_small(rec).c_str(), "%llu %llu", &p, &t) == 2 && p > 1 && p <= INT_MAX && t &&
        started((pid_t)p) == t) {
        std::string c = read_small(root_ + "/proc/" + std::to_string(p) + "/cmdline"), want;
        for (const std::string& a : kDhcpArgv)
            want += a + '\0';
        if (c == want) {
            ops_.stop((pid_t)p);
            fail("stale", "udhcpd " + std::to_string(p) + " killed");
        }
    }
    ::unlink(rec.c_str());
}

uint64_t UsbNet::started(pid_t p) const
{
    std::string st = read_small(root_ + "/proc/" + std::to_string(p) + "/stat");
    size_t at = st.rfind(')');
    unsigned long long v = 0;
    if (at == std::string::npos ||
        sscanf(st.c_str() + at + 1,
               " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &v) != 1)
        return 0;
    return v;
}

bool UsbNet::fail(const std::string& step, const std::string& why)
{
    fprintf(stderr, "funeos: usb net %s failed, %s\n", step.c_str(), why.c_str());
    fail_record(fail_, "usb", "net " + step + " " + why);
    failed_ = true;
    return false;
}

void UsbNet::poll(bool want)
{
    if (pid_ > 0) {
        int st = 0;
        pid_t r = waitpid(pid_, &st, WNOHANG);
        if (r == pid_ || (r < 0 && errno == ECHILD)) {
            pid_ = 0;
            term_ = hung_ = false;
            if (up_) {
                if constexpr (board::kUsbWeb)
                    fail("exit", web_exit_text(r > 0 ? st : -1));
                stop();
            } else {
                clean();
            }
        } else if (!up_ && started(pid_) == start_) {
            if (term_ && !hung_)
                fail("hang", "udhcpd " + std::to_string(pid_) + " alive after SIGTERM");
            hung_ = hung_ || term_;
            ::kill(pid_, term_ ? SIGKILL : SIGTERM);
            term_ = true;
        }
    }
    if (!want && up_)
        stop();
    else if (want && !up_ && !failed_ && pid_ <= 0 && !bring_up())
        stop();
}

bool UsbNet::bring_up()
{
    if (dap_.empty())
        return fail("id", "no address");
    std::string at = *board::kUsbWebModule ? std::string(kUsbWebParams) + "/ifname"
                                           : board::kernel().gadget_path + std::string("/functions/ncm.usb0/ifname");
    std::string n = trim(read_small(root_ + at));
    if (n.empty() || n.size() >= IFNAMSIZ || n.find_first_of("/%:") != std::string::npos)
        return fail("ifname", n.empty() ? "not read" : "not a name");
    if (n.size() + strlen(kAliasLabel) >= IFNAMSIZ)
        return fail("ifname", "no room for the alias label");
    if_ = n;
    if (!sysctls() || !address() || !dhcp())
        return false;
    up_ = true;
    log_event("funeos: usb net %s up, udhcpd %d\n", if_.c_str(), (int)pid_);
    return true;
}

bool UsbNet::sysctls()
{
    struct Ctl {
        std::string key;
        const char *want, *also;
        bool put;
    };
    std::string n = root_ + "/proc/sys/net/", c = "ipv4/conf/" + if_ + "/";
    std::vector<Ctl> list = {{"ipv4/ip_forward", "0", nullptr, false},
                             {c + "forwarding", "0", nullptr, false},
                             {"ipv4/conf/all/rp_filter", "0", "1", false},
                             {"ipv4/conf/all/accept_redirects", "0", nullptr, false},
                             {c + "rp_filter", "1", nullptr, true},
                             {c + "accept_redirects", "0", nullptr, true},
                             {c + "arp_ignore", "1", nullptr, true},
                             {c + "arp_announce", "2", nullptr, true}};
    if (exists(n + "ipv6"))
        list.push_back({"ipv6/conf/" + if_ + "/disable_ipv6", "1", nullptr, true});
    for (const Ctl& k : list) {
        if (int e = k.put ? ops_.put(n + k.key, k.want) : 0)
            return fail("sysctl " + k.key, strerror(e));
        std::string v = trim(read_small(n + k.key));
        if (v != k.want && (!k.also || v != k.also))
            return fail("sysctl " + k.key, "read " + (v.empty() ? std::string("nothing") : v));
    }
    return true;
}

bool UsbNet::address()
{
    const char* step = "down";
    int e = if_up(if_, false);
    if (!e) {
        step = "address";
        addr_ = true;
        e = if_addr(if_, SIOCSIFADDR, dap_);
    }
    if (!e) {
        step = "netmask";
        e = if_addr(if_, SIOCSIFNETMASK, kMask);
    }
    if (!e) {
        step = "alias";
        e = if_addr(if_ + kAliasLabel, SIOCSIFADDR, kUsbAlias);
    }
    if (!e) {
        step = "alias netmask";
        e = if_addr(if_ + kAliasLabel, SIOCSIFNETMASK, kAliasMask);
    }
    if (!e) {
        step = "up";
        e = if_up(if_, true);
    }
    if (e)
        return fail(std::string("ioctl ") + step, strerror(e));
    return true;
}

bool UsbNet::dhcp()
{
    if ((::mkdir(dir_.c_str(), 0700) != 0 && errno != EEXIST) ||
        (::mkdir(chroot_.c_str(), 0755) != 0 && errno != EEXIST))
        return fail("dir", strerror(errno));
    int top = dir_fd(dir_, 0700);
    int rfd = top < 0 ? top : dir_fd(chroot_, 0755);
    if (top >= 0)
        ::close(top);
    if (rfd < 0)
        return fail("dir", strerror(-rfd));
    std::string why = kCopyJail ? "" : reset_var(), step = "var", cp = chroot_ + "/udhcpd.conf";
    std::string conf = "interface " + if_ + "\nstart " + host_ + "\nend " + host_ + "\nmax_leases 1\nstatic_lease " +
                       usb_mac(id_, "host_addr") + " " + host_ + "\noption subnet " + kMask +
                       "\noption staticroutes " + kUsbAlias + "/32 0.0.0.0\noption msstaticroutes " + kUsbAlias +
                       "/32 0.0.0.0\noption lease 3600\nconflict_time 10\ndecline_time 10\nlease_file /var/leases\n"
                       "pidfile /var/udhcpd.pid\nauto_time 0\n";
    if (why.empty() && !kCopyJail) {
        step = "conf";
        if (!write_atomic(cp, conf.data(), conf.size(), cp + ".tmp", 0644) ||
            fchmodat(rfd, "udhcpd.conf", 0644, 0) != 0)
            why = strerror(errno);
    }
    ::close(rfd);
    if (!why.empty())
        return fail(step, why);
    int exe = ::open((root_ + "/bin/busybox").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    std::string bad;
    if (exe < 0 || fstat(exe, &st) != 0)
        bad = strerror(errno);
    else if (!S_ISREG(st.st_mode))
        bad = "not a regular file";
    else if (st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)))
        bad = "not root owned or group or world writable";
    if (!bad.empty()) {
        if (exe >= 0)
            ::close(exe);
        return fail("busybox", bad);
    }
    SvcSpawn s;
    s.exe = exe;
    s.log = log_info_on() ? 2 : -1;
    s.uid = (uid_t)board::kDhcpId;
    s.gid = (gid_t)board::kDhcpId;
    s.pdeath = true;
    s.root = chroot_;
    s.name = kDhcpArgv[0];
    s.argv = kDhcpArgv;
    s.limits = {{RLIMIT_AS, kDhcpAs}, {RLIMIT_NPROC, 1}, {RLIMIT_NOFILE, kDhcpFiles}, {RLIMIT_CORE, 0}};
    if (s.log < 0)
        s.limits.push_back({RLIMIT_FSIZE, kDhcpFsize});
    s.ambient = {CAP_NET_RAW, CAP_NET_BIND_SERVICE};
    if (kCopyJail) {
        s.copy = true;
        s.conf_name = "udhcpd.conf";
        s.conf = conf;
    }
    pid_t pid = -1;
    if constexpr (board::kUsbWeb)
        pid = svc_spawn(s);
    int e = errno;
    ::close(exe);
    if (pid <= 0)
        return fail("spawn", strerror(e));
    pid_ = pid;
    ran_ = true;
    term_ = hung_ = false;
    start_ = started(pid);
    if (!start_)
        return fail("record", "start time not read");
    std::string rec = std::to_string(pid) + " " + std::to_string(start_) + "\n", rp = dir_ + "/spawned";
    if (!write_atomic(rp, rec.data(), rec.size(), rp + ".tmp", 0600))
        return fail("record", strerror(errno));
    return true;
}

std::string UsbNet::reset_var()
{
    int r = ::open(chroot_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (r < 0)
        return std::string("open root ") + strerror(errno);
    std::string why;
    if (int e = clear_tree(r, "var", kVarDepth); e != 0 && e != ENOENT)
        why = std::string("remove ") + strerror(e);
    if (why.empty() && mkdirat(r, "var", 0700) != 0)
        why = std::string("mkdir ") + strerror(errno);
    int fresh = why.empty() ? openat(r, "var", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    if (why.empty() && (fresh < 0 || fchown(fresh, (uid_t)board::kDhcpId, (gid_t)board::kDhcpId) != 0))
        why = std::string("chown ") + strerror(errno);
    if (fresh >= 0)
        ::close(fresh);
    ::close(r);
    return why;
}

void UsbNet::clean()
{
    if (!ran_)
        return;
    ran_ = false;
    std::string why = kCopyJail ? "" : reset_var();
    if (!why.empty())
        fail("var", why);
    ::unlink((dir_ + "/spawned").c_str());
}

void UsbNet::stop()
{
    bool was = up_;
    up_ = false;
    if (pid_ > 0 && !term_ && started(pid_) == start_) {
        ::kill(pid_, SIGTERM);
        term_ = true;
    }
    for (int i = 0; term_ && i < kReapTries && pid_ > 0; i++) {
        int st = 0;
        pid_t r = waitpid(pid_, &st, WNOHANG);
        if (r == pid_ || (r < 0 && errno == ECHILD)) {
            pid_ = 0;
            term_ = hung_ = false;
        } else {
            usleep(kReapStepUs);
        }
    }
    if (addr_) {
        addr_ = false;
        int e = if_up(if_, false);
        int a = e ? 0 : if_addr(if_ + kAliasLabel, SIOCSIFADDR, "0.0.0.0");
        e = e ? e : if_addr(if_, SIOCSIFADDR, "0.0.0.0");
        e = e ? e : a;
        if (e)
            fail("ioctl clear", strerror(e));
    }
    if (pid_ <= 0)
        clean();
    if (was)
        log_event("funeos: usb net down\n");
}

}
