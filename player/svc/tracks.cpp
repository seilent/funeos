#include "tracks.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/ifaces.h"
#include "../lib/util.h"
#include "ipc.h"

namespace fd {

namespace {

constexpr size_t kHead = 8;
constexpr size_t kStr = 256;

void put_n(std::string& o, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        o.push_back((char)(uint8_t)(v >> (8 * i)));
}

void put_str(std::string& o, const std::string& s)
{
    size_t n = std::min(s.size(), kStr);
    put_n(o, n, 2);
    o.append(s, 0, n);
}

struct In {
    const uint8_t* p;
    size_t n, at = 0;
    bool bad = false;
    uint64_t num(int k)
    {
        if (at + (size_t)k > n) {
            bad = true;
            return 0;
        }
        uint64_t v = 0;
        for (int i = k; i-- > 0;)
            v = v << 8 | p[at + (size_t)i];
        at += (size_t)k;
        return v;
    }
    std::string str()
    {
        size_t k = (size_t)num(2);
        if (bad || k > kStr || at + k > n) {
            bad = true;
            return "";
        }
        std::string s((const char*)p + at, k);
        at += k;
        return s;
    }
};

constexpr size_t kGains = 16;

std::string encode(const TrackView& v)
{
    std::string o;
    for (const std::string* s : {&v.path, &v.title, &v.artist, &v.album, &v.album_artist, &v.art, &v.artist_art})
        put_str(o, *s);
    put_n(o, v.dur_ms, 4);
    put_n(o, v.track_no, 4);
    put_n(o, v.disc_no, 4);
    put_n(o, v.rate, 4);
    put_n(o, (uint32_t)v.track_gain, 4);
    put_n(o, v.track_peak, 4);
    put_n(o, (uint32_t)v.album_gain, 4);
    put_n(o, v.album_peak, 4);
    o.shrink_to_fit();
    return o;
}

bool decode(In& in, TrackView& v, uint32_t version = kSvcTracksVersion)
{
    v = TrackView();
    v.path = in.str();
    v.title = in.str();
    v.artist = in.str();
    v.album = in.str();
    v.album_artist = in.str();
    v.art = in.str();
    if (version >= 4)
        v.artist_art = in.str();
    v.dur_ms = (uint32_t)in.num(4);
    v.track_no = (uint32_t)in.num(4);
    v.disc_no = (uint32_t)in.num(4);
    v.rate = (uint32_t)in.num(4);
    if (!in.bad && in.n - in.at >= kGains) {
        v.track_gain = (int32_t)(uint32_t)in.num(4);
        v.track_peak = (uint32_t)in.num(4);
        v.album_gain = (int32_t)(uint32_t)in.num(4);
        v.album_peak = (uint32_t)in.num(4);
    }
    std::string id;
    uint64_t key;
    if (in.bad || !svc_track_key(v.path, id, key))
        return false;
    v.service = id;
    if (!v.artist.empty())
        v.artists = {v.artist};
    return true;
}

}

bool svc_track_view(const std::string& id, const LinkField& rec, TrackView& out)
{
    LinkBody b;
    b.fields = rec.rec;
    if (!b.has("key"))
        return false;
    out = TrackView();
    out.path = svc_track_path(id, b.u("key"));
    out.service = id;
    out.title = b.str("title");
    out.artist = b.str("artist");
    if (!out.artist.empty())
        out.artists = {out.artist};
    out.album = b.str("album");
    out.album_artist = b.str("albumArtist");
    out.art = b.str("art");
    out.artist_art = b.str("artistArt");
    if (!svc_art_ref_ok(out.art) || !svc_art_ref_ok(out.artist_art))
        return false;
    out.dur_ms = (uint32_t)b.u("lengthMs");
    out.track_no = (uint32_t)b.u("trackNo");
    out.disc_no = (uint32_t)b.u("discNo");
    out.rate = (uint32_t)b.u("rate");
    if (b.has("trackGain"))
        out.track_gain = (int32_t)b.i("trackGain");
    out.track_peak = (uint32_t)b.u("trackPeak");
    if (b.has("albumGain"))
        out.album_gain = (int32_t)b.i("albumGain");
    out.album_peak = (uint32_t)b.u("albumPeak");
    return true;
}

namespace {

constexpr size_t kRecHead = 6;
constexpr size_t kRecMax = 2048;

size_t heap_of(const std::string& s) { return s.capacity() > 15 ? (s.capacity() + 1 + 31) / 16 * 16 : 0; }

bool before(uint8_t as, uint64_t ak, uint8_t bs, uint64_t bk) { return ak != bk ? ak < bk : as < bs; }

bool read_at(int fd, void* dst, size_t n, uint64_t off)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t*)dst + got, n - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        got += (size_t)r;
    }
    return true;
}

bool write_all(int fd, const void* p, size_t n)
{
    size_t done = 0;
    while (done < n) {
        ssize_t r = write(fd, (const uint8_t*)p + done, n - done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        done += (size_t)r;
    }
    return true;
}

std::string record(const std::string& rec)
{
    std::string o;
    put_n(o, rec.size(), 2);
    put_n(o, crc32(rec.data(), rec.size()), 4);
    o += rec;
    return o;
}

}

size_t SvcTracks::ram() const
{
    size_t n = index_.capacity() * sizeof(Entry) + pending_.capacity() * sizeof(Pending) +
               lru_.capacity() * sizeof(Cached) + ids_.capacity() * sizeof(std::string);
    for (const Pending& p : pending_)
        n += heap_of(p.rec);
    for (const Cached& c : lru_)
        n += heap_of(c.rec);
    for (const std::string& id : ids_)
        n += heap_of(id);
    return n;
}

uint64_t SvcTracks::history_id(uint8_t svc, uint64_t key) const
{
    char b[48];
    int n = snprintf(b, sizeof b, "%s:%016" PRIx64, ids_[svc].c_str(), key);
    return svc_history_id(std::string_view(b, (size_t)std::clamp(n, 0, (int)sizeof b - 1)));
}

bool SvcTracks::slot_of(const std::string& path, uint8_t& svc, uint64_t& key, bool add)
{
    std::string id;
    if (!svc_track_key(path, id, key))
        return false;
    for (size_t i = 0; i < ids_.size(); i++)
        if (ids_[i] == id) {
            svc = (uint8_t)i;
            return true;
        }
    if (!add || ids_.size() >= kSvcTracksIds)
        return false;
    svc = (uint8_t)ids_.size();
    ids_.push_back(id);
    return true;
}

SvcTracks::Entry* SvcTracks::find(uint8_t svc, uint64_t key)
{
    auto it = std::lower_bound(index_.begin(), index_.end(), 0, [&](const Entry& e, int) {
        return before(e.svc, e.key, svc, key);
    });
    return it != index_.end() && it->key == key && it->svc == svc ? &*it : nullptr;
}

SvcTracks::Pending* SvcTracks::find_pending(uint8_t svc, uint64_t key)
{
    for (Pending& p : pending_)
        if (p.key == key && p.svc == svc)
            return &p;
    return nullptr;
}

SvcTracks::Cached* SvcTracks::find_cached(uint8_t svc, uint64_t key)
{
    for (Cached& c : lru_)
        if (c.key == key && c.svc == svc)
            return &c;
    return nullptr;
}

bool SvcTracks::stored(const Entry& e, std::string& rec)
{
    int fd = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
    std::string b(e.len, '\0');
    bool ok = fd >= 0 && e.len > kRecHead && read_at(fd, &b[0], b.size(), e.off);
    if (fd >= 0)
        ::close(fd);
    reads_++;
    if (!ok)
        return false;
    uint32_t crc = (uint8_t)b[2] | (uint8_t)b[3] << 8 | (uint8_t)b[4] << 16 | (uint32_t)(uint8_t)b[5] << 24;
    rec = b.substr(kRecHead);
    rec.shrink_to_fit();
    if (crc32(rec.data(), rec.size()) != crc)
        return false;
    if (version_ == kSvcTracksVersion)
        return true;
    TrackView v;
    In in{(const uint8_t*)rec.data(), rec.size()};
    if (!decode(in, v, version_))
        return false;
    rec = encode(v);
    return true;
}

void SvcTracks::lru_put(uint8_t svc, uint64_t key, std::string rec)
{
    lru_drop(svc, key);
    if (rec.size() > kSvcTracksLruBytes)
        return;
    while (!lru_.empty() && (lru_.size() >= kSvcTracksLru || lru_bytes_ + rec.size() > kSvcTracksLruBytes)) {
        lru_bytes_ -= lru_.back().rec.size();
        lru_.pop_back();
    }
    lru_bytes_ += rec.size();
    lru_.insert(lru_.begin(), Cached{key, svc, std::move(rec)});
}

void SvcTracks::lru_drop(uint8_t svc, uint64_t key)
{
    for (auto it = lru_.begin(); it != lru_.end(); ++it)
        if (it->key == key && it->svc == svc) {
            lru_bytes_ -= it->rec.size();
            lru_.erase(it);
            return;
        }
}

bool SvcTracks::load(const std::string& path, uint64_t key)
{
    path_ = path;
    key_ = key;
    std::vector<Entry>().swap(index_);
    std::vector<Pending>().swap(pending_);
    std::vector<std::string>().swap(ids_);
    lru_.clear();
    lru_bytes_ = 0;
    index_.reserve(kSvcTracksRows + 1);
    pending_.reserve(kSvcTracksPendingRows);
    lru_.reserve(kSvcTracksLru);
    ids_.reserve(4);
    pending_bytes_ = file_bytes_ = live_bytes_ = 0;
    skipped_ = 0;
    evicted_dirty_ = false;
    version_ = kSvcTracksVersion;
    if (path.empty())
        return false;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    uint8_t head[kHead];
    uint32_t version = 0;
    bool ok = fstat(fd, &st) == 0 && read_at(fd, head, kHead, 0) && !memcmp(head, kSvcTracksMagic, 4);
    if (ok)
        version = head[4] | head[5] << 8 | head[6] << 16 | (uint32_t)head[7] << 24;
    ok = ok && (version == 3 || version == kSvcTracksVersion);
    if (ok)
        version_ = version;
    uint64_t size = ok ? (uint64_t)st.st_size : 0, at = kHead;
    std::vector<Entry> seen;
    std::string rec, path_in;
    while (ok && at + kRecHead <= size && at < kSvcTracksFile) {
        uint8_t h[kRecHead];
        if (!read_at(fd, h, kRecHead, at))
            break;
        size_t len = (size_t)(h[0] | h[1] << 8);
        uint32_t crc = h[2] | h[3] << 8 | h[4] << 16 | (uint32_t)h[5] << 24;
        if (!len || len > kRecMax || at + kRecHead + len > size)
            break;
        rec.resize(len);
        if (!read_at(fd, &rec[0], len, at + kRecHead))
            break;
        TrackView v;
        In in{(const uint8_t*)rec.data(), rec.size()};
        Entry e;
        if (crc32(rec.data(), rec.size()) != crc || !decode(in, v, version_) || !slot_of(v.path, e.svc, e.key, true)) {
            skipped_++;
        } else {
            e.off = (uint32_t)at;
            e.len = (uint16_t)(kRecHead + len);
            seen.push_back(e);
        }
        at += kRecHead + len;
    }
    ::close(fd);
    file_bytes_ = ok ? (size_t)at : 0;
    std::stable_sort(seen.begin(), seen.end(),
                     [](const Entry& a, const Entry& b) { return before(a.svc, a.key, b.svc, b.key); });
    for (size_t i = 0; i < seen.size(); i++) {
        if (i + 1 < seen.size() && seen[i + 1].key == seen[i].key && seen[i + 1].svc == seen[i].svc)
            continue;
        if (index_.size() < kSvcTracksRows + 1) {
            index_.push_back(seen[i]);
            live_bytes_ += seen[i].len;
        }
    }
    trim();
    return ok;
}

bool SvcTracks::put(const TrackView& v)
{
    uint8_t svc = 0;
    uint64_t key = 0;
    if (!slot_of(v.path, svc, key, true))
        return false;
    std::string rec = encode(v);
    Pending* p = find_pending(svc, key);
    if (p && p->rec == rec)
        return false;
    Entry* e = find(svc, key);
    if (!p && e) {
        Cached* c = find_cached(svc, key);
        std::string old;
        if ((c && c->rec == rec) || (!c && stored(*e, old) && old == rec))
            return false;
    }
    lru_drop(svc, key);
    bool kept = e && e->kept, had = e != nullptr;
    if (p) {
        pending_bytes_ -= p->rec.size() + kRecHead;
        p->rec = std::move(rec);
        pending_bytes_ += p->rec.size() + kRecHead;
    } else {
        if (pending_.size() >= kSvcTracksPendingRows)
            drop_pending();
        pending_bytes_ += rec.size() + kRecHead;
        Pending n;
        n.key = key;
        n.svc = svc;
        n.rec = std::move(rec);
        n.kept = kept;
        n.stored = had;
        pending_.push_back(std::move(n));
    }
    trim();
    while (pending_.size() > 1 && ram() > kSvcTracksRam)
        drop_pending();
    return true;
}

size_t SvcTracks::size() const
{
    size_t n = index_.size();
    for (const Pending& p : pending_)
        n += !p.stored;
    return n;
}

void SvcTracks::drop_pending()
{
    if (pending_.empty())
        return;
    size_t at = pending_.size();
    for (size_t i = 0; i < pending_.size() && at == pending_.size(); i++)
        if (!pending_[i].stored && !pending_[i].kept)
            at = i;
    for (size_t i = 0; i < pending_.size() && at == pending_.size(); i++)
        if (pending_[i].stored)
            at = i;
    if (at == pending_.size())
        at = 0;
    pending_bytes_ -= pending_[at].rec.size() + kRecHead;
    pending_.erase(pending_.begin() + (long)at);
    dropped_++;
}

bool SvcTracks::get(const std::string& path, TrackView& out, bool cache)
{
    uint8_t svc = 0;
    uint64_t key = 0;
    if (!slot_of(path, svc, key, false))
        return false;
    auto parse = [&](const std::string& rec) {
        In in{(const uint8_t*)rec.data(), rec.size()};
        return decode(in, out) && out.path == path;
    };
    for (size_t i = 0; i < lru_.size(); i++)
        if (lru_[i].key == key && lru_[i].svc == svc) {
            if (!cache)
                return parse(lru_[i].rec);
            if (i)
                std::rotate(lru_.begin(), lru_.begin() + (long)i, lru_.begin() + (long)i + 1);
            return parse(lru_[0].rec);
        }
    if (Pending* p = find_pending(svc, key))
        return parse(p->rec);
    Entry* e = find(svc, key);
    std::string rec;
    if (!e || !stored(*e, rec) || !parse(rec))
        return false;
    if (cache)
        lru_put(svc, key, std::move(rec));
    return true;
}

void SvcTracks::keep(const std::set<std::string>& paths, const std::vector<uint64_t>& history)
{
    std::vector<std::pair<uint64_t, uint8_t>> k;
    k.reserve(paths.size());
    for (const std::string& p : paths) {
        uint8_t svc = 0;
        uint64_t key = 0;
        if (slot_of(p, svc, key, false))
            k.push_back({key, svc});
    }
    std::sort(k.begin(), k.end());
    std::vector<uint64_t> h(history);
    std::sort(h.begin(), h.end());
    auto kept = [&](uint8_t svc, uint64_t key) {
        return std::binary_search(k.begin(), k.end(), std::make_pair(key, svc)) ||
               (!h.empty() && std::binary_search(h.begin(), h.end(), history_id(svc, key)));
    };
    for (Entry& e : index_)
        e.kept = kept(e.svc, e.key);
    for (Pending& p : pending_)
        p.kept = kept(p.svc, p.key);
}

std::vector<TrackView> SvcTracks::history(const std::vector<uint64_t>& want)
{
    std::vector<TrackView> out;
    if (want.empty())
        return out;
    std::vector<uint64_t> h(want);
    std::sort(h.begin(), h.end());
    std::vector<std::string> paths;
    for (const Entry& e : index_)
        if (std::binary_search(h.begin(), h.end(), history_id(e.svc, e.key)))
            paths.push_back(svc_track_path(ids_[e.svc], e.key));
    for (const Pending& p : pending_)
        if (!p.stored && std::binary_search(h.begin(), h.end(), history_id(p.svc, p.key)))
            paths.push_back(svc_track_path(ids_[p.svc], p.key));
    for (const std::string& p : paths) {
        TrackView v;
        if (get(p, v, false))
            out.push_back(std::move(v));
    }
    return out;
}

void SvcTracks::trim()
{
    bool logged = false;
    while (size() > kSvcTracksRows || kHead + live_bytes_ + pending_bytes_ > kSvcTracksFile) {
        Entry* old = nullptr;
        bool any_free = false;
        for (Entry& e : index_)
            if (!e.kept && (!old || e.off < old->off))
                old = &e;
        any_free = old != nullptr;
        if (!old)
            for (Entry& e : index_)
                if (!old || e.off < old->off)
                    old = &e;
        if (old) {
            if (!any_free)
                kept_evicted_++;
            live_bytes_ -= old->len;
            if (Pending* p = find_pending(old->svc, old->key))
                p->stored = false;
            else
                lru_drop(old->svc, old->key);
            index_.erase(index_.begin() + (old - index_.data()));
        } else {
            pending_bytes_ -= pending_.front().rec.size() + kRecHead;
            lru_drop(pending_.front().svc, pending_.front().key);
            pending_.erase(pending_.begin());
        }
        if (!any_free && !logged)
            fprintf(stderr, "funeos: svc: svctracks.bin full with kept rows alone, %zu kept\n", size());
        logged = logged || !any_free;
        evicted_++;
        evicted_dirty_ = true;
    }
}

bool SvcTracks::save()
{
    if (!dirty() || path_.empty())
        return true;
    std::string tmp = path_ + ".tmp";
    int out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0)
        return false;
    int in = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
    std::vector<Entry*> order;
    order.reserve(index_.size());
    for (Entry& e : index_)
        order.push_back(&e);
    std::sort(order.begin(), order.end(), [](const Entry* a, const Entry* b) { return a->off < b->off; });
    std::string buf(kSvcTracksMagic, 4);
    put_n(buf, kSvcTracksVersion, 4);
    uint64_t at = kHead;
    std::vector<Entry> next;
    next.reserve(kSvcTracksRows + 1);
    bool ok = true;
    std::string b;
    for (Entry* e : order) {
        if (find_pending(e->svc, e->key))
            continue;
        b.resize(e->len);
        if (in < 0 || e->len <= kRecHead || !read_at(in, &b[0], b.size(), e->off))
            continue;
        uint32_t crc = (uint8_t)b[2] | (uint8_t)b[3] << 8 | (uint8_t)b[4] << 16 | (uint32_t)(uint8_t)b[5] << 24;
        if ((size_t)((uint8_t)b[0] | (uint8_t)b[1] << 8) + kRecHead != b.size() ||
            crc32(b.data() + kRecHead, b.size() - kRecHead) != crc) {
            skipped_++;
            continue;
        }
        if (version_ != kSvcTracksVersion) {
            TrackView v;
            In vin{(const uint8_t*)b.data() + kRecHead, b.size() - kRecHead};
            if (!decode(vin, v, version_)) {
                skipped_++;
                continue;
            }
            b = record(encode(v));
        }
        Entry n = *e;
        n.len = (uint16_t)b.size();
        n.off = (uint32_t)at;
        next.push_back(n);
        buf += b;
        at += b.size();
        if (buf.size() >= 16384) {
            ok = ok && write_all(out, buf.data(), buf.size());
            buf.clear();
        }
    }
    for (const Pending& p : pending_) {
        std::string r = record(p.rec);
        Entry n;
        n.key = p.key;
        n.svc = p.svc;
        n.off = (uint32_t)at;
        n.len = (uint16_t)r.size();
        n.kept = p.kept;
        next.push_back(n);
        buf += r;
        at += r.size();
        if (buf.size() >= 16384) {
            ok = ok && write_all(out, buf.data(), buf.size());
            buf.clear();
        }
    }
    ok = ok && write_all(out, buf.data(), buf.size()) && fsync(out) == 0;
    if (in >= 0)
        ::close(in);
    ok = ::close(out) == 0 && ok && rename_sync(tmp.c_str(), path_.c_str()) == 0;
    if (!ok) {
        unlink(tmp.c_str());
        return false;
    }
    fsync_dir(dir_of(path_));
    std::sort(next.begin(), next.end(),
              [](const Entry& a, const Entry& b) { return before(a.svc, a.key, b.svc, b.key); });
    index_.swap(next);
    live_bytes_ = 0;
    for (const Entry& e : index_)
        live_bytes_ += e.len;
    file_bytes_ = (size_t)at;
    pending_.clear();
    pending_bytes_ = 0;
    evicted_dirty_ = false;
    version_ = kSvcTracksVersion;
    return true;
}

}
