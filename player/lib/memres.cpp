#include "memres.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <link.h>
#include <map>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/plat.h"
#include "../core/prof.h"
#include "index.h"
#include "search.h"
#include "util.h"

namespace fd {

namespace {

constexpr size_t kHeadRoom = 64;
constexpr uintptr_t kLineCap = (uintptr_t)1 << 30;

int64_t mono_us()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

std::string read_proc(const char* path)
{
    std::string s;
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return s;
    char buf[4096];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        s.append(buf, (size_t)r);
    }
    ::close(fd);
    return s;
}

std::string clean(std::string s)
{
    for (char& c : s)
        if (c == ' ' || c == '|' || c == ',' || (unsigned char)c < 0x20)
            c = '_';
    return s;
}

struct Line {
    uintptr_t a, b;
    size_t at;
    uint64_t off;
    std::string row;
    bool text, na, ok, face, file;
};

struct Row {
    size_t pages = 0, res = 0, known = 0, in = 0, out = 0;
    uintptr_t next = 0;
    bool na = false;
};

void count(Row& r, uint8_t v, bool na)
{
    r.pages++;
    r.res += v & 1;
    if (v & 2) {
        r.known++;
        r.in += (v & 1) && !(v & 4);
        r.out += !(v & 1) && (v & 4);
    }
    r.na = r.na || na;
}

std::vector<std::string> split(const std::vector<std::string>& items, const char* sep,
                               size_t room = MemRes::kLineMax - kHeadRoom)
{
    size_t gap = strlen(sep);
    std::vector<std::string> parts(1);
    for (const std::string& it : items) {
        if (!parts.back().empty() && parts.back().size() + gap + it.size() > room)
            parts.emplace_back();
        if (!parts.back().empty())
            parts.back() += sep;
        parts.back() += it;
    }
    return parts;
}

}

void MemRes::run_add(std::vector<Run>& runs, uint64_t off, size_t page)
{
    if (!runs.empty() && runs.back().off + runs.back().pages * page == off)
        runs.back().pages++;
    else
        runs.push_back({off, 1});
}

std::vector<std::string> MemRes::run_lines(uint32_t seq, const std::string& mapping, bool in,
                                           const std::vector<Run>& runs)
{
    std::vector<std::string> items, out;
    for (const Run& r : runs) {
        char b[48];
        snprintf(b, sizeof b, "%llx+%zu", (unsigned long long)r.off, r.pages);
        items.push_back(b);
    }
    if (items.empty())
        return out;
    std::string head = "funeos: memres " + std::to_string(seq) + " runs " + mapping + (in ? " in " : " out ");
    for (const std::string& p : split(items, ",", kLineMax - head.size()))
        out.push_back(head + p);
    return out;
}

void MemRes::set_on(bool on)
{
    if (on == on_)
        return;
    on_ = on;
    asked_ = -1;
    deferred_ = false;
    std::vector<Span>().swap(last_);
    std::vector<uint8_t>().swap(last_vec_);
}

void MemRes::ask(int64_t now)
{
    if (on_ && asked_ < 0) {
        asked_ = now;
        deferred_ = false;
    }
}

std::vector<std::string> MemRes::pass(bool rest, const std::function<void(std::vector<MemRegion>&)>& named,
                                      int64_t now)
{
    if (!due())
        return {};
    if (!rest) {
        defer();
        return {};
    }
    return probe(named, now);
}

std::vector<std::string> MemRes::probe(const std::function<void(std::vector<MemRegion>&)>& named, int64_t now)
{
    int64_t t0 = mono_us();
    const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    if (new_kernel_ < 0) {
        utsname u{};
        int major = 0, minor = 0;
        new_kernel_ = uname(&u) == 0 && sscanf(u.release, "%d.%d", &major, &minor) == 2 && major >= 5;
        dl_iterate_phdr(
            [](dl_phdr_info* i, size_t, void* v) {
                *(uintptr_t*)v = (uintptr_t)i->dlpi_addr;
                return 1;
            },
            &bias_);
    }
    std::vector<MemRegion> regs;
    named(regs);
    char exe[PATH_MAX];
    ssize_t en = readlink("/proc/self/exe", exe, sizeof exe - 1);
    std::string self = en > 0 ? std::string(exe, (size_t)en) : "";
    std::string maps = read_proc("/proc/self/maps");
    std::vector<Line> lines;
    std::map<std::string, bool> files;
    for (size_t p = 0; p < maps.size();) {
        size_t e = maps.find('\n', p);
        if (e == std::string::npos)
            e = maps.size();
        std::string l = maps.substr(p, e - p);
        p = e + 1;
        unsigned long a, b, off, ino;
        char perm[8];
        int at = 0;
        if (sscanf(l.c_str(), "%lx-%lx %7s %lx %*s %lu %n", &a, &b, perm, &off, &ino, &at) < 5 || b <= a ||
            b - a > kLineCap || !strncmp(perm, "---", 3))
            continue;
        std::string path = at > 0 ? l.substr((size_t)at) : "";
        Line ln{a, b, 0, off, "", false, false, true, false, ino != 0};
        if (!self.empty() && path == self) {
            ln.row = perm[2] == 'x' ? "text" : perm[1] == 'w' ? "data" : "rodata";
            ln.text = perm[1] != 'w';
        } else if (path.empty()) {
            ln.row = "anon";
        } else if (path == "[heap]") {
            ln.row = "heap";
        } else if (path == "[stack]") {
            ln.row = "stack";
        } else {
            ln.row = clean(path[0] == '[' ? path : base_of(path));
        }
        if (new_kernel_ && ino) {
            auto f = files.find(path);
            if (f == files.end()) {
                struct stat st;
                bool ok = stat(path.c_str(), &st) == 0 && (st.st_uid == geteuid() || geteuid() == 0 ||
                                                           faccessat(AT_FDCWD, path.c_str(), W_OK, AT_EACCESS) == 0);
                f = files.emplace(path, !ok).first;
            }
            ln.na = f->second;
        }
        lines.push_back(std::move(ln));
    }
    std::sort(lines.begin(), lines.end(), [](const Line& x, const Line& y) { return x.a < y.a; });
    size_t pages = 0, kept = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        if (kept && lines[i].a < lines[kept - 1].b)
            continue;
        if (kept != i)
            lines[kept] = std::move(lines[i]);
        lines[kept].at = pages;
        pages += (lines[kept].b - lines[kept].a) / page;
        kept++;
    }
    lines.resize(kept);
    std::vector<uint8_t> pg(pages);
    for (Line& l : lines)
        l.ok = mincore((void*)l.a, l.b - l.a, pg.data() + l.at) == 0;
    for (uint8_t& v : pg)
        v &= 1;
    size_t j = 0;
    for (const Line& l : lines) {
        if (!l.ok)
            continue;
        while (j < last_.size() && last_[j].b <= l.a)
            j++;
        for (size_t k = j; k < last_.size() && last_[k].a < l.b; k++)
            for (uintptr_t x = std::max(l.a, last_[k].a); x < std::min(l.b, last_[k].b); x += page)
                pg[l.at + (x - l.a) / page] |= 2 | ((last_vec_[last_[k].at + (x - last_[k].a) / page] & 1) << 2);
    }
    std::sort(regs.begin(), regs.end(), [](const MemRegion& x, const MemRegion& y) { return x.p < y.p; });
    std::map<std::string, Row> rows;
    for (const MemRegion& r : regs) {
        if (!r.p || !r.n)
            continue;
        uintptr_t a = (uintptr_t)r.p & ~(page - 1), b = ((uintptr_t)r.p + r.n + page - 1) & ~(page - 1);
        auto it = std::upper_bound(lines.begin(), lines.end(), a, [](uintptr_t x, const Line& l) { return x < l.a; });
        if (it != lines.begin())
            --it;
        Row* row = nullptr;
        bool face = r.name.compare(0, 5, "face.") == 0;
        for (; it != lines.end() && it->a < b; ++it) {
            it->face = it->face || (face && it->file && it->b > a);
            for (uintptr_t x = std::max(a, it->a); it->ok && x < std::min(b, it->b); x += page) {
                uint8_t& v = pg[it->at + (x - it->a) / page];
                v |= 8;
                if (!row)
                    row = &rows[clean(r.name)];
                if (x < row->next)
                    continue;
                row->next = x + page;
                count(*row, v & 7, it->na);
            }
        }
    }
    std::map<std::string, std::array<std::vector<Run>, 2>> spans;
    std::vector<std::string> runs;
    uintptr_t run_a = 0;
    size_t run_n = 0;
    auto flush = [&] {
        char b[40];
        snprintf(b, sizeof b, "%lx+%zu", (unsigned long)(run_a - bias_), run_n);
        runs.push_back(b);
    };
    for (const Line& l : lines) {
        Row* row = nullptr;
        std::array<std::vector<Run>, 2>* span =
            l.ok && (l.text || l.face) && !l.na ? &spans[l.face ? "face." + l.row : l.row] : nullptr;
        for (uintptr_t x = l.a; l.ok && x < l.b; x += page) {
            uint8_t v = pg[l.at + (x - l.a) / page];
            if (span && ((v & 7) == 3 || (v & 7) == 6))
                run_add((*span)[(v & 7) == 3 ? 0 : 1], l.off + (x - l.a), page);
            if (l.text && !l.na && (v & 7) == 3) {
                if (run_n && run_a + run_n * page == x) {
                    run_n++;
                } else {
                    if (run_n)
                        flush();
                    run_a = x;
                    run_n = 1;
                }
            }
            if (v & 8)
                continue;
            if (!row)
                row = &rows[l.row];
            count(*row, v & 7, l.na);
        }
    }
    if (run_n)
        flush();
    std::vector<std::string> items;
    for (const auto& [name, r] : rows) {
        char b[80];
        if (!r.pages || (r.na && r.known))
            continue;
        if (r.na)
            snprintf(b, sizeof b, " na");
        else if (!r.known)
            snprintf(b, sizeof b, " %zu/%zu new", r.res, r.pages);
        else if (r.res < r.pages || r.in || r.out)
            snprintf(b, sizeof b, " %zu/%zu +%zu -%zu", r.res, r.pages, r.in, r.out);
        else
            continue;
        items.push_back(name + b);
    }
    last_.clear();
    last_vec_.clear();
    for (const Line& l : lines) {
        if (!l.ok)
            continue;
        last_.push_back({l.a, l.b, last_vec_.size()});
        last_vec_.insert(last_vec_.end(), pg.begin() + l.at, pg.begin() + l.at + (l.b - l.a) / page);
    }
    double ms = (double)(mono_us() - t0) / 1000.0;
    seq_++;
    std::vector<std::string> out;
    char h[96];
    if (deferred_) {
        snprintf(h, sizeof h, "funeos: memres %u deferred %lld ms", seq_, (long long)(now - asked_));
        out.push_back(h);
    }
    if (ms > kOverMs) {
        snprintf(h, sizeof h, "funeos: memres %u over %.1f ms", seq_, ms);
        out.push_back(h);
    }
    if (!runs.empty()) {
        std::vector<std::string> parts = split(runs, ",");
        for (size_t i = 0; i < parts.size(); i++) {
            snprintf(h, sizeof h, "funeos: memres %u text %zu/%zu in ", seq_, i + 1, parts.size());
            out.push_back(h + parts[i]);
        }
    }
    for (const auto& [mapping, two] : spans)
        for (int k = 0; k < 2; k++)
            for (std::string& l : run_lines(seq_, mapping, k == 0, two[k]))
                out.push_back(std::move(l));
    std::vector<std::string> parts = split(items, " | ");
    for (size_t i = 0; i < parts.size(); i++) {
        snprintf(h, sizeof h, "funeos: memres %u %zu/%zu %.1f ms", seq_, i + 1, parts.size(), ms);
        out.push_back(parts[i].empty() ? h : h + (" | " + parts[i]));
    }
    asked_ = -1;
    deferred_ = false;
    return out;
}

void snapshot_regions(const Snapshot& s, std::vector<MemRegion>& out)
{
    for (const Segment& g : s.segments())
        if (g.n >= 8)
            out.push_back({"library", g.p, g.n});
}

void search_regions(const SearchIndex& x, std::vector<MemRegion>& out) { mem_region(out, "search", x.text()); }

EnterPages::~EnterPages()
{
    if (th_.joinable())
        th_.join();
}

std::string EnterPages::exe_key()
{
    struct stat st;
    if (stat("/proc/self/exe", &st) != 0)
        return "";
    char b[96];
    snprintf(b, sizeof b, "%llu %llu %lld %lld", (unsigned long long)st.st_dev, (unsigned long long)st.st_ino,
             (long long)st.st_size, (long long)st.st_mtime);
    return b;
}

std::vector<EnterPages::Map> EnterPages::maps()
{
    std::vector<Map> out;
    const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    std::string s = read_proc("/proc/self/maps");
    for (size_t p = 0; p < s.size();) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos)
            e = s.size();
        std::string l = s.substr(p, e - p);
        p = e + 1;
        unsigned long a, b, off, ino;
        char perm[8];
        int at = 0;
        if (sscanf(l.c_str(), "%lx-%lx %7s %lx %*s %lu %n", &a, &b, perm, &off, &ino, &at) < 5 || b <= a ||
            b - a > kLineCap || !ino || at <= 0 || perm[0] != 'r' || perm[1] == 'w')
            continue;
        std::string path = l.substr((size_t)at);
        if (path.empty() || path[0] != '/' || !path.compare(0, 5, "/dev/") || !path.compare(0, 6, "/proc/") ||
            !path.compare(0, 5, "/sys/") || path.find(" (deleted)") != std::string::npos)
            continue;
        Map m{a, b, off, ino, std::move(path), std::vector<uint8_t>((b - a) / page)};
        if (mincore((void*)a, b - a, m.res.data()) == 0)
            out.push_back(std::move(m));
    }
    return out;
}

void EnterPages::begin()
{
    if (begun_)
        return;
    begun_ = true;
    int64_t t0 = mono_us();
    key_ = exe_key();
    if (key_.empty()) {
        fprintf(stderr, "funeos: enter pages: /proc/self/exe: %s\n", strerror(errno));
        return;
    }
    std::string s;
    int fd = ::open(file_.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ::close(fd);
        s = read_proc(file_.c_str());
    } else if (errno != ENOENT) {
        fprintf(stderr, "funeos: enter pages: %s: %s\n", file_.c_str(), strerror(errno));
    }
    std::string head = "enterpages 1 " + key_ + "\n";
    std::vector<Fill> list;
    size_t pages = 0;
    bool keyed = s.compare(0, head.size(), head) == 0, bad = false;
    for (size_t p = head.size(); keyed && !bad && p < s.size();) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos)
            e = s.size();
        std::string l = s.substr(p, e - p);
        p = e + 1;
        unsigned long long off = 0;
        size_t n = 0;
        int at = 0;
        bad = sscanf(l.c_str(), "%llx %zu %n", &off, &n, &at) < 2 || at <= 0 || !n || (size_t)at >= l.size();
        if (!bad) {
            list.push_back({l.substr((size_t)at), off, n});
            pages += n;
        }
    }
    if (bad)
        fprintf(stderr, "funeos: enter pages: %s: a bad line, recorded again\n", file_.c_str());
    if (!keyed || bad) {
        start_ = maps();
        start_ms_ = (double)(mono_us() - t0) / 1000.0;
        recording_ = true;
        return;
    }
    if (list.empty())
        return;
    if (log_info_on())
        log_info("funeos: enter prefault %zu pages listed, read %.2f ms, start at %lld ms\n", pages,
                 (double)(mono_us() - t0) / 1000.0, (long long)(mono_us() / 1000));
    reading_.store(true, std::memory_order_release);
    th_ = std::thread([this, l = std::move(list)]() mutable {
        fill(std::move(l));
        reading_.store(false, std::memory_order_release);
    });
    plat::name_thread(th_.native_handle(), "fd-enterpg");
}

void EnterPages::fill(std::vector<Fill> list)
{
    int64_t t0 = mono_us();
    prof::Use u0 = prof::use_now();
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    std::vector<char> buf(16 * page);
    size_t pages = 0, files = 0, misses = 0;
    std::string at;
    int fd = -1;
    for (const Fill& f : list) {
        if (f.path != at) {
            if (fd >= 0)
                ::close(fd);
            at = f.path;
            fd = ::open(at.c_str(), O_RDONLY | O_CLOEXEC);
            files += fd >= 0;
        }
        if (fd < 0) {
            misses++;
            continue;
        }
        for (size_t i = 0; i < f.pages;) {
            size_t n = std::min(f.pages - i, buf.size() / page);
            ssize_t r = pread(fd, buf.data(), n * page, (off_t)(f.off + i * page));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0) {
                misses++;
                break;
            }
            size_t got = ((size_t)r + page - 1) / page;
            pages += got;
            i += got;
            if ((size_t)r < n * page)
                break;
        }
    }
    if (fd >= 0)
        ::close(fd);
    if (misses)
        fprintf(stderr, "funeos: enter prefault: %zu of %zu runs unread\n", misses, list.size());
    if (log_info_on()) {
        prof::Use u1 = prof::use_now();
        log_info("funeos: enter prefault %zu pages of %zu files in %.2f ms, %zu misses, cpu %.2f ms, sys %.2f ms, done "
                 "at %lld ms\n",
                 pages, files, (double)(mono_us() - t0) / 1000.0, misses, (double)(u1.cpu - u0.cpu) / 1e6,
                 (double)(u1.stime - u0.stime) / 1e6, (long long)(mono_us() / 1000));
    }
}

void EnterPages::end()
{
    if (!recording_)
        return;
    recording_ = false;
    int64_t t0 = mono_us();
    const uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE);
    std::vector<Map> now = maps();
    std::map<std::string, std::vector<uint64_t>> offs;
    size_t opened = 0, dropped = 0;
    for (const Map& m : now) {
        const Map* was = nullptr;
        for (const Map& w : start_)
            if (w.a == m.a && w.b == m.b && w.ino == m.ino && w.off == m.off) {
                was = &w;
                break;
            }
        for (size_t i = 0; i < m.res.size(); i++) {
            if (!(m.res[i] & 1) || (was && (was->res[i] & 1)))
                continue;
            if (was)
                offs[m.path].push_back(m.off + i * page);
            else
                dropped++;
        }
        opened += !was;
    }
    std::vector<Map>().swap(start_);
    std::string out = "enterpages 1 " + key_ + "\n";
    size_t pages = 0, runs = 0;
    for (auto& [path, v] : offs) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        std::vector<MemRes::Run> rs;
        for (uint64_t o : v)
            MemRes::run_add(rs, o, (size_t)page);
        for (const MemRes::Run& r : rs) {
            char b[48];
            snprintf(b, sizeof b, "%llx %zu ", (unsigned long long)r.off, r.pages);
            out += b + path + "\n";
        }
        pages += v.size();
        runs += rs.size();
    }
    if (!write_atomic(file_, out.data(), out.size(), "", board::kDataMode)) {
        fprintf(stderr, "funeos: enter pages: %s: %s\n", file_.c_str(), strerror(errno));
        return;
    }
    if (log_info_on())
        log_info("funeos: enter pages recorded %zu pages in %zu runs of %zu files, %zu maps opened in the enter with "
                 "%zu pages not kept, at %lld ms, cost %.2f and %.2f ms\n",
                 pages, runs, offs.size(), opened, dropped, (long long)(mono_us() / 1000), start_ms_,
                 (double)(mono_us() - t0) / 1000.0);
}

}
