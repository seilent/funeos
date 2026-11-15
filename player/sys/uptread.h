#pragma once
#include <atomic>

namespace fd {

enum class UptCheck { Ok, Missing, Bad, Cancelled, Other };

UptCheck check_v1(int fd, const std::atomic<bool>* cancel);

}
