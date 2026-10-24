#include "broker.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../lib/util.h"
#include "ipc.h"
#include "manager.h"
#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr int kDepth = 8;
constexpr size_t kTracks = 64;
constexpr size_t kListBytes = 15000;
constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

uint8_t code_of(int e)
{
    switch (e) {
    case ENOENT:
        return sp::err::notFound;
    case EEXIST:
    case ENOTEMPTY:
        return sp::err::exists;
    case ENOSPC:
    case EDQUOT:
        return sp::err::noSpace;
    case EFBIG:
        return sp::err::tooBig;
    case ENAMETOOLONG:
        return sp::err::badValue;
    default:
        return sp::err::refused;
    }
}

SvcFileReply fail(uint8_t code)
{
    SvcFileReply r;
    r.code = code;
    return r;
}

bool part_name(const std::string& leaf) { return leaf.size() > 5 && leaf.compare(leaf.size() - 5, 5, ".part") == 0; }

int sub(int at, const char* name)
{
    if (mkdirat(at, name, 0770) != 0 && errno != EEXIST)
        return -1;
    return openat(at, name, kDirFlags);
}

}

bool svc_rel_ok(std::string_view rel, bool root_ok)
{
    if (rel.empty())
        return root_ok;
    if (rel.size() > 128 || rel.front() == '/' || rel.back() == '/')
        return false;
    int depth = 0;
    size_t a = 0;
    while (a <= rel.size()) {
        size_t b = rel.find('/', a);
        if (b == std::string_view::npos)
            b = rel.size();
        std::string_view c = rel.substr(a, b - a);
        if (c.empty() || c == "." || c == ".." || ++depth > kDepth)
            return false;
        for (char ch : c)
            if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-'))
                return false;
        a = b + 1;
    }
    return true;
}

void SvcBroker::begin(const std::string& card_dir, const std::string& id, uint64_t floor_bytes, SvcOps* ops)
{
    end();
    card_dir_ = card_dir;
    id_ = id;
    floor_ = floor_bytes;
    ops_ = ops;
}

void SvcBroker::end()
{
    tracks_.clear();
    wrote_ = false;
    if (dir_ >= 0)
        ::close(dir_);
    dir_ = -1;
    card_dir_.clear();
}

int SvcBroker::root()
{
    if (dir_ >= 0 || card_dir_.empty())
        return dir_;
    int c = ::open(card_dir_.c_str(), kDirFlags);
    if (c < 0)
        return -1;
    int s = sub(c, "svc");
    ::close(c);
    if (s < 0)
        return -1;
    dir_ = sub(s, id_.c_str());
    ::close(s);
    return dir_;
}

int SvcBroker::parent(const std::string& rel, std::string& leaf, int& owned)
{
    owned = -1;
    int at = root();
    if (at < 0)
        return -1;
    size_t a = 0;
    while (true) {
        size_t b = rel.find('/', a);
        if (b == std::string::npos) {
            leaf = rel.substr(a);
            return at;
        }
        int next = openat(at, rel.substr(a, b - a).c_str(), kDirFlags);
        int e = errno;
        if (owned >= 0)
            ::close(owned);
        owned = next;
        if (next < 0) {
            errno = e;
            return -1;
        }
        at = next;
        a = b + 1;
    }
}

uint64_t SvcBroker::free_bytes() { return ops_ ? ops_->free_bytes(card_dir_) : 0; }

SvcFileReply SvcBroker::handle(uint8_t type, const LinkBody& b)
{
    if (!active())
        return fail(sp::err::noCard);
    switch (type) {
    case sp::msg::FILE_OPEN:
        return open_file(b);
    case sp::msg::FILE_RENAME:
        return rename(b);
    case sp::msg::FILE_UNLINK:
        return unlink(b);
    case sp::msg::FILE_MKDIR:
        return mkdir(b);
    case sp::msg::FILE_SYNC:
        return sync(b);
    case sp::msg::FILE_LIST:
        return list(b);
    case sp::msg::FILE_STAT:
        return stat_path(b);
    }
    return fail(sp::err::unknown);
}

SvcFileReply SvcBroker::open_file(const LinkBody& b)
{
    std::string rel = b.str("path");
    if (!svc_rel_ok(rel, false) || !b.has("mode"))
        return fail(sp::err::badValue);
    int flags = 0;
    bool write = true;
    std::string leaf = base_of(rel);
    switch (b.u("mode")) {
    case sp::val::FILE_MODE::read:
        flags = O_RDONLY;
        write = false;
        break;
    case sp::val::FILE_MODE::create:
        flags = O_WRONLY | O_CREAT | O_EXCL;
        break;
    case sp::val::FILE_MODE::rdwr:
        flags = O_RDWR;
        break;
    case sp::val::FILE_MODE::truncPart:
        if (!part_name(leaf))
            return fail(sp::err::badValue);
        flags = O_WRONLY | O_CREAT | O_TRUNC;
        break;
    default:
        return fail(sp::err::badValue);
    }
    if (write) {
        uint64_t free = free_bytes(), reserve = b.u("reserve");
        if (free < floor_ || free - floor_ < reserve)
            return fail(sp::err::noSpace);
    }
    int owned;
    int at = parent(rel, leaf, owned);
    if (at < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int f = openat(at, leaf.c_str(), flags | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0660);
    int e = errno;
    if (owned >= 0)
        ::close(owned);
    if (f < 0)
        return fail(code_of(e));
    struct stat st;
    if (fstat(f, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(f);
        return fail(sp::err::refused);
    }
    if (write) {
        wrote_ = true;
        track(rel, f);
    }
    SvcFileReply r;
    r.body.u64(sp::tag::FILE_OPEN_reply::size, (uint64_t)st.st_size);
    r.fd = f;
    return r;
}

SvcFileReply SvcBroker::rename(const LinkBody& b)
{
    std::string from = b.str("from"), to = b.str("to");
    if (!svc_rel_ok(from, false) || !svc_rel_ok(to, false))
        return fail(sp::err::badValue);
    std::string lf, lt;
    int of, ot;
    int af = parent(from, lf, of);
    if (af < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int at = parent(to, lt, ot);
    int rc = -1, e = errno;
    if (at >= 0) {
        rc = renameat(af, lf.c_str(), at, lt.c_str());
        e = errno;
    }
    if (rc == 0)
        for (Track& t : tracks_)
            if (t.rel == from)
                t.rel = to;
    if (of >= 0)
        ::close(of);
    if (ot >= 0)
        ::close(ot);
    return rc == 0 ? SvcFileReply{} : fail(code_of(e));
}

SvcFileReply SvcBroker::unlink(const LinkBody& b)
{
    std::string rel = b.str("path"), leaf;
    if (!svc_rel_ok(rel, false))
        return fail(sp::err::badValue);
    int owned;
    int at = parent(rel, leaf, owned);
    if (at < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int rc = unlinkat(at, leaf.c_str(), 0);
    if (rc != 0 && (errno == EISDIR || errno == EPERM)) {
        struct stat st;
        if (fstatat(at, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode))
            rc = unlinkat(at, leaf.c_str(), AT_REMOVEDIR);
    }
    int e = errno;
    if (owned >= 0)
        ::close(owned);
    return rc == 0 ? SvcFileReply{} : fail(code_of(e));
}

SvcFileReply SvcBroker::mkdir(const LinkBody& b)
{
    std::string rel = b.str("path"), leaf;
    if (!svc_rel_ok(rel, false))
        return fail(sp::err::badValue);
    int owned;
    int at = parent(rel, leaf, owned);
    if (at < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int rc = mkdirat(at, leaf.c_str(), 0770);
    int e = errno;
    if (owned >= 0)
        ::close(owned);
    return rc == 0 ? SvcFileReply{} : fail(code_of(e));
}

SvcFileReply SvcBroker::sync(const LinkBody& b)
{
    std::string rel = b.str("path"), leaf;
    if (!svc_rel_ok(rel, true))
        return fail(sp::err::badValue);
    int f;
    if (rel.empty()) {
        f = root() < 0 ? -1 : fcntl(dir_, F_DUPFD_CLOEXEC, 0);
    } else {
        int owned;
        int at = parent(rel, leaf, owned);
        f = at < 0 ? -1 : openat(at, leaf.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        int e = errno;
        if (owned >= 0)
            ::close(owned);
        errno = e;
    }
    if (f < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int rc = fsync(f);
    int e = errno;
    ::close(f);
    return rc == 0 ? SvcFileReply{} : fail(code_of(e));
}

SvcFileReply SvcBroker::list(const LinkBody& b)
{
    std::string rel = b.str("path"), leaf;
    if (!svc_rel_ok(rel, true))
        return fail(sp::err::badValue);
    int f;
    if (rel.empty()) {
        f = root() < 0 ? -1 : openat(dir_, ".", kDirFlags);
    } else {
        int owned;
        int at = parent(rel, leaf, owned);
        f = at < 0 ? -1 : openat(at, leaf.c_str(), kDirFlags);
        int e = errno;
        if (owned >= 0)
            ::close(owned);
        errno = e;
    }
    if (f < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    DIR* d = fdopendir(f);
    if (!d) {
        ::close(f);
        return fail(sp::err::refused);
    }
    struct Ent {
        std::string name;
        uint64_t size;
        bool dir;
    };
    std::vector<Ent> ents;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        struct stat st;
        if (n == "." || n == ".." || n.size() > 64 || !svc_text_ok(n) ||
            fstatat(dirfd(d), n.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)))
            continue;
        ents.push_back({n, (uint64_t)st.st_size, S_ISDIR(st.st_mode)});
    }
    closedir(d);
    std::sort(ents.begin(), ents.end(), [](const Ent& x, const Ent& y) { return x.name < y.name; });
    SvcFileReply r;
    size_t at = (size_t)std::min<uint64_t>(b.u("offset"), ents.size());
    int n = 0;
    for (; at < ents.size() && n < (int)sp::pageMax; at++, n++) {
        LinkWriter e;
        e.str(sp::tag::Entry::name, ents[at].name).u64(sp::tag::Entry::size, ents[at].size);
        if (ents[at].dir)
            e.flag(sp::tag::Entry::dir, true);
        if (r.body.size() + e.size() + 8 > kListBytes)
            break;
        r.body.rec(sp::tag::FILE_LIST_reply::entry, e);
    }
    if (at < ents.size())
        r.body.flag(sp::tag::FILE_LIST_reply::more, true);
    return r;
}

SvcFileReply SvcBroker::stat_path(const LinkBody& b)
{
    std::string rel = b.str("path"), leaf;
    if (!svc_rel_ok(rel, true))
        return fail(sp::err::badValue);
    struct stat st;
    int rc;
    if (rel.empty()) {
        rc = root() < 0 ? -1 : fstat(dir_, &st);
    } else {
        int owned;
        int at = parent(rel, leaf, owned);
        rc = at < 0 ? -1 : fstatat(at, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW);
        int e = errno;
        if (owned >= 0)
            ::close(owned);
        errno = e;
    }
    if (rc != 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
        return fail(sp::err::notFound);
    SvcFileReply r;
    r.body.u64(sp::tag::FILE_STAT_reply::size, (uint64_t)st.st_size)
        .i64(sp::tag::FILE_STAT_reply::mtimeS, (int64_t)st.st_mtime);
    if (S_ISDIR(st.st_mode))
        r.body.flag(sp::tag::FILE_STAT_reply::dir, true);
    return r;
}

void SvcBroker::track(const std::string& rel, int fd)
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return;
    for (Track& t : tracks_)
        if (t.dev == st.st_dev && t.ino == st.st_ino) {
            t.rel = rel;
            return;
        }
    if (tracks_.size() >= kTracks)
        tracks_.pop_front();
    tracks_.push_back({rel, st.st_dev, st.st_ino});
}

bool SvcBroker::stat(uint64_t* written, uint64_t* free)
{
    uint64_t sum = 0;
    std::deque<Track> keep;
    for (const Track& t : tracks_) {
        std::string leaf;
        int owned;
        int at = parent(t.rel, leaf, owned);
        struct stat st;
        bool ok = at >= 0 && fstatat(at, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && st.st_dev == t.dev &&
                  st.st_ino == t.ino;
        if (owned >= 0)
            ::close(owned);
        if (!ok)
            continue;
        sum += (uint64_t)st.st_size;
        keep.push_back(t);
    }
    tracks_.swap(keep);
    *written = sum;
    *free = free_bytes();
    return active();
}

}
