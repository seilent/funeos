#pragma once
#include <cerrno>
#include <functional>
#include <sstream>
#include <string>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/util.h"

namespace fd {

inline int in_debugfs(const std::string& mounts, const std::string& dir, const std::function<int(const std::string&)>& f)
{
    auto leave = [&] {
        umount2(dir.c_str(), MNT_DETACH);
        rmdir(dir.c_str());
    };
    std::istringstream in(read_small(mounts));
    std::string dev, at, type, rest;
    while (in >> dev >> at >> type && std::getline(in, rest))
        if (type == "debugfs") {
            int e = f(at);
            if (at == dir)
                leave();
            return e;
        }
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return errno;
    int e = 0;
    if (mount("debugfs", dir.c_str(), "debugfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=0700") != 0)
        e = errno;
    else
        e = f(dir);
    leave();
    return e;
}

}
