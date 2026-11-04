#pragma once
#include <string>
#include <sys/types.h>

namespace fd::con {

pid_t start_run(const std::string& shell, const std::string& cmd, int& out, int& err);
pid_t spawn_bg(const std::string& shell, const std::string& cmd, int logfd);
void stop_group(pid_t pgid, int sig, bool reaped);
int reap(pid_t pid, int& code, int& sig);

}
