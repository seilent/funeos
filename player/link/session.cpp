#include "session.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"

namespace fd {

namespace {

bool from_app(const proto::Msg* m)
{
    return m && (std::string_view(m->dir) == "app" || std::string_view(m->dir) == "both");
}

int group_of(uint8_t type)
{
    namespace m = proto::msg;
    switch (type) {
    case m::SCHEMA:
    case m::SETTINGS:
    case m::SET:
    case m::DRAFT:
        return proto::feature::settings;
    case m::EQ:
    case m::EQ_SET:
        return proto::feature::eq;
    case m::EQ_PRESET:
        return proto::feature::eqPresets;
    case m::LIVE:
        return proto::feature::liveRows;
    case m::ART_BLOCK:
        return proto::feature::artBlock;
    case m::ART_PICK:
        return proto::feature::artPick;
    case m::LIB:
    case m::LIB_GET:
    case m::PLAY:
    case m::ACTION:
        return proto::feature::library;
    case m::QUEUE:
    case m::QUEUE_OP:
        return proto::feature::queue;
    case m::IMG_BEGIN:
    case m::IMG_DATA:
    case m::IMG_END:
    case m::IMG_LIST:
    case m::IMG_DEL:
    case m::IMG_ABORT:
        return proto::feature::image;
    case m::IMG_TAG:
        return proto::feature::imgOrigin;
    case m::ART_GET:
        return proto::feature::art;
    case m::LYR_GET:
        return proto::feature::lyricsGet;
    case m::PLAYLOG_GET:
    case m::PLAYLOG_ACK:
        return proto::feature::playLog;
    case m::STREAM_READ:
    case m::STREAM_CANCEL:
    case m::PHONE_LIST:
    case m::PHONE_ART:
        return proto::feature::phoneFiles;
    case m::LYR_OFFSET:
        return proto::feature::lyricsOffset;
    case m::LRC_PUT:
    case m::LRC_DEL:
        return proto::feature::lyrics;
    case m::LRC_DOC:
        return proto::feature::lyricsSyl;
    case m::FETCH_SKIP:
        return proto::feature::fetchShare;
    case m::UPD_BEGIN:
    case m::UPD_DATA:
    case m::UPD_END:
    case m::UPD_ABORT:
        return proto::feature::update;
    case m::UPD_WANT:
    case m::UPD_WANT_FAIL:
        return proto::feature::updWant;
    case m::UPD_NOTICE:
        return proto::feature::updNotice;
    case m::SVC_LOGIN:
    case m::SVC_LOGIN_END:
    case m::SVC_PKCE:
    case m::SVC_KEYS:
        return proto::feature::svcLogin;
    case m::SVC_LOGIN_START:
    case m::SVC_LOGOUT:
    case m::SVC_STATE:
        return proto::feature::svcAccount;
    case m::RECEIVER_MODE:
        return proto::feature::receiverMode;
    case m::APP_BEGIN:
    case m::APP_DATA:
    case m::APP_END:
    case m::APP_ABORT:
    case m::APP_STATE:
        return proto::feature::appPkg;
    case m::LIB_DELETE:
    case m::BIND_ASK:
        return proto::feature::libDelete;
    case m::SCROB_AUTH:
        return proto::feature::scrobWifi;
    case m::QP_GET:
    case m::QP_PIN:
        return proto::feature::quickplay;
    case m::PL_EDIT:
        return proto::feature::playlistEdit;
    case m::TRACK_INFO:
        return proto::feature::trackInfo;
    case m::WEB_PAIR_BEGIN:
    case m::WEB_PAIR_END:
    case m::WEB_AUTH:
    case m::WEB_SEALED:
    case m::DEV_NAME:
    case m::WEB_ACCOUNT:
    case m::WEB_LOGIN_INFO:
    case m::WEB_LOGIN_BEGIN:
    case m::WEB_LOGIN_END:
    case m::WEB_PLAY:
    case m::WEB_PLAYED:
    case m::WEB_PLAY_END:
    case m::WEB_REMOTE:
    case m::WEB_SCROB_GET:
    case m::WEB_SCROB_LASTFM:
    case m::WEB_SCROB_LB:
    case m::WEB_SCROB_OUT:
    case m::WEB_SCROB:
    case m::PHOTO_GET:
    case m::SYNC_INFO:
    case m::SYNC_CFG:
    case m::SYNC_VIEW:
    case m::ADDR_LIST:
    case m::ADDR_OP:
        return proto::feature::web;
    case m::STORAGE_GET:
    case m::CARD_LIST:
    case m::CARD_GET:
    case m::TRASH_LIST:
    case m::CARD_OP:
    case m::CARD_PUT:
    case m::CARD_DATA:
    case m::CARD_MARK:
    case m::CARD_END:
    case m::CARD_ACK:
    case m::CARD_PLAN:
    case m::TAG_GET:
    case m::TAG_SET:
    case m::TAG_STATE:
    case m::TAG_FIND:
    case m::TAG_SONGS:
        return proto::feature::cardFiles;
    case m::LIB_INDEX:
        return proto::feature::libPages;
    case m::PKG_BEGIN:
    case m::PKG_DATA:
    case m::PKG_END:
    case m::PKG_ABORT:
        return proto::feature::playerPkg;
    default:
        return -1;
    }
}

bool slow_reply(uint8_t type)
{
    namespace m = proto::msg;
    switch (type) {
    case m::SVC_KEYS:
    case m::SVC_LOGIN_START:
    case m::SVC_LOGOUT:
    case m::APP_BEGIN:
    case m::APP_END:
    case m::BIND_ASK:
    case m::SCROB_AUTH:
    case m::WEB_PAIR_BEGIN:
    case m::WEB_PAIR_END:
    case m::WEB_AUTH:
    case m::WEB_ACCOUNT:
    case m::WEB_LOGIN_BEGIN:
    case m::WEB_LOGIN_END:
    case m::WEB_PLAY:
    case m::CARD_OP:
    case m::CARD_PLAN:
    case m::CARD_PUT:
    case m::CARD_MARK:
    case m::CARD_END:
    case m::CARD_LIST:
    case m::STORAGE_GET:
    case m::TRASH_LIST:
    case m::WEB_SCROB_LASTFM:
    case m::WEB_SCROB_LB:
    case m::LOGS_GET:
    case m::CARD_GET:
    case m::PHOTO_GET:
    case m::TAG_GET:
    case m::TAG_FIND:
    case m::TAG_SONGS:
    case m::ADDR_OP:
        return true;
    default:
        return false;
    }
}

bool auth_type(uint8_t type)
{
    namespace m = proto::msg;
    return type == m::WEB_PAIR_BEGIN || type == m::WEB_PAIR_END || type == m::WEB_AUTH || type == m::WEB_LOGIN_INFO ||
           type == m::WEB_LOGIN_BEGIN || type == m::WEB_LOGIN_END;
}

std::vector<uint8_t> error_body(uint8_t code, const std::string& text, const std::vector<std::string>& refused,
                                const char* detail = nullptr, bool copy = false, const std::string& held = "")
{
    namespace t = proto::tag::error;
    LinkWriter w;
    w.u8(t::code, code).str(t::text, text);
    for (const std::string& k : refused)
        w.str(t::refused, k);
    if (detail)
        w.str(t::detail, detail);
    if (copy)
        w.flag(t::copy, true);
    if (!held.empty())
        w.str(t::heldGo, held);
    return w.data();
}

}

LinkWriter link_about_rec(const LinkAboutLine& a)
{
    namespace t = proto::tag::AboutLine;
    LinkWriter r;
    r.str(t::title, a.title).str(t::value, a.value).flag(t::mixed, a.mixed);
    return r;
}

std::vector<uint8_t> link_error_body(uint8_t code, const std::string& text) { return error_body(code, text, {}); }

LinkSession::LinkSession(int fd, const LinkHello& hello, LinkHandler* handler, int64_t now)
    : fd_(fd), hello_(hello), handler_(handler), start_(now), last_rx_(now), last_tx_(now), anchor_(now)
{
    if (fd_ < 0)
        return;
    int fl = fcntl(fd_, F_GETFL);
    if (fl < 0 || fcntl(fd_, F_SETFL, fl | O_NONBLOCK) < 0)
        close("fcntl");
}

LinkSession::~LinkSession()
{
    if (fd_ >= 0 && closer_)
        closer_(fd_);
    if (fd_ >= 0) {
        shut();
        ::close(fd_);
    }
}

void LinkSession::shut()
{
    if (::shutdown(fd_, SHUT_RDWR) == 0)
        log_event("funeos: link channel shut\n");
    else
        log_event("funeos: link channel shut failed: %s\n", strerror(errno));
}

void LinkSession::close(const std::string& why)
{
    if (fd_ < 0)
        return;
    if (has(proto::msg::STREAM_READ) && app_has(proto::msg::STREAM_READ))
        log_event("funeos: link pull landed %llu\n", (unsigned long long)landed_);
    if (closer_)
        closer_(fd_);
    shut();
    ::close(fd_);
    fd_ = -1;
    why_ = why;
    out_.clear();
    opens_.clear();
    end_ask(LinkAnswer::Closed, 0);
    end_reads();
    queued_ = 0;
    img_ = Image{};
    unstage();
    std::vector<uint8_t>().swap(stage_);
}

void LinkSession::unstage()
{
    if (!stage_.empty())
        link_wipe(stage_.data(), stage_.size());
    staged_ = 0;
}

uint16_t LinkSession::next_seq()
{
    if (++seq_ == 0)
        seq_ = 1;
    return seq_;
}

void LinkSession::web()
{
    web_ = true;
    gate_left_ = proto::requestTimeoutMs;
}

void LinkSession::web_left(int64_t ms, int64_t now)
{
    gate_left_ = ms;
    gate_at_ = now;
}

bool LinkSession::busy(int64_t now) const { return busy_since_ >= 0 && now - busy_since_ < proto::busyCapMs; }

uint32_t LinkSession::interval(int64_t now) const { return busy(now) ? hello_.busy_ms : hello_.idle_ms; }

int64_t LinkSession::dead_at(int64_t now, int64_t iv) const
{
    int64_t ask = asked_ > last_rx_ ? asked_ : std::max(std::max(last_rx_, last_ping_) + iv, now);
    return std::max(std::max(last_rx_, anchor_) + proto::deadIntervals * iv, ask + (proto::deadIntervals - 1) * iv);
}

int64_t LinkSession::hold_until(int64_t now, int64_t work_ms) const
{
    int64_t t = -1;
    auto upto = [&](int64_t end) {
        if (end > now && end > t)
            t = end;
    };
    if (fd_ < 0)
        return t;
    for (const Open& o : opens_)
        upto(o.deadline > 0 ? o.deadline : o.at + proto::requestTimeoutMs);
    if (ask_.type)
        upto(ask_.deadline);
    for (const Read& r : reads_)
        upto(r.issued + proto::requestTimeoutMs);
    if (work_at_ >= 0)
        upto(work_at_ + work_ms);
    if (wrote_at_ >= 0)
        upto(wrote_at_ + kLinkWriteHoldMs);
    return t;
}

bool LinkSession::has(uint8_t type) const
{
    int g = group_of(type);
    return g < 0 || ((hello_.features >> g) & 1);
}

bool LinkSession::app_has(uint8_t type) const
{
    int g = group_of(type);
    return g < 0 || ((app_features_ >> g) & 1);
}

bool LinkSession::app_bit(int bit) const { return (app_features_ >> bit) & 1; }

bool LinkSession::offered(int bit) const { return (hello_.features >> bit) & 1; }

void LinkSession::end_ask(LinkAnswer::Kind k, uint8_t code, LinkBody body)
{
    if (!ask_.type)
        return;
    LinkAnswer a;
    a.type = ask_.type;
    a.seq = ask_.seq;
    a.kind = k;
    a.code = code;
    a.body = std::move(body);
    answers_.push_back(a);
    ask_ = {0, 0, 0};
}

bool LinkSession::take_answer(LinkAnswer& out)
{
    if (answers_.empty())
        return false;
    out = std::move(answers_.front());
    answers_.pop_front();
    return true;
}

void LinkSession::end_reads()
{
    for (const Read& r : reads_) {
        LinkRead d;
        d.seq = r.seq;
        d.kind = LinkRead::Closed;
        d.cancelled = r.cancelled;
        d.offset = r.offset;
        d.issued = r.issued;
        reads_done_.push_back(std::move(d));
    }
    reads_.clear();
}

bool LinkSession::take_read(LinkRead& out)
{
    if (reads_done_.empty())
        return false;
    out = std::move(reads_done_.front());
    reads_done_.pop_front();
    return true;
}

bool LinkSession::can_read() const { return can_ask(proto::msg::STREAM_READ); }

uint16_t LinkSession::read(uint64_t file, uint64_t rev, uint64_t offset, uint32_t len, int64_t now)
{
    if (!can_read() || len == 0 || len > (uint32_t)proto::streamChunk || reads_.size() >= (size_t)proto::streamWindowMax)
        return 0;
    namespace t = proto::tag::STREAM_READ;
    LinkWriter w;
    w.u64(t::file, file).u64(t::rev, rev).u64(t::offset, offset).u32(t::len, len);
    size_t stamp = (size_t)proto::headerBytes + w.size() + (size_t)proto::tlvHeaderBytes;
    w.u64(t::landed, landed_);
    uint16_t seq = next_seq();
    reads_.push_back({seq, offset, now, (frozen_at_ >= 0 ? frozen_at_ : now) + proto::requestTimeoutMs, false});
    send(proto::msg::STREAM_READ, proto::flagWant, seq, w.data(), now, stamp);
    return fd_ >= 0 ? seq : 0;
}

bool LinkSession::cancel(const std::vector<uint16_t>& seqs, int64_t now)
{
    if (!open())
        return false;
    LinkWriter w;
    for (Read& r : reads_)
        if (!r.cancelled && std::find(seqs.begin(), seqs.end(), r.seq) != seqs.end()) {
            r.cancelled = true;
            w.u16(proto::tag::STREAM_CANCEL::seq, r.seq);
        }
    if (!w.size())
        return false;
    send(proto::msg::STREAM_CANCEL, 0, next_seq(), w.data(), now);
    log_event("funeos: link pull landed %llu\n", (unsigned long long)landed_);
    return true;
}

void LinkSession::hold_read(bool held, int64_t now)
{
    if (read_held_ && !held)
        anchor_ = now;
    read_held_ = held;
    freeze(now);
}

void LinkSession::pause_reads(bool paused, int64_t now)
{
    reads_paused_ = paused;
    freeze(now);
}

void LinkSession::freeze(int64_t now)
{
    bool frozen = read_held_ || reads_paused_;
    if (frozen && frozen_at_ < 0) {
        frozen_at_ = now;
    } else if (!frozen && frozen_at_ >= 0) {
        for (Read& r : reads_)
            r.deadline += now - frozen_at_;
        frozen_at_ = -1;
    }
}

bool LinkSession::can_ask(uint8_t type) const
{
    const proto::Msg* m = link_msg(type);
    return open() && m && std::string_view(m->dir) == "dev" && std::string_view(m->mode) == "req" && has(type) &&
           app_has(type);
}

uint16_t LinkSession::ask(uint8_t type, const LinkWriter& body, int64_t now, int64_t timeout_ms)
{
    if (ask_.type || !can_ask(type) || body.size() > (size_t)proto::maxPayload)
        return 0;
    uint16_t seq = next_seq();
    ask_ = {type, seq, now + timeout_ms};
    send(type, proto::flagWant, seq, body.data(), now);
    return fd_ >= 0 ? seq : 0;
}

void LinkSession::mode(int64_t now)
{
    bool fast = busy(now);
    if (fast && !fast_ && anchor_ <= last_rx_)
        anchor_ = now;
    fast_ = fast;
}

void LinkSession::set_busy(bool busy, int64_t now)
{
    busy_ = busy;
    if (busy && busy_since_ < 0)
        busy_since_ = now;
    mode(now);
}

void LinkSession::gate_time(int64_t now)
{
    if (web_pending() && open_ && !closing_ && opens_.empty())
        gate_left_ -= now - gate_at_;
    gate_at_ = now;
}

int LinkSession::tick(int64_t now)
{
    gate_time(now);
    if (fd_ >= 0)
        read(now);
    if (fd_ >= 0 && !tx_hold_)
        write(now);
    if (fd_ >= 0)
        timers(now);
    if (fd_ < 0)
        return -1;
    int64_t iv = interval(now);
    int64_t t = INT64_MAX;
    if (open())
        t = (held() ? std::max(last_ping_, start_) : std::max(last_rx_, last_ping_)) + iv;
    if (!closing_ && !(held() && staged_ >= kLinkReadBytes))
        t = std::min(t, dead_at(now, iv));
    if (!open_ && !closing_)
        t = std::min(t, start_ + proto::helloTimeoutMs);
    if (web_pending() && open_ && !closing_ && opens_.empty())
        t = std::min(t, now + std::max<int64_t>(0, gate_left_));
    if (!out_.empty())
        t = std::min(t, std::max(last_tx_, anchor_) + proto::deadIntervals * iv);
    if (closing_)
        t = std::min(t, closing_at_ + iv);
    if (busy_since_ >= 0 && busy(now))
        t = std::min(t, busy_since_ + proto::busyCapMs);
    for (const Open& o : opens_)
        if (o.deadline > 0)
            t = std::min(t, o.deadline);
    if (ask_.type)
        t = std::min(t, ask_.deadline);
    if (frozen_at_ < 0)
        for (const Read& r : reads_)
            t = std::min(t, r.deadline);
    return (int)std::min<int64_t>(INT_MAX, std::max<int64_t>(0, t - now));
}

bool LinkSession::idle() const
{
    return open() && !busy_ && !held() && !staged_ && opens_.empty() && !img_.active && !ask_.type && reads_.empty();
}

int64_t LinkSession::quiet_until(int64_t now) const
{
    if (!idle() || busy_since_ >= 0 || !out_.empty())
        return -1;
    int64_t iv = interval(now);
    int64_t t = std::min(std::max(last_rx_, last_ping_) + iv, dead_at(now, iv));
    return web_pending() ? std::min(t, gate_at_ + std::max<int64_t>(0, gate_left_)) : t;
}

void LinkSession::read(int64_t now)
{
    if (closing_)
        return;
    if (seal_wait_) {
        if (seal_->held())
            return stage(now);
        seal_wait_ = false;
        LinkCommand c = std::move(sealed_);
        sealed_ = LinkCommand();
        dispatch(c, now);
        feed(nullptr, 0, now);
    }
    if (read_held_)
        return stage(now);
    size_t total = 0;
    if (staged_) {
        total = staged_;
        feed(stage_.data(), staged_, now);
        unstage();
    }
    uint8_t buf[4096];
    bool secret = false;
    while (fd_ >= 0 && !closing_ && !seal_wait_ && total < kLinkReadBytes) {
        ssize_t r = ::read(fd_, buf, sizeof buf);
        if (r > 0) {
            last_rx_ = now;
            total += (size_t)r;
            secret |= feed(buf, (size_t)r, now);
        } else if (r == 0) {
            close("eof");
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else {
            close("read error");
        }
    }
    if (secret)
        link_wipe(buf, sizeof buf);
}

void LinkSession::stage(int64_t now)
{
    if (stage_.empty())
        stage_.resize(kLinkReadBytes);
    while (fd_ >= 0 && staged_ < stage_.size()) {
        ssize_t r = ::read(fd_, stage_.data() + staged_, stage_.size() - staged_);
        if (r > 0) {
            last_rx_ = now;
            staged_ += (size_t)r;
        } else if (r == 0) {
            close("eof");
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else {
            close("read error");
        }
    }
}

bool LinkSession::feed(const uint8_t* p, size_t n, int64_t now)
{
    bool secret = false;
    reader_.feed(p, n);
    LinkFrame f;
    while (fd_ >= 0 && !closing_ && !seal_wait_ && reader_.next(f) == 1) {
        frame(f, now);
        if (f.type == proto::msg::SVC_KEYS || f.type == proto::msg::SCROB_AUTH || f.type == proto::msg::WEB_SEALED) {
            link_wipe(f.body.data(), f.body.size());
            secret = true;
        }
        if (framed_)
            framed_(f);
    }
    if (fd_ >= 0 && reader_.fault() != LinkFault::None)
        close(link_fault_name(reader_.fault()));
    return secret;
}

void LinkSession::write(int64_t now)
{
    while (fd_ >= 0 && !out_.empty()) {
        Out& o = out_.front();
        if (o.stamp && o.sent == 0)
            for (size_t k = 0; k < 8; k++)
                o.bytes[o.stamp + k] = uint8_t(landed_ >> (8 * k));
        ssize_t r = ::send(fd_, o.bytes.data() + o.sent, o.bytes.size() - o.sent, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (r > 0) {
            o.sent += (size_t)r;
            queued_ -= (size_t)r;
            last_tx_ = wrote_at_ = now;
            if (o.type != proto::msg::PING)
                work_at_ = now;
            if (o.sent == o.bytes.size())
                out_.pop_front();
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            close("write error");
        }
    }
    if (fd_ >= 0 && closing_ && out_.empty())
        close("bye");
}

void LinkSession::timers(int64_t now)
{
    bool b = busy_ || !opens_.empty() || !out_.empty() || img_.active || ask_.type || !reads_.empty();
    if (!b)
        busy_since_ = -1;
    else if (busy_since_ < 0)
        busy_since_ = now;
    mode(now);
    int64_t iv = interval(now);
    if (!open_ && !closing_ && now - start_ >= proto::helloTimeoutMs)
        return close("hello timeout");
    gate_time(now);
    if (web_pending() && open_ && !closing_ && gate_left_ <= 0)
        return close("auth timeout");
    if (!closing_ && !(held() && staged_ >= kLinkReadBytes) && now >= dead_at(now, iv))
        return close("dead");
    if (!out_.empty() && now - std::max(last_tx_, anchor_) >= proto::deadIntervals * iv)
        return close("stalled");
    if (closing_ && now - closing_at_ >= iv)
        return close("bye");
    for (size_t k = 0; k < opens_.size() && fd_ >= 0;) {
        if (opens_[k].deadline > 0 && now >= opens_[k].deadline) {
            Open o = opens_[k];
            opens_.erase(opens_.begin() + (long)k);
            send(o.type, proto::flagReply | proto::flagError, o.seq, error_body(proto::err::busy, "busy", {}), now);
        } else {
            k++;
        }
    }
    if (fd_ < 0)
        return;
    if (ask_.type && now >= ask_.deadline)
        end_ask(LinkAnswer::Timeout, 0);
    for (size_t k = 0; frozen_at_ < 0 && k < reads_.size();) {
        if (now >= reads_[k].deadline) {
            LinkRead d;
            d.seq = reads_[k].seq;
            d.kind = LinkRead::Timeout;
            d.cancelled = reads_[k].cancelled;
            d.offset = reads_[k].offset;
            d.issued = reads_[k].issued;
            reads_done_.push_back(std::move(d));
            reads_.erase(reads_.begin() + (long)k);
        } else {
            k++;
        }
    }
    if (open() && now - (held() ? std::max(last_ping_, start_) : std::max(last_rx_, last_ping_)) >= iv) {
        last_ping_ = now;
        asked_ = asked_ > last_rx_ ? asked_ : now;
        send(proto::msg::PING, proto::flagWant, next_seq(), {}, now);
        if (!tx_hold_)
            write(now);
    }
}

void LinkSession::frame(LinkFrame& f, int64_t now)
{
    if (f.type != proto::msg::PING)
        work_at_ = now;
    LinkCommand c;
    c.type = f.type;
    c.flags = f.flags;
    c.seq = f.seq;
    LinkFault r = link_decode_frame(f, c.body);
    if (r != LinkFault::None)
        return close(link_fault_name(r));
    if (!open_) {
        if (f.type == proto::msg::HELLO && c.want() && !(f.flags & (proto::flagReply | proto::flagError)))
            return hello(c, now);
        return close("before hello");
    }
    if (f.flags & (proto::flagReply | proto::flagError)) {
        if (web_pending())
            return;
        if (f.type == proto::msg::STREAM_READ)
            return stream_reply(f, c);
        if (ask_.type && f.type == ask_.type && f.seq == ask_.seq) {
            uint8_t code = f.flags & proto::flagError ? (uint8_t)c.body.u("code") : 0;
            end_ask(f.flags & proto::flagError ? LinkAnswer::Error : LinkAnswer::Reply, code, std::move(c.body));
        }
        return;
    }
    if (web_ && f.type == proto::msg::WEB_SEALED)
        return unseal(c, now);
    dispatch(c, now);
}

void LinkSession::unseal(LinkCommand& c, int64_t now)
{
    if (!seal_)
        return;
    const LinkField* ctr = c.body.get("ctr");
    const LinkField* in = c.body.get("frame");
    const LinkField* mac = c.body.get("mac");
    if (c.want() || !ctr || !in || !mac || mac->s.size() != (size_t)proto::webMacBytes ||
        in->s.size() > (size_t)proto::maxPayload - 32 || ctr->u <= ctr_ ||
        !seal_->check((uint32_t)ctr->u, in->s, mac->s))
        return close("seal");
    LinkReader rd;
    rd.feed((const uint8_t*)in->s.data(), in->s.size());
    LinkFrame f;
    if (rd.next(f) != 1 || rd.pending())
        return close("seal");
    ctr_ = (uint32_t)ctr->u;
    LinkCommand x;
    x.type = f.type;
    x.flags = f.flags;
    x.seq = f.seq;
    x.ctr = ctr_;
    x.sealed = true;
    LinkFault r = link_decode_frame(f, x.body);
    link_wipe(f.body.data(), f.body.size());
    for (LinkField& b : c.body.fields)
        link_wipe(&b.s[0], b.s.size());
    if (r != LinkFault::None)
        return close(link_fault_name(r));
    if (x.flags & (proto::flagReply | proto::flagError))
        return;
    if (seal_->held()) {
        sealed_ = std::move(x);
        seal_wait_ = true;
        return;
    }
    dispatch(x, now);
}

bool LinkSession::gated(const LinkCommand& c) const
{
    namespace m = proto::msg;
    if (c.sealed)
        return auth_type(c.type) || c.type == m::WEB_SEALED || (!authed_ && c.type != m::WEB_ACCOUNT);
    if (!web_ || authed_ || c.type == m::PING)
        return false;
    return seal_ || !auth_type(c.type);
}

void LinkSession::stream_reply(LinkFrame& f, LinkCommand& c)
{
    const LinkField* x = f.flags & proto::flagError ? nullptr : c.body.get("data");
    landed_ += x ? x->s.size() : 0;
    auto it = std::find_if(reads_.begin(), reads_.end(), [&](const Read& r) { return r.seq == f.seq; });
    if (it == reads_.end())
        return;
    LinkRead d;
    d.seq = it->seq;
    d.cancelled = it->cancelled;
    d.issued = it->issued;
    d.offset = it->offset;
    reads_.erase(it);
    if (f.flags & proto::flagError) {
        d.kind = LinkRead::Error;
        d.code = (uint8_t)c.body.u("code");
    } else {
        d.offset = c.body.u("offset");
        d.size = c.body.u("size");
        for (LinkField& x : c.body.fields)
            if (x.def && std::string_view(x.def->field) == "data")
                d.data = std::move(x.s);
    }
    reads_done_.push_back(std::move(d));
}

void LinkSession::hello(LinkCommand& c, int64_t now)
{
    if (c.body.u("major", UINT64_MAX) != (uint64_t)proto::major)
        return bye(proto::val::BYE_REASON::version, now);
    app_offer_ = app_features_ = c.body.u("features");
    app_minor_ = (uint16_t)std::min<uint64_t>(c.body.u("minor"), UINT16_MAX);
    if (handler_)
        handler_->hello(hello_, app_features_);
    app_features_ &= hello_.features;
    app_features2_ = c.body.u("features2") & hello_.features2;
    namespace t = proto::tag::HELLO_reply;
    LinkWriter w;
    w.u32(t::magic, (uint32_t)proto::magic)
        .u16(t::major, (uint16_t)proto::major)
        .u16(t::minor, (uint16_t)proto::minor)
        .str(t::board, hello_.board)
        .str(t::version, hello_.version)
        .u16(t::screenW, hello_.screen_w)
        .u16(t::screenH, hello_.screen_h)
        .u16(t::backdropW, hello_.backdrop_w)
        .u16(t::backdropH, hello_.backdrop_h)
        .u32(t::maxPayload, (uint32_t)proto::maxPayload)
        .u32(t::idleMs, hello_.idle_ms)
        .u32(t::busyMs, hello_.busy_ms)
        .u64(t::features, hello_.features)
        .u32(t::libRev, hello_.lib_rev)
        .u32(t::settingsRev, hello_.settings_rev)
        .u32(t::snapRev, hello_.snap_rev);
    size_t slots = hello_.eq_slots.size();
    if (!(hello_.features >> proto::feature::eqStages & 1) || !app_bit(proto::feature::eqStages))
        slots = std::min<size_t>(slots, 2);
    for (size_t i = 0; i < slots; i++) {
        const LinkEqSlot& e = hello_.eq_slots[i];
        LinkWriter r;
        r.str(proto::tag::EqSlot::key, e.key).str(proto::tag::EqSlot::label, e.label);
        w.rec(t::eqSlot, r);
    }
    for (uint8_t b : hello_.band_types)
        w.u8(t::bandTypes, b);
    if ((hello_.features >> proto::feature::phoneFiles) & 1) {
        for (const std::string& m : hello_.phone_mime)
            w.str(t::phoneMime, m);
        w.u32(t::phoneMaxRate, hello_.phone_max_rate).u8(t::phoneMaxBits, hello_.phone_max_bits);
    }
    if (((hello_.features >> proto::feature::svcLogin) & 1) && app_bit(proto::feature::svcLogin))
        for (const LinkSvcInfo& s : hello_.services) {
            namespace si = proto::tag::SvcInfo;
            LinkWriter r;
            r.str(si::id, s.id).str(si::name, s.name);
            for (const std::string& k : s.secrets)
                r.str(si::secret, k);
            r.flag(si::pkce, s.pkce);
            w.rec(t::service, r);
        }
    if (!hello_.bind_token.empty()) {
        w.bytes(t::bindToken, hello_.bind_token.data(), hello_.bind_token.size());
        std::fill(hello_.bind_token.begin(), hello_.bind_token.end(), 0);
        hello_.bind_token.clear();
    }
    if (((hello_.features >> proto::feature::libDelete) & 1) && app_bit(proto::feature::libDelete) && hello_.boot_id)
        w.u64(t::bootId, hello_.boot_id);
    if (!hello_.web_nonce.empty()) {
        w.bytes(t::webNonce, hello_.web_nonce.data(), hello_.web_nonce.size())
            .bytes(t::webId, hello_.web_id.data(), hello_.web_id.size())
            .flag(t::webAccount, hello_.web_account);
        if (hello_.web_usb_setup)
            w.flag(t::webUsbSetup, true);
        if (hello_.web_internal)
            w.flag(t::internal, true);
        if (hello_.web_no_net)
            w.flag(t::noNet, true);
        if (hello_.web_sync)
            w.flag(t::devSync, true);
    }
    if (hello_.logs)
        w.flag(t::logs, true);
    if (((hello_.features >> proto::feature::about) & 1) && app_bit(proto::feature::about))
        for (const LinkAboutLine& a : hello_.about)
            w.rec(t::aboutLine, link_about_rec(a));
    if (board::kImageNotice && ((hello_.features >> proto::feature::updNotice) & 1)) {
        w.str(t::updateFile, board::kUpdateFile);
        if (board::staged_image(board::kUpdateKind))
            w.flag(t::updateInside, true);
    }
    if ((hello_.features >> proto::feature::playerPkg) & 1) {
        if (!hello_.image_build.empty())
            w.str(t::imageBuild, hello_.image_build);
        if (!hello_.image_version.empty())
            w.str(t::imageVersion, hello_.image_version);
        if (hello_.pkg_min_seq)
            w.u32(t::pkgMinSeq, hello_.pkg_min_seq);
        if (hello_.pkg_go_min && ((hello_.features >> proto::feature::pkgGo) & 1))
            w.u32(t::pkgGoMin, hello_.pkg_go_min);
        if (!hello_.pkg_armed.empty())
            w.str(t::pkgArmed, hello_.pkg_armed);
        if (!hello_.pkg_prompt.empty())
            w.str(t::pkgPrompt, hello_.pkg_prompt);
        if (!hello_.pkg_went.version.empty()) {
            namespace pw = proto::tag::PkgWent;
            LinkWriter r;
            r.str(pw::version, hello_.pkg_went.version)
                .u32(pw::seq, hello_.pkg_went.seq)
                .u8(pw::why, hello_.pkg_went.why);
            w.rec(t::pkgWent, r);
        }
    }
    if (hello_.playlists_off)
        w.flag(t::playlistsOff, true);
    if (hello_.book_max)
        w.u32(t::bookMax, hello_.book_max);
    if (!hello_.image_left.empty())
        w.str(t::imageLeft, hello_.image_left);
    if (hello_.features2 && c.body.has("features2"))
        w.u64(t::features2, hello_.features2);
    send(c.type, proto::flagReply, c.seq, w.data(), now);
    open_ = true;
    gate_at_ = now;
    if (handler_ && fd_ >= 0)
        handler_->command(c, now);
}

void LinkSession::dispatch(LinkCommand& c, int64_t now)
{
    if (c.want())
        opens_.push_back({c.type, c.seq, 0, now});
    if (gated(c)) {
        if (c.want())
            fail(c, proto::err::refused, "refused", now);
        return;
    }
    const proto::Msg* m = link_msg(c.type);
    if (!from_app(m) || !has(c.type)) {
        if (c.want())
            fail(c, proto::err::unknown, "unknown", now);
        return;
    }
    if (c.type == proto::msg::HELLO) {
        fail(c, proto::err::refused, "refused", now);
        return;
    }
    if (c.want() && c.body.unknown_enum()) {
        fail(c, proto::err::badValue, "bad value", now);
        return;
    }
    if (c.type == proto::msg::PING) {
        reply(c, LinkWriter(), now);
        return;
    }
    if (!image(c, now))
        return;
    if (handler_)
        handler_->command(c, now);
    if (fd_ < 0 || !c.want())
        return;
    for (Open& o : opens_)
        if (o.seq == c.seq && o.type == c.type) {
            if (!c.deferred)
                fail(c, proto::err::unknown, "unknown", now);
            else if (slow_reply(c.type))
                o.deadline = now + proto::svcReplyMs;
            else if (c.type == proto::msg::LIB_DELETE)
                o.deadline = now + proto::libDeleteMs;
            else if (c.type == proto::msg::ART_GET && web_)
                o.deadline = now + proto::svcReplyMs;
            else
                o.deadline = now + (c.type == proto::msg::IMG_END ? proto::imgEndReplyMs : proto::requestTimeoutMs);
            return;
        }
}

bool LinkSession::image(LinkCommand& c, int64_t now)
{
    switch (c.type) {
    case proto::msg::IMG_BEGIN:
        if (img_.active)
            abort_push(proto::val::ABORT_CODE::superseded, now);
        img_ = Image{};
        img_.name = c.body.str("name");
        img_.total = (uint32_t)c.body.u("total");
        img_.seq = c.seq;
        return fd_ >= 0;
    case proto::msg::IMG_DATA: {
        if (!img_.active)
            return false;
        const LinkField* d = c.body.get("data");
        if (c.body.has("offset") && c.body.u("offset") == 0)
            img_.next = 0;
        if (!c.body.has("offset") || c.body.u("offset") != img_.next || !d) {
            abort_push(proto::val::ABORT_CODE::offsetMismatch, now);
            return false;
        }
        if (d->s.size() > img_.total - img_.next) {
            abort_push(proto::val::ABORT_CODE::badValue, now);
            return false;
        }
        img_.next += (uint32_t)d->s.size();
        return true;
    }
    case proto::msg::IMG_END:
        if (!img_.active) {
            if (c.want())
                fail(c, proto::err::refused, "refused", now);
            return false;
        }
        img_.active = false;
        return true;
    default:
        return true;
    }
}

void LinkSession::abort_push(uint8_t code, int64_t now)
{
    namespace t = proto::tag::IMG_ABORT;
    LinkWriter w;
    w.str(t::name, img_.name).u32(t::offset, img_.next).u8(t::code, code);
    img_.active = false;
    img_.aborted = true;
    send(proto::msg::IMG_ABORT, 0, next_seq(), w.data(), now);
}

void LinkSession::abort_image(uint8_t code, int64_t now)
{
    if (open() && img_.active)
        abort_push(code, now);
}

void LinkSession::send(uint8_t type, uint8_t flags, uint16_t seq, const std::vector<uint8_t>& body, int64_t now,
                       size_t stamp)
{
    if (fd_ < 0)
        return;
    if (out_.empty())
        last_tx_ = now;
    out_.push_back(
        {type, (flags & (proto::flagReply | proto::flagError)) != 0, link_frame(type, flags, seq, body), 0, stamp});
    queued_ += out_.back().bytes.size();
    if (queued_ > kLinkQueueBytes)
        write(now);
    if (queued_ > kLinkQueueBytes)
        close("overflow");
}

bool LinkSession::push(uint8_t type, const LinkWriter& body, int64_t now)
{
    if (!open() || web_pending() || !has(type) || body.size() > (size_t)proto::maxPayload)
        return false;
    if (type == proto::msg::STATE || type == proto::msg::SETTINGS || type == proto::msg::LIVE ||
        type == proto::msg::SVC_STATE) {
        for (auto it = out_.begin(); it != out_.end();) {
            if (it->type == type && !it->reply && it->sent == 0 && !it->keep) {
                queued_ -= it->bytes.size();
                it = out_.erase(it);
            } else {
                ++it;
            }
        }
    }
    bool carry = false;
    if (type == proto::msg::SETTINGS)
        for (size_t i = 0; i < out_.size();) {
            size_t j = i + 1;
            while (j < out_.size() && (out_[j].type == proto::msg::LIVE || out_[j].type == proto::msg::SVC_STATE))
                j++;
            const Out& o = out_[i];
            if (o.type == proto::msg::SETTINGS && o.keep && !o.reply && o.sent == 0 &&
                (j == out_.size() || (out_[j].type == proto::msg::SETTINGS && !out_[j].reply))) {
                carry = carry || j == out_.size();
                queued_ -= o.bytes.size();
                out_.erase(out_.begin() + (long)i);
            } else {
                i++;
            }
        }
    send(type, 0, next_seq(), body.data(), now);
    if (carry && !out_.empty())
        out_.back().keep = true;
    return fd_ >= 0;
}

void LinkSession::keep_last(uint8_t type)
{
    for (auto it = out_.rbegin(); it != out_.rend(); ++it)
        if (it->type == type && !it->reply) {
            it->keep = true;
            return;
        }
}

void LinkSession::started(const LinkCommand& c, int64_t now)
{
    for (Open& o : opens_)
        if (o.seq == c.seq && o.type == c.type && o.deadline > 0)
            o.deadline = std::min(o.deadline, now + proto::requestTimeoutMs);
}

bool LinkSession::answer(const LinkCommand& c, uint8_t flags, const std::vector<uint8_t>& body, int64_t now)
{
    if (answered_)
        answered_(c, (flags & proto::flagError) != 0, body);
    if (!c.want() || fd_ < 0 || closing_)
        return false;
    auto it =
        std::find_if(opens_.begin(), opens_.end(), [&](const Open& o) { return o.seq == c.seq && o.type == c.type; });
    if (it == opens_.end())
        return false;
    opens_.erase(it);
    if (body.size() > (size_t)proto::maxPayload) {
        send(c.type, proto::flagReply | proto::flagError, c.seq, error_body(proto::err::tooBig, "too big", {}), now);
        return false;
    }
    if (c.type == proto::msg::IMG_BEGIN && !(flags & proto::flagError) && c.seq == img_.seq) {
        LinkBody b;
        if (link_decode("IMG_BEGIN.reply", body.data(), body.size(), b.fields) == LinkFault::None) {
            img_.next = (uint32_t)b.u("offset");
            img_.active = img_.next < img_.total;
        }
    }
    send(c.type, flags, c.seq, body, now);
    return fd_ >= 0;
}

bool LinkSession::owes(const LinkCommand& c) const
{
    return std::any_of(opens_.begin(), opens_.end(), [&](const Open& o) { return o.seq == c.seq && o.type == c.type; });
}

bool LinkSession::reply(const LinkCommand& c, const LinkWriter& body, int64_t now)
{
    return answer(c, proto::flagReply, body.data(), now);
}

bool LinkSession::fail(const LinkCommand& c, uint8_t code, const std::string& text, int64_t now,
                       const std::vector<std::string>& refused, const char* detail, bool copy,
                       const std::string& held)
{
    return answer(c, proto::flagReply | proto::flagError, error_body(code, text, refused, detail, copy, held), now);
}

bool LinkSession::again(const LinkCommand& c, bool error, const std::vector<uint8_t>& body, int64_t now)
{
    return answer(c, (uint8_t)(proto::flagReply | (error ? proto::flagError : 0)), body, now);
}

void LinkSession::bye(uint8_t reason, int64_t now)
{
    if (fd_ < 0 || closing_)
        return;
    namespace t = proto::tag::BYE;
    LinkWriter w;
    w.u8(t::reason, reason);
    if (reason == proto::val::BYE_REASON::version)
        w.u16(t::major, (uint16_t)proto::major).u16(t::minor, (uint16_t)proto::minor);
    opens_.clear();
    end_ask(LinkAnswer::Closed, 0);
    end_reads();
    send(proto::msg::BYE, 0, next_seq(), w.data(), now);
    closing_ = true;
    closing_at_ = now;
}

}
