#include "cardfs.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <set>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <unordered_map>

#include "../core/clock.h"
#include "../core/log.h"
#include "../lib/art.h"
#include "../lib/hidden.h"
#include "../lib/index.h"
#include "../lib/lrcform.h"
#include "../lib/m3u.h"
#include "../lib/persist.h"
#include "../lib/playlists.h"
#include "../lib/section.h"
#include "../lib/util.h"
#include "../ui/pledit.h"
#include "host.h"
#include "upload.h"

namespace fd {

std::string card_fold(const std::string& s)
{
    std::string out;
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end) {
        uint32_t c = utf8_next(p, end);
        utf8_put(out, c == 0x0131 ? 'i' : c == 0x017f ? 's' : c);
    }
    return fold_lower(out);
}

namespace {

constexpr int kDirOpen = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr const char* kRootLocks[] = {"playlists", "eq", "backup", "funeos-backup", "funeos-logs", "funeos-player",
                                      "wifi.txt"};
constexpr const char* kRootTails[] = {".upt", ".sig", ".k", ".push", ".fnpl"};
constexpr const char* kRootHeads[] = {"v1.upt.", "r1.upt.", "ap80.upt.", "update.upt."};
constexpr const char* kWebListTmp = "list.tmp";
constexpr int64_t kSumStepMs = 50;

bool ends(const std::string& s, const char* tail)
{
    size_t n = strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

bool valid_utf8(const std::string& s)
{
    const char* p = s.data();
    const char* end = p + s.size();
    std::string back;
    while (p < end) {
        const char* at = p;
        uint32_t c = utf8_next(p, end);
        back.clear();
        utf8_put(back, c);
        if (back.size() != (size_t)(p - at) || memcmp(back.data(), at, back.size()) != 0)
            return false;
    }
    return true;
}

bool name_less(const WebEntry& a, const WebEntry& b)
{
    if (a.dir != b.dir)
        return a.dir;
    std::string fa = fold_lower(a.name), fb = fold_lower(b.name);
    return fa != fb ? fa < fb : a.name < b.name;
}

void walk_sum(WebCardOps& o, int at, int depth, uint64_t& bytes, uint32_t& files)
{
    std::vector<WebEntry> es;
    if (!o.list(at, es))
        return;
    for (const WebEntry& e : es) {
        struct stat st;
        if (o.fstatat(at, e.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        if (S_ISREG(st.st_mode)) {
            bytes += (uint64_t)st.st_size;
            files++;
        } else if (S_ISDIR(st.st_mode) && depth < kWebWalkDepth) {
            int d = o.openat(at, e.name.c_str(), kDirOpen, 0);
            if (d < 0)
                continue;
            walk_sum(o, d, depth + 1, bytes, files);
            o.close(d);
        }
    }
}

uint32_t mib(uint64_t bytes) { return (uint32_t)std::min<uint64_t>(bytes >> 20, UINT32_MAX); }

uint8_t io_code(int e)
{
    switch (e) {
    case EROFS:
        return proto::err::readOnly;
    case ENOSPC:
        return proto::err::noSpace;
    case EEXIST:
    case ENOTEMPTY:
        return proto::err::exists;
    case ENOENT:
    case ENOTDIR:
        return proto::err::notFound;
    default:
        return proto::err::unknown;
    }
}

std::string io_text(int e)
{
    if (e == EROFS)
        return "card read only";
    if (e == ENOSPC)
        return "card full";
    return strerror(e);
}

std::string split_why(const std::vector<std::string>& parts)
{
    return parts.size() > (size_t)kWebDepthMax ? "deeper than " + std::to_string(kWebDepthMax) + " folders" : "refused";
}

bool under(const std::string& rel, const std::string& top)
{
    return rel == top || (rel.size() > top.size() && rel.compare(0, top.size(), top) == 0 && rel[top.size()] == '/');
}

std::string moved_to(const std::string& rel, const std::vector<WebMove>& moved)
{
    for (const WebMove& m : moved)
        if (under(rel, m.from))
            return m.to + rel.substr(m.from.size());
    return std::string();
}

bool in_use(const std::vector<std::string>& busy, const std::string& rel)
{
    for (const std::string& b : busy)
        if (under(b, rel))
            return true;
    return false;
}

bool absent(WebCardOps& o, int dir, const std::string& name)
{
    struct stat st;
    return o.fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT;
}

bool rename_new(WebCardOps& o, int from, const char* a, int to, const char* b)
{
    if (renameat_noreplace(from, a, to, b) == 0)
        return true;
    if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP)
        return false;
    struct stat st;
    if (o.fstatat(from, a, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    if (S_ISDIR(st.st_mode)) {
        if (absent(o, to, b))
            return o.renameat(from, a, to, b) == 0;
        errno = EEXIST;
        return false;
    }
    if (::linkat(from, a, to, b, 0) != 0)
        return false;
    if (o.unlinkat(from, a, 0) == 0)
        return true;
    int e = errno;
    o.unlinkat(to, b, 0);
    errno = e;
    return false;
}

int sync_rename(WebCardOps& o, int from, const std::string& a, int to, const std::string& b, bool* landed = nullptr,
                bool fresh = false)
{
    if (landed)
        *landed = false;
    if (fresh ? !rename_new(o, from, a.c_str(), to, b.c_str()) : o.renameat(from, a.c_str(), to, b.c_str()) != 0)
        return errno;
    if (landed)
        *landed = true;
    int moved = o.openat(to, b.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    if (moved < 0)
        return errno;
    int e = o.fsync(moved) != 0 ? errno : 0;
    o.close(moved);
    if (e)
        return e;
    if (o.fsync(to) != 0)
        return errno;
    if (to != from && o.fsync(from) != 0)
        return errno;
    return 0;
}

int drop_empty(WebCardOps& o, int at, const std::string& name, bool& out)
{
    out = o.unlinkat(at, name.c_str(), AT_REMOVEDIR) == 0;
    return !out || o.fsync(at) != 0 ? errno : 0;
}

thread_local int unsynced = 0;

void sync_note(int err, const char* op, const std::string& rel)
{
    unsynced += err != 0;
    if (err)
        fprintf(stderr, "funeos: web %s %s: fsync: %s\n", op, rel.c_str(), strerror(err));
}

std::vector<bool> nested(const std::vector<std::string>& paths)
{
    std::unordered_map<std::string, size_t> seen;
    for (const std::string& p : paths)
        seen[p]++;
    std::vector<bool> out(paths.size());
    for (size_t i = 0; i < paths.size(); i++) {
        const std::string& p = paths[i];
        bool hit = seen[p] > 1;
        for (size_t at = p.find('/'); !hit && at != std::string::npos; at = p.find('/', at + 1))
            hit = seen.count(p.substr(0, at)) != 0;
        out[i] = hit;
    }
    return out;
}

std::string abs_of(const WebCard& c, const std::string& rel)
{
    return rel.empty() ? c.root : media_path(c.root, c.area ? c.root : std::string(), rel);
}

int open_under(WebCardOps& o, const std::string& root, const std::string& rel)
{
    std::vector<std::string> up;
    web_split(rel, up);
    int at = o.openat(AT_FDCWD, root.c_str(), kDirOpen, 0);
    for (size_t i = 0; at >= 0 && i < up.size(); i++) {
        int next = o.openat(at, up[i].c_str(), kDirOpen, 0);
        int e = errno;
        o.close(at);
        errno = e;
        at = next;
    }
    return at;
}

int open_web(WebCardOps& o, const WebCard& c, bool make = false)
{
    if (!c.area)
        return o.openat(AT_FDCWD, c.web().c_str(), kDirOpen, 0);
    int at = open_under(o, c.root, c.jail.empty() ? std::string(kCardDir) : c.jail);
    if (at < 0)
        return -1;
    bool made = make && o.mkdirat(at, c.web_name(), 0700) == 0;
    int e = make && !made && errno != EEXIST ? errno : 0;
    int wd = e ? -1 : o.openat(at, c.web_name(), kDirOpen, 0);
    struct stat sb {};
    if (!e && (wd < 0 || fstat(wd, &sb) != 0))
        e = errno;
    if (!e && (sb.st_uid != 0 || (sb.st_mode & 0077))) {
        fprintf(stderr, "funeos: web dir %s is uid %u's, mode %04o, refused\n", c.web().c_str(), (unsigned)sb.st_uid,
                (unsigned)(sb.st_mode & 07777));
        e = EPERM;
    }
    if (!e && (sb.st_gid != 0 || (sb.st_mode & 07777) != 0700) && (fchown(wd, 0, 0) != 0 || fchmod(wd, 0700) != 0))
        e = errno;
    if (!e && made && o.fsync(at) != 0)
        e = errno;
    o.close(at);
    if (!e)
        return wd;
    if (wd >= 0)
        o.close(wd);
    errno = e;
    return -1;
}

int area_own(int fd, mode_t mode)
{
    return fchown(fd, 0, (gid_t)board::kMtpId) != 0 || fchmod(fd, mode) != 0 ? errno : 0;
}

int new_dir(WebCardOps& o, int at, const char* name, bool area)
{
    if (o.mkdirat(at, name, area ? 02775 : 0755) != 0)
        return errno;
    if (!area)
        return 0;
    int d = o.openat(at, name, kDirOpen, 0);
    int e = d < 0 ? errno : area_own(d, 02775);
    if (d >= 0)
        o.close(d);
    if (e)
        o.unlinkat(at, name, AT_REMOVEDIR);
    return e;
}

}


int WebCardOps::renameat(int from, const char* a, int to, const char* b) { return ::renameat(from, a, to, b); }

ssize_t WebCardOps::pwrite(int fd, const void* p, size_t n, off_t at) { return pwrite_at(fd, p, n, at); }

ssize_t WebCardOps::write(int fd, const void* p, size_t n) { return ::write(fd, p, n); }

ssize_t WebCardOps::pread(int fd, void* p, size_t n, off_t at) { return ::pread(fd, p, n, at); }

int WebCardOps::fstatvfs(int fd, struct statvfs* st) { return ::fstatvfs(fd, st); }

int WebCardOps::sync_range(int fd, off_t at, off_t n)
{
    return ::sync_file_range(fd, at, n,
                             SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
}

int WebCardOps::fdatasync(int fd) { return ::fdatasync(fd); }
int WebCardOps::futimens(int fd, const struct timespec* t) { return ::futimens(fd, t); }

bool WebCardOps::list(int dir, std::vector<WebEntry>& out)
{
    out.clear();
    int at = ::openat(dir, ".", kDirOpen);
    DIR* d = at < 0 ? nullptr : fdopendir(at);
    if (!d) {
        if (at >= 0)
            ::close(at);
        return false;
    }
    while (dirent* e = readdir(d)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        WebEntry w;
        w.name = e->d_name;
        struct stat st;
        if (e->d_type == DT_DIR)
            w.dir = true;
        else if (e->d_type == DT_UNKNOWN && fstatat(dir, e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0)
            w.dir = S_ISDIR(st.st_mode);
        out.push_back(std::move(w));
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const WebEntry& a, const WebEntry& b) { return a.name < b.name; });
    return true;
}

WebCardOps& web_card_ops()
{
    static WebCardOps ops;
    return ops;
}

bool web_split(const std::string& rel, std::vector<std::string>& parts)
{
    parts.clear();
    if (rel.empty())
        return true;
    if (rel[0] == '/' || rel.back() == '/')
        return false;
    for (size_t at = 0; at <= rel.size();) {
        size_t end = std::min(rel.find('/', at), rel.size());
        std::string p = rel.substr(at, end - at);
        if (p.empty() || p == "." || p == ".." || p.find('\0') != std::string::npos)
            return false;
        parts.push_back(std::move(p));
        if ((int)parts.size() > kWebDepthMax)
            return false;
        at = end + 1;
    }
    return true;
}

std::string web_join(const std::vector<std::string>& parts, size_t n)
{
    std::string s;
    for (size_t i = 0; i < n && i < parts.size(); i++)
        s += (i ? "/" : "") + parts[i];
    return s;
}

bool web_locked(const std::vector<std::string>& parts, bool card)
{
    for (const std::string& p : parts)
        if (!p.empty() && p[0] == '.')
            return true;
    if (parts.empty())
        return false;
    std::string top = card_fold(parts[0]);
    std::string own = fold_lower(parts[0]);
    if (card && parts.size() == 1 && board::card_image(board::kUpdateKind) &&
        !board::no_image_install(board::kUpdateKind) &&
        (own == board::kUpdateFile || own == std::string(board::kUpdateFile) + ".sig"))
        return false;
    for (const char* n : kRootLocks)
        if (top == n)
            return true;
    for (const char* t : kRootTails)
        if (ends(top, t))
            return true;
    for (const char* h : kRootHeads)
        if (top.compare(0, strlen(h), h) == 0)
            return true;
    return top.find(".part.") != std::string::npos;
}

bool web_area(const std::string& rel) { return *board::kUserArea && area_rel(rel + "/"); }

bool WebCard::foreign(const std::string& rel) const { return *board::kUserArea && web_area(rel) != area; }

bool WebCard::split(const std::string& rel, std::vector<std::string>& parts) const
{
    if (!area)
        return web_split(rel, parts);
    parts.clear();
    if (!area_rel(rel + "/") || rel.size() == kAreaPrefixLen)
        return false;
    return rel.size() < kAreaPrefixLen || web_split(rel.substr(kAreaPrefixLen), parts);
}

std::string WebCard::join(const std::vector<std::string>& parts, size_t n) const
{
    std::string s = web_join(parts, n);
    if (!area)
        return s;
    return s.empty() ? std::string(kAreaPrefix, kAreaPrefixLen - 1) : kAreaPrefix + s;
}

bool WebCard::inside(const std::string& rel, bool self) const
{
    if (jail.empty())
        return true;
    std::vector<std::string> parts, top;
    if (!split(rel, parts) || !web_split(jail, top) || parts.size() < top.size() + (self ? 0 : 1))
        return false;
    return std::equal(top.begin(), top.end(), parts.begin());
}

bool web_alias_shape(const std::string& name)
{
    size_t dot = name.rfind('.');
    std::string base = dot == std::string::npos ? name : name.substr(0, dot);
    size_t ext = dot == std::string::npos ? 0 : name.size() - dot - 1;
    if (base.empty() || base.size() > 8 || ext > 3)
        return false;
    size_t tilde = base.rfind('~');
    if (tilde == std::string::npos || tilde + 1 >= base.size())
        return false;
    for (size_t i = tilde + 1; i < base.size(); i++)
        if (base[i] < '0' || base[i] > '9')
            return false;
    return true;
}

size_t web_units(const std::string& name)
{
    size_t n = 0;
    const char* p = name.data();
    const char* end = p + name.size();
    while (p < end)
        n += utf8_next(p, end) > 0xffff ? 2 : 1;
    return n;
}

bool web_name_ok(const std::string& name, bool vfat)
{
    if (name.empty() || name == "." || name == ".." || !valid_utf8(name) || web_units(name) > kWebNameUnits)
        return false;
    const char* p = name.data();
    const char* end = p + name.size();
    while (p < end) {
        uint32_t c = utf8_next(p, end);
        if (c == 0x1f3f4)
            p += text_flag_tags(p, end);
        else if (text_mark(c) || (c < 0x80 && strchr("\"*:<>?\\|/", (int)c)))
            return false;
    }
    if (name.back() == '.' || name.back() == ' ')
        return false;
    return !(vfat && web_alias_shape(name));
}

WebFs web_fs(long f_type)
{
    if (f_type == kMsdosMagic)
        return WebFs::Vfat;
    return f_type == kExfatMagic ? WebFs::Exfat : WebFs::Other;
}

WebWalk::~WebWalk() { reset(); }

size_t WebWalk::held() const
{
    size_t n = 0;
    for (const Dir& d : dirs_)
        n += d.fd >= 0 && d.fd != root_;
    return n;
}

void WebWalk::reset()
{
    for (Dir& d : dirs_)
        if (d.fd >= 0 && d.fd != root_)
            o_.close(d.fd);
    dirs_.clear();
}

WebWalk::Dir* WebWalk::find(int fd)
{
    if (fd == root_ && (dirs_.empty() || dirs_[0].fd != root_))
        dirs_.insert(dirs_.begin(), Dir{{}, root_, false, {}});
    for (Dir& d : dirs_)
        if (d.fd == fd)
            return &d;
    return nullptr;
}

const std::vector<WebEntry>* WebWalk::entries(int dir)
{
    Dir* d = find(dir);
    if (!d)
        return nullptr;
    if (!d->listed) {
        lists_++;
        if (!o_.list(d->fd, d->names))
            return nullptr;
        d->listed = true;
    }
    return &d->names;
}

const WebEntry* WebWalk::has(int dir, const std::string& name)
{
    const std::vector<WebEntry>* es = entries(dir);
    if (!es)
        return nullptr;
    for (const WebEntry& e : *es)
        if (e.name == name)
            return &e;
    return nullptr;
}

bool WebWalk::taken(int dir, const std::string& name)
{
    const std::vector<WebEntry>* es = entries(dir);
    if (!es)
        return true;
    std::string f = card_fold(name);
    for (const WebEntry& e : *es)
        if (e.name == name || card_fold(e.name) == f)
            return true;
    return false;
}

void WebWalk::added(int dir, const WebEntry& e)
{
    Dir* d = find(dir);
    if (d && d->listed)
        d->names.push_back(e);
}

void WebWalk::removed(int dir, const std::string& name)
{
    Dir* d = find(dir);
    if (!d || !d->listed)
        return;
    d->names.erase(std::remove_if(d->names.begin(), d->names.end(), [&](const WebEntry& e) { return e.name == name; }),
                   d->names.end());
}

int WebWalk::dir(const std::vector<std::string>& parts, size_t n, int& err)
{
    err = 0;
    n = std::min(n, parts.size());
    find(root_);
    int at = root_;
    size_t have = 0;
    for (const Dir& d : dirs_)
        if (d.parts.size() <= n && d.parts.size() > have &&
            std::equal(d.parts.begin(), d.parts.end(), parts.begin())) {
            at = d.fd;
            have = d.parts.size();
        }
    for (size_t i = have; i < n; i++) {
        const WebEntry* e = has(at, parts[i]);
        bool is_dir = e && e->dir;
        if (!e) {
            err = entries(at) ? ENOENT : errno ? errno : EIO;
            return -1;
        }
        if (!is_dir) {
            err = ENOTDIR;
            return -1;
        }
        if (held() >= kWebWalkDirs) {
            err = EMFILE;
            return -1;
        }
        int next = o_.openat(at, parts[i].c_str(), kDirOpen, 0);
        if (next < 0) {
            err = errno ? errno : EIO;
            return -1;
        }
        Dir d;
        d.parts.assign(parts.begin(), parts.begin() + (long)(i + 1));
        d.fd = next;
        dirs_.push_back(std::move(d));
        at = next;
    }
    return at;
}

uint32_t WebPathMap::find(const std::string& rel) const
{
    uint64_t h = hash64(rel);
    auto it = std::lower_bound(v.begin(), v.end(), std::make_pair(h, (uint32_t)0));
    return it != v.end() && it->first == h ? it->second : kNone;
}

std::shared_ptr<const WebPathMap> web_path_map(const Snapshot& s)
{
    auto m = std::make_shared<WebPathMap>();
    m->gen = s.gen();
    std::vector<std::pair<uint32_t, uint32_t>> offs;
    offs.reserve(s.tracks());
    for (uint32_t t = 0; t < s.tracks(); t++)
        offs.push_back({s.track(t).path, t});
    std::stable_sort(offs.begin(), offs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    m->v.reserve(offs.size());
    m->added.assign(s.albums(), INT64_MIN);
    PathRec rec;
    bool read = false;
    for (size_t i = 0; i < offs.size(); i++) {
        uint32_t t = offs[i].second, al = s.track(t).album;
        if (!i || offs[i].first != offs[i - 1].first) {
            read = read_path_rec(s.paths_fd(), offs[i].first, rec);
            if (!read)
                continue;
            rec.path.insert(0, s.prefix());
            m->v.push_back({hash64(rec.path), t});
            bool book = al < s.albums() && s.book_album(al);
            WebShare& sh = m->share[*board::kUserArea && area_rel(rec.path)];
            (book ? sh.books : sh.music) += rec.size > 0 ? (uint64_t)rec.size : 0;
            (book ? sh.book_files : sh.music_files)++;
        }
        if (read && al < s.albums())
            m->added[al] = std::max(m->added[al], rec.mtime * 1000);
    }
    std::sort(m->v.begin(), m->v.end());
    for (uint32_t i = 0; i < s.music_albums(); i++)
        m->newest.push_back(s.album_order(i));
    std::sort(m->newest.begin(), m->newest.end(), [&](uint32_t x, uint32_t y) {
        return m->added[x] != m->added[y] ? m->added[x] > m->added[y] : x > y;
    });
    return m;
}

uint32_t web_track(const WebPathMap* m, const Snapshot* s, const std::string& rel)
{
    uint32_t t = m && s ? m->find(rel) : kNone;
    PathRec rec;
    if (t == kNone || t >= s->tracks() || !read_path_rec(s->paths_fd(), s->track(t).path, rec) ||
        s->prefix() + rec.path != rel)
        return kNone;
    return t;
}

namespace {

uint32_t lib_track(const WebPathMap* m, const Snapshot* s, const std::string& rel)
{
    uint32_t t = web_track(m, s, rel);
    return t != kNone && !track_sub(s->track(t)) && !s->track(t).kind ? t : kNone;
}

}

void WebCardJob::fail(uint8_t c, const std::string& t)
{
    std::lock_guard<std::mutex> l(mu);
    if (done)
        return;
    code = c;
    text = t;
    done = true;
}

void WebCardJob::finish(LinkWriter w)
{
    std::lock_guard<std::mutex> l(mu);
    if (done)
        return;
    body = std::move(w);
    done = true;
}

void WebCardJob::finish()
{
    std::lock_guard<std::mutex> l(mu);
    done = true;
}

void web_put_le(std::vector<uint8_t>& v, uint64_t x, int n)
{
    for (int i = 0; i < n; i++)
        v.push_back((uint8_t)(x >> (8 * i)));
}

void web_set_le(uint8_t* p, uint64_t x, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (uint8_t)(x >> (8 * i));
}

uint64_t web_get_le(const uint8_t* p, int n)
{
    uint64_t x = 0;
    for (int i = n; i-- > 0;)
        x = x << 8 | p[i];
    return x;
}

std::vector<uint8_t> web_slot_bytes(uint64_t seq, uint32_t counter, const std::vector<WebTrashEntry>& entries,
                                    const std::vector<WebSeen>& seen)
{
    std::vector<uint8_t> out(kWebSlotHead, 0);
    for (const WebTrashEntry& e : entries) {
        web_put_le(out, e.seq, 4);
        web_put_le(out, (uint8_t)e.origin, 1);
        web_put_le(out, (uint8_t)e.state, 1);
        web_put_le(out, e.dir, 1);
        web_put_le(out, 0, 1);
        web_put_le(out, e.bytes, 8);
        web_put_le(out, e.files, 4);
        web_put_le(out, e.card, 8);
        web_put_le(out, e.paths.size(), 4);
        for (const std::string& p : e.paths) {
            web_put_le(out, p.size(), 2);
            out.insert(out.end(), p.begin(), p.end());
        }
    }
    if (!seen.empty())
        web_put_le(out, seen.size(), 4);
    for (const WebSeen& x : seen) {
        web_put_le(out, x.name.size(), 1);
        out.insert(out.end(), x.name.begin(), x.name.end());
        web_put_le(out, x.seq, 4);
        web_put_le(out, x.idle, 4);
    }
    memcpy(out.data(), kWebSlotMagic, 8);
    web_set_le(out.data() + 8, seq, 8);
    web_set_le(out.data() + 16, counter, 4);
    web_set_le(out.data() + 20, entries.size(), 4);
    web_set_le(out.data() + 24, out.size() - kWebSlotHead, 4);
    uint32_t crc = crc32(out.data(), 28);
    crc = crc32(out.data() + kWebSlotHead, out.size() - kWebSlotHead, crc);
    web_set_le(out.data() + 28, crc, 4);
    return out;
}

bool web_slot_parse(const uint8_t* p, size_t n, uint64_t& seq, uint32_t& counter, std::vector<WebTrashEntry>& out,
                    std::vector<WebSeen>* seen)
{
    out.clear();
    if (seen)
        seen->clear();
    if (n < kWebSlotHead || memcmp(p, kWebSlotMagic, 8) != 0)
        return false;
    uint32_t count = (uint32_t)web_get_le(p + 20, 4), len = (uint32_t)web_get_le(p + 24, 4);
    if (len > n - kWebSlotHead)
        return false;
    uint32_t crc = crc32(p, 28);
    if (crc32(p + kWebSlotHead, len, crc) != (uint32_t)web_get_le(p + 28, 4))
        return false;
    seq = web_get_le(p + 8, 8);
    counter = (uint32_t)web_get_le(p + 16, 4);
    const uint8_t* at = p + kWebSlotHead;
    const uint8_t* end = at + len;
    for (uint32_t i = 0; i < count; i++) {
        if (end - at < 32)
            return false;
        WebTrashEntry e;
        e.seq = (uint32_t)web_get_le(at, 4);
        e.origin = (WebOrigin)at[4];
        e.state = (WebState)at[5];
        e.dir = at[6] != 0;
        e.bytes = web_get_le(at + 8, 8);
        e.files = (uint32_t)web_get_le(at + 16, 4);
        e.card = web_get_le(at + 20, 8);
        uint32_t members = (uint32_t)web_get_le(at + 28, 4);
        at += 32;
        if (at[-28] > (uint8_t)WebOrigin::Tracks || at[-27] > (uint8_t)WebState::Recovered || members > len)
            return false;
        for (uint32_t k = 0; k < members; k++) {
            if (end - at < 2)
                return false;
            size_t l = (size_t)web_get_le(at, 2);
            at += 2;
            if ((size_t)(end - at) < l)
                return false;
            e.paths.emplace_back((const char*)at, l);
            at += l;
        }
        out.push_back(std::move(e));
    }
    if (at == end)
        return true;
    if (end - at < 4)
        return false;
    uint32_t parts = (uint32_t)web_get_le(at, 4);
    at += 4;
    for (uint32_t i = 0; i < parts; i++) {
        if (end - at < 1 || (size_t)(end - at) < 9u + at[0])
            return false;
        WebSeen x;
        x.name.assign((const char*)at + 1, at[0]);
        at += 1 + x.name.size();
        x.seq = (uint32_t)web_get_le(at, 4);
        x.idle = (uint32_t)web_get_le(at + 4, 4);
        at += 8;
        if (seen)
            seen->push_back(std::move(x));
    }
    return at == end;
}

struct WebCards::State {
    WebCardOps* ops = nullptr;
    std::mutex mu;
    std::shared_ptr<WebMaps> maps = std::make_shared<WebMaps>();
    WebSums sums;
    uint32_t page = 0, total = 0;
    std::map<uint32_t, uint32_t> by;
    std::function<uint32_t()> outer;
    std::function<bool()> moving;
    std::string proc = "/proc";
    std::vector<WebTrashEntry> trash;
    std::vector<WebSeen> seen;
    uint32_t counter = 1, gone_files = 0;
    uint64_t slot_seq = 0, slot_size[2] = {0, 0}, key = 0, gone_bytes = 0;
    int newest = -1;
    bool loaded = false;
    std::atomic<bool> hold{false};
    WebTrashSum sum;
    std::vector<std::string> streams;
    uint32_t fds = 0;

    std::vector<std::string> busy(std::vector<std::string> b)
    {
        std::lock_guard<std::mutex> l(mu);
        b.insert(b.end(), streams.begin(), streams.end());
        return b;
    }

    void publish(uint64_t card)
    {
        WebTrashSum t;
        for (const WebTrashEntry& e : trash)
            if (e.card == card && e.state != WebState::Intent) {
                t.entries++;
                t.files += e.files;
                t.bytes += e.bytes;
                t.ids.push_back(e.seq);
            }
        t.gone = gone_files;
        t.gone_bytes = gone_bytes;
        t.card = card;
        t.read = true;
        std::lock_guard<std::mutex> l(mu);
        sums.trash = t.bytes + t.gone_bytes;
        sums.trash_files = t.files + t.gone;
        t.gen = sum.gen + (!sum.read || sum.card != t.card || sum.ids != t.ids);
        sum = std::move(t);
    }
    std::map<std::string, uint64_t> gone_size;

    std::string gone_name(uint64_t bytes)
    {
        std::string n = std::to_string(counter++);
        gone_size[n] = bytes;
        return n;
    }
    std::atomic<bool> closed{true};
    int fat = -1;
    std::shared_ptr<WebPart> part;
    uint64_t build = 0;
    uint32_t swept = 0;
    std::map<std::string, uint64_t> part_size;
    struct Copy {
        std::string name, path;
        int in = -1, out = -1, dir = -1;
        uint64_t at = 0, len = 0;
        WebInf good;
        WebHash hash;
        std::vector<uint8_t> buf;
    };
    std::unique_ptr<Copy> copy;
    uint32_t copy_gen = 0;
    std::atomic<bool> copying{false};
    std::atomic<bool> owed{false};
    CardSwap* swap = nullptr;
    std::atomic<int> follows{0};
    std::set<std::string> mine;

    bool computer_moved()
    {
        std::lock_guard<std::mutex> l(mu);
        return moving && moving();
    }

    ~State()
    {
        if (fat >= 0)
            ops->close(fat);
        drop_part();
        stop_copy();
    }
    void stop_copy()
    {
        if (!copy)
            return;
        for (int* fd : {&copy->in, &copy->out, &copy->dir})
            if (*fd >= 0)
                ops->close(std::exchange(*fd, -1));
        copy.reset();
        copying = false;
    }
    void drop_part()
    {
        if (!part)
            return;
        for (int* fd : {&part->fd, &part->dir})
            if (*fd >= 0)
                ops->close(std::exchange(*fd, -1));
        part.reset();
    }
    void parts_sum()
    {
        uint64_t bytes = 0;
        uint32_t files = 0;
        for (const auto& [n, b] : part_size) {
            bytes += b;
            files += ends(n, kWebPartExt);
        }
        std::lock_guard<std::mutex> l(mu);
        sums.parts = bytes;
        sums.part_files = files;
    }
    void wrote(uint32_t peer)
    {
        std::lock_guard<std::mutex> l(mu);
        total++;
        by[peer]++;
    }
    struct SumDir {
        std::string path;
        int depth = 1;
        bool art = false;
    };
    struct SumWalk {
        WebSums out;
        std::vector<SumDir> dirs;
    };
    std::unique_ptr<SumWalk> walk;
    void sum_dir(const WebCard& c, SumWalk& w)
    {
        WebCardOps& o = *ops;
        SumDir dir = std::move(w.dirs.back());
        w.dirs.pop_back();
        int d = c.area ? open_under(o, c.root, kCardDir + ("/" + dir.path))
                       : o.openat(AT_FDCWD, (c.dir + "/" + dir.path).c_str(), kDirOpen, 0);
        if (d < 0)
            return;
        std::vector<WebEntry> es;
        if (o.list(d, es))
            for (const WebEntry& e : es) {
                struct stat st;
                if (o.fstatat(d, e.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
                    continue;
                if (S_ISREG(st.st_mode)) {
                    (dir.art ? w.out.art : w.out.lyrics) += (uint64_t)st.st_size;
                    (dir.art ? w.out.art_files : w.out.lyrics_files)++;
                } else if (S_ISDIR(st.st_mode) && dir.depth < kWebWalkDepth) {
                    w.dirs.push_back({dir.path + "/" + e.name, dir.depth + 1, dir.art});
                }
            }
        o.close(d);
    }
    bool sums_step(const WebCard& c)
    {
        uint32_t want;
        {
            std::lock_guard<std::mutex> l(mu);
            want = page;
            if (sums.walked && sums.page == want && sums.hold == c.hold)
                return true;
        }
        if (!walk || walk->out.page != want || walk->out.hold != c.hold) {
            walk = std::make_unique<SumWalk>();
            walk->out.page = want;
            walk->out.hold = c.hold;
            walk->dirs = {{"art", 1, true}, {"lyrics", 1, false}};
        }
        for (int64_t t0 = clock_ms(CLOCK_MONOTONIC); !walk->dirs.empty();) {
            sum_dir(c, *walk);
            if (!walk->dirs.empty() && clock_ms(CLOCK_MONOTONIC) - t0 >= kSumStepMs)
                return false;
        }
        WebSums out = walk->out;
        walk.reset();
        out.walked = true;
        std::lock_guard<std::mutex> l(mu);
        out.trash = sums.trash;
        out.trash_files = sums.trash_files;
        out.parts = sums.parts;
        out.part_files = sums.part_files;
        sums = out;
        return true;
    }
    bool open_fat(const WebCard& c, std::string& why)
    {
        if (fat >= 0)
            return true;
        WebCardOps& o = *ops;
        if (c.area) {
            int d = open_web(o, c, true);
            if (d < 0) {
                why = c.web() + ": " + strerror(errno);
                return false;
            }
            o.close(d);
            return true;
        }
        std::string up = c.web_parent();
        int cd = o.openat(AT_FDCWD, up.c_str(), kDirOpen, 0);
        if (cd < 0) {
            why = up + ": " + strerror(errno);
            return false;
        }
        int wd = o.openat(cd, c.web_name(), kDirOpen, 0);
        if (wd < 0 && errno == ENOENT && o.mkdirat(cd, c.web_name(), 0755) == 0) {
            if (o.fsync(cd) != 0) {
                why = std::string(c.web_name()) + " fsync: " + strerror(errno);
                o.close(cd);
                return false;
            }
            wd = o.openat(cd, c.web_name(), kDirOpen, 0);
        }
        int e = errno;
        o.close(cd);
        if (wd < 0) {
            why = std::string(c.web_name()) + ": " + strerror(e);
            return false;
        }
        const int ro = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
        int f = o.openat(wd, kWebFatSync, ro, 0);
        if (f < 0 && errno == ENOENT) {
            int made = o.openat(wd, kWebFatSync, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0660);
            if (made >= 0) {
                o.close(made);
                f = o.fsync(wd) == 0 ? o.openat(wd, kWebFatSync, ro, 0) : -1;
            }
        }
        e = errno;
        o.close(wd);
        if (f < 0) {
            why = std::string(kWebFatSync) + ": " + strerror(e);
            return false;
        }
        fat = f;
        return true;
    }

    uint32_t rev(uint32_t peer)
    {
        uint32_t o = outer ? outer() : 0;
        std::lock_guard<std::mutex> l(mu);
        auto it = by.find(peer);
        return o + total - (it == by.end() ? 0 : it->second);
    }
    std::shared_ptr<const WebPathMap> map_for(const Snapshot* s)
    {
        if (!s)
            return nullptr;
        {
            std::lock_guard<std::mutex> l(maps->mu);
            if (maps->map && maps->map->gen == s->gen())
                return maps->map;
        }
        std::shared_ptr<const WebPathMap> m = web_path_map(*s);
        std::lock_guard<std::mutex> l(maps->mu);
        maps->map = m;
        return m;
    }
};

WebCards::WebCards(Persist* persist, WebCardOps* ops)
    : persist_(persist), st_(std::make_shared<State>()),
      append_(board::kSdManaged ? AppendKind::Restart : AppendKind::Proven)
{
    st_->ops = ops ? ops : &web_card_ops();
}

bool WebCards::copying() const { return st_->copying.load(); }

void WebCards::copy_stop()
{
    std::shared_ptr<State> st = st_;
    if (!persist_)
        return;
    persist_->call([st] {
        if (st->copy)
            log_info("funeos: web upload %s: copy stopped, the card plays\n", st->copy->path.c_str());
        st->stop_copy();
    });
}

WebCards::~WebCards() = default;

void WebCards::set_moving(std::function<bool()> f)
{
    std::lock_guard<std::mutex> l(st_->mu);
    st_->moving = std::move(f);
}

void WebCards::set_owed(bool owed) { st_->owed = owed; }

void WebCards::set_swap(CardSwap* s) { st_->swap = s; }

CardSwap* WebCards::swap() const { return st_->swap; }

void WebCards::set_outer(std::function<uint32_t()> f)
{
    std::lock_guard<std::mutex> l(st_->mu);
    st_->outer = std::move(f);
}

bool WebCards::cardfw_held() const { return web_cardfw_held(st_->proc); }

bool WebCards::held() const { return persist_ && persist_->holding(); }

void WebCards::page_open()
{
    std::lock_guard<std::mutex> l(st_->mu);
    st_->page++;
}

uint32_t WebCards::rev(uint32_t peer) const { return st_->rev(peer); }

void WebCards::forget(uint32_t peer)
{
    std::lock_guard<std::mutex> l(st_->mu);
    st_->by.erase(peer);
}

uint64_t WebCards::queue(const WebCard& c, std::shared_ptr<WebCardJob> job, std::function<void()> fn, bool keyed,
                         bool gated, SongUse songs)
{
    if (c.root.empty() || !persist_) {
        job->fail(proto::err::noCard, "no card");
        return 0;
    }
    if (keyed && !c.key) {
        job->fail(proto::err::busy, "card");
        return 0;
    }
    Persist* p = persist_;
    auto failed = [p, job, gated] { job->fail(proto::err::busy, gated && !p->holding() ? "mtp" : "hold"); };
    return persist_->call(c.web(), std::move(fn), std::move(failed), gated, songs);
}

namespace {

uint8_t prep_card(WebCards::State& st, WebCardOps& o, const WebCard& c, std::string& why);
bool settle_swap(WebCards::State& st, WebCardOps& o, const WebCard& c, const std::vector<std::string>& cached = {});

bool fw_held(const WebCards::State& st, const WebCard& c) { return !c.area && web_cardfw_held(st.proc); }

int open_root(WebCardOps& o, const WebCard& c, WebCardJob& job)
{
    if (!c.same()) {
        job.fail(proto::err::noCard, "card changed");
        return -1;
    }
    int fd = o.openat(AT_FDCWD, c.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    if (fd < 0)
        job.fail(proto::err::noCard, "no card");
    return fd;
}

void after_sums(Persist* p, const std::shared_ptr<WebCards::State>& st, const WebCard& c, std::function<void()> fn,
                std::function<void()> failed)
{
    if (c.same() && !p->ending() && !st->sums_step(c)) {
        p->call(c.web(), [p, st, c, fn, failed] { after_sums(p, st, c, fn, failed); }, failed, false);
        return;
    }
    if (const std::function<void()>& end = p->ending() ? failed : fn)
        end();
}

uint8_t walk_code(int err) { return err == ENOENT || err == ENOTDIR ? proto::err::notFound : proto::err::unknown; }

uint8_t walk_why(int err)
{
    namespace f = proto::val::CARD_OP_FAIL;
    return err == ENOENT || err == ENOTDIR ? f::notFound : err == EMFILE ? f::overCap : f::io;
}

uint8_t count_why(uint32_t files)
{
    return files > (uint32_t)proto::fileOpMax ? proto::val::CARD_OP_FAIL::overCap : proto::val::CARD_OP_FAIL::io;
}

}

std::shared_ptr<WebCardJob> WebCards::list(const std::string& dir, uint32_t offset, bool has_rev, uint32_t rev,
                                           uint32_t peer, std::shared_ptr<const Snapshot> snap)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    map(snap);
    queue(c, job, [st, job, c, dir, offset, has_rev, rev, peer, snap] {
        namespace t = proto::tag::CARD_LIST_reply;
        namespace r = proto::tag::CardRow;
        WebCardOps& o = *st->ops;
        std::vector<std::string> parts;
        if (c.foreign(dir))
            return job->fail(proto::err::notFound, "not found");
        if (!c.split(dir, parts))
            return job->fail(proto::err::badValue, split_why(parts));
        if (web_locked(parts))
            return job->fail(proto::err::refused, "locked");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        uint32_t now_rev = st->rev(peer);
        std::shared_ptr<const WebPathMap> map = st->map_for(snap.get());
        {
            WebWalk w(o, root);
            int err = 0;
            int fd = w.dir(parts, parts.size(), err);
            const std::vector<WebEntry>* es = fd >= 0 ? w.entries(fd) : nullptr;
            if (fd < 0 || !es) {
                o.close(root);
                return job->fail(walk_code(err ? err : errno), err ? strerror(err) : "list");
            }
            if (has_rev && rev != now_rev) {
                o.close(root);
                return job->fail(proto::err::staleRev, "card changed");
            }
            std::vector<WebEntry> sorted = *es;
            std::sort(sorted.begin(), sorted.end(), name_less);
            uint32_t total = (uint32_t)sorted.size();
            if (offset > total) {
                o.close(root);
                return job->fail(proto::err::badValue, "refused");
            }
            const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
            LinkWriter head;
            head.u32(t::rev, now_rev).u32(t::total, total).u32(t::offset, offset);
            size_t used = head.size() + 2 * proto::tlvHeaderBytes + 1;
            std::vector<LinkWriter> rows;
            std::vector<std::string> path = parts;
            path.push_back(std::string());
            for (uint32_t i = offset; i < total && rows.size() < (size_t)proto::fileListMax; i++) {
                const WebEntry& e = sorted[i];
                LinkWriter row;
                row.str(r::name, e.name);
                if (e.dir)
                    row.flag(r::dir, true);
                struct stat s;
                if (o.fstatat(fd, e.name.c_str(), &s, AT_SYMLINK_NOFOLLOW) == 0) {
                    if (!e.dir)
                        row.u64(r::size, (uint64_t)s.st_size);
                    row.i64(r::mtime, (int64_t)s.st_mtim.tv_sec * 1000 + s.st_mtim.tv_nsec / 1000000);
                }
                path.back() = e.name;
                uint32_t tr = e.dir ? kNone : web_track(map.get(), snap.get(), c.join(path, path.size()));
                if (tr != kNone)
                    row.u64(r::track, snap->track(tr).id);
                if (web_locked(path, !c.area && !e.dir))
                    row.flag(r::locked, true);
                size_t n = proto::tlvHeaderBytes + row.size();
                if (!rows.empty() && used + n > fill)
                    break;
                used += n;
                rows.push_back(std::move(row));
            }
            LinkWriter body = head;
            body.flag(t::more, offset + rows.size() < total);
            for (const LinkWriter& row : rows)
                body.rec(t::entry, row);
            job->finish(std::move(body));
        }
        o.close(root);
    }, false, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::storage(std::shared_ptr<const Snapshot> snap)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    map(snap);
    auto run = [st, job, c, snap] {
        namespace t = proto::tag::STORAGE_GET_reply;
        namespace sp = proto::tag::StoragePart;
        namespace k = proto::val::STORAGE_KIND;
        WebCardOps& o = *st->ops;
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statvfs v {};
        struct statfs f {};
        if (o.fstatvfs(root, &v) != 0 || o.fstatfs(root, &f) != 0) {
            int e = errno;
            fprintf(stderr, "funeos: web storage %s: %s\n", c.root.c_str(), strerror(e));
            o.close(root);
            return job->fail(proto::err::unknown, "io");
        }
        std::shared_ptr<const WebPathMap> map = st->map_for(snap.get());
        WebSums sums;
        {
            std::lock_guard<std::mutex> l(st->mu);
            sums = st->sums;
        }
        if (!c.key) {
            sums.trash = sums.parts = 0;
            sums.trash_files = sums.part_files = 0;
        }
        uint64_t lists = 0;
        uint32_t list_files = 0;
        std::vector<WebEntry> top;
        if (o.list(root, top))
            for (const WebEntry& e : top)
                if (e.dir && fold_lower(e.name) == "playlists") {
                    int d = o.openat(root, e.name.c_str(), kDirOpen, 0);
                    if (d >= 0) {
                        walk_sum(o, d, 1, lists, list_files);
                        o.close(d);
                    }
                }
        uint64_t total = (uint64_t)v.f_blocks * v.f_frsize, free = (uint64_t)v.f_bavail * v.f_frsize;
        uint64_t used = (uint64_t)(v.f_blocks - std::min(v.f_bfree, v.f_blocks)) * v.f_frsize;
        if (c.area)
            free -= std::min(free, c.need());
        const WebShare sh = map ? map->share[c.area] : WebShare();
        uint64_t known = sh.music + sh.books + lists + sums.lyrics + sums.art + sums.parts + sums.trash;
        LinkWriter body;
        body.u32(t::totalMiB, mib(total)).u32(t::freeMiB, mib(free));
        auto part = [&](uint8_t kind, uint64_t bytes, uint32_t files) {
            LinkWriter w;
            w.u8(sp::kind, kind).u32(sp::mib, mib(bytes)).u32(sp::files, files);
            body.rec(t::part, w);
        };
        part(k::music, sh.music, sh.music_files);
        part(k::books, sh.books, sh.book_files);
        part(k::playlists, lists, list_files);
        part(k::lyrics, sums.lyrics, sums.lyrics_files);
        part(k::art, sums.art, sums.art_files);
        part(k::parts, sums.parts, sums.part_files);
        part(k::trash, sums.trash, sums.trash_files);
        part(k::other, used > known ? used - known : 0, 0);
        WebFs fs = web_fs((long)f.f_type);
        body.u8(t::fs, fs == WebFs::Vfat    ? proto::val::CARD_FS::vfat
                       : fs == WebFs::Exfat ? proto::val::CARD_FS::exfat
                                            : proto::val::CARD_FS::other);
        o.close(root);
        job->finish(std::move(body));
    };
    queue(c, job, [st, job, c, run, p = persist_] {
        after_sums(p, st, c, run, [job] { job->fail(proto::err::busy, "hold"); });
    }, false, false);
    return job;
}


WebCard WebCards::card() const
{
    WebCard c = card_ ? card_() : WebCard();
    c.jail = jail_;
    c.key = key_;
    c.hold = holds_;
    c.append = c.area ? AppendKind::Proven : append_;
    return c;
}

void WebCards::close_fat(bool held)
{
    std::shared_ptr<State> st = st_;
    st->closed = false;
    if (!persist_) {
        st->closed = true;
        return;
    }
    persist_->call([st, held] {
        if (st->fat >= 0)
            st->ops->close(st->fat);
        st->fat = -1;
        st->drop_part();
        st->loaded = false;
        if constexpr (!board::kHasWifi) {
            std::lock_guard<std::mutex> l(st->maps->mu);
            st->maps->map.reset();
        }
        if (held) {
            st->stop_copy();
            st->mine.clear();
            st->walk.reset();
            std::lock_guard<std::mutex> l(st->mu);
            WebTrashSum none;
            none.gen = st->sum.gen + 1;
            st->sum = none;
        }
        st->closed = true;
    });
}

void WebCards::card_hold()
{
    holds_++;
    close_fat(true);
    if (streams_)
        streams_->streams_drop();
}

bool WebCards::card_held()
{
    uint32_t fds;
    {
        std::lock_guard<std::mutex> l(st_->mu);
        fds = st_->fds;
    }
    return st_->closed.load() && !fds && (!streams_ || streams_->streams_dropped());
}

pid_t WebCards::card_holder()
{
    if (!st_->closed.load() || !streams_)
        return persist_ ? persist_->tid() : 0;
    {
        std::lock_guard<std::mutex> l(st_->mu);
        if (st_->fds)
            return getpid();
    }
    return streams_->streams_pid();
}

void WebCards::page_close() { close_fat(false); }

namespace {

int open_dir(WebCardOps& o, int at, const char* name) { return o.openat(at, name, kDirOpen, 0); }

int make_dir(WebCards::State& st, WebCardOps& o, int at, const char* name, bool area = false)
{
    if (int e = new_dir(o, at, name, area))
        return e;
    if (st.fat >= 0 && o.fsync(st.fat) != 0)
        return errno;
    return o.fsync(at) != 0 ? errno : 0;
}

int load_index(WebCards::State& st, WebCardOps& o, int wd)
{
    st.trash.clear();
    st.seen.clear();
    st.counter = 1;
    st.slot_seq = 0;
    st.newest = -1;
    st.slot_size[0] = st.slot_size[1] = 0;
    bool any = false;
    for (int i = 0; i < 2; i++) {
        int fd = o.openat(wd, kWebSlots[i], O_RDONLY | O_NOFOLLOW | O_CLOEXEC, 0);
        if (fd < 0 && errno == ENOENT)
            continue;
        if (fd < 0)
            return errno;
        struct stat sb;
        if (o.fstatat(wd, kWebSlots[i], &sb, AT_SYMLINK_NOFOLLOW) != 0) {
            int e = errno;
            o.close(fd);
            return e;
        }
        st.slot_size[i] = (uint64_t)sb.st_size;
        uint8_t head[kWebSlotHead];
        ssize_t got = o.pread(fd, head, sizeof head, 0);
        if (got < 0) {
            int e = errno;
            o.close(fd);
            return e;
        }
        std::vector<uint8_t> buf(head, head + got);
        uint64_t len = got == (ssize_t)sizeof head ? web_get_le(head + 24, 4) : 0;
        if (got == (ssize_t)sizeof head && memcmp(head, kWebSlotMagic, 8) == 0 && len <= st.slot_size[i] &&
            len <= 2 * kWebTrashBytes) {
            buf.resize(kWebSlotHead + len);
            ssize_t more = len ? o.pread(fd, buf.data() + kWebSlotHead, len, kWebSlotHead) : 0;
            if (more < 0) {
                int e = errno;
                o.close(fd);
                return e;
            }
            buf.resize(kWebSlotHead + (size_t)more);
        }
        o.close(fd);
        uint64_t seq = 0;
        uint32_t counter = 0;
        std::vector<WebTrashEntry> entries;
        std::vector<WebSeen> seen;
        if (!web_slot_parse(buf.data(), buf.size(), seq, counter, entries, &seen) || (any && seq <= st.slot_seq))
            continue;
        any = true;
        st.slot_seq = seq;
        st.counter = std::max<uint32_t>(counter, 1);
        st.trash = std::move(entries);
        st.seen = std::move(seen);
        st.newest = i;
    }
    st.loaded = true;
    return 0;
}

int make_slot(WebCards::State& st, WebCardOps& o, int wd, const std::string& name, uint64_t size)
{
    int fd = o.openat(wd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0644);
    if (fd < 0)
        return errno;
    std::vector<uint8_t> zero(65536, 0);
    int e = 0;
    for (uint64_t at = 0; !e && at < size;) {
        size_t n = (size_t)std::min<uint64_t>(zero.size(), size - at);
        ssize_t w = o.pwrite(fd, zero.data(), n, (off_t)at);
        if (w != (ssize_t)n)
            e = w < 0 ? errno : EIO;
        at += n;
    }
    if (!e && st.fat >= 0 && o.fsync(st.fat) != 0)
        e = errno;
    if (!e && o.fsync(fd) != 0)
        e = errno;
    o.close(fd);
    if (!e && o.fsync(wd) != 0)
        e = errno;
    return e;
}

int replace_slot(WebCards::State& st, WebCardOps& o, int wd, int gd, int t, size_t need)
{
    uint64_t size = std::max<uint64_t>({kWebSlotBytes, st.slot_size[t] * 2, (uint64_t)need * 2});
    size = (size + 0xffff) & ~(uint64_t)0xffff;
    std::string slot = kWebSlots[t], fresh = slot + ".new";
    bool landed = false;
    if (!absent(o, wd, fresh)) {
        int e = sync_rename(o, wd, fresh, gd, st.gone_name(0), &landed);
        if (!landed)
            return e;
        sync_note(e, "trash index", fresh);
    }
    if (int e = make_slot(st, o, wd, fresh, size))
        return e;
    if (!absent(o, wd, slot)) {
        int e = sync_rename(o, wd, slot, gd, st.gone_name(st.slot_size[t]), &landed);
        if (!landed)
            return e;
        sync_note(e, "trash index", slot);
        st.gone_files++;
        st.gone_bytes += st.slot_size[t];
    }
    int e = sync_rename(o, wd, fresh, wd, slot, &landed);
    if (!landed)
        return e;
    sync_note(e, "trash index", slot);
    st.slot_size[t] = size;
    return 0;
}

int write_index(WebCards::State& st, WebCardOps& o, int wd, int gd)
{
    int t = st.newest == 0 ? 1 : 0;
    std::vector<uint8_t> b = web_slot_bytes(st.slot_seq + 1, st.counter, st.trash, st.seen);
    if (st.slot_size[t] < b.size()) {
        if (int e = replace_slot(st, o, wd, gd, t, b.size()))
            return e;
        b = web_slot_bytes(st.slot_seq + 1, st.counter, st.trash, st.seen);
    }
    int fd = o.openat(wd, kWebSlots[t], O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0);
    if (fd < 0)
        return errno;
    ssize_t w = o.pwrite(fd, b.data(), b.size(), 0);
    int e = w == (ssize_t)b.size() ? 0 : w < 0 ? errno : EIO;
    if (!e && o.fsync(fd) != 0)
        e = errno;
    o.close(fd);
    if (e)
        return e;
    st.newest = t;
    st.slot_seq++;
    return 0;
}

struct Trash {
    int web = -1, dir = -1, gone = -1;
    WebCardOps* o = nullptr;
    ~Trash()
    {
        for (int fd : {gone, dir, web})
            if (fd >= 0)
                o->close(fd);
    }
};

int open_trash(WebCards::State& st, WebCardOps& o, const WebCard& c, Trash& t, bool make)
{
    t.o = &o;
    t.web = open_web(o, c);
    if (t.web < 0)
        return errno;
    for (const char* n : {kWebTrashDir, kWebGoneDir})
        if (make && absent(o, t.web, n))
            if (int e = make_dir(st, o, t.web, n))
                return e;
    t.dir = open_dir(o, t.web, kWebTrashDir);
    t.gone = t.dir >= 0 ? open_dir(o, t.web, kWebGoneDir) : -1;
    if (t.dir < 0 || t.gone < 0)
        return errno;
    if (!st.loaded)
        return load_index(st, o, t.web);
    return 0;
}

bool count_tree(WebCardOps& o, int at, const std::string& name, uint64_t& bytes, uint32_t& files, int depth)
{
    struct stat sb;
    if (o.fstatat(at, name.c_str(), &sb, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    if (!S_ISDIR(sb.st_mode)) {
        bytes += (uint64_t)sb.st_size;
        files++;
        return files <= (uint32_t)proto::fileOpMax;
    }
    if (depth > kWebDepthMax)
        return false;
    int d = o.openat(at, name.c_str(), kDirOpen, 0);
    std::vector<WebEntry> es;
    bool ok = d >= 0 && o.list(d, es);
    for (size_t i = 0; ok && i < es.size(); i++)
        ok = count_tree(o, d, es[i].name, bytes, files, depth + 1);
    if (d >= 0)
        o.close(d);
    return ok;
}

}

namespace {

using Sides = std::vector<std::pair<std::string, std::string>>;

struct OpRun {
    WebCards::State& st;
    WebCardOps& o;
    const WebCard& c;
    const WebOpReq& q;
    WebCardJob& job;
    WebWalk& w;
    bool vfat;
    std::string text;
    bool wrote = false;
    std::vector<WebMove> folders = {};
    uint32_t crc = 0;
    bool every = false, apart = false;
    std::function<std::string(const std::vector<WebTrashEntry>& all, size_t first)> given = {};
    std::function<bool(size_t plan)> stays = {};

    uint8_t refuse(uint8_t code, const std::string& t)
    {
        text = t;
        return code;
    }
    void miss(const std::string& path, uint8_t why)
    {
        job.failed++;
        size_t used = 0;
        for (const std::string& f : job.failed_paths)
            used += f.size() + 2 * proto::tlvHeaderBytes + 1;
        if (every || used + path.size() + 2 * proto::tlvHeaderBytes + 1 < (size_t)proto::maxPayload / 2) {
            job.failed_paths.push_back(path);
            job.failed_why.push_back(why);
        }
    }
    void moved(const std::string& from, const std::string& to, bool dir)
    {
        if (dir)
            folders.push_back({from, to});
        job.moved.push_back({from, to});
        job.changed.push_back(abs_of(c, from));
        job.changed.push_back(abs_of(c, to));
        job.count++;
        wrote = true;
    }
    bool dry()
    {
        job.writes = true;
        return q.dry;
    }
    std::vector<std::string> sides(int parent, const std::string& name,
                                   const std::function<bool(const std::string&)>& gone = nullptr);
    void carried(int parent, int to, const std::string& up, const std::string& top, const Sides& done);
    void uncarry(int parent, int to, const std::string& up, const std::string& top, const Sides& done);
    int carry(int parent, int to, const std::string& up, const std::string& top, const Sides& all);
    uint8_t mkdir();
    uint8_t rename();
    uint8_t move();
    uint8_t trash(Trash& t);
    uint8_t restore(Trash& t);
    int dirs(const std::vector<std::string>& parts, size_t n, int& err);
    int relist(const std::string& path, const std::string& source, const std::string& tmp, const M3uRoute& route,
               size_t at, bool& landed, int64_t& grown);
    bool relist_trash(const M3uRoute& route);
    void follow(const M3uRoute& route);
    void lists(int root, const M3uRoute& route);
    void relink(int root);
    void drops();
};

bool trash_locked(const WebTrashEntry& e, const std::vector<std::string>& parts, const std::string& rel, bool card)
{
    if (e.origin != WebOrigin::List)
        return web_locked(parts, card);
    return parts.size() < 2 || fold_lower(parts[0]) != "playlists" || !writable_list(rel) ||
           std::any_of(parts.begin(), parts.end(), [](const std::string& p) { return p[0] == '.'; });
}

bool cue_name(const std::string& name)
{
    size_t dot = name.rfind('.');
    return dot != std::string::npos && fold_lower(name.substr(dot)) == ".cue";
}

size_t side_at(const std::string& name, const std::string& song)
{
    size_t dot = name.rfind('.');
    if (dot == std::string::npos)
        return std::string::npos;
    const std::string stem = song.substr(0, song.rfind('.')), own = fold_lower(name.substr(0, dot));
    if (own == stem || (own == song && cue_name(name)))
        return dot;
    size_t cut = name.rfind('#', dot);
    bool part = cut != std::string::npos && cut + 1 < dot && name.find_first_not_of("0123456789", cut + 1) == dot &&
                fold_lower(name.substr(0, cut)) == stem;
    return part && lyric_ext(name) >= 0 ? cut : std::string::npos;
}

std::string song_key(const std::string& name)
{
    return format_of(name.c_str()) == Format::None ? std::string() : fold_lower(name);
}

std::string song_stem(const std::string& name)
{
    const std::string song = song_key(name);
    return song.substr(0, song.rfind('.'));
}

std::vector<std::string> OpRun::sides(int parent, const std::string& name,
                                      const std::function<bool(const std::string&)>& gone)
{
    std::vector<std::string> out;
    const std::string song = q.sides ? song_key(name) : std::string();
    const std::vector<WebEntry>* es = song.empty() ? nullptr : w.entries(parent);
    std::set<std::string> parts;
    bool shared = false;
    for (size_t i = 0; es && i < es->size(); i++) {
        const WebEntry& x = (*es)[i];
        unsigned char c0 = (unsigned char)x.name[0];
        if (x.dir || x.name == name || (c0 < 0x80 && (char)(c0 >= 'A' && c0 <= 'Z' ? c0 + 32 : c0) != song[0]))
            continue;
        size_t at = side_at(x.name, song);
        if (at == std::string::npos)
            continue;
        if (format_of(x.name.c_str()) != Format::None) {
            shared = shared || !gone || !gone(x.name);
        } else if (lyric_ext(x.name) >= 0 || cue_name(x.name)) {
            out.push_back(x.name);
            if (x.name[at] == '#')
                parts.insert(fold_lower(x.name.substr(0, x.name.rfind('.'))));
        }
    }
    if (shared)
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&](const std::string& n) {
                                     return n.size() != name.size() + 4 || n.compare(0, name.size(), name) != 0 ||
                                            !cue_name(n);
                                 }),
                  out.end());
    for (size_t i = 0; !parts.empty() && i < es->size(); i++) {
        const std::string stem = (*es)[i].dir ? std::string() : song_stem((*es)[i].name);
        if (stem.empty() || !parts.count(stem))
            continue;
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&](const std::string& n) { return fold_lower(n.substr(0, n.rfind('.'))) == stem; }),
                  out.end());
    }
    return out;
}

void OpRun::carried(int parent, int to, const std::string& up, const std::string& top, const Sides& done)
{
    for (const auto& s : done) {
        w.removed(parent, s.first);
        w.added(to, {s.second, false});
        job.changed.push_back(abs_of(c, up + s.first));
        job.changed.push_back(abs_of(c, top + s.second));
        wrote = true;
    }
}

void OpRun::uncarry(int parent, int to, const std::string& up, const std::string& top, const Sides& done)
{
    for (size_t i = done.size(); i-- > 0;) {
        bool back = false;
        int r = sync_rename(o, to, done[i].second, parent, done[i].first, &back, c.area);
        if (back)
            continue;
        fprintf(stderr, "funeos: web move %s back: %s\n", (up + done[i].first).c_str(), strerror(r));
        carried(parent, to, up, top, {done[i]});
    }
}

int OpRun::carry(int parent, int to, const std::string& up, const std::string& top, const Sides& all)
{
    for (size_t i = 0; i < all.size(); i++) {
        bool landed = false;
        int r = sync_rename(o, parent, all[i].first, to, all[i].second, &landed, c.area);
        if (!landed) {
            fprintf(stderr, "funeos: web move %s: %s\n", (up + all[i].first).c_str(), strerror(r));
            uncarry(parent, to, up, top, Sides(all.begin(), all.begin() + (long)i));
            return r;
        }
        sync_note(r, "move", up + all[i].first);
    }
    return 0;
}

uint8_t OpRun::mkdir()
{
    std::vector<std::string> parts;
    if (q.paths.size() != 1 || !c.split(q.paths[0], parts) || parts.empty())
        return refuse(proto::err::badValue, split_why(parts));
    if (web_locked(parts))
        return refuse(proto::err::refused, "locked");
    const std::string& name = parts.back();
    if (!web_name_ok(name, vfat))
        return refuse(proto::err::badValue, "a name the card does not take");
    int err = 0;
    int parent = w.dir(parts, parts.size() - 1, err);
    if (parent < 0)
        return refuse(walk_code(err), strerror(err));
    if (w.taken(parent, name) || !absent(o, parent, name))
        return refuse(proto::err::exists, "exists");
    if (dry())
        return 0;
    if (int e = new_dir(o, parent, name.c_str(), c.area))
        return refuse(io_code(e), io_text(e));
    w.added(parent, {name, true});
    job.count = 1;
    wrote = true;
    job.changed.push_back(abs_of(c, q.paths[0]));
    sync_note((st.fat >= 0 && o.fsync(st.fat) != 0) || o.fsync(parent) != 0 ? errno : 0, "mkdir", q.paths[0]);
    return 0;
}

uint8_t OpRun::rename()
{
    std::vector<std::string> parts;
    if (q.paths.size() != 1 || !c.split(q.paths[0], parts) || parts.empty())
        return refuse(proto::err::badValue, split_why(parts));
    std::vector<std::string> next = parts;
    next.back() = q.to;
    if (web_locked(parts, !c.area) || web_locked(next, !c.area))
        return refuse(proto::err::refused, "locked");
    if (!web_name_ok(q.to, vfat))
        return refuse(proto::err::badValue, "a name the card does not take");
    int err = 0;
    int parent = w.dir(parts, parts.size() - 1, err);
    if (parent < 0)
        return refuse(walk_code(err), strerror(err));
    const std::string name = parts.back();
    const WebEntry* e = w.has(parent, name);
    if (!e)
        return refuse(proto::err::notFound, "not found");
    bool dir = e->dir;
    if (dir && web_locked(next))
        return refuse(proto::err::refused, "locked");
    std::string rel = c.join(parts, parts.size()), to = c.join(next, next.size());
    if (in_use(q.busy, rel) || in_use(q.busy, to))
        return refuse(proto::err::busy, "in use");
    if (q.to == name) {
        job.count = 1;
        return 0;
    }
    Sides with;
    const std::string up = rel.substr(0, rel.size() - name.size());
    const bool same = fold_lower(q.to) == fold_lower(name);
    if (same ? w.has(parent, q.to) != nullptr : w.taken(parent, q.to) || !absent(o, parent, q.to))
        return refuse(proto::err::exists, "exists");
    std::vector<std::string> own = dir || song_stem(q.to).empty() ? std::vector<std::string>() : sides(parent, name);
    const std::string song = song_key(name), bare = name.substr(0, name.rfind('.'));
    std::stable_partition(own.begin(), own.end(),
                          [&](const std::string& n) { return n.compare(0, side_at(n, song), bare) == 0; });
    const bool cue = w.taken(parent, bare + ".cue");
    for (const std::string& n : own) {
        std::string next_name = q.to.substr(0, q.to.rfind('.')) + n.substr(side_at(n, song));
        bool alike = fold_lower(next_name) == fold_lower(n);
        if (next_name == n || (alike && !c.area) || (cue && fold_lower(n) == song + ".cue") ||
            std::any_of(with.begin(), with.end(), [&](const auto& s) {
                return c.area ? s.second == next_name : card_fold(s.second) == card_fold(next_name);
            }))
            continue;
        if (in_use(q.busy, up + n) || in_use(q.busy, up + next_name))
            return refuse(proto::err::busy, "in use");
        if (!web_name_ok(next_name, vfat))
            return refuse(proto::err::badValue, "a name the card does not take");
        if ((!alike && w.taken(parent, next_name)) || !absent(o, parent, next_name))
            return refuse(proto::err::exists, "exists: " + next_name);
        with.push_back({n, next_name});
    }
    bool landed = false;
    if (same) {
        std::string tmp = q.to;
        while (web_units(tmp) + 4 > kWebNameUnits) {
            while (!tmp.empty() && ((uint8_t)tmp.back() & 0xc0) == 0x80)
                tmp.pop_back();
            if (!tmp.empty())
                tmp.pop_back();
        }
        tmp += ".tmp";
        std::vector<std::string> mid = parts;
        mid.back() = tmp;
        if (web_locked(mid))
            return refuse(proto::err::refused, "locked");
        if (w.has(parent, q.to) || w.taken(parent, tmp) || !absent(o, parent, tmp))
            return refuse(proto::err::exists, "exists");
        if (dry())
            return 0;
        int r = carry(parent, parent, up, up, with);
        if (r)
            return refuse(io_code(r), io_text(r));
        r = sync_rename(o, parent, name, parent, tmp, &landed, c.area);
        if (!landed) {
            uncarry(parent, parent, up, up, with);
            return refuse(io_code(r), io_text(r));
        }
        sync_note(r, "rename", rel);
        r = sync_rename(o, parent, tmp, parent, q.to, &landed, c.area);
        if (!landed) {
            bool back = false;
            sync_rename(o, parent, tmp, parent, name, &back, c.area);
            uncarry(parent, parent, up, up, with);
            if (!back) {
                fprintf(stderr, "funeos: web rename %s left as %s: %s\n", rel.c_str(), tmp.c_str(), strerror(r));
                w.removed(parent, name);
                w.added(parent, {tmp, dir});
                moved(rel, up + tmp, dir);
            }
            return refuse(io_code(r), io_text(r));
        }
        sync_note(r, "rename", rel);
    } else {
        if (dry())
            return 0;
        int r = carry(parent, parent, up, up, with);
        if (r)
            return refuse(io_code(r), io_text(r));
        r = sync_rename(o, parent, name, parent, q.to, &landed, c.area);
        if (!landed) {
            uncarry(parent, parent, up, up, with);
            return refuse(io_code(r), io_text(r));
        }
        sync_note(r, "rename", rel);
    }
    carried(parent, parent, up, up, with);
    w.removed(parent, name);
    w.added(parent, {q.to, dir});
    moved(rel, to, dir);
    return 0;
}

std::vector<size_t> songs_first(const std::vector<std::string>& paths)
{
    std::vector<size_t> at(paths.size());
    for (size_t i = 0; i < at.size(); i++)
        at[i] = i;
    std::stable_partition(at.begin(), at.end(), [&](size_t i) { return format_of(paths[i].c_str()) != Format::None; });
    return at;
}

uint8_t OpRun::move()
{
    std::vector<std::string> dest;
    if (q.paths.empty() || !c.split(q.to, dest))
        return refuse(proto::err::badValue, split_why(dest));
    if (web_locked(dest))
        return refuse(proto::err::refused, "locked");
    int err = 0;
    int to = w.dir(dest, dest.size(), err);
    if (to < 0)
        return refuse(walk_code(err), strerror(err));
    std::string top = c.join(dest, dest.size());
    std::vector<bool> inner = nested(q.paths);
    std::set<std::string> along;
    for (size_t i : songs_first(q.paths)) {
        namespace f = proto::val::CARD_OP_FAIL;
        const std::string& path = q.paths[i];
        std::vector<std::string> parts;
        if (!c.split(path, parts) || parts.empty()) {
            miss(path, f::badName);
            continue;
        }
        if (along.count(c.join(parts, parts.size())))
            continue;
        if (web_locked(parts, !c.area) || inner[i]) {
            miss(path, web_locked(parts, !c.area) ? f::locked : f::nested);
            continue;
        }
        int parent = w.dir(parts, parts.size() - 1, err);
        const std::string name = parts.back();
        const WebEntry* e = parent >= 0 ? w.has(parent, name) : nullptr;
        std::string rel = c.join(parts, parts.size());
        std::vector<std::string> target = dest;
        target.push_back(name);
        int why = parent < 0                                   ? walk_why(err)
                  : !e                                         ? f::notFound
                  : parent == to || under(top, rel)            ? f::intoSelf
                  : web_locked(target, !c.area && !e->dir)     ? f::locked
                  : in_use(q.busy, rel)                        ? f::busy
                  : vfat && web_alias_shape(name)              ? f::badName
                  : w.taken(to, name) || !absent(o, to, name)  ? f::exists
                                                               : -1;
        Sides with;
        const std::string up = rel.substr(0, rel.size() - name.size()), down = top.empty() ? top : top + "/";
        std::string stuck = path;
        for (const std::string& n : !e || e->dir ? std::vector<std::string>() : sides(parent, name)) {
            along.insert(up + n);
            with.push_back({n, n});
            if (why >= 0)
                continue;
            why = in_use(q.busy, up + n)                ? f::busy
                  : vfat && web_alias_shape(n)          ? f::badName
                  : w.taken(to, n) || !absent(o, to, n) ? f::exists
                                                        : -1;
            if (why >= 0)
                stuck = up + n;
        }
        if (why >= 0) {
            miss(stuck, (uint8_t)why);
            continue;
        }
        if (dry())
            return 0;
        bool dir = e->dir, landed = false;
        int r = carry(parent, to, up, down, with);
        if (r) {
            miss(path, c.area && r == EEXIST ? f::exists : f::io);
            continue;
        }
        r = sync_rename(o, parent, name, to, name, &landed, c.area);
        if (!landed) {
            uncarry(parent, to, up, down, with);
            fprintf(stderr, "funeos: web move %s: %s\n", rel.c_str(), strerror(r));
            miss(path, c.area && r == EEXIST ? f::exists : f::io);
            continue;
        }
        sync_note(r, "move", rel);
        carried(parent, to, up, down, with);
        w.removed(parent, name);
        w.added(to, {name, dir});
        moved(rel, down + name, dir);
    }
    return 0;
}

int OpRun::dirs(const std::vector<std::string>& parts, size_t n, int& err)
{
    for (size_t i = 0; i < n; i++) {
        int d = w.dir(parts, i + 1, err);
        if (d >= 0)
            continue;
        if (err != ENOENT)
            return -1;
        int up = w.dir(parts, i, err);
        if (up < 0)
            return -1;
        if (!absent(o, up, parts[i])) {
            err = EEXIST;
            return -1;
        }
        if ((err = make_dir(st, o, up, parts[i].c_str(), c.area)) != 0)
            return -1;
        w.added(up, {parts[i], true});
    }
    return w.dir(parts, n, err);
}

uint8_t OpRun::trash(Trash& t)
{
    struct Member {
        int parent = -1;
        std::string name, rel;
    };
    struct Plan {
        WebTrashEntry e;
        std::vector<Member> m;
        std::vector<std::pair<int, std::string>> rmdirs;
        std::string path;
        uint32_t asked = 1;
    };
    std::vector<Plan> plans;
    namespace f = proto::val::CARD_OP_FAIL;
    uint8_t why = f::io;
    auto member = [&](const std::string& path, Member& m, bool& dir, uint64_t& bytes, uint32_t& files) {
        std::vector<std::string> parts;
        why = f::badName;
        if (!c.split(path, parts) || parts.empty())
            return false;
        why = f::locked;
        if (q.origin != WebOrigin::List && web_locked(parts, !c.area))
            return false;
        int err = 0;
        m.parent = w.dir(parts, parts.size() - 1, err);
        m.name = parts.back();
        m.rel = c.join(parts, parts.size());
        const WebEntry* e = m.parent >= 0 ? w.has(m.parent, m.name) : nullptr;
        why = m.parent < 0 ? walk_why(err) : !e ? f::notFound : f::busy;
        if (!e || in_use(q.busy, m.rel))
            return false;
        dir = e->dir;
        if (count_tree(o, m.parent, m.name, bytes, files, 1))
            return true;
        why = count_why(files);
        return false;
    };
    std::set<std::string> planned, held;
    auto pair_cue = [&](Plan& p) {
        const std::string& n = p.m[0].name;
        size_t dot = n.rfind('.');
        std::string stem = fold_lower(n.substr(0, dot)), ext = dot == std::string::npos ? "" : fold_lower(n.substr(dot));
        bool cue = ext == ".cue";
        if (!cue && format_of(n.c_str()) == Format::None)
            return true;
        const std::string up = p.m[0].rel.substr(0, p.m[0].rel.size() - n.size());
        const std::vector<WebEntry>* es = w.entries(p.m[0].parent);
        if (cue && es && std::any_of(es->begin(), es->end(), [&](const WebEntry& x) {
                return !x.dir && song_stem(x.name) == stem && planned.count(up + x.name);
            }))
            return true;
        for (size_t i = 0; es && i < es->size(); i++) {
            const WebEntry& x = (*es)[i];
            size_t xd = x.name.rfind('.');
            if (x.dir || x.name == n || xd == std::string::npos || fold_lower(x.name.substr(0, xd)) != stem)
                continue;
            bool xcue = fold_lower(x.name.substr(xd)) == ".cue";
            if (cue ? xcue || format_of(x.name.c_str()) == Format::None : !xcue)
                continue;
            Member m{p.m[0].parent, x.name, up + x.name};
            why = f::cueSub;
            if (in_use(q.busy, m.rel) || !count_tree(o, m.parent, m.name, p.e.bytes, p.e.files, 1))
                return false;
            p.m.push_back(m);
            p.e.paths.push_back(m.rel);
            return true;
        }
        return true;
    };
    auto belongings = [&](Plan& p) {
        for (size_t k = 0, n = p.m.size(); k < n; k++) {
            const Member of = p.m[k];
            const std::string up = of.rel.substr(0, of.rel.size() - of.name.size());
            auto gone = [&](const std::string& n) {
                return planned.count(up + n) ||
                       std::any_of(p.m.begin(), p.m.end(), [&](const Member& m) { return m.rel == up + n; });
            };
            for (const std::string& s : sides(of.parent, of.name, gone)) {
                Member m{of.parent, s, up + s};
                if (gone(s))
                    continue;
                why = lyric_ext(s) >= 0 ? f::busy : f::cueSub;
                if (in_use(q.busy, m.rel))
                    return false;
                if (!count_tree(o, m.parent, m.name, p.e.bytes, p.e.files, 1)) {
                    why = count_why(p.e.files);
                    return false;
                }
                p.m.push_back(m);
                p.e.paths.push_back(m.rel);
            }
        }
        return true;
    };
    auto leftovers = [&](Plan& p) {
        std::vector<int> seen;
        const size_t top = c.area ? kAreaPrefixLen : 0;
        for (size_t k = 0, n = p.m.size(); k < n; k++) {
            int d = p.m[k].parent;
            std::string up = p.m[k].rel.substr(0, p.m[k].rel.size() - p.m[k].name.size());
            if (up.size() == top || fold_lower(up.substr(top, up.find('/', top) - top)) == "playlists" ||
                std::find(seen.begin(), seen.end(), d) != seen.end())
                continue;
            seen.push_back(d);
            const std::vector<WebEntry>* es = w.entries(d);
            std::vector<Member> extra;
            bool clear = es != nullptr;
            for (size_t i = 0; clear && i < es->size(); i++) {
                const WebEntry& x = (*es)[i];
                if (std::any_of(p.m.begin(), p.m.end(), [&](const Member& m) { return m.parent == d && m.name == x.name; }))
                    continue;
                struct stat sb;
                clear = !x.dir && persist_leftover(x.name) && !in_use(q.busy, up + x.name) &&
                        o.fstatat(d, x.name.c_str(), &sb, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(sb.st_mode);
                extra.push_back({d, x.name, up + x.name});
            }
            std::vector<std::string> parts;
            int err = 0;
            int above = clear && c.split(up.substr(0, up.size() - 1), parts) ? w.dir(parts, parts.size() - 1, err) : -1;
            if (above < 0)
                continue;
            for (const Member& m : extra) {
                if (!count_tree(o, m.parent, m.name, p.e.bytes, p.e.files, 1)) {
                    why = count_why(p.e.files);
                    return false;
                }
                p.m.push_back(m);
                p.e.paths.push_back(m.rel);
            }
            p.rmdirs.push_back({above, parts.back()});
        }
        return true;
    };
    auto hold = [&](const Member& m) {
        const WebEntry* e = m.parent < 0 ? nullptr : w.has(m.parent, m.name);
        if (!e || e->dir)
            return;
        for (const std::string& s : sides(m.parent, m.name))
            held.insert(m.rel.substr(0, m.rel.size() - m.name.size()) + s);
    };
    auto add = [&](const std::vector<std::string>& paths, WebOrigin origin) {
        Plan p;
        p.path = paths.empty() ? std::string() : paths[0];
        p.asked = (uint32_t)paths.size();
        bool dir = false;
        for (const std::string& path : paths) {
            Member m;
            if (!member(path, m, dir, p.e.bytes, p.e.files)) {
                miss(p.path, why);
                job.failed += p.asked - 1;
                hold(m);
                return;
            }
            p.m.push_back(m);
            p.e.paths.push_back(m.rel);
        }
        if ((origin == WebOrigin::File && p.m.size() == 1 && !dir && !pair_cue(p)) ||
            (q.sides && !dir && !belongings(p)) || (q.album && !leftovers(p))) {
            miss(p.path, why);
            job.failed += p.asked - 1;
            hold(p.m[0]);
            return;
        }
        p.e.dir = p.m.size() == 1 && dir;
        p.e.origin = origin;
        p.e.card = c.key;
        for (const Member& m : p.m)
            planned.insert(m.rel);
        plans.push_back(std::move(p));
    };
    if (q.origin == WebOrigin::File) {
        std::shared_ptr<const WebPathMap> map = st.map_for(q.snap.get());
        std::vector<bool> inner = nested(q.paths);
        for (size_t i : songs_first(q.paths)) {
            std::vector<std::string> parts;
            if (inner[i])
                miss(q.paths[i], f::nested);
            else if (!c.split(q.paths[i], parts) || !(planned.count(c.join(parts, parts.size())) ||
                                                      held.count(c.join(parts, parts.size()))))
                add({q.paths[i]},
                    lib_track(map.get(), q.snap.get(), q.paths[i]) != kNone ? WebOrigin::Tracks : WebOrigin::File);
        }
    } else if (apart) {
        for (const std::string& path : q.paths)
            add({path}, q.origin);
    } else {
        add(q.paths, q.origin);
    }
    if (plans.empty())
        return 0;
    size_t first = st.trash.size();
    for (Plan& p : plans) {
        p.e.seq = st.counter++;
        p.e.state = WebState::Intent;
        st.trash.push_back(p.e);
    }
    if (web_slot_bytes(0, 0, st.trash).size() > kWebTrashBytes) {
        st.trash.resize(first);
        return refuse(proto::err::noSpace, "trash full");
    }
    if (dry()) {
        st.trash.resize(first);
        st.counter -= (uint32_t)plans.size();
        return 0;
    }
    if (const std::string no = given ? given(st.trash, first) : std::string(); !no.empty()) {
        st.trash.resize(first);
        return refuse(no == "card full" ? proto::err::noSpace : proto::err::unknown, no);
    }
    if (int e = write_index(st, o, t.web, t.gone)) {
        st.trash.resize(first);
        return refuse(io_code(e), io_text(e));
    }
    std::vector<size_t> landed, stuck;
    for (size_t i = 0; i < plans.size(); i++) {
        Plan& p = plans[i];
        std::string seq = std::to_string(p.e.seq);
        if (stays && stays(i)) {
            miss(p.path, f::io);
            continue;
        }
        int err = absent(o, t.dir, seq) ? 0 : EEXIST;
        bool kept = false;
        if (!err && p.m.size() == 1) {
            bool in = false;
            err = sync_rename(o, p.m[0].parent, p.m[0].name, t.dir, seq, &in);
            if (in)
                sync_note(std::exchange(err, 0), "trash", p.m[0].rel);
        } else if (!err) {
            err = make_dir(st, o, t.dir, seq.c_str());
            int sd = err ? -1 : open_dir(o, t.dir, seq.c_str());
            if (!err && sd < 0)
                err = errno;
            std::vector<size_t> in;
            for (size_t k = 0; !err && k < p.m.size(); k++) {
                bool got = false;
                int r = sync_rename(o, p.m[k].parent, p.m[k].name, sd, std::to_string(k), &got);
                if (got)
                    sync_note(r, "trash", p.m[k].rel);
                else
                    err = r;
                if (got)
                    in.push_back(k);
            }
            for (size_t j = in.size(); err && j-- > 0;) {
                bool back = false;
                sync_rename(o, sd, std::to_string(in[j]), p.m[in[j]].parent, p.m[in[j]].name, &back, c.area);
                kept = kept || !back;
            }
            if (sd >= 0)
                o.close(sd);
            if (err && !kept && !absent(o, t.dir, seq))
                sync_rename(o, t.dir, seq, t.gone, st.gone_name(0));
        }
        if (err) {
            fprintf(stderr, "funeos: web trash %s: %s\n", p.path.c_str(), strerror(err));
            miss(p.path, f::io);
            job.failed += p.asked - 1;
            if (kept)
                stuck.push_back(i);
            continue;
        }
        landed.push_back(i);
    }
    std::vector<WebTrashEntry> keep(st.trash.begin(), st.trash.begin() + (long)first);
    for (size_t i : landed) {
        WebTrashEntry e = plans[i].e;
        e.state = WebState::Done;
        keep.push_back(e);
    }
    for (size_t i : stuck) {
        keep.push_back(plans[i].e);
        for (const Member& m : plans[i].m)
            job.changed.push_back(abs_of(c, m.rel));
    }
    st.trash = keep;
    if (int e = write_index(st, o, t.web, t.gone)) {
        std::vector<WebTrashEntry> left(st.trash.begin(), st.trash.begin() + (long)first);
        for (size_t i : landed) {
            Plan& p = plans[i];
            std::string seq = std::to_string(p.e.seq);
            bool all = true;
            int sd = p.m.size() == 1 ? t.dir : open_dir(o, t.dir, seq.c_str());
            for (size_t k = 0; k < p.m.size(); k++) {
                bool back = false;
                if (sd >= 0)
                    sync_rename(o, sd, p.m.size() == 1 ? seq : std::to_string(k), p.m[k].parent, p.m[k].name, &back,
                                c.area);
                all = all && back;
                if (!back)
                    job.changed.push_back(abs_of(c, p.m[k].rel));
            }
            if (sd >= 0 && sd != t.dir)
                o.close(sd);
            if (all && p.m.size() > 1)
                sync_rename(o, t.dir, seq, t.gone, st.gone_name(0));
            if (!all)
                left.push_back(p.e);
        }
        for (size_t i : stuck)
            left.push_back(plans[i].e);
        st.trash = left;
        return refuse(io_code(e), io_text(e));
    }
    for (size_t i : landed) {
        Plan& p = plans[i];
        for (const Member& m : p.m) {
            w.removed(m.parent, m.name);
            job.trashed.push_back(m.rel);
            job.changed.push_back(abs_of(c, m.rel));
        }
        for (const auto& [above, name] : p.rmdirs) {
            int d = open_dir(o, above, name.c_str());
            std::vector<WebEntry> inside;
            bool bare = d >= 0 && o.list(d, inside) && inside.empty();
            if (d >= 0)
                o.close(d);
            if (!bare)
                continue;
            bool out = false;
            int r = c.area ? drop_empty(o, above, name, out)
                           : sync_rename(o, above, name, t.gone, st.gone_name(0), &out);
            if (!out && c.area && r == ENOTEMPTY)
                continue;
            if (!out) {
                fprintf(stderr, "funeos: web trash folder %s: %s\n", name.c_str(), strerror(r));
                continue;
            }
            sync_note(r, "trash folder", name);
            w.removed(above, name);
            job.more = true;
        }
        job.files += p.e.files;
        job.count += p.asked;
        if (p.e.origin == WebOrigin::List)
            job.lists++;
        wrote = true;
    }
    st.publish(c.key);
    return 0;
}

uint8_t OpRun::restore(Trash& t)
{
    if (q.keyed && q.key != c.key)
        return refuse(proto::err::noCard, "card changed");
    namespace f = proto::val::CARD_OP_FAIL;
    std::vector<uint32_t> gone_ids;
    for (uint32_t id : q.ids) {
        if (w.held() + (size_t)kWebDepthMax > kWebWalkDirs)
            w.reset();
        auto it = std::find_if(st.trash.begin(), st.trash.end(),
                               [&](const WebTrashEntry& e) { return e.seq == id && e.card == c.key; });
        if (it == st.trash.end() || it->state != WebState::Done || it->paths.empty()) {
            bool kept = it != st.trash.end() && (it->state == WebState::Recovered || it->paths.empty());
            miss(it == st.trash.end() || it->paths.empty() ? std::to_string(id) : it->paths[0],
                 kept ? f::recovered : f::notFound);
            continue;
        }
        size_t at = (size_t)(it - st.trash.begin());
        const WebTrashEntry e = *it;
        bool multi = e.paths.size() > 1;
        std::string seq = std::to_string(e.seq);
        int sd = multi ? open_dir(o, t.dir, seq.c_str()) : t.dir;
        int err = sd < 0 ? errno : 0;
        std::vector<size_t> want;
        for (size_t k = 0; !err && k < e.paths.size(); k++)
            if (!multi || !absent(o, sd, std::to_string(k)))
                want.push_back(k);
        bool free = !err && !want.empty();
        uint8_t why = err ? f::io : want.empty() ? f::notFound : f::exists;
        size_t stuck = 0;
        for (size_t k : want) {
            std::vector<std::string> parts;
            int e2 = 0;
            bool shaped = c.split(e.paths[k], parts) && !parts.empty();
            if (shaped && trash_locked(e, parts, e.paths[k], !c.area && !e.dir)) {
                if (free) {
                    why = f::locked;
                    stuck = k;
                }
                free = false;
                continue;
            }
            int parent = shaped ? w.dir(parts, parts.size() - 1, e2) : -1;
            if (parent < 0 ? e2 != ENOENT
                           : (!c.area && w.taken(parent, parts.back())) || !absent(o, parent, parts.back())) {
                if (free && parent < 0 && e2 != ENOTDIR)
                    why = walk_why(e2);
                if (free)
                    stuck = k;
                free = false;
            }
        }
        if (!free) {
            if (sd >= 0 && sd != t.dir)
                o.close(sd);
            miss(e.paths[stuck], why);
            continue;
        }
        if (dry()) {
            if (sd >= 0 && sd != t.dir)
                o.close(sd);
            return 0;
        }
        std::vector<size_t> out;
        for (size_t k : want) {
            std::vector<std::string> parts;
            c.split(e.paths[k], parts);
            int parent = dirs(parts, parts.size() - 1, err);
            if (parent < 0)
                break;
            if (!absent(o, parent, parts.back())) {
                err = EEXIST;
                break;
            }
            bool got = false;
            int r = sync_rename(o, sd, multi ? std::to_string(k) : seq, parent, parts.back(), &got, c.area);
            if (!got) {
                err = r;
                break;
            }
            sync_note(r, "restore", e.paths[k]);
            w.added(parent, {parts.back(), e.dir});
            job.changed.push_back(abs_of(c, e.paths[k]));
            out.push_back(k);
        }
        if (err) {
            for (size_t j = out.size(); j-- > 0;) {
                std::vector<std::string> parts;
                c.split(e.paths[out[j]], parts);
                int e2 = 0;
                int parent = w.dir(parts, parts.size() - 1, e2);
                bool back = false;
                if (parent >= 0)
                    sync_rename(o, parent, parts.back(), sd, multi ? std::to_string(out[j]) : seq, &back);
                if (back)
                    w.removed(parent, parts.back());
            }
            if (multi) {
                WebTrashEntry& live = st.trash[at];
                live.bytes = live.files = 0;
                count_tree(o, t.dir, seq, live.bytes, live.files, 1);
            }
            if (sd >= 0 && sd != t.dir)
                o.close(sd);
            fprintf(stderr, "funeos: web restore %s: %s\n", e.paths[0].c_str(), strerror(err));
            miss(e.paths[0], err == EEXIST ? f::exists : f::io);
            continue;
        }
        if (sd >= 0 && sd != t.dir)
            o.close(sd);
        bool cleared = false;
        if (multi && !absent(o, t.dir, seq)) {
            sync_rename(o, t.dir, seq, t.gone, st.gone_name(0), &cleared);
            if (!cleared)
                fprintf(stderr, "funeos: web restore %s: trash/%s kept\n", e.paths[0].c_str(), seq.c_str());
        }
        gone_ids.push_back(e.seq);
        job.count++;
        job.files += e.files;
        if (e.origin == WebOrigin::List)
            job.lists++;
        wrote = true;
    }
    if (gone_ids.empty())
        return 0;
    st.trash.erase(std::remove_if(st.trash.begin(), st.trash.end(),
                                  [&](const WebTrashEntry& e) {
                                      return e.card == c.key &&
                                             std::find(gone_ids.begin(), gone_ids.end(), e.seq) != gone_ids.end();
                                  }),
                   st.trash.end());
    if (int e = write_index(st, o, t.web, t.gone))
        fprintf(stderr, "funeos: web restore index not written: %s\n", strerror(e));
    st.publish(c.key);
    return 0;
}

bool paths_apart(const std::vector<std::string>& paths)
{
    std::set<std::string> all;
    for (const std::string& p : paths)
        if (!all.insert(card_fold(p)).second)
            return false;
    return std::none_of(all.begin(), all.end(), [&](const std::string& p) {
        for (size_t at = p.rfind('/'); at != std::string::npos && at; at = p.rfind('/', at - 1))
            if (all.count(p.substr(0, at)))
                return true;
        return false;
    });
}

int OpRun::relist(const std::string& path, const std::string& source, const std::string& tmp, const M3uRoute& route,
                  size_t at, bool& landed, int64_t& grown)
{
    landed = false;
    struct stat sb;
    if (stat(path.c_str(), &sb) != 0)
        return 0;
    std::vector<uint8_t> raw;
    if ((size_t)sb.st_size > kListReadMax || !read_file(path, raw, kListReadMax))
        return -1;
    std::string dir = dir_of(source);
    M3u m = m3u_parse(raw, dir, c.root);
    if (!m3u_relink(m, dir, route, at))
        return 0;
    std::vector<uint8_t> out = m3u_bytes(m);
    if (out.size() > kListReadMax) {
        fprintf(stderr, "funeos: web playlist %s not saved: %s\n", source.c_str(), strerror(EFBIG));
        return -1;
    }
    grown = (int64_t)out.size() - (int64_t)raw.size();
    crc = crc32(out.data(), out.size());
    if (write_atomic(path, out.data(), out.size(), tmp, 0644, WriteForm::Synced, &landed))
        return 1;
    fprintf(stderr, "funeos: web playlist %s not saved: %s\n", source.c_str(), strerror(errno));
    return -1;
}

bool OpRun::relist_trash(const M3uRoute& route)
{
    bool any = false;
    for (WebTrashEntry& e : st.trash)
        for (size_t k = 0; e.card == c.key && !e.dir && k < e.paths.size(); k++) {
            std::string dir = dir_of(e.paths[k]);
            if (area_rel(dir + "/"))
                dir.erase(0, kAreaPrefixLen);
            if (!writable_list(e.paths[k]) || fold_lower(dir) != "playlists")
                continue;
            std::string file = c.web() + "/" + kWebTrashDir + "/" + std::to_string(e.seq);
            if (e.paths.size() > 1)
                file += "/" + std::to_string(k);
            bool landed = false;
            int64_t grown = 0;
            relist(file, e.paths[k], c.web() + "/" + kWebListTmp, route, 0, landed, grown);
            if (!landed)
                continue;
            e.bytes = (uint64_t)((int64_t)e.bytes + grown);
            any = true;
        }
    if (any)
        fsync_dir(c.web());
    return any;
}

void OpRun::follow(const M3uRoute& route)
{
    Trash t;
    if (int e = open_trash(st, o, c, t, false)) {
        if (e != ENOENT)
            fprintf(stderr, "funeos: web trash not read, its paths not moved: %s\n", strerror(e));
        return;
    }
    bool relisted = relist_trash(route);
    M3uRoute tops(folders, job.fold);
    std::vector<WebTrashEntry> next = st.trash;
    bool any = false;
    for (WebTrashEntry& e : next) {
        if (e.card != c.key)
            continue;
        std::vector<std::string> paths = e.paths;
        bool hit = false, ok = true;
        for (std::string& p : paths) {
            if (!tops.go(p, true))
                continue;
            hit = true;
            std::vector<std::string> parts;
            ok = ok && c.split(p, parts) && !trash_locked(e, parts, p, !c.area && !e.dir);
        }
        if (!hit)
            continue;
        if (!ok || !paths_apart(paths)) {
            fprintf(stderr, "funeos: web trash %u keeps its place %s\n", e.seq, e.paths[0].c_str());
            continue;
        }
        e.paths = std::move(paths);
        any = true;
    }
    size_t size = any ? web_slot_bytes(0, 0, next, st.seen).size() : 0;
    if (size > kWebTrashBytes && size > web_slot_bytes(0, 0, st.trash, st.seen).size()) {
        fprintf(stderr, "funeos: web trash paths not moved: %s\n", strerror(EFBIG));
        any = false;
    }
    if (any)
        st.trash = std::move(next);
    if (!any && !relisted)
        return;
    if (int e = write_index(st, o, t.web, t.gone))
        fprintf(stderr, "funeos: web trash index not written: %s\n", strerror(e));
    if (relisted)
        st.publish(c.key);
}

void OpRun::relink(int root)
{
    if (job.moved.empty())
        return;
    M3uRoute route(job.moved, job.fold, [this](const std::string& rel) { return m3u_there(abs_of(c, rel)); });
    follow(route);
    lists(root, route);
}

void OpRun::lists(int root, const M3uRoute& route)
{
    std::vector<WebEntry> top;
    if (!o.list(root, top))
        return;
    for (const WebEntry& t : top) {
        if (!t.dir || fold_lower(t.name) != "playlists")
            continue;
        int d = o.openat(root, t.name.c_str(), kDirOpen, 0);
        std::vector<WebEntry> files;
        bool listed = d >= 0 && o.list(d, files);
        if (d >= 0)
            o.close(d);
        if (!listed)
            continue;
        for (const WebEntry& f : files) {
            std::string source = (c.area ? kAreaPrefix : "") + t.name + "/" + f.name, path = abs_of(c, source);
            if (f.dir || !writable_list(source) ||
                std::find(q.cached.begin(), q.cached.end(), m3u_fold(source)) != q.cached.end())
                continue;
            bool landed = false;
            int64_t grown = 0;
            int n = relist(path, source, "", route, route.after(source), landed, grown);
            job.lists += n > 0;
            job.failed += n < 0;
            if (!landed)
                continue;
            job.changed.push_back(path);
            job.wrote[m3u_fold(source)] = crc;
        }
    }
}

void OpRun::drops()
{
    if (q.origin == WebOrigin::List)
        return;
    auto drop = [&](uint32_t t, const std::string& rel) {
        if (t != kNone && std::find(job.drop_tracks.begin(), job.drop_tracks.end(), t) != job.drop_tracks.end())
            return;
        if (t != kNone)
            job.drop_tracks.push_back(t);
        job.drop_paths.push_back(abs_of(c, rel));
    };
    if (!job.trashed.empty()) {
        std::shared_ptr<const WebPathMap> map = st.map_for(q.snap.get());
        for (const std::string& r : job.trashed)
            drop(lib_track(map.get(), q.snap.get(), r), r);
    }
    if ((job.moved.empty() && job.trashed.empty()) || !q.snap || q.queue.empty())
        return;
    std::vector<std::string> rel;
    std::vector<uint8_t> ok;
    if (!q.snap->paths(q.queue, rel, ok))
        return;
    auto hit = [&](const std::string& r) {
        return !moved_to(r, job.moved).empty() ||
               std::any_of(job.trashed.begin(), job.trashed.end(), [&](const std::string& t) { return under(r, t); });
    };
    for (size_t i = 0; i < rel.size(); i++)
        if (ok[i] && hit(rel[i]))
            drop(q.queue[i], rel[i]);
}

uint64_t keep_free(const WebCard& c, uint64_t booked)
{
    return (c.area ? c.need() : (uint64_t)proto::fileReserveBytes) + booked;
}

uint64_t index_growth(const WebCard& c, const WebPlanReq& q)
{
    uint32_t tracks = q.snap && !c.area ? q.snap->tracks() : 0;
    uint64_t files = 0;
    for (const char* n : {kLibFile, kPathsFile}) {
        struct stat sb;
        if (tracks && stat((c.data + "/" + n).c_str(), &sb) == 0)
            files += (uint64_t)sb.st_size;
    }
    return (tracks ? files / tracks : sizeof(LibTrack) + kWebPathRecBytes) * q.files;
}

uint64_t data_short(const WebCard& c, const WebPlanReq& q)
{
    struct statvfs dv {};
    if (c.area || c.data.empty() || statvfs(c.data.c_str(), &dv) != 0)
        return 0;
    uint64_t dfree = (uint64_t)dv.f_bavail * dv.f_frsize, grow = index_growth(c, q);
    uint64_t floor = (c.need ? c.need() : 0) + kWebDataMargin, left = dfree > grow ? dfree - grow : 0;
    return left < floor ? floor - left : 0;
}

void run_op(WebCards::State& st, const WebCard& c, const WebOpReq& q, WebCardJob& job)
{
    namespace k = proto::val::CARD_OP_KIND;
    WebCardOps& o = *st.ops;
    if ((q.op == k::move && c.foreign(q.to)) ||
        std::any_of(q.paths.begin(), q.paths.end(), [&c](const std::string& p) { return c.foreign(p); }))
        return job.fail(proto::err::notFound, "other storage");
    if ((q.op == k::move && !c.inside(q.to, true)) ||
        !std::all_of(q.paths.begin(), q.paths.end(), [&c](const std::string& p) { return c.inside(p); }))
        return job.fail(proto::err::refused, "outside devtest");
    if (!q.dry && q.op != k::mkdir && (st.computer_moved() || st.follows))
        return job.fail(proto::err::busy, "moves");
    if (fw_held(st, c) || (!q.dry && q.op != k::mkdir && st.owed))
        return job.fail(proto::err::busy, "cardfw");
    if (!q.dry && !settle_swap(st, o, c, q.cached))
        return job.fail(proto::err::busy, "moves");
    int root = open_root(o, c, job);
    if (root < 0)
        return;
    struct statfs f {};
    std::string why;
    uint8_t code = 0;
    if (o.fstatfs(root, &f) != 0) {
        fprintf(stderr, "funeos: web card op on %s: fstatfs: %s\n", c.root.c_str(), strerror(errno));
        code = proto::err::unknown;
        why = "io";
    } else if (q.has_rev && q.rev != st.rev(q.peer)) {
        code = proto::err::staleRev;
        why = "card changed";
    } else if (!st.open_fat(c, why)) {
        fprintf(stderr, "funeos: web card op: %s\n", why.c_str());
        code = proto::err::unknown;
        why = "io";
    }
    if (code) {
        o.close(root);
        return job.fail(code, why);
    }
    job.fold = web_fs((long)f.f_type) != WebFs::Other;
    {
        WebWalk w(o, root);
        OpRun r{st, o, c, q, job, w, web_fs((long)f.f_type) == WebFs::Vfat, std::string(), false};
        Trash t;
        int te = q.op == k::trash || q.op == k::restore ? open_trash(st, o, c, t, true) : 0;
        code = te                  ? r.refuse(io_code(te), io_text(te))
               : q.op == k::mkdir   ? r.mkdir()
               : q.op == k::rename  ? r.rename()
               : q.op == k::move    ? r.move()
               : q.op == k::trash   ? r.trash(t)
               : q.op == k::restore ? r.restore(t)
                                    : r.refuse(proto::err::badValue, "refused");
        if (r.wrote)
            st.wrote(q.peer);
        r.relink(root);
        r.drops();
        why = r.text;
    }
    o.close(root);
    if (code)
        return job.fail(code, why);
    job.finish();
}

void run_follow(WebCards::State& st, const WebCard& c, const WebOpReq& q, WebCardJob& job)
{
    WebCardOps& o = *st.ops;
    if (fw_held(st, c))
        return job.fail(proto::err::busy, "cardfw");
    if (!settle_swap(st, o, c, q.cached))
        return job.fail(proto::err::busy, "moves");
    int root = open_root(o, c, job);
    if (root < 0)
        return;
    struct statfs f {};
    if (o.fstatfs(root, &f) != 0) {
        fprintf(stderr, "funeos: mtp moves on %s: fstatfs: %s\n", c.root.c_str(), strerror(errno));
        o.close(root);
        return job.fail(proto::err::unknown, "io");
    }
    job.fold = web_fs((long)f.f_type) != WebFs::Other;
    struct stat sb;
    bool shut = st.fat < 0, trash = !c.area && stat((c.web() + "/" + kWebTrashDir).c_str(), &sb) == 0;
    std::string why;
    if (trash && !st.open_fat(c, why))
        fprintf(stderr, "funeos: mtp moves: %s\n", why.c_str());
    {
        WebWalk w(o, root);
        OpRun r{st, o, c, q, job, w, web_fs((long)f.f_type) == WebFs::Vfat, std::string(), false};
        r.folders = job.moved;
        r.relink(root);
    }
    if (shut && st.fat >= 0)
        o.close(std::exchange(st.fat, -1));
    st.loaded = st.loaded && !shut;
    o.close(root);
    job.finish();
}

}

namespace {

bool seq_name(const std::string& n, uint32_t& v)
{
    if (n.empty() || n.size() > 9 || n.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = (uint32_t)strtoul(n.c_str(), nullptr, 10);
    return true;
}

int scan_gone(WebCards::State& st, WebCardOps& o, int at)
{
    st.gone_files = 0;
    st.gone_bytes = 0;
    st.gone_size.clear();
    std::vector<WebEntry> gone;
    if (!o.list(at, gone))
        return errno ? errno : EIO;
    for (const WebEntry& n : gone) {
        uint64_t bytes = 0;
        uint32_t files = 0;
        struct stat sb;
        int d = n.dir ? o.openat(at, n.name.c_str(), kDirOpen, 0) : -1;
        if (d >= 0) {
            walk_sum(o, d, 1, bytes, files);
            o.close(d);
        } else if (o.fstatat(at, n.name.c_str(), &sb, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(sb.st_mode)) {
            bytes = (uint64_t)sb.st_size;
            files = 1;
        }
        st.gone_size[n.name] = bytes;
        st.gone_bytes += bytes;
        st.gone_files += files;
    }
    return 0;
}

int reconcile(WebCards::State& st, WebCardOps& o, const WebCard& c, Trash& t)
{
    bool dirty = false;
    for (int i = 0; i < 2; i++)
        if (!st.slot_size[i] && absent(o, t.web, kWebSlots[i])) {
            if (int e = make_slot(st, o, t.web, kWebSlots[i], kWebSlotBytes))
                return e;
            st.slot_size[i] = kWebSlotBytes;
        }
    std::vector<WebEntry> names, gone;
    if (!o.list(t.dir, names) || !o.list(t.gone, gone))
        return errno ? errno : EIO;
    uint32_t top = 0, v = 0;
    for (const std::vector<WebEntry>* l : {&names, &gone})
        for (const WebEntry& n : *l)
            if (seq_name(n.name, v))
                top = std::max(top, v);
    if (st.counter <= top) {
        st.counter = top + 1;
        dirty = true;
    }
    for (int i = 0; i < 2; i++) {
        std::string fresh = std::string(kWebSlots[i]) + ".new";
        if (!absent(o, t.web, fresh)) {
            bool landed = false;
            int e = sync_rename(o, t.web, fresh, t.gone, st.gone_name(0), &landed);
            if (!landed)
                return e;
            sync_note(e, "trash index", fresh);
            dirty = true;
        }
    }
    auto present = [&](uint32_t seq) {
        std::string n = std::to_string(seq);
        return std::any_of(names.begin(), names.end(), [&](const WebEntry& e) { return e.name == n; });
    };
    auto hollow = [&](uint32_t seq) {
        int d = open_dir(o, t.dir, std::to_string(seq).c_str());
        std::vector<WebEntry> in;
        bool none = d >= 0 && o.list(d, in) && in.empty();
        if (d >= 0)
            o.close(d);
        return none;
    };
    for (auto it = st.trash.begin(); it != st.trash.end();) {
        if (!present(it->seq)) {
            it = st.trash.erase(it);
            dirty = true;
            continue;
        }
        if (it->paths.size() > 1 && hollow(it->seq)) {
            std::string n = std::to_string(it->seq);
            bool out = false;
            sync_rename(o, t.dir, n, t.gone, st.gone_name(0), &out);
            if (out) {
                names.erase(std::remove_if(names.begin(), names.end(), [&](const WebEntry& e) { return e.name == n; }),
                            names.end());
                it = st.trash.erase(it);
                dirty = true;
                continue;
            }
        }
        if (it->card != c.key) {
            it->card = c.key;
            it->state = WebState::Recovered;
            dirty = true;
        } else if (it->state == WebState::Intent) {
            it->state = WebState::Done;
            if (it->paths.size() > 1) {
                it->bytes = it->files = 0;
                count_tree(o, t.dir, std::to_string(it->seq), it->bytes, it->files, 1);
            }
            dirty = true;
        }
        ++it;
    }
    for (const WebEntry& n : names) {
        if (std::any_of(st.trash.begin(), st.trash.end(), [&](const WebTrashEntry& e) { return std::to_string(e.seq) == n.name; }))
            continue;
        WebTrashEntry e;
        if (!seq_name(n.name, e.seq)) {
            e.seq = st.counter++;
            bool landed = false;
            int r = sync_rename(o, t.dir, n.name, t.dir, std::to_string(e.seq), &landed);
            if (!landed)
                return r;
            sync_note(r, "trash", n.name);
        }
        e.origin = WebOrigin::File;
        e.state = WebState::Recovered;
        e.dir = n.dir;
        e.card = c.key;
        count_tree(o, t.dir, std::to_string(e.seq), e.bytes, e.files, 1);
        st.trash.push_back(e);
        dirty = true;
    }
    if (int e = scan_gone(st, o, t.gone))
        return e;
    size_t need = web_slot_bytes(st.slot_seq + 1, st.counter, st.trash, st.seen).size();
    for (int i = 0; i < 2; i++) {
        int t2 = st.newest == 0 ? 1 : 0;
        if (st.slot_size[t2] / 2 >= need && st.slot_size[1 - t2] / 2 >= need)
            break;
        if (st.slot_size[t2] / 2 < need)
            if (int e = replace_slot(st, o, t.web, t.gone, t2, need * 2))
                return e;
        if (int e = write_index(st, o, t.web, t.gone))
            return e;
        dirty = false;
    }
    if (dirty)
        return write_index(st, o, t.web, t.gone);
    return 0;
}

}

std::shared_ptr<WebCardJob> WebCards::trash_list(uint32_t offset)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, offset] {
        namespace t = proto::tag::TRASH_LIST_reply;
        namespace r = proto::tag::TrashRow;
        WebCardOps& o = *st->ops;
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        o.close(root);
        Trash tr;
        int te = open_trash(*st, o, c, tr, false);
        if (te && te != ENOENT && te != EROFS)
            return job->fail(io_code(te), io_text(te));
        std::vector<const WebTrashEntry*> rows;
        for (const WebTrashEntry& e : st->trash)
            if (!te && e.card == c.key && e.state != WebState::Intent)
                rows.push_back(&e);
        std::sort(rows.begin(), rows.end(), [](const WebTrashEntry* a, const WebTrashEntry* b) { return a->seq > b->seq; });
        uint32_t total = (uint32_t)rows.size();
        if (offset > total)
            return job->fail(proto::err::badValue, "refused");
        const size_t fill = (size_t)proto::maxPayload * proto::pageFillPct / 100;
        LinkWriter body;
        body.u32(t::total, total);
        size_t used = body.size() + 2 * proto::tlvHeaderBytes + 1;
        std::vector<LinkWriter> out;
        for (uint32_t i = offset; i < total && out.size() < (size_t)proto::fileListMax; i++) {
            const WebTrashEntry& e = *rows[i];
            LinkWriter w;
            w.u32(r::id, e.seq).str(r::path, e.paths.empty() ? std::string() : e.paths[0]);
            if (e.dir)
                w.flag(r::dir, true);
            w.u64(r::size, e.bytes).u32(r::files, e.files);
            size_t n = proto::tlvHeaderBytes + w.size();
            if (!out.empty() && used + n > fill)
                break;
            used += n;
            out.push_back(std::move(w));
        }
        body.flag(t::more, offset + out.size() < total);
        for (const LinkWriter& w : out)
            body.rec(t::entry, w);
        job->finish(std::move(body));
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::empty(std::vector<uint32_t> ids, uint64_t key)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, ids, key] {
        WebCardOps& o = *st->ops;
        if (fw_held(*st, c))
            return job->fail(proto::err::busy, "cardfw");
        if (!settle_swap(*st, o, c))
            return job->fail(proto::err::busy, "moves");
        if (key != c.key)
            return job->fail(proto::err::noCard, "card changed");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        o.close(root);
        Trash t;
        if (int e = open_trash(*st, o, c, t, false))
            return job->fail(io_code(e), io_text(e));
        std::vector<uint32_t> moved;
        for (uint32_t id : ids) {
            auto it = std::find_if(st->trash.begin(), st->trash.end(),
                                   [&](const WebTrashEntry& e) { return e.seq == id && e.card == c.key; });
            if (it == st->trash.end() || it->state == WebState::Intent)
                continue;
            uint64_t bytes = it->bytes;
            uint32_t files = it->files;
            bool landed = false;
            int e = sync_rename(o, t.dir, std::to_string(id), t.gone, st->gone_name(bytes), &landed);
            if (!landed) {
                fprintf(stderr, "funeos: web empty trash %u: %s\n", id, strerror(e));
                job->failed++;
                continue;
            }
            sync_note(e, "empty trash", std::to_string(id));
            st->gone_bytes += bytes;
            st->gone_files += files;
            moved.push_back(id);
            job->count++;
            job->files += files;
        }
        st->trash.erase(std::remove_if(st->trash.begin(), st->trash.end(),
                                       [&](const WebTrashEntry& e) {
                                           return e.card == c.key &&
                                                  std::find(moved.begin(), moved.end(), e.seq) != moved.end();
                                       }),
                        st->trash.end());
        int e = moved.empty() ? 0 : write_index(*st, o, t.web, t.gone);
        st->publish(c.key);
        job->more = !st->gone_size.empty();
        if (e) {
            fprintf(stderr, "funeos: web empty trash index not written: %s\n", strerror(e));
            return job->fail(io_code(e), io_text(e));
        }
        job->finish();
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::drain()
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c] {
        WebCardOps& o = *st->ops;
        if (st->hold.load()) {
            job->more = true;
            return job->finish();
        }
        if (fw_held(*st, c))
            return job->fail(proto::err::busy, "cardfw");
        if (!settle_swap(*st, o, c))
            return job->fail(proto::err::busy, "moves");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        o.close(root);
        Trash t;
        int te = open_trash(*st, o, c, t, false);
        std::vector<WebEntry> names;
        if (te && te != ENOENT)
            return job->fail(io_code(te), io_text(te));
        if (!te && !o.list(t.gone, names))
            return job->fail(proto::err::unknown, "io");
        if (names.empty()) {
            st->gone_files = 0;
            st->gone_bytes = 0;
            st->gone_size.clear();
            st->publish(c.key);
            return job->finish();
        }
        SvcTreeStep r = svc_remove_step(o, t.gone, names[0].name, true);
        if (!r.ok) {
            fprintf(stderr, "funeos: web drain %s: not removed\n", names[0].name.c_str());
            return job->fail(proto::err::unknown, "io");
        }
        st->gone_files -= std::min<uint32_t>(st->gone_files, (uint32_t)r.removed);
        if (r.done) {
            auto it = st->gone_size.find(names[0].name);
            if (it != st->gone_size.end()) {
                st->gone_bytes -= std::min(st->gone_bytes, it->second);
                st->gone_size.erase(it);
            }
        }
        if (r.done && names.size() == 1) {
            st->gone_files = 0;
            st->gone_bytes = 0;
            st->gone_size.clear();
        }
        st->publish(c.key);
        job->count = (uint32_t)r.removed;
        job->more = !(r.done && names.size() == 1);
        job->finish();
    }, true, false);
    return job;
}

WebTrashSum WebCards::trash_sum() const
{
    std::lock_guard<std::mutex> l(st_->mu);
    return st_->sum;
}

WebTrashSum WebCards::trash_head() const
{
    std::lock_guard<std::mutex> l(st_->mu);
    const WebTrashSum& s = st_->sum;
    return {s.entries, s.files, s.gone, s.bytes, s.gone_bytes, s.card, {}, s.read, s.gen};
}

void WebCards::set_hold(bool on) { st_->hold = on; }

bool WebCards::drain_held() const { return st_->hold.load(); }

std::shared_ptr<WebCardJob> WebCards::map(std::shared_ptr<const Snapshot> snap)
{
    auto job = std::make_shared<WebCardJob>();
    std::shared_ptr<State> st = st_;
    queue(card(), job, [st, job, snap] {
        st->map_for(snap.get());
        job->finish();
    }, false, false);
    return job;
}

std::shared_ptr<const WebPathMap> WebCards::path_map() const
{
    std::lock_guard<std::mutex> l(st_->maps->mu);
    return st_->maps->map;
}

void WebCards::share_map(const WebCards& o) { st_->maps = o.st_->maps; }

std::shared_ptr<WebOpenJob> WebCards::open_read(const std::string& rel, bool asked)
{
    auto job = std::make_shared<WebOpenJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, rel, asked] {
        WebCardOps& o = *st->ops;
        bool cancel;
        {
            std::lock_guard<std::mutex> l(job->mu);
            cancel = job->cancel;
        }
        if (cancel)
            return job->fail(proto::err::busy, "a newer play");
        std::vector<std::string> parts;
        if (c.foreign(rel))
            return job->fail(proto::err::notFound, "not found");
        if (!c.split(rel, parts) || parts.empty())
            return job->fail(proto::err::badValue, split_why(parts));
        if (asked && web_locked(parts))
            return job->fail(proto::err::refused, "locked");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        int fd = -1, err = 0;
        struct stat s {};
        {
            WebWalk w(o, root);
            int dir = w.dir(parts, parts.size() - 1, err);
            const WebEntry* e = dir >= 0 ? w.has(dir, parts.back()) : nullptr;
            if (dir >= 0 && !e)
                err = ENOENT;
            else if (e && e->dir)
                err = EISDIR;
            else if (e && (fd = o.openat(dir, parts.back().c_str(),
                                         O_RDONLY | O_CLOEXEC | O_NOFOLLOW | (asked || c.area ? O_NONBLOCK : 0), 0)) < 0)
                err = errno;
            else if (fd >= 0 && fstat(fd, &s) != 0)
                err = errno;
            else if (fd >= 0 && !S_ISREG(s.st_mode))
                err = EINVAL;
        }
        o.close(root);
        if (err || fd < 0) {
            if (fd >= 0)
                o.close(fd);
            if (err != ENOENT && err != ENOTDIR)
                fprintf(stderr, "funeos: web stream %s: %s\n", rel.c_str(), strerror(err ? err : EIO));
            return job->fail(walk_code(err ? err : EIO),
                             err == ENOENT || err == ENOTDIR ? "not found" : "card error");
        }
        {
            std::lock_guard<std::mutex> l(st->mu);
            st->streams.push_back(rel);
            st->fds++;
        }
        job->fd = fd;
        job->size = (uint64_t)s.st_size;
        job->finish();
    }, false, false, SongUse::Open);
    return job;
}

void WebCards::close_stream(int fd, const std::string& rel)
{
    close_fd(fd);
    unstream(rel);
}

void WebCards::close_fd(int fd)
{
    if (fd < 0)
        return;
    st_->ops->close(fd);
    std::lock_guard<std::mutex> l(st_->mu);
    st_->fds--;
}

void WebCards::unstream(const std::string& rel)
{
    std::lock_guard<std::mutex> l(st_->mu);
    auto it = std::find(st_->streams.begin(), st_->streams.end(), rel);
    if (it != st_->streams.end())
        st_->streams.erase(it);
}

std::vector<std::string> WebCards::streamed() const { return st_->busy({}); }

std::shared_ptr<WebCardJob> WebCards::op(WebOpReq q)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    bool visible = !q.dry;
    queue(c, job, [st, job, c, q]() mutable {
        q.busy = st->busy(std::move(q.busy));
        run_op(*st, c, q, *job);
    }, true, visible, SongUse::Change);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::follow(std::vector<WebMove> moved, std::vector<std::string> cached)
{
    auto job = std::make_shared<WebCardJob>();
    job->moved = std::move(moved);
    job->fold = true;
    WebOpReq q;
    q.cached = std::move(cached);
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    std::shared_ptr<void> open;
    if (c.area) {
        st->follows++;
        open = std::shared_ptr<void>(nullptr, [st](void*) { st->follows--; });
    }
    queue(c, job, [st, job, c, q, open]() mutable {
        run_follow(*st, c, q, *job);
        open.reset();
    });
    return job;
}

std::shared_ptr<WebCardJob> WebCards::plan(WebPlanReq q)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, q] {
        namespace t = proto::tag::CARD_PLAN_reply;
        WebCardOps& o = *st->ops;
        std::vector<std::string> parts;
        if (c.foreign(q.dir))
            return job->fail(proto::err::notFound, "not found");
        if (!c.split(q.dir, parts))
            return job->fail(proto::err::badValue, split_why(parts));
        if (web_locked(parts))
            return job->fail(proto::err::refused, "locked");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statvfs v {};
        int got = o.fstatvfs(root, &v);
        int e = errno;
        o.close(root);
        if (got != 0) {
            fprintf(stderr, "funeos: web plan on %s: %s\n", c.root.c_str(), strerror(e));
            return job->fail(proto::err::unknown, "io");
        }
        uint64_t cluster = v.f_bsize ? (uint64_t)v.f_bsize : 1, free = (uint64_t)v.f_bavail * v.f_frsize;
        uint64_t meta = ((uint64_t)q.files + q.dirs) * cluster + (c.area ? index_growth(c, q) : 0);
        uint64_t need = q.bytes > UINT64_MAX - meta ? UINT64_MAX : q.bytes + meta;
        uint64_t keep = keep_free(c, q.booked);
        uint64_t room = free > keep ? free - keep : 0;
        uint64_t shortfall = need > room ? need - room : 0;
        uint64_t data = data_short(c, q);
        LinkWriter w;
        w.flag(t::ok, !shortfall && !data).u64(t::free, room).u64(t::shortfall, shortfall).u64(t::dataShortfall, data);
        job->durable = std::max(shortfall, data);
        job->finish(std::move(w));
    }, true, false);
    return job;
}

namespace {

int copy_in(WebCardOps& o, int out, const WebTrashPut& q, uint64_t& bytes)
{
    if (q.from.empty()) {
        ssize_t w = o.pwrite(out, q.text.data(), q.text.size(), 0);
        bytes = q.text.size();
        return w == (ssize_t)q.text.size() ? 0 : w < 0 ? errno : ENOSPC;
    }
    int in = ::open(q.from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        return errno;
    std::vector<uint8_t> buf(65536);
    int e = 0;
    for (bytes = 0; !e;) {
        ssize_t n = o.pread(in, buf.data(), buf.size(), (off_t)bytes);
        if (n <= 0) {
            e = n < 0 ? errno : 0;
            break;
        }
        ssize_t w = o.pwrite(out, buf.data(), (size_t)n, (off_t)bytes);
        e = w == n ? 0 : w < 0 ? errno : ENOSPC;
        bytes += (uint64_t)n;
    }
    ::close(in);
    return e;
}

bool trash_has(WebCards::State& st, WebCardOps& o, const WebCard& c, int dir, const WebTrashPut& q,
               const std::string& rel)
{
    for (const WebTrashEntry& e : st.trash) {
        if (!q.crc || e.card != c.key || e.state != WebState::Done || e.dir || e.bytes != q.size ||
            e.paths != std::vector<std::string>{rel})
            continue;
        int fd = o.openat(dir, std::to_string(e.seq).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
        if (fd < 0)
            continue;
        std::vector<uint8_t> buf(65536);
        uint64_t at = 0;
        uint32_t crc = 0;
        for (ssize_t n; at < q.size && (n = o.pread(fd, buf.data(), buf.size(), (off_t)at)) > 0; at += (uint64_t)n)
            crc = crc32(buf.data(), (size_t)n, crc);
        o.close(fd);
        if (at == q.size && crc == q.crc)
            return true;
    }
    return false;
}

uint8_t trash_put(WebCards::State& st, WebCardOps& o, const WebCard& c, const WebTrashPut& q, const std::string& rel,
                  WebCardJob& job, std::string& why)
{
    Trash t;
    if (int e = open_trash(st, o, c, t, true)) {
        why = io_text(e);
        return io_code(e);
    }
    if (trash_has(st, o, c, t.dir, q, rel))
        return 0;
    WebTrashEntry e;
    e.seq = st.counter++;
    e.origin = q.origin;
    e.card = c.key;
    e.files = 1;
    e.bytes = q.text.size();
    e.paths = {rel};
    st.trash.push_back(e);
    if (web_slot_bytes(0, 0, st.trash).size() > kWebTrashBytes) {
        st.trash.pop_back();
        why = "trash full";
        return proto::err::noSpace;
    }
    const std::string seq = std::to_string(e.seq), part = st.gone_name(0);
    int err = absent(o, t.dir, seq) ? write_index(st, o, t.web, t.gone) : EEXIST;
    bool made = false, landed = false;
    uint64_t bytes = 0;
    if (!err) {
        int fd = o.openat(t.gone, part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0644);
        made = fd >= 0;
        err = made ? copy_in(o, fd, q, bytes) : errno;
        if (!err && c.area)
            err = area_own(fd, 0664);
        if (!err && ((st.fat >= 0 && o.fsync(st.fat) != 0) || o.fsync(fd) != 0))
            err = errno;
        if (made)
            o.close(fd);
    }
    if (!err) {
        int r = sync_rename(o, t.gone, part, t.dir, seq, &landed);
        if (landed)
            sync_note(r, "trash", rel);
        else
            err = r;
    }
    if (landed || !made) {
        st.gone_size.erase(part);
    } else {
        st.gone_size[part] = bytes;
        st.gone_files++;
        st.gone_bytes += bytes;
        job.more = true;
    }
    if (landed) {
        st.trash.back().state = WebState::Done;
        st.trash.back().bytes = bytes;
        job.count = job.files = 1;
    } else {
        st.trash.pop_back();
    }
    if (int r = write_index(st, o, t.web, t.gone))
        fprintf(stderr, "funeos: web trash index not written: %s\n", strerror(r));
    st.publish(c.key);
    if (err) {
        why = io_text(err);
        return err == ENOSPC ? proto::err::unknown : io_code(err);
    }
    return 0;
}

}

std::shared_ptr<WebCardJob> WebCards::put_trash(WebTrashPut q)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, q = std::move(q)]() mutable {
        WebCardOps& o = *st->ops;
        if (fw_held(*st, c))
            return job->fail(proto::err::busy, "cardfw");
        if (!settle_swap(*st, o, c))
            return job->fail(proto::err::busy, "moves");
        if (std::vector<uint8_t> now; q.once && read_file(q.from, now, kListReadMax)) {
            q.size = now.size();
            q.crc = crc32(now.data(), now.size());
        }
        std::vector<std::string> parts;
        if (c.foreign(q.path) || !c.split(q.path, parts) || parts.empty() ||
            (q.origin != WebOrigin::List && web_locked(parts)) || !c.inside(q.path))
            return job->fail(proto::err::badValue, "refused");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statfs f {};
        std::string why;
        bool vfat = o.fstatfs(root, &f) == 0 && web_fs((long)f.f_type) == WebFs::Vfat;
        o.close(root);
        if (!std::all_of(parts.begin(), parts.end(), [vfat](const std::string& p) { return web_name_ok(p, vfat); }))
            return job->fail(proto::err::badValue, "a name the card does not take");
        if (!st->open_fat(c, why))
            return job->fail(proto::err::unknown, why);
        uint8_t code = trash_put(*st, o, c, q, c.join(parts, parts.size()), *job, why);
        if (code)
            return job->fail(code, why);
        job->finish();
    });
    return job;
}

std::shared_ptr<WebCardJob> WebCards::sum()
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c] {
        WebCardOps& o = *st->ops;
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        o.close(root);
        Trash t;
        int e = open_trash(*st, o, c, t, false);
        if (e == ENOENT) {
            st->trash.clear();
            st->loaded = false;
            st->gone_files = 0;
            st->gone_bytes = 0;
            st->gone_size.clear();
        } else if (!e) {
            e = scan_gone(*st, o, t.gone);
        }
        if (e && e != ENOENT)
            return job->fail(io_code(e), io_text(e));
        st->publish(c.key);
        job->finish();
    }, true, false);
    return job;
}

namespace {

int gone_file(WebCards::State& st, WebCardOps& o, const Trash& t, const std::string& n)
{
    struct stat sb;
    if (o.fstatat(t.web, n.c_str(), &sb, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT ? 0 : errno;
    bool landed = false;
    int e = sync_rename(o, t.web, n, t.gone, st.gone_name((uint64_t)sb.st_size), &landed);
    if (!landed)
        return e;
    sync_note(e, "part", n);
    st.gone_files++;
    st.gone_bytes += (uint64_t)sb.st_size;
    st.part_size.erase(n);
    return 0;
}

int gone_part(WebCards::State& st, WebCardOps& o, const Trash& t, const std::string& name)
{
    if (st.copy && st.copy->name == name)
        st.stop_copy();
    st.mine.erase(name);
    for (const char* ext : {kWebPartExt, kWebInfGood, kWebInfNewest, kWebPartCopy})
        if (int e = gone_file(st, o, t, name + ext))
            return e;
    st.parts_sum();
    return 0;
}

int sweep_parts(WebCards::State& st, WebCardOps& o, const WebCard& c, const Trash& t, bool& changed)
{
    std::vector<WebEntry> names;
    if (!o.list(t.web, names))
        return errno ? errno : EIO;
    std::map<std::string, bool> found;
    st.part_size.clear();
    for (const WebEntry& e : names) {
        std::string pn;
        if (e.dir || !web_part_file(e.name, pn))
            continue;
        found[pn] = found[pn] || ends(e.name, kWebPartExt);
        struct stat sb;
        if (o.fstatat(t.web, e.name.c_str(), &sb, AT_SYMLINK_NOFOLLOW) == 0)
            st.part_size[e.name] = (uint64_t)sb.st_size;
    }
    uint32_t page;
    {
        std::lock_guard<std::mutex> l(st.mu);
        page = st.page;
    }
    uint32_t step = page != st.swept, swept = 0, most = 0;
    st.swept = page;
    std::vector<WebSeen> seen;
    for (const auto& [pn, whole] : found) {
        auto was = std::find_if(st.seen.begin(), st.seen.end(), [&](const WebSeen& x) { return x.name == pn; });
        if ((st.part && st.part->name == pn) || (st.copy && st.copy->name == pn)) {
            if (was != st.seen.end())
                seen.push_back(*was);
            continue;
        }
        WebInf g, n;
        bool gv = false, nv = false;
        if (int e = web_inf_read(o, t.web, pn + kWebInfGood, g, gv))
            return e;
        if (int e = web_inf_read(o, t.web, pn + kWebInfNewest, n, nv))
            return e;
        uint64_t card = gv ? g.card : nv ? n.card : c.key;
        uint32_t seq = (uint32_t)std::max(gv ? g.seq : 0, nv ? n.seq : 0);
        uint32_t idle = was != st.seen.end() && was->seq == seq ? was->idle + step : 0;
        if (card != c.key || !whole || idle >= kWebSweepPages) {
            if (int e = gone_part(st, o, t, pn))
                return e;
            log_info("funeos: web part %s swept, %s\n", pn.c_str(),
                     card != c.key ? "another card" : !whole ? "no part" : "not resumed");
            swept++;
            continue;
        }
        most = std::max(most, idle);
        seen.push_back({pn, seq, idle});
    }
    log_info("funeos: web card prep, page %u, %zu parts, %u swept, most idle %u of %u\n", page, found.size(), swept,
             most, kWebSweepPages);
    changed = seen.size() != st.seen.size() ||
              !std::equal(seen.begin(), seen.end(), st.seen.begin(), [](const WebSeen& a, const WebSeen& b) {
                  return a.name == b.name && a.seq == b.seq && a.idle == b.idle;
              });
    st.seen = std::move(seen);
    st.parts_sum();
    return 0;
}

}

std::shared_ptr<WebCardJob> WebCards::prep()
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, p = persist_] {
        WebCardOps& o = *st->ops;
        if (fw_held(*st, c))
            return job->fail(proto::err::busy, "cardfw");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        o.close(root);
        std::string why;
        if (!settle_swap(*st, o, c))
            return job->fail(proto::err::busy, "moves");
        if (uint8_t code = prep_card(*st, o, c, why))
            return job->fail(code, why);
        job->more = !st->gone_size.empty();
        struct statvfs dv {};
        if (!c.area && !c.data.empty() && c.need && statvfs(c.data.c_str(), &dv) == 0) {
            uint64_t r = c.reserve ? c.reserve() : 0, need = c.need() - r;
            job->data_low = (uint64_t)dv.f_bavail * dv.f_frsize < 2 * need + r;
        }
        p->call(c.web(), [p, st, c] { after_sums(p, st, c, {}, {}); }, {}, false);
        job->finish();
    });
    return job;
}

namespace {

bool card_ok(WebCards::State& st, const WebCard& c, WebCardJob& job)
{
    if (fw_held(st, c)) {
        job.fail(proto::err::busy, "cardfw");
        return false;
    }
    if (!c.same()) {
        job.fail(proto::err::noCard, "card changed");
        return false;
    }
    return true;
}

struct PutRun {
    WebCards::State& st;
    WebCardOps& o;
    const WebCard& c;
    const WebPutReq& q;
    WebWalk& w;
    bool vfat = false;
    int parent = -1;
    std::string name, text;
    WebInf good;
    bool have = false;

    uint8_t refuse(uint8_t code, const std::string& t)
    {
        text = t;
        return code;
    }
    uint8_t check(int wd);
};

uint8_t PutRun::check(int wd)
{
    std::vector<std::string> parts;
    if (c.foreign(q.path))
        return refuse(proto::err::notFound, "not found");
    if (!c.split(q.path, parts) || parts.empty())
        return refuse(proto::err::badValue, split_why(parts));
    if (web_locked(parts, !c.area))
        return refuse(proto::err::refused, "locked");
    if (!c.inside(q.path))
        return refuse(proto::err::refused, "outside devtest");
    name = parts.back();
    if (!web_name_ok(name, vfat))
        return refuse(proto::err::badValue, "a name the card does not take");
    if (vfat && q.size > 0xffffffffull)
        return refuse(proto::err::tooBig, "too big for this card");
    int err = 0;
    parent = w.dir(parts, parts.size() - 1, err);
    if (parent < 0)
        return refuse(walk_code(err), strerror(err));
    const WebEntry* e = w.has(parent, name);
    if (q.replace && e) {
        if (e->dir)
            return refuse(proto::err::exists, "exists");
        if (in_use(q.busy, q.path))
            return refuse(proto::err::busy, "in use");
    } else if (w.taken(parent, name) || !absent(o, parent, name)) {
        return refuse(proto::err::exists, "exists");
    }
    std::string pn = web_part_name(q.path, q.size, q.mtime);
    bool valid = false;
    WebInf r;
    if (int e2 = wd < 0 ? 0 : web_inf_read(o, wd, pn + kWebInfGood, r, valid)) {
        fprintf(stderr, "funeos: web upload %s: %s: %s\n", q.path.c_str(), kWebInfGood, strerror(e2));
        return refuse(io_code(e2), "io");
    }
    have = valid && !q.restart && r.path == q.path && r.size == q.size && r.mtime == q.mtime && r.card == c.key &&
           r.build == st.build && !absent(o, wd, pn + kWebPartExt);
    if (have)
        good = r;
    struct statvfs v {};
    if (o.fstatvfs(w.root(), &v) != 0) {
        fprintf(stderr, "funeos: web upload on %s: %s\n", c.root.c_str(), strerror(errno));
        return refuse(proto::err::unknown, "io");
    }
    uint64_t total = (uint64_t)v.f_blocks * v.f_frsize, free = (uint64_t)v.f_bavail * v.f_frsize;
    WebPlanReq one;
    one.files = 1;
    uint64_t need = q.size - (have ? good.offset : 0) + (c.area ? index_growth(c, one) : 0);
    uint64_t keep = keep_free(c, q.booked);
    if (q.size > total)
        return refuse(proto::err::badValue, "bigger than the card");
    if (need > free || free - need < keep)
        return refuse(proto::err::noSpace, "card full");
    if (data_short(c, one))
        return refuse(proto::err::noSpace, "data full");
    return 0;
}

int copy_start(WebCards::State& st, WebCardOps& o, const PutRun& r, const std::string& pn, int wd)
{
    std::string tmp = pn + kWebPartCopy;
    int in = o.openat(wd, (pn + kWebPartExt).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC, 0);
    int out = in >= 0 ? o.openat(wd, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0644)
                      : -1;
    int dir = out >= 0 ? open_web(o, r.c) : -1;
    if (dir < 0) {
        int e = errno;
        for (int fd : {in, out})
            if (fd >= 0)
                o.close(fd);
        return e;
    }
    auto k = std::make_unique<WebCards::State::Copy>();
    k->name = pn;
    k->path = r.q.path;
    k->in = in;
    k->out = out;
    k->dir = dir;
    k->len = r.good.offset;
    k->good = r.good;
    k->buf.resize((size_t)kWebSyncBytes);
    st.copy = std::move(k);
    st.copy_gen++;
    st.copying = true;
    st.part_size[tmp] = 0;
    log_info("funeos: web upload %s: part of another mount, %llu bytes copied first\n", r.q.path.c_str(),
             (unsigned long long)r.good.offset);
    return 0;
}

int open_part(WebCards::State& st, WebCardOps& o, PutRun& r, WebPart& p, int wd, const Trash& t, bool& copy)
{
    const WebPutReq& q = r.q;
    std::string pn = web_part_name(q.path, q.size, q.mtime), file = pn + kWebPartExt;
    p.name = pn;
    p.path = q.path;
    p.size = q.size;
    p.mtime = q.mtime;
    p.replace = q.replace;
    p.key = r.c.key;
    p.build = st.build;
    struct stat sb;
    bool had = o.fstatat(wd, file.c_str(), &sb, AT_SYMLINK_NOFOLLOW) == 0;
    if (!had && errno != ENOENT)
        return errno;
    bool resume = r.have && had && (uint64_t)sb.st_size >= r.good.offset && (uint64_t)sb.st_size <= q.size &&
                  (!r.c.area || sb.st_nlink == 1);
    if (r.have && !resume)
        log_info("funeos: web upload %s: part does not match its good slot, written again\n", q.path.c_str());
    if (resume && r.c.append != AppendKind::Proven && !st.mine.count(pn)) {
        std::string tmp = pn + kWebPartCopy;
        if (o.unlinkat(wd, tmp.c_str(), 0) != 0 && errno != ENOENT)
            return errno;
        st.part_size.erase(tmp);
        st.parts_sum();
        struct statvfs v {};
        uint64_t keep = keep_free(r.c, q.booked);
        uint64_t free = o.fstatvfs(wd, &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
        copy = r.c.append == AppendKind::Copy && r.good.offset > 0 &&
               free >= std::max(r.good.offset, q.size - r.good.offset) + keep;
        if (copy)
            return copy_start(st, o, r, pn, wd);
        log_info("funeos: web upload %s: part of another mount, written again\n", q.path.c_str());
        resume = false;
    }
    if (q.restart || (had && !resume))
        if (int e = gone_part(st, o, t, pn))
            return e;
    WebInf fresh;
    fresh.size = q.size;
    fresh.mtime = q.mtime;
    fresh.card = r.c.key;
    fresh.build = st.build;
    fresh.path = q.path;
    p.hash.reset();
    p.hash.save(fresh.mid.data());
    WebInf last;
    bool newest = false;
    if (int e = web_inf_read(o, wd, pn + kWebInfNewest, last, newest))
        return e;
    p.fd = o.openat(wd, file.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0);
    if (p.fd < 0 && errno == ENOENT) {
        p.fd = o.openat(wd, file.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY, 0644);
        if (p.fd >= 0 && o.fsync(wd) != 0)
            return errno;
    }
    if (p.fd < 0)
        return errno;
    if (o.fstatat(wd, file.c_str(), &sb, AT_SYMLINK_NOFOLLOW) != 0)
        return errno;
    fresh.seq = std::max(newest ? last.seq : 0, r.have ? r.good.seq : 0);
    p.good = p.newest = fresh;
    if (resume) {
        p.good = r.good;
        p.hash.load(r.good.mid.data());
        p.at = r.good.offset;
        p.synced = p.at - p.at % kWebSyncBytes;
        p.newest = p.good;
        p.newest.seq = fresh.seq;
    }
    for (const char* ext : {kWebInfGood, kWebInfNewest}) {
        std::string slot = pn + ext;
        const WebInf& rec = ext == kWebInfGood ? p.good : p.newest;
        if (resume && ext == kWebInfGood)
            continue;
        int e = absent(o, wd, slot) ? web_inf_make(o, wd, st.fat, slot, rec) : web_inf_write(o, wd, slot, rec);
        if (e)
            return e;
        st.part_size[slot] = web_inf_size(q.path.size());
    }
    p.dir = open_web(o, r.c);
    if (p.dir < 0)
        return errno;
    st.part_size[file] = std::max<uint64_t>((uint64_t)sb.st_size, p.at);
    st.parts_sum();
    st.mine.insert(pn);
    return 0;
}

void copy_fail(WebCards::State& st, const WebCard& c, int err)
{
    std::string name = st.copy->name, path = st.copy->path;
    st.stop_copy();
    fprintf(stderr, "funeos: web upload %s: part not copied: %s\n", path.c_str(),
            err > 0 ? strerror(err) : err < 0 ? "short read" : "sum differs");
    if (err == EROFS) {
        st.part_size.erase(name + kWebPartCopy);
        st.parts_sum();
        return;
    }
    Trash t;
    int e = open_trash(st, *st.ops, c, t, true);
    if (!e)
        e = gone_part(st, *st.ops, t, name);
    if (e)
        fprintf(stderr, "funeos: web upload %s: part kept: %s\n", path.c_str(), strerror(e));
}

void copy_done(WebCards::State& st, const WebCard& c)
{
    WebCards::State::Copy& k = *st.copy;
    WebCardOps& o = *st.ops;
    WebHash g;
    g.load(k.good.mid.data());
    uint8_t want[32], got[32];
    if (!g.end(want) || !k.hash.end(got) || !web_same(want, got, sizeof got))
        return copy_fail(st, c, 0);
    int e = (st.fat >= 0 && o.fsync(st.fat) != 0) || o.fsync(k.out) != 0 ? errno : 0;
    o.close(std::exchange(k.out, -1));
    o.close(std::exchange(k.in, -1));
    bool landed = false;
    if (!e)
        e = sync_rename(o, k.dir, k.name + kWebPartCopy, k.dir, k.name + kWebPartExt, &landed);
    if (!landed)
        return copy_fail(st, c, e ? e : EIO);
    sync_note(e, "part", k.name + kWebPartExt);
    st.part_size.erase(k.name + kWebPartCopy);
    st.part_size[k.name + kWebPartExt] = k.len;
    st.parts_sum();
    st.mine.insert(k.name);
    log_info("funeos: web upload %s: %llu bytes copied\n", k.path.c_str(), (unsigned long long)k.len);
    st.stop_copy();
}

void copy_step(const std::shared_ptr<WebCards::State>& st, Persist* p, const WebCard& c, uint32_t gen)
{
    WebCards::State::Copy* k = st->copy.get();
    if (!k || st->copy_gen != gen)
        return;
    WebCardOps& o = *st->ops;
    if (fw_held(*st, c) || !c.same()) {
        log_info("funeos: web upload %s: copy stopped\n", k->path.c_str());
        st->stop_copy();
        return;
    }
    size_t n = (size_t)std::min<uint64_t>(k->buf.size(), k->len - k->at);
    ssize_t got = o.pread(k->in, k->buf.data(), n, (off_t)k->at);
    while (got < 0 && errno == EINTR)
        got = o.pread(k->in, k->buf.data(), n, (off_t)k->at);
    int e = got < 0 ? errno : got == 0 ? -1 : 0;
    for (size_t done = 0; !e && done < (size_t)got;) {
        ssize_t w = o.pwrite(k->out, k->buf.data() + done, (size_t)got - done, (off_t)(k->at + done));
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            e = w < 0 ? errno : EIO;
        else
            done += (size_t)w;
    }
    if (e)
        return copy_fail(*st, c, e);
    k->hash.add(k->buf.data(), (size_t)got);
    uint64_t was = k->at;
    k->at += (uint64_t)got;
    st->part_size[k->name + kWebPartCopy] = k->at;
    if (k->at / kUpdCkStep != was / kUpdCkStep && o.fdatasync(k->out) != 0)
        return copy_fail(*st, c, errno ? errno : EIO);
    if (k->at < k->len) {
        p->call(c.web(), [st, p, c, gen] { copy_step(st, p, c, gen); }, [st, p, gen] {
            if (p->tid() == self_tid() && st->copy_gen == gen)
                st->stop_copy();
        }, false);
        return;
    }
    copy_done(*st, c);
}

}

void WebCards::set_build(uint64_t build) { st_->build = build; }

static bool keep_time(WebCardOps& o, int fd, int64_t mtime)
{
    timespec t[2] = {};
    t[0].tv_sec = t[1].tv_sec = mtime;
    return o.futimens(fd, t) == 0;
}

namespace {

uint8_t prep_card(WebCards::State& st, WebCardOps& o, const WebCard& c, std::string& why)
{
    if (!st.open_fat(c, why)) {
        fprintf(stderr, "funeos: web card prep: %s\n", why.c_str());
        return proto::err::unknown;
    }
    st.loaded = false;
    Trash t;
    int e = open_trash(st, o, c, t, true);
    if (!e)
        e = reconcile(st, o, c, t);
    bool seen = false;
    if (!e)
        e = sweep_parts(st, o, c, t, seen);
    if (!e && !absent(o, t.web, kWebListTmp)) {
        e = gone_file(st, o, t, kWebListTmp);
        seen = true;
    }
    if (!e && seen)
        e = write_index(st, o, t.web, t.gone);
    if (e) {
        fprintf(stderr, "funeos: web card prep: trash: %s\n", strerror(e));
        why = io_text(e);
        return io_code(e);
    }
    st.publish(c.key);
    return 0;
}

struct SwapRun {
    WebCards::State& st;
    WebCardOps& o;
    const WebCard& c;
    WebWalk& w;
    bool vfat = false;
    int err = 0;
    std::vector<std::string> changed = {};

    std::string rel(const std::string& name) const { return (c.area ? kAreaPrefix : "") + name; }
    int parent(const std::string& name, std::vector<std::string>& parts, int& e)
    {
        if (!c.split(rel(name), parts) || parts.empty()) {
            e = EINVAL;
            return -1;
        }
        int d = w.dir(parts, parts.size() - 1, e);
        if (d >= 0 && !w.entries(d)) {
            e = errno ? errno : EIO;
            return -1;
        }
        return d;
    }
    int synced(int d, const std::string& name, int from)
    {
        int fd = o.openat(d, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0), e = 0;
        for (int at : {fd, d, from})
            if (!e && (at < 0 || o.fsync(at) != 0))
                e = errno ? errno : EIO;
        if (fd >= 0)
            o.close(fd);
        return e;
    }
    void rest()
    {
        if (w.held() + 4 * (size_t)kWebDepthMax > kWebWalkDirs)
            w.reset();
    }
    bool gone(int e) const { return e == ENOENT || e == ENOTDIR || e == EINVAL; }
    bool there(const std::string& name)
    {
        std::vector<std::string> parts;
        int e = 0, d = parent(name, parts, e);
        if (d < 0 && !gone(e))
            err = e;
        return d >= 0 && w.has(d, parts.back());
    }
    int move(const std::string& from, const std::string& to, bool dir)
    {
        std::vector<std::string> a, b;
        int e = 0, pa = parent(from, a, e), pb = pa < 0 ? -1 : parent(to, b, e);
        if (pb < 0)
            return e;
        if (!c.area && !absent(o, pb, b.back()))
            return EEXIST;
        bool landed = false;
        e = sync_rename(o, pa, a.back(), pb, b.back(), &landed, c.area);
        if (!landed)
            return e;
        w.removed(pa, a.back());
        w.added(pb, {b.back(), dir});
        if (dir)
            w.reset();
        err = e ? e : err;
        return 0;
    }
    void tidy(const std::string& name)
    {
        std::vector<std::string> parts;
        if (!c.split(rel(name), parts))
            return;
        while (parts.size() > 1) {
            parts.pop_back();
            int e = 0, up = w.dir(parts, parts.size() - 1, e), d = w.dir(parts, parts.size(), e);
            const std::vector<WebEntry>* in = d < 0 ? nullptr : w.entries(d);
            if (up < 0 || !in || !in->empty())
                return;
            bool out = false;
            (void)drop_empty(o, up, parts.back(), out);
            if (!out)
                return;
            w.reset();
        }
    }
};

bool let_go(int e) { return e == EEXIST || e == ENOTDIR || e == EINVAL || e == ENAMETOOLONG || e == ENOTEMPTY; }

int take_back(SwapRun& r, Trash& t, uint32_t seq, const std::string& name)
{
    std::vector<std::string> parts;
    int e = 0;
    if (!r.c.split(r.rel(name), parts) || parts.empty())
        return EINVAL;
    WebOpReq q;
    WebCardJob job;
    OpRun run{r.st, r.o, r.c, q, job, r.w, r.vfat, std::string(), false};
    int d = run.dirs(parts, parts.size() - 1, e);
    if (d < 0)
        return e ? e : EIO;
    if (r.w.taken(d, parts.back()) || !absent(r.o, d, parts.back()))
        return EEXIST;
    bool landed = false;
    e = sync_rename(r.o, t.dir, std::to_string(seq), d, parts.back(), &landed, r.c.area);
    if (!landed || e)
        return e;
    r.changed.push_back(abs_of(r.c, r.rel(name)));
    std::vector<WebTrashEntry>& all = r.st.trash;
    all.erase(std::remove_if(all.begin(), all.end(), [&](const WebTrashEntry& x) { return x.seq == seq; }), all.end());
    if (int i = write_index(r.st, r.o, t.web, t.gone))
        fprintf(stderr, "funeos: web restore index not written: %s\n", strerror(i));
    r.st.publish(r.c.key);
    log_info("funeos: %s back in its place after a cut\n", name.c_str());
    return 0;
}

int settle_song(SwapRun& r, Trash& t, SwapItem& i, bool gone)
{
    const std::string& name = i.pair.from;
    const LogItem& now = i.pair.entry.item;
    std::vector<std::string> parts;
    int e = 0, d = r.parent(name, parts, e);
    if (d < 0 && !r.gone(e))
        return e;
    struct stat st;
    bool kept = r.o.fstatat(t.dir, std::to_string(i.seq).c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
    if (!kept && errno != ENOENT)
        return errno;
    kept = kept && S_ISREG(st.st_mode) && (uint64_t)st.st_size == i.size;
    const WebEntry* at = d < 0 ? nullptr : r.w.has(d, parts.back());
    if (at && at->dir)
        return 0;
    if (at) {
        if (gone)
            return 0;
        if (r.o.fstatat(d, parts.back().c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
            return errno;
        bool old = (uint64_t)st.st_size == i.size && swap_same_time(st.st_mtime, i.mtime, r.vfat);
        bool size = (uint64_t)st.st_size == now.size, same = size && swap_same_time(st.st_mtime, now.mtime, r.vfat);
        i.there = (same && (!old || kept)) || (kept && size && !old);
        i.pair.entry.item.mtime = (int64_t)st.st_mtime;
        return old || i.there ? r.synced(d, parts.back(), t.dir) : 0;
    }
    if (gone) {
        for (int fd : {d, t.dir})
            if (kept && fd >= 0 && r.o.fsync(fd) != 0)
                return errno;
        i.there = kept;
        if (kept && i.pair.entry.kind == LogKind::File)
            r.tidy(name);
        return 0;
    }
    e = !kept || e == ENOTDIR || e == EINVAL ? 0 : take_back(r, t, i.seq, name);
    if (e && let_go(e))
        fprintf(stderr, "funeos: %s stays in the trash: %s\n", name.c_str(), strerror(e));
    return let_go(e) ? 0 : e;
}

int settle_names(SwapRun& r, std::vector<SwapItem>& items)
{
    for (SwapItem& i : items) {
        const LogPair& p = i.pair;
        r.rest();
        bool to = r.there(p.to), mid = !i.mid.empty() && r.there(i.mid), from = r.there(p.from);
        if (r.err)
            return r.err;
        if (mid && !to) {
            int e = r.move(i.mid, p.to, p.dir);
            to = !e;
            if (e && r.move(i.mid, p.from, p.dir) != 0)
                return e;
        }
        i.there = to && !from;
        if (i.there)
            r.tidy(p.from);
        if (r.err)
            return r.err;
    }
    return 0;
}

int settle_lost(SwapRun& r, Trash& t, CardSwap& w)
{
    std::vector<WebTrashEntry> all = r.st.trash;
    std::sort(all.begin(), all.end(), [](const WebTrashEntry& a, const WebTrashEntry& b) { return a.seq > b.seq; });
    for (const WebTrashEntry& e : all) {
        std::string name = e.paths.size() == 1 ? e.paths[0] : std::string();
        if (name.empty() || e.dir || (r.c.area && !area_rel(name)))
            continue;
        name.erase(0, r.c.area ? kAreaPrefixLen : 0);
        LogRec x;
        LogEntry was;
        std::vector<std::string> parts;
        r.rest();
        int err = 0, d = r.parent(name, parts, err);
        if (d < 0 && !r.gone(err))
            return err;
        if ((d >= 0 && r.w.has(d, parts.back())) || (d < 0 && err != ENOENT) ||
            !w.log().find(w.storage(), LogKind::File, hash64(name), x) || x.tomb || !log_parse(x.entry, was) ||
            (was.item.flags & kLogGone) || was.item.size != e.bytes)
            continue;
        int back = take_back(r, t, e.seq, name);
        if (!let_go(back))
            return back;
    }
    return -1;
}

void swap_lists(WebCards::State& st, WebCardOps& o, const WebCard& c, WebWalk& w, int root, bool vfat,
                const std::vector<SwapItem>& items, const std::vector<std::string>& cached, WebCardJob& job)
{
    WebOpReq q;
    q.cached = cached;
    OpRun run{st, o, c, q, job, w, vfat, std::string(), false};
    const std::string head = c.area ? kAreaPrefix : "";
    for (const SwapItem& i : items)
        if (i.there)
            run.moved(head + i.pair.from, head + i.pair.to, i.pair.dir);
    run.relink(root);
}

bool settle_swap(WebCards::State& st, WebCardOps& o, const WebCard& c, const std::vector<std::string>& cached)
{
    CardSwap* s = st.swap;
    SwapState was = s ? s->state() : SwapState::None;
    if (was == SwapState::None || was == SwapState::Placed)
        return true;
    WebCardJob job;
    int root = card_ok(st, c, job) ? open_root(o, c, job) : -1;
    if (root < 0) {
        s->set(was == SwapState::Unknown ? was : SwapState::Open);
        return false;
    }
    SwapRecord rec;
    int got = s->look(c.dir, rec);
    if (!got) {
        o.close(root);
        s->set(SwapState::None);
        s->log().swapped(s->storage(), false);
        return true;
    }
    s->set(SwapState::Settling);
    std::string why;
    struct statfs f {};
    Trash t;
    int e = got < 0 ? EIO : got == 2 && !s->ready() ? EBUSY : o.fstatfs(root, &f) != 0 ? errno : 0;
    uint8_t code = e ? io_code(e) : prep_card(st, o, c, why);
    if (!e && !code)
        e = open_trash(st, o, c, t, true);
    bool ok = !e && !code, vfat = web_fs((long)f.f_type) == WebFs::Vfat, moved = false;
    if (ok) {
        WebWalk w(o, root);
        SwapRun r{st, o, c, w, vfat};
        if (got == 2) {
            e = settle_lost(r, t, *s);
            if (e < 0)
                s->bad(c.dir);
            e = std::max(e, 0);
        } else if (rec.kind == SwapKind::Names) {
            e = settle_names(r, rec.items);
        } else {
            for (size_t k = 0; k < rec.items.size() && !e; k++)
                e = settle_song(r, t, rec.items[k], rec.kind == SwapKind::Gone);
        }
        e = e ? e : r.err;
        job.fold = web_fs((long)f.f_type) != WebFs::Other;
        if (!e && got == 1 && rec.kind == SwapKind::Names)
            swap_lists(st, o, c, w, root, vfat, rec.items, cached, job);
        moved = !r.changed.empty() || !job.moved.empty();
        s->moved(r.changed);
        s->moved(job.changed);
        ok = !e;
    }
    o.close(root);
    if (!ok) {
        const std::string name = rec.items.empty() ? std::string() : rec.items[0].pair.from;
        s->note(name, e ? io_text(e) : why);
        fprintf(stderr, "funeos: %s not settled after a cut: %s\n", name.c_str(), e ? strerror(e) : why.c_str());
        s->set(SwapState::Open);
        return false;
    }
    s->note("", "");
    bool some = got == 1 && std::any_of(rec.items.begin(), rec.items.end(), [](const SwapItem& i) { return i.there; });
    if (!some)
        return s->clear(c.dir, moved);
    bool names = rec.kind == SwapKind::Names;
    s->placed(std::move(rec), moved);
    if (!names && s->entries() == 0)
        return s->clear(c.dir, moved);
    return true;
}

}

std::shared_ptr<WebCardJob> WebCards::settle(std::vector<std::string> cached)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    CardSwap* s = st->swap;
    if (!s || c.root.empty() || !c.key || !persist_) {
        job->fail(proto::err::noCard, "no card");
        return job;
    }
    (void)s->settling();
    auto open = [s] {
        if (s->state() == SwapState::Settling)
            s->set(SwapState::Open);
    };
    persist_->call(
        c.web(),
        [st, job, c, cached = std::move(cached), open] {
            bool ok = settle_swap(*st, *st->ops, c, cached);
            open();
            if (!ok)
                return job->fail(proto::err::busy, "moves");
            job->finish();
        },
        [job, open] {
            open();
            job->fail(proto::err::busy, "hold");
        });
    return job;
}

std::shared_ptr<WebCardJob> WebCards::close_swap()
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c] {
        CardSwap* s = st->swap;
        if (!s || s->state() != SwapState::Placed || !card_ok(*st, c, *job))
            return job->fail(proto::err::busy, "moves");
        if (!s->clear(c.dir, s->relist()))
            return job->fail(proto::err::unknown, "io");
        job->finish();
    });
    return job;
}

std::shared_ptr<WebCardJob> WebCards::shift(SwapRecord rec, WebOpReq q,
                                            std::function<std::string(const SwapItem&)> before)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, rec = std::move(rec), q = std::move(q), before = std::move(before)]() mutable {
        namespace f = proto::val::CARD_OP_FAIL;
        WebCardOps& o = *st->ops;
        CardSwap* s = st->swap;
        q.busy = st->busy(std::move(q.busy));
        if (!s || !card_ok(*st, c, *job))
            return job->fail(proto::err::busy, "moves");
        if (st->computer_moved() || st->follows || st->owed || !settle_swap(*st, o, c) || s->open())
            return job->fail(proto::err::busy, "moves");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statfs fs {};
        std::string why;
        if (o.fstatfs(root, &fs) != 0 || !st->open_fat(c, why)) {
            o.close(root);
            return job->fail(proto::err::unknown, why.empty() ? "io" : why);
        }
        bool vfat = web_fs((long)fs.f_type) == WebFs::Vfat, stuck = false;
        job->fold = web_fs((long)fs.f_type) != WebFs::Other;
        {
            WebWalk w(o, root);
            SwapRun r{*st, o, c, w, vfat};
            OpRun op{*st, o, c, q, *job, w, vfat, std::string(), false};
            op.every = true;
            std::vector<std::string> failed;
            auto below = [&](const std::string& name) {
                return std::any_of(failed.begin(), failed.end(), [&](const std::string& p) { return under(name, p); });
            };
            auto left = [&](const SwapItem& i, uint8_t code) {
                op.miss(i.pair.from, code);
                if (i.pair.dir)
                    failed.insert(failed.end(), {i.pair.from, i.pair.to});
            };
            auto can = [&](SwapItem& i) {
                std::vector<std::string> a, b;
                int e = 0, d = r.parent(i.pair.from, a, e), n = 0;
                const WebEntry* at = d < 0 ? nullptr : w.has(d, a.back());
                if (!at && (d >= 0 || r.gone(e)))
                    return -1;
                if (!at)
                    return (int)f::io;
                if (at->dir != i.pair.dir || below(i.pair.from) || below(i.pair.to))
                    return (int)f::exists;
                if (!c.split(r.rel(i.pair.to), b) || web_locked(a) || web_locked(b) ||
                    !std::all_of(b.begin(), b.end(), [vfat](const std::string& n) { return web_name_ok(n, vfat); }))
                    return (int)f::badName;
                if (in_use(q.busy, r.rel(i.pair.from)) || in_use(q.busy, r.rel(i.pair.to)))
                    return (int)f::busy;
                int p = r.parent(i.pair.to, b, n);
                if (p < 0)
                    return n == ENOENT ? 0 : (int)f::exists;
                struct stat x, y;
                bool found = o.fstatat(p, b.back().c_str(), &y, AT_SYMLINK_NOFOLLOW) == 0;
                bool same = found && o.fstatat(d, a.back().c_str(), &x, AT_SYMLINK_NOFOLLOW) == 0 &&
                            x.st_ino == y.st_ino && x.st_dev == y.st_dev;
                if (w.has(p, b.back()) || (found && !same))
                    return (int)f::exists;
                if (same) {
                    i.mid = i.pair.to + ".tmp";
                    if (web_units(b.back()) + 4 > kWebNameUnits || r.there(i.mid))
                        return (int)f::badName;
                }
                return before && !before(i).empty() ? (int)f::busy : 0;
            };
            std::vector<SwapItem> go;
            for (SwapItem& i : rec.items) {
                r.rest();
                int code = can(i);
                if (code > 0 || (code < 0 && i.pair.theirs))
                    left(i, code > 0 ? (uint8_t)code : f::notFound);
                else if (!code)
                    go.push_back(std::move(i));
            }
            rec.items = std::move(go);
            if (!rec.items.empty() && !(why = s->write(c.dir, rec)).empty()) {
                o.close(root);
                return job->fail(why == "card full" ? proto::err::noSpace : proto::err::unknown, why);
            }
            for (SwapItem& i : rec.items) {
                std::vector<std::string> b;
                int e = 0;
                r.rest();
                if (below(i.pair.from) || below(i.pair.to))
                    e = ENOENT;
                else if (c.split(r.rel(i.pair.to), b) && op.dirs(b, b.size() - 1, e) >= 0)
                    e = r.move(i.pair.from, i.mid.empty() ? i.pair.to : i.mid, i.pair.dir);
                else
                    e = e ? e : EIO;
                if (!e && !i.mid.empty() && (e = r.move(i.mid, i.pair.to, i.pair.dir)) != 0)
                    stuck = r.move(i.mid, i.pair.from, i.pair.dir) != 0 || stuck;
                i.there = !e;
                if (e) {
                    fprintf(stderr, "funeos: sync rename %s: %s\n", i.pair.from.c_str(), strerror(e));
                    left(i, e == EEXIST ? f::exists : f::io);
                } else {
                    r.tidy(i.pair.from);
                }
            }
            stuck = stuck || r.err;
            if (!stuck && !rec.items.empty())
                swap_lists(*st, o, c, w, root, vfat, rec.items, q.cached, *job);
        }
        o.close(root);
        if (rec.items.empty())
            return job->finish();
        if (stuck) {
            s->set(SwapState::Open);
            return job->fail(proto::err::unknown, "io");
        }
        st->wrote(q.peer);
        if (std::none_of(rec.items.begin(), rec.items.end(), [](const SwapItem& i) { return i.there; })) {
            (void)s->clear(c.dir, false);
            return job->finish();
        }
        s->moved(job->changed);
        s->placed(std::move(rec), true);
        job->finish();
    }, true, true, SongUse::Change);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::remove(SwapRecord rec, WebOpReq q,
                                             std::function<std::string(SwapItem&)> before)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, rec = std::move(rec), q = std::move(q), before = std::move(before)]() mutable {
        namespace f = proto::val::CARD_OP_FAIL;
        WebCardOps& o = *st->ops;
        CardSwap* s = st->swap;
        q.busy = st->busy(std::move(q.busy));
        if (!s || !card_ok(*st, c, *job))
            return job->fail(proto::err::busy, "moves");
        if (st->computer_moved() || st->follows || st->owed || !settle_swap(*st, o, c) || s->open())
            return job->fail(proto::err::busy, "moves");
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statfs fs {};
        std::string why;
        Trash t;
        int e = o.fstatfs(root, &fs) != 0 ? errno : !st->open_fat(c, why) ? EIO : open_trash(*st, o, c, t, true);
        if (e) {
            o.close(root);
            return job->fail(io_code(e), io_text(e));
        }
        const bool vfat = web_fs((long)fs.f_type) == WebFs::Vfat;
        uint8_t code = 0;
        unsynced = 0;
        {
            WebWalk w(o, root);
            SwapRun r{*st, o, c, w, vfat};
            OpRun op{*st, o, c, q, *job, w, vfat, std::string(), false};
            op.every = op.apart = true;
            std::vector<std::pair<std::string, uint8_t>> out;
            auto left = [&](const SwapItem& i, uint8_t x) {
                op.miss(i.pair.from, x);
                if (i.with.empty())
                    out.push_back({i.pair.from, x});
            };
            std::vector<SwapItem> can;
            for (SwapItem& i : rec.items) {
                std::vector<std::string> parts;
                r.rest();
                int n = 0, d = r.parent(i.pair.from, parts, n);
                const WebEntry* at = d < 0 ? nullptr : w.has(d, parts.back());
                const std::string rel = r.rel(i.pair.from), no = before(i);
                if (no == "page closed" || no == "hold") {
                    o.close(root);
                    return job->fail(proto::err::busy, no);
                }
                if (!at || at->dir || !c.inside(rel))
                    left(i, !at && d < 0 && !r.gone(n) ? f::io : f::notFound);
                else if (no == "in use" || in_use(q.busy, rel))
                    left(i, f::busy);
                else if (!no.empty())
                    left(i, f::notFound);
                else
                    can.push_back(std::move(i));
            }
            rec.items.clear();
            for (SwapItem& i : can) {
                auto x = std::find_if(out.begin(), out.end(), [&](const auto& p) {
                    return !i.with.empty() && (p.first == i.with || dir_of(p.first) + "/" == i.with);
                });
                if (x != out.end()) {
                    left(i, x->second);
                    continue;
                }
                q.paths.push_back(r.rel(i.pair.from));
                rec.items.push_back(std::move(i));
            }
            op.given = [&](const std::vector<WebTrashEntry>& all, size_t first) {
                std::vector<SwapItem> go;
                for (size_t k = 0; k < rec.items.size() && first < all.size(); k++) {
                    if (all[first].paths != std::vector<std::string>{q.paths[k]})
                        continue;
                    go.push_back(rec.items[k]);
                    go.back().seq = all[first++].seq;
                }
                rec.items = std::move(go);
                return s->write(c.dir, rec);
            };
            op.stays = [&](size_t k) {
                const std::string& with = rec.items[k].with;
                const std::vector<std::string>& no = job->failed_paths;
                return !with.empty() && std::any_of(no.begin(), no.end(), [&](const std::string& p) {
                    const std::string name = log_rel(p);
                    return name == with || (rec.items[k].pair.from != name && dir_of(name) + "/" == with);
                });
            };
            if (!rec.items.empty())
                code = op.trash(t);
            why = op.text;
            for (SwapItem& i : rec.items) {
                const std::string rel = r.rel(i.pair.from);
                i.there = std::find(job->trashed.begin(), job->trashed.end(), rel) != job->trashed.end();
                r.rest();
                if (i.there && i.pair.entry.kind == LogKind::File)
                    r.tidy(i.pair.from);
            }
            op.drops();
        }
        o.close(root);
        if (s->state() != SwapState::Running)
            return code ? job->fail(code, why) : job->finish();
        st->wrote(q.peer);
        if (code || unsynced) {
            const bool synced = !unsynced;
            s->set(SwapState::Open);
            if (synced)
                (void)settle_swap(*st, o, c);
            return job->fail(code ? code : (uint8_t)proto::err::unknown, code ? why : "io");
        }
        if (std::none_of(rec.items.begin(), rec.items.end(), [](const SwapItem& i) { return i.there; })) {
            (void)s->clear(c.dir, false);
            return job->finish();
        }
        s->placed(std::move(rec), false);
        if (s->entries() == 0)
            (void)s->clear(c.dir, false);
        job->finish();
    }, true, true, SongUse::Change);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::retime(const std::string& rel, WebKeep keep)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, rel, keep = std::move(keep)] {
        WebCardOps& o = *st->ops;
        int root = card_ok(*st, c, *job) ? open_root(o, c, *job) : -1;
        if (root < 0)
            return job->fail(proto::err::busy, "card");
        o.close(root);
        std::string why = keep.before ? keep.before(0) : std::string();
        if (!why.empty())
            return job->fail(proto::err::busy, why);
        std::vector<std::string> up;
        web_split(rel, up);
        const std::string name = up.empty() ? std::string() : up.back();
        const size_t cut = rel.rfind('/');
        int at = name.empty() ? -1 : open_under(o, c.root, cut == std::string::npos ? std::string() : rel.substr(0, cut));
        int fd = at < 0 ? -1 : o.openat(at, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
        struct stat sb;
        bool ok = fd >= 0 && keep_time(o, fd, keep.mtime) && o.fsync(fd) == 0 && fstat(fd, &sb) == 0;
        int e = errno;
        for (int d : {fd, at})
            if (d >= 0)
                o.close(d);
        if (!ok)
            return job->fail(io_code(e), io_text(e));
        if (keep.after && !keep.after((int64_t)sb.st_mtime))
            return job->fail(proto::err::unknown, "not entered");
        job->changed.push_back(c.root + "/" + rel);
        job->finish();
    }, true, true, SongUse::Change);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_check(WebPutReq q)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, q]() mutable {
        WebCardOps& o = *st->ops;
        q.busy = st->busy(std::move(q.busy));
        if (!card_ok(*st, c, *job))
            return;
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statfs f {};
        int wd = open_web(o, c);
        uint8_t code = 0;
        std::string text;
        if (o.fstatfs(root, &f) != 0 || (wd < 0 && errno != ENOENT)) {
            fprintf(stderr, "funeos: web upload check on %s: %s\n", c.root.c_str(), strerror(errno));
            code = proto::err::unknown;
            text = "io";
        } else {
            WebWalk w(o, root);
            PutRun r{*st, o, c, q, w, web_fs((long)f.f_type) == WebFs::Vfat};
            code = r.check(wd);
            text = r.text;
            job->offset = r.have ? r.good.offset : 0;
        }
        if (wd >= 0)
            o.close(wd);
        o.close(root);
        if (code)
            return job->fail(code, text);
        job->finish();
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_open(WebPutReq q, std::shared_ptr<WebPart> part)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, q, part, p = persist_]() mutable {
        WebCardOps& o = *st->ops;
        q.busy = st->busy(std::move(q.busy));
        if (part->closed.load())
            return job->fail(proto::err::busy, "ended");
        if (!card_ok(*st, c, *job))
            return;
        if (st->copy) {
            job->copy = true;
            return job->fail(proto::err::busy, "preparing");
        }
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        struct statfs f {};
        std::string why;
        uint8_t code = 0;
        bool copy = false;
        if (o.fstatfs(root, &f) != 0) {
            fprintf(stderr, "funeos: web upload on %s: fstatfs: %s\n", c.root.c_str(), strerror(errno));
            code = proto::err::unknown;
            why = "io";
        } else if (!st->open_fat(c, why)) {
            fprintf(stderr, "funeos: web upload: %s\n", why.c_str());
            code = proto::err::unknown;
            why = "io";
        }
        Trash t;
        int te = code ? 0 : open_trash(*st, o, c, t, true);
        if (te) {
            code = io_code(te);
            why = io_text(te);
        }
        if (!code) {
            WebWalk w(o, root);
            PutRun r{*st, o, c, q, w, web_fs((long)f.f_type) == WebFs::Vfat};
            code = r.check(t.web);
            why = r.text;
            int e = code ? 0 : open_part(*st, o, r, *part, t.web, t, copy);
            if (e) {
                fprintf(stderr, "funeos: web upload %s: %s\n", q.path.c_str(), strerror(e));
                code = io_code(e);
                why = io_text(e);
            }
        }
        o.close(root);
        if (copy && !code) {
            uint32_t gen = st->copy_gen;
            p->call(c.web(), [st, p, c, gen] { copy_step(st, p, c, gen); }, [st, p, gen] {
                if (p->tid() == self_tid() && st->copy_gen == gen)
                    st->stop_copy();
            }, false);
            job->copy = true;
            job->more = !st->gone_size.empty();
            code = proto::err::busy;
            why = "preparing";
        }
        if (code) {
            for (int* fd : {&part->fd, &part->dir})
                if (*fd >= 0)
                    o.close(std::exchange(*fd, -1));
            return job->fail(code, why);
        }
        st->drop_part();
        st->part = part;
        job->offset = part->at;
        job->more = !st->gone_size.empty();
        log_info("funeos: web upload %s opened at %llu\n", q.path.c_str(), (unsigned long long)part->at);
        job->finish();
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_data(std::shared_ptr<WebPart> part, uint64_t offset, std::string data)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, part, offset, data = std::move(data)] {
        WebCardOps& o = *st->ops;
        if (part->closed.load()) {
            log_info("funeos: web append %s at %llu not written, upload ended\n", part->path.c_str(),
                     (unsigned long long)offset);
            return job->finish();
        }
        if (!card_ok(*st, c, *job))
            return;
        if (part->fd < 0 || offset != part->at)
            return job->fail(proto::err::badValue, "offset");
        struct statvfs v {};
        if (c.area && part->at / kWebSyncBytes != (part->at + data.size()) / kWebSyncBytes &&
            (o.fstatvfs(part->fd, &v) != 0 || (uint64_t)v.f_bavail * v.f_frsize < c.need() + data.size())) {
            fprintf(stderr, "funeos: web append %s at %llu: the room kept free is reached\n", part->path.c_str(),
                    (unsigned long long)offset);
            return job->fail(proto::err::noSpace, "card full");
        }
        uint64_t durable = 0;
        int e = web_part_write(o, *part, part->dir, st->fat, (const uint8_t*)data.data(), data.size(), durable);
        uint64_t& size = st->part_size[part->name + kWebPartExt];
        size = std::max(size, part->at);
        st->parts_sum();
        if (e) {
            fprintf(stderr, "funeos: web append %s at %llu: %s\n", part->path.c_str(), (unsigned long long)offset,
                    strerror(e));
            return job->fail(io_code(e), e == EROFS ? "readOnly" : e == ENOSPC ? "card full" : "io");
        }
        job->count = (uint32_t)data.size();
        job->durable = durable;
        job->offset = part->at;
        job->finish();
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_mark(std::shared_ptr<WebPart> part, uint64_t offset, std::string sha)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, part, offset, sha] {
        WebCardOps& o = *st->ops;
        if (part->closed.load())
            return job->fail(proto::err::busy, "ended");
        if (!card_ok(*st, c, *job))
            return;
        if (!offset || part->due != offset || part->at != offset || sha.size() != 32)
            return job->fail(proto::err::badValue, "no mark due");
        int err = 0;
        bool match = web_part_mark(o, *part, part->dir, (const uint8_t*)sha.data(), err);
        if (err) {
            fprintf(stderr, "funeos: web mark %s at %llu: %s\n", part->path.c_str(), (unsigned long long)offset,
                    strerror(err));
            return job->fail(io_code(err), io_text(err));
        }
        if (!match)
            log_info("funeos: web mark %s at %llu missed, back to %llu\n", part->path.c_str(),
                     (unsigned long long)offset, (unsigned long long)part->good.offset);
        else
            log_info("funeos: web mark %s at %llu\n", part->path.c_str(), (unsigned long long)offset);
        job->count = match;
        job->offset = part->good.offset;
        job->finish();
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_end(std::shared_ptr<WebPart> part, std::string sha, WebOpReq tq,
                                              WebKeep keep)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, part, sha, tq, keep = std::move(keep)]() mutable {
        WebCardOps& o = *st->ops;
        tq.busy = st->busy(std::move(tq.busy));
        if (part->closed.load())
            return job->fail(proto::err::busy, "ended");
        auto done = [&] {
            for (int* fd : {&part->fd, &part->dir})
                if (*fd >= 0)
                    o.close(std::exchange(*fd, -1));
            if (st->part == part)
                st->part.reset();
            st->parts_sum();
            st->publish(c.key);
        };
        uint8_t h[32];
        if (!card_ok(*st, c, *job))
            return done();
        if (!settle_swap(*st, o, c)) {
            job->fail(proto::err::busy, "moves");
            return done();
        }
        unsynced = 0;
        if (part->fd < 0 || part->at != part->size || part->due || sha.size() != sizeof h) {
            job->fail(proto::err::badValue, "incomplete");
            return done();
        }
        int root = open_root(o, c, *job);
        if (root < 0)
            return done();
        struct statfs f {};
        struct stat ps {};
        Trash t;
        int e = o.fstatfs(root, &f) != 0 ? errno : open_trash(*st, o, c, t, true);
        uint8_t code = 0;
        std::string why;
        if (e) {
            code = io_code(e);
            why = io_text(e);
        } else if (!part->hash.end(h)) {
            fprintf(stderr, "funeos: web upload %s: hash not finished, part kept\n", part->path.c_str());
            code = proto::err::unknown;
            why = "io";
        } else if (!web_same(h, sha.data(), sizeof h)) {
            fprintf(stderr, "funeos: web upload %s: checksum missed, part dropped\n", part->path.c_str());
            for (int* fd : {&part->fd, &part->dir})
                if (*fd >= 0)
                    o.close(std::exchange(*fd, -1));
            if (int g = gone_part(*st, o, t, part->name))
                fprintf(stderr, "funeos: web upload %s: part kept: %s\n", part->path.c_str(), strerror(g));
            job->more = true;
            code = proto::err::crc;
            why = "crc";
        } else if (c.area && (e = area_own(part->fd, 0664)) != 0) {
            code = io_code(e);
            why = io_text(e);
        } else if (keep.mtime >= 0 && !keep_time(o, part->fd, keep.mtime)) {
            code = io_code(errno);
            why = io_text(errno);
        } else if ((st->fat >= 0 && o.fsync(st->fat) != 0) || o.fsync(part->fd) != 0) {
            code = io_code(errno);
            why = io_text(errno);
        } else if (o.fstatat(part->dir, (part->name + kWebPartExt).c_str(), &ps, AT_SYMLINK_NOFOLLOW) != 0) {
            code = io_code(errno);
            why = io_text(errno);
        } else if ((uint64_t)ps.st_size != part->size) {
            fprintf(stderr, "funeos: web upload %s: part holds %lld bytes, not %llu, part kept\n", part->path.c_str(),
                    (long long)ps.st_size, (unsigned long long)part->size);
            code = proto::err::badValue;
            why = "incomplete";
        }
        WebWalk w(o, root);
        std::vector<std::string> parts;
        int err = 0, parent = -1;
        if (!code && (!c.split(part->path, parts) || parts.empty())) {
            code = proto::err::badValue;
            why = split_why(parts);
        } else if (!code && (parent = w.dir(parts, parts.size() - 1, err)) < 0) {
            code = walk_code(err);
            why = strerror(err);
        }
        const std::string name = parts.empty() ? std::string() : parts.back();
        const WebEntry* old = code ? nullptr : w.has(parent, name);
        const bool swap = c.area && old && part->replace;
        uint32_t old_seq = st->counter;
        if (!code && keep.before && !(why = keep.before(old_seq)).empty()) {
            code = proto::err::busy;
        } else if (old && old->dir) {
            code = proto::err::exists;
            why = "exists";
        } else if (old && part->replace && st->computer_moved()) {
            code = proto::err::busy;
            why = "moves";
        } else if (old && part->replace) {
            OpRun r{*st, o, c, tq, *job, w, web_fs((long)f.f_type) == WebFs::Vfat, std::string(), false};
            uint8_t tc = r.trash(t);
            bool busy = !job->failed_why.empty() && job->failed_why[0] == proto::val::CARD_OP_FAIL::busy;
            if (tc || job->failed || !absent(o, parent, name)) {
                code = tc ? tc : busy ? proto::err::busy : proto::err::unknown;
                why = tc ? r.text : busy ? "in use" : "io";
                fprintf(stderr, "funeos: web upload %s: the old file not moved to trash\n", part->path.c_str());
            }
            r.drops();
        }
        if (!code && ((!swap && w.taken(parent, name)) || !absent(o, parent, name))) {
            code = proto::err::exists;
            why = "exists";
        }
        bool landed = false;
        if (!code) {
            int re = sync_rename(o, part->dir, part->name + kWebPartExt, parent, name, &landed, c.area);
            if (!landed) {
                code = io_code(re);
                why = io_text(re);
                if (!job->trashed.empty()) {
                    WebOpReq rq = tq;
                    rq.ids = {old_seq};
                    OpRun r{*st, o, c, rq, *job, w, web_fs((long)f.f_type) == WebFs::Vfat, std::string(), false};
                    uint8_t rc = r.restore(t);
                    auto kept = [&](const WebTrashEntry& e) { return e.seq == old_seq && e.card == c.key; };
                    if (rc || std::any_of(st->trash.begin(), st->trash.end(), kept)) {
                        fprintf(stderr, "funeos: web upload restore failed: code %u %s, the old file stayed in trash\n",
                                (unsigned)rc, r.text.empty() ? "not restored" : r.text.c_str());
                        why += ", old file left in trash";
                    }
                    job->trashed.clear();
                    job->drop_tracks.clear();
                    job->drop_paths.clear();
                }
            } else {
                sync_note(re, "upload", part->path);
            }
        }
        const bool swapping = st->swap && st->swap->state() == SwapState::Running;
        struct stat ls {};
        bool entered = !landed || !keep.after ||
                       ((!swapping || !unsynced) &&
                        keep.after(o.fstatat(parent, name.c_str(), &ls, AT_SYMLINK_NOFOLLOW) == 0 ? (int64_t)ls.st_mtime
                                                                                                  : -1));
        o.close(root);
        if (landed) {
            st->part_size.erase(part->name + kWebPartExt);
            st->mine.erase(part->name);
            for (const char* ext : {kWebInfGood, kWebInfNewest}) {
                std::string slot = part->name + ext;
                struct stat sb;
                bool out = false;
                if (o.fstatat(t.web, slot.c_str(), &sb, AT_SYMLINK_NOFOLLOW) != 0)
                    continue;
                int ge = sync_rename(o, t.web, slot, t.gone, st->gone_name((uint64_t)sb.st_size), &out);
                if (!out) {
                    fprintf(stderr, "funeos: web upload %s: %s kept: %s\n", part->path.c_str(), ext, strerror(ge));
                    continue;
                }
                st->gone_files++;
                st->gone_bytes += (uint64_t)sb.st_size;
                st->part_size.erase(slot);
                job->more = true;
            }
            st->wrote(tq.peer);
            job->changed.push_back(abs_of(c, part->path));
            log_info("funeos: web upload %s sealed\n", part->path.c_str());
        }
        done();
        if (st->swap && st->swap->state() == SwapState::Running) {
            st->swap->set(SwapState::Open);
            if (!landed && !unsynced)
                (void)settle_swap(*st, o, c);
        }
        if (!code && !entered) {
            code = proto::err::unknown;
            why = "not entered";
        }
        if (code)
            return job->fail(code, why);
        LinkWriter body;
        body.str(proto::tag::CARD_END_reply::path, part->path);
        job->finish(std::move(body));
    }, true, true, SongUse::Change);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_close(std::shared_ptr<WebPart> part, bool sync)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, part, sync] {
        WebCardOps& o = *st->ops;
        int e = 0;
        if (sync && part->fd >= 0 && ((st->fat >= 0 && o.fsync(st->fat) != 0) || o.fsync(part->fd) != 0))
            e = errno;
        for (int* fd : {&part->fd, &part->dir})
            if (*fd >= 0)
                o.close(std::exchange(*fd, -1));
        if (st->part == part)
            st->part.reset();
        if (e) {
            fprintf(stderr, "funeos: web upload %s: close: %s\n", part->path.c_str(), strerror(e));
            return job->fail(io_code(e), io_text(e));
        }
        job->finish();
    }, true, false);
    return job;
}

std::shared_ptr<WebCardJob> WebCards::put_cancel(std::vector<WebCancel> parts, std::vector<std::string> dirs,
                                                 std::vector<std::string> named)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, parts, dirs, named] {
        namespace f = proto::val::CARD_OP_FAIL;
        WebCardOps& o = *st->ops;
        if (!std::all_of(named.begin(), named.end(), [&c](const std::string& d) { return c.inside(d); }))
            return job->fail(proto::err::refused, "outside devtest");
        for (const WebCancel& x : parts)
            if (st->part && st->part->name == x.name)
                st->drop_part();
        if (!card_ok(*st, c, *job))
            return;
        int root = open_root(o, c, *job);
        if (root < 0)
            return;
        Trash t;
        if (int e = open_trash(*st, o, c, t, true)) {
            o.close(root);
            return job->fail(io_code(e), io_text(e));
        }
        auto miss = [&](const std::string& path, uint8_t why) {
            job->failed++;
            job->failed_paths.push_back(path);
            job->failed_why.push_back(why);
        };
        for (const WebCancel& x : parts) {
            std::string label = std::to_string(x.id);
            if (x.key != c.key) {
                miss(label, f::notFound);
                continue;
            }
            bool had = !absent(o, t.web, x.name + kWebPartExt);
            if (int e = gone_part(*st, o, t, x.name)) {
                fprintf(stderr, "funeos: web cancel %s: %s\n", label.c_str(), strerror(e));
                miss(label, f::io);
                continue;
            }
            job->uploads.push_back(x.id);
            if (!had) {
                miss(label, f::notFound);
                continue;
            }
            job->count++;
            job->more = true;
        }
        std::vector<std::string> deep = dirs;
        std::stable_sort(deep.begin(), deep.end(), [](const std::string& a, const std::string& b) {
            return std::count(a.begin(), a.end(), '/') > std::count(b.begin(), b.end(), '/');
        });
        WebWalk w(o, root);
        for (const std::string& d : deep) {
            if (w.held() + (size_t)kWebDepthMax > kWebWalkDirs)
                w.reset();
            std::vector<std::string> ps;
            if (c.foreign(d)) {
                miss(d, f::notFound);
                continue;
            }
            if (!c.split(d, ps) || ps.empty()) {
                miss(d, f::badName);
                continue;
            }
            if (web_locked(ps)) {
                miss(d, f::locked);
                continue;
            }
            int err = 0;
            int up = w.dir(ps, ps.size() - 1, err);
            const WebEntry* e = up >= 0 ? w.has(up, ps.back()) : nullptr;
            int fd = e && e->dir ? w.dir(ps, ps.size(), err) : -1;
            const std::vector<WebEntry>* es = fd >= 0 ? w.entries(fd) : nullptr;
            if (!es) {
                miss(d, up < 0 ? walk_why(err) : f::notFound);
                continue;
            }
            if (!es->empty())
                continue;
            bool out = false;
            int re = c.area ? drop_empty(o, up, ps.back(), out)
                            : sync_rename(o, up, ps.back(), t.gone, st->gone_name(0), &out);
            if (!out && c.area && re == ENOTEMPTY)
                continue;
            if (!out) {
                fprintf(stderr, "funeos: web cancel folder %s: %s\n", d.c_str(), strerror(re));
                miss(d, f::io);
                continue;
            }
            sync_note(re, "cancel folder", d);
            w.removed(up, ps.back());
            job->count++;
            job->more = true;
        }
        o.close(root);
        st->publish(c.key);
        job->finish();
    }, true, !dirs.empty());
    return job;
}

}
