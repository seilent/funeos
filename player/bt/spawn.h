#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

namespace fd {

constexpr int64_t kSpawnNoBound = -1;

pid_t spawn(const std::vector<std::string>& argv, int out_fd = -1, int keep_fd = -1, int nice = 0, bool oom = false);
int spawn_wait(const std::vector<std::string>& argv, std::string* out = nullptr);
int spawn_for(const std::vector<std::string>& argv, int64_t bound_ms, const std::atomic<bool>* cancel, std::string& out,
              bool& cut, int* sig = nullptr, int64_t term_ms = 0);

}
