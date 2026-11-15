#include "rescue.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../lib/util.h"
#include "../sys/backlight.h"
#include "../ui/tokens.h"

namespace fd {

namespace {

constexpr const char* kLogoEnds[] = {"funeos-bootlogo: shown", "funeos-bootlogo: no fb0 after",
                                     "funeos-bootlogo: dev/nobootlogo", "funeos-bootlogo: funeos runs"};

bool exists(const std::string& p)
{
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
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

std::string lower(std::string s)
{
    for (char& c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

bool ends(const std::string& s, const std::string& tail)
{
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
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

bool first_one(const std::string& path) { return !path.empty() && read_small(path).compare(0, 1, "1") == 0; }

bool key_bits(int fd, RescueIoctl io, std::vector<int>& codes)
{
    unsigned long bits[KEY_MAX / (8 * sizeof(unsigned long)) + 1] = {};
    if (io(fd, EVIOCGKEY(sizeof bits), bits) < 0)
        return false;
    codes.clear();
    for (int c = 0; c <= KEY_MAX; c++)
        if (bits[c / (8 * sizeof(unsigned long))] >> (c % (8 * sizeof(unsigned long))) & 1)
            codes.push_back(c);
    return true;
}

int sys_ioctl(int fd, unsigned long req, void* arg) { return ::ioctl(fd, req, arg); }

int open_adc(const std::string& root)
{
    std::string dir = root + "/sys/class/input";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return -1;
    int fd = -1;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        if (trim(read_small(dir + "/" + e->d_name + "/device/name")) != board::kInputAdcKeys)
            continue;
        fd = ::open((root + "/dev/input/" + e->d_name).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0)
            break;
    }
    closedir(d);
    return fd;
}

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

int64_t logo_ended(int fd)
{
    char b[1024];
    int64_t at = -1;
    for (;;) {
        ssize_t n = read(fd, b, sizeof b - 1);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        b[n] = 0;
        for (const std::string& l : lines(b)) {
            bool end = false;
            for (const char* e : kLogoEnds)
                end = end || l.find(e) != std::string::npos;
            if (!end || at != -1)
                continue;
            unsigned prio = 0;
            unsigned long long seq = 0, us = 0;
            at = sscanf(l.c_str(), "%u,%llu,%llu", &prio, &seq, &us) == 3 ? (int64_t)(us / 1000) : -2;
        }
    }
    return at;
}

}

std::string rescue_line(const RescueArgs& a)
{
    if (a.entry == "crash")
        return "crashed 3 times. try start safe";
    if (a.entry == "gate")
        return a.why.empty() ? "card firmware refused" : "card firmware refused: " + a.why;
    if (a.entry == "journal")
        return kDataRepair;
    return "";
}

std::string rescue_key_hint()
{
    return board::kKeyMap == board::KeyMap::Nav ? "play selects. hold power for power off"
                                                : "power selects. hold power for power off";
}

std::string rescue_top_line(const RescueArgs& a, bool start, bool held)
{
    std::string why = rescue_line(a);
    if (why.empty() && (!start || held))
        why = kDataRepair;
    return why.empty() ? rescue_key_hint() + "\n" + "any key wakes the screen" : why + "\n" + rescue_key_hint();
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

bool rescue_toast(const std::string& id, const std::string& title, const VerbDone& d, std::string& line,
                  std::string& sub)
{
    std::string l = verb_line(d.out);
    auto has = [&](const char* x) { return l.find(x) != std::string::npos; };
    if (!d.known) {
        line = title + " ended";
        sub = "check it on the page";
        return true;
    }
    if (d.rc == 0) {
        line = id == "backup"        ? "backed up"
               : id == "logs"        ? "logs copied"
               : id == "restoretar"  ? "restored"
               : id == "keepold"     ? "older copy in use"
               : id == "factory"     ? "factory reset done"
               : id == "usbdebug"    ? "usb debugging on"
               : id == "resetdevice" ? "settings reset"
               : id == "resetuser"   ? "settings reset"
                                     : title + " done";
        sub = id == "logs"         ? "in funeos-logs on the card"
              : id == "restoretar" ? "start funeos to use it"
              : id == "keepold"    ? "the newer copy is kept aside"
              : id == "usbdebug"   ? "adb comes at the next start"
              : id == "factory" || id == "resetdevice" || id == "resetuser" ? "at the next start"
                                                                             : "";
        if (id == "backup" && head(l, "backup ")) {
            std::string f = l.substr(7);
            sub = "saved as " + backup_name(f.substr(0, f.find(',')));
        }
        return true;
    }
    line = title + " not done";
    bool busy = head(l, "data dir busy") || head(l, "card writer lock held by");
    bool part = has(" not moved") || head(l, "funeos.new not marked complete");
    if (id == "backup" || id == "logs") {
        sub = busy                                                  ? "try again in a minute"
              : head(l, "card free ") && has(", the backup needs ") ? "card full"
              : head(l, "card ") && has(" not mounted rw")          ? "card not writable"
              : id == "backup"                                      ? "not saved"
                                                                    : "not copied";
    } else if (id == "restoretar") {
        sub = busy                                                   ? "try again in a minute"
              : head(l, "data free ") && has(", the restore needs ") ? "not enough room on the unit"
              : head(l, "two copies kept, restore refused")          ? "use the older copy first"
              : part ? "stopped part way, the data page shows what is kept"
                     : "nothing changed";
    } else if (id == "keepold") {
        sub = busy                       ? "try again in a minute"
              : head(l, "no old copy kept") ? "there is no older copy"
              : has(" not moved")           ? "stopped part way, the data page shows what is kept"
                                            : "nothing changed";
    } else if (id == "resetuser") {
        sub = busy                             ? "try again in a minute"
              : head(l, "user files not removed") ? "settings reset, some files left. run it again"
                                                  : "nothing changed";
    } else if (id == "factory") {
        sub = busy   ? "try again in a minute"
              : part ? "stopped part way, the data page shows what is kept"
                     : "nothing changed";
    } else if (id == "resetdevice") {
        sub = busy ? "try again in a minute" : "nothing changed";
    } else if (id == "usbdebug") {
        sub = busy ? "try again in a minute" : "not changed";
    } else if (id == "set") {
        sub = busy                                        ? "try again in a minute"
              : head(l, "set: funeos is running")         ? "funeos is running"
              : head(l, "set: funeos started")            ? "funeos started, start it again from here"
              : head(l, "set: settings.ini too big")      ? "factory reset or a computer"
              : head(l, "set: settings.ini holds a NUL byte") ? "factory reset or a computer"
              : head(l, "set: settings from an older firmware") ? "start funeos once first"
              : head(l, "set: data not mounted")          ? "internal storage not ready"
                                                          : "not saved";
    } else {
        return false;
    }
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
    if (!l.empty()) {
        size_t sp = l.find(' ');
        c.state = l.substr(0, sp);
        c.why = sp == std::string::npos ? "" : trim(l.substr(sp + 1));
        return c;
    }
    c.state = "none";
    for (const std::string& m : lines(read_small(e.root + "/proc/mounts"))) {
        std::vector<std::string> w = words(m);
        if (w.size() >= 4 && w[1] == e.card)
            c.state = w[3].compare(0, 2, "rw") == 0 && (w[3].size() == 2 || w[3][2] == ',') ? "rw" : "ro";
    }
    return c;
}

std::string card_line(const RescueCard& c)
{
    if (c.state == "rw")
        return "";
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
    std::string lk = e.root + "/tmp/funeos-datafw.lock", pid = trim(read_small(lk + "/pid"));
    struct stat ls {};
    if (pid.empty() && lstat(lk.c_str(), &ls) == 0 && S_ISDIR(ls.st_mode) && time(nullptr) - ls.st_mtime < 60)
        s.held = true;
    if (!pid.empty() && pid.find_first_not_of("0123456789") == std::string::npos) {
        std::string cmd = read_small(e.root + "/proc/" + pid + "/cmdline");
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
    s.why = !s.mounted ? "internal storage not ready" : s.held ? kDataRepair : "";
    return s;
}

ImageList search_images(const std::string& card, const char* board, int max_entries, int64_t budget_ms,
                        RescueClock now)
{
    ImageList L;
    int64_t t0 = now();
    std::string own = lower(std::string(board) + ".upt");
    std::vector<std::string> dirs = {card}, subs;
    for (size_t di = 0; di < dirs.size() && !L.capped; di++) {
        bool top = di == 0;
        DIR* d = opendir(dirs[di].c_str());
        if (!d)
            continue;
        while (dirent* e = readdir(d)) {
            L.timed = now() - t0 > budget_ms;
            if (++L.entries > max_entries || L.timed) {
                L.capped = true;
                break;
            }
            std::string n = e->d_name;
            if (n.empty() || n[0] == '.')
                continue;
            std::string full = dirs[di] + "/" + n, ln = lower(n);
            if (top && real_dir(full)) {
                if (ln != "funeos-backup" && ln != "funeos-logs")
                    dirs.push_back(full);
                continue;
            }
            if (!ends(ln, ".upt") || ln.find(".part.") != std::string::npos || !regular(full))
                continue;
            if (top && ln == own)
                continue;
            if (top && ln == "update.upt") {
                L.update = true;
                continue;
            }
            L.paths.push_back(full);
        }
        closedir(d);
    }
    std::sort(L.paths.begin(), L.paths.end());
    return L;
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

bool statement_read(const std::string& out, int rc, ImageRow& row)
{
    std::vector<std::string> w = words(last_line(out));
    if ((rc != 0 && rc != 6) || w.size() < 2 || w[0] != (rc == 0 ? "signed" : "older"))
        return false;
    row.rc = rc;
    row.version = w[1];
    row.test = w.size() > 2 && w[2] == "test";
    return true;
}

std::string image_value(const ImageRow& r)
{
    return r.rc == 6 ? "older " + r.version : r.test ? "test " + r.version : r.version;
}

std::string image_title(const ImageRow& r)
{
    return r.rc == 6 ? "older " + r.version : r.test ? "test signed " + r.version : "update " + r.version;
}

std::string image_body(Fonts& f, const ImageRow& m, const std::string& k)
{
    if (m.test)
        return kImageTest;
    std::string b = "restarts to install. " + k + " stays as known good";
    return !k.empty() && RecoveryPage::body_fits(f, b) ? b : "restarts to install. K stays as known good";
}

std::vector<int> keys_down(int fd, RescueIoctl io)
{
    std::vector<int> codes;
    key_bits(fd, io ? io : sys_ioctl, codes);
    return codes;
}

void ignore_held(Input& in, const std::vector<int>& codes, int64_t now)
{
    if (codes.empty())
        return;
    in.after_wake(now);
    std::vector<Event> none;
    for (int c : codes)
        in.key(c, 1, now, none);
}

HeldRead held_read(const HeldEnv& e)
{
    HeldRead r;
    RescueIoctl io = e.io ? e.io : sys_ioctl;
    int64_t t0 = e.now(), window = -1, logo_end = -1;
    int fd = -1, km = -1;
    if (e.logo)
        km = ::open((e.root + "/dev/kmsg").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    for (;;) {
        int64_t t = e.now();
        if (fd < 0) {
            fd = open_adc(e.root);
            if (fd >= 0 && !r.opened) {
                r.opened = true;
                window = t + e.window_ms;
            }
        }
        std::vector<int> codes;
        if (fd >= 0 && !key_bits(fd, io, codes)) {
            ::close(fd);
            fd = -1;
        } else if (fd >= 0 && e.key >= 0 && std::find(codes.begin(), codes.end(), e.key) != codes.end()) {
            r.held = true;
            r.at = t - t0;
            break;
        }
        if (e.logo) {
            int64_t at = km >= 0 && !r.logo_seen ? logo_ended(km) : -1;
            if (at != -1) {
                r.logo_seen = true;
                logo_end = (at == -2 ? t : at) + e.after_ms;
            }
            if (t - t0 >= e.cap_ms || (r.logo_seen && t >= logo_end))
                break;
        } else if (r.opened ? t >= window : t - t0 >= e.open_ms) {
            break;
        }
        e.sleep_ms(e.step_ms);
    }
    r.end = e.now() - t0;
    if (fd >= 0)
        ::close(fd);
    if (km >= 0)
        ::close(km);
    return r;
}

int run_held(const HeldEnv& e)
{
    HeldRead r = held_read(e);
    const char* form = e.logo ? "logo" : "power on";
    char line[160];
    snprintf(line, sizeof line, "funeos-rescue: %s, %s form, %s%s, %lld ms", r.held ? "key held" : "no key", form,
             r.opened ? "input open" : "no input", r.logo_seen ? ", logo seen" : "", (long long)r.end);
    kmsg(e.root, line);
    if (r.held) {
        std::string body = std::string(form) + "\n";
        if (!write_atomic(e.root + "/tmp/funeos-rescue.key", body.data(), body.size()))
            fprintf(stderr, "funeos-rescue: key file not written\n");
        std::string msg = e.root + "/usr/bin/funeos-fbmsg", font = e.root + "/usr/share/funeos/fonts/selawk.ttf";
        if (access(msg.c_str(), X_OK) == 0) {
            pid_t pid = fork();
            if (pid == 0) {
                execl(msg.c_str(), msg.c_str(), font.c_str(), "recovery", (char*)nullptr);
                _exit(127);
            }
            int st = 0;
            if (pid > 0)
                waitpid(pid, &st, 0);
        }
        Backlight b;
        b.open(e.root + board::kBacklight + "/brightness");
        b.percent(tok::settings_brightnessDefault >> 16);
        b.on();
    }
    if (!write_atomic(e.root + "/tmp/funeos-rescue.done", "", 0))
        fprintf(stderr, "funeos-rescue: done file not written\n");
    return 0;
}

Rescue::Rescue(Fonts& f, RescueEnv env, RescueArgs a, RescueClock clock)
    : fonts_(f), env_(std::move(env)), args_(std::move(a)), clock_(clock), page_(f), run_(env_.run)
{
    seq_ = trim(read_small(path("/etc/funeos/seq")));
    if (seq_.empty() || seq_.size() > 10 || seq_.find_first_not_of("0123456789") != std::string::npos)
        seq_ = "0";
}

void Rescue::open(int64_t now)
{
    marks_.start(env_.run, "", "");
    marks_.heartbeat(now);
    beat_at_ = input_at_ = poll_at_ = now;
    card_was_ = exists(path("/dev/mmcblk0p1"));
    refresh();
    if (run_.adopt(now)) {
        const RescueRow* r = rescue_row(run_.verb().c_str());
        title_ = r ? r->title : run_.verb();
        verb_id_ = run_.verb();
        job_ = verb_id_ == "set" ? Job::Set : run_.kind() == VerbKind::Write ? Job::Write : Job::Read;
        working(now);
        return;
    }
    if (args_.ums)
        show(RescuePage::Storage);
    else
        show(RescuePage::Top, args_.entry == "crash" || args_.entry == "gate" ? row_index(RescuePage::Top, "safe") : 0);
}

void Rescue::refresh()
{
    card_ = read_card(env_);
    data_ = read_data(env_, run_.pgid());
    view_.card = card_.state == "rw" || card_.state == "ro";
    view_.card_rw = card_.state == "rw";
    view_.data = data_.mounted && !data_.held;
    view_.kept_two = data_.kept_two;
    view_.start = data_.start;
    bool marker = first_one(path("/etc/funeos/testkey"));
    view_.usb_on = usb_debug_value(read_small(env_.data + "/settings.ini"), marker) == "on";
    backups_ = view_.card ? list_backups(env_.card, board::kName) : std::vector<std::string>{};
    view_.backups = (int)backups_.size();
    std::string ini = view_.data ? rescueset_load(env_.data + "/settings.ini") : "";
    sets_.clear();
    view_.set_values.clear();
    for (const SetSpec& sp : rescueset_specs()) {
        SetRead r = rescueset_read(ini, sp);
        sets_.push_back({sp.key, r});
        view_.set_values.push_back({sp.key, r.usable() ? rescueset_word(sp, r.value) : ""});
    }
}

std::string Rescue::line_for(RescuePage p) const
{
    switch (p) {
    case RescuePage::Top:
        return rescue_top_line(args_, view_.start, data_.held);
    case RescuePage::Settings:
        return view_.data ? kSettingsLine : data_.why;
    case RescuePage::Data:
        return !view_.data ? data_.why
             : view_.kept_two ? "a restore or reset was cut off. two copies are kept"
                              : card_line(card_);
    case RescuePage::Reset:
        return view_.data ? "" : data_.why;
    case RescuePage::Usb:
        return view_.card ? "" : card_line(card_);
    case RescuePage::Firmware:
        return !view_.card_rw ? card_line(card_) : view_.k == RescueK::None ? k_line_ : "";
    case RescuePage::Images: {
        std::string l = not_listed_ > 0 ? std::to_string(not_listed_) + " not listed" : "";
        std::string cap = timed_ ? "search stopped after " + std::to_string(kImageBudgetMs / 1000) + " s"
                                 : "search stopped at " + std::to_string(kImageEntries) + " entries";
        if (capped_)
            l += (l.empty() ? "" : ", ") + cap;
        return l;
    }
    case RescuePage::Storage:
        return "usb storage on. eject the card on the computer, then stop";
    case RescuePage::Backups:
        return rescue_list_line(view_.backups, list_at_);
    default:
        return "";
    }
}

void Rescue::show(RescuePage p, int focus)
{
    at_ = p;
    std::vector<RecoveryPage::Row> items, rows;
    std::vector<std::string> paths;
    if (p == RescuePage::Images || p == RescuePage::Backups) {
        if (p == RescuePage::Images) {
            if (update_upt_)
                items.push_back({"update", "update.upt", RecoveryPage::Act::None, {}, "remove on a computer"});
            for (const ImageRow& m : imgs_) {
                RecoveryPage::Row r{"image", m.name, RecoveryPage::Act::Row, {image_title(m)}, image_value(m), {},
                                    "update firmware", "keep firmware"};
                r.body = image_body(fonts_, m, k_name_);
                if (m.rc == 6 || m.test)
                    r.sub = kSettingsBack;
                items.push_back(r);
            }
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
        }
        std::vector<std::string> all;
        if (p == RescuePage::Images && update_upt_)
            all.push_back("");
        if (p == RescuePage::Images)
            for (const ImageRow& m : imgs_)
                all.push_back(m.path);
        else
            all = backups_;
        int pages = rescue_list_pages((int)items.size()), per = rescue_per_list();
        int from = pages == 1 ? 0 : (list_at_ % pages) * per;
        rows = rescue_list(items, list_at_);
        for (size_t i = 0; i < rows.size(); i++)
            paths.push_back(strcmp(rows[i].id, "more") == 0 ? "" : all[(size_t)from + i]);
        for (const RecoveryPage::Row& r : rescue_rows(p, view_)) {
            rows.push_back(r);
            paths.push_back("");
        }
    } else {
        rows = rescue_rows(p, view_);
        paths.assign(rows.size(), "");
    }
    paths_ = paths;
    page_.menu(rescue_page_header(p), line_for(p), rows, focus);
}

void Rescue::toast(const std::string& line, const std::string& sub, int64_t now)
{
    page_.toast(line, sub, now);
    toasted_ = line;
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
        show(at_, page_.focus());
        toast(title + " failed", why, now);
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
    bool card = verb_id_ == "restoretar" || (r && r->helper && strcmp(r->helper, kCardfw) == 0);
    std::string line = !run_.writing() ? "reading the card"
                     : "still working " + std::to_string(s) + " s" + (card ? ". keep the card in" : "");
    page_.status_page("recovery", line, {{title_, untag(run_.progress())}});
    shown_at_ = now;
}

void Rescue::firmware(int64_t now)
{
    at_ = RescuePage::Firmware;
    imgs_.clear();
    cand_.clear();
    not_listed_ = 0;
    capped_ = timed_ = update_upt_ = false;
    view_.k = RescueK::None;
    view_.k_version.clear();
    view_.images = -1;
    k_twin_.clear();
    k_name_.clear();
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
}

void Rescue::check_read(const VerbDone& d)
{
    std::string b = board::kName;
    bool no_k = false, upt_bad = false, twin_bad = false;
    std::string first;
    for (const std::string& raw : lines(d.out)) {
        std::string l = untag(trim(raw));
        std::vector<std::string> w = words(l);
        if (l.compare(0, 6, "K for ") == 0 && w.size() >= 4)
            k_twin_ = w[3];
        else if (l == "no K for " + b)
            no_k = true;
        else if (l.compare(0, b.size() + 9, b + ".upt md5 ") == 0)
            upt_bad = true;
        else if (!k_twin_.empty() && l.compare(0, k_twin_.size() + 5, k_twin_ + " md5 ") == 0)
            twin_bad = true;
        if (first.empty() && !l.empty() && l.compare(0, 6, "K for ") != 0 && l.compare(0, 12, "check failed") != 0 &&
            l != "check ok" && l.compare(0, 6, "legacy") != 0)
            first = l;
    }
    view_.k = RescueK::None;
    if (d.rc == 0 && !k_twin_.empty())
        view_.k = RescueK::Flash;
    else if (d.rc != 0 && no_k && regular(env_.card + "/" + b + ".upt"))
        view_.k = RescueK::Stock;
    else if (d.rc != 0 && !k_twin_.empty() && upt_bad && !twin_bad)
        view_.k = RescueK::Restore;
    k_line_ = view_.k == RescueK::None ? (first.empty() ? verb_line(d.out) : first) : "";
    if (!k_twin_.empty()) {
        std::string v = k_twin_.substr(std::min(k_twin_.size(), b.size() + 5));
        if (ends(v, ".bak"))
            v = v.substr(0, v.size() - 4);
        size_t dash = v.rfind('-');
        k_name_ = dash == std::string::npos ? v : v.substr(0, dash);
    }
    if (view_.k == RescueK::Flash)
        view_.k_version = k_name_;
}

void Rescue::next_statement(int64_t now)
{
    while (next_cand_ < (int)cand_.size()) {
        const std::string& p = cand_[(size_t)next_cand_++];
        if (verb(Job::Statements, rescue_row("statement"), {p, p + ".sig", seq_}, "images", now))
            return;
        not_listed_++;
    }
    view_.images = (int)imgs_.size();
    firmware_shown(now);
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
    case Job::KSig: {
        if (j == Job::Check) {
            check_read(d);
            std::string sig = env_.card + "/" + k_twin_ + ".sig";
            if (view_.k == RescueK::Flash && regular(sig) &&
                verb(Job::KSig, rescue_row("statement"), {env_.card + "/" + k_twin_, sig, seq_}, "firmware", now))
                return;
        } else {
            ImageRow k;
            if (statement_read(d.out, d.rc, k)) {
                view_.k_version = image_value(k);
                k_name_ = k.version;
            }
        }
        ImageList L = search_images(env_.card, board::kName, kImageEntries, kImageBudgetMs, clock_);
        cand_ = L.paths;
        capped_ = L.capped;
        timed_ = L.timed;
        update_upt_ = L.update;
        next_cand_ = 0;
        next_statement(now);
        return;
    }
    case Job::Statements: {
        ImageRow m;
        m.path = cand_[(size_t)next_cand_ - 1];
        m.name = m.path.size() > env_.card.size() ? m.path.substr(env_.card.size() + 1) : m.path;
        if (statement_read(d.out, d.rc, m))
            imgs_.push_back(m);
        else
            not_listed_++;
        next_statement(now);
        return;
    }
    case Job::FlashK:
        if (d.rc == 0) {
            exit_ = kRescueFlash;
            return;
        }
        show(RescuePage::Firmware);
        toast("flash K failed", last, now);
        return;
    case Job::KeepRoot:
        if (d.rc == 0 && verb(Job::RestoreK, rescue_row("restorek"), {}, title_, now))
            return;
        pend_line_ = title_ + " failed";
        pend_sub_ = last;
        firmware(now);
        return;
    case Job::Flash:
        if (d.rc == 0) {
            exit_ = kRescueFlash;
            return;
        }
        pend_line_ = title_ + " failed";
        pend_sub_ = last;
        firmware(now);
        return;
    case Job::RestoreK:
        if (!then_.empty()) {
            std::string p = then_;
            then_.clear();
            if (d.rc == 0 && verb(Job::Flash, rescue_row("flash"), {p}, then_title_, now))
                return;
            pend_line_ = then_title_ + " failed";
            pend_sub_ = last;
            firmware(now);
            return;
        }
        pend_line_ = d.rc == 0 ? "restore K done" : "restore K failed";
        pend_sub_ = last;
        firmware(now);
        return;
    case Job::Read:
        refresh();
        show(at_, 0);
        return;
    case Job::Set:
    case Job::Write:
    case Job::None: {
        std::string id = verb_id_, line, sub, title = title_;
        refresh();
        bool home = d.rc == 0 && (id == "restoretar" || id == "keepold" || id == "resetdevice" || id == "resetuser" ||
                                  id == "factory");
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
            show(RescuePage::Settings, row_index(RescuePage::Settings, key));
            rescue_toast("set", title, d, line, sub);
            if ((d.known ? d.rc == 0 : set) && sp) {
                line = title + " " + rescueset_word(*sp, atoi(value.c_str()));
                sub = "at the next start";
            }
        } else {
            RescuePage at = at_ == RescuePage::Backups && view_.backups == 0 ? RescuePage::Data : at_;
            if (home)
                show(RescuePage::Top, row_index(RescuePage::Top, "start"));
            else
                show(at, at == RescuePage::Backups ? verb_focus_ : row_index(at, id));
            if (!rescue_toast(id, title, d, line, sub)) {
                line = title + (d.rc == 0 && d.known ? " done" : d.known ? " failed" : " ended");
                sub = last;
            }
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
    if (id == "image") {
        auto m = std::find_if(imgs_.begin(), imgs_.end(), [&](const ImageRow& r) { return r.path == p; });
        if (m == imgs_.end())
            return;
        if (view_.k == RescueK::Restore) {
            then_ = p;
            then_title_ = m->name;
            if (!verb(Job::KeepRoot, rescue_row("keeproot"), {}, m->name, now))
                then_.clear();
        } else {
            verb(Job::Flash, rescue_row("flash"), {p}, m->name, now);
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
        toast("usb debugging is on", "turn it off in settings", now);
        return;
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
            toast(sp->title, "start funeos once first", now);
            return;
        }
        std::vector<std::string> items;
        int mark = rescue_sheet(*sp, cur.value, items, sheet_vals_);
        sheet_key_ = id;
        page_.open_values(sp->title, items, mark, sp->wrap, now);
        return;
    }
    case RescueKind::Exit:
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
        refresh();
        show(r->to);
        const std::vector<RecoveryPage::Row>& rows = page_.rows();
        for (size_t i = 0; i < rows.size(); i++) {
            const RescueRow* t = rescue_row(rows[i].id);
            if (t && t->kind == RescueKind::Page && t->to == from) {
                show(r->to, (int)i);
                break;
            }
        }
        return;
    }
    case RescueKind::More:
        list_at_++;
        show(at_, 0);
        return;
    case RescueKind::Write:
        if (strcmp(r->id, "restorek") == 0)
            verb(Job::KeepRoot, rescue_row("keeproot"), {}, r->title, now);
        else
            verb(Job::Write, r, {}, r->title, now);
        return;
    case RescueKind::Read:
        verb(Job::FlashK, r, {}, r->title, now);
        return;
    default:
        return;
    }
}

void Rescue::event(const Event& e, int64_t now)
{
    input_at_ = now;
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
    bool nav = board::kKeyMap == board::KeyMap::Nav;
    if (nav && m.kind == Ev::PowerTap) {
        if (!page_.sheet_open() && !page_.list_open() && !page_.confirming())
            dark_ = true;
        return;
    }
    if (nav && m.kind == Ev::Play)
        m.kind = Ev::PowerTap;
    RecoveryPage::Act a = page_.event(m, now);
    if (a == RecoveryPage::Act::Pick) {
        int i = page_.picked();
        if (power_open_) {
            power_open_ = false;
            if (i == 0)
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
    page_.open_list("power", {"screen off", "power off", "reboot"}, 0, now);
}

int Rescue::row_index(RescuePage p, const std::string& id) const
{
    std::vector<RecoveryPage::Row> rows = rescue_rows(p, view_);
    if (p == RescuePage::Backups)
        return 0;
    for (size_t i = 0; i < rows.size(); i++)
        if (id == rows[i].id)
            return (int)i;
    return 0;
}

bool Rescue::charger() const
{
    return (*board::kAcOnline && first_one(path(board::kAcOnline))) ||
           (*board::kUsbOnline && first_one(path(board::kUsbOnline)));
}

void Rescue::tick(int64_t now)
{
    if (now - beat_at_ >= 1000) {
        marks_.heartbeat(now);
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
        bool here = exists(path("/dev/mmcblk0p1"));
        if (here && !card_was_)
            card_new_ = true;
        if (!here)
            card_new_ = false;
        card_was_ = here;
    }
    if (card_new_ && !run_.live() && job_ == Job::None && !done())
        exit_ = kRescueCard;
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
    int64_t at = std::min({beat_at_ + 1000, poll_at_ + kCardPollMs, dark_ ? input_at_ + idle : input_at_ + off});
    if (run_.live())
        at = std::min(at, now + 100);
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
