#include "bundle.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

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

void put_le(std::string& s, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        s += (char)(v >> (8 * i));
}

bool board_known(uint8_t b) { return b == sp::val::BOARD::ap80 || b == sp::val::BOARD::v1 || b == sp::val::BOARD::r1; }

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

}

const char* svc_sig_name(SvcSig s)
{
    switch (s) {
    case SvcSig::Ok:
        return "signed";
    case SvcSig::Layout:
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
        return "floor";
    case SvcSig::Minimum:
        return "minimum";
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
    }
    return "signature";
}

std::string svc_statement_write(const SvcStatement& s)
{
    std::string b(kSvcStatementMagic, kSvcMagicLen);
    b.append((const char*)s.key, sig::kIdLen);
    b += (char)s.id.size();
    b += s.id;
    b += (char)s.boards.size();
    for (uint8_t x : s.boards)
        b += (char)x;
    put_le(b, s.version, 4);
    b += (char)s.major;
    put_le(b, s.manifest_len, 4);
    b.append((const char*)s.manifest_sha, sig::kShaLen);
    put_le(b, s.binary_len, 4);
    b.append((const char*)s.binary_sha, sig::kShaLen);
    return b;
}

bool svc_statement_read(const uint8_t* p, size_t n, SvcStatement& s, size_t& used)
{
    s = SvcStatement();
    used = 0;
    Reader r{p, n};
    char magic[kSvcMagicLen];
    uint8_t len = 0, count = 0;
    if (!r.take(magic, kSvcMagicLen) || memcmp(magic, kSvcStatementMagic, kSvcMagicLen) != 0 ||
        !r.take(s.key, sig::kIdLen) || !r.take(&len, 1) || len == 0 || len > kSvcIdMax)
        return false;
    s.id.resize(len);
    if (!r.take(&s.id[0], len) || !r.take(&count, 1) || count == 0 || count > kSvcBoardsMax)
        return false;
    s.boards.resize(count);
    if (!r.take(s.boards.data(), count) || !r.le(s.version) || !r.take(&s.major, 1) || !r.le(s.manifest_len) ||
        !r.take(s.manifest_sha, sig::kShaLen) || !r.le(s.binary_len) || !r.take(s.binary_sha, sig::kShaLen))
        return false;
    if (s.manifest_len == 0 || s.manifest_len > (uint32_t)sp::manifestMax || s.binary_len == 0 ||
        s.binary_len > kSvcBinaryMax || r.at + sig::kSigLen + s.manifest_len > kSvcHeaderMax)
        return false;
    used = r.at;
    return true;
}

SvcSig svc_header_check(const uint8_t* p, size_t n, SvcHeader& out)
{
    out = SvcHeader();
    if (n > kSvcHeaderMax)
        return SvcSig::Layout;
    SvcStatement st;
    size_t used = 0;
    if (!svc_statement_read(p, n, st, used) || n != used + sig::kSigLen + st.manifest_len)
        return SvcSig::Layout;
    switch (sig::verify(sig::Purpose::Svc, st.key, p, used, p + used)) {
    case sig::Verdict::Ok:
        break;
    case sig::Verdict::UnknownKey:
        return SvcSig::Key;
    case sig::Verdict::Bad:
        return SvcSig::Signature;
    }
    if (!svc_id_ok(st.id) || !boards_ok(st.boards) || st.version == 0)
        return SvcSig::Statement;
    const uint8_t* man = p + used + sig::kSigLen;
    uint8_t sum[sig::kShaLen];
    sig::sha256(man, st.manifest_len, sum);
    if (memcmp(sum, st.manifest_sha, sig::kShaLen) != 0)
        return SvcSig::Manifest;
    SvcManifest m;
    if (svc_manifest_parse(man, st.manifest_len, m) != SvcManifestError::None)
        return SvcSig::Manifest;
    if (m.id != st.id || m.version != st.version || m.major != st.major || m.boards != st.boards)
        return SvcSig::Statement;
    out.st = std::move(st);
    out.manifest = std::move(m);
    out.bytes.assign((const char*)p, n);
    out.body = used;
    out.test = sig::test_key(sig::Purpose::Svc, out.st.key);
    return SvcSig::Ok;
}

SvcSig svc_bundle_check(const uint8_t* p, size_t n, SvcHeader& out)
{
    out = SvcHeader();
    SvcStatement st;
    size_t used = 0;
    if (!svc_statement_read(p, std::min(n, kSvcHeaderMax), st, used))
        return SvcSig::Layout;
    size_t hlen = used + sig::kSigLen + st.manifest_len;
    if (hlen > n || n - hlen != st.binary_len)
        return SvcSig::Layout;
    SvcHeader h;
    SvcSig c = svc_header_check(p, hlen, h);
    if (c != SvcSig::Ok)
        return c;
    uint8_t sum[sig::kShaLen];
    sig::sha256(p + hlen, n - hlen, sum);
    if (memcmp(sum, h.st.binary_sha, sig::kShaLen) != 0)
        return SvcSig::Binary;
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
    SvcStatement s;
    size_t used = 0;
    if (!svc_statement_read(head.data(), head.size(), s, used))
        return SvcSig::Layout;
    size_t hlen = used + sig::kSigLen + s.manifest_len;
    if (hlen > head.size() || size - hlen != s.binary_len)
        return SvcSig::Layout;
    SvcHeader h;
    SvcSig c = svc_header_check(head.data(), hlen, h);
    if (c != SvcSig::Ok)
        return c;
    sig::Sha256 sh;
    std::vector<uint8_t> buf(1 << 16);
    for (uint64_t at = hlen; at < size;) {
        size_t k = (size_t)std::min<uint64_t>(buf.size(), size - at);
        if (!pread_all(fd, buf.data(), k, at))
            return SvcSig::Io;
        sh.add(buf.data(), k);
        at += k;
    }
    uint8_t sum[sig::kShaLen];
    sh.end(sum);
    if (memcmp(sum, h.st.binary_sha, sig::kShaLen) != 0)
        return SvcSig::Binary;
    out = std::move(h);
    return SvcSig::Ok;
}

SvcSig svc_fits(const SvcHeader& h, uint8_t board, uint32_t image_seq, bool dev_image)
{
    switch (svc_manifest_fits(h.manifest, board, image_seq, dev_image)) {
    case SvcManifestError::None:
        return SvcSig::Ok;
    case SvcManifestError::Proto:
        return SvcSig::Proto;
    case SvcManifestError::Board:
        return SvcSig::Board;
    default:
        return SvcSig::Band;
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

}
