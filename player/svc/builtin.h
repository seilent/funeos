#pragma once
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

#include "manifest.h"

namespace fd {

struct SvcVerified {
    int fd = -1;
    SvcManifest manifest;
};

struct SvcListed {
    std::string id, why;
    SvcManifest manifest;
    bool dev = false;
};

class SvcVerifier {
public:
    virtual ~SvcVerifier() {}
    virtual bool open(const std::string& id, SvcVerified& out, std::string& why) = 0;
    virtual void clean() {}
    virtual std::vector<SvcListed> list() { return {}; }
};

struct SvcImageDirs {
    std::string image = "/usr/libexec/funeos-svc", dev, data;
    uint8_t board = 0;
    uint32_t image_seq = 0;
    bool test_image = false;
    uid_t owner = 0;
};

bool svc_remove_tree(int at, const char* name);

class SvcBuiltin : public SvcVerifier {
public:
    explicit SvcBuiltin(const SvcImageDirs& d) : d_(d) { }

    bool open(const std::string& id, SvcVerified& out, std::string& why) override;
    void clean() override;
    std::vector<SvcListed> list() override;
    bool start_enabled() const { return d_.test_image; }

private:
    int root(const std::string& path, mode_t deny) const;
    bool check(const std::string& id, int* fd, SvcListed& out) const;

    SvcImageDirs d_;
};

}
