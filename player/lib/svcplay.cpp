#include "svcplay.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>

#include "util.h"

namespace fd {

namespace {

uint32_t ms32(int64_t v) { return (uint32_t)std::clamp<int64_t>(v, 0, UINT32_MAX); }

}

uint64_t svc_boot_hash(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    char b[64];
    ssize_t n = ::read(fd, b, sizeof b);
    ::close(fd);
    std::string id = n > 0 ? trim(std::string_view(b, (size_t)n)) : std::string();
    if (id.empty())
        return 0;
    uint64_t h = hash64(id);
    return h ? h : 1;
}

std::string svc_play_id(uint64_t boot, uint32_t seq)
{
    uint8_t b[16] = {};
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = ::read(fd, b, sizeof b);
        (void)n;
        ::close(fd);
    }
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME, &t);
    char s[48];
    snprintf(s, sizeof s, "%016" PRIx64 "%016" PRIx64 "%08" PRIx32, boot,
             (uint64_t)((uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec), seq);
    uint64_t h[2] = {hash64(s), 0};
    h[1] = hash64(s, h[0]);
    for (int i = 0; i < 16; i++)
        b[i] ^= (uint8_t)(h[i / 8] >> (8 * (i % 8)));
    b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);
    return std::string((const char*)b, sizeof b);
}

std::string SvcPlays::token(const std::string& id, uint32_t stream) const
{
    for (auto it = tokens_.rbegin(); it != tokens_.rend(); ++it)
        if (it->id == id && it->stream == stream)
            return it->report;
    return std::string();
}

void SvcPlays::report(const std::string& id, uint32_t stream, const std::string& report)
{
    tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(),
                                 [&](const Token& t) { return t.id == id && t.stream == stream; }),
                  tokens_.end());
    if (tokens_.size() >= kSvcPlayTokens)
        tokens_.pop_front();
    tokens_.push_back({id, report, stream});
    if (open_ && cur_.id == id && stream_ == stream)
        cur_.report = report;
}

void SvcPlays::start(const PlayEdge& e, const SvcPlayRow& row)
{
    open_ = true;
    playing_ = last_playing_ = true;
    key_ = e.key;
    stream_ = e.stream;
    pos_ = e.pos_ms;
    dur_ = 0;
    cur_ = SvcPlay();
    cur_.id = row.id;
    cur_.key = row.key;
    cur_.context = row.context;
    cur_.start_boot = e.boot_ms;
    cur_.start_ms = ms32(e.pos_ms);
    cur_.report = token(row.id, e.stream);
}

void SvcPlays::finish(int64_t boot_ms, bool ended)
{
    int64_t end = ended && dur_ ? dur_ : last_playing_ && dur_ && dur_ - pos_ <= kSvcPlayEndMs ? dur_ : pos_;
    cur_.end_boot = std::max(boot_ms, cur_.start_boot);
    cur_.end_ms = ms32(end);
    cur_.play = svc_play_id(boot_, ++seq_);
    done_.push_back(std::move(cur_));
    cur_ = SvcPlay();
    open_ = false;
}

void SvcPlays::stop(int64_t boot_ms, int64_t pos_ms)
{
    if (!playing_ || cur_.marks.size() + 2 > kSvcPlayMarks)
        return;
    cur_.marks.push_back({boot_ms, ms32(pos_ms), false});
    playing_ = false;
}

void SvcPlays::edge(const PlayEdge& e, const SvcPlayRow* row)
{
    switch (e.kind) {
    case PlayEdge::Started:
        if (open_ && e.key == key_ && !e.fresh) {
            stream_ = e.stream;
            std::string t = token(cur_.id, e.stream);
            if (!t.empty())
                cur_.report = t;
            return;
        }
        if (!e.fresh)
            return;
        if (open_)
            finish(e.boot_ms, false);
        if (row)
            start(e, *row);
        return;
    case PlayEdge::Seek:
        if (open_ && e.key == key_)
            stop(e.boot_ms, e.pos_ms);
        return;
    case PlayEdge::Ended:
        if (!open_ || e.key != key_)
            return;
        if (e.pos_ms > 0)
            dur_ = e.pos_ms;
        finish(e.boot_ms, true);
        return;
    }
}

void SvcPlays::sample(const PlaySample& s)
{
    if (!open_)
        return;
    if (!s.local || s.key != key_) {
        finish(s.boot_ms, false);
        return;
    }
    if (s.dur_ms > 0)
        dur_ = s.dur_ms;
    if (!s.playing) {
        stop(s.boot_ms, s.pos_ms);
    } else if (!s.held && !playing_) {
        cur_.marks.push_back({s.boot_ms, ms32(s.pos_ms), true});
        playing_ = true;
    }
    pos_ = s.pos_ms;
    last_playing_ = s.playing;
}

void SvcPlays::close(int64_t boot_ms)
{
    if (open_)
        finish(boot_ms, false);
}

}
