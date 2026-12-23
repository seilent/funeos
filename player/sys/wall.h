#pragma once
#include <cstdint>
#include <ctime>

namespace fd {

std::tm wall_tm(int64_t s);
int64_t wall_secs(std::tm t);
int days_in(int year, int mon);

}
