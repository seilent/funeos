#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <vector>

#include "manifest.h"

namespace fd {

struct SvcVerified {
    int fd = -1;
    SvcManifest manifest;
    bool package = false;
};

struct SvcListed {
    std::string id, why;
    SvcManifest manifest;
    SvcManifestError fit = SvcManifestError::None;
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

bool svc_remove_tree(int at, const char* name,
                     const std::function<dev_t(const struct stat&, const char*)>& device = nullptr);

class SvcBrokerOps {
public:
    virtual ~SvcBrokerOps() {}
    virtual int openat(int at, const char* name, int flags, mode_t mode);
    virtual int mkdirat(int at, const char* name, mode_t mode);
    virtual int unlinkat(int at, const char* name, int flags);
    virtual int fstatat(int at, const char* name, struct stat* st, int flags);
    virtual int fstatfs(int fd, struct statfs* st);
    virtual int ftruncate(int fd, off_t size);
    virtual int fsync(int fd);
    virtual int close(int fd);
    virtual int64_t now_ms();
};

SvcBrokerOps& svc_broker_ops();

constexpr int kSvcHeldEntries = 8;
constexpr uint64_t kSvcHeldClusters = 8192;
constexpr int kSvcTreeEntries = 256;
constexpr int64_t kSvcTreeMs = 250;

struct SvcTreeStep {
    bool done = false, ok = true;
    int removed = 0, cuts = 0;
};

int svc_unlink_held(SvcBrokerOps& o, int at, const std::string& name, bool cut);
SvcTreeStep svc_remove_step(SvcBrokerOps& o, int at, const std::string& name, bool cut, int entries = kSvcTreeEntries,
                            int64_t ms = kSvcTreeMs);

class SvcBuiltin : public SvcVerifier {
public:
    explicit SvcBuiltin(const SvcImageDirs& d) : d_(d) { }

    bool open(const std::string& id, SvcVerified& out, std::string& why) override;
    void clean() override;
    std::vector<SvcListed> list() override;

private:
    int root(const std::string& path, mode_t deny) const;
    bool check(const std::string& id, int* fd, SvcListed& out) const;

    SvcImageDirs d_;
};

}
