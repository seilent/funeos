#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

struct SvcIpcObj {
    char kind = 'm';
    int id = -1;
    uid_t uid = 0, cuid = 0;
    pid_t cpid = 0;
    uint64_t bytes = 0;
};

std::vector<SvcIpcObj> svc_ipc_parse(const std::string& shm, const std::string& msg, const std::string& sem);
std::vector<pid_t> uid_pids(const std::string& proc, uid_t uid);
void uid_kill(const std::string& proc, uid_t uid);
std::vector<SvcIpcObj> uid_ipc(const std::string& sysvipc, uid_t uid);
void ipc_drop(const SvcIpcObj& o);

}
