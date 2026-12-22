#include "broker.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <map>
#include <utility>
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

std::map<std::pair<dev_t, ino_t>, std::pair<uint64_t, uint64_t>> held_sizes(const std::string& fds)
{
    std::map<std::pair<dev_t, ino_t>, std::pair<uint64_t, uint64_t>> out;
    DIR* d = opendir(fds.c_str());
    if (!d)
        return out;
    for (int n = 0; n < kSvcHelperFds;) {
        dirent* e = readdir(d);
        if (!e)
            break;
        if (e->d_name[0] == '.')
            continue;
        n++;
        struct stat st;
        if (::stat((fds + "/" + e->d_name).c_str(), &st) == 0 && S_ISREG(st.st_mode))
            out[{st.st_dev, st.st_ino}] = {(uint64_t)st.st_size, (uint64_t)st.st_blocks * 512};
    }
    closedir(d);
    return out;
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

void SvcBroker::begin(const std::string& card_dir, const std::string& id, uint64_t floor_bytes, SvcOps& ops,
                      SvcBrokerOps* bops)
{
    end();
    card_dir_ = card_dir;
    id_ = id;
    floor_ = floor_bytes;
    ops_ = &ops;
    bops_ = bops ? bops : &svc_broker_ops();
}

void SvcBroker::end()
{
    tracks_.clear();
    wrote_ = false;
    drop(fat_);
    drop(dir_);
    fat_ = dir_ = -1;
    card_dir_.clear();
}

void SvcBroker::drop(int fd)
{
    if (fd >= 0)
        bops_->close(fd);
}

int SvcBroker::sub(int at, const char* name)
{
    int made = bops_->mkdirat(at, name, 0770);
    if (made != 0 && errno != EEXIST)
        return -1;
    if (made == 0)
        bops_->fsync(at);
    return bops_->openat(at, name, kDirFlags, 0);
}

int SvcBroker::root()
{
    if (dir_ >= 0 || card_dir_.empty())
        return dir_;
    int c = bops_->openat(AT_FDCWD, card_dir_.c_str(), kDirFlags, 0);
    if (c < 0)
        return -1;
    int s = sub(c, "svc");
    drop(c);
    if (s < 0)
        return -1;
    dir_ = sub(s, id_.c_str());
    drop(s);
    return dir_;
}

bool SvcBroker::fat()
{
    if (fat_ >= 0)
        return true;
    int at = root();
    if (at < 0)
        return false;
    int f = bops_->openat(at, kSvcFatSync, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    if (f < 0 && errno == ENOENT) {
        int c = bops_->openat(at, kSvcFatSync, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0660);
        if (c < 0 && errno != EEXIST)
            return false;
        if (c >= 0) {
            bops_->fsync(at);
            drop(c);
        }
        f = bops_->openat(at, kSvcFatSync, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    }
    if (f < 0)
        return false;
    fat_ = f;
    return true;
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
        int next = bops_->openat(at, rel.substr(a, b - a).c_str(), kDirFlags, 0);
        int e = errno;
        drop(owned);
        owned = next;
        if (next < 0) {
            errno = e;
            return -1;
        }
        at = next;
        a = b + 1;
    }
}

int SvcBroker::room(uint64_t& out)
{
    uint64_t free = 0;
    if (int e = ops_->free_bytes(card_dir_, free)) {
        fprintf(stderr, "funeos: svc: %s card room not read, statvfs %s: %s\n", id_.c_str(), card_dir_.c_str(),
                strerror(e));
        return e;
    }
    uint64_t other = other_ ? other_->booked() : 0;
    out = free > other ? free - other : 0;
    return 0;
}

uint64_t SvcBroker::booked() const
{
    uint64_t sum = 0;
    for (const Track& t : tracks_)
        sum += t.left();
    return sum;
}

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
    if (write && rel == kSvcFatSync)
        return fail(sp::err::refused);
    uint64_t reserve = b.u("reserve");
    if (write && !(b.u("mode") == sp::val::FILE_MODE::rdwr && reserve == 0)) {
        uint64_t free = 0;
        if (int e = room(free))
            return fail(code_of(e));
        if (free < floor_ || free - floor_ < reserve)
            return fail(sp::err::noSpace);
    }
    if (write)
        fat();
    int owned;
    int at = parent(rel, leaf, owned);
    if (at < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int f = bops_->openat(at, leaf.c_str(), flags | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0660);
    int e = errno;
    if (f >= 0 && (flags & O_CREAT))
        bops_->fsync(at);
    drop(owned);
    if (f < 0)
        return fail(code_of(e));
    struct stat st;
    if (fstat(f, &st) != 0 || !S_ISREG(st.st_mode)) {
        drop(f);
        return fail(sp::err::refused);
    }
    if (write) {
        wrote_ = true;
        track(rel, f, reserve);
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
        rc = renameat_sync(af, lf.c_str(), at, lt.c_str());
        e = errno;
    }
    if (rc == 0)
        for (Track& t : tracks_)
            if (t.rel == from)
                t.rel = to;
    drop(of);
    drop(ot);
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
    SvcFileReply r;
    if (b.u("tree")) {
        SvcTreeStep st = svc_remove_step(*bops_, at, leaf, true);
        if (!st.done)
            r.body.flag(sp::tag::FILE_UNLINK_reply::more, true);
        else if (!st.ok)
            r.code = sp::err::refused;
    } else {
        int e = svc_unlink_held(*bops_, at, leaf, true);
        if (e)
            r.code = code_of(e);
    }
    drop(owned);
    return r;
}

SvcFileReply SvcBroker::mkdir(const LinkBody& b)
{
    std::string rel = b.str("path"), leaf;
    if (!svc_rel_ok(rel, false))
        return fail(sp::err::badValue);
    uint64_t free = 0;
    if (int e = room(free))
        return fail(code_of(e));
    if (free < floor_)
        return fail(sp::err::noSpace);
    fat();
    int owned;
    int at = parent(rel, leaf, owned);
    if (at < 0)
        return fail(dir_ < 0 ? sp::err::noCard : code_of(errno));
    int rc = bops_->mkdirat(at, leaf.c_str(), 0770);
    int e = errno;
    if (rc == 0) {
        if (fat_ >= 0)
            bops_->fsync(fat_);
        bops_->fsync(at);
    }
    drop(owned);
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
        drop(owned);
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
        drop(owned);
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
        drop(owned);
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

void SvcBroker::track(const std::string& rel, int fd, uint64_t reserve)
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return;
    uint64_t alloc = (uint64_t)st.st_blocks * 512;
    for (auto it = tracks_.begin(); it != tracks_.end(); ++it)
        if (it->dev == st.st_dev && it->ino == st.st_ino) {
            Track t = *it;
            t.rel = rel;
            if (reserve) {
                t.reserve = reserve;
                t.start = alloc;
                t.seen = false;
            }
            tracks_.erase(it);
            tracks_.push_back(t);
            return;
        }
    if (tracks_.size() >= kTracks)
        tracks_.pop_front();
    Track t{rel, st.st_dev, st.st_ino, (uint64_t)st.st_size, alloc};
    t.reserve = reserve;
    t.start = alloc;
    tracks_.push_back(t);
}

bool SvcBroker::stat(uint64_t* growth, uint64_t* free, int* err, const std::string& fds)
{
    uint64_t sum = 0;
    std::deque<Track> keep;
    std::map<std::pair<dev_t, ino_t>, std::pair<uint64_t, uint64_t>> held;
    bool read = false;
    for (Track t : tracks_) {
        std::string leaf;
        int owned;
        int at = parent(t.rel, leaf, owned);
        struct stat st;
        bool ok = at >= 0 && fstatat(at, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && st.st_dev == t.dev &&
                  st.st_ino == t.ino;
        drop(owned);
        uint64_t size = ok ? (uint64_t)st.st_size : 0, alloc = ok ? (uint64_t)st.st_blocks * 512 : 0;
        if (!ok && !fds.empty()) {
            if (!read)
                held = held_sizes(fds);
            read = true;
            auto h = held.find({t.dev, t.ino});
            ok = h != held.end();
            size = ok ? h->second.first : 0;
            alloc = ok ? h->second.second : 0;
        }
        if (!ok)
            continue;
        sum += std::max<uint64_t>(size > t.base ? size - t.base : 0, alloc > t.alloc ? alloc - t.alloc : 0);
        t.base = size;
        t.alloc = alloc;
        if (t.left() && !fds.empty()) {
            if (!read)
                held = held_sizes(fds);
            read = true;
            if (t.seen && !held.count({t.dev, t.ino}))
                t.reserve = 0;
            t.seen = true;
        }
        keep.push_back(t);
    }
    tracks_.swap(keep);
    *growth = sum;
    *err = active() ? ops_->free_bytes(card_dir_, *free) : 0;
    return active();
}

}
