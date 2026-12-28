#include "markers.h"

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../lib/util.h"
#include "clock.h"
#include "crash.h"
#include "log.h"
#include "logevent.h"

namespace fd {

namespace {

bool put(const std::string& path, const std::string& body)
{
    std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    bool ok = write(fd, body.data(), body.size()) == (ssize_t)body.size();
    ok = ::close(fd) == 0 && ok;
    return ok && rename(tmp.c_str(), path.c_str()) == 0;
}

}

void Markers::start(const std::string& run_dir, const std::string& healthy_file, const std::string& clean_file)
{
    dir_ = run_dir;
    clean_ = clean_file;
    rested_ = dir_of(clean_) + "/rested";
    unlink(clean_.c_str());
    fsync_dir(dir_of(clean_));
    if (FILE* f = fopen(healthy_file.c_str(), "r")) {
        int s = 0;
        if (fscanf(f, "%d", &s) == 1 && s > 0)
            healthy_s_ = s;
        fclose(f);
    }
}

void Markers::stamp(const char* name, int64_t boot_ms)
{
    stamps_.push_back({name, boot_ms});
    crash::mark(name);
}

void Markers::first_frame(int64_t now)
{
    if (first_ >= 0)
        return;
    first_ = now;
    first_boot_ = clock_ms(CLOCK_BOOTTIME);
    crash::mark("home");
    if (dir_.empty())
        return;
    std::string body;
    for (const auto& s : stamps_)
        body += s.first + " " + std::to_string(s.second) + "\n";
    body += "home " + std::to_string(clock_ms(CLOCK_BOOTTIME)) + "\n";
    put(dir_ + "/funeos.home", body);
    int fd = ::open((dir_ + "/funeos.tick").c_str(), O_WRONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode)) {
        ssize_t n = write(fd, "\n", 1);
        (void)n;
    }
    ::close(fd);
}

void Markers::heartbeat()
{
    seq_++;
    crash::beat(seq_);
    put(dir_ + "/funeos.hb", std::to_string(seq_) + "\n");
    if (!healthy_ && first_ >= 0 && clock_ms(CLOCK_BOOTTIME) - first_boot_ >= (int64_t)healthy_s_ * 1000) {
        healthy_ = put(dir_ + "/funeos.healthy", "");
        if (healthy_) {
            crash::mark("healthy");
            log_event("funeos: healthy after %d s\n", healthy_s_);
        }
    }
}

void Markers::scanned()
{
    scanned_ = true;
    if (board::kRescue && !put(dir_ + "/funeos.scanned", ""))
        fprintf(stderr, "funeos: %s/funeos.scanned not written\n", dir_.c_str());
}

void Markers::rest()
{
    if (rest_ || rested_.empty())
        return;
    rest_ = true;
    if (!write_atomic(rested_, "", 0, "", 0600))
        fprintf(stderr, "funeos: %s not written\n", rested_.c_str());
}

void Markers::poweroff() { put(dir_ + "/funeos.poweroff", ""); }

void Markers::recovery() { put(dir_ + "/funeos.recovery", ""); }

void Markers::restart() { put(dir_ + "/funeos.restart", ""); }

void Markers::stop()
{
    write_atomic(clean_, "", 0, "", board::kDataMode);
    put(dir_ + "/funeos.stop", "");
}

}
