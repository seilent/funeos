#include "ipc.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

#include "../audio/src/decoder.h"
#include "../audio/src/eq.h"
#include "../board/board.h"
#include "manifest.h"

namespace fd {

namespace sp = svcproto;

static_assert(sp::headerBytes == proto::headerBytes && sp::tlvHeaderBytes == proto::tlvHeaderBytes,
              "svc frames use the link header");
static_assert(sp::flagReply == proto::flagReply && sp::flagError == proto::flagError &&
                  sp::flagWant == proto::flagWant && sp::flagReserved == proto::flagReserved,
              "svc frames use the link flags");
static_assert(sp::maxPayload + sp::headerBytes == sp::dataMax, "data packet bound");
static_assert(sp::controlMax <= sp::dataMax && sp::dataMax <= 65535, "packets fit the u16 length");
static_assert(sp::dataMarkBytes == 2 * sp::tlvHeaderBytes + 4 + 8, "a segment mark is a u32 and a u64 TLV");
static_assert(sp::artMaxBytes == (int64_t)board::kMem.art_source, "art cap is the art source cap");

const LinkTable kSvcTable = {sp::kTags, sp::kTagCount, sp::kEnums, sp::kEnumCount,
                             sp::kMsgs, sp::kMsgCount, sp::msg::HELLO, (uint64_t)sp::magic};

namespace {

constexpr int kStoreLastPerSec = 4;

uint32_t le16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

bool sent_by(const proto::Msg* m, bool helper)
{
    std::string_view d = m->dir;
    return d == "both" || d == (helper ? "helper" : "funeos");
}

SvcFault values(uint8_t type, const LinkBody& b)
{
    switch (type) {
    case sp::msg::OPENED: {
        uint32_t rate = (uint32_t)b.u("rate");
        if (b.has("rate") && !svc_rate_ok(rate))
            return SvcFault::Value;
        if (b.has("lengthSamples") && (!b.has("rate") || !svc_samples_ok(b.u("lengthSamples"), rate)))
            return SvcFault::Value;
        uint64_t delay = b.u("delay");
        if (delay && (b.u("format") != sp::val::FORMAT::adts || !svc_rate_ok(rate) ||
                      delay > (uint64_t)fa::kTimedSlackMs * rate / 1000 || delay >= b.u("lengthSamples")))
            return SvcFault::Value;
        return SvcFault::None;
    }
    case sp::msg::TRACKS:
        for (const LinkField* t : b.all("track"))
            for (const LinkField& f : t->rec) {
                if (f.def && !strcmp(f.def->field, "rate") && !svc_rate_ok((uint32_t)f.u))
                    return SvcFault::Value;
                if (f.def && (!strcmp(f.def->field, "trackGain") || !strcmp(f.def->field, "albumGain")) &&
                    (f.i < -sp::maxTrackGain || f.i > sp::maxTrackGain))
                    return SvcFault::Value;
            }
        return SvcFault::None;
    case sp::msg::ART_DATA: {
        const LinkField* d = b.get("data");
        uint64_t end = b.u("offset") + (d ? d->s.size() : 0);
        return end > b.u("total") ? SvcFault::Value : SvcFault::None;
    }
    default:
        return SvcFault::None;
    }
}

}

const char* svc_fault_name(SvcFault f)
{
    switch (f) {
    case SvcFault::None:
        return "none";
    case SvcFault::Short:
        return "short";
    case SvcFault::Oversize:
        return "oversize";
    case SvcFault::Length:
        return "length";
    case SvcFault::ReservedFlags:
        return "reservedFlags";
    case SvcFault::Socket:
        return "socket";
    case SvcFault::Direction:
        return "direction";
    case SvcFault::Codec:
        return "codec";
    case SvcFault::Magic:
        return "magic";
    case SvcFault::Major:
        return "major";
    case SvcFault::Cap:
        return "cap";
    case SvcFault::Text:
        return "text";
    case SvcFault::Value:
        return "value";
    case SvcFault::Rights:
        return "rights";
    case SvcFault::Rate:
        return "rate";
    case SvcFault::Unasked:
        return "unasked";
    case SvcFault::Minor:
        return "minor";
    }
    return "?";
}

bool svc_stream_msg(uint8_t type) { return (type >= sp::msg::OPEN && type <= sp::msg::CLOSE) || type == sp::msg::ROLE; }

bool svc_data_msg(uint8_t type) { return svc_stream_msg(type) || type == sp::msg::ART_DATA; }

bool svc_file_msg(uint8_t type) { return type >= sp::msg::FILE_OPEN && type <= sp::msg::FILE_STAT; }

bool svc_store_msg(uint8_t type) { return type >= sp::msg::STORE_PUT && type <= sp::msg::STORE_CLEAR; }

bool svc_text_ok(std::string_view s)
{
    static const uint32_t kMin[] = {0, 0x80, 0x800, 0x10000};
    const unsigned char* p = (const unsigned char*)s.data();
    const unsigned char* e = p + s.size();
    while (p < e) {
        uint32_t c = *p++;
        int n = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;
        if (n < 0 || e - p < n)
            return false;
        if (n)
            c &= 0x3fu >> n;
        for (int k = 0; k < n; k++) {
            if ((*p & 0xc0) != 0x80)
                return false;
            c = c << 6 | (*p++ & 0x3f);
        }
        if (c < kMin[n] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
            return false;
        if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c == 0x200b || c == 0x200e || c == 0x200f ||
            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069) || c == 0xfeff || c == 0x061c || c == 0x2028 ||
            c == 0x2029 || (c >= 0x2060 && c <= 0x2064) || (c >= 0xfff9 && c <= 0xfffb) || (c >= 0xe0000 && c <= 0xe007f))
            return false;
    }
    return true;
}

bool svc_rate_ok(uint32_t rate)
{
    for (uint32_t r : fa::kEqRateList)
        if (r == rate)
            return true;
    return false;
}

bool svc_samples_ok(uint64_t samples, uint32_t rate)
{
    return svc_rate_ok(rate) && samples <= (uint64_t)rate * (uint64_t)sp::maxTrackS;
}

SvcFault svc_caps(const std::vector<LinkField>& fields)
{
    uint16_t seen[sp::kTagCount] = {};
    int unknown = 0;
    for (const LinkField& f : fields) {
        const proto::Tag* t = f.def;
        if (!t) {
            if (++unknown > sp::unknownMax)
                return SvcFault::Cap;
            continue;
        }
        if (t < sp::kTags || t >= sp::kTags + sp::kTagCount)
            return SvcFault::Codec;
        if (t->list && t->count && ++seen[t - sp::kTags] > t->count)
            return SvcFault::Cap;
        switch (t->kind) {
        case proto::Kind::Str:
            if (t->cap && f.s.size() > t->cap)
                return SvcFault::Cap;
            if (!svc_text_ok(f.s))
                return SvcFault::Text;
            break;
        case proto::Kind::Bytes:
            if (t->cap && f.s.size() > t->cap)
                return SvcFault::Cap;
            break;
        case proto::Kind::U8:
        case proto::Kind::U16:
        case proto::Kind::U32:
        case proto::Kind::U64:
            if (t->cap && f.u > t->cap)
                return SvcFault::Cap;
            break;
        case proto::Kind::Rec: {
            SvcFault r = svc_caps(f.rec);
            if (r != SvcFault::None)
                return r;
            break;
        }
        default:
            break;
        }
    }
    return SvcFault::None;
}

SvcFault svc_parse(SvcSocket sock, bool from_helper, const uint8_t* p, size_t n, SvcMessage& out)
{
    out.known = true;
    out.body.fields.clear();
    if (n > (size_t)(sock == SvcSocket::Data ? sp::dataMax : sp::controlMax))
        return SvcFault::Oversize;
    if (n < (size_t)sp::headerBytes)
        return SvcFault::Short;
    LinkFrame& f = out.frame;
    f.len = (uint16_t)le16(p);
    f.type = p[2];
    f.flags = p[3];
    f.seq = (uint16_t)le16(p + 4);
    if (f.len != n - (size_t)sp::headerBytes)
        return SvcFault::Length;
    if (f.flags & sp::flagReserved)
        return SvcFault::ReservedFlags;
    f.body.assign(p + sp::headerBytes, p + n);
    const proto::Msg* m = link_msg(kSvcTable, f.type);
    if (!m) {
        out.known = false;
        return SvcFault::None;
    }
    if (svc_data_msg(f.type) != (sock == SvcSocket::Data))
        return SvcFault::Socket;
    bool reply = f.flags & (sp::flagReply | sp::flagError);
    if (reply ? !sent_by(m, !from_helper) || std::string_view(m->mode) != "req" : !sent_by(m, from_helper))
        return SvcFault::Direction;
    LinkFault lf = link_decode_frame(kSvcTable, f, out.body);
    if (lf == LinkFault::BadMagic)
        return SvcFault::Magic;
    if (lf != LinkFault::None)
        return SvcFault::Codec;
    SvcFault c = svc_caps(out.body.fields);
    if (c != SvcFault::None)
        return c;
    if (from_helper && out.body.unknown_enum())
        return SvcFault::Value;
    return reply ? SvcFault::None : values(f.type, out.body);
}

std::vector<uint8_t> svc_packet(uint8_t type, uint8_t flags, uint16_t seq, const LinkWriter& body)
{
    return link_frame(type, flags, seq, body.data());
}

SvcFault svc_hello_check(const LinkBody& b, const SvcManifest& m, SvcHelloInfo& out)
{
    if (b.u("major", ~0ull) != (uint64_t)sp::major)
        return SvcFault::Major;
    if (!b.has("id") || !b.has("version") || !b.has("minor"))
        return SvcFault::Value;
    if (!svc_id_ok(b.str("id")) || b.str("id") != m.id || b.u("version") != m.version)
        return SvcFault::Value;
    if (b.u("minor") < m.minor)
        return SvcFault::Minor;
    out.id = b.str("id");
    out.version = (uint32_t)b.u("version");
    out.minor = (uint8_t)b.u("minor");
    out.features = b.u("features");
    return SvcFault::None;
}

std::vector<uint8_t> svc_formats()
{
    std::vector<uint8_t> out;
    for (const proto::EnumValue& e : sp::kEnums)
        if (!strcmp(e.kind, "FORMAT"))
            out.push_back((uint8_t)e.value);
    return out;
}

uint64_t svc_features()
{
    return uint64_t(1) << sp::feature::changed | uint64_t(1) << sp::feature::storeClear |
           uint64_t(1) << sp::feature::heldKeys | uint64_t(1) << sp::feature::loginRedirect |
           uint64_t(1) << sp::feature::role | uint64_t(1) << sp::feature::marks |
           uint64_t(1) << sp::feature::favoriteKeys | uint64_t(1) << sp::feature::updateWait;
}

LinkWriter svc_hello_reply(const std::string& image, uint32_t image_seq, uint8_t board, uint64_t features,
                           bool last_fault)
{
    namespace t = sp::tag::HELLO_reply;
    LinkWriter w;
    w.u32(t::magic, (uint32_t)sp::magic)
        .u8(t::major, (uint8_t)sp::major)
        .u8(t::minor, (uint8_t)sp::minor)
        .u64(t::features, features)
        .str(t::image, image)
        .u32(t::imageSeq, image_seq)
        .u8(t::board, board);
    for (uint8_t f : svc_formats())
        w.u8(t::format, f);
    if (last_fault)
        w.flag(t::lastFault, true);
    return w;
}

bool SvcRates::over(std::deque<int64_t>& seen, int per_sec, int64_t now_ms)
{
    while (!seen.empty() && now_ms - seen.front() >= 1000)
        seen.pop_front();
    if ((int)seen.size() >= per_sec)
        return true;
    seen.push_back(now_ms);
    return false;
}

SvcRates::Verdict SvcRates::strike(int64_t now_ms)
{
    while (!strikes_.empty() && now_ms - strikes_.front() >= sp::capWindowMs)
        strikes_.pop_front();
    strikes_.push_back(now_ms);
    return (int)strikes_.size() >= sp::capStrikes ? Stop : Drop;
}

bool SvcRates::store_last(int64_t now_ms) { return !over(store_, kStoreLastPerSec, now_ms); }

SvcRates::Verdict SvcRates::check(uint8_t type, int64_t now_ms)
{
    bool hit = false;
    switch (type) {
    case sp::msg::NOTICE:
        hit = noticed_ && now_ms - notice_at_ < sp::noticeGapMs;
        if (!hit) {
            noticed_ = true;
            notice_at_ = now_ms;
        }
        break;
    case sp::msg::NET_HOLD:
        hit = over(hold_, (int)sp::netHoldPerSec, now_ms);
        break;
    case sp::msg::STATUS:
        hit = over(status_, (int)sp::statusPerSec, now_ms);
        break;
    case sp::msg::LOGIN_STATE:
        hit = over(login_, (int)sp::loginStatePerSec, now_ms);
        break;
    case sp::msg::REFRESH:
        hit = over(refresh_, (int)sp::refreshPerSec, now_ms);
        break;
    case sp::msg::FRAME:
        hit = over(frame_, (int)sp::framePerSec, now_ms);
        break;
    default:
        break;
    }
    return hit ? strike(now_ms) : Pass;
}

SvcChannel::SvcChannel(int fd, SvcSocket kind, SvcShared& shared) : fd_(fd), kind_(kind), shared_(shared)
{
    buf_.resize((size_t)(kind == SvcSocket::Data ? sp::dataMax : sp::controlMax) + 1);
}

SvcChannel::~SvcChannel()
{
    for (Out& o : out_) {
        explicit_bzero(o.bytes.data(), o.bytes.size());
        if (o.fd >= 0)
            ::close(o.fd);
    }
    explicit_bzero(buf_.data(), buf_.size());
    if (fd_ >= 0)
        ::close(fd_);
}

bool SvcChannel::enqueue(std::vector<uint8_t> packet, int pass_fd)
{
    size_t cap = (size_t)(kind_ == SvcSocket::Data ? sp::dataMax : sp::controlMax);
    std::lock_guard<std::mutex> l(mu_);
    if (broken_ || packet.size() < (size_t)sp::headerBytes || packet.size() > cap ||
        queued_ + packet.size() > (size_t)sp::queueBytes) {
        if (pass_fd >= 0)
            ::close(pass_fd);
        return false;
    }
    if ((packet[3] & sp::flagReply) && svc_file_msg(packet[2]) && (int)le16(packet.data() + 4) == file_seq_)
        file_seq_ = -1;
    if ((packet[3] & sp::flagReply) && svc_store_msg(packet[2]) && (int)le16(packet.data() + 4) == store_seq_)
        store_seq_ = -1;
    if (packet[2] == sp::msg::ART_GET && !(packet[3] & (sp::flagReply | sp::flagError)))
        shared_.art_asks++;
    queued_ += packet.size();
    out_.push_back(Out{std::move(packet), pass_fd});
    return true;
}

bool SvcChannel::flush()
{
    std::deque<Out> work;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (broken_)
            return false;
        work.swap(out_);
    }
    size_t sent = 0;
    bool bad = false;
    while (!work.empty()) {
        Out& o = work.front();
        iovec io{o.bytes.data(), o.bytes.size()};
        msghdr m{};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))];
        if (o.fd >= 0) {
            memset(ctl, 0, sizeof ctl);
            m.msg_control = ctl;
            m.msg_controllen = sizeof ctl;
            cmsghdr* c = CMSG_FIRSTHDR(&m);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(c), &o.fd, sizeof(int));
        }
        ssize_t r = sendmsg(fd_, &m, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            bad = errno != EAGAIN && errno != EWOULDBLOCK;
            break;
        }
        if (o.fd >= 0)
            ::close(o.fd);
        sent += o.bytes.size();
        explicit_bzero(o.bytes.data(), o.bytes.size());
        work.pop_front();
    }
    std::lock_guard<std::mutex> l(mu_);
    queued_ -= sent;
    while (!work.empty()) {
        out_.push_front(std::move(work.back()));
        work.pop_back();
    }
    if (bad) {
        broken_ = true;
        for (Out& o : out_) {
            explicit_bzero(o.bytes.data(), o.bytes.size());
            if (o.fd >= 0)
                ::close(o.fd);
        }
        out_.clear();
        queued_ = 0;
    }
    return !bad;
}

bool SvcChannel::want_write() const
{
    std::lock_guard<std::mutex> l(mu_);
    return !out_.empty();
}

size_t SvcChannel::queued() const
{
    std::lock_guard<std::mutex> l(mu_);
    return queued_;
}

SvcRead SvcChannel::read(int64_t now_ms, SvcBudget& budget, std::vector<SvcMessage>& out)
{
    SvcRead r;
    auto fault = [&](SvcFault f) {
        r.why = f;
        if (++faults_ >= sp::faultStop)
            r.stop = true;
    };
    while (!r.stop && budget.packets > 0 && budget.bytes > 0) {
        iovec io{buf_.data(), buf_.size()};
        msghdr m{};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        ssize_t n = recvmsg(fd_, &m, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            r.hup = errno != EAGAIN && errno != EWOULDBLOCK;
            break;
        }
        if (n == 0) {
            r.hup = true;
            break;
        }
        r.packets++;
        r.bytes += (size_t)n;
        budget.packets--;
        budget.bytes -= std::min(budget.bytes, (size_t)n);
        if (m.msg_flags & MSG_CTRUNC) {
            fault(SvcFault::Rights);
            continue;
        }
        SvcMessage msg;
        SvcFault f = (m.msg_flags & MSG_TRUNC) ? SvcFault::Oversize
                                               : svc_parse(kind_, true, buf_.data(), (size_t)n, msg);
        bool canvas =
            (size_t)n >= (size_t)sp::headerBytes && buf_[2] >= sp::msg::BUFFER && buf_[2] <= sp::msg::RESUME;
        explicit_bzero(buf_.data(), std::min(buf_.size(), (size_t)n));
        if (f != SvcFault::None) {
            fault(f);
            r.stop = r.stop || canvas;
            continue;
        }
        if (!msg.known)
            continue;
        if (msg.frame.type == sp::msg::ART_DATA || msg.frame.type == sp::msg::ART_GET) {
            int asks = shared_.art_asks.load();
            while (asks > 0 && !shared_.art_asks.compare_exchange_weak(asks, asks - 1))
                ;
            if (asks <= 0) {
                fault(SvcFault::Unasked);
                continue;
            }
        }
        SvcRates::Verdict v = rates_.check(msg.frame.type, now_ms);
        bool request = !(msg.frame.flags & (sp::flagReply | sp::flagError));
        if (v == SvcRates::Pass && request && svc_file_msg(msg.frame.type)) {
            std::lock_guard<std::mutex> l(mu_);
            if (file_seq_ >= 0)
                v = rates_.strike(now_ms);
            else
                file_seq_ = msg.frame.seq;
        }
        if (v == SvcRates::Pass && request && svc_store_msg(msg.frame.type)) {
            std::lock_guard<std::mutex> l(mu_);
            if (store_seq_ >= 0) {
                v = SvcRates::Stop;
            } else {
                bool last = msg.frame.type == sp::msg::STORE_PUT && msg.body.u("last");
                if (last || msg.frame.type == sp::msg::STORE_CLEAR)
                    msg.busy = !rates_.store_last(now_ms);
                store_seq_ = msg.frame.seq;
            }
        }
        if (v == SvcRates::Stop) {
            r.stop = true;
            r.why = SvcFault::Rate;
            break;
        }
        if (v == SvcRates::Drop && msg.frame.type != sp::msg::FRAME)
            continue;
        msg.busy = msg.busy || v == SvcRates::Drop;
        out.push_back(std::move(msg));
    }
    return r;
}

bool svc_art_ref_ok(const std::string& ref)
{
    for (char c : ref)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ':' || c == '-'))
            return false;
    return true;
}

bool svc_track_key(const std::string& path, std::string& id, uint64_t& key)
{
    size_t c = path.find(':');
    if (c == std::string::npos || path.size() != c + 17 || !svc_id_ok(path.substr(0, c)))
        return false;
    uint64_t k = 0;
    for (size_t i = c + 1; i < path.size(); i++) {
        char ch = path[i];
        int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
        if (v < 0)
            return false;
        k = k << 4 | (uint64_t)v;
    }
    id = path.substr(0, c);
    key = k;
    return true;
}

bool svc_page_parse(const LinkBody& b, bool search, const std::string& node, uint32_t offset, uint16_t count,
                    SvcPageReply& out)
{
    std::vector<const LinkField*> rows = b.all("row");
    out.offset = offset;
    out.rows.clear();
    uint64_t total = b.u("total");
    if (b.str("node") != (search ? std::string("search") : node) || b.u("offset") != offset || rows.size() > count ||
        total > kSvcPageTotalMax || total < (uint64_t)offset + rows.size())
        return false;
    out.total = (uint32_t)total;
    for (const LinkField* f : rows) {
        LinkBody r;
        r.fields = f->rec;
        uint64_t kind = r.u("kind", 255);
        if (kind > sp::val::ROW_KIND::info || !r.has("title"))
            return false;
        SvcRow v;
        v.kind = (SvcRowKind)kind;
        v.key = r.u("key");
        v.title = r.str("title");
        v.subtitle = r.str("subtitle");
        v.art = r.str("art");
        v.node = r.str("node");
        v.flags = (uint32_t)r.u("flags");
        v.artist = r.str("artist");
        v.artist_art = r.str("artistArt");
        if (!svc_art_ref_ok(v.art) || !svc_art_ref_ok(v.artist_art))
            return false;
        out.rows.push_back(std::move(v));
    }
    return true;
}

bool svc_login_parse(const LinkBody& b, const SvcManifest& m, int64_t now, SvcLogin& out)
{
    namespace st = sp::val::LOGIN_STATUS;
    uint64_t s = b.u("status", 255);
    out = SvcLogin();
    if (s == st::pending && b.u("kind", 255) == sp::val::LOGIN_KIND::pkce) {
        std::string url = b.str("authorizeUrl");
        if (!m.can(sp::val::CAP::loginPkce) || url.empty() || !svc_login_url_ok(m, url))
            return false;
        out.status = SvcLoginStatus::Pending;
        out.phone = true;
        out.authorize = url;
        out.expires_at = now + (int64_t)kSvcPhoneLoginS * 1000;
        return true;
    }
    if (s == st::pending) {
        std::string uri = b.str("uri"), code = b.str("userCode");
        if (b.u("kind", 255) != sp::val::LOGIN_KIND::deviceCode || uri.empty() || code.empty() ||
            !svc_login_url_ok(m, uri))
            return false;
        out.status = SvcLoginStatus::Pending;
        out.uri = uri;
        out.code = code;
        out.expires_at = now + (int64_t)std::min<uint64_t>(b.u("expiresS"), kSvcLoginMaxS) * 1000;
        return true;
    }
    if (s == st::done)
        out.status = SvcLoginStatus::Done;
    else if (s == st::signedOut)
        out.status = SvcLoginStatus::SignedOut;
    else if (s == st::cancelled)
        out.status = SvcLoginStatus::Cancelled;
    else if (s == st::failed)
        out.status = SvcLoginStatus::Failed;
    else
        return false;
    if (s == st::failed || s == st::signedOut)
        out.reason = b.str("reason");
    return true;
}

}
