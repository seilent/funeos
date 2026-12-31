#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <string>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/ifaces.h"
#include "../lib/cards.h"
#include "../lib/instwords.h"
#include "../lib/util.h"
#include "../sys/a105update.h"
#include "../sys/a105upt.h"
#include "../sys/battery.h"
#include "../sys/bootscreen.h"
#include "../sys/update.h"

namespace {

constexpr char kFbmsg[] = "/usr/bin/funeos-fbmsg";
constexpr char kPlayer[] = "/usr/bin/funeos";
constexpr char kFont[] = "/usr/share/funeos/fonts/selawk.ttf";
constexpr char kGadget[] = "/sys/class/android_usb/android0";
constexpr char kRun[] = "/tmp/funeos";
constexpr char kData[] = "/data";
constexpr char kKeepSeen[] = "/data/funeos/recovery.sum";
constexpr int64_t kDrawMs = 5000;
constexpr unsigned kDoneS = 6, kComputerS = 60;
constexpr bool kRk = fd::board::kUpdateKind == fd::board::UpdateKind::RkRec;
constexpr int kMenuRc = 3;
static_assert(fd::kWriterIface == 1 && fd::kRecVersion == 1);

int usage()
{
    fprintf(stderr, "usage: funeos-writer run|early%s|arm --ready|arm FILE [--older]|arm --go|arm --drop\n",
            kRk ? "|install [--older] FILE|keep|proven" : "|once|sony-back|bootscreen show|fune|stock");
    return 64;
}

void say(const std::string& s)
{
    fprintf(stderr, "%s\n", s.c_str());
    int k = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (k < 0)
        return;
    std::string l = s + "\n";
    if (write(k, l.data(), l.size()) < 0)
        perror("funeos-writer: kmsg");
    close(k);
}

std::string line_of(const std::string& path)
{
    std::string t = fd::read_text(path);
    return t.substr(0, t.find('\n'));
}

bool usb_put(const std::string& name, const char* v)
{
    int f = open((std::string(kGadget) + "/" + name).c_str(), O_WRONLY | O_CLOEXEC);
    size_t n = strlen(v);
    bool ok = f >= 0 && write(f, v, n) == (ssize_t)n;
    if (f >= 0)
        close(f);
    if (!ok)
        say("funeos-writer: usb " + name + " not set to " + v);
    return ok;
}

void charge_gadget()
{
    if (!line_of(std::string(kGadget) + "/f_mass_storage/lun/file").empty()) {
        say("funeos-writer: usb storage has a medium, gadget left as it is");
        return;
    }
    if (!usb_put("enable", "0") || !usb_put("functions", "mass_storage"))
        return;
    usb_put("f_mass_storage/nluns", "1");
    usb_put("MaxPower", "500");
    usb_put("SelfPowered", "0");
    usb_put("enable", "1");
}

void draw(const std::vector<std::string>& lines)
{
    std::vector<std::string> argv{kFbmsg, kFont};
    argv.insert(argv.end(), lines.begin(), lines.end());
    std::string out;
    bool cut = false;
    int rc = fd::spawn_for(argv, kDrawMs, nullptr, out, cut);
    if (rc != 0)
        say(std::string("funeos-writer: ") + kFbmsg + (cut ? " cut at 5 s" : " exit " + std::to_string(rc)));
}

std::vector<int> keys()
{
    std::vector<int> fds;
    DIR* d = opendir("/dev/input");
    if (!d)
        return fds;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        int f = open((std::string("/dev/input/") + e->d_name).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (f >= 0)
            fds.push_back(f);
    }
    closedir(d);
    return fds;
}

bool pressed(const std::vector<int>& fds)
{
    input_event ev;
    bool hit = false;
    for (int f : fds)
        while (read(f, &ev, sizeof ev) == (ssize_t)sizeof ev)
            hit = hit || (ev.type == EV_KEY && ev.code == fd::board::kKeyPower && ev.value == 1);
    return hit;
}

int capacity()
{
    std::string t = line_of(std::string(fd::board::kBatterySupply) + "/capacity");
    return t.empty() ? -1 : atoi(t.c_str());
}

bool charger()
{
    return fd::ext_power(line_of(fd::board::kAcOnline) == "1", line_of(fd::board::kUsbOnline) == "1", false,
                         line_of(std::string(fd::board::kBatterySupply) + "/status"));
}

int bootscreen(const std::string& op)
{
    int rc = -1, level = capacity();
    if constexpr (!kRk) {
        if ((op == "fune" || op == "stock") && level < fd::update_battery_min() && !charger()) {
            printf("bootscreen picture untouched, battery %d %%, want %d %% or a charger\n", level,
                   fd::update_battery_min());
            return (int)fd::ScreenEnd::LowBattery;
        }
        rc = fd::screen_verb(op);
    }
    return rc < 0 ? usage() : rc;
}

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50) || defined(FD_BOARD_DX160)
class Percent {
public:
    explicit Percent(const fd::UpdEnv& env)
    {
        uint8_t s[fd::kMiscSector];
        known_ = fd::sector_read(env.misc, s, env.io) == fd::AbError::Ok && fd::rec_decode(s, r_) == fd::RecRead::Mine;
    }
    bool page(const std::string& status)
    {
        if (status == status_)
            return all_ > 0;
        status_ = status;
        done_ = shown_ = 0;
        drawn_at_ = now_ms();
        all_ = known_ && status == "checking the update" ? check() : 0;
        const std::string of = " of " + std::to_string(fd::board::kRecNames.size());
        for (size_t i = 0; known_ && i < fd::board::kRecNames.size(); i++)
            if (status == "writing " + std::to_string(i + 1) + of)
                all_ = kRk || std::string(fd::board::kRecNames[i]) == "android" ? 3 * chunks(r_.e[i].size) + 2
                                                                                : 2 * chunks(r_.e[i].size);
        return all_ > 0;
    }
    std::string text() const { return std::to_string(shown_) + "%"; }
    void step()
    {
        if (all_ == 0)
            return;
        done_++;
        uint64_t p = done_ < all_ ? done_ * 100 / all_ : 99;
        int64_t now = now_ms();
        if (p == shown_ || now - drawn_at_ < 1000)
            return;
        shown_ = p;
        draw({status_, text()});
        drawn_at_ = now_ms();
        if (drawn_at_ - now > 1000)
            all_ = 0;
    }

private:
    static uint64_t chunks(uint64_t n) { return (n + fd::kCopyChunk - 1) / fd::kCopyChunk; }
    uint64_t check() const
    {
        uint64_t n = 0;
        for (size_t i = 0; i < fd::board::kRecNames.size(); i++)
            n += chunks(r_.e[i].size);
        return n * (r_.state == fd::RecState::Armed ? 2 : 1) + chunks(r_.file_size);
    }

    fd::UpdRecord r_;
    std::string status_;
    uint64_t all_ = 0, done_ = 0, shown_ = 0;
    int64_t drawn_at_ = 0;
    bool known_ = false;
};

Percent* percent = nullptr;
#endif

bool writing(const fd::UpdEnv& env)
{
    uint8_t s[fd::kMiscSector];
    fd::UpdRecord r;
    return fd::sector_read(env.misc, s, env.io) == fd::AbError::Ok && fd::rec_decode(s, r) == fd::RecRead::Mine &&
           r.state == fd::RecState::Writing;
}

bool held(const fd::UpdEnv& env)
{
    uint8_t s[fd::kMiscSector];
    fd::UpdRecord r;
    if (fd::sector_read(env.misc, s, env.io) != fd::AbError::Ok)
        return false;
    fd::RecRead rd = fd::rec_decode(s, r);
    if (kRk)
        return rd == fd::RecRead::Mine ? r.state == fd::RecState::Writing
                                       : rd == fd::RecRead::None && fd::rec_magic(s);
    return rd == fd::RecRead::Mine && r.count > fd::kUpdBoots;
}

std::string data_other()
{
    struct stat d, c;
    std::string node;
    if constexpr (kRk)
        node = fd::emmc_part("userdata");
    else
        node = fd::dumchar_part("contents");
    if (node.empty() || stat(node.c_str(), &c) != 0 || stat(kData, &d) != 0 || d.st_dev != c.st_rdev)
        return std::string(kData) + " is not the " + (kRk ? "userdata" : "contents") + " partition";
    return "";
}

std::string removed(const fd::UpdEnv& env, const std::string& word)
{
    if (word != "ok")
        return "";
    std::string other = data_other();
    if (!other.empty())
        return other;
    if (fd::board::kPlayerPkg) {
        std::string w = fd::upd_player_off("funeos-writer");
        if (!w.empty())
            return w;
    }
    return fd::upt_drop_on_ok(word, env.data_dir) ? "" : "the staged image was not removed";
}

int early()
{
    fd::UpdEnv env = fd::upd_env();
    if constexpr (kRk) {
        const char* rd = getenv("FUNEOS_RUN_DIR");
        if (rd && *rd)
            env.run_dir = rd;
    }
    std::string word, why;
    fd::Early e = fd::upd_early(env, word, why, [&env](const std::string& w) { return removed(env, w); });
    if (!why.empty())
        printf("funeos-writer: early: %s\n", why.c_str());
    if (kRk && e == fd::Early::Rearm)
        word = "held";
    const char* run = getenv("FUNEOS_RUN_DIR");
    std::string dir = run && *run ? run : kRun;
    if (!word.empty() && !fd::write_atomic(dir + "/funeos.update", word.data(), word.size()))
        fprintf(stderr, "funeos-writer: %s/funeos.update not written\n", dir.c_str());
    return fd::upd_early_rc(e);
}

int arm(int argc, char** argv)
{
    char name[] = "funeos", verb[] = "--arm";
    std::vector<char*> a{name, verb};
    a.insert(a.end(), argv + 2, argv + argc);
    a.push_back(nullptr);
    execv(kPlayer, a.data());
    printf("%s%s not started: %s\n", fd::instwords::refused(fd::instwords::kArm).c_str(), kPlayer, strerror(errno));
    return 1;
}

int stage_space(const std::string& dir, uint64_t& avail, uint64_t& total)
{
    int e = fd::dir_space(dir, avail, total);
    avail -= std::min(avail, fd::kUpdStageReserve);
    return e;
}

int refused(const std::string& why, const std::string& text)
{
    say("funeos-writer: install refused: " + why);
    printf("%s\n", text.c_str());
    return 1;
}

int install(const std::string& from, bool older)
{
    if constexpr (kRk) {
        if (access((std::string(kRun) + "/funeos.booted").c_str(), F_OK) == 0) {
            fprintf(stderr, "funeos-writer: install only from the recovery menu\n");
            return 64;
        }
        fd::UpdEnv env = fd::upd_env();
        env.recovery = true;
        env.image_seq = fd::read_seq(std::string(kRun) + "/funeos.imageseq");
        const uint32_t top = std::max(env.own_seq, env.image_seq);
        fd::UpdWriter own;
        own.fd = fd::rk_own_writer(env, own.size, own.sha);
        if (own.fd < 0)
            return refused("no writer", fd::upt_arm_text("no writer"));
        fd::UptInfo info;
        fd::UptCheck c = fd::a105_check_upt(from, nullptr, nullptr, &info, top, &env);
        if (c != fd::UptCheck::Ok)
            return refused(info.why.empty() ? from + " not checked" : info.why,
                           info.why.empty() ? fd::upt_arm_text(c == fd::UptCheck::Missing ? "no file" : "container: ")
                                            : info.why);
        std::string why = info.sign == fd::UptSign::Unsigned          ? "unsigned, " + info.why
                          : info.sign == fd::UptSign::Older && !older ? "older"
                                                                      : "";
        if (!why.empty())
            return refused(why, fd::upt_arm_text(why));
        why = data_other();
        if (!why.empty())
            return refused(why, fd::upt_keep_text(why));
        if (info.sign == fd::UptSign::Older) {
            std::string left = std::string(kData) + "/funeos/fw.left", seq = std::to_string(top) + "\n";
            if (!fd::write_atomic(left, seq.data(), seq.size(), left + ".tmp", 0600))
                say("funeos-writer: " + left + " not written");
        }
        fd::UptKeepIo io;
        io.space = stage_space;
        why = fd::upt_keep(from, env.data_dir, io);
        if (!why.empty())
            return refused("copy " + why, fd::upt_keep_text(why));
        env.version = info.version;
        why = fd::upd_arm(env, fd::RecKind::Update, env.data_dir + "/" + fd::board::kUpdateFile, {}, &own, older);
        if (!why.empty()) {
            fd::upt_drop_on_ok("ok", env.data_dir);
            return refused("arm " + why, fd::upt_result_text("arm " + why));
        }
        say("funeos-writer: install armed, " + info.version + ", seq " + std::to_string(info.seq));
        return 0;
    }
    return usage();
}

int keep()
{
    if constexpr (kRk) {
        fd::lower_priority(19, true);
        std::string done;
        std::string why = fd::rk_keep(
            fd::upd_env(), kKeepSeen, [] { return capacity() >= fd::update_battery_min() || charger(); }, done);
        if (!why.empty() || !done.empty())
            say("funeos-writer: keep: " + (why.empty() ? done : why));
        return why.empty() ? 0 : 1;
    }
    return usage();
}

}

int main(int argc, char** argv)
{
    if (argc == 2 && strcmp(argv[1], "early") == 0)
        return early();
    if (!kRk && argc == 2 && strcmp(argv[1], "sony-back") == 0) {
        std::string w = fd::nwa_sony_back(fd::upd_env());
        printf("funeos-writer: sony-back: %s\n", w.empty() ? "written and read back" : w.c_str());
        return w.empty() ? 0 : 1;
    }
    if (argc == 3 && strcmp(argv[1], "bootscreen") == 0)
        return bootscreen(argv[2]);
    if (argc > 1 && strcmp(argv[1], "arm") == 0)
        return arm(argc, argv);
    if constexpr (kRk) {
        bool older = argc == 4 && strcmp(argv[2], "--older") == 0;
        if ((argc == 3 || older) && strcmp(argv[1], "install") == 0 &&
            fd::base_of(argv[argc - 1]) == fd::board::kUpdateFile)
            return install(argv[argc - 1], older);
        if (argc == 2 && strcmp(argv[1], "keep") == 0)
            return keep();
        if (argc == 2 && strcmp(argv[1], "proven") == 0)
            return fd::board::kMenuProven ? 0 : 1;
    }
    bool once = !kRk && argc == 2 && strcmp(argv[1], "once") == 0;
    if (!once && (argc != 2 || strcmp(argv[1], "run") != 0))
        return usage();
    if (getppid() != 1) {
        fprintf(stderr, "funeos-writer: run only from the writer ramdisk's /init\n");
        return 64;
    }
    if (once) {
        std::string w = fd::nwa_once(fd::UpdEnv{}, false);
        if (!w.empty())
            say("funeos-writer: " + w);
        return w.empty() ? 0 : 1;
    }
    fd::mkdirs(kRun);
    if constexpr (!kRk)
        charge_gadget();
    fd::UpdEnv env = fd::upd_env();
    env.run_dir = kRun;
    env.tmp_dir = std::string(kRun) + "/update";
    env.battery_min = fd::update_battery_min();
    if constexpr (!kRk) {
        std::string w = fd::nwa_once(env, false);
        if (!w.empty())
            say("funeos-writer: " + w);
    }
    std::vector<int> fds = keys();
    std::vector<std::string> shown;
    std::string data = std::string(kRun) + "/mnt-data";
    fd::UpdHooks h;
    h.log = say;
    const std::vector<std::string> computer{fd::kUpdComputer, "hold play and volume down"};
    bool done = false, low = false;
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50) || defined(FD_BOARD_DX160)
    Percent moves(env);
    percent = &moves;
    h.feed = [] { percent->step(); };
#endif
    h.show = [&shown, &computer, &done, &low](const fd::UpdShow& s) {
        std::vector<std::string> l{s.status};
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50) || defined(FD_BOARD_DX160)
        if (percent->page(s.status))
            l.push_back(percent->text());
#endif
        low = s.status == fd::kUpdPlug;
        done = s.status == fd::kUpdDone;
        if (done)
            l = {"restarting"};
        if (s.status == "waiting for charge")
            l = {"connect a charger", s.capacity >= 0 ? std::to_string(s.capacity) + "%" : std::string()};
        if (s.status == fd::kUpdComputer)
            l = computer;
        if (l != shown)
            draw(l);
        shown = l;
    };
    h.capacity = capacity;
    h.charger = charger;
    h.power = [&fds] { return pressed(fds); };
    h.now_ms = now_ms;
    h.sleep_ms = [](int ms) { usleep((useconds_t)ms * 1000); };
    h.mount = [&data, &env](uint8_t src, std::string& root) {
        root = data;
        std::string dev = src == fd::kRecData ? fd::dumchar_part("contents") : "";
        if constexpr (kRk)
            dev = src == fd::kRecData ? fd::emmc_part("userdata") : "";
        fd::mkdirs(root);
        unsigned long ro = MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC;
        if (!dev.empty() && mount(dev.c_str(), root.c_str(), "ext4", ro, "") == 0)
            return true;
        if (!kRk && !dev.empty()) {
            int e = errno;
            if (writing(env)) {
                say("funeos-writer: " + dev + " not mounted: " + strerror(e) + ", again without its journal");
                if (mount(dev.c_str(), root.c_str(), "ext4", ro, "noload") == 0)
                    return true;
                e = errno;
            }
            errno = e;
        }
        say("funeos-writer: contents " +
            (dev.empty() ? std::string("not found") : dev + " not mounted: " + strerror(errno)));
        return false;
    };
    h.umount = [&data](uint8_t) { umount(data.c_str()); };
    fd::UpdEnd end = fd::upd_run(env, h);
    if constexpr (kRk) {
        if (end == fd::UpdEnd::Menu) {
            bool open = held(env);
            say("funeos-writer: end " + std::to_string((int)end) + (open ? ", update held" : "") + ", recovery menu");
            if (umount(data.c_str()) != 0 && errno != EINVAL && errno != ENOENT)
                say("funeos-writer: " + data + " stays mounted: " + strerror(errno));
            unlink((std::string(kRun) + "/funeos.counted").c_str());
            if (open && !fd::write_atomic(std::string(kRun) + "/funeos.nosystem", "", 0))
                say("funeos-writer: funeos.nosystem not written");
            return kMenuRc;
        }
    }
    if (end == fd::UpdEnd::Reboot) {
        say("funeos-writer: end " + std::to_string((int)end) + ", restarting");
        sync();
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART, nullptr);
        say(std::string("funeos-writer: restart: ") + strerror(errno));
    }
    if (end == fd::UpdEnd::PowerOff && low) {
        sleep(kDoneS);
    } else if (!kRk && end == fd::UpdEnd::PowerOff && (held(env) || shown == computer)) {
        draw(computer);
        pressed(fds);
        for (unsigned i = 0; i < kComputerS && !pressed(fds); i++)
            sleep(1);
    } else if (!kRk && end == fd::UpdEnd::Reboot && !h.charger()) {
        draw(done ? std::vector<std::string>{"done", "hold power to turn the player on"}
                  : std::vector<std::string>{"hold power to turn the player on"});
        sleep(kDoneS);
    }
    if (end != fd::UpdEnd::PowerOff && (kRk || end != fd::UpdEnd::Reboot))
        draw({"powering off"});
    say("funeos-writer: end " + std::to_string((int)end));
    return end == fd::UpdEnd::PowerOff ? 0 : 1;
}
