#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace fd {

constexpr int kFatClean = 0, kFatBlocking = 2, kFatNotChecked = 3, kFatIo = 4, kFatProbeCheck = 5, kFatReport = 6,
              kFatMismatch = 8;
constexpr uint32_t kFatClusterCap = 12u << 20;
constexpr size_t kFatRecordLines = 16;

struct FatReader {
    virtual ~FatReader() = default;
    virtual int read(uint64_t off, void* buf, size_t n) = 0;
    virtual void done(uint64_t off, uint64_t n)
    {
        (void)off;
        (void)n;
    }
};

struct FatFdReader : FatReader {
    explicit FatFdReader(int fd) : fd(fd) {}
    int read(uint64_t off, void* buf, size_t n) override;
    void done(uint64_t off, uint64_t n) override;
    int fd;
};

struct FatAlloc {
    virtual ~FatAlloc() = default;
    virtual void* get(size_t n);
    virtual void put(void* p, size_t n);
    size_t now = 0, peak = 0, limit = SIZE_MAX;
};

struct FatGeom {
    int bits = 0;
    uint32_t spc = 0, reserved = 0, fats = 0, fat_len = 0, root_entries = 0, total = 0, root_cluster = 0;
    uint32_t fsinfo = 0, backup = 0, data_start = 0, max_cluster = 0, serial = 0;
    uint8_t media = 0, state = 0;
    uint16_t ext_flags = 0;
    uint64_t fat_off(uint32_t i) const { return ((uint64_t)reserved + (uint64_t)i * fat_len) * 512; }
    uint64_t root_off() const { return fat_off(fats); }
    uint64_t cluster_off(uint32_t c) const { return ((uint64_t)data_start + (uint64_t)(c - 2) * spc) * 512; }
    uint32_t csize() const { return spc * 512; }
    size_t need() const;
};

int fat_geom(const uint8_t* sector, uint64_t size, FatGeom* g, std::string* why);
#if defined(__SANITIZE_ADDRESS__)
constexpr bool kFatRlimits = false;
#else
constexpr bool kFatRlimits = true;
#endif
int fat_limit(size_t need);

struct FatCheck {
    int exit = kFatClean;
    std::string why;
    FatGeom g;
    bool dirty_state = false, dirty_fat1 = false;
    uint32_t free = 0, bad = 0, fat2_sectors = 0;
    bool fsinfo_sig = false, fsinfo_free = false, fsinfo_next = false, backup_boot = false, backup_fsinfo = false;
    uint32_t revisit = 0, into_free = 0, through_bad = 0, short_chain = 0, start_range = 0, start0_size = 0;
    uint32_t range_reached = 0, depth = 0;
    bool bad_bpb = false, media_both = false, media_fat1 = false;
    uint32_t lost = 0, lost_chains = 0, range_lost = 0, long_chain = 0, size0_start = 0;
    uint32_t range[64] = {};
    uint32_t range_n = 0;
    uint64_t walk_bytes = 0, walk_reads = 0, budget = 0, files = 0, dirs = 0;
    int64_t ms_f = 0, ms_d = 0, ms_l = 0;
    size_t heap_peak = 0;
    bool dirty() const { return dirty_state || dirty_fat1; }
    bool blocking() const;
    bool report() const;
};

FatCheck fat_check(FatReader& r, uint64_t size, FatAlloc& a);
std::string fat_results(const FatCheck& c);

struct FatVolume {
    uint32_t serial = 0, total = 0;
    bool dirty = false;
    std::string fp;
};

int fat_volume(FatReader& r, uint64_t size, FatVolume* v);
int fat_probe(const FatVolume& v, const std::string& record);
std::string fat_key(const FatVolume& v);
std::string fat_line(const std::string& record, const FatVolume& v);
std::string fat_put(const std::string& record, const FatVolume& v, const std::string& rest);
std::string fat_fingerprint(const uint8_t* sector0, const uint8_t* fsinfo);

}
