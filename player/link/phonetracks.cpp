#include "phonetracks.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <set>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../lib/cards.h"
#include "../lib/persist.h"
#include "../lib/util.h"
#include "../svc/page.h"
#include "phonesrc.h"

namespace fd {

namespace {

constexpr size_t kRecordMax = 64u << 10;
constexpr int64_t kTagJobMs = proto::streamStallMs;
constexpr int64_t kTagSliceNs = 200000000;

template <class T> void put_raw(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

void put_str(std::vector<uint8_t>& out, const std::string& s)
{
    put_raw(out, (uint32_t)s.size());
    out.insert(out.end(), s.begin(), s.end());
}

void put_strs(std::vector<uint8_t>& out, const std::vector<std::string>& v)
{
    put_raw(out, (uint32_t)v.size());
    for (const std::string& s : v)
        put_str(out, s);
}

struct Cursor {
    const uint8_t* p;
    size_t n, at = 0;
    bool ok = true;

    template <class T> T get()
    {
        T v{};
        if (!ok || n - at < sizeof v) {
            ok = false;
            return v;
        }
        memcpy(&v, p + at, sizeof v);
        at += sizeof v;
        return v;
    }
    std::string str()
    {
        uint32_t len = get<uint32_t>();
        if (!ok || n - at < len) {
            ok = false;
            return {};
        }
        std::string s((const char*)p + at, len);
        at += len;
        return s;
    }
    std::vector<std::string> strs()
    {
        uint32_t k = get<uint32_t>();
        std::vector<std::string> v;
        for (uint32_t i = 0; ok && i < k; i++)
            v.push_back(str());
        return v;
    }
};

bool parse(const uint8_t* p, size_t n, PhoneTrack& t)
{
    Cursor c{p, n};
    t = PhoneTrack();
    t.address = c.str();
    PhoneItem& it = t.item;
    it.file = c.get<uint64_t>();
    it.rev = c.get<uint64_t>();
    it.size = c.get<uint64_t>();
    for (std::string* s : {&it.mime, &it.title, &it.album, &it.album_artist, &it.art})
        *s = c.str();
    it.artists = c.strs();
    it.duration_ms = c.get<uint32_t>();
    it.rate = c.get<uint32_t>();
    it.track_no = c.get<uint16_t>();
    it.disc_no = c.get<uint16_t>();
    it.bits = c.get<uint8_t>();
    t.used = c.get<uint64_t>();
    t.cards = c.strs();
    t.tagged = c.get<uint8_t>() != 0;
    t.track_gain = c.get<int32_t>();
    t.album_gain = c.get<int32_t>();
    t.track_peak = c.get<uint32_t>();
    t.album_peak = c.get<uint32_t>();
    t.mbids = c.strs();
    return c.ok && c.at == n && !t.address.empty() && it.size && it.size <= kPhoneFileMax;
}

uint32_t view_peak(uint16_t p) { return (uint32_t)((uint64_t)p * kViewPeakOne / kPeakOne); }

class TagSource : public fa::Source {
public:
    explicit TagSource(fa::StreamSource& s) : s_(s) {}
    int64_t read(void* dst, int64_t n) override
    {
        int64_t r = pread(dst, n, pos_);
        if (r > 0)
            pos_ += r;
        return r;
    }
    bool seek(int64_t pos) override
    {
        pos_ = pos;
        return true;
    }
    int64_t tell() const override { return pos_; }
    int64_t size() const override { return s_.size(); }
    int64_t pread(void* dst, int64_t n, int64_t off) override
    {
        if (off < 0 || n < 0 || off > INT64_MAX - n)
            return -1;
        int64_t head = (int64_t)kPhoneNextCap * kPhoneChunkBytes;
        if (off + n > head && (side_ < 0 || off < side_ || off + n > side_ + kPhoneSideBytes)) {
            if (++sides_ > kPhoneTagSides) {
                capped_ = true;
                return -1;
            }
            side_ = off;
        }
        return s_.pread(dst, n, off);
    }
    bool capped() const { return capped_; }

private:
    fa::StreamSource& s_;
    int64_t pos_ = 0, side_ = -1;
    int sides_ = 0;
    bool capped_ = false;
};

class TagWaiter : public fa::StreamWaiter {
public:
    TagWaiter(const std::atomic<bool>& stop, int64_t until) : stop_(stop), until_(until) {}
    bool wait(fa::StreamSource& s, int64_t off, int64_t n) override
    {
        if (stop_.load())
            return false;
        s.want_at(off, n, &waker_);
        fa::WaitEnd e;
        do {
            e = waker_.wait(fa::WakeData, std::min(until_, fa::mono_ns() + kTagSliceNs),
                            [&] { return stop_.load() || s.ready_at(off, n) != fa::Ready::Wait; });
        } while (e == fa::WaitEnd::TimedOut && !stop_.load() && fa::mono_ns() < until_);
        s.want_at(off, n, nullptr);
        timed_ = timed_ || e == fa::WaitEnd::TimedOut;
        return !stop_.load() && e != fa::WaitEnd::TimedOut;
    }
    bool stop() override { return stop_.load(); }
    bool timed() const { return timed_; }

private:
    const std::atomic<bool>& stop_;
    int64_t until_;
    fa::Waker waker_;
    bool timed_ = false;
};

}

Format phone_format(const std::string& mime)
{
    return mime == "audio/flac"                          ? Format::Flac
           : mime == "audio/mpeg"                        ? Format::Mp3
           : mime == "audio/mp4"                         ? Format::Mp4
           : mime == "audio/ogg" || mime == "audio/opus" ? Format::Ogg
           : mime == "audio/wav"                         ? Format::Wav
                                                         : Format::None;
}

void PhoneTracks::attach(Persist* p, const std::string& data_dir)
{
    persist_ = p;
    data_ = data_dir;
    path_ = data_dir + "/" + kPhoneTracksFile;
}

std::vector<uint8_t> PhoneTracks::record(const PhoneTrack& t)
{
    std::vector<uint8_t> b;
    const PhoneItem& it = t.item;
    put_str(b, t.address);
    put_raw(b, it.file);
    put_raw(b, it.rev);
    put_raw(b, it.size);
    for (const std::string* s : {&it.mime, &it.title, &it.album, &it.album_artist, &it.art})
        put_str(b, *s);
    put_strs(b, it.artists);
    put_raw(b, it.duration_ms);
    put_raw(b, it.rate);
    put_raw(b, it.track_no);
    put_raw(b, it.disc_no);
    put_raw(b, it.bits);
    put_raw(b, t.used);
    put_strs(b, t.cards);
    put_raw(b, (uint8_t)(t.tagged ? 1 : 0));
    put_raw(b, t.track_gain);
    put_raw(b, t.album_gain);
    put_raw(b, t.track_peak);
    put_raw(b, t.album_peak);
    put_strs(b, t.mbids);
    std::vector<uint8_t> out;
    put_raw(out, (uint32_t)b.size());
    out.insert(out.end(), b.begin(), b.end());
    put_raw(out, crc32(b.data(), b.size()));
    return out;
}

size_t PhoneTracks::ram_of(const std::string& path, const Entry& e)
{
    size_t strs = e.t.item.artists.size() + e.t.cards.size() + e.t.mbids.size();
    return sizeof(Entry) + e.bytes + strs * sizeof(std::string) + sizeof(uint64_t) +
           2 * (path.size() + sizeof(std::string) + 4 * sizeof(void*));
}

void PhoneTracks::set(const std::string& path, Entry e)
{
    e.bytes = record(e.t).size();
    if (e.bytes > 8 + kRecordMax) {
        e.t.mbids.clear();
        e.bytes = record(e.t).size();
    }
    if (e.bytes > 8 + kRecordMax) {
        fprintf(stderr, "funeos: %s row of %zu B over its %zu B cap, not kept\n", kPhoneTracksFile, e.bytes - 8,
                kRecordMax);
        return;
    }
    e.ram = ram_of(path, e);
    auto it = tracks_.find(path);
    if (it != tracks_.end()) {
        bytes_ -= it->second.bytes;
        ram_ -= it->second.ram;
        if (it->second.t.cards.empty()) {
            hist_bytes_ -= it->second.bytes;
            hist_ram_ -= it->second.ram;
        }
    }
    bytes_ += e.bytes;
    ram_ += e.ram;
    if (e.t.cards.empty()) {
        hist_bytes_ += e.bytes;
        hist_ram_ += e.ram;
    }
    tracks_[path] = std::move(e);
    ids_[svc_history_id(path)] = path;
    dirty_ = true;
    rev_++;
}

void PhoneTracks::erase(std::map<std::string, Entry>::iterator it)
{
    bytes_ -= it->second.bytes;
    ram_ -= it->second.ram;
    if (it->second.t.cards.empty()) {
        hist_bytes_ -= it->second.bytes;
        hist_ram_ -= it->second.ram;
    }
    ids_.erase(svc_history_id(it->first));
    tracks_.erase(it);
    dirty_ = true;
    rev_++;
}

void PhoneTracks::load()
{
    tracks_.clear();
    ids_.clear();
    bytes_ = 0;
    ram_ = 0;
    hist_bytes_ = 0;
    hist_ram_ = 0;
    stamp_ = 0;
    dirty_ = false;
    trim_owed_ = false;
    std::vector<uint8_t> in;
    if (path_.empty() || !read_file(path_, in, kPhoneTracksCap + 4096))
        return;
    if (in.size() < 8 || memcmp(in.data(), kPhoneTracksMagic, 8) != 0) {
        fprintf(stderr, "funeos: %s header bad, ignored\n", kPhoneTracksFile);
        dirty_ = true;
        return;
    }
    size_t at = 8;
    bool dropped = false;
    while (in.size() - at >= 8) {
        uint32_t len;
        memcpy(&len, in.data() + at, 4);
        if (len > kRecordMax || in.size() - at - 8 < len)
            break;
        uint32_t crc;
        memcpy(&crc, in.data() + at + 4 + len, 4);
        Entry e;
        if (crc != crc32(in.data() + at + 4, len) || !parse(in.data() + at + 4, len, e.t))
            break;
        at += 8 + len;
        size_t had = e.t.cards.size();
        e.t.cards.erase(std::remove_if(e.t.cards.begin(), e.t.cards.end(),
                                       [this](const std::string& c) {
                                           return !c.empty() &&
                                                  access((data_ + "/" + kCardsDir + "/" + c).c_str(), F_OK) != 0;
                                       }),
                        e.t.cards.end());
        dropped = dropped || e.t.cards.size() != had;
        if (e.t.cards.empty() && !e.t.used)
            continue;
        stamp_ = std::max(stamp_, e.t.used);
        set(phone_path(e.t.address, e.t.item.file), std::move(e));
    }
    if (at != in.size())
        fprintf(stderr, "funeos: %s cut at byte %zu of %zu, %zu entries kept\n", kPhoneTracksFile, at, in.size(),
                tracks_.size());
    dirty_ = at != in.size() || dropped;
    trim();
}

PhoneTrack PhoneTracks::staged(const std::string& address, const PhoneItem& it, const std::string* card) const
{
    PhoneTrack t;
    auto was = tracks_.find(phone_path(address, it.file));
    if (was != tracks_.end() && was->second.t.item.rev == it.rev && was->second.t.item.size == it.size)
        t = was->second.t;
    else if (was != tracks_.end())
        t.cards = was->second.t.cards;
    t.item = it;
    t.address = address;
    if (card && std::find(t.cards.begin(), t.cards.end(), *card) == t.cards.end())
        t.cards.push_back(*card);
    return t;
}

bool PhoneTracks::fits(const std::string& address, const std::vector<PhoneItem>& items, const std::string& card,
                       bool replace) const
{
    std::set<std::string> paths;
    for (const PhoneItem& it : items)
        paths.insert(phone_path(address, it.file));
    size_t bytes = 8, ram = 0;
    for (const auto& e : tracks_) {
        const std::vector<std::string>& cs = e.second.t.cards;
        bool named = std::any_of(cs.begin(), cs.end(), [&](const std::string& c) { return !replace || c != card; });
        if (named && !paths.count(e.first)) {
            bytes += e.second.bytes;
            ram += e.second.ram;
        }
    }
    for (const PhoneItem& it : items) {
        Entry e;
        e.t = staged(address, it, &card);
        e.bytes = record(e.t).size();
        bytes += e.bytes;
        ram += ram_of(phone_path(address, it.file), e);
    }
    return bytes <= kPhoneTracksCap && ram <= kRemotePhoneBytes;
}

std::vector<TrackView> PhoneTracks::views(const std::string& address, const std::vector<PhoneItem>& items) const
{
    std::vector<TrackView> out(items.size());
    for (size_t i = 0; i < items.size(); i++)
        view_of(phone_path(address, items[i].file), staged(address, items[i], nullptr), out[i]);
    return out;
}

void PhoneTracks::put(const std::string& address, const std::vector<PhoneItem>& items, const std::string& card,
                      bool replace)
{
    drop_gone();
    std::set<std::string> paths;
    for (const PhoneItem& it : items) {
        Entry e;
        e.t = staged(address, it, &card);
        std::string p = phone_path(address, it.file);
        set(p, std::move(e));
        paths.insert(std::move(p));
    }
    trim_owed_ = false;
    for (auto e = tracks_.begin(); replace && !trim_owed_ && e != tracks_.end(); ++e) {
        const std::vector<std::string>& cs = e->second.t.cards;
        trim_owed_ = !paths.count(e->first) && std::find(cs.begin(), cs.end(), card) != cs.end();
    }
    if (!trim_owed_)
        trim();
}

std::vector<uint64_t> PhoneTracks::revs(const std::vector<std::string>& paths) const
{
    std::vector<uint64_t> out;
    for (const std::string& p : paths) {
        const PhoneTrack* t = find(p);
        out.push_back(t ? t->item.rev : 0);
        out.push_back(t ? t->item.size : 0);
    }
    return out;
}

const PhoneTrack* PhoneTracks::find(const std::string& path) const
{
    auto it = tracks_.find(path);
    return it == tracks_.end() ? nullptr : &it->second.t;
}

bool PhoneTracks::view(const std::string& path, TrackView& v) const
{
    const PhoneTrack* t = find(path);
    if (!t)
        return false;
    view_of(path, *t, v);
    return true;
}

void PhoneTracks::view_of(const std::string& path, const PhoneTrack& t, TrackView& v)
{
    const PhoneItem& it = t.item;
    v = TrackView();
    v.path = path;
    v.title = it.title;
    v.artists = it.artists;
    for (const std::string& a : it.artists)
        v.artist += (v.artist.empty() ? "" : ", ") + a;
    v.album = it.album;
    v.album_artist = it.album_artist;
    v.art = it.art;
    v.track_no = it.track_no;
    v.disc_no = it.disc_no;
    v.dur_ms = it.duration_ms;
    v.rate = it.rate;
    v.tagged = t.tagged;
    v.track_gain = t.track_gain;
    v.album_gain = t.album_gain;
    v.track_peak = t.track_peak;
    v.album_peak = t.album_peak;
    v.mbids = t.mbids;
}

std::string PhoneTracks::path_of(uint64_t history_id) const
{
    auto it = ids_.find(history_id);
    return it == ids_.end() ? std::string() : it->second;
}

std::map<std::string, PhoneItem> PhoneTracks::items(const std::vector<std::string>& paths) const
{
    std::map<std::string, PhoneItem> out;
    for (const std::string& p : paths)
        if (const PhoneTrack* t = find(p))
            out[p] = t->item;
    return out;
}

void PhoneTracks::name(const std::string& card, const std::vector<std::string>& paths)
{
    drop_gone();
    std::set<std::string> named(paths.begin(), paths.end());
    for (auto it = tracks_.begin(); it != tracks_.end();) {
        const std::vector<std::string>& cs = it->second.t.cards;
        bool has = named.count(it->first) != 0;
        if (has == (std::find(cs.begin(), cs.end(), card) != cs.end())) {
            ++it;
            continue;
        }
        Entry e = it->second;
        if (has)
            e.t.cards.push_back(card);
        else
            e.t.cards.erase(std::remove(e.t.cards.begin(), e.t.cards.end(), card), e.t.cards.end());
        if (e.t.cards.empty() && !e.t.used) {
            erase(it++);
            continue;
        }
        set(it->first, std::move(e));
        ++it;
    }
    trim_owed_ = false;
    trim();
}

void PhoneTracks::played(const std::string& path)
{
    auto it = tracks_.find(path);
    if (it == tracks_.end())
        return;
    Entry e = it->second;
    e.t.used = ++stamp_;
    set(path, std::move(e));
    trim();
}

void PhoneTracks::card_gone(const std::string& card)
{
    std::lock_guard<std::mutex> g(gone_mu_);
    gone_.push_back(card);
}

void PhoneTracks::drop_gone()
{
    std::vector<std::string> gone;
    {
        std::lock_guard<std::mutex> g(gone_mu_);
        gone.swap(gone_);
    }
    for (const std::string& card : gone)
        for (auto it = tracks_.begin(); it != tracks_.end();) {
            std::vector<std::string>& cs = it->second.t.cards;
            if (std::find(cs.begin(), cs.end(), card) == cs.end()) {
                ++it;
                continue;
            }
            Entry e = it->second;
            e.t.cards.erase(std::remove(e.t.cards.begin(), e.t.cards.end(), card), e.t.cards.end());
            if (e.t.cards.empty() && !e.t.used) {
                erase(it++);
                continue;
            }
            set(it->first, std::move(e));
            ++it;
        }
}

void PhoneTracks::tagged(const std::string& path, const Tags* t)
{
    auto it = tracks_.find(path);
    if (it == tracks_.end())
        return;
    Entry e = it->second;
    e.t.tagged = true;
    if (t) {
        e.t.track_gain = t->track_gain == kNoGain ? kNoViewGain : t->track_gain;
        e.t.album_gain = t->album_gain == kNoGain ? kNoViewGain : t->album_gain;
        e.t.track_peak = view_peak(t->track_peak);
        e.t.album_peak = view_peak(t->album_peak);
        e.t.mbids.assign(t->mbids.begin(), t->mbids.begin() + (ptrdiff_t)std::min(t->mbids.size(), kMbidCap));
        e.bytes = record(e.t).size();
        bool queued = !it->second.t.cards.empty();
        if (queued && (8 + bytes_ - hist_bytes_ - it->second.bytes + e.bytes > kPhoneTracksCap ||
                       ram_ - hist_ram_ - it->second.ram + ram_of(path, e) > kRemotePhoneBytes))
            e.t.mbids.clear();
    }
    set(path, std::move(e));
    trim();
}

void PhoneTracks::trim()
{
    using It = std::map<std::string, Entry>::iterator;
    size_t history = 0;
    std::vector<It> old;
    for (It it = tracks_.begin(); it != tracks_.end(); ++it)
        if (it->second.t.cards.empty()) {
            history += it->second.bytes;
            old.push_back(it);
        }
    std::sort(old.begin(), old.end(), [](It a, It b) { return a->second.t.used < b->second.t.used; });
    for (It it : old) {
        if (history <= kPhoneTracksHistory && 8 + bytes_ <= kPhoneTracksCap && ram_ <= kRemotePhoneBytes)
            break;
        history -= it->second.bytes;
        erase(it);
    }
}

void PhoneTracks::save()
{
    drop_gone();
    if (!dirty_ || !persist_ || path_.empty())
        return;
    if (8 + bytes_ > kPhoneTracksCap) {
        if (trim_owed_)
            return;
        dirty_ = false;
        fprintf(stderr, "funeos: %s %zu B over its %zu B cap, not written\n", kPhoneTracksFile, 8 + bytes_,
                kPhoneTracksCap);
        return;
    }
    dirty_ = false;
    if (tracks_.empty()) {
        persist_->remove(path_, data_);
        return;
    }
    std::vector<uint8_t> out(kPhoneTracksMagic, kPhoneTracksMagic + 8);
    out.reserve(8 + bytes_);
    for (const auto& e : tracks_) {
        std::vector<uint8_t> r = record(e.second.t);
        out.insert(out.end(), r.begin(), r.end());
    }
    log_info("funeos: %s %zu entries, %zu B\n", kPhoneTracksFile, tracks_.size(), out.size());
    persist_->write(path_, std::move(out), "", board::kDataMode);
}

PhoneTagJob::PhoneTagJob() : efd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}

PhoneTagJob::~PhoneTagJob()
{
    {
        std::lock_guard<std::mutex> g(mu_);
        quit_ = true;
        stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
    if (efd_ >= 0)
        ::close(efd_);
}

void PhoneTagJob::ask(std::shared_ptr<fa::StreamSource> src, const std::string& path, Format f, bool first)
{
    if (!src || f == Format::None)
        return;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (running_ == path || std::any_of(asks_.begin(), asks_.end(), [&](const Ask& a) { return a.path == path; }))
            return;
        Ask a{std::move(src), path, f};
        if (first && !running_.empty() && !stop_.load()) {
            bumped_ = true;
            stop_ = true;
        }
        if (first)
            asks_.push_front(std::move(a));
        else
            asks_.push_back(std::move(a));
    }
    if (!th_.joinable()) {
        th_ = std::thread([this] { run(); });
        pthread_setname_np(th_.native_handle(), "fd-ptag");
    }
    cv_.notify_all();
}

bool PhoneTagJob::asked(const std::string& path) const
{
    std::lock_guard<std::mutex> g(mu_);
    return running_ == path || std::any_of(asks_.begin(), asks_.end(), [&](const Ask& a) { return a.path == path; });
}

void PhoneTagJob::keep(const std::vector<std::string>& paths)
{
    std::lock_guard<std::mutex> g(mu_);
    auto gone = [&](const std::string& p) { return std::find(paths.begin(), paths.end(), p) == paths.end(); };
    asks_.erase(std::remove_if(asks_.begin(), asks_.end(), [&](const Ask& a) { return gone(a.path); }), asks_.end());
    if (!running_.empty() && gone(running_)) {
        bumped_ = false;
        stop_ = true;
    }
}

bool PhoneTagJob::take(PhoneTagDone& out)
{
    uint64_t x;
    while (read(efd_, &x, sizeof x) > 0) {
    }
    std::lock_guard<std::mutex> g(mu_);
    if (done_.empty())
        return false;
    out = std::move(done_.front());
    done_.pop_front();
    return true;
}

void PhoneTagJob::run()
{
    lower_priority(kPhoneTagNice, false);
    std::unique_lock<std::mutex> l(mu_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || !asks_.empty(); });
        if (quit_)
            return;
        Ask a = std::move(asks_.front());
        asks_.pop_front();
        running_ = a.path;
        stop_ = false;
        l.unlock();
        PhoneTagDone d;
        d.path = a.path;
        bool give_up;
        {
            TagSource src(*a.src);
            TagWaiter w(stop_, fa::mono_ns() + kTagJobMs * 1000000);
            a.src->set_waiter(&w);
            bool ok = read_tags(src, (uint64_t)a.src->size(), a.format, d.tags, &stop_);
            a.src->set_waiter(nullptr);
            d.read = ok && !src.capped() && !w.timed() && !stop_.load();
            give_up = !d.read && !w.timed() && !stop_.load();
        }
        l.lock();
        running_.clear();
        if (bumped_ && !quit_)
            asks_.push_back(std::move(a));
        bumped_ = false;
        if (!quit_ && (d.read || give_up)) {
            done_.push_back(std::move(d));
            uint64_t one = 1;
            ssize_t n = write(efd_, &one, sizeof one);
            (void)n;
        }
        l.unlock();
        a.src.reset();
        l.lock();
    }
}

}
