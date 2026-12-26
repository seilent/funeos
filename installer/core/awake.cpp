#include "awake.h"

#include <vector>

#include "os.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;
#endif

namespace fd::inst {

namespace {

#ifndef _WIN32
void nap_ms(long ms)
{
    timespec t{0, ms * 1000000};
    nanosleep(&t, nullptr);
}

bool exited(int pid, long ms)
{
    for (long waited = 0;; waited += 20) {
        int st = 0;
        if (waitpid(pid, &st, WNOHANG) == pid)
            return true;
        if (waited >= ms)
            return false;
        nap_ms(20);
    }
}

std::string first_line(const std::string& path)
{
    std::string s;
    if (!read_file(path, s))
        return "";
    return s.substr(0, s.find('\n'));
}
#endif

}

Awake::~Awake() { stop(); }

bool Awake::start(std::string& why)
{
    if (on_)
        return true;
#ifdef _WIN32
    if (!SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)) {
        why = "Windows did not take the request to stay awake";
        return false;
    }
    on_ = true;
    return true;
#else
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        why = "no pipe for systemd-inhibit";
        return false;
    }
    std::vector<std::string> args = {"systemd-inhibit",      "--what=sleep:idle:handle-lid-switch", "--mode=block",
                                     "--who=funeos-install", "--why=writing the player",            "cat"};
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(&a[0]);
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[0], 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    int r = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[0]);
    if (r != 0 || exited(pid, 200)) {
        close(p[1]);
        why = "systemd-inhibit did not start, so this computer may sleep while it works";
        return false;
    }
    pid_ = pid;
    fd_ = p[1];
    on_ = true;
    return true;
#endif
}

void Awake::stop()
{
    if (!on_)
        return;
    on_ = false;
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS);
#else
    close(fd_);
    fd_ = -1;
    if (!exited(pid_, 1000)) {
        kill(pid_, SIGKILL);
        waitpid(pid_, nullptr, 0);
    }
    pid_ = -1;
#endif
}

PcPower pc_power()
{
    PcPower p;
#ifdef _WIN32
    SYSTEM_POWER_STATUS s;
    if (!GetSystemPowerStatus(&s) || s.ACLineStatus == 255)
        return p;
    p.known = true;
    p.on_battery = s.ACLineStatus == 0;
    p.percent = s.BatteryLifePercent == 255 ? -1 : s.BatteryLifePercent;
#else
    const std::string root = "/sys/class/power_supply";
    DIR* d = opendir(root.c_str());
    if (!d)
        return p;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.')
            continue;
        std::string dir = path_join(root, e->d_name);
        if (first_line(path_join(dir, "type")) != "Battery" || first_line(path_join(dir, "scope")) == "Device")
            continue;
        std::string cap = first_line(path_join(dir, "capacity"));
        if (cap.empty() || cap.size() > 3 || cap.find_first_not_of("0123456789") != std::string::npos)
            continue;
        p.known = true;
        p.percent = std::stoi(cap);
        p.on_battery = first_line(path_join(dir, "status")) == "Discharging";
        break;
    }
    closedir(d);
#endif
    return p;
}

bool pc_battery_low(const PcPower& p) { return p.known && p.on_battery && p.percent >= 0 && p.percent < kPcBatteryLow; }

}
