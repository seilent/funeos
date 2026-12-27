#include <algorithm>
#include <cstring>
#include <strings.h>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/art.h"
#include "../lib/hex.h"
#include "../sys/fwid.h"
#include "../sys/fwlist.h"
#include "../sys/update.h"
#include "../ui/app.h"
#include "../web/cardfs.h"
#include "server.h"

namespace fd {

namespace {

constexpr bool kStage = board::staged_image(board::kUpdateKind);

bool hex32(const std::string& s)
{
    return s.size() == 32 && std::all_of(s.begin(), s.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

uint8_t err_of(UpdCode c, bool named)
{
    switch (c) {
    case UpdCode::Ok:
        return 0;
    case UpdCode::BadValue:
    case UpdCode::Other:
    case UpdCode::Kept:
        return proto::err::badValue;
    case UpdCode::Offset:
        return named ? proto::err::badValue : proto::err::busy;
    case UpdCode::NoSpace:
        return proto::err::noSpace;
    case UpdCode::ReadOnly:
        return proto::err::readOnly;
    case UpdCode::WriteError:
        return named ? proto::err::readOnly : proto::err::busy;
    case UpdCode::Busy:
        return proto::err::busy;
    case UpdCode::Md5:
        return proto::err::crc;
    case UpdCode::Signature:
    case UpdCode::Older:
        return proto::err::badSignature;
    case UpdCode::Exists:
        return proto::err::exists;
    }
    return proto::err::unknown;
}

uint8_t abort_of(UpdCode c)
{
    namespace a = proto::val::ABORT_CODE;
    switch (c) {
    case UpdCode::Offset:
        return a::offsetMismatch;
    case UpdCode::BadValue:
        return a::badValue;
    case UpdCode::NoSpace:
        return a::noSpace;
    case UpdCode::Busy:
        return a::busy;
    default:
        return a::writeError;
    }
}

std::string sig_reason(const std::string& bytes, const std::string& board, uint64_t size, sig::FwStatement& st)
{
    if (bytes.empty())
        return "unsigned";
    if (!sig::parse_fw((const uint8_t*)bytes.data(), bytes.size(), st))
        return "signature";
    sig::FwCheck c = sig::check_fw(st, board.c_str(), size);
    return c == sig::FwCheck::Ok ? "" : sig::fw_reason(c);
}

std::string text_of(UpdCode c, uint8_t code)
{
    if (c == UpdCode::Other)
        return std::string("remove ") + board::kUpdateOther;
    if (c == UpdCode::Kept)
        return "card firmware kept on this player";
    if (c == UpdCode::Md5)
        return "md5";
    if (c == UpdCode::Signature)
        return "signature";
    if (c == UpdCode::Older)
        return "older";
    if (c == UpdCode::WriteError && code == proto::err::readOnly)
        return kLinkWriteError;
    return link_err_text(code);
}

bool book_name_ok(const std::string& name)
{
    constexpr size_t kExt = 5;
    if constexpr (!board::kReader)
        return false;
    else
        return name.size() > kExt && name.size() <= (size_t)proto::bookNameMaxBytes &&
               !strcasecmp(name.c_str() + name.size() - kExt, ".epub") && name[0] != '.' && name[0] != ' ' &&
               !strchr(". ", name[name.size() - kExt - 1]) && web_name_ok(name, true);
}

std::string battery_why()
{
    return "battery under " + std::to_string(update_battery_min()) + "%, plug it in first";
}

}

bool LinkServer::pushing(bool pkg, const std::string& except) const
{
    uint8_t kind = pkg ? kLinkLatchPkg : kLinkLatchUpd;
    if (!except.empty())
        return std::any_of(latch_.begin(), latch_.end(),
                           [&](const auto& l) { return l.first != except && (l.second.kinds & kind); });
    return std::any_of(peers_.begin(), peers_.end(), [&](const std::unique_ptr<Peer>& o) {
        if (!(pkg ? o->pkg : o->upd) || o->s->closed())
            return false;
        auto l = latch_.find(o->device);
        return l != latch_.end() && (l->second.kinds & kind);
    });
}

void LinkServer::upd_abort(Peer& p, bool pkg, uint32_t offset, uint8_t code, int64_t now)
{
    LinkWriter w;
    w.u32(pkg ? proto::tag::PKG_ABORT::offset : proto::tag::UPD_ABORT::offset, offset)
        .u8(pkg ? proto::tag::PKG_ABORT::code : proto::tag::UPD_ABORT::code, code);
    p.s->push(pkg ? proto::msg::PKG_ABORT : proto::msg::UPD_ABORT, w, now);
    (pkg ? p.pkg : p.upd) = false;
    if (!pkg)
        p.upd_go = false;
    unlatch(p.device, pkg ? kLinkLatchPkg : kLinkLatchUpd);
}

void LinkServer::upd_data(Peer& p, LinkCommand& c, bool pkg, int64_t now)
{
    const LinkField* d = c.body.get("data");
    size_t chunk = (size_t)(pkg ? proto::pkgChunk : proto::updChunk);
    if (p.refused || !art_ || !(pkg ? p.pkg : p.upd) || !d || d->s.empty() || d->s.size() > chunk)
        return;
    latch(p, pkg ? kLinkLatchPkg : kLinkLatchUpd, now);
    uint32_t offset = (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX);
    if ((pkg || !kStage) && card_cause()) {
        card_state(p, now);
        log_info("funeos: companion %s aborted, %s\n", pkg ? "package" : "update", kCardUnavailable);
        upd_abort(p, pkg, offset, card_abort(p), now);
        if (!pkg)
            want_refused(p.gen, card_err(p));
        return;
    }
    UpdJob j;
    j.id = ++req_;
    j.kind = UpdJob::Data;
    j.offset = offset;
    j.bytes.assign(d->s.begin(), d->s.end());
    j.pkg = pkg;
    art_->update(std::move(j));
}

void LinkServer::upd_abort_all(const UpdDone& d, int64_t now)
{
    for (auto& p : peers_)
        if ((d.pkg ? p->pkg : p->upd) && !p->s->closed()) {
            bool card = d.code == UpdCode::Busy && (d.pkg || !kStage) && card_cause();
            if (card)
                card_state(*p, now);
            log_info("funeos: companion %s aborted at %u, code %d\n", d.pkg ? "package" : "update", d.offset,
                     (int)d.code);
            upd_abort(*p, d.pkg, d.offset, card ? card_abort(*p) : abort_of(d.code), now);
            if (!d.pkg)
                want_refused(p->gen, card ? card_err(*p) : err_of(d.code, true));
            tick(*p, now);
        }
}

void LinkServer::update(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type == m::UPD_ABORT)
        return;
    if (c.type == m::UPD_DATA)
        return upd_data(p, c, false, now);
    UpdJob j;
    j.id = ++req_;
    uint8_t code = 0;
    std::string why;
    if (p.refused)
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if (!kStage && card_cause()) {
        p.upd = p.upd_go = false;
        if (c.type == m::UPD_BEGIN)
            unlatch(p.device, kLinkLatchUpd);
        fail_card(p, c, now);
        want_refused(p.gen, card_err(p));
        return;
    }
    if (c.type == m::UPD_BEGIN && !code && in_flight(p, m::UPD_BEGIN)) {
        log_info("funeos: companion UPD_BEGIN seq %u, busy, one in flight\n", c.seq);
        p.s->fail(c, proto::err::busy, link_err_text(proto::err::busy), now);
        want_refused(p.gen, proto::err::busy);
        return;
    }
    if (c.type == m::UPD_BEGIN && !code) {
        const LinkField* sf = c.body.get("sig");
        if (sf)
            j.sig.assign(sf->s.begin(), sf->s.end());
        sig::FwStatement st;
        bool other = in_flight(p, m::PKG_BEGIN);
        if (!other) {
            p.pkg = false;
            unlatch(p.device, kLinkLatchPkg);
        }
        auto l = latch_.find(p.device);
        bool open = l != latch_.end() && (l->second.kinds & kLinkLatchUpd);
        if (other || art_->update_held() || pushing(true) || pushing(false, p.device) ||
            (!open && app_.link_go_pending()))
            code = proto::err::busy;
        else if (c.body.str("board") != hello_.board || !c.body.has("size") || c.body.u("size") == 0 ||
                 c.body.u("size") > UINT32_MAX || !hex32(c.body.str("md5")))
            code = proto::err::badValue;
        else if (!(why = sig_reason(j.sig, hello_.board, c.body.u("size"), st)).empty())
            code = proto::err::badSignature;
        else if (!app_.link_battery_ok()) {
            code = proto::err::refused;
            why = battery_why();
        }
        j.kind = UpdJob::Begin;
        j.size = (uint32_t)c.body.u("size");
        j.md5 = c.body.str("md5");
        if (!code && want_.gen && p.gen == want_.gen && now - want_.at < kLinkWantMs && st.version == want_.version &&
            st.seq == want_.seq) {
            uint8_t h[sig::kShaLen];
            sig::sha256(j.sig.data(), j.sig.size(), h);
            j.go = hex_str(h, sizeof h) == want_.hash;
        }
    } else if (c.type == m::UPD_END && !code) {
        if (art_->update_held())
            code = proto::err::busy;
        else if (!p.upd || !hex32(c.body.str("md5")))
            code = proto::err::badValue;
        j.kind = UpdJob::End;
        j.md5 = c.body.str("md5");
        j.go = p.upd_go;
    }
    if (code && why.empty())
        why = text_of(UpdCode::Ok, code);
    log_info("funeos: companion %s seq %u, %s\n", c.type == m::UPD_BEGIN ? "UPD_BEGIN" : "UPD_END", c.seq,
             code ? why.c_str() : j.go ? "queued, asked" : "queued");
    if (code) {
        if (c.type == m::UPD_BEGIN) {
            p.upd = p.upd_go = false;
            unlatch(p.device, kLinkLatchUpd);
        }
        p.s->fail(c, code, why, now);
        want_refused(p.gen, code);
        return;
    }
    p.upd = c.type == m::UPD_BEGIN;
    p.upd_go = p.upd && j.go;
    if (p.upd)
        latch(p, kLinkLatchUpd, now);
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.device = p.device;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->update(std::move(j));
}

#ifdef FD_IMAGE_NOTICE
namespace {

std::string notice_problem(const FwNotice& n, uint32_t floor)
{
    std::string why = sig::changes_problem(n.notes.data(), n.notes.size(), n.st.version);
    if (!why.empty())
        return why;
    std::vector<FwChange> cs = fw_changes(n.notes);
    uint32_t last = 0;
    for (const FwChange& c : cs) {
        uint32_t q = sig::fwseq(c.version);
        if (!q || q <= floor || (last ? q >= last : q != n.st.seq))
            return "bad version " + c.version;
        last = q;
    }
    if (n.player.size() >= sig::kChangeVersions)
        return "too many player versions";
    for (size_t i = 0; i < n.player.size(); i++) {
        const std::string& v = n.player[i];
        auto end = n.player.begin() + (ptrdiff_t)i;
        if (v == n.st.version || std::find(n.player.begin(), end, v) != end ||
            std::none_of(cs.begin(), cs.end(), [&](const FwChange& c) { return c.version == v; }))
            return "bad player version";
    }
    return "";
}

}

void LinkServer::image_notice(Peer& p, LinkCommand& c, int64_t now)
{
    UpdJob j;
    j.kind = UpdJob::Notice;
    FwNotice& n = j.notice;
    uint8_t code = 0;
    std::string why;
    std::optional<bool> due;
    if (p.refused) {
        code = proto::err::refused;
    } else if (in_flight(p, c.type) || !art_ || art_->update_held()) {
        code = proto::err::busy;
    } else {
        std::string s = c.body.str("sig");
        sig::parse_fw((const uint8_t*)s.data(), s.size(), n.st);
        if (!(why = sig_reason(s, hello_.board, n.st.size, n.st)).empty()) {
            code = proto::err::badSignature;
        } else {
            uint8_t h[sig::kShaLen];
            sig::sha256(s.data(), s.size(), h);
            n.statement = hex_str(h, sizeof h);
            n.notes = c.body.str("notes");
            for (const LinkField* f : c.body.all("player"))
                n.player.push_back(f->s);
            uint32_t floor = App::notice_floor();
            if (!(why = notice_problem(n, n.st.seq > floor ? floor : 0)).empty())
                code = proto::err::badValue;
            else
                due = app_.notice_due(n);
        }
    }
    if (code && why.empty())
        why = text_of(UpdCode::Ok, code);
    log_info("funeos: companion UPD_NOTICE seq %u, %s\n", c.seq,
             code ? why.c_str() : !due ? "queued" : *due ? "due" : "not due");
    if (code) {
        if (code == proto::err::badSignature || code == proto::err::badValue)
            log_event("funeos: image notice refused: %s\n", why.c_str());
        p.s->fail(c, code, why, now);
        return;
    }
    if (due) {
        LinkWriter w;
        w.flag(proto::tag::UPD_NOTICE_reply::due, *due);
        p.s->reply(c, w, now);
        return;
    }
    j.id = ++req_;
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.device = p.device;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->update(std::move(j));
}

void LinkServer::notice_done(UpdDone& d, int64_t now)
{
    bool due = d.code == UpdCode::Ok && app_.notice_ready(std::move(d.notice));
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    log_info("funeos: companion UPD_NOTICE reply %d%s\n", (int)d.code, due ? ", due" : "");
    if (d.code != UpdCode::Ok) {
        uint8_t code = err_of(d.code, p->s->app_minor() >= kLinkErrMinor);
        if (code == proto::err::badSignature || code == proto::err::badValue)
            log_event("funeos: image notice refused: %s\n", text_of(d.code, code).c_str());
        p->s->fail(q.c, code, text_of(d.code, code), now);
    } else {
        LinkWriter w;
        w.flag(proto::tag::UPD_NOTICE_reply::due, due);
        p->s->reply(q.c, w, now);
    }
    tick(*p, now);
}
#endif

void LinkServer::update_done(UpdDone& d, int64_t now)
{
#ifdef FD_IMAGE_NOTICE
    if (d.kind == UpdJob::Notice)
        return notice_done(d, now);
#endif
    if (d.kind == UpdJob::Data)
        return upd_abort_all(d, now);
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (d.kind == UpdJob::End && d.code == UpdCode::Ok) {
        bool go = d.go && want_.gen && it != pending_.end() && it->gen == want_.gen && d.version == want_.version &&
                  d.seq == want_.seq && d.statement == want_.hash;
        if (go)
            want_clear();
        app_.link_update_ready(now, false, d.name, "", d.version, d.seq, go);
    }
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    bool card = d.code == UpdCode::Busy && !kStage && card_cause();
    bool kept = d.code == UpdCode::Busy && d.copy && !card;
    bool ended = (d.code != UpdCode::Ok && !kept) || d.kind == UpdJob::End;
    if (ended)
        unlatch(q.device, kLinkLatchUpd);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (ended)
        p->upd = p->upd_go = false;
    if (d.kind == UpdJob::Begin)
        p->copy_wait = kept;
    log_info("funeos: companion %s reply %d, offset %u%s\n", d.kind == UpdJob::Begin ? "UPD_BEGIN" : "UPD_END",
             (int)d.code, d.offset, kept ? ", copy" : "");
    if (card) {
        fail_card(*p, q.c, now);
        want_refused(q.gen, card_err(*p));
    } else if (kept) {
        p->s->fail(q.c, proto::err::busy, "preparing", now, {}, nullptr, p->s->app_minor() >= kLinkCopyMinor);
    } else if (d.code != UpdCode::Ok) {
        uint8_t code = err_of(d.code, p->s->app_minor() >= kLinkErrMinor);
        p->s->fail(q.c, code, d.word.empty() ? text_of(d.code, code) : d.word, now);
        want_refused(q.gen, code, d.code == UpdCode::Other);
    } else {
        LinkWriter w;
        if (d.kind == UpdJob::Begin)
            w.u32(proto::tag::UPD_BEGIN_reply::offset, d.offset);
        p->s->reply(q.c, w, now);
    }
    tick(*p, now);
}

bool LinkServer::upd_want(const std::string& version, uint32_t seq, const std::string& hash, int64_t now)
{
    want_clear();
    if (hash.size() != 2 * sig::kShaLen || hash.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    namespace t = proto::tag::UPD_WANT;
    LinkWriter w;
    w.str(t::version, version).u32(t::seq, seq).str(t::hash, hash);
    for (auto it = peers_.rbegin(); it != peers_.rend() && !ask_gen_; ++it) {
        Peer& p = **it;
        if (p.cls != LinkClass::bt || !ask_on(p, proto::msg::UPD_WANT, w, version, now))
            continue;
        want_.gen = p.gen;
        want_.seq = seq;
        want_.at = now;
        want_.version = version;
        want_.hash = hash;
        return true;
    }
    return false;
}

void LinkServer::want_answer(const LinkAnswer& a)
{
    if (want_.gen && a.kind != LinkAnswer::Reply)
        want_end(a);
}

void LinkServer::want_fail(const Peer& p, const LinkCommand& c)
{
    if (!want_.gen || p.gen != want_.gen || c.body.str("version") != want_.version || c.body.u("seq") != want_.seq)
        return;
    LinkAnswer a;
    a.type = proto::msg::UPD_WANT;
    a.kind = LinkAnswer::Error;
    a.code = (uint8_t)std::min<uint64_t>(c.body.u("code"), UINT8_MAX);
    want_end(a);
}

void LinkServer::want_end(const LinkAnswer& a)
{
    std::string version = want_.version;
    want_clear();
    app_.link_want_end(a, version);
}

void LinkServer::want_refused(uint32_t gen, uint8_t code, bool other)
{
    if (!want_.gen || gen != want_.gen)
        return;
    LinkAnswer a;
    a.type = proto::msg::UPD_WANT;
    a.kind = LinkAnswer::Error;
    a.code = code;
    a.other = other;
    want_end(a);
}

void LinkServer::want_clear()
{
    if (Peer* p = want_.gen ? peer(want_.gen) : nullptr)
        p->upd_go = false;
    want_ = Want{};
}

void LinkServer::pkg_cmd(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (c.type == m::PKG_DATA)
        return upd_data(p, c, true, now);
    UpdJob j;
    j.id = ++req_;
    j.pkg = true;
    if (!p.s->app_bit(proto::feature::playerPkg)) {
        p.s->fail(c, proto::err::unknown, "unknown", now);
        return;
    }
    uint8_t code = 0;
    if (p.refused)
        code = proto::err::refused;
    else if (!art_)
        code = proto::err::busy;
    else if (card_cause()) {
        p.pkg = false;
        if (c.type == m::PKG_BEGIN)
            unlatch(p.device, kLinkLatchPkg);
        fail_card(p, c, now);
        return;
    }
    const char* name = c.type == m::PKG_BEGIN ? "PKG_BEGIN" : "PKG_END";
    if (!code && (in_flight(p, m::PKG_BEGIN) || in_flight(p, m::PKG_END))) {
        log_info("funeos: companion %s seq %u, busy, one in flight\n", name, c.seq);
        p.s->fail(c, proto::err::busy, link_err_text(proto::err::busy), now);
        return;
    }
    if (const LinkField* hf = c.body.get("sha"))
        j.sha.assign(hf->s.begin(), hf->s.end());
    const LinkField* sf = c.body.get("sig");
    std::string why, held;
    if (!code && art_->update_held())
        code = proto::err::busy;
    else if (!code && j.sha.size() != sig::kShaLen)
        code = proto::err::badValue;
    else if (c.type == m::PKG_BEGIN && !code) {
        bool other = in_flight(p, m::UPD_BEGIN);
        if (!other) {
            p.upd = p.upd_go = false;
            unlatch(p.device, kLinkLatchUpd);
        }
        auto l = latch_.find(p.device);
        bool open = l != latch_.end() && (l->second.kinds & kLinkLatchPkg);
        if (other || pushing(false) || pushing(true, p.device))
            code = proto::err::busy;
        else if (!open && app_.link_go_pending()) {
            code = proto::err::busy;
            held = app_.link_pkg_armed();
        } else if (c.body.str("board") != hello_.board || !c.body.has("size") || c.body.u("size") == 0 ||
                   c.body.u("size") > UINT32_MAX)
            code = proto::err::badValue;
        else if (!sf || sf->s.size() > sig::kPlStatementMax) {
            code = proto::err::badSignature;
            why = fw_pl_why("signature", "");
        } else {
            j.sig.assign(sf->s.begin(), sf->s.end());
        }
    } else if (!code && !p.pkg) {
        code = proto::err::badValue;
    }
    j.kind = c.type == m::PKG_BEGIN ? UpdJob::Begin : UpdJob::End;
    j.size = (uint32_t)std::min<uint64_t>(c.body.u("size"), UINT32_MAX);
    j.build = hello_.image_build;
    j.go = c.body.u("go") != 0;
    j.copy_ok = !j.go || p.s->app_minor() >= kLinkCopyMinor;
    FwRefused r;
    bool ref = !code && app_.link_pkg_refused(r);
    bool fix = j.go && ref && fw_fixable(r.word);
    if (!code)
        j.min_seq = app_.link_pkg_min_seq(!fix && (app_.link_minor() || j.go));
    if (!code && c.type == m::PKG_BEGIN && (app_.link_minor() || j.go)) {
        j.minor = true;
        if (ref && !fix) {
            j.refused_seq = r.seq;
            j.refused = r.word;
        }
    }
    if (code && why.empty())
        why = link_err_text(code);
    log_info("funeos: companion %s seq %u, %s\n", name, c.seq, code ? why.c_str() : "queued");
    if (code) {
        if (c.type == m::PKG_BEGIN) {
            p.pkg = false;
            unlatch(p.device, kLinkLatchPkg);
        }
        p.s->fail(c, code, why, now, {}, nullptr, false, held);
        return;
    }
    p.pkg = c.type == m::PKG_BEGIN;
    if (p.pkg)
        latch(p, kLinkLatchPkg, now);
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.device = p.device;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->update(std::move(j));
}

void LinkServer::pkg_done(UpdDone& d, int64_t now)
{
    if (d.kind == UpdJob::Data)
        return upd_abort_all(d, now);
    if (d.kind == UpdJob::End && d.code == UpdCode::Ok)
        app_.link_update_ready(now, true, d.name, d.sha, d.version, d.seq, d.go);
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    bool card = d.code == UpdCode::Busy && card_cause();
    bool kept = d.code == UpdCode::Busy && d.copy && !card;
    bool ended = (d.code != UpdCode::Ok && !kept) || d.kind == UpdJob::End;
    if (ended)
        unlatch(q.device, kLinkLatchPkg);
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (ended)
        p->pkg = false;
    if (d.kind == UpdJob::Begin)
        p->copy_wait = kept;
    log_info("funeos: companion %s reply %d %s, offset %u%s\n", d.kind == UpdJob::Begin ? "PKG_BEGIN" : "PKG_END",
             (int)d.code, d.word.c_str(), d.offset, kept ? ", copy" : "");
    if (card) {
        fail_card(*p, q.c, now);
    } else if (kept) {
        p->s->fail(q.c, proto::err::busy, "preparing", now, {}, nullptr, p->s->app_minor() >= kLinkCopyMinor);
    } else if (d.code != UpdCode::Ok) {
        uint8_t code = err_of(d.code, true);
        std::string why = text_of(d.code, code);
        if (!d.word.empty())
            why = fw_pl_why(d.word, "for fune " + d.pin_version);
        else if (d.code == UpdCode::Md5)
            why = link_err_text(code);
        p->s->fail(q.c, code, why, now);
    } else {
        LinkWriter w;
        if (d.kind == UpdJob::Begin)
            w.u32(proto::tag::PKG_BEGIN_reply::offset, d.offset);
        p->s->reply(q.c, w, now);
    }
    tick(*p, now);
}

bool LinkServer::book_pushing(const std::string& except) const
{
    return std::any_of(latch_.begin(), latch_.end(),
                       [&](const auto& l) { return l.first != except && (l.second.kinds & kLinkLatchBook); });
}

void LinkServer::book_abort(Peer& p, uint32_t offset, uint8_t code, int64_t now)
{
    LinkWriter w;
    w.u32(proto::tag::BOOK_ABORT::offset, offset).u8(proto::tag::BOOK_ABORT::code, code);
    p.s->push(proto::msg::BOOK_ABORT, w, now);
    p.book = false;
    unlatch(p.device, kLinkLatchBook);
}

void LinkServer::book_data(Peer& p, LinkCommand& c, int64_t now)
{
    const LinkField* d = c.body.get("data");
    if (p.refused || !art_ || !p.book || !d || d->s.empty() || d->s.size() > (size_t)proto::bookChunk)
        return;
    latch(p, kLinkLatchBook, now);
    UpdJob j;
    j.id = ++req_;
    j.kind = UpdJob::Data;
    j.offset = (uint32_t)std::min<uint64_t>(c.body.u("offset"), UINT32_MAX);
    if (!p.book_area && card_cause()) {
        card_state(p, now);
        log_info("funeos: companion book aborted, %s\n", kCardUnavailable);
        book_abort(p, j.offset, card_abort(p), now);
        return;
    }
    j.bytes.assign(d->s.begin(), d->s.end());
    j.book = true;
    j.area = p.book_area;
    art_->update(std::move(j));
}

void LinkServer::book_cmd(Peer& p, LinkCommand& c, int64_t now)
{
    namespace m = proto::msg;
    if (!board::kReader || p.cls == LinkClass::web || p.s->app_minor() < kLinkBookMinor) {
        if (c.want())
            p.s->fail(c, proto::err::unknown, "unknown", now);
        return;
    }
    if (c.type == m::BOOK_DATA)
        return book_data(p, c, now);
    bool begin = c.type == m::BOOK_BEGIN;
    const char* name = begin ? "BOOK_BEGIN" : "BOOK_END";
    if (!p.refused && art_ && (in_flight(p, m::BOOK_BEGIN) || in_flight(p, m::BOOK_END))) {
        log_info("funeos: companion %s seq %u, busy, one in flight\n", name, c.seq);
        p.s->fail(c, proto::err::busy, link_err_text(proto::err::busy), now);
        return;
    }
    UpdJob j;
    j.id = ++req_;
    j.kind = begin ? UpdJob::Begin : UpdJob::End;
    j.book = true;
    j.name = c.body.str("name");
    j.sha = c.body.str("sha");
    uint64_t size = c.body.u("size");
    uint8_t code = 0;
    std::string why;
    j.area = begin ? book_area_ && app_.link_card_none() : p.book_area;
    if (p.refused) {
        code = proto::err::refused;
    } else if (!art_) {
        code = proto::err::busy;
    } else if (!j.area && card_cause()) {
        p.book = false;
        if (begin)
            unlatch(p.device, kLinkLatchBook);
        fail_card(p, c, now);
        return;
    } else if (art_->update_held()) {
        code = proto::err::busy;
    } else if (!app_.link_books()) {
        code = proto::err::off;
    } else if ((!begin || size) && j.sha.size() != sig::kShaLen) {
        code = proto::err::badValue;
    } else if (!begin) {
        code = p.book ? 0 : proto::err::badValue;
    } else if (in_flight(p, m::UPD_BEGIN) || in_flight(p, m::PKG_BEGIN) || pushing(false) || pushing(true) ||
               book_pushing(p.device)) {
        code = proto::err::busy;
    } else if (!c.body.has("size")) {
        code = proto::err::badValue;
    } else if (size > (uint64_t)proto::bookMaxBytes) {
        code = proto::err::tooBig;
        why = "too large";
    } else if (size && !book_name_ok(j.name)) {
        code = proto::err::badValue;
        why = "name";
    }
    if (code && why.empty())
        why = link_err_text(code);
    log_info("funeos: companion %s seq %u, %s\n", name, c.seq, code ? why.c_str() : "queued");
    if (code) {
        p.book = false;
        unlatch(p.device, kLinkLatchBook);
        p.s->fail(c, code, why, now);
        return;
    }
    j.size = (uint32_t)size;
    j.reserve = begin && j.area ? book_area_() : 0;
    p.book = begin && size;
    p.book_area = j.area;
    if (p.book)
        latch(p, kLinkLatchBook, now);
    else if (begin)
        unlatch(p.device, kLinkLatchBook);
    Pending q;
    q.id = j.id;
    q.gen = p.gen;
    q.device = p.device;
    q.c.type = c.type;
    q.c.flags = c.flags;
    q.c.seq = c.seq;
    pending_.push_back(std::move(q));
    c.deferred = true;
    art_->update(std::move(j));
}

void LinkServer::book_done(UpdDone& d, int64_t now)
{
    if (d.kind == UpdJob::Data) {
        for (auto& p : peers_)
            if (p->book && !p->s->closed()) {
                bool card = !d.area && d.code == UpdCode::Busy && card_cause();
                if (card)
                    card_state(*p, now);
                log_info("funeos: companion book aborted at %u, code %d\n", d.offset, (int)d.code);
                book_abort(*p, d.offset, card ? card_abort(*p) : abort_of(d.code), now);
                tick(*p, now);
            }
        return;
    }
    bool end = d.kind == UpdJob::End, stored = end && d.code == UpdCode::Ok;
    if (stored && !d.copy) {
        if (book_rescan_)
            book_rescan_(d.name);
        app_.link_book_added(now);
    }
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& q) { return q.id == d.id; });
    if (it == pending_.end())
        return;
    Pending q = std::move(*it);
    pending_.erase(it);
    bool card = !d.area && d.code == UpdCode::Busy && card_cause();
    bool kept = !end && d.code == UpdCode::Busy && d.copy && !card;
    bool ended = end || (d.code != UpdCode::Ok && !kept);
    if (ended)
        unlatch(q.device, kLinkLatchBook);
    if (stored) {
        book_waits_.push_back({q.device, d.name, d.offset, 0});
        if (book_waits_.size() > kLinkBookWaits)
            book_waits_.pop_front();
    }
    Peer* p = peer(q.gen);
    if (!p)
        return;
    if (ended)
        p->book = false;
    if (!end)
        p->copy_wait = kept;
    log_info("funeos: companion %s reply %d %s, offset %u%s\n", end ? "BOOK_END" : "BOOK_BEGIN", (int)d.code,
             d.word.c_str(), d.offset, kept ? ", copy" : "");
    if (card) {
        fail_card(*p, q.c, now);
    } else if (kept) {
        p->s->fail(q.c, proto::err::busy, "preparing", now, {}, nullptr, true);
    } else if (d.code != UpdCode::Ok) {
        uint8_t code = d.word.empty() ? err_of(d.code, true) : proto::err::refused;
        std::string text = d.code == UpdCode::Md5 ? link_err_text(code) : text_of(d.code, code);
        p->s->fail(q.c, code, d.word.empty() ? text : d.word, now);
    } else {
        LinkWriter w;
        if (end)
            w.str(proto::tag::BOOK_END_reply::path, d.name.substr(d.area ? kAreaPrefixLen : 0))
                .flag(proto::tag::BOOK_END_reply::internal, d.area);
        else
            w.u32(proto::tag::BOOK_BEGIN_reply::offset, d.offset);
        p->s->reply(q.c, w, now);
    }
    tick(*p, now);
}

void LinkServer::book_poll(int64_t now)
{
    namespace t = proto::tag::BOOK_STATE;
    for (size_t i = 0; i < book_waits_.size();) {
        BookWait& b = book_waits_[i];
        auto p = std::find_if(peers_.begin(), peers_.end(), [&](const std::unique_ptr<Peer>& o) {
            return o->device == b.device && o->cls != LinkClass::web && !o->refused && o->hello && o->s->open() &&
                   o->s->app_minor() >= kLinkBookMinor;
        });
        uint32_t shelf = app_.link_shelf();
        std::string why;
        if (p == peers_.end() || shelf == b.tried || !app_.link_book_state(b.path, b.size, why)) {
            b.tried = p == peers_.end() ? b.tried : shelf;
            i++;
            continue;
        }
        LinkWriter w;
        w.str(t::name, b.path.substr(b.path.rfind('/') + 1))
            .u8(t::state, why.empty() ? proto::val::BOOK_RESULT::shelved : proto::val::BOOK_RESULT::refused);
        if (!why.empty())
            w.str(t::text, why);
        (*p)->s->push(proto::msg::BOOK_STATE, w, now);
        log_info("funeos: companion BOOK_STATE %016llx %s, session %u\n", (unsigned long long)hash64(b.path),
                 why.empty() ? "shelved" : why.c_str(), (*p)->gen);
        book_waits_.erase(book_waits_.begin() + (long)i);
    }
}

}
