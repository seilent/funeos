#include "cardfs.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "../lib/art.h"
#include "../lib/index.h"
#include "../lib/m3u.h"
#include "../lib/persist.h"
#include "../lib/playlists.h"
#include "../lib/section.h"
#include "../lib/util.h"
#include "../ui/pledit.h"

namespace fd {

namespace {

constexpr int kDirOpen = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr long kMsdosMagic = 0x4d44;
constexpr long kExfatMagic = 0x2011BAB0;
constexpr const char* kRootLocks[] = {"playlists", "eq", "backup", "funeos-backup", "funeos-logs", "wifi.txt"};
constexpr const char* kRootTails[] = {".upt", ".sig", ".k", ".push"};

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

bool walk_path(WebCardOps& o, const std::string& dir, uint64_t& bytes, uint32_t& files)
{
    int d = o.openat(AT_FDCWD, dir.c_str(), kDirOpen, 0);
    if (d < 0)
        return errno == ENOENT;
    walk_sum(o, d, 1, bytes, files);
    o.close(d);
    return true;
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
        return "card is read only";
    if (e == ENOSPC)
        return "card full";
    return strerror(e);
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

int sync_rename(WebCardOps& o, int from, const std::string& a, int to, const std::string& b, bool* landed = nullptr)
{
    if (landed)
        *landed = false;
    if (o.renameat(from, a.c_str(), to, b.c_str()) != 0)
        return errno;
    if (landed)
        *landed = true;
    if (o.fsync(to) != 0)
        return errno;
    if (to != from && o.fsync(from) != 0)
        return errno;
    return 0;
}

void sync_note(int err, const char* op, const std::string& rel)
{
    if (err)
        fprintf(stderr, "funeos: web %s %s: fsync: %s\n", op, rel.c_str(), strerror(err));
}

bool nested(const std::vector<std::string>& paths, size_t i)
{
    for (size_t k = 0; k < paths.size(); k++)
        if (k != i && under(paths[i], paths[k]))
            return true;
    return false;
}

std::string abs_of(const WebCard& c, const std::string& rel) { return rel.empty() ? c.root : c.root + "/" + rel; }

}


int WebCardOps::renameat(int from, const char* a, int to, const char* b) { return ::renameat(from, a, to, b); }

ssize_t WebCardOps::pwrite(int fd, const void* p, size_t n, off_t at) { return ::pwrite(fd, p, n, at); }

ssize_t WebCardOps::write(int fd, const void* p, size_t n) { return ::write(fd, p, n); }

ssize_t WebCardOps::pread(int fd, void* p, size_t n, off_t at) { return ::pread(fd, p, n, at); }

int WebCardOps::fstatvfs(int fd, struct statvfs* st) { return ::fstatvfs(fd, st); }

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

bool web_locked(const std::vector<std::string>& parts)
{
    for (const std::string& p : parts)
        if (!p.empty() && p[0] == '.')
            return true;
    if (parts.empty())
        return false;
    std::string top = card_fold(parts[0]);
    for (const char* n : kRootLocks)
        if (top == n)
            return true;
    for (const char* t : kRootTails)
        if (ends(top, t))
            return true;
    return top.find(".part.") != std::string::npos;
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
        if (c < 0x20 || c == 0x7f || (c >= 0x80 && c < 0xa0) || (c < 0x80 && strchr("\"*:<>?\\|/", (int)c)))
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

bool web_cardfw_held(const std::string& lock, const std::string& proc)
{
    struct stat st;
    if (lstat(lock.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    std::string pid = trim(read_small(lock + "/pid"));
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos)
        return false;
    std::vector<uint8_t> raw;
    if (!read_file(proc + "/" + pid + "/cmdline", raw, 4096))
        return false;
    std::string text(raw.begin(), raw.end());
    std::replace(text.begin(), text.end(), '\0', ' ');
    std::vector<std::string> words;
    for (size_t at = 0; at < text.size() && words.size() < 2;) {
        size_t a = text.find_first_not_of(" \t\n", at);
        if (a == std::string::npos)
            break;
        size_t b = std::min(text.find_first_of(" \t\n", a), text.size());
        words.push_back(text.substr(a, b - a));
        at = b;
    }
    for (const std::string& w : words)
        if (base_of(w) == "funeos-cardfw")
            return true;
    return false;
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
    PathRec rec;
    for (size_t i = 0; i < offs.size(); i++) {
        if (i && offs[i].first == offs[i - 1].first)
            continue;
        if (!read_path_rec(s.paths_fd(), offs[i].first, rec))
            continue;
        uint32_t t = offs[i].second;
        m->v.push_back({hash64(rec.path), t});
        uint32_t al = s.track(t).album;
        bool book = al < s.albums() && s.book_album(al);
        (book ? m->books : m->music) += rec.size > 0 ? (uint64_t)rec.size : 0;
        (book ? m->book_files : m->music_files)++;
    }
    std::sort(m->v.begin(), m->v.end());
    return m;
}

uint32_t web_track(const WebPathMap* m, const Snapshot* s, const std::string& rel)
{
    uint32_t t = m && s ? m->find(rel) : kNone;
    PathRec rec;
    if (t == kNone || t >= s->tracks() || !read_path_rec(s->paths_fd(), s->track(t).path, rec) || rec.path != rel)
        return kNone;
    return t;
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

struct WebCards::State {
    WebCardOps* ops = nullptr;
    std::mutex mu;
    std::shared_ptr<const WebPathMap> map;
    WebSums sums;
    uint32_t page = 0, total = 0;
    std::map<uint32_t, uint32_t> by;
    std::function<uint32_t()> outer;
    std::atomic<uint32_t> mtp{0};
    std::string lock = kWebCardfwLock, proc = "/proc";
    std::atomic<bool> closed{true};
    int fat = -1;

    ~State()
    {
        if (fat >= 0)
            ops->close(fat);
    }
    void wrote(uint32_t peer)
    {
        std::lock_guard<std::mutex> l(mu);
        total++;
        by[peer]++;
    }
    WebSums sums_for(const WebCard& c)
    {
        WebSums out;
        uint32_t want;
        {
            std::lock_guard<std::mutex> l(mu);
            out = sums;
            want = page;
        }
        if (out.walked && out.page == want)
            return out;
        out = WebSums();
        walk_path(*ops, c.dir + "/lyrics", out.lyrics, out.lyrics_files);
        walk_path(*ops, c.dir + "/art", out.art, out.art_files);
        out.page = want;
        out.walked = true;
        std::lock_guard<std::mutex> l(mu);
        sums = out;
        return out;
    }
    bool open_fat(const WebCard& c, std::string& why)
    {
        if (fat >= 0)
            return true;
        WebCardOps& o = *ops;
        int cd = o.openat(AT_FDCWD, c.dir.c_str(), kDirOpen, 0);
        if (cd < 0) {
            why = c.dir + ": " + strerror(errno);
            return false;
        }
        int wd = o.openat(cd, kWebDir, kDirOpen, 0);
        if (wd < 0 && errno == ENOENT && o.mkdirat(cd, kWebDir, 0755) == 0) {
            if (o.fsync(cd) != 0) {
                why = std::string(kWebDir) + " fsync: " + strerror(errno);
                o.close(cd);
                return false;
            }
            wd = o.openat(cd, kWebDir, kDirOpen, 0);
        }
        int e = errno;
        o.close(cd);
        if (wd < 0) {
            why = std::string(kWebDir) + ": " + strerror(e);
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
            std::lock_guard<std::mutex> l(mu);
            if (map && map->gen == s->gen())
                return map;
        }
        std::shared_ptr<const WebPathMap> m = web_path_map(*s);
        std::lock_guard<std::mutex> l(mu);
        map = m;
        return m;
    }
};

WebCards::WebCards(Persist* persist, WebCardOps* ops) : persist_(persist), st_(std::make_shared<State>())
{
    st_->ops = ops ? ops : &web_card_ops();
}

WebCards::~WebCards() = default;

void WebCards::set_outer(std::function<uint32_t()> f)
{
    std::lock_guard<std::mutex> l(st_->mu);
    st_->outer = std::move(f);
}

bool WebCards::cardfw_held() const { return web_cardfw_held(st_->lock, st_->proc); }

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

uint64_t WebCards::queue(const WebCard& c, std::shared_ptr<WebCardJob> job, std::function<void()> fn)
{
    if (c.root.empty() || !persist_) {
        job->fail(proto::err::noCard, "no card");
        return 0;
    }
    Persist* p = persist_;
    auto failed = [p, job] { job->fail(proto::err::busy, p->holding() ? "hold" : "mtp"); };
    return persist_->call(c.dir + "/" + kWebDir, std::move(fn), std::move(failed));
}

namespace {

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

uint8_t walk_code(int err) { return err == ENOENT || err == ENOTDIR ? proto::err::notFound : proto::err::unknown; }

}

std::shared_ptr<WebCardJob> WebCards::list(const std::string& dir, uint32_t offset, bool has_rev, uint32_t rev,
                                           uint32_t peer, std::shared_ptr<const Snapshot> snap)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, dir, offset, has_rev, rev, peer, snap] {
        namespace t = proto::tag::CARD_LIST_reply;
        namespace r = proto::tag::CardRow;
        WebCardOps& o = *st->ops;
        std::vector<std::string> parts;
        if (!web_split(dir, parts))
            return job->fail(proto::err::badValue, "bad path");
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
                return job->fail(proto::err::badValue, "bad value");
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
                uint32_t tr = e.dir ? kNone : web_track(map.get(), snap.get(), web_join(path, path.size()));
                if (tr != kNone)
                    row.u64(r::track, snap->track(tr).id);
                if (web_locked(path))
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
    });
    return job;
}

std::shared_ptr<WebCardJob> WebCards::storage(std::shared_ptr<const Snapshot> snap)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, snap] {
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
        WebSums sums = st->sums_for(c);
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
        uint64_t music = map ? map->music : 0, books = map ? map->books : 0;
        uint32_t music_n = map ? map->music_files : 0, books_n = map ? map->book_files : 0;
        uint64_t known = music + books + lists + sums.lyrics + sums.art + sums.parts + sums.trash;
        LinkWriter body;
        body.u32(t::totalMiB, mib(total)).u32(t::freeMiB, mib(free));
        auto part = [&](uint8_t kind, uint64_t bytes, uint32_t files) {
            LinkWriter w;
            w.u8(sp::kind, kind).u32(sp::mib, mib(bytes)).u32(sp::files, files);
            body.rec(t::part, w);
        };
        part(k::music, music, music_n);
        part(k::books, books, books_n);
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
    });
    return job;
}


WebCard WebCards::card() const
{
    WebCard c = card_ ? card_() : WebCard();
    if (!c.root.empty() && !dir_.empty())
        c.dir = dir_;
    return c;
}

void WebCards::close_fat()
{
    std::shared_ptr<State> st = st_;
    st->closed = false;
    if (!persist_) {
        st->closed = true;
        return;
    }
    persist_->call([st] {
        if (st->fat >= 0)
            st->ops->close(st->fat);
        st->fat = -1;
        st->closed = true;
    });
}

void WebCards::card_hold() { close_fat(); }

bool WebCards::card_held() { return st_->closed.load(); }

pid_t WebCards::card_holder() { return persist_ ? persist_->tid() : 0; }

void WebCards::page_close() { close_fat(); }

void WebCards::mtp_start() { st_->mtp++; }

uint32_t WebCards::mtp() const { return st_->mtp.load(); }

namespace {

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

    uint8_t refuse(uint8_t code, const std::string& t)
    {
        text = t;
        return code;
    }
    void miss(const std::string& path)
    {
        job.failed++;
        size_t used = 0;
        for (const std::string& f : job.failed_paths)
            used += f.size() + proto::tlvHeaderBytes;
        if (used + path.size() + proto::tlvHeaderBytes < (size_t)proto::maxPayload / 2)
            job.failed_paths.push_back(path);
    }
    void moved(const std::string& from, const std::string& to)
    {
        job.moved.push_back({from, to});
        job.changed.push_back(abs_of(c, from));
        job.changed.push_back(abs_of(c, to));
        job.count++;
        wrote = true;
    }
    uint8_t mkdir();
    uint8_t rename();
    uint8_t move();
    void lists(int root);
    void drops();
};

uint8_t OpRun::mkdir()
{
    std::vector<std::string> parts;
    if (q.paths.size() != 1 || !web_split(q.paths[0], parts) || parts.empty())
        return refuse(proto::err::badValue, "bad path");
    if (web_locked(parts))
        return refuse(proto::err::refused, "locked");
    const std::string& name = parts.back();
    if (!web_name_ok(name, vfat))
        return refuse(proto::err::badValue, "bad name");
    int err = 0;
    int parent = w.dir(parts, parts.size() - 1, err);
    if (parent < 0)
        return refuse(walk_code(err), strerror(err));
    if (w.taken(parent, name) || !absent(o, parent, name))
        return refuse(proto::err::exists, "exists");
    if (o.mkdirat(parent, name.c_str(), 0755) != 0) {
        int e = errno;
        return refuse(io_code(e), io_text(e));
    }
    w.added(parent, {name, true});
    job.count = 1;
    wrote = true;
    job.changed.push_back(abs_of(c, q.paths[0]));
    sync_note(o.fsync(st.fat) != 0 || o.fsync(parent) != 0 ? errno : 0, "mkdir", q.paths[0]);
    return 0;
}

uint8_t OpRun::rename()
{
    std::vector<std::string> parts;
    if (q.paths.size() != 1 || !web_split(q.paths[0], parts) || parts.empty())
        return refuse(proto::err::badValue, "bad path");
    std::vector<std::string> next = parts;
    next.back() = q.to;
    if (web_locked(parts) || web_locked(next))
        return refuse(proto::err::refused, "locked");
    if (!web_name_ok(q.to, vfat))
        return refuse(proto::err::badValue, "bad name");
    int err = 0;
    int parent = w.dir(parts, parts.size() - 1, err);
    if (parent < 0)
        return refuse(walk_code(err), strerror(err));
    const std::string name = parts.back();
    const WebEntry* e = w.has(parent, name);
    if (!e)
        return refuse(proto::err::notFound, "not found");
    bool dir = e->dir;
    std::string rel = web_join(parts, parts.size()), to = web_join(next, next.size());
    if (in_use(q.busy, rel))
        return refuse(proto::err::busy, "in use");
    if (q.to == name) {
        job.count = 1;
        return 0;
    }
    bool landed = false;
    if (fold_lower(q.to) == fold_lower(name)) {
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
        if (w.taken(parent, tmp) || !absent(o, parent, tmp))
            return refuse(proto::err::exists, "exists");
        int r = sync_rename(o, parent, name, parent, tmp, &landed);
        if (!landed)
            return refuse(io_code(r), io_text(r));
        sync_note(r, "rename", rel);
        r = sync_rename(o, parent, tmp, parent, q.to, &landed);
        if (!landed) {
            bool back = false;
            sync_rename(o, parent, tmp, parent, name, &back);
            if (!back) {
                fprintf(stderr, "funeos: web rename %s left as %s: %s\n", rel.c_str(), tmp.c_str(), strerror(r));
                std::string up = web_join(parts, parts.size() - 1);
                w.removed(parent, name);
                w.added(parent, {tmp, dir});
                moved(rel, up.empty() ? tmp : up + "/" + tmp);
            }
            return refuse(io_code(r), io_text(r));
        }
        sync_note(r, "rename", rel);
    } else {
        if (w.taken(parent, q.to) || !absent(o, parent, q.to))
            return refuse(proto::err::exists, "exists");
        int r = sync_rename(o, parent, name, parent, q.to, &landed);
        if (!landed)
            return refuse(io_code(r), io_text(r));
        sync_note(r, "rename", rel);
    }
    w.removed(parent, name);
    w.added(parent, {q.to, dir});
    moved(rel, to);
    return 0;
}

uint8_t OpRun::move()
{
    std::vector<std::string> dest;
    if (q.paths.empty() || !web_split(q.to, dest))
        return refuse(proto::err::badValue, "bad path");
    if (web_locked(dest))
        return refuse(proto::err::refused, "locked");
    int err = 0;
    int to = w.dir(dest, dest.size(), err);
    if (to < 0)
        return refuse(walk_code(err), strerror(err));
    std::string top = web_join(dest, dest.size());
    for (size_t i = 0; i < q.paths.size(); i++) {
        const std::string& path = q.paths[i];
        std::vector<std::string> parts;
        if (!web_split(path, parts) || parts.empty() || web_locked(parts) || nested(q.paths, i)) {
            miss(path);
            continue;
        }
        int parent = w.dir(parts, parts.size() - 1, err);
        const std::string name = parts.back();
        const WebEntry* e = parent >= 0 ? w.has(parent, name) : nullptr;
        std::string rel = web_join(parts, parts.size());
        std::vector<std::string> target = dest;
        target.push_back(name);
        if (!e || parent == to || web_locked(target) || in_use(q.busy, rel) || under(top, rel) || w.taken(to, name) ||
            !absent(o, to, name)) {
            miss(path);
            continue;
        }
        bool dir = e->dir, landed = false;
        int r = sync_rename(o, parent, name, to, name, &landed);
        if (!landed) {
            fprintf(stderr, "funeos: web move %s: %s\n", rel.c_str(), strerror(r));
            miss(path);
            continue;
        }
        sync_note(r, "move", rel);
        w.removed(parent, name);
        w.added(to, {name, dir});
        moved(rel, top.empty() ? name : top + "/" + name);
    }
    return 0;
}

void OpRun::lists(int root)
{
    std::vector<WebEntry> top;
    if (job.moved.empty() || !o.list(root, top))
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
            std::string source = t.name + "/" + f.name, path = abs_of(c, source);
            struct stat sb;
            if (f.dir || !writable_list(source) ||
                std::find(q.cached.begin(), q.cached.end(), m3u_fold(source)) != q.cached.end() ||
                stat(path.c_str(), &sb) != 0)
                continue;
            std::vector<uint8_t> raw;
            if ((size_t)sb.st_size > kListReadMax || !read_file(path, raw, kListReadMax)) {
                job.failed++;
                continue;
            }
            M3u m = m3u_parse(raw, t.name, c.root);
            if (!m3u_relink(m, t.name, job.moved, job.fold))
                continue;
            std::vector<uint8_t> out = m3u_bytes(m);
            if (write_atomic(path, out.data(), out.size())) {
                job.lists++;
                job.changed.push_back(path);
            } else {
                fprintf(stderr, "funeos: web playlist %s not rewritten: %s\n", source.c_str(), strerror(errno));
                job.failed++;
            }
        }
    }
}

void OpRun::drops()
{
    if (job.moved.empty() || !q.snap || q.queue.empty())
        return;
    std::vector<std::string> rel;
    std::vector<uint8_t> ok;
    if (!q.snap->paths(q.queue, rel, ok))
        return;
    for (size_t i = 0; i < rel.size(); i++)
        if (ok[i] && !moved_to(rel[i], job.moved).empty() &&
            std::find(job.drop_tracks.begin(), job.drop_tracks.end(), q.queue[i]) == job.drop_tracks.end()) {
            job.drop_tracks.push_back(q.queue[i]);
            job.drop_paths.push_back(abs_of(c, rel[i]));
        }
}

uint64_t data_short(const WebCard& c, const WebPlanReq& q)
{
    struct statvfs dv {};
    if (c.data.empty() || statvfs(c.data.c_str(), &dv) != 0)
        return 0;
    uint32_t tracks = q.snap ? q.snap->tracks() : 0;
    uint64_t files = 0;
    for (const char* n : {kLibFile, kPathsFile}) {
        struct stat sb;
        if (stat((c.data + "/" + n).c_str(), &sb) == 0)
            files += (uint64_t)sb.st_size;
    }
    uint64_t per = tracks ? files / tracks : sizeof(LibTrack) + kWebPathRecBytes;
    uint64_t dfree = (uint64_t)dv.f_bavail * dv.f_frsize, grow = per * q.files;
    uint64_t floor = (c.need ? c.need() : 0) + kWebDataMargin, left = dfree > grow ? dfree - grow : 0;
    return left < floor ? floor - left : 0;
}

void run_op(WebCards::State& st, const WebCard& c, const WebOpReq& q, WebCardJob& job)
{
    namespace k = proto::val::CARD_OP_KIND;
    WebCardOps& o = *st.ops;
    if (st.mtp.load() != q.mtp)
        return job.fail(proto::err::busy, "mtp");
    if (web_cardfw_held(st.lock, st.proc))
        return job.fail(proto::err::busy, "cardfw");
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
        code = q.op == k::mkdir    ? r.mkdir()
               : q.op == k::rename ? r.rename()
               : q.op == k::move   ? r.move()
                                   : r.refuse(proto::err::badValue, "bad value");
        if (r.wrote)
            st.wrote(q.peer);
        r.lists(root);
        r.drops();
        why = r.text;
    }
    o.close(root);
    if (code)
        return job.fail(code, why);
    job.finish();
}

}

std::shared_ptr<WebCardJob> WebCards::op(WebOpReq q)
{
    auto job = std::make_shared<WebCardJob>();
    WebCard c = card();
    std::shared_ptr<State> st = st_;
    queue(c, job, [st, job, c, q] { run_op(*st, c, q, *job); });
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
        if (!web_split(q.dir, parts))
            return job->fail(proto::err::badValue, "bad path");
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
        uint64_t meta = ((uint64_t)q.files + q.dirs) * cluster;
        uint64_t need = q.bytes > UINT64_MAX - meta ? UINT64_MAX : q.bytes + meta;
        uint64_t keep = (uint64_t)proto::fileReserveBytes + q.booked;
        uint64_t room = free > keep ? free - keep : 0;
        uint64_t shortfall = need > room ? need - room : 0;
        uint64_t data = data_short(c, q);
        LinkWriter w;
        w.flag(t::ok, !shortfall && !data).u64(t::free, room).u64(t::shortfall, shortfall).u64(t::dataShortfall, data);
        job->finish(std::move(w));
    });
    return job;
}

std::shared_ptr<WebCardJob> WebCards::prep()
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
        std::string why;
        if (!st->open_fat(c, why)) {
            fprintf(stderr, "funeos: web card prep: %s\n", why.c_str());
            return job->fail(proto::err::unknown, why);
        }
        st->sums_for(c);
        struct statvfs dv {};
        if (!c.data.empty() && c.need && statvfs(c.data.c_str(), &dv) == 0)
            job->data_low = (uint64_t)dv.f_bavail * dv.f_frsize < 2 * c.need();
        job->finish();
    });
    return job;
}

}
