#include "bundle.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

constexpr uint8_t kPng[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

void put_le(std::string& s, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        s += (char)(v >> (8 * i));
}

uint64_t get_le(const uint8_t* p, int n)
{
    uint64_t v = 0;
    for (int i = n; i-- > 0;)
        v = v << 8 | p[i];
    return v;
}

bool board_known(uint8_t b)
{
    return b == sp::val::BOARD::ap80 || b == sp::val::BOARD::v1 || b == sp::val::BOARD::r1 ||
           b == sp::val::BOARD::a105 || b == sp::val::BOARD::a30;
}

bool boards_ok(const std::vector<uint8_t>& v)
{
    for (size_t i = 0; i < v.size(); i++) {
        if (!board_known(v[i]))
            return false;
        for (size_t j = 0; j < i; j++)
            if (v[j] == v[i])
                return false;
    }
    return !v.empty();
}

bool pread_all(int fd, void* dst, size_t n, uint64_t off)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t*)dst + got, n - got, (off_t)(off + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        got += (size_t)r;
    }
    return true;
}

bool name_ok(const std::string& n)
{
    if (n.empty() || n.size() > kSvcArchiveNameMax || n[0] == '/' || n.back() == '/')
        return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '/' || c == '-'))
            return false;
    size_t at = 0;
    while (at <= n.size()) {
        size_t e = n.find('/', at);
        if (e == std::string::npos)
            e = n.size();
        std::string seg = n.substr(at, e - at);
        if (seg.empty() || seg == "." || seg == "..")
            return false;
        at = e + 1;
    }
    return true;
}

bool payload_len_ok(const sig::SvcStatement& st)
{
    if (st.payload_len == 0)
        return false;
    if (st.kind == sp::val::KIND::pages)
        return st.payload_len <= kSvcBinaryMax;
    return st.kind == sp::val::KIND::canvas && st.payload_len <= kSvcArchiveMax;
}

bool sums_to(const SvcManifest& m, uint32_t len)
{
    uint64_t sum = 0;
    for (const SvcIcon& i : m.icons)
        sum += i.bytes;
    return sum == len;
}

SvcSig lens(const uint8_t* p, size_t n, sig::SvcStatement& st, size_t& used, size_t& hlen)
{
    if (!sig::parse_svc(p, std::min(n, kSvcHeaderMax), st, used))
        return SvcSig::Layout;
    uint64_t h = (uint64_t)used + st.manifest_len;
    if (h > kSvcHeaderMax || st.icons_len > kSvcIconsMax || !payload_len_ok(st))
        return SvcSig::Layout;
    hlen = (size_t)h;
    return SvcSig::Ok;
}

}

const char* svc_sig_name(SvcSig s)
{
    switch (s) {
    case SvcSig::Ok:
        return "signed";
    case SvcSig::Layout:
        return "layout";
    case SvcSig::Signature:
        return "signature";
    case SvcSig::Key:
        return "key";
    case SvcSig::Statement:
        return "statement";
    case SvcSig::Manifest:
        return "manifest";
    case SvcSig::Binary:
        return "binary";
    case SvcSig::Board:
        return "board";
    case SvcSig::Band:
        return "band";
    case SvcSig::Proto:
        return "proto";
    case SvcSig::Floor:
        return "older";
    case SvcSig::Minimum:
        return "older";
    case SvcSig::Transport:
        return "transport";
    case SvcSig::Missing:
        return "missing";
    case SvcSig::File:
        return "file";
    case SvcSig::Elf:
        return "elf";
    case SvcSig::Io:
        return "io";
    case SvcSig::Room:
        return "no room";
    case SvcSig::Icons:
        return "icons";
    case SvcSig::Archive:
        return "archive";
    case SvcSig::Fit:
        return "fit";
    }
    return "signature";
}

std::string svc_statement_write(const sig::SvcStatement& s)
{
    std::string b(kSvcStatementMagic, 8);
    b.append((const char*)s.id, sig::kIdLen);
    b += (char)s.app.size();
    b += s.app;
    b += (char)s.boards.size();
    for (uint8_t x : s.boards)
        b += (char)x;
    put_le(b, s.version, 4);
    b += (char)s.major;
    b += (char)s.kind;
    put_le(b, s.manifest_len, 4);
    b.append((const char*)s.manifest_sha, sig::kShaLen);
    put_le(b, s.icons_len, 4);
    b.append((const char*)s.icons_sha, sig::kShaLen);
    put_le(b, s.payload_len, 4);
    b.append((const char*)s.payload_sha, sig::kShaLen);
    return b;
}

SvcSig svc_header_check(const uint8_t* p, size_t n, SvcHeader& out)
{
    out = SvcHeader();
    if (n > kSvcHeaderMax)
        return SvcSig::Layout;
    sig::SvcStatement st;
    size_t used = 0, hlen = 0;
    SvcSig l = lens(p, n, st, used, hlen);
    if (l != SvcSig::Ok)
        return l;
    if (n != hlen)
        return SvcSig::Layout;
    switch (sig::verify_svc(st)) {
    case sig::SvcCheck::Ok:
        break;
    case sig::SvcCheck::Key:
        return SvcSig::Key;
    case sig::SvcCheck::Layout:
        return SvcSig::Layout;
    case sig::SvcCheck::Signature:
        return SvcSig::Signature;
    }
    if (!svc_id_ok(st.app) || !boards_ok(st.boards) || st.version == 0)
        return SvcSig::Statement;
    const uint8_t* man = p + used;
    uint8_t sum[sig::kShaLen];
    sig::sha256(man, st.manifest_len, sum);
    if (memcmp(sum, st.manifest_sha, sig::kShaLen) != 0)
        return SvcSig::Manifest;
    SvcManifest m;
    if (svc_manifest_parse(man, st.manifest_len, m) != SvcManifestError::None)
        return SvcSig::Manifest;
    if (m.id != st.app || m.version != st.version || m.major != st.major || m.boards != st.boards ||
        m.kind != st.kind)
        return SvcSig::Statement;
    if (!sums_to(m, st.icons_len))
        return SvcSig::Icons;
    out.st = std::move(st);
    out.manifest = std::move(m);
    out.bytes.assign((const char*)p, n);
    out.body = used;
    out.test = sig::test_key(sig::Purpose::Svc, out.st.id);
    return SvcSig::Ok;
}

bool svc_icons_ok(const SvcManifest& m, const uint8_t* p, size_t n)
{
    size_t at = 0;
    for (const SvcIcon& i : m.icons) {
        if (i.bytes < sizeof kPng || i.bytes > n - at || memcmp(p + at, kPng, sizeof kPng) != 0)
            return false;
        uint8_t sum[sig::kShaLen];
        sig::sha256(p + at, i.bytes, sum);
        if (i.sha.size() != sig::kShaLen || memcmp(sum, i.sha.data(), sig::kShaLen) != 0)
            return false;
        at += i.bytes;
    }
    return at == n;
}

bool svc_archive_ok(const uint8_t* p, size_t n)
{
    if (n > kSvcArchiveMax || n < 10 || memcmp(p, kSvcArchiveMagic, 8) != 0)
        return false;
    size_t count = (size_t)get_le(p + 8, 2), at = 10;
    if (count == 0 || count > kSvcArchiveEntries)
        return false;
    std::set<std::string> names;
    for (size_t i = 0; i < count; i++) {
        if (at >= n)
            return false;
        size_t len = p[at++];
        if (len > n - at)
            return false;
        std::string name((const char*)p + at, len);
        at += len;
        if (!name_ok(name) || !names.insert(name).second || n - at < 4)
            return false;
        uint64_t size = get_le(p + at, 4);
        at += 4;
        if (size > n - at)
            return false;
        at += (size_t)size;
    }
    return at == n && names.count("main.lua") == 1;
}

SvcSig svc_bundle_check(const uint8_t* p, size_t n, SvcHeader& out)
{
    out = SvcHeader();
    sig::SvcStatement st;
    size_t used = 0, hlen = 0;
    SvcSig l = lens(p, n, st, used, hlen);
    if (l != SvcSig::Ok)
        return l;
    if (hlen > n || n - hlen != (uint64_t)st.icons_len + st.payload_len)
        return SvcSig::Layout;
    SvcHeader h;
    SvcSig c = svc_header_check(p, hlen, h);
    if (c != SvcSig::Ok)
        return c;
    const uint8_t* icons = p + hlen;
    uint8_t sum[sig::kShaLen];
    sig::sha256(icons, h.st.icons_len, sum);
    if (memcmp(sum, h.st.icons_sha, sig::kShaLen) != 0 || !svc_icons_ok(h.manifest, icons, h.st.icons_len))
        return SvcSig::Icons;
    const uint8_t* pay = icons + h.st.icons_len;
    sig::sha256(pay, h.st.payload_len, sum);
    if (memcmp(sum, h.st.payload_sha, sig::kShaLen) != 0)
        return SvcSig::Binary;
    if (h.st.kind == sp::val::KIND::canvas && !svc_archive_ok(pay, h.st.payload_len))
        return SvcSig::Archive;
    out = std::move(h);
    return SvcSig::Ok;
}

SvcSig svc_bundle_check(int fd, SvcHeader& out)
{
    out = SvcHeader();
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return SvcSig::File;
    uint64_t size = (uint64_t)st.st_size;
    std::vector<uint8_t> head((size_t)std::min<uint64_t>(size, kSvcHeaderMax));
    if (!pread_all(fd, head.data(), head.size(), 0))
        return SvcSig::Io;
    sig::SvcStatement s;
    size_t used = 0, hlen = 0;
    SvcSig l = lens(head.data(), head.size(), s, used, hlen);
    if (l != SvcSig::Ok)
        return l;
    if (hlen > head.size() || size - hlen != (uint64_t)s.icons_len + s.payload_len)
        return SvcSig::Layout;
    SvcHeader h;
    SvcSig c = svc_header_check(head.data(), hlen, h);
    if (c != SvcSig::Ok)
        return c;
    std::vector<uint8_t> icons(h.st.icons_len);
    if (!icons.empty() && !pread_all(fd, icons.data(), icons.size(), hlen))
        return SvcSig::Io;
    uint8_t sum[sig::kShaLen];
    sig::sha256(icons.data(), icons.size(), sum);
    if (memcmp(sum, h.st.icons_sha, sig::kShaLen) != 0 || !svc_icons_ok(h.manifest, icons.data(), icons.size()))
        return SvcSig::Icons;
    uint64_t at0 = hlen + (uint64_t)h.st.icons_len;
    if (h.st.kind == sp::val::KIND::canvas) {
        std::vector<uint8_t> pay(h.st.payload_len);
        if (!pread_all(fd, pay.data(), pay.size(), at0))
            return SvcSig::Io;
        sig::sha256(pay.data(), pay.size(), sum);
        if (memcmp(sum, h.st.payload_sha, sig::kShaLen) != 0)
            return SvcSig::Binary;
        if (!svc_archive_ok(pay.data(), pay.size()))
            return SvcSig::Archive;
    } else {
        sig::Sha256 sh;
        std::vector<uint8_t> buf(1 << 16);
        for (uint64_t at = at0; at < size;) {
            size_t k = (size_t)std::min<uint64_t>(buf.size(), size - at);
            if (!pread_all(fd, buf.data(), k, at))
                return SvcSig::Io;
            sh.add(buf.data(), k);
            at += k;
        }
        sh.end(sum);
        if (memcmp(sum, h.st.payload_sha, sig::kShaLen) != 0)
            return SvcSig::Binary;
    }
    out = std::move(h);
    return SvcSig::Ok;
}

SvcSig svc_fits(const SvcHeader& h, uint8_t board, uint32_t image_seq, bool dev_image, SvcManifestError* why)
{
    SvcManifestError e = svc_manifest_fits(h.manifest, board, image_seq, dev_image);
    if (why)
        *why = e;
    if (e == SvcManifestError::Board && h.manifest.kind == sp::val::KIND::canvas && svc_canvas_barred(board))
        fprintf(stderr, "funeos: svc: %s not for this player, canvas needs memfd_create, which this kernel lacks\n",
                h.manifest.id.c_str());
    switch (e) {
    case SvcManifestError::None:
        return SvcSig::Ok;
    case SvcManifestError::ProtoOld:
    case SvcManifestError::ProtoNew:
        return SvcSig::Proto;
    case SvcManifestError::Board:
        return SvcSig::Board;
    case SvcManifestError::BandLow:
    case SvcManifestError::BandHigh:
        return SvcSig::Band;
    default:
        return SvcSig::Fit;
    }
}

std::string svc_pair_name(const SvcHeader& h)
{
    uint8_t sum[sig::kShaLen];
    sig::sha256(h.bytes.data(), h.bytes.size(), sum);
    char b[16];
    std::string s = std::to_string(h.st.version) + "-";
    for (int i = 0; i < 4; i++) {
        snprintf(b, sizeof b, "%02x", sum[i]);
        s += b;
    }
    return s;
}

std::string svc_pair_ext(const SvcHeader& h) { return h.st.kind == sp::val::KIND::canvas ? ".lua" : ".bin"; }

}
