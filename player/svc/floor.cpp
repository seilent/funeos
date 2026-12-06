#include "floor.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "../core/ifaces.h"
#include "../lib/util.h"

namespace fd {

namespace {

#include "svcmin.inc"

constexpr size_t kFloorMagicLen = 8;

}

std::vector<SvcMinimum> svc_compiled_minimum()
{
    std::vector<SvcMinimum> v;
    for (const auto& m : kSvcMinimum)
        v.push_back(SvcMinimum{m.first, m.second});
    return v;
}

int svc_read_owned(const std::string& path, uid_t owner, size_t cap, std::vector<uint8_t>& out)
{
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == owner && (st.st_mode & 07777) == 0600 &&
              st.st_nlink == 1 && st.st_size >= 0 && (uint64_t)st.st_size <= cap;
    if (ok) {
        out.resize((size_t)st.st_size);
        size_t got = 0;
        while (ok && got < out.size()) {
            ssize_t r = pread(fd, out.data() + got, out.size() - got, (off_t)got);
            if (r < 0 && errno == EINTR)
                continue;
            ok = r > 0;
            if (ok)
                got += (size_t)r;
        }
    }
    close(fd);
    if (!ok)
        out.clear();
    return ok ? 1 : -1;
}

bool SvcFloor::load(const std::string& path, uid_t owner)
{
    path_ = path;
    owner_ = owner;
    entries_.clear();
    std::vector<uint8_t> b;
    int r = svc_read_owned(path, owner, kFloorMagicLen + 2 + kSvcFloorMax * 30, b);
    missing_ = r == 0;
    ok_ = r == 0 || (r > 0 && parse(b.data(), b.size()));
    if (!ok_)
        entries_.clear();
    return ok_;
}

bool SvcFloor::parse(const uint8_t* p, size_t n)
{
    entries_.clear();
    ok_ = false;
    if (n < kFloorMagicLen + 2 || memcmp(p, kFloorMagic, kFloorMagicLen) != 0)
        return false;
    size_t at = kFloorMagicLen, count = (size_t)p[at] | (size_t)p[at + 1] << 8;
    at += 2;
    if (count > kSvcFloorMax)
        return false;
    std::vector<SvcFloorEntry> v;
    for (size_t i = 0; i < count; i++) {
        if (at >= n)
            return false;
        size_t len = p[at++];
        if (len == 0 || len > sig::kSvcIdMax || n - at < len + 1 + 4 + sig::kIdLen)
            return false;
        SvcFloorEntry e;
        e.id.assign((const char*)p + at, len);
        at += len;
        e.major = p[at++];
        e.version = (uint32_t)p[at] | (uint32_t)p[at + 1] << 8 | (uint32_t)p[at + 2] << 16 | (uint32_t)p[at + 3] << 24;
        at += 4;
        memcpy(e.key, p + at, sig::kIdLen);
        at += sig::kIdLen;
        if (!svc_id_ok(e.id) || e.version == 0)
            return false;
        for (const SvcFloorEntry& o : v)
            if (o.id == e.id && o.major == e.major)
                return false;
        v.push_back(e);
    }
    if (at != n)
        return false;
    entries_ = std::move(v);
    ok_ = true;
    return true;
}

std::string SvcFloor::bytes() const
{
    std::string b(kFloorMagic, kFloorMagicLen);
    b += (char)(entries_.size() & 0xff);
    b += (char)(entries_.size() >> 8);
    for (const SvcFloorEntry& e : entries_) {
        b += (char)e.id.size();
        b += e.id;
        b += (char)e.major;
        for (int i = 0; i < 4; i++)
            b += (char)(e.version >> (8 * i));
        b.append((const char*)e.key, sig::kIdLen);
    }
    return b;
}

const SvcFloorEntry* SvcFloor::find(const std::string& id, uint8_t major) const
{
    for (const SvcFloorEntry& e : entries_)
        if (e.id == id && e.major == major && sig::known(sig::Purpose::Svc, e.key))
            return &e;
    return nullptr;
}

SvcSig SvcFloor::check(const std::string& id, uint8_t major, uint32_t version) const
{
    if (!ok_)
        return SvcSig::Io;
    for (const SvcMinimum& m : minimum_)
        if (m.id == id && version < m.version)
            return SvcSig::Minimum;
    const SvcFloorEntry* e = find(id, major);
    return e && version < e->version ? SvcSig::Floor : SvcSig::Ok;
}

bool SvcFloor::raise(const sig::SvcStatement& st)
{
    if (!ok_ || path_.empty() || check(st.app, st.major, st.version) != SvcSig::Ok)
        return false;
    std::vector<SvcFloorEntry> old = entries_;
    SvcFloorEntry* e = nullptr;
    for (SvcFloorEntry& x : entries_)
        if (x.id == st.app && x.major == st.major)
            e = &x;
    if (!e) {
        if (entries_.size() >= kSvcFloorMax)
            return false;
        entries_.push_back(SvcFloorEntry{});
        e = &entries_.back();
        e->id = st.app;
        e->major = st.major;
    }
    if (e->version == st.version && memcmp(e->key, st.id, sig::kIdLen) == 0)
        return true;
    e->version = st.version;
    memcpy(e->key, st.id, sig::kIdLen);
    std::string b = bytes();
    if (write_atomic(path_, b.data(), b.size(), "", 0600))
        return true;
    std::vector<uint8_t> got;
    if (svc_read_owned(path_, owner_, b.size(), got) <= 0 || std::string(got.begin(), got.end()) != b) {
        entries_ = std::move(old);
        return false;
    }
    if (!fsync_dir(dir_of(path_)))
        fprintf(stderr, "funeos: svc: %s written, its dir not synced\n", path_.c_str());
    return true;
}

}
