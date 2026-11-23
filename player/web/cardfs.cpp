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

#include "../lib/index.h"
#include "../lib/persist.h"
#include "../lib/section.h"
#include "../lib/util.h"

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

struct WebCards::State {
    WebCardOps* ops = nullptr;
    Persist* persist = nullptr;
    std::mutex mu;
    std::shared_ptr<const WebPathMap> map;
    WebSums sums;
    uint32_t page = 0, total = 0;
    std::map<uint32_t, uint32_t> by;
    std::function<uint32_t()> outer;
    std::atomic<uint32_t> queued{0};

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
    st_->persist = persist;
}

WebCards::~WebCards() = default;

void WebCards::set_outer(std::function<uint32_t()> f)
{
    std::lock_guard<std::mutex> l(st_->mu);
    st_->outer = std::move(f);
}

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

uint32_t WebCards::jobs() const { return st_->queued.load(); }

uint64_t WebCards::queue(const WebCard& c, std::shared_ptr<WebCardJob> job, std::function<void()> fn)
{
    if (c.root.empty() || !persist_) {
        job->fail(proto::err::noCard, "no card");
        return 0;
    }
    std::shared_ptr<State> st = st_;
    st->queued++;
    auto failed = [st, job] {
        job->fail(proto::err::busy, st->persist->holding() ? "hold" : "mtp");
        st->queued--;
    };
    auto run = [st, fn = std::move(fn)] {
        fn();
        st->queued--;
    };
    return persist_->call(c.dir + "/" + kWebDir, std::move(run), std::move(failed));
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
    WebCard c = card_ ? card_() : WebCard();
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
    WebCard c = card_ ? card_() : WebCard();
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
        WebSums sums;
        uint32_t page;
        {
            std::lock_guard<std::mutex> l(st->mu);
            sums = st->sums;
            page = st->page;
        }
        if (!sums.walked || sums.page != page) {
            sums = WebSums();
            walk_path(o, c.dir + "/lyrics", sums.lyrics, sums.lyrics_files);
            walk_path(o, c.dir + "/art", sums.art, sums.art_files);
            sums.page = page;
            sums.walked = true;
            std::lock_guard<std::mutex> l(st->mu);
            st->sums = sums;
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

}
