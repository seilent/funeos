#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fd {

constexpr int kFatClean = 0, kFatBlocking = 2, kFatNotChecked = 3, kFatIo = 4, kFatProbeCheck = 5, kFatReport = 6,
              kFatRepaired = 7, kFatMismatch = 8, kFatUnfinished = 9;
constexpr uint32_t kFatFixClusters = 8192, kFatFixHeads = 8, kFatFixFew = 128, kFatFixSectors = 128, kFatPendLines = 4;
constexpr uint32_t kFatUnitClusters = 32u << 20;
static_assert(kFatFixHeads <= kFatFixFew && kFatFixFew <= kFatFixClusters, "head caps are ordered");
constexpr size_t kFatLogRotate = 256 << 10, kFatLogCap = 2 << 20, kFatRunMost = 768 << 10, kFatLogLine = 16 << 10;
constexpr size_t kFatRecordLines = 16;
constexpr uint32_t kFatWindow = 32, kFatWindows = 4, kFatDirWindows = 8;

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

class FatProgress {
public:
    explicit FatProgress(std::string path = "");
    std::function<int64_t()> clock;
    std::function<void(const std::string&)> sink;
    void need(uint32_t phases);
    void begin(const char* phase, uint64_t total);
    void at(uint64_t done);
    void end(uint64_t done);

private:
    void put();
    std::string path_;
    const char* phase_ = "";
    uint32_t k_ = 0, n_ = 0;
    uint64_t done_ = 0, total_ = 0;
    int64_t last_ = 0;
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
    size_t fat_bytes() const { return (size_t)(((uint64_t)max_cluster * (uint64_t)bits + 7) / 8); }
    size_t need() const;
    size_t repair_need() const;
};

inline uint32_t fat_entry(const uint8_t* p, uint32_t c, int bits)
{
    uint32_t v = (uint32_t)(p[0] | p[1] << 8);
    if (bits == 32)
        return v | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return bits == 16 ? v : c & 1 ? v >> 4 : v & 0xFFFu;
}

int fat_geom(const uint8_t* sector, uint64_t size, FatGeom* g, std::string* why);
bool fat_over_cap(const FatGeom& g);
size_t fat_check_need(const FatGeom& g);
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kFatRlimits = false;
#else
constexpr bool kFatRlimits = true;
#endif
int fat_limits(size_t need, uint64_t* as, uint64_t* data);
int fat_limit(size_t need);

struct FatCheck {
    int exit = kFatClean;
    std::string why;
    FatGeom g;
    bool dirty_state = false, dirty_fat1 = false;
    uint32_t free = 0, bad = 0, fat2_sectors = 0;
    bool fsinfo_sig = false, fsinfo_free = false, fsinfo_next = false, backup_boot = false, backup_fsinfo = false;
    uint32_t revisit = 0, into_free = 0, through_bad = 0, short_chain = 0, start_range = 0, start0_size = 0;
    uint32_t range_reached = 0, depth = 0, art_drop = 0, art_cut = 0, erased = 0, erased_art = 0;
    bool bad_bpb = false, media_both = false, media_fat1 = false, partial = false;
    uint32_t lost = 0, lost_chains = 0, range_lost = 0, long_chain = 0, long_svc = 0, long_art = 0, size0_start = 0;
    uint32_t cut_short = 0, cut_free = 0, twin_temp = 0, twin_dead = 0, dead_ours = 0, dead_user = 0;
    uint32_t range[64] = {};
    uint32_t range_n = 0;
    uint64_t walk_bytes = 0, walk_reads = 0, budget = 0, files = 0, dirs = 0;
    int64_t ms_f = 0, ms_d = 0, ms_l = 0, ms_w = 0;
    size_t heap_peak = 0;
    bool has_crc = false;
    uint32_t fat_crc = 0;
    uint32_t fix_lost = 0, fix_mirror = 0, fix_long = 0, fix_drop = 0, fix_cut = 0;
    uint32_t fix_trim = 0, fix_twin = 0, fix_revive = 0, fix_dead = 0;
    uint32_t redo = 0, restored = 0, writes = 0, guard = 0;
    bool fix_dirty_state = false, fix_dirty_fat1 = false, fix_fsinfo_free = false, fix_fsinfo_next = false;
    std::string redo_drop, fp, vol;
    std::vector<std::string> named;
    bool dirty() const { return dirty_state || dirty_fat1; }
    bool blocking() const;
    bool report() const;
};

FatCheck fat_check(FatReader& r, uint64_t size, FatAlloc& a, FatProgress* p = nullptr, int64_t bound_ms = 0);
std::string fat_results(const FatCheck& c);
bool fat_repairable(const std::string& results, bool* few = nullptr);
std::string fat_rerun_state(int cls, bool dirty, const std::string& crc);

struct FatWriter {
    virtual ~FatWriter() = default;
    virtual int write(uint64_t off, const void* buf, size_t n) = 0;
    virtual int read_direct(uint64_t off, void* buf, size_t n) = 0;
};

struct FatFdWriter : FatWriter {
    FatFdWriter(int fd, bool direct);
    ~FatFdWriter() override;
    int write(uint64_t off, const void* buf, size_t n) override;
    int read_direct(uint64_t off, void* buf, size_t n) override;
    int fd;
    bool direct;
    uint8_t* bounce = nullptr;
};

struct FatStore {
    virtual ~FatStore() = default;
    virtual int get(const std::string& path, std::string* out) = 0;
    virtual int read(const std::string& path, char* buf, size_t cap, size_t* n) = 0;
    virtual long long size(const std::string& path) = 0;
    virtual bool put(const std::string& path, const std::string& data) = 0;
    virtual bool append(const std::string& path, const std::string& data, bool sync) = 0;
    virtual bool remove(const std::string& path) = 0;
    virtual bool rename(const std::string& from, const std::string& to) = 0;
    virtual std::vector<std::string> list(const std::string& dir) = 0;
};

struct FatFileStore : FatStore {
    int get(const std::string& path, std::string* out) override;
    int read(const std::string& path, char* buf, size_t cap, size_t* n) override;
    long long size(const std::string& path) override;
    bool put(const std::string& path, const std::string& data) override;
    bool append(const std::string& path, const std::string& data, bool sync) override;
    bool remove(const std::string& path) override;
    bool rename(const std::string& from, const std::string& to) override;
    std::vector<std::string> list(const std::string& dir) override;
};

struct FatEdit {
    uint64_t off;
    uint32_t start, size;
};

struct FatGuard {
    FatGeom g;
    std::vector<uint32_t> entries, ends;
    std::vector<std::pair<uint32_t, uint32_t>> olds;
    std::vector<uint64_t> dels;
    std::vector<FatEdit> edits;
    std::vector<std::pair<uint64_t, uint64_t>> windows;
    bool entry1 = false;
    uint32_t fires = 0;
    bool change(uint64_t sector, const uint8_t* before, const uint8_t* after);
    bool restore(uint64_t sector, const uint8_t* data, uint32_t logged, const uint8_t* other);
};

struct FatRepairOpts {
    uint32_t serial = 0, total = 0;
    uint64_t start = 0, run = 0, bound = 0;
    std::string log, pend, side;
    FatProgress* progress = nullptr;
};

FatCheck fat_repair(FatReader& r, FatWriter& w, FatStore& s, uint64_t size, FatAlloc& a, const FatRepairOpts& o);
size_t fat_repair_bound(uint64_t size);

struct FatVolume {
    uint32_t serial = 0, total = 0, bps = 0, scale = 1, fix_scale = 1;
    bool dirty = false, has_serial = false;
    uint64_t sectors = 0;
    std::string fp, fs, label, hash;
};

int fat_volume(FatReader& r, uint64_t size, FatVolume* v);
int fat_backup_volume(FatReader& r, uint64_t size, FatVolume* v);
void fat_ident(const uint8_t* sector0, FatVolume* v);
std::string fat_fs(const uint8_t* sector0);

struct FatRecord {
    std::string cls, veto, veto_crc, rerun, cap_rerun, closed;
    bool fix = false, torn = false;
    int fixfail = 0;
};

FatRecord fat_record(const std::string& rest);
std::string fat_record_text(const FatRecord& r);
std::string fat_reopen(const std::string& record);
int fat_probe(const FatVolume& v, const std::string& record, const std::string& pend = "");
bool fat_pend_has(const std::string& pend, const FatVolume& v);
std::string fat_pend_drop(const std::string& pend, const FatVolume& v, std::vector<uint64_t>* runs);
std::string fat_pend_add(const std::string& pend, const FatVolume& v);
std::vector<std::pair<uint64_t, uint64_t>> fat_pend_runs(const std::string& pend, const std::string& vol, bool own);
bool fat_pend_keeps(const std::string& was, const std::string& now, const std::string& vol);
bool fat_log_whole(const std::string& text, const std::function<bool(uint64_t)>& run);
int fat_log_part(std::string_view text, uint64_t run, uint64_t off,
                 const std::function<void(const std::string&)>& line);
std::string fat_log_run(const std::string& text, uint64_t run);

struct FatFmtLine {
    std::string cid, serial, hash, seen, start;
};

enum class FatFmtGate { None, Dropped, DropFailed, Held, Unread };

std::string fat_fmt_hash(const uint8_t* sector0);
std::vector<FatFmtLine> fat_fmt_lines(const std::string& text);
bool fat_fmt_read(const std::string& path, std::vector<FatFmtLine>* lines, int* err);
int fat_fmt_put(const std::string& path, const std::vector<FatFmtLine>& lines);
bool fat_fmt_capped(const std::vector<FatFmtLine>& lines, const std::string& cid, std::string* held);
int64_t fat_fmt_start(const std::vector<FatFmtLine>& lines, const std::string& cid);
FatFmtGate fat_fmt_gate(const std::string& path, const std::string& cid, const std::string& hash, FatFmtLine* line,
                        int* err);
std::string fat_vol(uint32_t serial, uint32_t total);
std::string fat_key(const FatVolume& v);
std::string fat_line(const std::string& record, const FatVolume& v);
std::string fat_put(const std::string& record, const FatVolume& v, const std::string& rest);
std::string fat_fingerprint(const uint8_t* sector0, const uint8_t* fsinfo);

}
