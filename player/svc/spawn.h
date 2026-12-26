#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

struct SvcLimit {
    int res = 0;
    uint64_t value = 0;
};

struct SvcSpawn {
    int exe = -1, ctl = -1, data = -1, log = -1, funeos_ctl = -1, payload = -1, err = -1;
    uid_t uid = 0;
    gid_t gid = 0;
    bool drop = true, pdeath = false, strict = false, no_net = false, copy = false;
    std::string name, root, path, conf_name, conf;
    std::vector<std::string> argv;
    std::vector<SvcLimit> limits;
    std::vector<int> ambient;
    int nice = 10, oom = 500;
    std::vector<std::string> env;
};

pid_t svc_spawn(const SvcSpawn& s);

}
