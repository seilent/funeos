#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <sys/types.h>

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

enum class SvcStep : uint8_t { Bin, Sig, Dir, Floor, Current, Old };

bool svc_elf_static(int fd, uint64_t size, uint64_t base = 0);

class SvcInstalls {
public:
    SvcInstalls(const std::string& dir, const SvcImage& img) : dir_(dir), img_(img) { }

    SvcSig apply(int staged, const SvcClaim& claim, SvcHeader& out);
    SvcSig open(const std::string& id, int& fd, SvcHeader& out);
    bool open(const std::string& id, int& fd, SvcManifest& m, std::string& why);
    void clean();
    std::string current(const std::string& id) const;

private:
    friend struct SvcSigTest;

    int id_dir(const std::string& id, bool make) const;
    SvcSig check_pair(int dfd, const std::string& name, int* fd, SvcHeader& out);
    bool stop(SvcStep s) const { return cut_ && cut_(s); }
    bool floor(SvcFloor& f) const;

    std::string dir_;
    SvcImage img_;
    std::function<bool(SvcStep)> cut_;
    std::vector<SvcMinimum> minimum_ = svc_compiled_minimum();
};

}
