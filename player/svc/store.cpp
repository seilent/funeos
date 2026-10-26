#include "store.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/util.h"
#include "builtin.h"
#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

SvcFileReply fail(uint8_t code)
{
    SvcFileReply r;
    r.code = code;
    return r;
}

std::string tmp_of(const std::string& dir, const std::string& name) { return dir + "/." + name + ".tmp"; }

}

void svc_wipe(std::string& s)
{
    if (!s.empty())
        explicit_bzero(&s[0], s.size());
    s.clear();
}

void svc_wipe(std::vector<uint8_t>& v)
{
    if (!v.empty())
        explicit_bzero(v.data(), v.size());
    v.clear();
    v.shrink_to_fit();
}

namespace {

void wipe_fields(std::vector<LinkField>& f)
{
    for (LinkField& x : f) {
        svc_wipe(x.s);
        wipe_fields(x.rec);
    }
    f.clear();
}

}

void svc_wipe(LinkBody& b) { wipe_fields(b.fields); }

void svc_wipe(LinkWriter& w)
{
    std::vector<uint8_t>& v = const_cast<std::vector<uint8_t>&>(w.data());
    if (!v.empty())
        explicit_bzero(v.data(), v.size());
}

bool svc_store_name_ok(std::string_view n)
{
    if (n.empty() || n.size() > 32 || n.front() == '.' || n.front() == '-')
        return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    return true;
}

bool SvcStore::clean(const std::string& dir)
{
    int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0)
        return false;
    DIR* dp = fdopendir(d);
    if (!dp) {
        ::close(d);
        return false;
    }
    bool gone = false;
    while (dirent* e = readdir(dp)) {
        std::string n = e->d_name;
        if (n == "." || n == ".." || (n[0] != '.' && svc_store_name_ok(n)))
            continue;
        struct stat st;
        if (fstatat(dirfd(dp), n.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode) &&
            unlinkat(dirfd(dp), n.c_str(), 0) == 0)
            gone = true;
    }
    closedir(dp);
    if (gone)
        fsync_dir(dir);
    return true;
}

bool SvcStore::begin(const std::string& dir, uint64_t cap_bytes)
{
    end();
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        return false;
    int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0)
        return false;
    struct stat st;
    bool ok = fstat(d, &st) == 0 && st.st_uid == geteuid() && ((st.st_mode & 07777) == 0700 || fchmod(d, 0700) == 0);
    ::close(d);
    if (!ok || !clean(dir))
        return false;
    dir_ = dir;
    cap_ = cap_bytes;
    pend_.reserve((size_t)cap_bytes);
    return true;
}

void SvcStore::drop_pending()
{
    if (!pend_.empty())
        explicit_bzero(pend_.data(), pend_.size());
    pend_.clear();
}

void SvcStore::end()
{
    dir_.clear();
    pend_name_.clear();
    pend_.resize(pend_.capacity());
    if (!pend_.empty())
        explicit_bzero(pend_.data(), pend_.size());
    pend_.clear();
    pend_.shrink_to_fit();
}

uint64_t SvcStore::total(int* files) const
{
    uint64_t sum = 0;
    int n = 0;
    DIR* d = opendir(dir_.c_str());
    if (!d)
        return 0;
    while (dirent* e = readdir(d)) {
        struct stat st;
        if (!svc_store_name_ok(e->d_name) || fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(st.st_mode))
            continue;
        sum += (uint64_t)st.st_size;
        n++;
    }
    closedir(d);
    if (files)
        *files = n;
    return sum;
}

uint64_t SvcStore::size_of(const std::string& name) const
{
    struct stat st;
    if (lstat((dir_ + "/" + name).c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return UINT64_MAX;
    return (uint64_t)st.st_size;
}

SvcFileReply SvcStore::put(const LinkBody& b)
{
    if (!active())
        return fail(sp::err::refused);
    std::string name = b.str("name");
    const LinkField* data = b.get("data");
    uint64_t off = b.u("offset");
    if (!svc_store_name_ok(name)) {
        pend_name_.clear();
        drop_pending();
        return fail(sp::err::badValue);
    }
    if (off == 0) {
        pend_name_ = name;
        drop_pending();
    } else if (name != pend_name_ || off != pend_.size()) {
        pend_name_.clear();
        drop_pending();
        return fail(sp::err::badValue);
    }
    if (data && pend_.size() + data->s.size() > cap_) {
        pend_name_.clear();
        drop_pending();
        return fail(sp::err::tooBig);
    }
    if (data)
        pend_.insert(pend_.end(), data->s.begin(), data->s.end());
    int files = 0;
    uint64_t used = total(&files);
    bool fresh = size_of(name) == UINT64_MAX;
    if (used + pend_.size() > cap_ || (fresh && files >= (int)sp::storeFiles)) {
        pend_name_.clear();
        drop_pending();
        return fail(sp::err::tooBig);
    }
    if (!b.u("last"))
        return SvcFileReply{};
    std::string path = dir_ + "/" + name;
    bool ok = write_atomic(path, pend_.data(), pend_.size(), tmp_of(dir_, name), 0600) && fsync_dir(dir_);
    pend_name_.clear();
    drop_pending();
    return ok ? SvcFileReply{} : fail(sp::err::noSpace);
}

SvcFileReply SvcStore::get(const LinkBody& b)
{
    if (!active())
        return fail(sp::err::refused);
    std::string name = b.str("name");
    if (!svc_store_name_ok(name))
        return fail(sp::err::badValue);
    int f = ::open((dir_ + "/" + name).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (f < 0)
        return fail(errno == ENOENT ? sp::err::notFound : sp::err::refused);
    struct stat st;
    if (fstat(f, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(f);
        return fail(sp::err::refused);
    }
    uint64_t size = (uint64_t)st.st_size, off = b.u("offset");
    if (off > size) {
        ::close(f);
        return fail(sp::err::badValue);
    }
    std::vector<uint8_t> buf((size_t)std::min<uint64_t>(size - off, (uint64_t)sp::storeChunk));
    size_t got = 0;
    while (got < buf.size()) {
        ssize_t r = pread(f, buf.data() + got, buf.size() - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    ::close(f);
    if (got != buf.size()) {
        svc_wipe(buf);
        return fail(sp::err::refused);
    }
    SvcFileReply r;
    r.body.bytes(sp::tag::STORE_GET_reply::data, buf.data(), buf.size())
        .u32(sp::tag::STORE_GET_reply::total, (uint32_t)size);
    size_t n = buf.size();
    svc_wipe(buf);
    if (off + n >= size)
        r.body.flag(sp::tag::STORE_GET_reply::last, true);
    return r;
}

SvcFileReply SvcStore::del(const LinkBody& b)
{
    if (!active())
        return fail(sp::err::refused);
    std::string name = b.str("name");
    if (!svc_store_name_ok(name))
        return fail(sp::err::badValue);
    if (pend_name_ == name) {
        pend_name_.clear();
        drop_pending();
    }
    if (::unlink((dir_ + "/" + name).c_str()) != 0)
        return fail(errno == ENOENT ? sp::err::notFound : sp::err::refused);
    fsync_dir(dir_);
    return SvcFileReply{};
}

SvcFileReply SvcStore::clear()
{
    if (!active())
        return fail(sp::err::refused);
    pend_name_.clear();
    drop_pending();
    size_t cut = dir_.rfind('/');
    if (cut == std::string::npos || cut + 1 >= dir_.size())
        return fail(sp::err::refused);
    std::string parent = dir_.substr(0, cut), name = dir_.substr(cut + 1), aside = name + ".clr";
    int p = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (p < 0)
        return fail(sp::err::refused);
    bool moved = svc_remove_tree(p, aside.c_str()) && renameat(p, name.c_str(), p, aside.c_str()) == 0;
    if (moved)
        fsync(p);
    bool gone = moved && svc_remove_tree(p, aside.c_str());
    bool made = mkdirat(p, name.c_str(), 0700) == 0;
    fsync(p);
    ::close(p);
    return moved && gone && made ? SvcFileReply{} : fail(sp::err::refused);
}

}
