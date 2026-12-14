#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <sys/types.h>

#include "builtin.h"
#include "bundle.h"
#include "floor.h"

namespace fd {

struct SvcImage {
    uint8_t board = 0;
    uint32_t seq = 0;
    bool dev = false;
    uid_t owner = 0;
};

struct SvcClaim {
    std::string id;
    uint32_t version = 0;
    uint64_t size = 0;
    bool has_sha = false, dev_card = false;
    uint8_t sha[sig::kShaLen] = {};
};

enum class SvcStep : uint8_t { Payload, Sig, Icon, Order, Prev, Current, Floor, Old, Tomb, Purge };

struct SvcRoom {
    uint64_t free = UINT64_MAX, floor = 0, need = 0;
};

bool svc_elf_static(int fd, uint64_t size, uint64_t base = 0);

enum class SvcStage : uint8_t { Link };
enum class SvcStageErr : uint8_t { Ok, NoCard, Size, CardFull, Claim, Offset, Io, Busy, Queue, Off };
constexpr const char* kSvcAppsOff = "apps off";

constexpr uint64_t kSvcBundleMax = (uint64_t)kSvcHeaderMax + kSvcIconsMax + kSvcBinaryMax;

const char* svc_stage_error_name(SvcStageErr e);

class SvcStager {
public:
    SvcStager() = default;
    SvcStager(const SvcStager&) = delete;
    SvcStager& operator=(const SvcStager&) = delete;
    ~SvcStager() { close(); }

    SvcStageErr begin(const std::string& card_dir, SvcStage s, const SvcClaim& c, uint64_t card_free,
                      uint64_t card_floor, uint64_t& have);
    SvcStageErr write(uint64_t off, const uint8_t* p, size_t n);
    SvcStageErr end();
    void close();
    bool active() const { return fd_ >= 0; }
    uint64_t have() const { return have_; }
    const SvcClaim& claim() const { return claim_; }

    static std::string path(const std::string& card_dir, SvcStage s);
    static void drop(const std::string& card_dir, SvcStage s);

private:
    int fd_ = -1, dir_ = -1;
    uint64_t have_ = 0;
    SvcClaim claim_;
};

using SvcProgress = std::function<void(uint64_t done, uint64_t total)>;

class SvcInstalls {
public:
    SvcInstalls(const std::string& dir, const SvcImage& img) : dir_(dir), img_(img) { }
    std::map<std::pair<std::string, uint8_t>, uint32_t>
    floor_versions(const std::vector<std::pair<std::string, uint8_t>>& keys) const;

    void set_image_version(std::function<uint32_t(const std::string&)> f) { image_version_ = std::move(f); }
    SvcSig check(int src, const SvcClaim& claim, SvcHeader& out, SvcRoom* room = nullptr,
                 SvcManifestError* why = nullptr);
    SvcSig apply(int src, const SvcClaim& claim, SvcHeader& out, SvcRoom* room = nullptr, bool hold = false,
                 SvcManifestError* why = nullptr, const SvcProgress& progress = nullptr);
    SvcSig peek(int src, SvcHeader& out, SvcManifestError* why = nullptr);
    SvcSig header(const std::string& id, SvcHeader& out, SvcManifestError* why = nullptr);
    SvcSig open(const std::string& id, int& fd, SvcHeader& out);
    bool open(const std::string& id, int& fd, SvcManifest& m, std::string& why);
    SvcSig remove(const std::string& id);
    std::vector<std::string> installed() const;
    void clean(const std::function<bool()>& cancel = nullptr);
    std::string current(const std::string& id, bool* bad = nullptr) const;
    std::string previous(const std::string& id) const;
    uint32_t order(const std::string& id) const;
    bool icon(const std::string& id, std::string& png) const;
    bool release(const std::string& id);
    bool promote_previous(const std::string& id);
    bool previous_ok(const std::string& id);
    uint32_t epoch() const { return epoch_.load(); }
    const SvcImage& image() const { return img_; }
    std::string apps_dir() const { return dir_ + "/apps"; }

private:
    friend struct SvcSigTest;

    int apps(bool make) const;
    int id_dir(const std::string& id, bool make) const;
    bool purge(int at, const std::string& name);
    SvcSig check_pair(int dfd, const std::string& name, int* fd, SvcHeader& out,
                      const std::function<bool()>* cancel = nullptr, bool floor = true);
    SvcSig head(int src, uint64_t size, SvcHeader& h, std::vector<uint8_t>& raw) const;
    bool stop(SvcStep s) const { return cut_ && cut_(s); }
    bool floor_load(SvcFloor& f) const;
    bool unset(const std::string& id) const;
    SvcSig floor_check(const std::string& id, uint8_t major, uint32_t version, bool present) const;
    bool raise(const sig::SvcStatement& st);
    bool set_current(int dfd, const std::string& name);
    uint32_t next_order();

    std::string dir_;
    SvcImage img_;
    std::function<bool(SvcStep)> cut_;
    std::function<uint32_t(const std::string&)> image_version_;
    std::vector<SvcMinimum> minimum_ = svc_compiled_minimum();
    std::atomic<uint32_t> epoch_{0};
    std::atomic<bool> cleaned_{false};
    std::recursive_mutex mu_;
    mutable std::mutex unset_mu_;
    std::set<std::string> unset_;
};

class SvcAppVerifier : public SvcVerifier {
public:
    SvcAppVerifier(SvcBuiltin& b, SvcInstalls& i) : b_(b), i_(i) { }

    bool open(const std::string& id, SvcVerified& out, std::string& why) override;
    void clean() override;
    std::vector<SvcListed> list() override;
    uint32_t gen() const override { return b_.gen(); }
    SvcInstalls& installs() { return i_; }

private:
    SvcBuiltin& b_;
    SvcInstalls& i_;
};

}
