#include "station.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "../lib/util.h"
#include "url.h"

namespace fd {

namespace {

constexpr int kGaps[] = {1000, 2000, 5000, 5000, 5000, 5000, 5000, 5000, 5000, 5000, 5000, 5000, 5000, 10000, 20000, 30000};
constexpr uint32_t kAacRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
constexpr uint16_t kMp3Kbps[2][15] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
                                      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
constexpr uint32_t kMp3Rates[] = {44100, 48000, 32000};
constexpr size_t kFrameHead = 7;

std::string lower_text(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
    return s;
}

std::string shown_text(const char* p, size_t n)
{
    std::string s = utf8_valid(p, n) ? std::string(p, n) : latin1_to_utf8(p, n), out;
    for (char c : s)
        if ((unsigned char)c >= 0x20 && c != 0x7f)
            out += c;
    size_t k = std::min(out.size(), kStationTitleCap);
    while (k < out.size() && k && ((unsigned char)out[k] & 0xc0) == 0x80)
        k--;
    out.resize(k);
    size_t b = out.find_first_not_of(' '), e = out.find_last_not_of(' ');
    return b == std::string::npos ? "" : out.substr(b, e - b + 1);
}

int gap_of(int tries) { return kGaps[std::min<size_t>((size_t)tries, sizeof kGaps / sizeof *kGaps - 1)]; }

bool list_type(const HttpResponse& r)
{
    const std::string* t = r.header("content-type");
    if (!t)
        return false;
    std::string s = lower_text(*t);
    return s.find("mpegurl") != std::string::npos || s.find("scpls") != std::string::npos ||
           s.compare(0, 9, "text/html") == 0 || s.compare(0, 10, "text/plain") == 0;
}

}

bool station_frame(const uint8_t* h, StationFrame& f)
{
    if (h[0] != 0xff || (h[1] & 0xe0) != 0xe0)
        return false;
    if ((h[1] & 0xf6) == 0xf0) {
        uint32_t sfi = h[2] >> 2 & 15, chan = uint32_t(h[2] & 1) << 2 | h[3] >> 6;
        uint32_t len = uint32_t(h[3] & 3) << 11 | uint32_t(h[4]) << 3 | h[5] >> 5, head = h[1] & 1 ? 7 : 9;
        if (sfi >= 13 || !chan || (h[6] & 3) || len <= head)
            return false;
        f = StationFrame{true, len, kAacRates[sfi], chan, 1024, uint32_t(h[2] >> 6)};
        return true;
    }
    uint32_t ver = h[1] >> 3 & 3, layer = h[1] >> 1 & 3, br = h[2] >> 4, sr = h[2] >> 2 & 3;
    if (ver == 1 || layer != 1 || !br || br == 15 || sr == 3)
        return false;
    bool v1 = ver == 3;
    uint32_t rate = kMp3Rates[sr] >> (v1 ? 0 : ver == 2 ? 1 : 2), pad = h[2] >> 1 & 1;
    uint32_t len = (v1 ? 144u : 72u) * kMp3Kbps[!v1][br] * 1000 / rate + pad;
    f = StationFrame{false, len, rate, h[3] >> 6 == 3 ? 1u : 2u, v1 ? 1152u : 576u, ver};
    return true;
}

void StationFrames::restart()
{
    buf_.clear();
    locked_ = false;
    skipped_ = 0;
}

void StationFrames::renew()
{
    locked_ = found_ = changed_ = false;
    fmt_ = StationFrame{};
    skipped_ = 0;
}

bool StationFrames::feed(const uint8_t* p, size_t n,
                         const std::function<void(const uint8_t*, size_t, const StationFrame&)>& out)
{
    if (changed_)
        return false;
    buf_.insert(buf_.end(), p, p + n);
    size_t at = 0;
    while (buf_.size() - at >= kFrameHead) {
        StationFrame f, g;
        uint8_t* h = &buf_[at];
        size_t left = buf_.size() - at;
        bool ok = station_frame(h, f);
        if (ok && !locked_) {
            if (left < f.len + kFrameHead)
                break;
            ok = station_frame(h + f.len, g) && f.same(g);
        }
        if (!ok) {
            locked_ = false;
            at++;
            skipped_++;
            continue;
        }
        locked_ = true;
        if (left < f.len)
            break;
        if (found_ && !f.same(fmt_)) {
            changed_ = true;
            break;
        }
        fmt_ = f;
        found_ = true;
        skipped_ = 0;
        if (f.aac && !(h[1] & 1)) {
            uint32_t len = f.len - 2;
            uint8_t head[7];
            memcpy(head, h, sizeof head);
            head[1] |= 1;
            head[3] = uint8_t((head[3] & 0xfc) | len >> 11);
            head[4] = uint8_t(len >> 3);
            head[5] = uint8_t(len << 5 | (head[5] & 0x1f));
            memcpy(h + 2, head, sizeof head);
            out(h + 2, len, f);
        } else {
            out(h, f.len, f);
        }
        at += f.len;
    }
    buf_.erase(buf_.begin(), buf_.begin() + (long)at);
    return !changed_;
}

StationList station_list(const std::string& text, std::string& url)
{
    size_t at = 0;
    if (text.find("#EXT-X-") != std::string::npos)
        return StationList::Hls;
    while (at < text.size()) {
        size_t e = text.find_first_of("\r\n", at);
        if (e == std::string::npos)
            e = text.size();
        std::string l = text.substr(at, e - at);
        at = e + 1;
        size_t b = l.find_first_not_of(" \t");
        if (b == std::string::npos || l[b] == '#')
            continue;
        l = l.substr(b, l.find_last_not_of(" \t") - b + 1);
        if (lower_text(l.substr(0, 4)) == "file") {
            size_t q = l.find('=');
            if (q == std::string::npos)
                continue;
            l = l.substr(q + 1);
        }
        std::string s = lower_text(l.substr(0, 8));
        Url u;
        if ((s.compare(0, 7, "http://") == 0 || s == "https://") && l.size() <= 2048 && url_parse(l, u)) {
            url = u.text();
            return StationList::Found;
        }
    }
    return StationList::None;
}

std::string station_title(const std::string& meta, bool& there)
{
    static const std::string key = "StreamTitle='";
    there = false;
    size_t b = meta.find(key);
    if (b == std::string::npos)
        return "";
    b += key.size();
    size_t e = meta.find("';", b);
    if (e == std::string::npos)
        e = meta.rfind('\'');
    if (e == std::string::npos || e < b)
        e = std::min(meta.size(), meta.find('\0', b));
    there = true;
    return shown_text(meta.data() + b, e - b);
}

class Station::Sink : public NetSink {
public:
    Sink(std::weak_ptr<Station> s, uint32_t gen) : s_(std::move(s)), gen_(gen) {}
    void head(const HttpResponse& r) override
    {
        if (std::shared_ptr<Station> s = s_.lock())
            s->head(gen_, r);
    }
    size_t room() override
    {
        std::shared_ptr<Station> s = s_.lock();
        return s ? s->room(gen_) : SIZE_MAX;
    }
    void put(const uint8_t* p, size_t n) override
    {
        if (std::shared_ptr<Station> s = s_.lock())
            s->put(gen_, p, n);
    }

private:
    std::weak_ptr<Station> s_;
    uint32_t gen_;
};

Station::Station(NetService& net, std::string url, std::function<void()> told, const Station* before)
    : net_(net), first_(std::move(url)), told_(std::move(told))
{
    if (!before || before->first_ != first_)
        return;
    std::lock_guard<std::mutex> g(before->mu_);
    ever_ = before->ever_;
    if (!before->asked_) {
        tries_ = before->tries_;
        again_ = before->again_;
    }
}

Station::~Station() { stop(false); }

void Station::start()
{
    bool go = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        url_ = first_;
        since_ = sound_at_ = net_now_ms();
        if (again_ > since_)
            st_ = St::Waiting;
        else
            go = room_locked();
        if (go)
            st_ = St::Connecting;
    }
    if (go)
        connect();
    else
        tell();
}

bool Station::room_locked()
{
    fa::ChunkPool& pool = fa::chunk_pool();
    reserved_ = pool.reserve(fa::ChunkOwner::Radio, fa::kRadioChunks, 0, fa::kRadioChunks);
    bool ok = reserved_ == fa::kRadioChunks;
    for (uint32_t i = 0; ok && i < fa::kRadioChunks; i++)
        ok = (chunk_[i] = pool.take(fa::ChunkOwner::Radio)) != nullptr;
    if (ok)
        return true;
    drop_locked();
    if (++rooms_ >= kStationRooms) {
        fail_locked("not enough memory");
        return false;
    }
    fprintf(stderr, "funeos: radio: no memory for the stream, try %u of %u\n", (unsigned)rooms_, (unsigned)kStationRooms);
    st_ = St::Waiting;
    again_ = net_now_ms() + kGaps[0];
    return false;
}

void Station::drop_locked()
{
    fa::ChunkPool& pool = fa::chunk_pool();
    for (uint8_t*& c : chunk_) {
        pool.give(fa::ChunkOwner::Radio, c);
        c = nullptr;
    }
    if (reserved_)
        pool.release(fa::ChunkOwner::Radio, reserved_);
    reserved_ = 0;
    lo_ = hi_ = read_hi_ = begin_ = fill_from_ = 0;
}

void Station::stop(bool asked)
{
    uint64_t id = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (st_ == St::Off && !reserved_)
            return;
        int64_t now = net_now_ms();
        asked_ = asked;
        if (st_ == St::Playing && now - since_ >= kStationSteadyMs) {
            tries_ = 0;
            again_ = 0;
        } else if (st_ != St::Waiting && st_ != St::Failed) {
            again_ = now + gap_of(tries_++);
        }
        gen_++;
        id = std::exchange(req_, 0);
        if (st_ != St::Failed)
            st_ = St::Off;
        waker_ = nullptr;
        drop_locked();
    }
    if (id)
        net_.cancel(id);
    tell();
}

void Station::leave(uint32_t part)
{
    {
        std::lock_guard<std::mutex> g(mu_);
        if (part != part_)
            return;
        if (st_ == St::Ended && reserved_) {
            left_at_ = net_now_ms();
            waker_ = nullptr;
        }
    }
    if (left_at() < 0)
        stop(false);
}

int64_t Station::left_at() const
{
    std::lock_guard<std::mutex> g(mu_);
    return left_at_;
}

bool Station::take()
{
    uint64_t go = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (st_ != St::Ended || !reserved_)
            return false;
        left_at_ = -1;
        part_++;
        lo_ = read_hi_ = begin_ = fill_from_ = hi_;
        bytes_ = samples_ = 0;
        frames_.renew();
        st_ = St::Playing;
        since_ = net_now_ms();
        sound_locked(nullptr, 0);
        if (st_ == St::Playing && !req_) {
            st_ = St::Waiting;
            again_ = since_;
        }
        if (parked_ && st_ == St::Playing) {
            parked_ = false;
            go = req_;
        }
    }
    if (go)
        net_.resume(go);
    tell();
    return true;
}

int64_t Station::begin() const
{
    std::lock_guard<std::mutex> g(mu_);
    return begin_;
}

uint32_t Station::part() const
{
    std::lock_guard<std::mutex> g(mu_);
    return part_;
}

void Station::tell() const
{
    if (told_)
        told_();
}

void Station::connect()
{
    HttpRequest r;
    uint32_t gen;
    uint64_t old = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (st_ != St::Connecting)
            return;
        gen = ++gen_;
        old = std::exchange(req_, 0);
        since_ = net_now_ms();
        again_ = 0;
        parked_ = false;
        list_ = false;
        sniff_ = true;
        text_.clear();
        frames_.restart();
        metaint_ = left_ = 0;
        meta_want_ = -1;
        meta_.clear();
        r.url = url_;
    }
    if (old)
        net_.cancel(old);
    r.cls = NetClass::Stream;
    r.prio = kStreamCurrent;
    r.plain = true;
    r.headers = {{"Icy-MetaData", "1"}};
    r.connect_ms = 10000;
    r.first_byte_ms = 10000;
    r.idle_ms = 10000;
    r.body_cap = UINT64_MAX;
    r.redirects = 5;
    std::weak_ptr<Station> self = weak_from_this();
    uint64_t id = net_.submit(std::move(r), std::make_shared<Sink>(self, gen), [self, gen](const NetDone& d) {
        if (std::shared_ptr<Station> s = self.lock())
            s->done(gen, d);
    });
    bool stale = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        stale = gen != gen_ || (st_ != St::Connecting && st_ != St::Playing);
        if (!stale)
            req_ = id;
    }
    if (stale)
        net_.cancel(id);
    tell();
}

void Station::head(uint32_t gen, const HttpResponse& r)
{
    std::lock_guard<std::mutex> g(mu_);
    if (gen != gen_)
        return;
    if (r.status != 200) {
        cut_locked("the station answered " + std::to_string(r.status), !ever_);
        return;
    }
    if (const std::string* n = r.header("icy-name"))
        name_ = shown_text(n->data(), n->size());
    int64_t v = 0;
    if (const std::string* m = r.header("icy-metaint")) {
        for (char c : m->substr(0, 9))
            v = c >= '0' && c <= '9' ? v * 10 + (c - '0') : -1000000000;
        if (v < 0 || v > kStationMetaMax || m->size() > 9) {
            fail_locked("bad title spacing");
            return;
        }
        metaint_ = left_ = (int)v;
    }
    list_ = list_type(r);
    if (list_)
        metaint_ = left_ = 0;
}

size_t Station::room(uint32_t gen)
{
    std::lock_guard<std::mutex> g(mu_);
    if (gen != gen_ || !reserved_ || list_ || st_ == St::Waiting || st_ == St::Failed)
        return SIZE_MAX;
    if (st_ == St::Ended) {
        parked_ = true;
        return 0;
    }
    int64_t room = kStationRing - (hi_ - lo_) - (int64_t)frames_.held();
    parked_ = room <= 0;
    return room > 0 ? (size_t)room : 0;
}

void Station::put(uint32_t gen, const uint8_t* p, size_t n)
{
    bool told = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (gen != gen_ || !reserved_ || (st_ != St::Connecting && st_ != St::Playing))
            return;
        if (sniff_ && n && !list_ && (*p == '#' || *p == '[')) {
            list_ = true;
            metaint_ = left_ = 0;
        }
        sniff_ = sniff_ && !n;
        if (list_) {
            text_.append((const char*)p, std::min(n, kStationListCap - text_.size()));
            return;
        }
        St was = st_;
        std::string title = title_;
        while (n && st_ != St::Failed) {
            if (!metaint_) {
                sound_locked(p, n);
                break;
            }
            if (left_) {
                size_t k = std::min(n, (size_t)left_);
                sound_locked(p, k);
                p += k;
                n -= k;
                left_ -= (int)k;
                continue;
            }
            if (meta_want_ < 0) {
                meta_want_ = *p * 16;
                meta_.clear();
                p++;
                n--;
            }
            size_t k = std::min(n, (size_t)meta_want_ - meta_.size());
            meta_.append((const char*)p, k);
            p += k;
            n -= k;
            if ((int)meta_.size() == meta_want_) {
                meta_locked();
                meta_want_ = -1;
                left_ = metaint_;
            }
        }
        told = st_ != was || title != title_;
        wake_locked();
    }
    if (told)
        tell();
}

void Station::meta_locked()
{
    bool there = false;
    std::string t = station_title(meta_, there);
    if (!there || (titles_.empty() ? t == title_ : t == titles_.back().second))
        return;
    if (titles_.size() >= kStationTitles)
        titles_.pop_front();
    titles_.emplace_back(hi_, t);
}

void Station::sound_locked(const uint8_t* p, size_t n)
{
    if (st_ == St::Ended) {
        frames_.keep(p, n);
        return;
    }
    bool ok = frames_.feed(p, n, [&](const uint8_t* f, size_t k, const StationFrame& h) {
        for (size_t at = 0; at < k;) {
            int64_t in = hi_ % kStationRing;
            size_t c = (size_t)(in / fa::kPoolChunk), o = (size_t)(in % fa::kPoolChunk);
            size_t m = std::min(k - at, (size_t)fa::kPoolChunk - o);
            memcpy(chunk_[c] + o, f + at, m);
            hi_ += (int64_t)m;
            at += m;
        }
        bytes_ += k;
        samples_ += h.samples;
        if (samples_ > (uint64_t)h.rate * 60) {
            bytes_ /= 2;
            samples_ /= 2;
        }
        sound_at_ = net_now_ms();
        if (st_ == St::Connecting) {
            st_ = St::Playing;
            since_ = sound_at_;
            fill_from_ = hi_ - (int64_t)k;
            if (!ever_)
                fprintf(stderr, "funeos: radio: %s %u Hz %u ch\n", h.aac ? "aac" : "mp3", h.rate, h.channels);
            ever_ = true;
        }
    });
    if (!ok) {
        fprintf(stderr, "funeos: radio: the form of the sound changes\n");
        st_ = St::Ended;
        return;
    }
    if (frames_.skipped() > kStationSeekSync)
        fail_locked("no mp3 or aac sound");
}

void Station::fail_locked(const std::string& why)
{
    st_ = St::Failed;
    why_ = why;
    since_ = net_now_ms();
    fprintf(stderr, "funeos: radio: ended: %s\n", why.c_str());
    wake_locked();
}

void Station::cut_locked(const std::string& why, bool final)
{
    int64_t now = net_now_ms();
    if (final || now - sound_at_ >= (ever_ ? kStationTryMs : kStationFirstMs)) {
        fail_locked(why);
        return;
    }
    if (st_ == St::Playing && now - since_ >= kStationSteadyMs)
        tries_ = 0;
    int gap = gap_of(tries_++);
    st_ = St::Waiting;
    why_ = why;
    since_ = now;
    again_ = now + gap;
    fprintf(stderr, "funeos: radio: cut: %s, again in %d s\n", why.c_str(), gap / 1000);
    wake_locked();
}

void Station::done(uint32_t gen, const NetDone& d)
{
    {
        std::lock_guard<std::mutex> g(mu_);
        if (gen != gen_)
            return;
        req_ = 0;
        if (st_ == St::Connecting || st_ == St::Playing) {
            std::string url;
            StationList l = list_ && d.result == NetResult::Ok ? station_list(text_, url) : StationList::None;
            if (l == StationList::Found && hops_ < kStationHops) {
                hops_++;
                url_ = url;
                st_ = St::Waiting;
                since_ = again_ = net_now_ms();
            } else if (l == StationList::Hls) {
                fail_locked("hls");
            } else if (list_ && d.result == NetResult::Ok) {
                fail_locked("no station address in the list");
            } else {
                cut_locked(d.result == NetResult::Ok ? "the station closed" : net_result_name(d.result),
                           !ever_ && tries_ && d.result == NetResult::BadReply);
            }
        }
        text_.clear();
    }
    tell();
}

void Station::tick(int64_t now)
{
    bool go = false, gone = false, told = false;
    uint64_t id = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (st_ == St::Waiting && again_ <= now) {
            go = reserved_ || room_locked();
            told = !go;
            if (go) {
                st_ = St::Connecting;
                gen_++;
            }
        }
        if (st_ == St::Failed && req_) {
            id = std::exchange(req_, 0);
            gen_++;
        }
        gone = st_ == St::Ended && left_at_ >= 0 && now - left_at_ >= kStationHandMs;
    }
    if (id)
        net_.cancel(id);
    if (gone)
        stop(false);
    if (go)
        connect();
    if (told)
        tell();
}

int64_t Station::due() const
{
    std::lock_guard<std::mutex> g(mu_);
    if (st_ == St::Waiting)
        return again_;
    if (st_ == St::Ended && left_at_ >= 0)
        return left_at_ + kStationHandMs;
    return st_ == St::Failed && req_ ? 0 : -1;
}

int64_t Station::ms_locked(int64_t bytes) const
{
    uint32_t rate = frames_.format().rate;
    return bytes_ && rate ? (int64_t)((double)bytes * (double)samples_ * 1000 / rate / (double)bytes_) : 0;
}

StationNow Station::now() const
{
    std::lock_guard<std::mutex> g(mu_);
    StationNow n;
    n.url = first_;
    n.name = name_;
    n.title = title_;
    n.why = why_;
    n.since = since_;
    n.again = again_;
    n.aac = frames_.format().aac;
    n.rate = frames_.format().rate;
    n.kbps = bytes_ ? (uint32_t)((double)bytes_ * 8 * frames_.format().rate / (double)samples_ / 1000 + 0.5) : 0;
    n.percent = (uint32_t)std::min<int64_t>(100, ms_locked(hi_ - fill_from_) * 100 / kStationStartMs);
    switch (st_) {
    case St::Off:
        n.st = StationNow::St::Off;
        break;
    case St::Connecting:
        n.st = StationNow::St::Connecting;
        break;
    case St::Playing:
    case St::Ended:
        n.st = n.percent >= 100 ? StationNow::St::Playing : StationNow::St::Buffering;
        break;
    case St::Waiting:
        n.st = StationNow::St::Waiting;
        break;
    case St::Failed:
        n.st = StationNow::St::Failed;
        break;
    }
    return n;
}

fa::Ready Station::ready_locked(int64_t off, int64_t n) const
{
    if (!reserved_)
        return st_ == St::Failed ? fa::Ready::Failed : fa::Ready::Wait;
    if (off < lo_)
        return fa::Ready::Failed;
    bool over = st_ == St::Ended || st_ == St::Failed;
    if (off + std::min(n, kStationAsk) <= hi_ || (over && off < hi_))
        return fa::Ready::Yes;
    return st_ == St::Ended ? fa::Ready::End : st_ == St::Failed ? fa::Ready::Failed : fa::Ready::Wait;
}

fa::Ready Station::ready_at(int64_t off, int64_t n) const
{
    std::lock_guard<std::mutex> g(mu_);
    return ready_locked(off, n);
}

int64_t Station::copy_at(void* dst, int64_t n, int64_t off)
{
    uint64_t go = 0;
    bool told = false;
    int64_t m = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (!reserved_ || n <= 0 || off < lo_ || off >= hi_)
            return 0;
        m = std::min(n, hi_ - off);
        uint8_t* out = static_cast<uint8_t*>(dst);
        for (int64_t done = 0; done < m;) {
            int64_t in = (off + done) % kStationRing, o = in % fa::kPoolChunk;
            int64_t k = std::min(m - done, (int64_t)fa::kPoolChunk - o);
            memcpy(out + done, chunk_[in / fa::kPoolChunk] + o, (size_t)k);
            done += k;
        }
        read_hi_ = std::max(read_hi_, off + m);
        lo_ = std::max(lo_, read_hi_ - kStationBack);
        while (!titles_.empty() && titles_.front().first <= read_hi_) {
            title_ = std::move(titles_.front().second);
            titles_.pop_front();
            told = true;
        }
        if (parked_ && kStationRing - (hi_ - lo_) >= kStationBack / 2) {
            parked_ = false;
            go = req_;
        }
    }
    if (go)
        net_.resume(go);
    if (told)
        tell();
    return m;
}

void Station::want_at(int64_t off, int64_t n, fa::Waker* w)
{
    std::lock_guard<std::mutex> g(mu_);
    waker_ = w;
    want_off_ = off;
    want_n_ = n;
    wake_locked();
}

void Station::wake_locked()
{
    if (waker_ && ready_locked(want_off_, want_n_) != fa::Ready::Wait)
        std::exchange(waker_, nullptr)->wake(fa::WakeData);
}

uint64_t Station::ahead(int64_t pos) const
{
    std::lock_guard<std::mutex> g(mu_);
    return reserved_ && pos >= lo_ && pos < hi_ ? (uint64_t)(hi_ - pos) : 0;
}

uint64_t Station::held_ms(int64_t pos) const
{
    std::lock_guard<std::mutex> g(mu_);
    return reserved_ && pos < hi_ ? (uint64_t)ms_locked(hi_ - pos) : 0;
}

bool Station::full() const
{
    std::lock_guard<std::mutex> g(mu_);
    return st_ == St::Ended || st_ == St::Failed ||
           hi_ - lo_ + (int64_t)frames_.held() >= kStationRing - kStationNext;
}

bool Station::failed() const
{
    std::lock_guard<std::mutex> g(mu_);
    return st_ == St::Failed;
}

int64_t Station::end() const
{
    std::lock_guard<std::mutex> g(mu_);
    return st_ == St::Ended ? hi_ : -1;
}

StationHub::StationHub(NetService& net, std::function<void()> told) : net_(net), told_(std::move(told))
{
    fa::register_stream(kStationPrefix, [this](const std::string& path, fa::StreamSource*) { return open(path); });
}

StationHub::~StationHub()
{
    fa::unregister_stream(kStationPrefix);
    pause();
    if (held_)
        net_.hold(kNetHoldRadio, false);
}

std::shared_ptr<fa::StreamSource> StationHub::open(const std::string& path)
{
    Url u;
    std::string url = path.substr(strlen(kStationPrefix));
    if (!url_parse(url, u))
        return nullptr;
    std::shared_ptr<Station> was, s;
    {
        std::lock_guard<std::mutex> g(mu_);
        was = cur_;
    }
    if (was && was->url() == u.text() && was->take())
        return std::make_shared<StationSource>(was);
    if (was)
        was->stop(false);
    s = std::make_shared<Station>(net_, u.text(), told_, was.get());
    {
        std::lock_guard<std::mutex> g(mu_);
        cur_ = s;
        held_ = true;
    }
    net_.hold(kNetHoldRadio, true);
    s->start();
    return std::make_shared<StationSource>(s);
}

void StationHub::pause()
{
    std::shared_ptr<Station> s;
    {
        std::lock_guard<std::mutex> g(mu_);
        s = cur_;
    }
    if (s)
        s->stop(true);
}

int64_t StationHub::tick(int64_t now)
{
    std::shared_ptr<Station> s;
    {
        std::lock_guard<std::mutex> g(mu_);
        s = cur_;
    }
    if (s)
        s->tick(now);
    StationNow::St st = s ? s->now().st : StationNow::St::Off;
    bool want = st != StationNow::St::Off && st != StationNow::St::Failed, drop = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (!want && held_ && s == cur_) {
            held_ = false;
            drop = true;
        }
    }
    if (drop)
        net_.hold(kNetHoldRadio, false);
    return s ? s->due() : -1;
}

StationNow StationHub::now() const
{
    std::lock_guard<std::mutex> g(mu_);
    std::shared_ptr<Station> s = cur_;
    return s ? s->now() : StationNow();
}

}
