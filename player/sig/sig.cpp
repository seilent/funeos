#include "sig.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../core/ifaces.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"

namespace fd::sig {

namespace {

#include "keys.inc"

#ifdef FD_SIG_TESTKEY
#define FD_SIG_TRUST "testkey"
#elif defined(FD_SIG_FWTEST)
#define FD_SIG_TRUST "fwtest"
#else
#define FD_SIG_TRUST "release"
#endif

#ifndef FD_SIG_NOMARK
__attribute__((used)) const volatile char kTrustMark[] = "\nfuneos-trust " FD_SIG_TRUST "\n";
#endif

constexpr char kFwMagic[] = "FNFWSIG1";
constexpr char kFwEnd[] = "FNFWEND1";
constexpr char kPlMagic[] = "FNPLSIG1";
constexpr char kPlGlMagic[] = "FNPLSIG2";
constexpr char kPlEnd[] = "FNPLEND1";
constexpr size_t kMagicLen = 8;

struct Table {
    const Key* keys;
    size_t n;
};

Table release_table(Purpose p)
{
    switch (p) {
    case Purpose::Firmware:
    case Purpose::Player:
        return {kFwKeys.data(), kFwKeys.size()};
    case Purpose::Svc:
        return {kSvcKeys.data(), kSvcKeys.size()};
    case Purpose::Feed:
        break;
    }
    return {nullptr, 0};
}

Table test_table(Purpose p)
{
#ifdef FD_SIG_TESTKEY
    switch (p) {
    case Purpose::Firmware:
    case Purpose::Player:
        return {kFwKeysTest.data(), kFwKeysTest.size()};
    case Purpose::Svc:
        return {kSvcKeysTest.data(), kSvcKeysTest.size()};
    case Purpose::Feed:
        break;
    }
#elif defined(FD_SIG_FWTEST)
    if (p == Purpose::Firmware || p == Purpose::Player)
        return {kFwKeysTest.data(), kFwKeysTest.size()};
#else
    (void)p;
#endif
    return {nullptr, 0};
}

const Key* in(Table t, const uint8_t* id)
{
    for (size_t i = 0; i < t.n; i++)
        if (memcmp(t.keys[i].id, id, kIdLen) == 0)
            return &t.keys[i];
    return nullptr;
}

const Key* find(Purpose p, const uint8_t* id)
{
    if (const Key* k = in(release_table(p), id))
        return k;
    return in(test_table(p), id);
}

bool printable(const std::string& s)
{
    for (unsigned char c : s)
        if (c < 0x21 || c > 0x7e)
            return false;
    return true;
}

struct Reader {
    const uint8_t* p;
    size_t n, at = 0;

    bool take(void* dst, size_t len)
    {
        if (len > n - at)
            return false;
        memcpy(dst, p + at, len);
        at += len;
        return true;
    }

    bool text(std::string& dst)
    {
        uint8_t len;
        if (!take(&len, 1) || len > n - at)
            return false;
        dst.assign((const char*)p + at, len);
        at += len;
        return true;
    }

    template <class T>
    bool le(T& v)
    {
        uint8_t b[sizeof(T)];
        if (!take(b, sizeof b))
            return false;
        v = 0;
        for (size_t i = sizeof b; i-- > 0;)
            v = (T)(v << 8 | b[i]);
        return true;
    }
};

}

const char* tag(Purpose p)
{
    switch (p) {
    case Purpose::Firmware:
        return "funeos-fw-v1";
    case Purpose::Svc:
        return "funeos-svc-v1";
    case Purpose::Player:
        return "funeos-player-v1";
    case Purpose::Feed:
        return "funeos-feed-v1";
    }
    return "";
}

bool known(Purpose p, const uint8_t* id) { return find(p, id) != nullptr; }

bool test_key(Purpose p, const uint8_t* id) { return in(release_table(p), id) == nullptr && in(test_table(p), id); }

std::string trust_mark()
{
#ifdef FD_SIG_NOMARK
    std::string s = "\nfuneos-trust ";
    s += FD_SIG_TRUST;
    s += '\n';
#else
    std::string s;
    for (size_t i = 0; i + 1 < sizeof kTrustMark; i++)
        s += kTrustMark[i];
#endif
    return s;
}

Verdict verify(Purpose p, const uint8_t* id, const uint8_t* body, size_t n, const uint8_t* sig)
{
    const Key* k = find(p, id);
    return k ? verify_point(p, k->point, body, n, sig) : Verdict::UnknownKey;
}

Verdict verify_point(Purpose p, const uint8_t* point, const uint8_t* body, size_t n, const uint8_t* sig)
{
    uint8_t hash[kShaLen];
    Sha256 h;
    const char* t = tag(p);
    h.add(t, strlen(t) + 1);
    h.add(body, n);
    h.end(hash);
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
              mbedtls_ecp_point_read_binary(&grp, &q, point, kPointLen) == 0 && mbedtls_ecp_check_pubkey(&grp, &q) == 0 &&
              mbedtls_mpi_read_binary(&r, sig, kSigLen / 2) == 0 &&
              mbedtls_mpi_read_binary(&s, sig + kSigLen / 2, kSigLen / 2) == 0 &&
              mbedtls_ecdsa_verify(&grp, hash, sizeof hash, &q, &r, &s) == 0;
    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    return ok ? Verdict::Ok : Verdict::Bad;
}

uint32_t running_seq() { return FUNEOS_SEQ; }

bool test_image()
{
#ifdef FD_SIG_TESTKEY
    return true;
#else
    return false;
#endif
}

void key_id(const uint8_t* point, uint8_t* id)
{
    uint8_t h[kShaLen];
    sha256(point, kPointLen, h);
    memcpy(id, h, kIdLen);
}

Sha256::Sha256() : ctx_(new mbedtls_sha256_context)
{
    auto* c = (mbedtls_sha256_context*)ctx_;
    mbedtls_sha256_init(c);
    mbedtls_sha256_starts(c, 0);
}

Sha256::~Sha256()
{
    auto* c = (mbedtls_sha256_context*)ctx_;
    mbedtls_sha256_free(c);
    delete c;
}

void Sha256::add(const void* data, size_t n) { mbedtls_sha256_update((mbedtls_sha256_context*)ctx_, (const uint8_t*)data, n); }

void Sha256::end(uint8_t* out) { mbedtls_sha256_finish((mbedtls_sha256_context*)ctx_, out); }

void Sha256::peek(uint8_t* out) const
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_clone(&c, (const mbedtls_sha256_context*)ctx_);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
}

void sha256(const void* data, size_t n, uint8_t* out)
{
    Sha256 h;
    h.add(data, n);
    h.end(out);
}

bool parse_fw(const uint8_t* p, size_t n, FwStatement& st)
{
    st = FwStatement();
    if (n > kFwStatementMax)
        return false;
    Reader r{p, n};
    char magic[kMagicLen];
    if (!r.take(magic, kMagicLen) || memcmp(magic, kFwMagic, kMagicLen) != 0)
        return false;
    if (!r.take(st.id, kIdLen) || !r.text(st.board) || !r.text(st.version) || !r.le(st.seq) || !r.le(st.size) ||
        !r.take(st.sha, kShaLen))
        return false;
    size_t body = r.at;
    if (!r.take(st.sig, kSigLen) || r.at != n)
        return false;
    if (st.board.empty() || !printable(st.board) || st.version.empty() || st.version.size() > kVersionMax ||
        !printable(st.version))
        return false;
    st.body.assign((const char*)p, body);
    return true;
}

FwCheck check_fw(const FwStatement& st, const char* board, uint64_t size)
{
    if (!known(Purpose::Firmware, st.id))
        return FwCheck::Key;
    if (!fw_board(st.board, board))
        return FwCheck::Board;
    if (st.size != size)
        return FwCheck::Size;
    return FwCheck::Ok;
}

FwCheck check_seq(const FwStatement& st, uint32_t floor) { return st.seq < floor ? FwCheck::Older : FwCheck::Ok; }

bool parse_svc(const uint8_t* p, size_t n, SvcStatement& st, size_t& used)
{
    st = SvcStatement();
    used = 0;
    Reader r{p, n};
    char magic[kMagicLen];
    uint8_t count = 0;
    if (!r.take(magic, kMagicLen) || memcmp(magic, kSvcStatementMagic, kMagicLen) != 0)
        return false;
    if (!r.take(st.id, kIdLen) || !r.text(st.app) || !r.take(&count, 1) || count == 0 || count > kSvcBoardsMax)
        return false;
    st.boards.resize(count);
    if (!r.take(st.boards.data(), count) || !r.le(st.version) || !r.take(&st.major, 1) || !r.take(&st.kind, 1) ||
        !r.le(st.manifest_len) || !r.take(st.manifest_sha, kShaLen) || !r.le(st.icons_len) ||
        !r.take(st.icons_sha, kShaLen) || !r.le(st.payload_len) || !r.take(st.payload_sha, kShaLen))
        return false;
    size_t body = r.at;
    if (!r.take(st.sig, kSigLen))
        return false;
    if (st.app.empty() || st.app.size() > kSvcIdMax)
        return false;
    for (char c : st.app)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
            return false;
    st.body.assign((const char*)p, body);
    used = r.at;
    return true;
}

SvcCheck verify_svc(const SvcStatement& st)
{
    switch (verify(Purpose::Svc, st.id, (const uint8_t*)st.body.data(), st.body.size(), st.sig)) {
    case Verdict::Ok:
        return SvcCheck::Ok;
    case Verdict::UnknownKey:
        return SvcCheck::Key;
    case Verdict::Bad:
        break;
    }
    return SvcCheck::Signature;
}

FwCheck verify_fw(const FwStatement& st)
{
    switch (verify(Purpose::Firmware, st.id, (const uint8_t*)st.body.data(), st.body.size(), st.sig)) {
    case Verdict::Ok:
        return FwCheck::Ok;
    case Verdict::UnknownKey:
        return FwCheck::Key;
    case Verdict::Bad:
        break;
    }
    return FwCheck::Signature;
}

std::string fw_problem(const uint8_t* p, size_t n, const char* board, uint64_t size, const uint8_t* sha,
                       FwStatement& st)
{
    if (!parse_fw(p, n, st))
        return "statement unreadable";
    FwCheck c = check_fw(st, board, size);
    if (c == FwCheck::Ok)
        c = verify_fw(st);
    if (c != FwCheck::Ok)
        return std::string("statement ") + fw_reason(c);
    if (memcmp(st.sha, sha, kShaLen) != 0)
        return "statement for other bytes";
    return "";
}

const char* fw_reason(FwCheck c)
{
    switch (c) {
    case FwCheck::Ok:
        return "signed";
    case FwCheck::Layout:
    case FwCheck::Signature:
        return "signature";
    case FwCheck::Key:
        return "key";
    case FwCheck::Board:
        return "board";
    case FwCheck::Size:
        return "size";
    case FwCheck::Older:
        return "older";
    }
    return "signature";
}

bool parse_pl(const uint8_t* p, size_t n, PlStatement& st)
{
    st = PlStatement();
    if (n > kPlStatementMax)
        return false;
    Reader r{p, n};
    char magic[kMagicLen];
    if (!r.take(magic, kMagicLen))
        return false;
    bool gl = memcmp(magic, kPlGlMagic, kMagicLen) == 0;
    if (!gl && memcmp(magic, kPlMagic, kMagicLen) != 0)
        return false;
    if (!r.take(st.id, kIdLen) || !r.text(st.board) || !r.text(st.version) || !r.le(st.seq) ||
        !r.take(st.pin, kPinLen) || !r.text(st.pin_version) || !r.le(st.size) || !r.take(st.sha, kShaLen) ||
        !r.le(st.notes_size) || !r.take(st.notes_sha, kShaLen))
        return false;
    if (gl && (!r.le(st.helper_size) || !r.take(st.helper_sha, kShaLen) || st.helper_size == 0 ||
               st.helper_size > kPlHelperMax))
        return false;
    size_t body = r.at;
    if (!r.take(st.sig, kSigLen) || r.at != n)
        return false;
    if (st.board.empty() || st.board.size() > kPlBoardMax || !printable(st.board) || st.version.empty() ||
        st.version.size() > kVersionMax || !printable(st.version) || st.pin_version.empty() ||
        st.pin_version.size() > kVersionMax || !printable(st.pin_version) || st.notes_size == 0 ||
        st.notes_size > kPlNotesMax)
        return false;
    st.body.assign((const char*)p, body);
    return true;
}

PlCheck check_pl(const PlStatement& st, const char* board, bool gl, uint64_t size)
{
    if (!known(Purpose::Player, st.id))
        return PlCheck::Key;
    if (st.board != board || (st.helper_size > 0) != gl)
        return PlCheck::Board;
    if (st.size != size)
        return PlCheck::Size;
    return PlCheck::Ok;
}

PlCheck verify_pl(const PlStatement& st)
{
    switch (verify(Purpose::Player, st.id, (const uint8_t*)st.body.data(), st.body.size(), st.sig)) {
    case Verdict::Ok:
        return PlCheck::Ok;
    case Verdict::UnknownKey:
        return PlCheck::Key;
    case Verdict::Bad:
        break;
    }
    return PlCheck::Signature;
}

const char* pl_reason(PlCheck c)
{
    switch (c) {
    case PlCheck::Ok:
        return "signed";
    case PlCheck::Unsigned:
        return "unsigned";
    case PlCheck::File:
        return "file";
    case PlCheck::Firmware:
        return "firmware";
    case PlCheck::Key:
        return "key";
    case PlCheck::Board:
        return "board";
    case PlCheck::Size:
        return "size";
    case PlCheck::Layout:
    case PlCheck::Signature:
        break;
    }
    return "signature";
}

bool version_ok(std::string_view v)
{
    const char* ok = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._+-";
    return !v.empty() && v.size() <= kVersionMax && v[0] != '.' && v[0] != '-' && v.find("..") == v.npos &&
           v.find_first_not_of(ok) == v.npos;
}

uint32_t fwseq(const std::string& v)
{
    std::vector<std::string> p;
    if (v.empty() || v[0] != 'v')
        return 0;
    for (size_t at = 1;;) {
        size_t e = std::min(v.find('.', at), v.size());
        p.push_back(v.substr(at, e - at));
        if (e == v.size())
            break;
        at = e + 1;
    }
    if (p.size() < 3 || p.size() > 4)
        return 0;
    uint64_t n[4] = {};
    for (size_t i = 0; i < p.size(); i++) {
        const std::string& d = p[i];
        if (d.empty() || d.size() > (i ? 3u : 4u) || d.find_first_not_of("0123456789") != std::string::npos ||
            (d.size() > 1 && d[0] == '0') || (i == 3 && d == "0"))
            return 0;
        n[i] = std::stoull(d);
    }
    uint64_t b = n[0] * 1000000 + n[1] * 1000 + n[2];
    uint64_t seq = p.size() == 3                                ? (b <= 4005 ? b : 1000 * b)
                   : b >= 4006 || (b == 4005 && n[3] == 1) ? 1000 * b + n[3]
                                                                : 0;
    return seq <= 0xffffffffull ? (uint32_t)seq : 0;
}

std::string fwver(uint32_t seq)
{
    uint32_t b = seq <= 4005 ? seq : seq / 1000, last = seq <= 4005 ? 0 : seq % 1000;
    std::string v = "v" + std::to_string(b / 1000000) + "." + std::to_string(b / 1000 % 1000) + "." +
                    std::to_string(b % 1000) + (last ? "." + std::to_string(last) : "");
    return seq && fwseq(v) == seq ? v : "";
}

std::string changes_problem(const char* p, size_t n, std::string_view own)
{
    if (n > kPlNotesMax)
        return "over " + std::to_string(kPlNotesMax) + " bytes";
    std::string_view s(p, n), last;
    std::vector<std::string_view> seen;
    size_t at = 0, run = 0;
    for (int line = 1; at < s.size(); line++) {
        std::string at_line = "line " + std::to_string(line);
        size_t e = s.find('\n', at);
        if (e == s.npos)
            return at_line + " has no newline";
        std::string_view l = s.substr(at, e - at);
        at = e + 1;
        size_t sp = l.find(' ');
        std::string_view v = l.substr(0, sp), t = sp == l.npos ? std::string_view() : l.substr(sp + 1);
        if (sp == l.npos || !version_ok(v))
            return at_line + " has no version";
        auto bad = [](char c) { return (unsigned char)c < 0x20 || (unsigned char)c > 0x7e; };
        if (t.empty() || t.size() > kChangeText || t.front() == ' ' || t.back() == ' ' ||
            std::any_of(t.begin(), t.end(), bad))
            return at_line + " text is not 1 to " + std::to_string(kChangeText) + " printable bytes";
        if (line == 1 && !own.empty() && v != own)
            return at_line + " is not " + std::string(own);
        if (v == last) {
            if (++run > kChangeLines)
                return std::string(v) + " has more than " + std::to_string(kChangeLines) + " lines";
            continue;
        }
        if (std::find(seen.begin(), seen.end(), v) != seen.end())
            return std::string(v) + " is in two runs";
        seen.push_back(v);
        if (seen.size() > kChangeVersions)
            return "more than " + std::to_string(kChangeVersions) + " versions";
        last = v;
        run = 1;
    }
    if (!own.empty() && seen.empty())
        return "no line for " + std::string(own);
    return "";
}

std::vector<FloorLine> floor_parse(const std::string& text, std::vector<int>* skipped)
{
    std::vector<FloorLine> out;
    size_t at = 0;
    for (int n = 1; at < text.size(); n++) {
        size_t e = std::min(text.find('\n', at), text.size());
        std::string l = text.substr(at, e - at);
        at = e + 1;
        std::string seq = l.size() > 33 ? l.substr(33) : "";
        uint64_t v = strtoull(seq.c_str(), nullptr, 10);
        if (l.size() > 33 && l[32] == ' ' && l.find_first_not_of("0123456789abcdef") == 32 && seq.size() <= 10 &&
            seq.find_first_not_of("0123456789") == seq.npos && v <= 0xffffffffull)
            out.push_back({l.substr(0, 32), (uint32_t)v});
        else if (skipped)
            skipped->push_back(n);
    }
    return out;
}

std::string floor_text(const std::vector<FloorLine>& lines)
{
    std::string s;
    for (const FloorLine& f : lines)
        s += f.build + " " + std::to_string(f.seq) + "\n";
    return s;
}

uint32_t floor_seq(const std::vector<FloorLine>& lines, const std::string& build)
{
    uint32_t v = 0;
    for (const FloorLine& f : lines)
        if (f.build == build)
            v = std::max(v, f.seq);
    return v;
}

void floor_put(std::vector<FloorLine>& lines, const std::string& build, uint32_t seq)
{
    for (auto it = lines.begin(); it != lines.end();) {
        if (it->build == build) {
            seq = std::max(seq, it->seq);
            it = lines.erase(it);
        } else {
            ++it;
        }
    }
    lines.push_back({build, seq});
    if (lines.size() > kFloorLines)
        lines.erase(lines.begin(), lines.end() - kFloorLines);
}

namespace {

bool build_seq(const std::string& l, std::string& build, uint32_t& seq, std::string& rest)
{
    size_t sp = l.find(' ', 33);
    std::string s = l.size() > 33 && sp != l.npos ? l.substr(33, sp - 33) : "";
    if (s.empty() || s.size() > 10 || l[32] != ' ' || l.find_first_not_of("0123456789abcdef") != 32 ||
        s.find_first_not_of("0123456789") != s.npos || strtoull(s.c_str(), nullptr, 10) > 0xffffffffull)
        return false;
    build = l.substr(0, 32);
    seq = (uint32_t)strtoull(s.c_str(), nullptr, 10);
    rest = l.substr(sp + 1);
    return true;
}

}

std::vector<LeftLine> left_parse(const std::string& text, std::vector<int>* skipped)
{
    std::vector<LeftLine> out;
    size_t at = 0;
    for (int n = 1; at < text.size(); n++) {
        size_t e = std::min(text.find('\n', at), text.size());
        LeftLine l;
        if (build_seq(text.substr(at, e - at), l.build, l.seq, l.version) && version_ok(l.version))
            out.push_back(l);
        else if (skipped)
            skipped->push_back(n);
        at = e + 1;
    }
    return out;
}

std::string left_text(const std::vector<LeftLine>& lines)
{
    std::string s;
    for (const LeftLine& l : lines)
        s += l.build + " " + std::to_string(l.seq) + " " + l.version + "\n";
    return s;
}

void left_put(std::vector<LeftLine>& lines, const LeftLine& l)
{
    LeftLine top = l;
    for (auto it = lines.begin(); it != lines.end();) {
        if (it->build == l.build) {
            if (it->seq > top.seq)
                top = *it;
            it = lines.erase(it);
        } else {
            ++it;
        }
    }
    lines.push_back(top);
    if (lines.size() > kFloorLines)
        lines.erase(lines.begin(), lines.end() - kFloorLines);
}

void left_drop(std::vector<LeftLine>& lines, const std::string& build)
{
    lines.erase(std::remove_if(lines.begin(), lines.end(), [&](const LeftLine& l) { return l.build == build; }),
                lines.end());
}

bool went_parse(const std::string& line, WentLine& w)
{
    WentLine g;
    std::string rest;
    if (!build_seq(line, g.build, g.seq, rest))
        return false;
    size_t sp = rest.find(' ');
    g.version = rest.substr(0, sp);
    g.word = sp == rest.npos ? "" : rest.substr(sp + 1);
    if (!version_ok(g.version) || g.word.empty() ||
        !std::all_of(g.word.begin(), g.word.end(), [](char c) { return c >= 'a' && c <= 'z'; }))
        return false;
    w = g;
    return true;
}

std::string went_text(const WentLine& w)
{
    return w.build + " " + std::to_string(w.seq) + " " + w.version + " " + w.word;
}

bool allow_parse(const std::string& line, PrevLine& p)
{
    PrevLine g;
    if (!build_seq(line, g.build, g.seq, g.sha) || g.sha.size() != 2 * kShaLen ||
        g.sha.find_first_not_of("0123456789abcdef") != g.sha.npos)
        return false;
    p = g;
    return true;
}

std::string allow_text(const PrevLine& p) { return p.build + " " + std::to_string(p.seq) + " " + p.sha; }

bool prev_parse(const std::string& line, PrevLine& p)
{
    size_t a = line.find(' '), b = a == line.npos ? a : line.find(' ', a + 1);
    PrevLine g;
    if (b == line.npos || !allow_parse(line.substr(0, a) + line.substr(b), g))
        return false;
    g.version = line.substr(a + 1, b - a - 1);
    if (!version_ok(g.version))
        return false;
    p = g;
    return true;
}

std::string prev_text(const PrevLine& p)
{
    return p.build + " " + p.version + " " + std::to_string(p.seq) + " " + p.sha;
}

std::string pl_store_version(const std::string& name, const char* board)
{
    std::string head = std::string("funeos-player/") + board + "-player-";
    if (name.size() <= head.size() + 5 || name.compare(0, head.size(), head) != 0 ||
        name.compare(name.size() - 5, 5, ".fnpl"))
        return "";
    std::string v = name.substr(head.size(), name.size() - head.size() - 5);
    return version_ok(v) ? v : "";
}

std::string pl_back_name(const char* board, int n)
{
    return std::string(board) + "-player-back-" + std::to_string(n) + ".fnpl";
}

std::string pl_trailer(const std::string& statement)
{
    std::string t = statement;
    for (int i = 0; i < 4; i++)
        t += (char)((statement.size() >> (8 * i)) & 0xff);
    return t + std::string(kPlEnd, kMagicLen);
}

bool fw_marked(const uint8_t* p, size_t n, std::string& statement)
{
    statement.clear();
    if (n < kFwTrailerTail || memcmp(p + n - kMagicLen, kFwEnd, kMagicLen) != 0)
        return false;
    uint32_t len = 0;
    Reader r{p + n - kFwTrailerTail, 4};
    if (r.le(len) && len <= kFwStatementMax && len <= n - kFwTrailerTail)
        statement.assign((const char*)p + n - kFwTrailerTail - len, len);
    return true;
}

size_t fw_tail(const uint8_t* end, size_t n, std::string& inside)
{
    inside.clear();
    if (n < kFwTrailerTail || memcmp(end + n - kMagicLen, kFwEnd, kMagicLen) != 0)
        return 0;
    uint32_t len = 0;
    Reader r{end + n - kFwTrailerTail, 4};
    if (!r.le(len) || len == 0 || len > kFwStatementMax || len > n - kFwTrailerTail)
        return 0;
    inside.assign((const char*)end + n - kFwTrailerTail - len, len);
    return kFwTrailerTail + len;
}

#ifndef _WIN32

namespace {

FwCheck checked(const FwStatement& st, const char* board, uint64_t size)
{
    FwCheck c = check_fw(st, board, size);
    return c == FwCheck::Ok ? verify_fw(st) : c;
}

bool read_tail(int fd, uint64_t off, uint8_t* dst, size_t n)
{
    while (n > 0) {
        ssize_t r = pread(fd, dst, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        dst += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

ssize_t read_sidecar(const char* path, uint8_t* buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    ssize_t n = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? 0 : -1;
    while (n >= 0 && (size_t)n < cap) {
        ssize_t r = read(fd, buf + n, cap - (size_t)n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            n = r < 0 ? -1 : n;
            break;
        }
        n += r;
    }
    close(fd);
    return n;
}

}

FwCheck fw_read(int fd, uint64_t size, const char* sidecar, const char* board, FwStatement& st, uint64_t& image_size,
                FwForm& form, bool trailer)
{
    st = FwStatement();
    image_size = size;
    form = FwForm::None;
    uint8_t tail[kFwStatementMax + kFwTrailerTail];
    size_t n = (size_t)std::min<uint64_t>(size, sizeof tail);
    if (trailer && n >= kFwTrailerTail) {
        bool got = read_tail(fd, size - n, tail, n);
        if (!got || memcmp(tail + n - kMagicLen, kFwEnd, kMagicLen) == 0) {
            form = FwForm::Damaged;
            uint32_t len = 0;
            Reader r{tail + n - kFwTrailerTail, 4};
            if (!got || !r.le(len) || len > kFwStatementMax || len > n - kFwTrailerTail)
                return FwCheck::Layout;
            FwStatement s;
            uint64_t body = size - kFwTrailerTail - len;
            if (!parse_fw(tail + n - kFwTrailerTail - len, len, s) || s.size != body || body % 2048 != 0)
                return FwCheck::Layout;
            form = FwForm::Trailer;
            st = s;
            image_size = body;
            return checked(st, board, body);
        }
    }
    uint8_t buf[kFwStatementMax + 1];
    ssize_t got = sidecar ? read_sidecar(sidecar, buf, sizeof buf) : -1;
    if (got < 0)
        return FwCheck::Layout;
    form = FwForm::Sidecar;
    if (!parse_fw(buf, (size_t)got, st))
        return FwCheck::Layout;
    return checked(st, board, size);
}

uint64_t fw_body(int fd, uint64_t size, std::string& inside)
{
    uint8_t tail[kFwStatementMax + kFwTrailerTail];
    size_t n = (size_t)std::min<uint64_t>(size, sizeof tail);
    inside.clear();
    return read_tail(fd, size - n, tail, n) ? size - fw_tail(tail, n, inside) : size;
}

bool fw_statement(const std::string& image, FwStatement& st)
{
    std::string inside;
    int fd = open(image.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat fs;
    if (fd >= 0 && fstat(fd, &fs) == 0 && S_ISREG(fs.st_mode))
        fw_body(fd, (uint64_t)fs.st_size, inside);
    if (fd >= 0)
        close(fd);
    if (!inside.empty())
        return parse_fw((const uint8_t*)inside.data(), inside.size(), st);
    uint8_t buf[kFwStatementMax + 1];
    ssize_t got = read_sidecar((image + ".sig").c_str(), buf, sizeof buf);
    return got >= 0 && parse_fw(buf, (size_t)got, st);
}

PlCheck pl_read(int fd, uint64_t size, const char* board, bool gl, PlStatement& st, uint64_t& elf_size)
{
    st = PlStatement();
    elf_size = 0;
    uint8_t tail[kPlStatementMax + kFwTrailerTail];
    size_t n = (size_t)std::min<uint64_t>(size, sizeof tail);
    if (n < kFwTrailerTail)
        return PlCheck::Unsigned;
    if (!read_tail(fd, size - n, tail, n))
        return PlCheck::File;
    const uint8_t* end = tail + n - kMagicLen;
    if (memcmp(end, kFwEnd, kMagicLen) == 0)
        return PlCheck::Firmware;
    if (memcmp(end, kPlEnd, kMagicLen) != 0)
        return PlCheck::Unsigned;
    uint32_t len = 0;
    Reader r{tail + n - kFwTrailerTail, 4};
    if (!r.le(len) || len > kPlStatementMax || len > n - kFwTrailerTail ||
        !parse_pl(tail + n - kFwTrailerTail - len, len, st))
        return PlCheck::Layout;
    if (size - kFwTrailerTail - len < st.notes_size + st.helper_size)
        return PlCheck::Size;
    elf_size = size - kFwTrailerTail - len - st.notes_size - st.helper_size;
    PlCheck c = check_pl(st, board, gl, elf_size);
    return c == PlCheck::Ok ? verify_pl(st) : c;
}

int floor_load(const std::string& path, std::vector<FloorLine>& out, std::vector<int>* skipped)
{
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    struct stat st;
    std::string s;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size <= kFloorMax;
    if (ok) {
        s.resize((size_t)st.st_size);
        ok = s.empty() || read_tail(fd, 0, (uint8_t*)&s[0], s.size());
    }
    ::close(fd);
    if (!ok)
        return -1;
    out = floor_parse(s, skipped);
    return 1;
}

bool pl_tail(int fd, uint64_t size)
{
    uint8_t end[kMagicLen];
    return size >= kFwTrailerTail && read_tail(fd, size - kMagicLen, end, kMagicLen) &&
           memcmp(end, kPlEnd, kMagicLen) == 0;
}

#endif

}
