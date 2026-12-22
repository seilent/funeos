#include "kseed.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/clock.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/cards.h"
#include "../lib/md5.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "fwid.h"
#include "fwlist.h"
#include "isoread.h"
#include "uptread.h"

namespace fd {

namespace {

constexpr char kCardfwBin[] = "/usr/libexec/funeos-cardfw";
constexpr int64_t kCardfwMs = 600000, kLockWaitMs = 30000, kPlayWaitMs = 120000;
constexpr size_t kSeedCap = 1u << 20, kBlock = 1u << 16;
constexpr uint64_t kSeedImageMax = 64u << 20;

enum class KPiece : uint8_t { Data, Zero, Chunk };
enum class KRead : uint8_t { Ok, Differs, Io, Cut };
enum class KRoot : uint8_t { Clear, Placed, Foreign, Cut };

struct KSpan {
    KPiece kind = KPiece::Data;
    uint64_t at = 0, len = 0, off = 0;
    int part = 0;
    std::string md5;
};

struct KSeed {
    std::string cid, board, twin, md5, build, run;
    uint64_t size = 0;
    std::vector<KSpan> spans;
    std::string blob, sig;
};

struct Scan {
    uint64_t trail = 0;
    bool side = false, chunks = true;
    std::string md5;
    uint8_t a[sig::kShaLen] = {}, b[sig::kShaLen] = {};
};

std::string seed_path(const std::string& dir, const std::string& cid) { return dir + "/" + cid; }

std::string vol_path(const std::string& dir, const std::string& cid) { return dir + "/" + cid + ".vol"; }

bool cut(const std::atomic<bool>* c) { return c && c->load(); }

std::vector<std::string> words(const std::string& l)
{
    std::vector<std::string> out;
    for (size_t a = 0; a <= l.size();) {
        size_t b = std::min(l.find(' ', a), l.size());
        out.push_back(l.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

bool num(const std::string& w, uint64_t& v)
{
    if (w.empty() || w.size() > 19 || w.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = strtoull(w.c_str(), nullptr, 10);
    return true;
}

bool record_ok(const KSeed& s)
{
    FwRecord r;
    return fw_record(s.board + " " + s.cid + " " + s.twin + " " + s.md5 + " " + s.build + "\n", board::kName, r);
}

bool suffix_ok(const std::string& twin, const std::string& md5)
{
    if (twin.size() < 4 || twin.compare(twin.size() - 4, 4, ".bak") != 0)
        return false;
    std::string s = twin.substr(0, twin.size() - 4);
    size_t d = s.rfind('-');
    return d != std::string::npos && s.substr(d + 1) == md5.substr(0, 8);
}

int put(int fd, const void* data, size_t n)
{
    const char* p = (const char*)data;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return w < 0 ? errno : EIO;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

KEnd seed_write(const std::string& dir, const KSeed& s, std::string& why, int& err)
{
    std::string h = "kseed 1\ncid " + s.cid + "\nboard " + s.board + "\ntwin " + s.twin + "\nmd5 " + s.md5 +
                    "\nbuild " + s.build + "\nrun " + s.run + "\nsize " + std::to_string(s.size) + "\n";
    for (const KSpan& p : s.spans)
        h += (p.kind == KPiece::Chunk ? "c " : p.kind == KPiece::Zero ? "z " : "d ") + std::to_string(p.at) + " " +
             std::to_string(p.len) +
             (p.kind == KPiece::Chunk ? " " + std::to_string(p.part) + " " + std::to_string(p.off) + " " + p.md5 : "") +
             "\n";
    h += "blob " + std::to_string(s.blob.size()) + "\nsig " + std::to_string(s.sig.size()) + "\nend\n";
    size_t n = h.size() + s.blob.size() + s.sig.size();
    if (n > kSeedCap) {
        why = "the seed of " + s.twin + " is " + std::to_string(n) + " bytes, past the " + std::to_string(kSeedCap) +
              " byte cap";
        return KEnd::Neither;
    }
    errno = 0;
    if (!mkdirs(dir, 0700)) {
        err = errno == ENOENT ? 0 : errno;
        why = dir + " not made: " + (err ? strerror(err) : "not a directory");
        return KEnd::Unwritten;
    }
    if (chmod(dir.c_str(), 0700) != 0) {
        err = errno;
        why = dir + " not set to 700: " + strerror(err);
        return KEnd::Unwritten;
    }
    ::unlink(vol_path(dir, s.cid).c_str());
    errno = 0;
    if (!write_atomic(seed_path(dir, s.cid),
                      {{h.data(), h.size()}, {s.blob.data(), s.blob.size()}, {s.sig.data(), s.sig.size()}}, "", 0600)) {
        err = errno == ENOENT ? 0 : errno;
        why = seed_path(dir, s.cid) + " not written: " + (err ? strerror(err) : "write_atomic refused it");
        return KEnd::Unwritten;
    }
    return KEnd::Seed;
}

bool seed_read(const std::string& dir, const std::string& cid, KSeed& s, bool* io = nullptr)
{
    s = KSeed{};
    std::vector<uint8_t> raw;
    struct stat st;
    std::string path = seed_path(dir, cid);
    bool present = fw_hex32(cid) && lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    if (io)
        *io = present && (uint64_t)st.st_size <= kSeedCap;
    if (!present || !read_file(path, raw, kSeedCap, O_NOFOLLOW | O_NONBLOCK))
        return false;
    if (io)
        *io = false;
    std::string t(raw.begin(), raw.end());
    size_t e = t.find("\nend\n");
    if (e == std::string::npos)
        return false;
    uint64_t blen = 0, slen = 0, pos = 0, data = 0;
    bool head = false, have_size = false, have_blob = false, have_sig = false;
    for (const std::string& l : iso::lines(t.substr(0, e))) {
        std::vector<std::string> w = words(l);
        KSpan p;
        uint64_t part = 0;
        if (l == "kseed 1") {
            head = true;
        } else if (w.size() == 2 && w[0] == "cid") {
            s.cid = w[1];
        } else if (w.size() == 2 && w[0] == "board") {
            s.board = w[1];
        } else if (w.size() == 2 && w[0] == "twin") {
            s.twin = w[1];
        } else if (w.size() == 2 && w[0] == "md5") {
            s.md5 = w[1];
        } else if (w.size() == 2 && w[0] == "build") {
            s.build = w[1];
        } else if (w.size() == 2 && w[0] == "run") {
            s.run = w[1];
        } else if (w.size() == 2 && w[0] == "size" && num(w[1], s.size)) {
            have_size = true;
        } else if (w.size() == 3 && (w[0] == "d" || w[0] == "z") && num(w[1], p.at) && num(w[2], p.len) &&
                   p.at == pos && p.len && p.len <= kSeedImageMax - pos) {
            p.kind = w[0] == "d" ? KPiece::Data : KPiece::Zero;
            data += p.kind == KPiece::Data ? p.len : 0;
            pos += p.len;
            s.spans.push_back(p);
        } else if (w.size() == 6 && w[0] == "c" && num(w[1], p.at) && num(w[2], p.len) && num(w[3], part) &&
                   part <= 1 && num(w[4], p.off) && fw_hex32(w[5]) && p.at == pos && p.len &&
                   p.len <= kSeedImageMax - pos) {
            p.kind = KPiece::Chunk;
            p.part = (int)part;
            p.md5 = w[5];
            pos += p.len;
            s.spans.push_back(p);
        } else if (w.size() == 2 && w[0] == "blob" && num(w[1], blen)) {
            have_blob = true;
        } else if (w.size() == 2 && w[0] == "sig" && num(w[1], slen)) {
            have_sig = true;
        } else {
            return false;
        }
    }
    std::string body = t.substr(e + 5);
    if (!head || !have_size || !have_blob || !have_sig || s.cid != cid || !record_ok(s) || !fw_hex32(s.run) ||
        !suffix_ok(s.twin, s.md5) || s.size > kSeedImageMax || pos != s.size || data != blen ||
        slen > sig::kFwStatementMax || body.size() != blen + slen)
        return false;
    s.blob = body.substr(0, blen);
    s.sig = body.substr(blen);
    return true;
}

bool vol_read(const std::string& dir, const std::string& cid, uint32_t* serial, int* tries)
{
    std::string t = read_mark(vol_path(dir, cid));
    unsigned v = 0;
    int n = 0;
    char extra = 0;
    if (t.size() < 10 || sscanf(t.c_str(), "%8x %d%c", &v, &n, &extra) != 2 || n < 0)
        return false;
    *serial = v;
    *tries = n;
    return true;
}

bool vol_write(const std::string& dir, const std::string& cid, uint32_t serial, int tries)
{
    char t[32];
    int n = snprintf(t, sizeof t, "%08x %d\n", serial, tries);
    return write_atomic(vol_path(dir, cid), t, (size_t)n, "", 0600);
}

bool flash_nodes(const std::string& root, std::string node[2], std::string& why)
{
    for (const std::string& l : iso::lines(read_small(root + "/proc/mtd"))) {
        unsigned n = 0;
        char name[32] = {};
        if (sscanf(l.c_str(), "mtd%u: %*x %*x \"%31[^\"]\"", &n, name) != 2)
            continue;
        int k = strcmp(name, "kernel") == 0 ? 0 : strcmp(name, "rootfs") == 0 ? 1 : -1;
        if (k >= 0 && node[k].empty())
            node[k] = root + "/dev/mtdblock_bbt_ro" + std::to_string(n);
    }
    for (int k = 0; k < 2; k++) {
        struct stat st;
        if (node[k].empty()) {
            why = std::string("no ") + (k ? "rootfs" : "kernel") + " row in /proc/mtd";
            return false;
        }
        if (stat(node[k].c_str(), &st) != 0 || !S_ISBLK(st.st_mode)) {
            why = "no block node " + node[k];
            return false;
        }
    }
    return true;
}

KRead flash_chunk(int fd, const KSpan& p, std::vector<uint8_t>& buf, Md5* whole, int out, int& err,
                  const std::atomic<bool>* cancel)
{
    Md5 m;
    for (uint64_t done = 0; done < p.len;) {
        if (cut(cancel))
            return KRead::Cut;
        size_t n = (size_t)std::min<uint64_t>(buf.size(), p.len - done);
        errno = 0;
        if (!iso::read_at(fd, p.off + done, buf.data(), n)) {
            err = errno ? errno : EIO;
            return KRead::Io;
        }
        m.update(buf.data(), n);
        if (whole)
            whole->update(buf.data(), n);
        if (out >= 0 && (err = put(out, buf.data(), n)) != 0)
            return KRead::Io;
        done += n;
    }
    posix_fadvise(fd, (off_t)p.off, (off_t)p.len, POSIX_FADV_DONTNEED);
    return m.hex() == p.md5 ? KRead::Ok : KRead::Differs;
}

KRead flash_spans(const std::string node[2], const std::vector<KSpan>& spans, const std::atomic<bool>* cancel)
{
    int fd[2] = {::open(node[0].c_str(), O_RDONLY | O_CLOEXEC), ::open(node[1].c_str(), O_RDONLY | O_CLOEXEC)};
    std::vector<uint8_t> buf(kBlock);
    KRead r = fd[0] < 0 || fd[1] < 0 ? KRead::Io : KRead::Ok;
    for (size_t i = 0; r == KRead::Ok && i < spans.size(); i++) {
        int err = 0;
        if (spans[i].kind == KPiece::Chunk)
            r = flash_chunk(fd[spans[i].part], spans[i], buf, nullptr, -1, err, cancel);
    }
    for (int f : fd)
        if (f >= 0)
            ::close(f);
    return r;
}

KRead flash_images(const std::string node[2], const std::vector<UptImage>& imgs, const std::atomic<bool>* cancel)
{
    std::vector<KSpan> spans;
    for (const UptImage& m : imgs)
        for (const UptChunk& c : m.chunks)
            spans.push_back({KPiece::Chunk, 0, c.size, c.at, m.kernel ? 0 : 1, c.md5});
    return flash_spans(node, spans, cancel);
}

bool scan(int fd, uint64_t size, const std::vector<UptImage>& imgs, KSeed* s, Scan& sc, const std::atomic<bool>* cancel)
{
    std::vector<KSpan> ex;
    for (const UptImage& m : imgs)
        for (const UptChunk& c : m.chunks)
            ex.push_back({KPiece::Chunk, (uint64_t)c.lba * iso::kSector, c.size, c.at, m.kernel ? 0 : 1, c.md5});
    std::sort(ex.begin(), ex.end(), [](const KSpan& x, const KSpan& y) { return x.at < y.at; });
    bool fits = true;
    for (size_t i = 0; i < ex.size(); i++)
        fits = fits && ex[i].at + ex[i].len <= size && (i == 0 || ex[i].at >= ex[i - 1].at + ex[i - 1].len);
    if (!fits) {
        ex.clear();
        sc.chunks = false;
    }
    bool keep = s && !ex.empty();
    sig::Sha256 ha, hb;
    Md5 whole, cm;
    std::vector<uint8_t> buf(kBlock);
    size_t next = 0;
    for (uint64_t pos = 0; pos < size;) {
        if (cut(cancel))
            return false;
        bool in = next < ex.size() && pos >= ex[next].at;
        uint64_t end = in ? ex[next].at + ex[next].len : next < ex.size() ? ex[next].at : size;
        uint64_t n = std::min<uint64_t>(end - pos, buf.size());
        if (!in && keep)
            n = std::min<uint64_t>(n, iso::kSector - pos % iso::kSector);
        if (!iso::read_at(fd, pos, buf.data(), (size_t)n))
            return false;
        whole.update(buf.data(), (size_t)n);
        if (pos < sc.trail)
            ha.add(buf.data(), (size_t)std::min<uint64_t>(n, sc.trail - pos));
        if (sc.side)
            hb.add(buf.data(), (size_t)n);
        if (in) {
            cm.update(buf.data(), (size_t)n);
            if (pos + n == end) {
                sc.chunks = sc.chunks && cm.hex() == ex[next].md5;
                if (keep)
                    s->spans.push_back(ex[next]);
                cm = Md5{};
                next++;
            }
        } else if (keep) {
            bool zero = std::all_of(buf.data(), buf.data() + n, [](uint8_t c) { return c == 0; });
            KPiece k = zero ? KPiece::Zero : KPiece::Data;
            if (!s->spans.empty() && s->spans.back().kind == k && s->spans.back().at + s->spans.back().len == pos)
                s->spans.back().len += n;
            else
                s->spans.push_back({k, pos, n});
            if (!zero)
                s->blob.append((const char*)buf.data(), (size_t)n);
        }
        pos += n;
    }
    sc.md5 = whole.hex();
    ha.end(sc.a);
    hb.end(sc.b);
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    return true;
}

std::string file_md5(const std::string& path, const std::atomic<bool>* cancel)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    Scan sc;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
              scan(fd, (uint64_t)st.st_size, {}, nullptr, sc, cancel);
    if (fd >= 0)
        ::close(fd);
    return ok ? sc.md5 : "";
}

std::string sidecar(const std::string& path)
{
    std::vector<uint8_t> raw;
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) ||
        !read_file(path, raw, sig::kFwStatementMax, O_NOFOLLOW | O_NONBLOCK))
        return "";
    return std::string(raw.begin(), raw.end());
}

bool file_seed(const KJob& j, const std::string node[2], const std::string& path, KSeed& s,
               const std::atomic<bool>* cancel)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat fs;
    if (fd < 0 || fstat(fd, &fs) != 0 || !S_ISREG(fs.st_mode)) {
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    uint64_t size = (uint64_t)fs.st_size, body = 0, side_body = 0;
    std::string sp = path + ".sig";
    sig::FwStatement st, ss;
    sig::FwForm form = sig::FwForm::None, side_form = sig::FwForm::None;
    bool sg = sig::fw_read(fd, size, sp.c_str(), board::kName, st, body, form) == sig::FwCheck::Ok &&
              (form == sig::FwForm::Trailer || form == sig::FwForm::Sidecar);
    bool side = sg && form == sig::FwForm::Trailer && !sidecar(sp).empty() &&
                sig::fw_read(fd, size, sp.c_str(), board::kName, ss, side_body, side_form, false) ==
                    sig::FwCheck::Ok &&
                side_form == sig::FwForm::Sidecar;
    std::vector<UptImage> imgs;
    bool ok = sg && v1_images(fd, imgs) == UptCheck::Ok && flash_images(node, imgs, cancel) == KRead::Ok;
    KSeed c;
    Scan sc;
    sc.trail = body;
    sc.side = side;
    ok = ok && scan(fd, size, imgs, &c, sc, cancel) && sc.chunks && st.size == body &&
         memcmp(sc.a, st.sha, sig::kShaLen) == 0;
    bool side_ok = form == sig::FwForm::Sidecar || (side && ss.size == size && memcmp(sc.b, ss.sha, sig::kShaLen) == 0);
    ::close(fd);
    if (!ok)
        return false;
    std::string v = fw_name_ok(st.version) ? st.version : j.run.substr(0, 8);
    c.cid = j.cid;
    c.board = board::kName;
    c.twin = c.board + ".upt." + v + "-" + sc.md5.substr(0, 8) + ".bak";
    c.md5 = sc.md5;
    c.build = j.run;
    c.run = j.run;
    c.size = size;
    if (!record_ok(c))
        return false;
    if (side_ok)
        c.sig = sidecar(sp);
    log_event("funeos: format K: %s, the running firmware, becomes K as %s\n", path.c_str(), c.twin.c_str());
    s = std::move(c);
    return true;
}

bool running_seed(const KJob& j, const std::string node[2], KSeed& s, std::string& why, const std::atomic<bool>* cancel)
{
    FwWalk w = fw_walk(j.card, board::kName, kFwEntries, kFwWalkMs, [] { return clock_ms(CLOCK_MONOTONIC); });
    fw_newest(w.found);
    int n = 0;
    for (const FwImage& f : w.found) {
        if (cut(cancel) || n++ >= kFwIdentify)
            break;
        FwImage m = fw_identify(f.path, board::kName, 0);
        if (m.cls == FwClass::Signed && m.hide == FwHide::None && m.id && m.build == j.run &&
            file_seed(j, node, f.path, s, cancel))
            return true;
    }
    why = "no signed file of the running firmware on the card matches the flash";
    return false;
}

void seed_put(const KJob& j, const KSeed& s, KDone& d)
{
    d.twin = s.twin;
    KEnd e = seed_write(j.dir, s, d.why, d.err);
    if (e != KEnd::Seed) {
        kseed_drop(j.dir, j.cid);
        d.end = e;
        return;
    }
    kseed_prune(j.dir, j.run, kSeedsMax - 1, j.cid);
    d.end = KEnd::Seed;
    d.fresh = true;
}

KDone prep(const KJob& j, const std::atomic<bool>* cancel)
{
    KDone d;
    d.prep = true;
    d.end = KEnd::Neither;
    std::string node[2];
    if (!flash_nodes(j.root, node, d.why))
        return d;
    KSeed old;
    if (seed_read(j.dir, j.cid, old)) {
        KRead r = old.run == j.run ? flash_spans(node, old.spans, cancel) : KRead::Differs;
        if (r == KRead::Cut) {
            d.end = KEnd::Cut;
            return d;
        }
        if (r == KRead::Ok) {
            d.end = KEnd::Seed;
            d.twin = old.twin;
            return d;
        }
        if (r == KRead::Io) {
            d.why = "the flash does not read, the seed of this card kept";
            return d;
        }
        log_event("funeos: format K: the seed of this card does not match the flash, dropped\n");
        kseed_drop(j.dir, j.cid);
    }
    if (!j.mounted)
        return d;
    std::string b = board::kName, other = b == "v1" ? "r1" : "v1";
    std::string rec = j.card + "/" + b + ".upt.k";
    struct stat ls;
    if (lstat((j.card + "/" + other + ".upt.k").c_str(), &ls) == 0)
        log_event("funeos: format K: the %s K on the card goes with the format\n", other.c_str());
    FwRecord k;
    if (lstat(rec.c_str(), &ls) != 0)
        return d;
    if (!fw_record(read_small(rec), b, k)) {
        d.why = b + ".upt.k fails its checks";
        return d;
    }
    std::string kpath = j.card + "/" + k.twin;
    int fd = ::open(kpath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &ls) != 0 || !S_ISREG(ls.st_mode)) {
        if (fd >= 0)
            ::close(fd);
        d.why = k.twin + " does not read";
        return d;
    }
    uint64_t size = (uint64_t)ls.st_size, body = 0;
    sig::FwStatement kst;
    sig::FwForm form = sig::FwForm::None;
    bool stated =
        sig::fw_read(fd, size, (kpath + ".sig").c_str(), board::kName, kst, body, form) == sig::FwCheck::Ok &&
        (form == sig::FwForm::Trailer || form == sig::FwForm::Sidecar);
    std::vector<UptImage> imgs;
    KRead fl = v1_images(fd, imgs) == UptCheck::Ok ? flash_images(node, imgs, cancel) : KRead::Differs;
    bool own = fl == KRead::Ok && suffix_ok(k.twin, k.md5);
    if (!own)
        imgs.clear();
    KSeed s;
    Scan sc;
    bool whole = fl != KRead::Cut && scan(fd, size, imgs, own ? &s : nullptr, sc, cancel);
    ::close(fd);
    if (cut(cancel)) {
        d.end = KEnd::Cut;
        return d;
    }
    if (fl == KRead::Io) {
        d.why = "the flash does not read";
        return d;
    }
    if (!whole || sc.md5 != k.md5) {
        d.why = k.twin + " does not match its record";
        return d;
    }
    if (own && sc.chunks) {
        s.cid = j.cid;
        s.board = b;
        s.twin = k.twin;
        s.md5 = k.md5;
        s.build = k.build;
        s.run = j.run;
        s.size = size;
        s.sig = sidecar(kpath + ".sig");
        seed_put(j, s, d);
        return d;
    }
    if (!stated) {
        d.why = k.twin + " has no statement that checks";
        return d;
    }
    if (kst.seq >= j.seq) {
        d.why = k.twin + " is not older than the running firmware";
        return d;
    }
    if (!j.older) {
        d.why = "safe mode, or the running firmware before its healthy point";
        return d;
    }
    if (!running_seed(j, node, s, d.why, cancel)) {
        if (cut(cancel))
            d.end = KEnd::Cut;
        return d;
    }
    seed_put(j, s, d);
    return d;
}

KRoot root_files(const KJob& j, const KSeed& s, const std::atomic<bool>* cancel)
{
    struct stat st;
    std::string rec = j.card + "/" + s.board + ".upt.k", root = j.card + "/" + s.board + ".upt";
    if (lstat((j.card + "/update.upt").c_str(), &st) == 0)
        return KRoot::Foreign;
    if (lstat(rec.c_str(), &st) == 0) {
        FwRecord r;
        return fw_record(read_small(rec), s.board, r) && r.twin == s.twin && r.md5 == s.md5 ? KRoot::Placed
                                                                                            : KRoot::Foreign;
    }
    if (lstat(root.c_str(), &st) != 0)
        return KRoot::Clear;
    if (!S_ISREG(st.st_mode) || (uint64_t)st.st_size != s.size)
        return KRoot::Foreign;
    std::string m = file_md5(root, cancel);
    return cut(cancel) ? KRoot::Cut : m == s.md5 ? KRoot::Clear : KRoot::Foreign;
}

int cardfw(const std::vector<std::string>& args, const std::atomic<bool>* cancel, std::string& out)
{
    std::vector<std::string> argv = {kCardfwBin};
    argv.insert(argv.end(), args.begin(), args.end());
    bool bound = false;
    out.clear();
    int rc = spawn_for(argv, kCardfwMs, cancel, out, bound);
    for (const std::string& l : iso::lines(out)) {
        if (l.empty())
            continue;
        if (rc == 0 && !bound)
            log_event("funeos: format K: %s\n", l.c_str());
        else
            fprintf(stderr, "funeos: format K: %s\n", l.c_str());
    }
    if (bound && !cut(cancel))
        fprintf(stderr, "funeos: format K: funeos-cardfw %s stopped at its bound\n", args[0].c_str());
    return bound ? -1 : rc;
}

KEnd refusal(const std::string& out)
{
    if (out.find(": card has other partitions") != std::string::npos)
        return KEnd::Kept;
    for (const char* w : {"refused", "does not end in the md5", "exists with md5", "exists, no first record"})
        if (out.find(w) != std::string::npos)
            return KEnd::Dropped;
    return KEnd::Kept;
}

KEnd play_wait(const KJob& j, const std::atomic<bool>* cancel)
{
    int64_t t0 = clock_ms(CLOCK_MONOTONIC);
    while (!j.screen && read_small(j.data + "/state.json").find("\"status\":\"playing\"") != std::string::npos) {
        if (clock_ms(CLOCK_MONOTONIC) - t0 >= kPlayWaitMs)
            return KEnd::Kept;
        for (int i = 0; i < 20; i++) {
            if (cut(cancel))
                return KEnd::Cut;
            usleep(100000);
        }
    }
    return cut(cancel) ? KEnd::Cut : KEnd::Placed;
}

KEnd push_ready(const KJob& j, const std::atomic<bool>* cancel, const std::atomic<bool>* power, std::string& why)
{
    for (int64_t t0 = clock_ms(CLOCK_MONOTONIC); web_cardfw_held();) {
        if (cut(cancel))
            return KEnd::Cut;
        if (clock_ms(CLOCK_MONOTONIC) - t0 >= kLockWaitMs) {
            why = "the card writer lock stays held";
            return KEnd::Kept;
        }
        usleep(200000);
    }
    if (!power->load()) {
        why = "battery low";
        return KEnd::Kept;
    }
    struct stat cs, ps;
    if (stat(j.card.c_str(), &cs) != 0 || stat(dir_of(j.card).c_str(), &ps) != 0 || cs.st_dev == ps.st_dev) {
        why = "the card is not mounted";
        return KEnd::Kept;
    }
    return KEnd::Placed;
}

KEnd push(const KJob& j, const KSeed& s, const std::string node[2], const std::atomic<bool>* cancel, std::string& why)
{
    std::string p = j.card + "/" + s.twin + ".push", sp = j.card + "/" + s.twin + ".sig.push";
    int in[2] = {::open(node[0].c_str(), O_RDONLY | O_CLOEXEC), ::open(node[1].c_str(), O_RDONLY | O_CLOEXEC)};
    int out = in[0] >= 0 && in[1] >= 0 ? ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
    KEnd e = KEnd::Placed;
    if (out < 0) {
        why = std::string(in[0] < 0 || in[1] < 0 ? "the flash does not open: " : "push not opened: ") + strerror(errno);
        e = KEnd::Kept;
    }
    Md5 whole;
    std::vector<uint8_t> buf(kBlock);
    size_t data = 0;
    for (size_t i = 0; e == KEnd::Placed && i < s.spans.size(); i++) {
        const KSpan& x = s.spans[i];
        int err = 0;
        if (x.kind == KPiece::Chunk) {
            KRead r = flash_chunk(in[x.part], x, buf, &whole, out, err, cancel);
            e = r == KRead::Ok   ? KEnd::Placed
                : r == KRead::Cut ? KEnd::Cut
                : r == KRead::Io  ? KEnd::Kept
                                  : KEnd::Dropped;
            if (r == KRead::Io)
                why = std::string("push: ") + strerror(err);
            else if (r == KRead::Differs)
                why = "the flash differs from the seed";
            continue;
        }
        if (x.kind == KPiece::Data) {
            whole.update(s.blob.data() + data, (size_t)x.len);
            err = put(out, s.blob.data() + data, (size_t)x.len);
            data += (size_t)x.len;
        } else {
            std::fill(buf.begin(), buf.end(), 0);
            for (uint64_t left = x.len; left > 0 && !err;) {
                size_t n = (size_t)std::min<uint64_t>(left, buf.size());
                whole.update(buf.data(), n);
                err = put(out, buf.data(), n);
                left -= n;
            }
        }
        if (err) {
            why = std::string("push: ") + strerror(err);
            e = KEnd::Kept;
        }
    }
    if (e == KEnd::Placed && fsync(out) != 0) {
        why = std::string("push fsync: ") + strerror(errno);
        e = KEnd::Kept;
    }
    if (out >= 0) {
        posix_fadvise(out, 0, 0, POSIX_FADV_DONTNEED);
        ::close(out);
    }
    for (int f : in)
        if (f >= 0)
            ::close(f);
    if (e == KEnd::Placed && whole.hex() != s.md5) {
        why = "the rebuilt file differs from the seed's md5";
        e = KEnd::Dropped;
    }
    if (e == KEnd::Placed && !s.sig.empty() && !write_atomic(sp, s.sig.data(), s.sig.size())) {
        why = std::string("sig push: ") + strerror(errno);
        e = KEnd::Kept;
    }
    if (e != KEnd::Placed) {
        ::unlink(p.c_str());
        ::unlink(sp.c_str());
    }
    return e;
}

KDone run(const KJob& j, const std::atomic<bool>* cancel, const std::atomic<bool>* power)
{
    KDone d;
    KSeed s;
    uint32_t serial = 0;
    int tries = 0;
    bool pushed = false, io = false;
    auto quit = [&](KEnd e, const std::string& text) {
        std::string p = j.card + "/" + s.twin + ".push", sp = j.card + "/" + s.twin + ".sig.push";
        if (!s.twin.empty() && trim(read_small(j.cidf)) == j.cid) {
            if (pushed && e != KEnd::Placed) {
                ::unlink(p.c_str());
                ::unlink(sp.c_str());
            }
            ::unlink((sp + ".tmp").c_str());
        }
        if (e == KEnd::Dropped)
            kseed_drop(j.dir, j.cid);
        d.end = e;
        d.why = text;
        return d;
    };
    if (!vol_read(j.dir, j.cid, &serial, &tries))
        return quit(KEnd::Dropped, "the seed's volume record does not read");
    if (tries >= kSeedTries)
        return quit(KEnd::Dropped, std::to_string(tries) + " tries");
    if (!seed_read(j.dir, j.cid, s, &io))
        return io ? quit(KEnd::Kept, "the seed does not read") : quit(KEnd::Dropped, "the seed does not parse");
    d.twin = s.twin;
    std::string node[2], why, out;
    if (!flash_nodes(j.root, node, why))
        return quit(KEnd::Dropped, why);
    if (trim(read_small(j.cidf)) != j.cid)
        return quit(KEnd::Cut, "");
    if (board::kRecoveryCard && !j.rec)
        return quit(KEnd::Kept, "recovery cannot read the card");
    ::unlink((j.card + "/" + s.twin + ".sig.push.tmp").c_str());
    KRoot f = root_files(j, s, cancel);
    bool have = false;
    if (f == KRoot::Clear) {
        std::string tw = j.card + "/" + s.twin;
        struct stat st;
        have = lstat(tw.c_str(), &st) == 0;
        if (have && (!S_ISREG(st.st_mode) || (uint64_t)st.st_size != s.size || file_md5(tw, cancel) != s.md5))
            return cut(cancel) ? quit(KEnd::Cut, "") : quit(KEnd::Dropped, s.twin + " is on the card with other bytes");
        KEnd e = have ? KEnd::Placed : push_ready(j, cancel, power, why);
        if (e != KEnd::Placed)
            return quit(e, why);
        if (!have && !vol_write(j.dir, j.cid, serial, tries + 1))
            return quit(KEnd::Kept, "the try count not written");
        e = have ? KEnd::Placed : push(j, s, node, cancel, why);
        if (e != KEnd::Placed)
            return quit(e, why);
        pushed = !have;
        if (!power->load())
            return quit(KEnd::Kept, "battery low");
        if (cardfw({"twin", s.board, s.twin, s.md5}, cancel, out) != 0)
            return cut(cancel) ? quit(KEnd::Cut, "") : quit(refusal(out), "funeos-cardfw twin failed");
        e = play_wait(j, cancel);
        if (e != KEnd::Placed)
            return quit(e, "still playing after 120 s");
        f = root_files(j, s, cancel);
    }
    if (f == KRoot::Clear) {
        if (trim(read_small(j.cidf)) != j.cid)
            return quit(KEnd::Cut, "");
        if (!power->load())
            return quit(KEnd::Kept, "battery low");
        if (have && !vol_write(j.dir, j.cid, serial, tries + 1))
            return quit(KEnd::Kept, "the try count not written");
        if (cardfw({"place", s.board, "K", "--first", s.twin, s.md5, s.build}, cancel, out) != 0)
            return cut(cancel) ? quit(KEnd::Cut, "") : quit(refusal(out), "funeos-cardfw place failed");
    } else if (f == KRoot::Cut) {
        return quit(KEnd::Cut, "");
    } else if (f == KRoot::Foreign) {
        return quit(KEnd::Dropped, "the card root holds a known good file the run did not write");
    }
    KEnd w = play_wait(j, cancel);
    if (w != KEnd::Placed)
        return quit(w, "still playing after 120 s, K placed");
    if (cardfw({"check", "--drop", s.board}, cancel, out) != 0)
        fprintf(stderr, "funeos: format K: %s placed, funeos-cardfw check does not pass\n", s.twin.c_str());
    struct stat ms;
    if (lstat((j.data + "/cardfw.restore").c_str(), &ms) == 0)
        cardfw({"unmark", "stale"}, cancel, out);
    kseed_drop(j.dir, j.cid);
    return quit(KEnd::Placed, "");
}

}

bool kseed_held(const std::string& dir, const std::string& cid)
{
    struct stat st;
    return fw_hex32(cid) && lstat(seed_path(dir, cid).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool kseed_bind(const std::string& dir, const std::string& cid, uint32_t serial)
{
    return kseed_held(dir, cid) && vol_write(dir, cid, serial, 0);
}

bool kseed_bound(const std::string& dir, const std::string& cid, uint32_t serial)
{
    uint32_t v = 0;
    int n = 0;
    return kseed_held(dir, cid) && vol_read(dir, cid, &v, &n) && v == serial;
}

void kseed_drop(const std::string& dir, const std::string& cid)
{
    if (!fw_hex32(cid))
        return;
    for (const std::string& p : {seed_path(dir, cid), vol_path(dir, cid)}) {
        ::unlink(p.c_str());
        ::unlink((p + ".tmp").c_str());
    }
}

void kseed_prune(const std::string& dir, const std::string& run, size_t keep, const std::string& own)
{
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            names.push_back(e->d_name);
        closedir(d);
    }
    std::vector<std::pair<int64_t, std::string>> seeds;
    for (const std::string& n : names) {
        std::string cid = n.substr(0, n.find('.'));
        struct stat st;
        KSeed s;
        if (!fw_hex32(cid))
            continue;
        if (n != cid) {
            if (!kseed_held(dir, cid))
                ::unlink((dir + "/" + n).c_str());
            continue;
        }
        if (cid == own)
            continue;
        if (!seed_read(dir, cid, s) || s.run != run || lstat(seed_path(dir, cid).c_str(), &st) != 0) {
            log_event("funeos: format K: seed %s not of the running firmware, dropped\n", cid.c_str());
            kseed_drop(dir, cid);
            continue;
        }
        seeds.push_back({(int64_t)st.st_mtime, cid});
    }
    std::sort(seeds.begin(), seeds.end());
    for (size_t i = 0; i + keep < seeds.size(); i++) {
        log_event("funeos: format K: seed %s dropped, %zu seeds kept\n", seeds[i].second.c_str(), keep);
        kseed_drop(dir, seeds[i].second);
    }
}

KKeeper::~KKeeper() { stop(); }

void KKeeper::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool KKeeper::start(const KJob& j)
{
    if (th_.joinable())
        return false;
    done_ = false;
    cancel_ = false;
    job_ = j;
    th_ = std::thread([this] {
        lower_priority(job_.prep ? 10 : 19, true);
        out_ = job_.prep ? prep(job_, &cancel_) : run(job_, &cancel_, &power_);
        done_ = true;
    });
    return true;
}

bool KKeeper::take(KDone& d)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    d = out_;
    return true;
}

}
