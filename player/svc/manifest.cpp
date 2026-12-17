#include "manifest.h"

#include <algorithm>
#include <cstring>

#include "../net/url.h"
#include "admit.h"
#include "ipc.h"

namespace fd {

namespace sp = svcproto;

namespace {

bool word_ok(std::string_view s, size_t max, bool under)
{
    if (s.empty() || s.size() > max)
        return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (under && c == '_')))
            return false;
    return true;
}

bool host_ok(const std::string& h)
{
    if (h.empty() || h.find('.') == std::string::npos || h.find("..") != std::string::npos)
        return false;
    for (char c : h)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return false;
    if (h.front() == '.' || h.front() == '-' || h.back() == '.' || h.back() == '-')
        return false;
    uint32_t a;
    return !ipv4_parse(h, a);
}

bool https_ok(const std::string& s, Url& u)
{
    return s.compare(0, 8, "https://") == 0 && url_parse(s, u) && u.tls() && u.port == 443 && host_ok(u.host);
}

std::vector<std::string> segments(const std::string& target)
{
    std::string path = target.substr(0, target.find('?'));
    std::vector<std::string> out;
    size_t at = 1;
    while (at <= path.size()) {
        size_t k = path.find('/', at);
        if (k == std::string::npos)
            k = path.size();
        out.push_back(path.substr(at, k - at));
        at = k + 1;
    }
    while (!out.empty() && out.back().empty())
        out.pop_back();
    return out;
}

uint32_t known_caps()
{
    uint32_t m = 0;
    for (const proto::EnumValue& e : sp::kEnums)
        if (!strcmp(e.kind, "CAP"))
            m |= 1u << e.value;
    return m;
}

bool tls_parts(std::string_view s, uint32_t (&v)[3])
{
    size_t at = 0;
    for (int k = 0; k < 3; k++) {
        size_t n = 0;
        v[k] = 0;
        for (; at < s.size() && s[at] >= '0' && s[at] <= '9' && n < 4; at++, n++)
            v[k] = v[k] * 10 + (uint32_t)(s[at] - '0');
        if (!n || (k < 2 && (at >= s.size() || s[at++] != '.')))
            return false;
    }
    return at == s.size();
}

bool tls_under(const std::string& text)
{
    uint32_t have[3], want[3];
    if (!tls_parts(text, have) || !tls_parts(kSvcMbedtlsMin, want))
        return true;
    return std::lexicographical_compare(have, have + 3, want, want + 3);
}

template <class T>
bool unique(const std::vector<T>& v)
{
    for (size_t i = 0; i < v.size(); i++)
        for (size_t k = i + 1; k < v.size(); k++)
            if (v[i] == v[k])
                return false;
    return true;
}

}

const char* svc_manifest_error_name(SvcManifestError e)
{
    switch (e) {
    case SvcManifestError::None:
        return "none";
    case SvcManifestError::Size:
        return "size";
    case SvcManifestError::Codec:
        return "codec";
    case SvcManifestError::Caps:
        return "caps";
    case SvcManifestError::Missing:
        return "missing";
    case SvcManifestError::Id:
        return "id";
    case SvcManifestError::Version:
        return "version";
    case SvcManifestError::Board:
        return "board";
    case SvcManifestError::Host:
        return "host";
    case SvcManifestError::Redirect:
        return "redirect";
    case SvcManifestError::Pivot:
        return "pivot";
    case SvcManifestError::Setting:
        return "setting";
    case SvcManifestError::Secret:
        return "secret";
    case SvcManifestError::ProtoOld:
        return "protoOld";
    case SvcManifestError::ProtoNew:
        return "protoNew";
    case SvcManifestError::BandLow:
        return "bandLow";
    case SvcManifestError::BandHigh:
        return "bandHigh";
    case SvcManifestError::Capability:
        return "capability";
    case SvcManifestError::Kind:
        return "kind";
    case SvcManifestError::Icon:
        return "icon";
    case SvcManifestError::Key:
        return "key";
    case SvcManifestError::Api:
        return "api";
    case SvcManifestError::Tls:
        return "tls";
    case SvcManifestError::Memory:
        return "memory";
    case SvcManifestError::Limit:
        return "limit";
    }
    return "?";
}

bool svc_id_ok(std::string_view id)
{
    static constexpr std::string_view kReserved[] = {"phone"};
    for (std::string_view r : kReserved)
        if (id == r)
            return false;
    return word_ok(id, 12, false);
}

bool svc_setting_key_ok(std::string_view key) { return word_ok(key, 16, false); }

SvcManifestError svc_manifest_parse(const uint8_t* p, size_t n, SvcManifest& out)
{
    using E = SvcManifestError;
    out = SvcManifest();
    if (n > (size_t)sp::manifestMax)
        return E::Size;
    LinkBody b;
    if (link_decode(kSvcTable, "Manifest", p, n, b.fields) != LinkFault::None)
        return E::Codec;
    if (svc_caps(b.fields) != SvcFault::None)
        return E::Caps;
    for (const char* f : {"id", "name", "version", "major", "minor", "memKb", "storeKb", "maxFileMb"})
        if (!b.has(f))
            return E::Missing;
    SvcManifest m;
    m.id = b.str("id");
    if (!svc_id_ok(m.id))
        return E::Id;
    m.name = b.str("name");
    m.version = (uint32_t)b.u("version");
    m.version_text = b.str("versionText");
    if (m.name.empty())
        return E::Missing;
    if (!m.version)
        return E::Version;
    m.major = (uint8_t)b.u("major");
    m.minor = (uint8_t)b.u("minor");
    m.min_image = (uint32_t)b.u("minImage");
    m.max_image = (uint32_t)b.u("maxImage");
    if (m.max_image && m.min_image > m.max_image)
        return E::Version;
    for (const LinkField* f : b.all("board"))
        if (f->known)
            m.boards.push_back((uint8_t)f->u);
    if (m.boards.empty() || !unique(m.boards))
        return E::Board;
    m.mbedtls = b.str("mbedtls");
    m.needs_card = b.u("needsCard");
    m.caps = (uint32_t)b.u("caps");
    if (m.caps & ~known_caps())
        return E::Capability;
    for (const LinkField* f : b.all("loginHost"))
        m.login_hosts.push_back(f->s);
    for (const std::string& h : m.login_hosts)
        if (!host_ok(h))
            return E::Host;
    if (!unique(m.login_hosts) ||
        ((m.can(sp::val::CAP::loginDeviceCode) || m.can(sp::val::CAP::loginPkce)) && m.login_hosts.empty()))
        return E::Host;
    if (b.has("redirectPrefix")) {
        Url u;
        if (!https_ok(b.str("redirectPrefix"), u) || u.target.find('?') != std::string::npos || segments(u.target).empty())
            return E::Redirect;
        m.redirect_prefix = u.text();
    }
    if (m.can(sp::val::CAP::loginPkce) && m.redirect_prefix.empty())
        return E::Redirect;
    for (const LinkField* f : b.all("pivot")) {
        LinkBody r{f->rec};
        SvcPivot v{r.str("node"), r.str("label"), r.u("local") != 0};
        if (v.node.empty() || v.label.empty())
            return E::Pivot;
        m.pivots.push_back(std::move(v));
    }
    for (const LinkField* f : b.all("setting")) {
        LinkBody r{f->rec};
        SvcSetting s;
        s.key = r.str("key");
        s.label = r.str("label");
        for (const LinkField* c : r.all("choice"))
            s.choices.push_back(c->s);
        s.initial = (uint8_t)r.u("initial");
        bool empty = std::any_of(s.choices.begin(), s.choices.end(), [](const std::string& c) { return c.empty(); });
        if (!svc_setting_key_ok(s.key) || s.label.empty() || s.choices.empty() || empty || !unique(s.choices) ||
            (size_t)s.initial >= s.choices.size())
            return E::Setting;
        for (const SvcSetting& o : m.settings)
            if (o.key == s.key)
                return E::Setting;
        m.settings.push_back(std::move(s));
    }
    for (const LinkField* f : b.all("secret")) {
        if (!word_ok(f->s, 32, true))
            return E::Secret;
        m.secrets.push_back(f->s);
    }
    if (!unique(m.secrets))
        return E::Secret;
    uint64_t floor_mb = b.has("cardFloorMb") ? b.u("cardFloorMb") : (uint64_t)sp::cardFloorMbMin;
    if (b.u("memKb") > (uint64_t)sp::memKbMax || b.u("storeKb") > (uint64_t)sp::storeKbMax ||
        b.u("maxFileMb") > (uint64_t)sp::maxFileMbMax || floor_mb < (uint64_t)sp::cardFloorMbMin ||
        b.u("conns") > (uint64_t)sp::connsMax)
        return E::Limit;
    m.mem_kb = (uint32_t)b.u("memKb");
    m.store_kb = (uint32_t)b.u("storeKb");
    m.max_file_mb = (uint32_t)b.u("maxFileMb");
    m.card_floor_mb = (uint32_t)floor_mb;
    m.conns = (uint8_t)b.u("conns");
    m.store_format = (uint32_t)b.u("storeFormat");
    m.dev = b.u("dev");
    if (!m.mem_kb)
        return E::Missing;
    if (const LinkField* k = b.get("kind")) {
        if (!k->known)
            return E::Kind;
        m.kind = (uint8_t)k->u;
    }
    m.api = (uint16_t)b.u("api");
    if (b.has("api") && m.kind != sp::val::KIND::canvas)
        return E::Kind;
    if (m.kind == sp::val::KIND::canvas && m.mem_kb < kSvcLuaHostKb)
        return E::Memory;
    if ((m.kind == sp::val::KIND::canvas) != m.can(sp::val::CAP::canvas))
        return E::Kind;
    for (const LinkField* f : b.all("icon")) {
        LinkBody r{f->rec};
        const LinkField* board = r.get("board");
        if (!board || !r.has("px") || !r.has("bytes") || !r.has("sha"))
            return E::Icon;
        if (!board->known)
            continue;
        SvcIcon i{(uint8_t)board->u, (uint16_t)r.u("px"), (uint32_t)r.u("bytes"), r.str("sha")};
        bool seen = std::any_of(m.icons.begin(), m.icons.end(), [&](const SvcIcon& o) { return o.board == i.board; });
        if (seen || std::find(m.boards.begin(), m.boards.end(), i.board) == m.boards.end() || !i.px || !i.bytes ||
            i.sha.size() != 32)
            return E::Icon;
        m.icons.push_back(std::move(i));
    }
    for (const LinkField* f : b.all("key"))
        if (f->known)
            m.keys.push_back((uint8_t)f->u);
    if (!unique(m.keys))
        return E::Key;
    m.screen_hold = b.u("screenHold");
    m.home = b.u("home");
    out = std::move(m);
    return E::None;
}

bool svc_canvas_barred(uint8_t board) { return board == sp::val::BOARD::a30; }

SvcManifestError svc_manifest_fits(const SvcManifest& m, uint8_t board, uint32_t image_seq, bool dev_image)
{
    using E = SvcManifestError;
    if (m.major != (uint8_t)sp::major)
        return m.major < (uint8_t)sp::major ? E::ProtoOld : E::ProtoNew;
    if (m.minor < kSvcMinorMin)
        return E::ProtoOld;
    if (std::find(m.boards.begin(), m.boards.end(), board) == m.boards.end())
        return E::Board;
    if (m.kind == sp::val::KIND::canvas && svc_canvas_barred(board))
        return E::Board;
    if (!dev_image && m.min_image && image_seq < m.min_image)
        return E::BandLow;
    if (!dev_image && m.max_image && image_seq > m.max_image)
        return E::BandHigh;
    if (m.kind == sp::val::KIND::canvas && (m.api < kSvcApiMin || m.api > kSvcApiMax))
        return E::Api;
    if (!m.mbedtls.empty() && tls_under(m.mbedtls))
        return E::Tls;
    return E::None;
}

const char* svc_fit_word(const SvcManifest& m, SvcManifestError e)
{
    switch (e) {
    case SvcManifestError::BandLow:
    case SvcManifestError::ProtoNew:
        return "firmware update needed";
    case SvcManifestError::BandHigh:
    case SvcManifestError::ProtoOld:
    case SvcManifestError::Tls:
        return "app update needed";
    case SvcManifestError::Api:
        return m.api > kSvcApiMax ? "firmware update needed" : "app update needed";
    default:
        return nullptr;
    }
}

LinkWriter svc_manifest_write(const SvcManifest& m)
{
    namespace t = sp::tag::Manifest;
    LinkWriter w;
    w.str(t::id, m.id).str(t::name, m.name).u32(t::version, m.version);
    if (!m.version_text.empty())
        w.str(t::versionText, m.version_text);
    w.u8(t::major, m.major).u8(t::minor, m.minor);
    if (m.min_image)
        w.u32(t::minImage, m.min_image);
    if (m.max_image)
        w.u32(t::maxImage, m.max_image);
    for (uint8_t b : m.boards)
        w.u8(t::board, b);
    if (!m.mbedtls.empty())
        w.str(t::mbedtls, m.mbedtls);
    if (m.needs_card)
        w.flag(t::needsCard, true);
    if (m.caps)
        w.u32(t::caps, m.caps);
    for (const std::string& h : m.login_hosts)
        w.str(t::loginHost, h);
    if (!m.redirect_prefix.empty())
        w.str(t::redirectPrefix, m.redirect_prefix);
    for (const SvcPivot& p : m.pivots) {
        LinkWriter r;
        r.str(sp::tag::Pivot::node, p.node).str(sp::tag::Pivot::label, p.label);
        if (p.local)
            r.flag(sp::tag::Pivot::local, true);
        w.rec(t::pivot, r);
    }
    for (const SvcSetting& s : m.settings) {
        LinkWriter r;
        r.str(sp::tag::Setting::key, s.key).str(sp::tag::Setting::label, s.label);
        for (const std::string& c : s.choices)
            r.str(sp::tag::Setting::choice, c);
        r.u8(sp::tag::Setting::initial, s.initial);
        w.rec(t::setting, r);
    }
    for (const std::string& s : m.secrets)
        w.str(t::secret, s);
    w.u32(t::memKb, m.mem_kb).u32(t::storeKb, m.store_kb);
    w.u32(t::maxFileMb, m.max_file_mb);
    if (m.card_floor_mb)
        w.u32(t::cardFloorMb, m.card_floor_mb);
    if (m.conns)
        w.u8(t::conns, m.conns);
    if (m.store_format)
        w.u32(t::storeFormat, m.store_format);
    if (m.dev)
        w.flag(t::dev, true);
    if (m.kind)
        w.u8(t::kind, m.kind);
    for (const SvcIcon& i : m.icons) {
        LinkWriter r;
        r.u8(sp::tag::Icon::board, i.board).u16(sp::tag::Icon::px, i.px).u32(sp::tag::Icon::bytes, i.bytes);
        r.bytes(sp::tag::Icon::sha, i.sha.data(), i.sha.size());
        w.rec(t::icon, r);
    }
    if (m.api)
        w.u16(t::api, m.api);
    for (uint8_t k : m.keys)
        w.u8(t::key, k);
    if (m.screen_hold)
        w.flag(t::screenHold, true);
    if (m.home)
        w.flag(t::home, true);
    return w;
}

bool svc_login_url_ok(const SvcManifest& m, const std::string& url)
{
    Url u;
    return https_ok(url, u) && std::find(m.login_hosts.begin(), m.login_hosts.end(), u.host) != m.login_hosts.end();
}

bool svc_redirect_ok(const SvcManifest& m, const std::string& url)
{
    Url p, u;
    if (m.redirect_prefix.empty() || !url_parse(m.redirect_prefix, p) || !https_ok(url, u) || u.host != p.host ||
        u.port != p.port)
        return false;
    std::vector<std::string> want = segments(p.target), got = segments(u.target);
    return got.size() >= want.size() && std::equal(want.begin(), want.end(), got.begin());
}

}
