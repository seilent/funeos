#include "rescue.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../core/ifaces.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "../sys/backlight.h"
#include "../sys/battery.h"
#include "../sys/a105upt.h"
#include "../sys/bootscreen.h"
#include "../sys/upttext.h"
#include "../ui/accent.h"
#include "../ui/tokens.h"

namespace fd {

namespace {

static_assert(kLauncherIface == 3);

void quiet_mark(const std::string& run, const RescueArgs& a, const char* word)
{
    std::string line = std::string(word) + " " + a.version + " " + a.seq + "\n";
    fprintf(stderr, "funeos-rescue: quiet fune %s ends with no result, %s\n", a.version.c_str(), word);
    if (!write_atomic(run + "/funeos.quiet", line.data(), line.size(), "", 0600))
        fprintf(stderr, "funeos-rescue: funeos.quiet not written\n");
}

bool exists(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

std::string card_disk(const RescueEnv& e)
{
    if constexpr (!*board::kCardHost)
        return "mmcblk0";
    std::string dir = e.root + "/sys/block", host = std::string("/") + board::kCardHost + "/", out;
    DIR* d = opendir(dir.c_str());
    if (!d)
        return out;
    while (dirent* x = readdir(d)) {
        std::string n = x->d_name;
        bool part = n.find("boot") != std::string::npos || n.find("rpmb") != std::string::npos;
        if (n.compare(0, 6, "mmcblk") != 0 || part)
            continue;
        char b[512];
        ssize_t k = readlink((dir + "/" + n).c_str(), b, sizeof b - 1);
        if (k > 0 && std::string(b, (size_t)k).find(host) != std::string::npos) {
            out = n;
            break;
        }
    }
    closedir(d);
    return out;
}

bool card_in(const RescueEnv& e)
{
    if (rescue_board() & kRescueRec) {
        std::string s = read_card(e).state;
        return s == "rw" || s == "ro";
    }
    const char* present = board::kernel().card_present;
    std::string disk = card_disk(e);
    return !disk.empty() && (!*present || trim(read_small(e.root + present)) == "Y") &&
           exists(e.root + "/sys/block/" + disk) && exists(e.root + board::kBlockDir + "/" + disk);
}

bool real_dir(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool regular(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool kept_good(const std::string& f, uint32_t floor)
{
    int fd = ::open(f.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    sig::FwStatement s;
    uint64_t body = 0;
    sig::FwForm form;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
              sig::fw_read(fd, (uint64_t)st.st_size, (f + ".sig").c_str(), board::kName, s, body, form) ==
                  sig::FwCheck::Ok &&
              sig::check_seq(s, floor) == sig::FwCheck::Ok;
    if (fd >= 0)
        ::close(fd);
    return ok;
}

std::string kept_aside(const std::string& card, uint32_t floor, std::string& at)
{
    std::string name;
    timespec newest{};
    for (const char* n : board::kRecoveryNames)
        for (int i = 0; i < 10; i++) {
            struct stat st;
            std::string f = card + "/" + n + ".installed" + (i ? "." + std::to_string(i) : "");
            if (lstat(f.c_str(), &st) || !S_ISREG(st.st_mode))
                continue;
            if ((name.empty() || st.st_mtim.tv_sec > newest.tv_sec) && kept_good(f, floor)) {
                name = n;
                at = f;
                newest = st.st_mtim;
            }
        }
    return name;
}

bool ends(const std::string& s, const std::string& tail)
{
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

std::string card_why(const std::string& l)
{
    return ends(l, ": card has other partitions") ? "card has other partitions"
           : ends(l, ": card layout not read")    ? "card not read"
                                                  : l;
}

std::vector<std::string> lines(const std::string& s)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at < s.size()) {
        size_t nl = s.find('\n', at);
        std::string l = s.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        out.push_back(l);
        if (nl == std::string::npos)
            break;
        at = nl + 1;
    }
    return out;
}

std::vector<std::string> words(const std::string& s)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at < s.size()) {
        size_t b = s.find_first_not_of(' ', at);
        if (b == std::string::npos)
            break;
        size_t e = s.find(' ', b);
        out.push_back(s.substr(b, e == std::string::npos ? std::string::npos : e - b));
        at = e == std::string::npos ? s.size() : e;
    }
    return out;
}

std::string untag(const std::string& l)
{
    for (const char* tag : {"cardfw: ", "datafw: "})
        if (l.compare(0, strlen(tag), tag) == 0)
            return l.substr(strlen(tag));
    return l;
}

bool head(const std::string& s, const char* h) { return s.compare(0, strlen(h), h) == 0; }

bool logs_answer(const std::string& l)
{
    return l == kLogsCardErrors || l == kLogsNotChecked || l == kLogsCardChanged ||
           ((rescue_board() & kRescueRec) &&
            (l == "no card" || head(l, "no fat ") || (head(l, "card ") && !head(l, "card free "))));
}

bool first_one(const std::string& path) { return !path.empty() && read_small(path).compare(0, 1, "1") == 0; }

void kmsg(const std::string& root, const std::string& line)
{
    int fd = ::open((root + "/dev/kmsg").c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    std::string l = line + "\n";
    if (write(fd, l.data(), l.size()) < 0)
        perror("funeos-rescue: kmsg");
    ::close(fd);
}

std::string slot_statement(const std::string& data)
{
    std::vector<uint8_t> b;
    if (!real_dir(data + "/player") ||
        !read_file(data + "/player/statement", b, sig::kPlStatementMax, O_NOFOLLOW | O_NONBLOCK))
        return "";
    return std::string(b.begin(), b.end());
}

bool slot_live(const std::string& data, const std::string& was)
{
    std::string now = slot_statement(data);
    return !now.empty() && now != was && !exists(data + "/player.new");
}

}

std::string rescue_line(const RescueArgs& a)
{
    bool safe = (rescue_board() & (kRescueMenu | kRescueRec)) != 0;
    if (a.entry == "crash")
        return !a.why.empty() ? "crashed 3 times, " + a.why
               : safe         ? "crashed 3 times. try safe mode"
                              : "crashed 3 times";
    if (a.entry == "memory")
        return !a.why.empty() ? "memory limit 3 times, " + a.why
               : safe         ? "out of memory 3 times. try safe mode"
                              : "out of memory 3 times";
    if (a.entry == "journal")
        return rescue_repair_line();
    if (a.entry == "data" || a.entry == "package")
        return a.why;
    if (a.entry == "nostart")
        return "fune did not start";
    if (a.entry == "recovery")
        return a.why.empty() ? "the install did not start" : "the install did not start, " + a.why;
    return "";
}

bool rescue_play_picks() { return board::kKeyMap == board::KeyMap::Nav || rescue_board() == kRescueNw; }

std::string rescue_key_hint()
{
    if (rescue_board() == kRescueNw)
        return "play to pick";
    return board::kKeyMap == board::KeyMap::Nav ? "play to pick, hold power to turn off"
                                                : "power to pick, hold it to turn off";
}

const char* rescue_start_name() { return rescue_board() == kRescueA105 ? "boot funeos" : "start fune"; }

const char* rescue_repair_line()
{
    return rescue_board() == kRescueNw     ? kDataRepairOff
           : rescue_board() == kRescueA105 ? kDataRepairBoot
                                           : kDataRepair;
}

bool rescue_asks_reboot(const RescueArgs& a, bool start, bool held)
{
    std::string why = rescue_line(a);
    return why == rescue_repair_line() || (why.empty() && (!start || held));
}

const char* rescue_focus(const RescueArgs& a, bool start, bool held)
{
    if (rescue_asks_reboot(a, start, held))
        return rescue_board() == kRescueNw ? "poweroff" : "reboot";
    const std::string& entry = a.entry;
    if (entry == "package")
        return "builtin";
    if (entry != "crash" && entry != "memory")
        return "";
    return "safe";
}

std::string rescue_logs_why(const RescueCard& c, bool data)
{
    if (!data)
        return "internal storage unreadable";
    bool open = c.state == "rw" && c.why == "unchecked";
    bool check = open || (c.state == "ro" && c.why == "check needed");
    bool pend = c.state == "ro" && c.why == "repair pending";
    if ((c.state == "rw" && !open) || ((check || pend) && (rescue_board() & kRescueRec)))
        return "";
    if (check)
        return kLogsNotChecked;
    return pend || (c.state == "ro" && head(c.why, "card has errors")) ? kLogsCardErrors : card_line(c);
}

std::string rescue_top_line(const RescueArgs& a, bool start, bool held, const std::string& state)
{
    std::string why = rescue_line(a);
    if (why.empty() && (!start || held))
        why = rescue_repair_line();
    if (why.empty())
        why = state;
    return why.empty() ? rescue_key_hint() + "\n" + "press any key to wake the screen" : why + "\v" + rescue_key_hint();
}

std::string backup_name(const std::string& file)
{
    std::string n = base_of(file);
    if (ends(n, ".tar"))
        n = n.substr(0, n.size() - 4);
    size_t dash = n.find('-');
    std::string t = dash == std::string::npos ? "" : n.substr(dash + 1);
    if (t.size() < 15 || t[8] != '-' || t.find_first_not_of("0123456789", 0) != 8 ||
        t.find_first_not_of("0123456789", 9) < 15)
        return n;
    std::string name = t.substr(0, 4) + "-" + t.substr(4, 2) + "-" + t.substr(6, 2) + " " + t.substr(9, 4);
    if (t.size() > 16 && t[15] == '-' && t.find_first_not_of("0123456789", 16) == std::string::npos)
        name += " (" + std::to_string(atoi(t.c_str() + 16) + 1) + ")";
    return name;
}

int rescue_sheet(const SetSpec& s, int cur, std::vector<std::string>& items, std::vector<int>& vals)
{
    std::vector<int> steps = rescueset_steps(s);
    items.clear();
    vals.clear();
    int mark = 0;
    for (size_t i = steps.size(); i-- > 0;) {
        if (s.rule == SetRule::Lower && steps[i] > cur)
            continue;
        if (steps[i] == cur)
            mark = (int)vals.size();
        vals.push_back(steps[i]);
        items.push_back(rescueset_word(s, steps[i]));
    }
    return mark;
}

static_assert(kPlslotIface == 4 && kDatafwIface == 1);

bool rescue_toast(const std::string& id, const std::string& title, const VerbDone& d, std::string& line,
                  std::string& sub)
{
    std::string l = verb_line(d.out);
    auto has = [&](const char* x) { return l.find(x) != std::string::npos; };
    bool repair = id == "repair" || id == "repairall";
    if (!d.known) {
        line = title + " ended";
        sub = "result not known";
        return true;
    }
    if (d.rc == 0) {
        line = id == "backup"        ? "backed up"
               : id == "logs"        ? "logs copied"
               : id == "restoretar"  ? "restored"
               : id == "keepold"     ? "using the older copy"
               : id == "factory"     ? "factory reset done"
               : id == "usbdebug"    ? "usb debugging on"
               : id == "resetdevice" ? "settings reset"
               : id == "resetuser"   ? "settings reset"
               : id == "builtin"     ? "switched to the built in player"
               : repair              ? "storage repaired"
               : id == "format"      ? "storage formatted"
               : id == "startscreen" ? "boot logo changed"
                                     : title + " done";
        sub = id == "logs"                               ? "in funeos-logs on the card"
              : id == "restoretar" || id == "builtin"    ? std::string(rescue_start_name()) + " to use it"
              : id == "keepold"                          ? "the newer copy stays on the player"
              : id == "usbdebug"                         ? "from the next start"
              : id == "resetdevice" || id == "resetuser" ? "from the next start"
              : id == "startscreen"                      ? "restart to see it"
              : repair && has("errors left")             ? "some errors are left"
                                                         : "";
        if (id == "backup" && head(l, "backup ")) {
            std::string f = l.substr(7);
            sub = "saved as " + backup_name(f.substr(0, f.find(',')));
        }
        return true;
    }
    line = id == "backup"        ? "not backed up"
           : id == "logs"        ? "logs not copied"
           : repair              ? "storage not repaired"
           : id == "format"      ? "storage not formatted"
           : id == "restoretar"  ? "not restored"
           : id == "keepold"     ? "older copy not used"
           : id == "resetdevice" ? "settings not reset"
           : id == "resetuser"   ? "settings not reset"
           : id == "usbdebug"    ? "usb debugging still off"
           : id == "startscreen" ? "boot logo not changed"
           : id == "set"         ? title + " not changed"
                                 : title + " not done";
    bool busy = head(l, "data dir busy") || head(l, "card writer lock held by") || head(l, "a card repair runs");
    bool part = has(" not moved") || head(l, "funeos.new not marked complete");
    bool room = has(", data full");
    if (id == "backup" || id == "logs") {
        bool full = head(l, "card free ") && (has(", the backup needs ") || has(", the logs need "));
        sub = busy                                                  ? "try again in a minute"
              : full                                                ? "card full"
              : head(l, "card ") && has(" not mounted rw")          ? "card read only"
              : id == "logs" && logs_answer(l)                       ? l
                                                                    : "";
    } else if (id == "restoretar") {
        sub = busy                                                   ? "try again in a minute"
              : head(l, "data free ") && has(", the restore needs ") ? "not enough room on the player"
              : head(l, "two copies kept, restore refused")          ? "use the older copy first"
              : head(l, "a card repair is pending") ? std::string(rescue_start_name()) + " to fix the card"
              : part ? "stopped part way, see the data page"
                     : "nothing changed";
    } else if (id == "keepold") {
        sub = busy                       ? "try again in a minute"
              : head(l, "no old copy kept") ? "there is no older copy"
              : has(" not moved")           ? "stopped part way, see the data page"
                                            : "nothing changed";
    } else if (id == "resetuser") {
        sub = busy                             ? "try again in a minute"
              : head(l, "user files not removed") ? "settings reset, some files left. try again"
              : room                              ? "not enough room on the player"
                                                  : "nothing changed";
    } else if (id == "factory") {
        sub = busy                                  ? "try again in a minute"
              : part                                ? "stopped part way, see the data page"
              : head(l, "a card repair is pending") ? "take the card out, then try again"
              : room                                ? "not enough room on the player"
                                                    : "nothing changed";
    } else if (id == "resetdevice") {
        sub = busy ? "try again in a minute" : room ? "not enough room on the player" : "nothing changed";
    } else if (id == "usbdebug") {
        sub = busy ? "try again in a minute" : "";
    } else if (id == "flash" || id == "keepk") {
        std::string tag = id == "flash" ? " not installed: " : " not kept: ";
        size_t at = l.find(tag);
        if (at != std::string::npos) {
            line = l.substr(0, at + tag.size() - 2) + (id == "flash" ? "" : " as the safe version");
            sub = l.substr(at + tag.size());
            if (sub == "card layout not read")
                sub = "card not read";
        } else if (ends(l, " has no recovery menu")) {
            line = l;
            sub.clear();
        } else {
            line = title + (id == "flash" ? " not installed" : " not kept as the safe version");
            sub = busy ? "try again in a minute" : l;
        }
    } else if (id == "install") {
        line = std::string(board::kName) + ".upt not installed";
        sub = busy ? "try again in a minute" : l;
        if constexpr (board::kUpdateKind == board::UpdateKind::InitUpt)
            if (!busy && head(l, "fail "))
                sub = init_result_text(l.substr(5));
    } else if (id == "startscreen") {
        if (d.rc == (int)ScreenEnd::PictureUnproven)
            line = "boot logo not written";
        sub = d.rc == (int)ScreenEnd::Refused      ? "not supported on this player"
              : d.rc == (int)ScreenEnd::LowBattery ? "battery low, plug it in and try again"
                                                   : "try again";
    } else if (repair) {
        sub = l;
    } else if (id == "safe") {
        line = "safe mode not started";
        sub = l;
    } else if (id == "format") {
        sub = head(l, "storage not formatted: ") ? l.substr(23) : l;
    } else if (id == "builtin") {
        line = "could not switch to the built in player";
        sub = l;
    } else if (id == "plbattery") {
        size_t want = l.find(", want ");
        line = title + " not installed";
        sub = d.bound ? "the check took too long" : l;
        if (head(l, "battery low, ") && want != std::string::npos)
            sub = "battery under " + std::to_string(atoi(l.c_str() + want + 7)) + "%, plug it in first";
    } else if (id == "plinstall") {
        line = title + " not installed";
        sub = fw_pl_why(l, "not for this firmware");
    } else if (id == "set") {
        sub = busy                                        ? "try again in a minute"
              : head(l, "set: funeos is running")         ? "change it in fune settings"
              : head(l, "set: funeos started")            ? "change it in fune settings"
              : head(l, "set: settings.ini too big")      ? "factory reset or a computer"
              : head(l, "set: settings.ini holds a NUL byte") ? "factory reset or a computer"
              : head(l, "set: settings from an older firmware") ? std::string(rescue_start_name()) + " once first"
              : head(l, "set: data not mounted")          ? "internal storage unreadable"
                                                          : "";
    } else {
        return false;
    }
    if (head(l, "an update or install waits"))
        sub = std::string(rescue_start_name()) + " once first";
    if (head(l, "install not finished"))
        sub = l;
    return true;
}

std::string verb_line(const std::string& out)
{
    std::vector<std::string> ls = lines(out);
    bool still = false;
    for (size_t i = ls.size(); i-- > 0;) {
        std::string l = untag(trim(ls[i]));
        if (head(l, "end ")) {
            still = still || l.find("still running") != std::string::npos;
            continue;
        }
        if (l.empty() || head(l, "journal:"))
            continue;
        return still ? l + " (still running)" : l;
    }
    return still ? "still running" : "";
}

std::string usb_debug_value(const std::string& settings, bool marker)
{
    auto space = [](char c) { return isspace((unsigned char)c) != 0; };
    std::string v;
    bool any = false;
    for (const std::string& raw : lines(settings)) {
        size_t at = 0;
        while (at < raw.size() && space(raw[at]))
            at++;
        if (raw.compare(at, 8, "usbDebug") != 0)
            continue;
        at += 8;
        while (at < raw.size() && space(raw[at]))
            at++;
        if (at >= raw.size() || raw[at] != '=')
            continue;
        at++;
        while (at < raw.size() && space(raw[at]))
            at++;
        v = raw.substr(at);
        any = true;
    }
    v.erase(std::remove(v.begin(), v.end(), '\r'), v.end());
    while (!v.empty() && space(v.back()))
        v.pop_back();
    if (any && (v == "on" || v == "off"))
        return v;
    return marker ? "on" : "off";
}

RescueCard read_card(const RescueEnv& e)
{
    RescueCard c;
    std::vector<std::string> ls = lines(read_small(e.run + "/funeos-rescue.card"));
    std::string l = ls.empty() ? "" : trim(ls[0]);
    if (l.empty())
        return {"none", kCardUnknown};
    size_t sp = l.find(' ');
    c.state = l.substr(0, sp);
    c.why = sp == std::string::npos ? "" : trim(l.substr(sp + 1));
    return c;
}

std::string card_line(const RescueCard& c)
{
    if (c.state == "rw")
        return c.why == "unchecked" ? "card not checked" : "";
    if (c.state == "ro" && c.why.empty())
        return "card read only";
    if (c.state == "ro")
        return c.why.compare(0, 5, "card ") == 0 ? c.why : "card read only: " + c.why;
    if (c.state == "busy")
        return c.why.empty() ? "card busy" : c.why;
    if (c.state == "exported")
        return "usb storage on";
    return c.why.empty() ? "no card" : c.why;
}

DataState read_data(const RescueEnv& e, pid_t own_group)
{
    DataState s;
    for (const std::string& m : lines(read_small(e.root + "/proc/mounts"))) {
        std::vector<std::string> w = words(m);
        if (w.size() >= 2 && w[1] == e.data_mount)
            s.mounted = true;
    }
    std::string lk = e.root + "/tmp/funeos/funeos-datafw.lock", pid;
    struct stat ls {};
    bool lk_dir = lstat(lk.c_str(), &ls) == 0 && S_ISDIR(ls.st_mode) && ls.st_uid == 0;
    if (lk_dir)
        pid = lock_pid(AT_FDCWD, lk);
    if (pid.empty() && lk_dir) {
        time_t now = time(nullptr);
        if (ls.st_mtime > now || now - ls.st_mtime < 120)
            s.held = true;
    }
    if (!pid.empty() && pid.find_first_not_of("0123456789") == std::string::npos) {
        int dir = ::open((e.root + "/proc/" + pid).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        std::string cmd = dir >= 0 ? proc_root_cmdline(dir, 1u << 16) : "";
        if (dir >= 0)
            ::close(dir);
        std::vector<std::string> av;
        for (size_t at = 0; at < cmd.size() && av.size() < 2;) {
            size_t z = cmd.find('\0', at);
            av.push_back(cmd.substr(at, z == std::string::npos ? std::string::npos : z - at));
            at = z == std::string::npos ? cmd.size() : z + 1;
        }
        bool live = false;
        for (const std::string& a : av)
            live = live || a == "funeos-datafw" || ends(a, "/funeos-datafw");
        s.held = live && (own_group <= 0 || getpgid((pid_t)atoi(pid.c_str())) != own_group);
    }
    bool here = exists(e.data), real = real_dir(e.data), done = exists(e.data + "/.complete");
    bool stage = exists(e.data + ".new"), old = exists(e.data + ".old");
    s.kept_two = real && !done && old;
    s.start = here || (!stage && !old);
    s.why = !s.mounted ? "internal storage unreadable" : s.held || !s.start ? rescue_repair_line() : "";
    return s;
}

std::vector<std::string> list_backups(const std::string& card, const char* board)
{
    std::vector<std::string> out;
    std::string dir = card + "/funeos-backup", head = std::string(board) + "-";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n.compare(0, head.size(), head) == 0 && ends(n, ".tar") && n.find(".part.") == std::string::npos &&
            regular(dir + "/" + n))
            out.push_back(dir + "/" + n);
    }
    closedir(d);
    std::sort(out.rbegin(), out.rend());
    return out;
}

std::pair<std::string, std::string> image_body(const FwImage& m, const std::string& k, bool record)
{
    return fw_body(m, k, record);
}

std::vector<RecoveryPage::Row> image_rows(const FwList& L, const RescueView& v, const FwImage* asking,
                                          bool k_bad, std::vector<std::string>& paths)
{
    std::vector<RecoveryPage::Row> items;
    for (const FwImage& m : L.rows) {
        bool ask = m.known || (asking && m.path == asking->path);
        const FwImage& w = ask && !m.known ? *asking : m;
        RecoveryPage::Row r{m.known ? "known" : ask ? "imageyes" : "image", m.title, RecoveryPage::Act::Row, {},
                            fw_value(m)};
        if (ask && !k_bad) {
            std::pair<std::string, std::string> b = image_body(w, v.k_version, L.record);
            r.asks = {fw_title(w)};
            r.body = b.first;
            r.sub = b.second;
        }
        items.push_back(r);
        paths.push_back(m.path);
    }
    for (const RecoveryPage::Row& r : rescue_rows(RescuePage::Firmware, v)) {
        const RescueRow* t = rescue_row(r.id);
        if (t && t->kind != RescueKind::Back) {
            items.push_back(r);
            paths.push_back("");
        }
    }
    if (L.update && L.update_ours && !(L.recovery_row && L.recovery.update)) {
        RecoveryPage::Row r{"updatemove", "update.upt", RecoveryPage::Act::Row, {"move update.upt?"}, "move aside"};
        r.body = "this moves it to the funeos-firmware folder";
        items.push_back(r);
        paths.push_back("");
    } else if (L.update && !(L.recovery_row && L.recovery.update)) {
        items.push_back({"update", "update.upt", RecoveryPage::Act::Row, {}, "remove on a computer"});
        paths.push_back("");
    }
    return items;
}

void unread_rows(FwList& L)
{
    L.rows.erase(std::remove_if(L.rows.begin(), L.rows.end(), [](const FwImage& m) { return !m.known; }), L.rows.end());
    for (FwImage& m : L.rows) {
        m.cls = FwClass::Unread;
        m.older = false;
    }
}

static_assert(kHandoffIface == 3);

bool rescue_hand(const RescueArgs& a, std::string& why)
{
    auto num = [](const std::string& s) {
        return !s.empty() && s.size() <= 19 && s.find_first_not_of("0123456789") == std::string::npos;
    };
    bool keep = a.entry == "keepk", pl = a.entry == "player";
    if (a.entry != "firmware" && !keep && !pl)
        return true;
    if (!keep && !pl && !a.known.empty() && a.cls.empty() && a.image.empty()) {
        why = fw_hex32(a.known) ? "" : "known good build " + a.known;
        return why.empty();
    }
    static const char* words[] = {"signed", "test", "older", "unsigned", "unknownkey"};
    bool cls = keep || pl ? a.cls.empty() : std::find(std::begin(words), std::end(words), a.cls) != std::end(words);
    std::string img = "/" + a.image + "/";
    if (!a.known.empty())
        why = "known good " + a.known;
    else if (!cls)
        why = "class " + a.cls;
    else if ((pl && a.version.size() > sig::kVersionMax) || fw_name(a.version, "", "") != a.version)
        why = "version " + a.version;
    else if (!num(a.seq) || a.seq.size() > 10 || strtoull(a.seq.c_str(), nullptr, 10) > 0xffffffffull || !num(a.size) ||
             !num(a.mtime))
        why = "seq, size or mtime";
    else if (pl ? !a.build.empty() : !(fw_hex32(a.build) || (!keep && a.build == "-")))
        why = "build " + a.build;
    else if (pl ? !num(a.need) || a.need.size() > 12 : !a.need.empty())
        why = "need " + a.need;
    else if (a.image.empty() || a.image[0] == '/' || img.find("/../") != std::string::npos ||
             a.image.find('\n') != std::string::npos)
        why = "image " + a.image;
    return why.empty();
}

int run_held(const HeldEnv& e)
{
    HeldRead r = held_read(e);
    const char* form = e.logo ? "logo" : "power on";
    char line[160];
    snprintf(line, sizeof line, "funeos-rescue: %s, %s form, %s%s, %lld ms", r.held ? "key held" : "no key", form,
             r.opened ? "input open" : "no input", r.logo_seen ? ", logo seen" : "", (long long)r.end);
    kmsg(e.root, line);
    const std::string run = e.root + "/tmp/funeos";
    if (!mkdirs(run, 0755))
        fprintf(stderr, "funeos-rescue: %s not made: %s\n", run.c_str(), strerror(errno));
    if (r.held) {
        std::string body = std::string(form) + "\n";
        if (!write_atomic(run + "/funeos-rescue.key", body.data(), body.size()))
            fprintf(stderr, "funeos-rescue: %s/funeos-rescue.key not written: %s\n", run.c_str(), strerror(errno));
        std::string msg = e.root + "/usr/bin/funeos-fbmsg", font = e.root + "/usr/share/funeos/fonts/selawk.ttf";
        pid_t pid = fork();
        if (pid == 0) {
            execl(msg.c_str(), msg.c_str(), font.c_str(), "recovery", (char*)nullptr);
            _exit(127);
        }
        int st = 0;
        int rc = pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (rc != 0)
            kmsg(e.root, "funeos-rescue: " + msg + " failed, exit " + std::to_string(rc));
        Backlight b;
        b.open(e.root + board::kernel().backlight + "/brightness");
        b.percent(tok::settings_brightnessDefault >> 16);
        b.on();
    }
    if (!write_atomic(run + "/funeos-rescue.done", "", 0))
        fprintf(stderr, "funeos-rescue: %s/funeos-rescue.done not written: %s\n", run.c_str(), strerror(errno));
    return 0;
}

Rescue::Rescue(Fonts& f, RescueEnv env, RescueArgs a, RescueClock clock)
    : fonts_(f), env_(std::move(env)), args_(std::move(a)), clock_(clock), page_(f), run_(env_.run)
{
    seq_ = trim(read_small(path("/etc/funeos/seq")));
    build_ = trim(read_small(path("/etc/funeos/build")));
    if (seq_.empty() || seq_.size() > 10 || seq_.find_first_not_of("0123456789") != std::string::npos ||
        strtoull(seq_.c_str(), nullptr, 10) > 0xffffffffull)
        image_why_ = kSeqUnread;
    else if (!fw_hex32(build_))
        image_why_ = kBuildUnread;
    version_ = trim(read_small(path("/etc/funeos/version")));
    version_ = version_.empty() ? "" : fw_shown(version_, build_, "");
    std::string why;
    bool pl = args_.entry == "player", entry = args_.entry == "firmware" || args_.entry == "keepk" || pl;
    hand_ = entry && rescue_hand(args_, why) && (!args_.image.empty() || !args_.known.empty());
    if (entry && !hand_) {
        fprintf(stderr, "funeos-rescue: handoff refused, %s\n", why.empty() ? "no image" : why.c_str());
        bool named = !args_.version.empty() && fw_name(args_.version, "", "") == args_.version;
        std::string v = !named ? (pl ? "player update" : "firmware") : pl ? "fune " + args_.version : args_.version;
        pend_line_ = v + (args_.entry == "keepk" ? " not kept as the safe version" : " not installed");
        pend_sub_ = "start fune and pick it again";
    }
}

void Rescue::open(int64_t now)
{
    marks_.start(env_.run, "", "");
    marks_.heartbeat();
    beat_at_ = input_at_ = poll_at_ = now;
    card_was_ = card_in(env_);
    refresh();
    bool busy = adopted(now);
    if (args_.quiet && (busy || args_.ums || !hand_)) {
        quiet_mark(env_.run, args_, !hand_ ? "handoff" : busy ? "busy" : "card");
        exit_ = kRescueStart;
        return;
    }
    if (busy) {
        working(now);
        return;
    }
    if (args_.ums)
        show(RescuePage::Storage);
    else if (hand_ || !pend_line_.empty())
        firmware(now);
    else if (kept_top())
        show_row(RescuePage::Top, "data");
    else if (const char* f = rescue_focus(args_, view_.start, data_.held); *f)
        show_row(RescuePage::Top, f);
    else
        show(RescuePage::Top);
}

bool Rescue::adopted(int64_t now)
{
    if (!run_.adopt(now))
        return false;
    const RescueRow* r = rescue_row(run_.verb().c_str());
    title_ = r ? r->title : run_.verb();
    verb_id_ = run_.verb();
    job_ = verb_id_ == "set" ? Job::Set : run_.kind() == VerbKind::Write ? Job::Write : Job::Read;
    return true;
}

void Rescue::open_at(RescuePage p, int64_t now)
{
    beat_at_ = input_at_ = poll_at_ = now;
    card_was_ = card_in(env_);
    refresh();
    at_ = p;
    if (adopted(now))
        working(now);
    else
        show(p);
}

void Rescue::refresh()
{
    card_ = read_card(env_);
    data_ = read_data(env_, run_.pgid());
    view_.card = card_.state == "rw" || card_.state == "ro";
    view_.card_rw = card_.state == "rw";
    view_.mounted = data_.mounted;
    view_.data = data_.mounted && !data_.held && data_.start;
    view_.system = (rescue_board() == kRescueDx160 && !exists(env_.run + "/funeos.nosystem")) ||
                   (rescue_board() == kRescueM500 &&
                    access((env_.data_mount + "/rootfs/start").c_str(), X_OK) == 0);
    view_.unfixed = (rescue_board() & kRescueRec) && (!data_.mounted || rescue_board() == kRescueDx160)
                        ? trim(read_small(env_.run + "/funeos-rescue.unfixed"))
                        : "";
    view_.save = view_.data && !view_.unfixed.empty();
    view_.data = view_.data && !view_.save;
    view_.kept_two = data_.kept_two;
    view_.start = data_.start;
    view_.reboot = rescue_asks_reboot(args_, view_.start, data_.held);
    view_.player = !args_.player.empty() && view_.data && exists(env_.data + "/player");
    std::string upt_at;
    view_.upt.clear();
    for (const char* n : board::kRecoveryNames)
        if (view_.upt.empty() && regular(env_.card + "/" + n)) {
            view_.upt = n;
            upt_at = env_.card + "/" + n;
        }
    if (board::kUpdateKind == board::UpdateKind::Ap80Iso && board::kernel().gadget == board::Gadget::Configfs &&
        view_.upt.empty() && view_.card_rw)
        view_.upt = kept_aside(env_.card, read_seq(path("/etc/funeos/seq")), upt_at);
    view_.image = !view_.upt.empty();
    view_.upt_version.clear();
    view_.upt_older.clear();
    sig::FwStatement s;
    constexpr bool staged =
        board::kUpdateKind == board::UpdateKind::InitUpt || board::kUpdateKind == board::UpdateKind::RkRec;
    constexpr bool named = staged || board::kUpdateKind == board::UpdateKind::Ap80Iso;
    bool read = false;
    if constexpr (staged)
        read = view_.image && upt_statement(upt_at, s);
    else if constexpr (named)
        read = view_.image && sig::fw_statement(upt_at, s);
    if (read && fw_name_ok(s.version)) {
        view_.upt_version = s.version;
        if (staged && s.seq < std::max(sig::running_seq(), read_seq(env_.run + "/funeos.imageseq")))
            view_.upt_older = s.version;
    }
    struct stat us;
    upt_key_.clear();
    if (view_.image && lstat(upt_at.c_str(), &us) == 0)
        upt_key_ = upt_at + " " + std::to_string(us.st_size) + " " + std::to_string(us.st_mtim.tv_sec) + " " + s.body;
    bool marker = !board::kAdbAtStart && (!board::kAdbToggle || first_one(path("/etc/funeos/testkey")));
    view_.usb_on =
        usb_debug_value(settings_trusted(env_.data) ? read_small(env_.data + "/settings.ini") : "", marker) == "on";
    backups_ = view_.card ? list_backups(env_.card, board::kName) : std::vector<std::string>{};
    view_.backups = (int)backups_.size();
    std::string ini = view_.data ? rescueset_load(env_.data + "/settings.ini") : "";
    int hue = 0;
    bool off = true;
    accent_read(ini, hue, off);
    set_accent_hue(hue);
    set_accent_off(off);
    sets_.clear();
    view_.set_values.clear();
    for (const SetSpec& sp : rescueset_specs()) {
        SetRead r = rescueset_read(ini, sp);
        sets_.push_back({sp.key, r});
        view_.set_values.push_back({sp.key, r.usable() ? rescueset_word(sp, r.value) : ""});
    }
}

bool Rescue::kept_top() const { return view_.kept_two && args_.entry == "journal" && rescue_row("keepold"); }

std::string Rescue::line_for(RescuePage p) const
{
    switch (p) {
    case RescuePage::Top:
        if (kept_top())
            return std::string(kDataKeptTwo) + "\v" + rescue_key_hint();
        if (view_.unfixed == "other")
            return std::string(kStorageOther) + "\v" + rescue_key_hint();
        return rescue_top_line(args_, view_.start, data_.held,
                               !(rescue_board() & (kRescueFlat | kRescueNw | kRescueRec)) ? ""
                               : !view_.data && !view_.save                  ? data_.why
                                                                             : card_line(card_));
    case RescuePage::Settings:
        return view_.data ? kSettingsLine : data_.why;
    case RescuePage::Data:
        return !view_.data && !view_.save ? data_.why
             : view_.kept_two ? kDataKeptTwo
                              : card_line(card_);
    case RescuePage::Reset:
        return !view_.data ? data_.why : view_.kept_two ? kDataKeptTwo : "";
    case RescuePage::Usb:
        return view_.card ? "" : card_line(card_);
    case RescuePage::Logs:
        return view_.data ? card_line(card_) : data_.why;
    case RescuePage::Storage:
        return "usb storage on. eject the card on the computer, then stop usb storage";
    default:
        return "";
    }
}

void Rescue::show(RescuePage p, int focus)
{
    at_ = p;
    upt_shown_ = upt_key_;
    std::vector<RecoveryPage::Row> items, rows;
    std::vector<std::string> paths, all;
    std::string line;
    if (p == RescuePage::Firmware || p == RescuePage::Backups) {
        std::function<std::string(const std::string&)> line_of = [](const std::string& paged) { return paged; };
        if (p == RescuePage::Firmware) {
            items = image_rows(fw_, view_, asking_ ? &pick_ : nullptr, k_bad_, all);
            line_of = [this](const std::string& paged) {
                FwLineCtx c;
                c.card = !view_.card_rw ? card_line(card_) : k_why_;
                c.image = image_why_;
                c.k_damaged = k_bad_;
                c.running = version_;
                c.paged = paged;
                return fw_line(fw_, c);
            };
        } else {
            const RescueRow* t = rescue_row("restoretar");
            for (const std::string& b : backups_) {
                std::string n = base_of(b);
                RecoveryPage::Row r{"backuptar", backup_name(n), RecoveryPage::Act::Row, {}, ""};
                if (t) {
                    r = rescue_page_row(*t);
                    r.id = "backuptar";
                    r.title = backup_name(n);
                    r.body = r.title;
                }
                items.push_back(r);
            }
            all = backups_;
        }
        std::vector<RecoveryPage::Row> back;
        for (const RecoveryPage::Row& r : rescue_rows(p, view_)) {
            const RescueRow* t = rescue_row(r.id);
            if (t && t->kind == RescueKind::Back)
                back.push_back(r);
        }
        RescueList l = rescue_list(page_, items, back, list_at_, p == RescuePage::Firmware, line_of);
        rows = l.rows;
        for (size_t i = 0; i < rows.size(); i++)
            paths.push_back(strcmp(rows[i].id, "more") == 0 ? "" : all[(size_t)l.from + i]);
        rows.insert(rows.end(), back.begin(), back.end());
        paths.resize(rows.size(), "");
        line = l.line;
        pages_ = l.pages;
    } else {
        rows = rescue_rows(p, view_);
        line = line_for(p);
        RescueList l = p == RescuePage::Top ? rescue_top(page_, rows, list_at_, line)
                                            : rescue_fit_rows(page_, rows, list_at_, line);
        rows = l.rows;
        pages_ = l.pages;
        paths.assign(rows.size(), "");
    }
    paths_ = paths;
    page_.menu(rescue_page_header(p), line, rows, focus);
    page_.split_line(p == RescuePage::Firmware);
}

void Rescue::toast(const std::string& line, const std::string& sub, int64_t now)
{
    page_.toast(line, sub, now);
    toasted_ = line;
    toast_sub_ = sub;
    toast_at_ = now;
}

bool Rescue::verb(Job j, const RescueRow* r, const std::vector<std::string>& more, const std::string& title,
                  int64_t now)
{
    if (!r)
        return false;
    std::vector<std::string> av = rescue_argv(*r, more);
    if (!av.empty())
        av[0] = path(av[0]);
    std::string why;
    if (!run_.start(r->id, av, r->kind == RescueKind::Write ? VerbKind::Write : VerbKind::Read, r->bound_s, now, why)) {
        fprintf(stderr, "funeos-rescue: %s not started, %s\n", r->id, why.c_str());
        show(at_, page_.focus());
        toast(title + " did not start", why == "busy" ? "try again in a minute" : "reboot and try again", now);
        return false;
    }
    job_ = j;
    title_ = title;
    verb_id_ = r->id;
    verb_focus_ = page_.focus();
    working(now);
    return true;
}

void Rescue::working(int64_t now)
{
    int64_t s = std::max<int64_t>(0, now - run_.started()) / 1000;
    const RescueRow* r = rescue_row(verb_id_.c_str());
    bool card = verb_id_ == "restoretar" || verb_id_ == "backup" || verb_id_ == "plinstall" ||
                (verb_id_ == "plback" && !board::kPlayerKeepData) ||
                (r && r->helper && strcmp(r->helper, kCardfw) == 0) ||
                ((rescue_board() & kRescueRec) && (verb_id_ == "install" || verb_id_ == "logs")) ||
                (verb_id_ == "logs" && (rescue_board() & (kRescueFlat | kRescueNw)));
    bool hung = card && exists(env_.run + "/card.hung");
    std::string line = hung                    ? "card not checked. take the card out"
                     : verb_id_ == "plbattery" ? "working"
                     : !run_.writing()         ? "reading the card"
                     : "working " + std::to_string(s) + " s" + (card ? ". keep the card in" : "");
    page_.status_page("recovery", line, {{title_, untag(run_.progress())}});
    shown_at_ = now;
}

void Rescue::firmware(int64_t now)
{
    at_ = RescuePage::Firmware;
    fw_ = FwList();
    krec_ = FwRecord();
    cand_.clear();
    view_.k = RescueK::None;
    view_.k_version.clear();
    view_.root_version.clear();
    view_.stock_old = false;
    k_bad_ = upt_bad_ = asking_ = false;
    k_why_.clear();
    k_twin_.clear();
    k_line_.clear();
    then_.clear();
    list_at_ = 0;
    refresh();
    if (!view_.card_rw || !verb(Job::Resolve, rescue_row("resolve"), {}, "firmware", now))
        firmware_shown(now);
}

void Rescue::firmware_shown(int64_t now)
{
    show(RescuePage::Firmware);
    if (!pend_line_.empty())
        toast(pend_line_, pend_sub_, now);
    pend_line_.clear();
    pend_sub_.clear();
    if (hand_)
        hand_go(now);
}

void Rescue::check_read(const VerbDone& d)
{
    std::string b = board::kName;
    bool no_k = false, twin_bad = false;
    upt_bad_ = false;
    std::string first;
    for (const std::string& raw : lines(d.out)) {
        std::string l = untag(trim(raw));
        std::vector<std::string> w = words(l);
        if (l.compare(0, 6, "K for ") == 0 && w.size() >= 4)
            k_twin_ = w[3];
        else if (l == "no K for " + b)
            no_k = true;
        else if (l.compare(0, b.size() + 9, b + ".upt md5 ") == 0)
            upt_bad_ = true;
        else if (!k_twin_.empty() && l.compare(0, k_twin_.size() + 5, k_twin_ + " md5 ") == 0)
            twin_bad = true;
        if (first.empty() && !l.empty() && l.compare(0, 6, "K for ") != 0 && l.compare(0, 12, "check failed") != 0 &&
            l != "check ok" && l.compare(0, 6, "legacy") != 0)
            first = l;
    }
    view_.k = RescueK::None;
    if (d.rc == 0 && !k_twin_.empty())
        view_.k = RescueK::Flash;
    else if (d.rc != 0 && no_k && (regular(env_.card + "/" + b + ".upt") || regular(env_.card + "/update.upt")))
        view_.k = RescueK::Stock;
    else if (d.rc != 0 && !k_twin_.empty() && upt_bad_ && !twin_bad)
        view_.k = RescueK::Restore;
    view_.stock_name = regular(env_.card + "/" + b + ".upt") ? b + ".upt" : "update.upt";
    k_line_ = view_.k == RescueK::None ? (first.empty() ? verb_line(d.out) : first) : "";
    std::string rec = env_.card + "/" + b + ".upt.k";
    fw_.record = exists(rec);
    if (!fw_record(read_small(rec), b, krec_))
        krec_ = FwRecord();
    k_bad_ = fw_.record && (view_.k == RescueK::None || krec_.twin.empty());
}

void Rescue::list_start(int64_t now)
{
    list_t0_ = clock_();
    FwWalk w = fw_walk(env_.card, board::kName, kFwEntries, kFwWalkMs, clock_);
    bool root_k = fw_.record && !upt_bad_;
    cand_ = fw_candidates(env_.card, w, krec_.twin.empty() ? nullptr : &krec_, root_k, fw_);
    bool unread = !image_why_.empty();
    if (unread) {
        auto skip = [](const FwImage& m) { return !m.known && !m.root && !m.update; };
        cand_.erase(std::remove_if(cand_.begin(), cand_.end(), skip), cand_.end());
        std::stable_partition(cand_.begin(), cand_.end(), [](const FwImage& m) { return !m.known; });
    }
    std::vector<std::string> more = {unread ? "0" : seq_};
    for (const FwImage& m : cand_)
        if (!unread || !m.known)
            more.push_back(m.path);
    const RescueRow* r = rescue_row("fwlist");
    if (more.size() == 1 || !r) {
        list_read(VerbDone());
        list_done(now);
        return;
    }
    RescueRow b = *r;
    int64_t left = kFwBudgetMs - (clock_() - list_t0_);
    b.bound_s = (int)std::max<int64_t>(1, (left + 999) / 1000);
    if (!verb(Job::List, &b, more, "firmware", now)) {
        list_read(VerbDone());
        list_done(now);
    }
}

void Rescue::list_done(int64_t now)
{
    if (exists(env_.data + "/dev/log")) {
        printf("funeos-rescue: firmware list %zu candidates, %lld ms\n", cand_.size(),
               (long long)(clock_() - list_t0_));
        fflush(stdout);
    }
    firmware_shown(now);
}

void Rescue::list_read(const VerbDone& d)
{
    std::vector<std::string> ls;
    for (const std::string& l : lines(d.out))
        if (!trim(l).empty())
            ls.push_back(trim(l));
    std::vector<FwImage> got;
    for (size_t i = 0; i < cand_.size(); i++) {
        FwImage m = cand_[i];
        if (!(i < ls.size() && fw_list_read(ls[i], m) && m.path == cand_[i].path))
            m = cand_[i];
        got.push_back(m);
    }
    struct stat ks;
    std::string kt = env_.card + "/" + krec_.twin;
    int64_t ksize = !krec_.twin.empty() && lstat(kt.c_str(), &ks) == 0 ? (int64_t)ks.st_size : -1;
    fw_collect(fw_, got, krec_.twin.empty() ? nullptr : &krec_, build_, ksize);
    fw_.timed = fw_.timed && d.bound;
    for (const FwImage& m : fw_.rows) {
        if (m.known)
            view_.k_version = m.title;
        if (m.root)
            view_.root_version = m.title;
    }
    if (!image_why_.empty())
        unread_rows(fw_);
    view_.stock_old = fw_.recovery_hidden;
}

const FwImage* Rescue::image_at(const std::string& p) const
{
    for (const FwImage& m : fw_.rows)
        if (m.path == p)
            return &m;
    return nullptr;
}

void Rescue::refuse(const std::string& line, const std::string& sub, int64_t now)
{
    if (args_.quiet) {
        quiet_mark(env_.run, args_, "rescue");
        exit_ = kRescueStart;
        return;
    }
    hand_ = asking_ = false;
    pend_line_ = line;
    pend_sub_ = sub;
    firmware(now);
}

void Rescue::image_pick(const FwImage& m, int64_t now)
{
    pick_ = m;
    std::string t = "checking " + m.title;
    bool ok = m.cls == FwClass::Signed
                  ? verb(Job::Verify, rescue_row("fwcheck"), {m.path, m.path + ".sig", seq_}, t, now)
                  : verb(Job::Chain, rescue_row("fwchain"), {m.path}, t, now);
    if (!ok)
        hand_ = false;
}

void Rescue::image_checked(int64_t now)
{
    if (hand_) {
        if (fw_word(pick_) != args_.cls) {
            refuse(pick_.title + " not installed", "the file changed since it was picked", now);
            return;
        }
        image_go(now);
        return;
    }
    asking_ = true;
    show(RescuePage::Firmware, verb_focus_);
    page_.event({Ev::KnobSelect, now}, now);
}

void Rescue::image_go(int64_t now)
{
    hand_ = asking_ = false;
    std::string t = "installing " + pick_.title;
    if (view_.k == RescueK::Restore) {
        then_ = pick_.path;
        then_title_ = t;
        if (!verb(Job::KeepRoot, rescue_row("keeproot"), {}, t, now))
            then_.clear();
        return;
    }
    std::vector<std::string> more = {pick_.path};
    if (pick_.cls != FwClass::Signed || pick_.damaged)
        more.push_back("--unsigned");
    if (!fw_.record)
        more.push_back("--nok");
    verb(Job::Flash, rescue_row("flash"), more, t, now);
}

void Rescue::hand_go(int64_t now)
{
    if (args_.entry == "player") {
        hand_ = false;
        std::string t = "fune " + args_.version;
        bool card = view_.card || (args_.back && board::kPlayerKeepData);
        const char* q = !card ? "card" : !image_why_.empty() ? "rescue" : nullptr;
        if (args_.quiet && q) {
            quiet_mark(env_.run, args_, q);
            exit_ = kRescueStart;
        } else if (!card) {
            refuse(t + " not installed", card_line(card_), now);
        } else if (!image_why_.empty()) {
            refuse(t + " not installed", image_why_, now);
        } else if (!verb(Job::Battery, rescue_row("plbattery"), {}, "installing " + t, now)) {
            if (args_.quiet) {
                quiet_mark(env_.run, args_, "battery");
                exit_ = kRescueStart;
            } else {
                refuse(t + " not installed", toast_sub_, now);
            }
        }
        return;
    }
    std::string v = args_.version.empty() ? "safe version" : args_.version;
    bool keep = args_.entry == "keepk";
    if (keep && card_.why == "unchecked") {
        refuse(v + " not kept as the safe version", card_line(card_), now);
        return;
    }
    if (!view_.card_rw) {
        refuse(v + " not installed", card_line(card_), now);
        return;
    }
    if (k_bad_) {
        refuse(v + " not installed", "safe version damaged", now);
        return;
    }
    if (!args_.known.empty()) {
        hand_ = false;
        if (krec_.build != args_.known || view_.k != RescueK::Flash) {
            refuse("safe version not installed", "the card changed since it was picked", now);
            return;
        }
        verb(Job::FlashK, rescue_row("flashk"), {}, "installing " + view_.k_version, now);
        return;
    }
    if (!image_why_.empty()) {
        refuse(v + (keep ? " not kept as the safe version" : " not installed"), image_why_, now);
        return;
    }
    const FwImage* m = nullptr;
    for (const FwImage& r : fw_.rows)
        if (!r.known && r.name == args_.image)
            m = &r;
    if (!m && keep && fw_.recovery_row && fw_.recovery.name == args_.image)
        m = &fw_.recovery;
    if (!m || std::to_string(m->size) != args_.size || std::to_string(m->mtime) != args_.mtime ||
        m->version != args_.version || std::to_string(m->seq) != args_.seq ||
        (m->build.empty() ? "-" : m->build) != args_.build) {
        refuse(v + (keep ? " not kept as the safe version" : " not installed"), "the file changed since it was picked",
               now);
        return;
    }
    if (keep) {
        hand_ = false;
        if (fw_.record || m->cls != FwClass::Signed || !m->id || m->build.empty() || m->build != build_) {
            refuse(v + " not kept as the safe version", "only a signed copy of the running firmware", now);
            return;
        }
        pick_ = *m;
        verb(Job::KeepK, rescue_row("keepk"), {m->path}, "keeping " + m->title, now);
        return;
    }
    image_pick(*m, now);
}

void Rescue::done_verb(const VerbDone& d, int64_t now)
{
    Job j = job_;
    job_ = Job::None;
    std::string last = verb_line(d.out);
    switch (j) {
    case Job::Resolve:
        if (!verb(Job::Check, rescue_row("flashk"), {}, "firmware", now))
            firmware_shown(now);
        return;
    case Job::Check:
        check_read(d);
        if (d.bound) {
            k_why_ = "card check took too long, try again";
            k_bad_ = true;
            view_.k = RescueK::None;
        }
        list_start(now);
        return;
    case Job::List:
        list_read(d);
        list_done(now);
        return;
    case Job::Verify:
        if (d.bound) {
            refuse(pick_.title + " not installed", "the check took too long", now);
        } else if (d.known && (d.rc == 0 || d.rc == 6)) {
            image_checked(now);
        } else if (d.known && d.rc == 2 && pick_.id && !pick_.damaged) {
            pick_.damaged = true;
            pick_.running = false;
            if (!verb(Job::Chain, rescue_row("fwchain"), {pick_.path}, title_, now))
                refuse(pick_.title + " not installed", "file damaged", now);
        } else {
            refuse(pick_.title + " not installed", "file damaged", now);
        }
        return;
    case Job::Chain:
        if (d.bound)
            refuse(pick_.title + " not installed", "the check took too long", now);
        else if (d.known && d.rc == 0)
            image_checked(now);
        else
            refuse(pick_.title + " not installed", "file damaged", now);
        return;
    case Job::FlashK: {
        const char* no = "safe version not installed";
        bool battery = verb_id_ == "plbattery";
        if (d.rc == 0 && battery) {
            exit_ = kRescueFlash;
        } else if (d.rc == 0) {
            if (!verb(Job::FlashK, rescue_row("plbattery"), {}, title_, now))
                refuse(no, toast_sub_, now);
        } else {
            std::string line;
            if (battery)
                rescue_toast("plbattery", "safe version", d, line, last);
            refuse(no, last, now);
        }
        return;
    }
    case Job::Stock: {
        std::string name = view_.stock_name, line, sub;
        if (d.known && d.rc == 0 && !d.bound && verb_id_ == "fwchain") {
            exit_ = kRescueFlash;
            return;
        }
        if (verb_id_ == "fwchain") {
            sub = d.bound ? "the check took too long" : "file damaged";
        } else if (d.known && d.rc == 0 && !d.bound) {
            if (verb(Job::Stock, rescue_row("fwchain"), {env_.card + "/" + name}, title_, now))
                return;
            sub = toast_sub_;
        } else {
            rescue_toast("plbattery", name, d, line, sub);
        }
        refuse(name + " not installed", sub, now);
        return;
    }
    case Job::KeepRoot:
        if (d.rc == 0 && !then_.empty() && pick_.root && then_ == pick_.path) {
            std::string to;
            for (const std::string& raw : lines(d.out)) {
                std::string l = untag(trim(raw)), head = std::string(board::kName) + ".upt moved to ";
                if (l.compare(0, head.size(), head) == 0)
                    to = l.substr(head.size(), l.find(", beside") == std::string::npos ? std::string::npos
                                                                                        : l.find(", beside") - head.size());
                head = std::string(board::kName) + ".upt is a copy of ";
                if (l.compare(0, head.size(), head) == 0)
                    to = l.substr(head.size(), l.size() - head.size() - strlen(", not moved"));
            }
            if (to.empty()) {
                refuse(pick_.title + " not installed", "the file changed since it was picked", now);
                return;
            }
            then_ = env_.card + "/" + to;
            pick_.path = then_;
            pick_.root = false;
        }
        if (d.rc == 0 && verb(Job::RestoreK, rescue_row("restorek"), {}, title_, now))
            return;
        refuse(then_.empty() ? "safe version not put back"
               : then_ == "known" ? "safe version not installed"
                                  : pick_.title + " not installed",
               card_why(last), now);
        then_.clear();
        return;
    case Job::Flash: {
        if (d.rc == 0) {
            exit_ = kRescueFlash;
            return;
        }
        std::string line, sub;
        rescue_toast("flash", pick_.title, d, line, sub);
        refuse(line, sub, now);
        return;
    }
    case Job::MoveUpdate:
        pend_line_ = d.rc == 0 ? "update.upt moved" : "update.upt not moved";
        pend_sub_ = d.rc == 0 ? "it is on the list now" : last;
        firmware(now);
        return;
    case Job::KeepK: {
        if (d.rc == 0) {
            exit_ = kRescueStart;
            return;
        }
        std::string line, sub;
        rescue_toast("keepk", pick_.title, d, line, sub);
        refuse(line, sub, now);
        return;
    }
    case Job::RestoreK: {
        std::string why = card_why(last);
        if (!then_.empty()) {
            std::string p = then_;
            then_.clear();
            if (d.rc == 0 && p == "known" && verb(Job::FlashK, rescue_row("flashk"), {}, then_title_, now))
                return;
            std::vector<std::string> more = {p};
            if (pick_.cls != FwClass::Signed || pick_.damaged)
                more.push_back("--unsigned");
            if (d.rc == 0 && p != "known" && verb(Job::Flash, rescue_row("flash"), more, then_title_, now))
                return;
            refuse(p == "known" ? "safe version not installed" : pick_.title + " not installed", why, now);
            return;
        }
        pend_line_ = d.rc == 0 ? "safe version put back" : "safe version not put back";
        pend_sub_ = why;
        firmware(now);
        return;
    }
    case Job::Battery: {
        if (d.known && d.rc == 0 && !d.bound) {
            slot_was_ = slot_statement(env_.data);
            if (verb(Job::Install, rescue_row(args_.quiet ? "plquiet" : args_.back ? "plback" : "plinstall"),
                     {args_.image, args_.version, args_.seq, args_.size, args_.mtime, args_.need}, title_, now))
                return;
            if (!args_.quiet) {
                refuse("fune " + args_.version + " not installed", toast_sub_, now);
            } else {
                quiet_mark(env_.run, args_, "rescue");
                exit_ = kRescueStart;
            }
            return;
        }
        if (args_.quiet) {
            quiet_mark(env_.run, args_, "battery");
            exit_ = kRescueStart;
            return;
        }
        std::string line, sub;
        rescue_toast("plbattery", "fune " + args_.version, d, line, sub);
        refuse(line, sub, now);
        return;
    }
    case Job::Install: {
        if (d.known && d.rc == 0) {
            exit_ = kRescueStart;
            return;
        }
        if (args_.quiet) {
            std::string res = read_mark(env_.data + "/player.result");
            std::string head = std::string(kHandoffQuiet) + " fune " + args_.version + " ";
            if (last == "busy")
                quiet_mark(env_.run, args_, "busy");
            else if (res.compare(0, head.size(), head) != 0 && !exists(env_.data + "/player.job"))
                quiet_mark(env_.run, args_, "rescue");
            exit_ = kRescueStart;
            return;
        }
        if (slot_live(env_.data, slot_was_)) {
            std::string end = d.rc > 0 ? "exit " + last : "died";
            fprintf(stderr, "funeos-rescue: install %s with fune %s in place, the next start finishes it\n",
                    end.c_str(), args_.version.c_str());
            exit_ = kRescueStart;
            return;
        }
        std::string line, sub;
        rescue_toast("plinstall", "fune " + args_.version, d, line, sub);
        refuse(line, sub, now);
        return;
    }
    case Job::Read:
        refresh();
        show(at_, 0);
        return;
    case Job::Set:
    case Job::Write:
    case Job::None: {
        std::string id = verb_id_, line, sub, title = title_, upt = view_.upt;
        refresh();
        if (upt.empty())
            upt = view_.upt;
        if (d.rc == 0 && (id == "keepold" || (id == "builtin" && args_.entry == "package")))
            args_.entry = "menu";
        if (id == "install" && d.known && d.rc == 0) {
            exit_ = rescue_board() == kRescueDx160 ? kRescueFlash : kRescueReboot;
            return;
        }
        if (id == "safe" && d.known && d.rc == 0) {
            exit_ = kRescueStart;
            return;
        }
        bool home = d.rc == 0 && (id == "restoretar" || id == "keepold" || id == "resetdevice" || id == "resetuser" ||
                                  id == "factory" || id == "builtin");
        if (id == "set") {
            std::vector<std::string> w = words(verb_line(d.out));
            std::string key = set_key_, value = set_value_;
            bool set = w.size() >= 5 && w[0] == "set:" && w[3] == "to";
            if (set) {
                key = w[1];
                value = w[4].substr(0, w[4].find(','));
            }
            const SetSpec* sp = rescueset_spec(key);
            title = sp ? sp->title : "settings";
            show_row(RescuePage::Settings, key);
            rescue_toast("set", title, d, line, sub);
            if ((d.known ? d.rc == 0 : set) && sp) {
                line = title + " " + rescueset_word(*sp, atoi(value.c_str()));
                sub = "from the next start";
            }
        } else {
            RescuePage at = at_ == RescuePage::Backups && view_.backups == 0 ? RescuePage::Data : at_;
            if (home && args_.pages) {
                rescue_toast(id, title, d, left_line_, left_sub_);
                exit_ = kRescueStart;
                return;
            }
            if (home) {
                list_at_ = 0;
                show_row(RescuePage::Top, "start");
            } else if (at == RescuePage::Backups) {
                show(at, verb_focus_);
            } else {
                show_row(at, id);
            }
            if (!rescue_toast(id, title, d, line, sub)) {
                line = title + (d.rc == 0 && d.known ? " done" : d.known ? " not done" : " ended");
                sub = last;
            }
            if (id == "format" && d.known && d.rc == 0 && !view_.system)
                sub = upt.empty() ? "copy " + std::string(rescue_board() == kRescueDx160 ? "dx160" : "m500") +
                                        ".upt to the card next"
                                  : "install " + upt + " next";
        }
        toast(line, sub, now);
        return;
    }
    }
}

void Rescue::pick(const std::string& id, int64_t now)
{
    int f = page_.focus();
    std::string p = f >= 0 && f < (int)paths_.size() ? paths_[(size_t)f] : "";
    if (id == "update") {
        toast("remove update.upt on a computer", "it has to go before any install", now);
        return;
    }
    if (id == "updatemove") {
        verb(Job::MoveUpdate, rescue_row("moveupdate"), {}, "moving update.upt", now);
        return;
    }
    if (id == "image" || id == "imageyes" || id == "known") {
        const FwImage* m = image_at(p);
        if (k_bad_) {
            toast(k_why_.empty() ? "the safe version is damaged" : k_why_, "", now);
            return;
        }
        if (!m)
            return;
        if (id == "image") {
            image_pick(*m, now);
        } else if (id == "imageyes") {
            image_go(now);
        } else if (view_.k == RescueK::Flash) {
            verb(Job::FlashK, rescue_row("flashk"), {}, "installing " + m->title, now);
        } else if (view_.k == RescueK::Restore) {
            then_ = "known";
            then_title_ = "installing " + m->title;
            if (!verb(Job::KeepRoot, rescue_row("keeproot"), {}, then_title_, now))
                then_.clear();
        }
        return;
    }
    if (id == "backuptar") {
        if (!p.empty())
            verb(Job::Write, rescue_row("restoretar"), {p}, "restore", now);
        return;
    }
    const RescueRow* r = rescue_row(id.c_str());
    if (!r)
        return;
    if (id == "usbdebug" && view_.usb_on) {
        toast("usb debugging is on", "turn it off in fune settings", now);
        return;
    }
    if (strcmp(r->id, "install") == 0) {
        std::string asked = upt_shown_, name = view_.upt;
        refresh();
        if (upt_key_ != asked) {
            show_row(at_, "install");
            size_t at = (size_t)page_.focus();
            if (at < page_.rows().size() && strcmp(page_.rows()[at].id, "install") == 0)
                page_.ask((int)at, now);
            else
                toast(name + " not installed", "card changed", now);
            return;
        }
    }
    switch (r->kind) {
    case RescueKind::Set: {
        const SetSpec* sp = rescueset_spec(id);
        SetRead cur{};
        for (const auto& kv : sets_)
            if (kv.first == id)
                cur = kv.second;
        if (!sp)
            return;
        if (!cur.usable()) {
            toast(sp->title, std::string(rescue_start_name()) + " once first", now);
            return;
        }
        std::vector<std::string> items;
        int mark = rescue_sheet(*sp, cur.value, items, sheet_vals_);
        sheet_key_ = id;
        page_.open_values(sp->title, items, mark, sp->wrap, now);
        return;
    }
    case RescueKind::Exit:
        if (id == "stock") {
            verb(Job::Stock, rescue_row("plbattery"), {}, "installing " + view_.stock_name, now);
            return;
        }
        exit_ = r->code;
        return;
    case RescueKind::Page:
        list_at_ = 0;
        refresh();
        if (r->to == RescuePage::Firmware)
            firmware(now);
        else
            show(r->to);
        return;
    case RescueKind::Back: {
        RescuePage from = at_;
        bool more = from == r->to;
        if (args_.pages && r->to == RescuePage::Top) {
            exit_ = kRescueStart;
            return;
        }
        refresh();
        list_at_ = 0;
        show_row(r->to, [more, from](const RecoveryPage::Row& row) {
            const RescueRow* t = rescue_row(row.id);
            return t && (more ? t->kind == RescueKind::More : t->kind == RescueKind::Page && t->to == from);
        });
        return;
    }
    case RescueKind::More:
        list_at_++;
        show(at_, 0);
        return;
    case RescueKind::Write:
        if (strcmp(r->id, "restorek") == 0) {
            then_.clear();
            verb(Job::KeepRoot, rescue_row("keeproot"), {}, r->title, now);
        }
        else if (strcmp(r->id, "install") == 0 && !view_.upt_older.empty())
            verb(Job::Write, r, {"--older"}, r->title, now);
        else if (strcmp(r->id, "backup") == 0 && card_.state == "rw" && card_.why == "unchecked")
            toast("not backed up", card_line(card_), now);
        else if (std::string why; strcmp(r->id, "logs") == 0 &&
                                  !(why = rescue_logs_why(card_, view_.data || view_.save)).empty()) {
            if ((why == kLogsCardErrors || why == kLogsNotChecked) &&
                !write_atomic(env_.data + "/logs.want", "0\n", 2, "", 0600))
                fprintf(stderr, "funeos-rescue: logs.want not written\n");
            toast("logs not copied", why, now);
        } else
            verb(Job::Write, r, {}, r->title, now);
        return;
    case RescueKind::Read:
        verb(Job::FlashK, r, {}, r->title, now);
        return;
    default:
        return;
    }
}

bool Rescue::chord_key(const Event& e) const
{
    if (rescue_board() != kRescueNw || pv_at_ < 0 || e.pressed() > pv_at_)
        return false;
    switch (e.kind) {
    case Ev::Play:
    case Ev::PlayDouble:
    case Ev::PlayHold:
    case Ev::PlayHoldLong:
    case Ev::VolDown:
    case Ev::VolDownHold:
        return true;
    default:
        return false;
    }
}

void Rescue::keys(bool play, bool vol_down, int64_t now)
{
    if (!play || !vol_down) {
        chord_at_ = -1;
        return;
    }
    pv_at_ = now;
    if (chord_at_ < 0)
        chord_at_ = now;
}

void Rescue::event(const Event& e, int64_t now)
{
    input_at_ = now;
    if (chord_key(e))
        return;
    if (dark_) {
        dark_ = false;
        if (job_ != Job::None)
            working(now);
        else
            show(at_, page_.focus());
        return;
    }
    if (e.kind == Ev::PowerHold) {
        power_hold(now);
        return;
    }
    if (job_ != Job::None || done())
        return;
    Event m = e;
    bool nav = rescue_play_picks();
    if (nav && m.kind == Ev::PowerTap) {
        if (!page_.sheet_open() && !page_.list_open() && !page_.confirming())
            dark_ = true;
        return;
    }
    if (nav && m.kind == Ev::Play)
        m.kind = Ev::PowerTap;
    RecoveryPage::Act a = page_.event(m, now);
    if (asking_ && a != RecoveryPage::Act::Row && !page_.confirming())
        asking_ = false;
    if (a == RecoveryPage::Act::Pick) {
        int i = page_.picked();
        if (power_open_) {
            power_open_ = false;
            if (args_.pages)
                exit_ = i == 0 ? kRescuePowerOff : exit_;
            else if (i == 0)
                dark_ = true;
            else if (i == 1)
                exit_ = kRescuePowerOff;
            else if (i == 2)
                exit_ = kRescueReboot;
            return;
        }
        std::string key = sheet_key_;
        sheet_key_.clear();
        if (i < 0 || i >= (int)sheet_vals_.size() || key.empty())
            return;
        int cur = -1;
        for (const auto& kv : sets_)
            if (kv.first == key)
                cur = kv.second.value;
        if (sheet_vals_[(size_t)i] == cur)
            return;
        set_key_ = key;
        set_value_ = std::to_string(sheet_vals_[(size_t)i]);
        const SetSpec* sp = rescueset_spec(key);
        verb(Job::Set, rescue_row("set"), {key, set_value_}, sp ? sp->title : key, now);
        return;
    }
    if (!page_.sheet_open())
        sheet_key_.clear();
    if (!page_.list_open())
        power_open_ = false;
    if (a == RecoveryPage::Act::Back) {
        for (const RecoveryPage::Row& r : page_.rows()) {
            const RescueRow* t = rescue_row(r.id);
            if (t && t->kind == RescueKind::Back) {
                pick(r.id, now);
                return;
            }
        }
        return;
    }
    if (a != RecoveryPage::Act::Row)
        return;
    int f = page_.focus();
    if (f >= 0 && f < (int)page_.rows().size())
        pick(page_.rows()[(size_t)f].id, now);
}

void Rescue::power_hold(int64_t now)
{
    if (job_ != Job::None || run_.live() || done())
        return;
    if (at_ == RescuePage::Storage) {
        toast("usb storage on", "stop usb storage first", now);
        return;
    }
    sheet_key_.clear();
    if (page_.sheet_open() || page_.list_open() || page_.confirming())
        page_.dismiss(now);
    power_open_ = true;
    page_.open_list("power", rescue_power_items(), 0, now);
}

void Rescue::show_row(RescuePage p, const std::function<bool(const RecoveryPage::Row&)>& want)
{
    show(p);
    int pages = std::max(1, pages_), start = std::max(0, list_at_) % pages;
    for (int k = 0; k < pages; k++) {
        list_at_ = (start + k) % pages;
        if (k)
            show(p);
        const std::vector<RecoveryPage::Row>& rows = page_.rows();
        for (size_t i = 0; i < rows.size(); i++)
            if (want(rows[i])) {
                show(p, (int)i);
                return;
            }
    }
    list_at_ = start;
    show(p);
}

void Rescue::show_row(RescuePage p, const std::string& id)
{
    show_row(p, [&id](const RecoveryPage::Row& r) { return id == r.id; });
}

bool Rescue::charger() const
{
    bool ac = *board::kAcOnline && first_one(path(board::kAcOnline));
    bool usb = *board::kUsbOnline && first_one(path(board::kUsbOnline));
    return ext_power(ac, usb, false, trim(read_small(path(std::string(board::kBatterySupply) + "/status"))));
}

void Rescue::tick(int64_t now)
{
    if (now - beat_at_ >= 1000) {
        if (!args_.pages)
            marks_.heartbeat();
        beat_at_ = now;
    }
    if (run_.live()) {
        run_.poll(now);
        if (run_.live() && now - shown_at_ >= 1000 && !dark_)
            working(now);
    }
    VerbDone d;
    if (run_.take(d))
        done_verb(d, now);
    if (now - poll_at_ >= kCardPollMs) {
        poll_at_ = now;
        bool here = card_in(env_);
        if (here && !card_was_)
            card_new_ = true;
        if (!here)
            card_new_ = false;
        card_was_ = here;
        if ((rescue_board() & kRescueRec) && !run_.live() && job_ == Job::None && !asking_ && !page_.confirming() &&
            !page_.list_open() && !page_.sheet_open()) {
            RescueCard c = read_card(env_);
            if (c.state != card_.state || c.why != card_.why) {
                const auto& rows = page_.rows();
                std::string id = page_.focus() < (int)rows.size() ? rows[(size_t)page_.focus()].id : "start";
                refresh();
                show_row(at_, id);
            }
        }
    }
    if (card_new_ && !(rescue_board() & kRescueRec) && !run_.live() && job_ == Job::None && !done())
        exit_ = kRescueCard;
    if (chord_at_ >= 0 && now - chord_at_ >= kChordMs && !run_.live() && !done())
        exit_ = kRescueDownload;
    if (!asking_ && job_ == Job::None && at_ == RescuePage::Firmware && !page_.confirming() && page_.settled(now)) {
        const std::vector<RecoveryPage::Row>& rows = page_.rows();
        auto yes = [](const RecoveryPage::Row& r) { return strcmp(r.id, "imageyes") == 0; };
        if (std::any_of(rows.begin(), rows.end(), yes))
            show(at_, page_.focus());
    }
    if (args_.pages)
        return;
    int64_t off = (int64_t)(tok::power_screenOffDefaultS >> 16) * 1000;
    int64_t idle = (int64_t)(tok::settings_idleDefault >> 16) * 60000;
    if (!dark_ && !run_.live() && job_ == Job::None && now - input_at_ >= off)
        dark_ = true;
    if (!done() && now - input_at_ >= idle && !run_.live() && job_ == Job::None && !charger())
        exit_ = kRescuePowerOff;
}

int64_t Rescue::wake_at(int64_t now) const
{
    int64_t off = (int64_t)(tok::power_screenOffDefaultS >> 16) * 1000;
    int64_t idle = (int64_t)(tok::settings_idleDefault >> 16) * 60000;
    int64_t at = std::min(beat_at_ + 1000, poll_at_ + kCardPollMs);
    if (!args_.pages)
        at = std::min(at, dark_ ? input_at_ + idle : input_at_ + off);
    if (run_.live())
        at = std::min(at, now + 100);
    else if (chord_at_ >= 0)
        at = std::min(at, chord_at_ + kChordMs);
    int64_t w = page_.wake_at(now);
    if (w >= 0)
        at = std::min(at, w);
    return std::max(at, now);
}

std::string Rescue::state_line() const
{
    std::string s = std::string("page ") + rescue_page_name(at_) + "\nfocus " + std::to_string(page_.focus()) + "\n";
    for (const RecoveryPage::Row& r : page_.rows())
        s += std::string("row ") + r.id + " " + r.title + (r.value.empty() ? "" : " = " + r.value) + "\n";
    const Menu& m = page_.dialog();
    if (page_.sheet_open() || (page_.list_waiting() && m.form() == Menu::Sheet))
        s += "sheet " + m.title() + " focus " + std::to_string(m.focus()) + " mark " + std::to_string(m.mark()) + "\n";
    else if (page_.confirm_open())
        s += "dialog " + m.title() + " focus " + std::to_string(m.focus()) + "\n";
    return s;
}

bool Rescue::dump(const Surface& shown) const
{
    Buffer copy;
    Surface out = copy.surface();
    for (int y = 0; y < out.h && y < shown.h; y++)
        for (int x = 0; x < out.w && x < shown.w; x++)
            out.at(x, y) = shown.at(x, y);
    std::string st = state_line();
    bool ok = write_atomic(env_.run + "/funeos-rescue.fb", copy.pix.data(), copy.pix.size() * sizeof(Pix), "", 0600);
    return write_atomic(env_.run + "/funeos-rescue.state", st.data(), st.size(), "", 0644) && ok;
}

void Rescue::quit() { run_.stop(); }

bool rescue_frame(Rescue& r, Presenter& p, int64_t now)
{
    if (!r.page().animating(now) || !p.claim())
        return false;
    r.page().frame(now, p);
    p.flip();
    return true;
}

int rescue_drain(Presenter& p)
{
    PanDone d;
    int n = 0;
    while (p.take_done(d))
        n++;
    return n;
}

}
