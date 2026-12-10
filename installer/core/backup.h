#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "adb.h"
#include "clock.h"
#include "gpt.h"
#include "log.h"
#include "slots.h"
#include "stock.h"

namespace fd::inst {

constexpr const char* kSdcard = "/sdcard";
constexpr uint64_t kPartChunk = 64ull << 20, kDumpIdleMs = 120000, kFileMax = 1ull << 40;

std::string safe_name(const std::string& name);
size_t utf8_at(const std::string& s, size_t i, uint32_t& cp);

class LocalNames {
public:
    std::string local(const std::string& rel);

private:
    std::map<std::string, std::map<std::string, std::string>> given_;
    std::map<std::string, std::set<std::string>> taken_;
};

struct DeviceFile {
    std::string path;
    uint64_t size = 0;
};

bool walk_tree(Adb& a, const std::string& root, std::vector<DeviceFile>& out, std::string& why, bool& full,
               const Stop& stop);
uint64_t total_bytes(const std::vector<DeviceFile>& files);

struct BackupIo {
    Adb& adb;
    Clock& clock;
    Log& log;
    std::string folder;
    std::function<bool()> stop;
    std::function<void(uint64_t done, uint64_t total)> progress;
};

struct InternalResult {
    bool ok = false, stopped = false;
    uint64_t files = 0, bytes = 0;
    std::string manifest_sha, why;
    std::vector<std::string> unverified;
};

InternalResult backup_internal(BackupIo& io, const std::vector<DeviceFile>& files);

struct PartItem {
    std::string item, name;
    bool disk = false;
    uint64_t offset = 0, bytes = 0;
};

enum class PartSet { All, Small, None };

std::vector<PartItem> part_items(const GptTable& t, uint64_t disk_sectors, uint64_t boot0, uint64_t boot1,
                                 const Orientation& o, PartSet set, bool with_gpt,
                                 std::vector<std::string>* missing = nullptr);
uint64_t part_estimate(const StockModel& m, PartSet set);

struct PartsInfo {
    std::string disk_guid, model, serial, orientation, tool, date;
    uint64_t disk_sectors = 0;
};

enum class PartsEnd { Done, Skipped, Stopped, Failed };

struct PartsResult {
    PartsEnd end = PartsEnd::Failed;
    std::string manifest_sha, why;
    bool chunk = false;
};

PartsResult backup_parts(BackupIo& io, const std::vector<PartItem>& items, const PartsInfo& info,
                         const std::function<bool()>& skipped);
std::string sha256_file(const std::string& path);

}
