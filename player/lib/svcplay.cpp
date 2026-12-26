#include "svcplay.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

#include "util.h"

namespace fd {

namespace {

uint32_t ms32(int64_t v) { return (uint32_t)std::clamp<int64_t>(v, 0, UINT32_MAX); }

}

bool svc_boot_hash(uint64_t& out, const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char b[64];
    ssize_t n = ::read(fd, b, sizeof b);
    int e = n < 0 ? errno : 0;
    ::close(fd);
    errno = e;
    std::string id = n > 0 ? trim(std::string_view(b, (size_t)n)) : std::string();
    if (id.empty())
        return false;
    uint64_t h = hash64(id);
    out = h ? h : 1;
    return true;
}

bool svc_play_id(std::string& out)
{
    uint8_t b[16];
    if (!urandom_read(b, sizeof b))
        return false;
    b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);
    out.assign((const char*)b, sizeof b);
    return true;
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
    quiet_ = sampled_ = false;
    heard_ = loud_;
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
    if (!heard_) {
        cur_ = SvcPlay();
        open_ = false;
        return;
    }
    int64_t end = pos_;
    if (!quiet_ && dur_ && (ended || (last_playing_ && dur_ - pos_ <= kSvcPlayEndMs)))
        end = dur_;
    cur_.end_boot = std::max(boot_ms, cur_.start_boot);
    cur_.end_ms = ms32(end);
    if (svc_play_id(cur_.play))
        done_.push_back(std::move(cur_));
    else
        fprintf(stderr, "funeos: svc: %s play not recorded, no random bytes\n", cur_.id.c_str());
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
    loud_ = s.audible;
    if (!open_)
        return;
    if (!s.local || s.key != key_) {
        finish(s.boot_ms, false);
        return;
    }
    if (s.dur_ms > 0)
        dur_ = s.dur_ms;
    bool was_quiet = quiet_;
    quiet_ = s.playing ? !s.audible : quiet_;
    heard_ = (heard_ && sampled_) || (s.playing && s.audible && !s.held);
    sampled_ = true;
    if (!s.playing || quiet_) {
        stop(s.boot_ms, s.pos_ms);
    } else if (!s.held && !playing_) {
        cur_.marks.push_back({s.boot_ms, ms32(s.pos_ms), true});
        playing_ = true;
    }
    if (!quiet_ || !was_quiet)
        pos_ = s.pos_ms;
    last_playing_ = s.playing;
}

void SvcPlays::close(int64_t boot_ms)
{
    if (open_)
        finish(boot_ms, false);
}

}
