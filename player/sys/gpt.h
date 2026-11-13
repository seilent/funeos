#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

constexpr uint32_t kSector = 512, kGptParts = 128, kGptEntrySize = 128, kGptEntrySectors = 32, kGptCopySectors = 33;
constexpr uint64_t kGptAlign = 2048, kRecordSectors = 134, kRecordGapMin = 256;
constexpr int kStockParts = 28;
constexpr const char* kFuneosPart = "funeos";
extern const uint8_t kLinuxDataType[16];

struct StockPart {
    const char* model;
    const char* name;
    uint64_t start, size;
};

class BlockDev {
public:
    virtual ~BlockDev() = default;
    virtual uint64_t sectors() const = 0;
    virtual bool read(uint64_t lba, void* buf, uint32_t n) = 0;
    virtual bool write(uint64_t lba, const void* buf, uint32_t n) = 0;
    virtual bool flush() = 0;
    virtual bool ext_csd(uint8_t* out) = 0;
};

using Sectors = std::vector<uint8_t>;

enum class GptShape : uint8_t { Invalid, Old, New };

struct GptPart {
    uint8_t type[16] = {}, guid[16] = {};
    uint64_t first = 0, last = 0, attrs = 0;
    std::string name;
};

struct GptCopy {
    Sectors raw;
    bool primary = true, valid = false;
    GptShape shape = GptShape::Invalid;
    std::string why;
    uint64_t my_lba = 0, alternate = 0, first_usable = 0, last_usable = 0, entries_lba = 0;
    std::vector<GptPart> parts;
    const uint8_t* header() const { return raw.data() + (primary ? 0 : kGptEntrySectors * kSector); }
    const uint8_t* entries() const { return raw.data() + (primary ? kSector : 0); }
};

struct Split {
    uint64_t userdata_last = 0, funeos_first = 0, funeos_last = 0;
    uint8_t guid[16] = {};
    bool operator==(const Split& o) const;
};

struct SizeChoice {
    uint64_t android = 0;
    Split split;
    bool initial = false;
};

enum class SetupState : uint32_t { None, SplitStarted, FormatPending, Done, RestoreStarted, Restored };

struct SetupRecord {
    bool valid = false, payload = false, install = false;
    int slot = -1;
    uint32_t seq = 0, payload_crc = 0;
    SetupState state = SetupState::None;
    Split split;
    Sectors orig_primary, orig_backup, new_primary, new_backup;
};

bool gpt_mbr_ok(const uint8_t* lba0);
const char* stock_name(int i);
const char* stock_model(const GptCopy& c);
GptCopy gpt_parse(Sectors raw, bool primary, uint64_t sectors);
GptCopy gpt_read(BlockDev& d, bool primary);
bool gpt_same(const GptCopy& a, const GptCopy& b);
Sectors gpt_mirror(const GptCopy& from, uint64_t sectors);
Split gpt_split_of(const GptCopy& c);
bool gpt_split(const GptCopy& old_primary, const Split& s, uint64_t sectors, Sectors& primary, Sectors& backup);
bool gpt_unsplit(const GptCopy& any_new, uint64_t sectors, Sectors& primary, Sectors& backup);
uint64_t record_lba(uint64_t sectors);
std::vector<SizeChoice> gpt_sizes(const GptCopy& old_copy, uint64_t sectors);
std::vector<SizeChoice> split_sizes(uint64_t userdata_first, uint64_t sectors);
const char* setup_state_name(SetupState s);
SetupRecord record_read(BlockDev& d);
bool record_write(BlockDev& d, SetupRecord& r, bool payload);
bool put_sectors(BlockDev& d, uint64_t lba, const uint8_t* buf, uint32_t n);
bool reliable_writes(const uint8_t* ext_csd);

}
