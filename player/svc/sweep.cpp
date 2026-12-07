#include "sweep.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../lib/util.h"

namespace fd {

namespace {

bool zombie(const std::string& status)
{
    size_t at = status.find("\nState:");
    size_t i = at == std::string::npos ? at : status.find_first_not_of(" \t", at + 7);
    return i != std::string::npos && status[i] == 'Z';
}

}

std::vector<SvcIpcObj> svc_ipc_parse(const std::string& shm, const std::string& msg, const std::string& sem)
{
    std::vector<SvcIpcObj> out;
    auto lines = [](const std::string& text, auto fn) {
        size_t a = text.find('\n');
        while (a != std::string::npos && a + 1 < text.size()) {
            size_t b = text.find('\n', a + 1);
            std::string line = text.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
            fn(line);
            a = b;
        }
    };
    lines(shm, [&](const std::string& l) {
        long long key;
        int id, perms;
        unsigned long long size;
        int cpid, lpid;
        unsigned long nattch;
        unsigned uid, gid, cuid;
        if (sscanf(l.c_str(), "%lld %d %o %llu %d %d %lu %u %u %u", &key, &id, &perms, &size, &cpid, &lpid, &nattch, &uid,
                   &gid, &cuid) == 10)
            out.push_back({'m', id, (uid_t)uid, (uid_t)cuid, (pid_t)cpid, (uint64_t)size});
    });
    lines(msg, [&](const std::string& l) {
        long long key;
        int id, perms;
        unsigned long long cbytes, qnum;
        int lspid, lrpid;
        unsigned uid, gid, cuid;
        if (sscanf(l.c_str(), "%lld %d %o %llu %llu %d %d %u %u %u", &key, &id, &perms, &cbytes, &qnum, &lspid, &lrpid,
                   &uid, &gid, &cuid) == 10)
            out.push_back({'q', id, (uid_t)uid, (uid_t)cuid, 0, (uint64_t)cbytes});
    });
    lines(sem, [&](const std::string& l) {
        long long key;
        int id, perms;
        unsigned long nsems;
        unsigned uid, gid, cuid;
        if (sscanf(l.c_str(), "%lld %d %o %lu %u %u %u", &key, &id, &perms, &nsems, &uid, &gid, &cuid) == 7)
            out.push_back({'s', id, (uid_t)uid, (uid_t)cuid, 0, 0});
    });
    return out;
}

std::vector<pid_t> uid_pids(const std::string& proc, uid_t uid)
{
    std::vector<pid_t> out;
    DIR* d = opendir(proc.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d)) {
        char* end = nullptr;
        long n = strtol(e->d_name, &end, 10);
        if (n <= 0 || *end)
            continue;
        std::string s = read_small(proc + "/" + e->d_name + "/status");
        size_t at = s.find("\nUid:");
        if (at != std::string::npos && strtoul(s.c_str() + at + 5, nullptr, 10) == uid && !zombie(s))
            out.push_back((pid_t)n);
    }
    closedir(d);
    return out;
}

void uid_kill(const std::string& proc, uid_t uid)
{
    if (uid == 0 || geteuid() != 0)
        return;
    for (int round = 0; round < 5 && !uid_pids(proc, uid).empty(); round++) {
        pid_t p = fork();
        if (p == 0) {
            if (syscall(SYS_setresgid, uid, uid, uid) == 0 && syscall(SYS_setresuid, uid, uid, uid) == 0 &&
                getuid() == uid)
                ::kill(-1, SIGKILL);
            _exit(0);
        }
        if (p < 0)
            return;
        bool done = false;
        for (int i = 0; i < 200 && !done; i++) {
            int st = 0;
            pid_t r = waitpid(p, &st, WNOHANG | WUNTRACED);
            if (r == p && WIFSTOPPED(st))
                ::kill(p, SIGKILL);
            else if (r == p || (r < 0 && errno != EINTR))
                done = true;
            else
                usleep(5000);
        }
        if (!done) {
            ::kill(p, SIGKILL);
            while (waitpid(p, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }
}

std::vector<SvcIpcObj> uid_ipc(const std::string& sysvipc, uid_t uid)
{
    std::vector<SvcIpcObj> all =
        svc_ipc_parse(read_small(sysvipc + "/shm"), read_small(sysvipc + "/msg"), read_small(sysvipc + "/sem"));
    std::vector<SvcIpcObj> out;
    for (const SvcIpcObj& o : all)
        if (o.uid == uid || o.cuid == uid)
            out.push_back(o);
    return out;
}

void ipc_drop(const SvcIpcObj& o)
{
    if (o.kind == 'm')
        shmctl(o.id, IPC_RMID, nullptr);
    else if (o.kind == 'q')
        msgctl(o.id, IPC_RMID, nullptr);
    else
        semctl(o.id, 0, IPC_RMID);
}

}
