#pragma once
#include <cstddef>
#include <cstdint>
#include <sys/types.h>

#include "../board/board.h"
#include "../lib/art.h"
#include "blob.h"
#include "read.h"

namespace fd {

constexpr const char* kReadName = "funeos-read";
constexpr const char* kReadRoleEnv = "FUNEOS_READ_ROLE";
constexpr const char* kReadParentEnv = "FUNEOS_READ_PARENT";
constexpr int kReadEntryExit = 115;
constexpr int kReadAskExit = 109;
constexpr size_t kReadBookKb = 1024;
constexpr size_t kReadShelfBookKb = 400;

static_assert((size_t)board::kReadHelperKb > kReadBookKb, "the open helper arena holds its book arena");
static_assert(((size_t)board::kReadRunsKb << 10) >= kOpenBlobMax, "the open memfd holds the open blob");

static_assert(board::kReadOpenId != board::kReadShelfId, "each helper role has its own id");

constexpr uid_t read_id(ReadRole r)
{
    return (uid_t)(r == ReadRole::Open ? board::kReadOpenId : board::kReadShelfId);
}
constexpr size_t read_book_bytes(ReadRole r) { return (r == ReadRole::Open ? kReadBookKb : kReadShelfBookKb) << 10; }
constexpr size_t read_work_bytes(ReadRole r)
{
    return r == ReadRole::Open ? ((size_t)board::kReadHelperKb - kReadBookKb) << 10 : kArtArena;
}
constexpr size_t read_heap_bytes(ReadRole r) { return r == ReadRole::Shelf ? (size_t)kThumbMax * kThumbMax * 4 : 0; }
constexpr size_t read_payload_bytes(ReadRole r) { return r == ReadRole::Open ? kRunsMax : kShelfRecordMax; }

[[noreturn]] void read_helper_main();
#ifndef FD_ALSA
[[noreturn]] void read_helper_host();
#endif

ReadStatus read_open(ReadJob& j, BlobOut& out);
ReadStatus read_item(ReadJob& j, uint32_t spine, BlobOut& out);
ReadStatus read_image(ReadJob& j, uint32_t entry, BlobOut& out);
ReadStatus read_meta(ReadJob& j, ReadMeta& m);
ReadStatus read_cover(ReadJob& j, ReadCover& c);

}
