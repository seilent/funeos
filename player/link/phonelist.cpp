#include "phonelist.h"

#include <algorithm>
#include <cstdio>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"

namespace fd {

namespace {

bool text_ok(const std::string& s)
{
    return s.find('\0') == std::string::npos && utf8_valid(s.data(), s.size());
}

}

uint8_t PhoneStage::page(const LinkBody& b, int64_t now)
{
    namespace e = proto::err;
    if (!b.has("list") || !b.has("offset") || !b.has("total"))
        return e::badValue;
    uint64_t id = b.u("list"), off = b.u("offset"), total = b.u("total");
    if (id != list_ || !total_) {
        clear();
        list_ = (uint32_t)id;
    }
    if (!total)
        return e::badValue;
    if (total > (uint64_t)proto::playMaxTracks)
        return e::tooBig;
    if ((total_ && total != total_) || off != items_.size())
        return e::badValue;
    std::vector<const LinkField*> recs = b.all("item");
    if (off + recs.size() > total)
        return e::tooBig;
    std::vector<PhoneItem> add;
    for (const LinkField* f : recs) {
        std::vector<uint8_t> enc;
        link_encode(f->rec, enc);
        if (enc.size() + proto::tlvHeaderBytes > (size_t)proto::phoneItemMaxBytes)
            return e::tooBig;
        LinkBody r;
        r.fields = f->rec;
        if (!r.has("file") || !r.has("rev") || !r.has("size") || !r.has("mime"))
            return e::badValue;
        PhoneItem it;
        it.file = r.u("file");
        it.rev = r.u("rev");
        it.size = r.u("size");
        if (!it.size || it.size > kPhoneFileMax)
            return e::badValue;
        it.mime = r.str("mime");
        it.duration_ms = (uint32_t)r.u("durationMs");
        it.title = r.str("title");
        for (const LinkField* a : r.all("artists"))
            it.artists.push_back(a->s);
        it.album = r.str("album");
        it.album_artist = r.str("albumArtist");
        it.track_no = (uint16_t)r.u("trackNo");
        it.disc_no = (uint16_t)r.u("discNo");
        it.art = r.str("art");
        it.rate = (uint32_t)r.u("rate");
        it.bits = (uint8_t)r.u("bits");
        if (!text_ok(it.mime) || !text_ok(it.title) || !text_ok(it.album) || !text_ok(it.album_artist) ||
            !text_ok(it.art) || !std::all_of(it.artists.begin(), it.artists.end(), text_ok))
            return e::badValue;
        add.push_back(std::move(it));
    }
    total_ = (uint32_t)total;
    last_ = now;
    items_.insert(items_.end(), std::make_move_iterator(add.begin()), std::make_move_iterator(add.end()));
    return 0;
}

void PhoneStage::expire(int64_t now)
{
    if (total_ && now >= until())
        clear();
}

void PhoneStage::clear()
{
    list_ = total_ = 0;
    items_.clear();
}

void LinkPull::start(LinkSession& s, const PhoneItem& item, int window, int64_t now)
{
    if (on_)
        finish(&s, "moved", now);
    item_ = item;
    window_ = std::max(1, std::min(window, (int)proto::streamWindowMax));
    on_ = true;
    done_ = false;
    next_ = got_ = landed_ = late_ = cancelled_ = sec_bytes_ = ten_bytes_ = 0;
    open_.clear();
    retry_.clear();
    lat_.clear();
    start_ = sec_at_ = ten_at_ = now;
    head_ms_ = -1;
    peak_ = short_ = 0;
    loop_us_ = loop_max_ = 0;
    replies_ = 0;
    printf("funeos: dev pull file %llu size %llu window %d\n", (unsigned long long)item_.file,
           (unsigned long long)item_.size, window_);
    if (!item_.size)
        finish(&s, "done", now);
    fill(s, now);
}

void LinkPull::stop(LinkSession* s, int64_t now)
{
    if (!on_)
        return;
    finish(s, s ? "stopped" : "closed", now);
    if (!s)
        cancel_left_ = 0;
}

void LinkPull::fill(LinkSession& s, int64_t now)
{
    while (on_ && s.reads_open() < (size_t)window_) {
        auto due = std::find_if(retry_.begin(), retry_.end(), [&](const Want& w) { return w.at <= now; });
        Want w{next_, 0, now, 0};
        if (due != retry_.end()) {
            w = *due;
            w.at = now;
        } else if (next_ < item_.size) {
            w.len = (uint32_t)std::min<uint64_t>((uint64_t)proto::streamChunk, item_.size - next_);
        } else {
            break;
        }
        uint16_t seq = s.read(item_.file, item_.rev, w.offset, w.len, now);
        if (!seq)
            break;
        if (due != retry_.end())
            retry_.erase(due);
        else
            next_ += w.len;
        open_.push_back({seq, w});
    }
    peak_ = std::max(peak_, s.reads_open());
    if (on_ && next_ < item_.size && s.reads_open() < (size_t)window_)
        short_++;
}

void LinkPull::reply(LinkSession& s, const LinkRead& r, int64_t now)
{
    if (r.cancelled) {
        if (r.kind == LinkRead::Reply)
            late_++;
        bool c13 = r.kind == LinkRead::Error && r.code == proto::err::cancelled;
        cancelled_ += c13;
        if (c13 && cancel_ms_ < 0 && cancel_at_ >= 0)
            cancel_ms_ = now - cancel_at_;
        if (cancel_left_ && !--cancel_left_ && cancel_at_ >= 0) {
            drain_ms_ = now - cancel_at_;
            printf("funeos: dev pull cancel drained in %lld ms, first error 13 at %lld ms, late replies %llu, "
                   "error 13 %llu\n",
                   (long long)drain_ms_, (long long)cancel_ms_, (unsigned long long)late_,
                   (unsigned long long)cancelled_);
        }
        return;
    }
    auto it = std::find_if(open_.begin(), open_.end(), [&](const std::pair<uint16_t, Want>& o) { return o.first == r.seq; });
    if (it == open_.end())
        return;
    Want w = it->second;
    open_.erase(it);
    if (r.kind == LinkRead::Reply) {
        uint64_t want = std::min<uint64_t>(w.len, item_.size - std::min(item_.size, w.offset));
        if (r.offset != w.offset || r.size != item_.size || r.data.size() != want)
            return finish(&s, "bad reply", now);
        if (sink_)
            sink_(r.offset, r.data);
        lat_.push_back(now - w.at);
        replies_++;
        land(r.data.size(), now);
    } else if (r.kind == LinkRead::Error && r.code == proto::err::busy) {
        retry_.push_back({w.offset, w.len, now + 1000, w.tries});
    } else if (r.kind == LinkRead::Timeout) {
        timeouts_++;
        if (w.tries >= 2) {
            finish(&s, "stream timeout", now);
            s.close("stream timeout");
            return;
        }
        retry_.push_back({w.offset, w.len, now, w.tries + 1});
    } else {
        char why[32];
        snprintf(why, sizeof why, r.kind == LinkRead::Closed ? "closed" : "error %u", r.code);
        return finish(&s, why, now);
    }
    if (next_ >= item_.size && open_.empty() && retry_.empty())
        finish(&s, "done", now);
}

void LinkPull::land(uint64_t n, int64_t now)
{
    got_ += n;
    landed_ += n;
    sec_bytes_ += n;
    ten_bytes_ += n;
    if (head_ms_ < 0 && got_ >= 65536) {
        head_ms_ = now - start_;
        printf("funeos: dev pull file %llu first 64 KiB in %lld ms\n", (unsigned long long)item_.file,
               (long long)head_ms_);
    }
}

void LinkPull::tick(int64_t now)
{
    if (!on_)
        return;
    if (now - sec_at_ >= 1000) {
        printf("funeos: dev pull 1 s %llu kB/s\n", (unsigned long long)(sec_bytes_ * 1000 / (uint64_t)(now - sec_at_) / 1000));
        sec_bytes_ = 0;
        sec_at_ = now;
    }
    if (now - ten_at_ >= 10000)
        report(now);
}

void LinkPull::report(int64_t now)
{
    int64_t span = std::max<int64_t>(1, now - ten_at_);
    std::sort(lat_.begin(), lat_.end());
    int64_t p50 = lat_.empty() ? -1 : lat_[lat_.size() / 2];
    int64_t p99 = lat_.empty() ? -1 : lat_[std::min(lat_.size() - 1, lat_.size() * 99 / 100)];
    printf("funeos: dev pull 10 s %llu kB/s, read p50 %lld ms p99 %lld ms, loop %lld us per reply (tick max %lld us), "
           "late replies %llu, error 13 %llu, cancel to 13 %lld ms, drained %lld ms\n",
           (unsigned long long)(ten_bytes_ * 1000 / (uint64_t)span / 1000), (long long)p50, (long long)p99,
           (long long)(replies_ ? loop_us_ / replies_ : 0), (long long)loop_max_, (unsigned long long)late_,
           (unsigned long long)cancelled_,
           (long long)cancel_ms_, (long long)drain_ms_);
    lat_.clear();
    ten_bytes_ = 0;
    loop_us_ = loop_max_ = 0;
    replies_ = 0;
    ten_at_ = now;
}

void LinkPull::finish(LinkSession* s, const char* why, int64_t now)
{
    std::vector<uint16_t> seqs;
    for (const auto& o : open_)
        seqs.push_back(o.first);
    bool cut = false;
    if (!seqs.empty() && s && s->open()) {
        cut = s->cancel(seqs, now);
        cancel_at_ = now;
        cancel_ms_ = drain_ms_ = -1;
        cancel_left_ += seqs.size();
    }
    open_.clear();
    retry_.clear();
    report(now);
    int64_t ms = std::max<int64_t>(1, now - start_);
    printf("funeos: dev pull file %llu %s: %llu of %llu bytes in %lld ms, %llu kB/s\n", (unsigned long long)item_.file,
           why, (unsigned long long)got_, (unsigned long long)item_.size, (long long)ms,
           (unsigned long long)(got_ * 1000 / (uint64_t)ms / 1000));
    if (s && !cut)
        log_event("funeos: link pull landed %llu\n", (unsigned long long)s->landed());
    on_ = false;
    done_ = std::string(why) == "done";
}

int64_t LinkPull::next_at() const
{
    if (!on_)
        return -1;
    int64_t t = std::min(sec_at_ + 1000, ten_at_ + 10000);
    for (const Want& w : retry_)
        t = std::min(t, w.at);
    return t;
}

}
