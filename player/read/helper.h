#pragma once
#include <cstddef>
#include <cstdint>

#include "../board/board.h"
#include "blob.h"
#include "read.h"

namespace fd {

constexpr const char* kReadName = "funeos-read";
constexpr const char* kReadRoleEnv = "FUNEOS_READ_ROLE";
constexpr const char* kReadParentEnv = "FUNEOS_READ_PARENT";
constexpr int kReadEntryExit = 115;
constexpr int kReadAskExit = 109;
constexpr size_t kReadBookKb = 1024;

static_assert((size_t)board::kReadHelperKb > kReadBookKb, "the open helper arena holds its book arena");
static_assert(((size_t)board::kReadRunsKb << 10) >= kOpenBlobMax, "the open memfd holds the open blob");

constexpr size_t kReadWorkKb = (size_t)board::kReadHelperKb - kReadBookKb;

[[noreturn]] void read_helper_main();
#ifndef FD_ALSA
[[noreturn]] void read_helper_host();
#endif

ReadStatus read_open(ReadJob& j, BlobOut& out);
ReadStatus read_item(ReadJob& j, uint32_t spine, BlobOut& out);

}
