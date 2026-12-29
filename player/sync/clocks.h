#pragma once
#include <cstdint>

namespace fd {

struct SyncTime {
    int64_t wall = -1;
    uint64_t highest = 0;
};

enum class SyncClash : uint8_t { None, Apart, Mine, Theirs };

bool sync_time_ok(const SyncTime& t);
bool sync_time_ahead(const SyncTime& t);
SyncClash sync_clash(const SyncTime& mine, const SyncTime& theirs);
uint64_t sync_stamp_limit(const SyncTime& mine, const SyncTime& theirs);

}
