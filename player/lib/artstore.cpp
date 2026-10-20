#include "artstore.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "section.h"
#include "util.h"

namespace fd {

namespace {

constexpr char kInfoMagic[6] = {'F', 'D', 'A', 'R', 'T', '3'};
constexpr char kInfoMagic2[6] = {'F', 'D', 'A', 'R', 'T', '2'};
constexpr char kOriginMagic[6] = {'F', 'D', 'O', 'R', 'G', '1'};
constexpr size_t kMaxParts = 4;
constexpr int64_t kTouchFrom = 1735689600;

std::string hex16(uint64_t key)
{
    char b[24];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)key);
    return b;
}

std::string info_bytes(const ArtistEntry& e)
{
    std::string b(kInfoMagic, sizeof kInfoMagic);
    auto put16 = [&](size_t n) {
        b.push_back((char)(n & 0xFF));
        b.push_back((char)(n >> 8 & 0xFF));
    };
    for (int i = 0; i < 4; i++)
        b.push_back((char)(e.crc >> (8 * i) & 0xFF));
    for (int i = 0; i < 4; i++)
        b.push_back((char)(e.size >> (8 * i) & 0xFF));
    put16(e.name.size());
    b += e.name;
    put16(e.mbid.size());
    b += e.mbid;
    b.push_back(e.wrong ? 1 : 0);
    put16(e.source.size());
    b += e.source;
    put16(e.credit.size());
    b += e.credit;
    return b;
}

bool parse_info(const std::vector<uint8_t>& b, ArtistEntry& e)
{
    if (b.size() < sizeof kInfoMagic + 12)
        return false;
    bool v3 = memcmp(b.data(), kInfoMagic, sizeof kInfoMagic) == 0;
    if (!v3 && memcmp(b.data(), kInfoMagic2, sizeof kInfoMagic2) != 0)
        return false;
    size_t at = sizeof kInfoMagic;
    auto get32 = [&] {
        uint32_t v = (uint32_t)b[at] | (uint32_t)b[at + 1] << 8 | (uint32_t)b[at + 2] << 16 | (uint32_t)b[at + 3] << 24;
        at += 4;
        return v;
    };
    e.crc = get32();
    e.size = get32();
    auto take = [&](std::string& out) {
        if (at + 2 > b.size())
            return false;
        size_t n = (size_t)b[at] | (size_t)b[at + 1] << 8;
        at += 2;
        if (at + n > b.size())
            return false;
        out.assign((const char*)b.data() + at, n);
        at += n;
        return true;
    };
    if (!take(e.name) || !take(e.mbid))
        return false;
    if (!v3)
        return at == b.size();
    if (at >= b.size())
        return false;
    e.wrong = b[at++] != 0;
    return take(e.source) && take(e.credit) && at == b.size();
}

bool same_meta(const ArtistEntry& e, const ImgHead& h)
{
    return e.wrong == h.wrong && e.source == h.source && e.credit == h.credit;
}

bool pwrite_all(int fd, const uint8_t* p, size_t n, off_t off)
{
    while (n > 0) {
        ssize_t r = pwrite(fd, p, n, off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (r == 0)
                errno = EIO;
            return false;
        }
        p += r;
        n -= (size_t)r;
        off += r;
    }
    return true;
}

bool same_head(const ImgHead& a, const ImgHead& b)
{
    return a.name == b.name && a.total == b.total && a.crc == b.crc && a.w == b.w && a.h == b.h;
}

}

uint64_t artist_key(std::string_view name) { return hash64(fold_lower(trim(name))); }

std::string cap_meta(const std::string& s)
{
    if (s.size() <= kArtMetaBytes)
        return s;
    size_t n = kArtMetaBytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)
        n--;
    return s.substr(0, n);
}

bool jpeg_frame(const uint8_t* b, size_t n, int& w, int& h)
{
    if (n < 4 || b[0] != 0xFF || b[1] != 0xD8)
        return false;
    size_t i = 2;
    while (i + 4 <= n) {
        if (b[i] != 0xFF)
            return false;
        if (b[i + 1] == 0xFF) {
            i++;
            continue;
        }
        int m = b[i + 1];
        size_t len = (size_t)b[i + 2] << 8 | b[i + 3];
        if (m == 0xC0 || m == 0xC1) {
            if (i + 10 > n)
                return false;
            h = b[i + 5] << 8 | b[i + 6];
            w = b[i + 7] << 8 | b[i + 8];
            return b[i + 9] == 1 || b[i + 9] == 3;
        }
        if ((m >= 0xC2 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) || m == 0xDA)
            return false;
        i += 2 + len;
    }
    return false;
}

void ArtistStore::open(const std::string& art, int w, int h, uint32_t chunk, uint32_t max_bytes, uint64_t cap)
{
    art_ = art;
    w_ = w;
    h_ = h;
    chunk_ = std::max<uint32_t>(1, chunk);
    max_ = max_bytes;
    cap_ = cap;
}

void ArtistStore::close()
{
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
    cur_ = 0;
}

Rebuild ArtistStore::reset(const std::atomic<bool>* stop, const ArtOptions* o)
{
    close();
    parts_.clear();
    std::string dir = art_ + "/push";
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            if (stop && stop->load()) {
                closedir(d);
                return Rebuild::Cut;
            }
            if (e->d_name[0] != '.')
                unlink((dir + "/" + e->d_name).c_str());
        }
        closedir(d);
    }
    return rebuild(stop, o);
}

void ArtistStore::clear()
{
    entries_.clear();
    origins_.clear();
    origins_dirty_ = origins_failed_ = false;
}

std::string ArtistStore::image_path(uint64_t key) const
{
    char sub[8];
    snprintf(sub, sizeof sub, "%02x", (unsigned)(key & 0xFF));
    return art_ + "/artist/" + sub + "/" + hex16(key) + ".jpg";
}

std::string ArtistStore::part_path(uint64_t key) const { return art_ + "/push/" + hex16(key) + ".part"; }

std::vector<std::pair<uint64_t, uint32_t>> ArtistStore::keys() const
{
    std::vector<std::pair<uint64_t, uint32_t>> k;
    k.reserve(entries_.size());
    for (const ArtistEntry& e : entries_)
        k.push_back({e.key, e.crc});
    std::sort(k.begin(), k.end());
    return k;
}

uint64_t ArtistStore::bytes() const
{
    uint64_t n = 0;
    for (const ArtistEntry& e : entries_)
        n += e.size;
    return n;
}

Rebuild ArtistStore::rebuild(const std::atomic<bool>* stop, const ArtOptions* o)
{
    std::vector<ArtistEntry> found;
    std::string root = art_ + "/artist";
    error_.clear();
    auto fail = [&](int e, const std::string& path) {
        if (error_.empty())
            error_ = path + ": " + strerror(e);
    };
    auto cut = [&] { return stop && stop->load(); };
    DIR* d = opendir(root.c_str());
    if (!d) {
        if (errno != ENOENT) {
            fail(errno, root);
            return Rebuild::Incomplete;
        }
        entries_.clear();
        return Rebuild::Complete;
    }
    int n = 0;
    for (;;) {
        if (++n % 32 == 0 && cut())
            break;
        errno = 0;
        dirent* s = readdir(d);
        if (!s) {
            if (errno)
                fail(errno, root);
            break;
        }
        if (strlen(s->d_name) != 2 || s->d_name[0] == '.')
            continue;
        if (cut())
            break;
        if (o && o->on_dir && stop)
            o->on_dir(*stop);
        if (cut())
            break;
        std::string sub = root + "/" + s->d_name;
        int fe = o && o->fail_dir ? o->fail_dir(s->d_name) : 0;
        DIR* sd = fe ? nullptr : opendir(sub.c_str());
        if (!sd) {
            int e = fe ? fe : errno;
            if (e != ENOENT)
                fail(e, sub);
            continue;
        }
        for (int m = 1;; m++) {
            if (m % 32 == 0 && cut())
                break;
            errno = 0;
            dirent* f = readdir(sd);
            if (!f) {
                if (errno)
                    fail(errno, sub);
                break;
            }
            std::string fn = f->d_name;
            if (fn.size() == 20 && fn.compare(16, 4, ".inf") == 0) {
                if (access((sub + "/" + fn.substr(0, 16) + ".jpg").c_str(), F_OK) != 0) {
                    if (errno == ENOENT)
                        unlink((sub + "/" + fn).c_str());
                    else
                        fail(errno, sub + "/" + fn.substr(0, 16) + ".jpg");
                }
                continue;
            }
            if (fn.size() > 4 && fn.compare(fn.size() - 4, 4, ".tmp") == 0) {
                unlink((sub + "/" + fn).c_str());
                continue;
            }
            if (fn.size() != 20 || fn.compare(16, 4, ".jpg") != 0)
                continue;
            ArtistEntry e;
            char* end = nullptr;
            std::string hex = fn.substr(0, 16);
            e.key = strtoull(hex.c_str(), &end, 16);
            if (!end || *end)
                continue;
            struct stat st;
            if (stat((sub + "/" + fn).c_str(), &st) != 0) {
                if (errno != ENOENT)
                    fail(errno, sub + "/" + fn);
                continue;
            }
            e.size = (uint32_t)st.st_size;
            e.mtime = (int64_t)st.st_mtime;
            std::vector<uint8_t> b;
            ArtistEntry info;
            if (read_file(sub + "/" + fn.substr(0, 16) + ".inf", b, 4096) && parse_info(b, info)) {
                e.name = info.name;
                e.mbid = info.mbid;
                e.source = info.source;
                e.credit = info.credit;
                e.wrong = info.wrong;
                e.crc = info.size == e.size ? info.crc : 0;
            }
            found.push_back(e);
        }
        closedir(sd);
        if (cut())
            break;
    }
    closedir(d);
    if (cut())
        return Rebuild::Cut;
    if (!error_.empty())
        return Rebuild::Incomplete;
    std::sort(found.begin(), found.end(), [](const ArtistEntry& a, const ArtistEntry& b) { return a.key < b.key; });
    entries_.swap(found);
    load_origins();
    return Rebuild::Complete;
}

void ArtistStore::load_origins()
{
    origins_.clear();
    origins_dirty_ = origins_failed_ = false;
    std::vector<uint8_t> b;
    std::string path = art_ + "/origin.bin";
    if (!read_file(path, b, 1u << 22)) {
        if (access(path.c_str(), F_OK) == 0)
            fprintf(stderr, "funeos: art origin read failed: %s\n", strerror(errno ? errno : EIO));
        return;
    }
    uint32_t n = 0;
    if (b.size() >= 10)
        memcpy(&n, b.data() + 6, 4);
    if (b.size() < 10 || memcmp(b.data(), kOriginMagic, 6) != 0 || b.size() != 10 + (size_t)n * 9) {
        fprintf(stderr, "funeos: art origin read failed: %zu bytes, not an FDORG1 table\n", b.size());
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint64_t key;
        memcpy(&key, b.data() + 10 + (size_t)i * 9, 8);
        uint8_t bits = b[10 + (size_t)i * 9 + 8] & (kOriginLibrary | kOriginPhone);
        auto at = std::lower_bound(entries_.begin(), entries_.end(), key,
                                   [](const ArtistEntry& e, uint64_t k) { return e.key < k; });
        bool stored = at != entries_.end() && at->key == key;
        if (!bits || !stored) {
            origins_dirty_ = true;
            continue;
        }
        origins_.push_back({key, bits});
    }
    std::sort(origins_.begin(), origins_.end());
}

void ArtistStore::add_origin(uint64_t key, uint8_t bits)
{
    if (!bits)
        return;
    auto it = std::lower_bound(origins_.begin(), origins_.end(), std::make_pair(key, (uint8_t)0));
    if (it != origins_.end() && it->first == key) {
        if ((it->second | bits) == it->second)
            return;
        it->second |= bits;
    } else {
        origins_.insert(it, {key, bits});
    }
    origins_dirty_ = true;
    origins_failed_ = false;
}

void ArtistStore::drop_origin(uint64_t key)
{
    auto it = std::lower_bound(origins_.begin(), origins_.end(), std::make_pair(key, (uint8_t)0));
    if (it == origins_.end() || it->first != key)
        return;
    origins_.erase(it);
    origins_dirty_ = true;
    origins_failed_ = false;
}

uint8_t ArtistStore::origin(uint64_t key) const
{
    auto it = std::lower_bound(origins_.begin(), origins_.end(), std::make_pair(key, (uint8_t)0));
    return it != origins_.end() && it->first == key ? it->second : 0;
}

std::vector<ArtistEntry> ArtistStore::listed() const
{
    std::vector<ArtistEntry> v = entries_;
    for (ArtistEntry& e : v)
        e.origin = origin(e.key);
    return v;
}

bool ArtistStore::flush_origins()
{
    if (!origins_dirty_)
        return true;
    std::vector<uint8_t> b(kOriginMagic, kOriginMagic + 6);
    uint32_t n = (uint32_t)origins_.size();
    b.resize(10 + (size_t)n * 9);
    memcpy(b.data() + 6, &n, 4);
    for (uint32_t i = 0; i < n; i++) {
        memcpy(b.data() + 10 + (size_t)i * 9, &origins_[i].first, 8);
        b[10 + (size_t)i * 9 + 8] = origins_[i].second;
    }
    std::string path = art_ + "/origin.bin";
    errno = 0;
    if (!mkdirs(art_) || !write_atomic(path, b.data(), b.size(), path + ".tmp")) {
        fprintf(stderr, "funeos: art origin write failed: %s\n", strerror(errno ? errno : EIO));
        origins_failed_ = true;
        return false;
    }
    origins_dirty_ = origins_failed_ = false;
    return true;
}

bool ArtistStore::tag(const std::string& name, uint8_t bits)
{
    uint64_t key = artist_key(name);
    auto it = std::lower_bound(entries_.begin(), entries_.end(), key,
                               [](const ArtistEntry& e, uint64_t k) { return e.key < k; });
    if (it == entries_.end() || it->key != key)
        return false;
    add_origin(key, bits);
    return true;
}

uint32_t ArtistStore::prune(const std::vector<uint64_t>& keep, const std::vector<uint64_t>& old, uint64_t& bytes)
{
    uint32_t n = 0;
    bytes = 0;
    for (auto it = entries_.begin(); it != entries_.end();) {
        uint8_t bits = origin(it->key);
        bool kept = std::binary_search(keep.begin(), keep.end(), it->key);
        bool gone = !trim(it->name).empty() && !kept &&
                    (bits == kOriginLibrary || (!bits && std::binary_search(old.begin(), old.end(), it->key)));
        if (!gone) {
            ++it;
            continue;
        }
        std::string jpg = image_path(it->key);
        unlink(jpg.c_str());
        unlink((jpg.substr(0, jpg.size() - 4) + ".inf").c_str());
        fsync_dir(dir_of(jpg));
        drop_origin(it->key);
        bytes += it->size;
        n++;
        it = entries_.erase(it);
    }
    return n;
}

ArtistStore::Part* ArtistStore::part(uint64_t key)
{
    for (Part& p : parts_)
        if (p.key == key)
            return &p;
    return nullptr;
}

void ArtistStore::drop_part(uint64_t key)
{
    if (cur_ == key)
        close();
    unlink(part_path(key).c_str());
    parts_.erase(std::remove_if(parts_.begin(), parts_.end(), [&](const Part& p) { return p.key == key; }),
                 parts_.end());
}

bool ArtistStore::cut(Part& p, uint32_t len)
{
    if (ftruncate(fd_, (off_t)len) != 0)
        return false;
    p.len = len;
    p.crc = 0;
    std::vector<uint8_t> b(std::min<uint32_t>(len, 65536));
    for (uint32_t at = 0; at < len;) {
        size_t n = std::min<size_t>(b.size(), len - at);
        ssize_t r = pread(fd_, b.data(), n, (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p.crc = crc32(b.data(), (size_t)r, p.crc);
        at += (uint32_t)r;
    }
    return true;
}

bool ArtistStore::write_info(const ArtistEntry& e)
{
    std::string jpg = image_path(e.key), info = jpg.substr(0, jpg.size() - 4) + ".inf";
    std::string ib = info_bytes(e);
    return write_atomic(info, ib.data(), ib.size(), info + ".tmp");
}

PushCode ArtistStore::begin(const ImgHead& in, uint32_t& offset, uint32_t& prefix_crc)
{
    offset = prefix_crc = 0;
    close();
    ImgHead h = in;
    h.source = cap_meta(in.source);
    h.credit = cap_meta(in.credit);
    if (trim(h.name).empty() || h.total == 0)
        return PushCode::BadValue;
    if (h.total > max_)
        return PushCode::TooBig;
    if (h.w != w_ || h.h != h_)
        return PushCode::BadValue;
    uint64_t key = artist_key(h.name);
    if (std::any_of(entries_.begin(), entries_.end(), [&](const ArtistEntry& e) { return e.key == key; }))
        add_origin(key, h.origin);
    for (ArtistEntry& e : entries_)
        if (e.key == key && e.crc == h.crc && e.size == h.total) {
            if (!same_meta(e, h)) {
                ArtistEntry n = e;
                n.wrong = h.wrong;
                n.source = h.source;
                n.credit = h.credit;
                if (write_info(n))
                    e = n;
            }
            offset = h.total;
            prefix_crc = h.crc;
            return PushCode::Ok;
        }
    if (!mkdirs(art_ + "/push"))
        return PushCode::Busy;
    Part* p = part(key);
    if (p && !same_head(p->head, h)) {
        drop_part(key);
        p = nullptr;
    }
    if (p)
        p->head = h;
    bool fresh = !p;
    fd_ = ::open(part_path(key).c_str(), O_RDWR | O_CREAT | O_CLOEXEC | (fresh ? O_TRUNC : 0), 0644);
    if (fd_ < 0) {
        if (p)
            drop_part(key);
        return errno == ENOSPC ? PushCode::NoSpace : PushCode::Busy;
    }
    if (fresh) {
        Part np;
        np.key = key;
        np.head = h;
        parts_.push_back(np);
        p = &parts_.back();
    }
    p->seq = ++seq_;
    struct stat st;
    if (fstat(fd_, &st) != 0 || (uint64_t)st.st_size != p->len) {
        p->len = 0;
        p->crc = 0;
        if (ftruncate(fd_, 0) != 0) {
            drop_part(key);
            return PushCode::WriteError;
        }
    }
    uint32_t whole = p->len / chunk_ * chunk_;
    if (whole >= h.total)
        whole = (h.total - 1) / chunk_ * chunk_;
    if (whole != p->len && !cut(*p, whole)) {
        drop_part(key);
        return PushCode::WriteError;
    }
    cur_ = key;
    while (parts_.size() > kMaxParts) {
        auto old = std::min_element(parts_.begin(), parts_.end(),
                                    [](const Part& a, const Part& b) { return a.seq < b.seq; });
        drop_part(old->key);
    }
    p = part(key);
    offset = p->len;
    prefix_crc = p->len ? p->crc : 0;
    return PushCode::Ok;
}

PushCode ArtistStore::data(uint32_t offset, const uint8_t* b, size_t n)
{
    Part* p = cur_ ? part(cur_) : nullptr;
    if (!p || fd_ < 0)
        return PushCode::Busy;
    if (offset == 0 && p->len > 0 && !cut(*p, 0))
        return PushCode::WriteError;
    if (offset != p->len)
        return PushCode::WriteError;
    if ((uint64_t)p->len + n > p->head.total)
        return PushCode::BadValue;
    if (!pwrite_all(fd_, b, n, (off_t)p->len)) {
        int e = errno;
        if (ftruncate(fd_, (off_t)p->len) != 0)
            p->len = 0;
        return e == ENOSPC ? PushCode::NoSpace : PushCode::WriteError;
    }
    p->len += (uint32_t)n;
    p->crc = crc32(b, n, p->crc);
    return PushCode::Ok;
}

PushCode ArtistStore::end(uint32_t crc)
{
    Part* p = cur_ ? part(cur_) : nullptr;
    if (!p || fd_ < 0) {
        close();
        return PushCode::Refused;
    }
    uint64_t key = p->key;
    ImgHead head = p->head;
    if (p->len != head.total) {
        close();
        return PushCode::BadValue;
    }
    if (crc != head.crc || p->crc != head.crc) {
        drop_part(key);
        return PushCode::Crc;
    }
    std::vector<uint8_t> b(head.total);
    size_t got = 0;
    while (got < b.size()) {
        ssize_t r = pread(fd_, b.data() + got, b.size() - got, (off_t)got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    int w = 0, h = 0;
    if (got != b.size() || crc32(b.data(), b.size()) != head.crc) {
        drop_part(key);
        return PushCode::Crc;
    }
    if (!jpeg_frame(b.data(), b.size(), w, h) || w != w_ || h != h_) {
        drop_part(key);
        return PushCode::BadValue;
    }
    std::string jpg = image_path(key), info = jpg.substr(0, jpg.size() - 4) + ".inf";
    if (!mkdirs(dir_of(jpg))) {
        close();
        return PushCode::Busy;
    }
    ArtistEntry e;
    e.key = key;
    e.name = head.name;
    e.mbid = head.mbid;
    e.source = head.source;
    e.credit = head.credit;
    e.wrong = head.wrong;
    e.crc = head.crc;
    e.size = head.total;
    unlink(info.c_str());
    if (fsync(fd_) != 0 || rename(part_path(key).c_str(), jpg.c_str()) != 0) {
        int err = errno;
        close();
        return err == ENOSPC ? PushCode::NoSpace : PushCode::WriteError;
    }
    errno = 0;
    if (!write_info(e)) {
        int err = errno;
        close();
        unlink(jpg.c_str());
        parts_.erase(std::remove_if(parts_.begin(), parts_.end(), [&](const Part& q) { return q.key == key; }),
                     parts_.end());
        entries_.erase(
            std::remove_if(entries_.begin(), entries_.end(), [&](const ArtistEntry& x) { return x.key == key; }),
            entries_.end());
        return err == ENOSPC ? PushCode::NoSpace : PushCode::WriteError;
    }
    fsync_dir(dir_of(jpg));
    struct stat st;
    e.mtime = stat(jpg.c_str(), &st) == 0 ? (int64_t)st.st_mtime : 0;
    close();
    parts_.erase(std::remove_if(parts_.begin(), parts_.end(), [&](const Part& q) { return q.key == key; }),
                 parts_.end());
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const ArtistEntry& x) { return x.key == key; }),
                   entries_.end());
    entries_.insert(std::upper_bound(entries_.begin(), entries_.end(), e,
                                     [](const ArtistEntry& a, const ArtistEntry& b) { return a.key < b.key; }),
                    e);
    add_origin(key, head.origin);
    evict(key);
    return PushCode::Ok;
}

void ArtistStore::evict(uint64_t keep)
{
    uint64_t total = bytes();
    int64_t now = (int64_t)time(nullptr);
    while (total > cap_) {
        auto old = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->key != keep && (old == entries_.end() || std::min(it->mtime, now) < std::min(old->mtime, now)))
                old = it;
        if (old == entries_.end())
            return;
        std::string jpg = image_path(old->key);
        unlink(jpg.c_str());
        unlink((jpg.substr(0, jpg.size() - 4) + ".inf").c_str());
        total -= old->size;
        drop_origin(old->key);
        entries_.erase(old);
    }
}

void ArtistStore::touch(uint64_t key, int64_t now_s)
{
    if (now_s < kTouchFrom)
        return;
    auto it = std::find_if(entries_.begin(), entries_.end(), [&](const ArtistEntry& e) { return e.key == key; });
    if (it == entries_.end())
        return;
    struct timespec ts[2] = {{(time_t)now_s, 0}, {(time_t)now_s, 0}};
    if (utimensat(AT_FDCWD, image_path(key).c_str(), ts, 0) == 0)
        it->mtime = now_s;
}

bool ArtistStore::remove(const std::string& name)
{
    uint64_t key = artist_key(name);
    if (part(key))
        drop_part(key);
    auto it = std::find_if(entries_.begin(), entries_.end(), [&](const ArtistEntry& e) { return e.key == key; });
    if (it == entries_.end())
        return false;
    std::string jpg = image_path(key);
    unlink(jpg.c_str());
    unlink((jpg.substr(0, jpg.size() - 4) + ".inf").c_str());
    fsync_dir(dir_of(jpg));
    drop_origin(key);
    entries_.erase(it);
    return true;
}

}
