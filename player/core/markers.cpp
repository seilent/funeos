#include "markers.h"

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

#include "../lib/util.h"
#include "log.h"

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
    unlink(clean_.c_str());
    fsync_dir(dir_of(clean_));
    if (FILE* f = fopen(healthy_file.c_str(), "r")) {
        int s = 0;
        if (fscanf(f, "%d", &s) == 1 && s > 0)
            healthy_s_ = s;
        fclose(f);
    }
}

bool Markers::early_crash(const std::string& runs_file)
{
    int n = 0;
    if (FILE* f = fopen(runs_file.c_str(), "r")) {
        if (fscanf(f, "%d", &n) != 1)
            n = 0;
        fclose(f);
    }
    return n >= 2;
}

void Markers::first_frame(int64_t now)
{
    if (first_ < 0)
        first_ = now;
}

void Markers::heartbeat(int64_t now)
{
    seq_++;
    put(dir_ + "/funeos.hb", std::to_string(seq_) + "\n");
    if (!healthy_ && first_ >= 0 && now - first_ >= (int64_t)healthy_s_ * 1000) {
        healthy_ = put(dir_ + "/funeos.healthy", "");
        if (healthy_)
            log_info("funeos: healthy after %d s\n", healthy_s_);
    }
}

void Markers::poweroff() { put(dir_ + "/funeos.poweroff", ""); }

void Markers::recovery() { put(dir_ + "/funeos.recovery", ""); }

void Markers::restart() { put(dir_ + "/funeos.restart", ""); }

void Markers::stop()
{
    write_atomic(clean_, "", 0);
    put(dir_ + "/funeos.stop", "");
}

}
