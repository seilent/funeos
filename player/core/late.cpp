#include "late.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/inotify.h>
#include <unistd.h>

namespace fd {

namespace {

constexpr const char* kLate = "funeos.late";
constexpr const char* kAudio = "funeos.audio";
constexpr const char* kNoRadio = "funeos.noradio";

}

void LateGate::start(const std::string& run_dir, bool staged, int64_t wait_ms)
{
    close();
    dir_ = run_dir;
    staged_ = staged;
    wait_ms_ = wait_ms;
    late_ = audio_mark_ = radios_ = audio_ = false;
    home_ = -1;
    poll_at_ = 0;
    if (!staged_)
        return;
    fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd_ >= 0 && inotify_add_watch(fd_, dir_.c_str(), IN_CREATE | IN_MOVED_TO) < 0)
        close();
    check();
}

LateGate::Mark LateGate::mark(const char* name) const
{
    FILE* f = fopen((dir_ + "/" + name).c_str(), "r");
    if (!f)
        return Mark::Missing;
    bool waits = false;
    char line[128];
    while (fgets(line, sizeof line, f))
        waits = waits || strncmp(line, "wait ", 5) == 0;
    fclose(f);
    return waits ? Mark::Waits : Mark::Done;
}

NoRadio LateGate::no_radio() const
{
    NoRadio n;
    FILE* f = fopen((dir_ + "/" + kNoRadio).c_str(), "r");
    if (!f)
        return n;
    n.off = true;
    char soc[32] = "", id[32] = "", radio[32] = "";
    char line[128];
    if (fgets(line, sizeof line, f) && sscanf(line, "%31s %31s %31s", soc, id, radio) == 3) {
        n.soc = soc;
        n.id = id;
        n.radio = radio;
    }
    fclose(f);
    return n;
}

void LateGate::check()
{
    Mark a = mark(kAudio), l = mark(kLate);
    late_ = late_ || l == Mark::Done;
    audio_mark_ = audio_mark_ || a == Mark::Done || (a == Mark::Missing && l == Mark::Done);
    if (late_ && audio_mark_)
        close();
}

void LateGate::read()
{
    if (fd_ < 0)
        return;
    alignas(inotify_event) char buf[4096];
    bool seen = false;
    for (;;) {
        ssize_t n = ::read(fd_, buf, sizeof buf);
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n;) {
            const inotify_event* e = reinterpret_cast<const inotify_event*>(buf + i);
            seen = seen || (e->mask & IN_Q_OVERFLOW) ||
                   (e->len && (strcmp(e->name, kLate) == 0 || strcmp(e->name, kAudio) == 0));
            i += (ssize_t)sizeof(inotify_event) + e->len;
        }
    }
    if (seen)
        check();
}

void LateGate::home(int64_t now)
{
    if (home_ < 0)
        home_ = now;
}

bool LateGate::due(int64_t now, const bool& seen, const char* what)
{
    if (home_ < 0)
        return false;
    if (staged_ && !seen && fd_ < 0 && now >= poll_at_) {
        check();
        poll_at_ = now + kLatePollMs;
    }
    if (staged_ && !seen) {
        if (now < home_ + wait_ms_)
            return false;
        fprintf(stderr, "funeos: late %s not done after %lld ms\n", what, (long long)(now - home_));
    }
    return true;
}

bool LateGate::radios(int64_t now)
{
    if (radios_ || !due(now, late_, "stage"))
        return false;
    radios_ = true;
    return true;
}

bool LateGate::audio(int64_t now)
{
    if (audio_ || !due(now, audio_mark_, "audio"))
        return false;
    audio_ = true;
    return true;
}

int64_t LateGate::next_at() const
{
    if (home_ < 0 || !staged_ || ((radios_ || late_) && (audio_ || audio_mark_)))
        return -1;
    return fd_ < 0 ? std::min(home_ + wait_ms_, poll_at_) : home_ + wait_ms_;
}

void LateGate::close()
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

}
