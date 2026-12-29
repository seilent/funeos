#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace fd {

constexpr size_t kMiscSector = 512, kBcbCommandSize = 32, kRecordAt = 64, kRecordSize = 448;
constexpr size_t kRecSlots = 4, kRecName = 16, kRecFile = 64, kRecReserved = 52;
constexpr uint8_t kRecVersion = 1;
constexpr uint8_t kRecMagic[8] = {'F', 'N', 'U', 'P', 'D', '1', 0, 0};
constexpr const char *kBcbRecovery = "boot-recovery", *kBcbBootloader = "bootonce-bootloader";
constexpr std::array<const char*, 4> kA105RecNames{"system", "dtbo", "vbmeta", "boot"};

enum class RecKind : uint8_t { Update = 1, Reflash = 2, Install = 3 };
enum class RecState : uint8_t { Armed = 1, Writing = 2 };
constexpr uint8_t kRecData = 1, kRecCard = 2, kRecOlder = 4, kRecHoldDone = 1, kRecWriterHeld = 2, kRecWriterTry = 4;

namespace recat {
constexpr size_t kVersion = 8, kKind = 9, kState = 10, kStage = 11, kCount = 12, kTarget = 13, kSource = 14,
                 kEntries = 15, kFileSize = 16, kFileSha = 24, kSeq = 56, kFloor = 64, kBootBefore = 72,
                 kEntry = 104, kEntrySize = 56, kEntryBytes = 16, kEntrySha = 24, kFile = 328, kReserved = 392,
                 kCrc = 444;
static_assert(kEntry + kRecSlots * kEntrySize == kFile && kFile + kRecFile == kReserved &&
                  kReserved + kRecReserved == kCrc && kCrc + 4 == kRecordSize && kRecordAt + kRecordSize == kMiscSector,
              "the record's fields fill its sector");
}

}
