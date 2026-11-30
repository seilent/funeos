#include "sig.h"

#include <algorithm>
#include <array>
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

__attribute__((used)) const volatile char kTrustMark[] = "\nfuneos-trust " FD_SIG_TRUST "\n";

constexpr char kFwMagic[] = "FNFWSIG1";
constexpr char kFwEnd[] = "FNFWEND1";
constexpr char kPlMagic[] = "FNPLSIG1";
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
    }
    return "";
}

bool known(Purpose p, const uint8_t* id) { return find(p, id) != nullptr; }

bool test_key(Purpose p, const uint8_t* id) { return in(release_table(p), id) == nullptr && in(test_table(p), id); }

std::string trust_mark()
{
    std::string s;
    for (size_t i = 0; i + 1 < sizeof kTrustMark; i++)
        s += kTrustMark[i];
    return s;
}

Verdict verify(Purpose p, const uint8_t* id, const uint8_t* body, size_t n, const uint8_t* sig)
{
    const Key* k = find(p, id);
    if (!k)
        return Verdict::UnknownKey;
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
              mbedtls_ecp_point_read_binary(&grp, &q, k->point, kPointLen) == 0 && mbedtls_ecp_check_pubkey(&grp, &q) == 0 &&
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
    if (st.board != board)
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
    if (!r.take(magic, kMagicLen) || memcmp(magic, kPlMagic, kMagicLen) != 0)
        return false;
    if (!r.take(st.id, kIdLen) || !r.text(st.board) || !r.text(st.version) || !r.le(st.seq) ||
        !r.take(st.pin, kPinLen) || !r.text(st.pin_version) || !r.le(st.size) || !r.take(st.sha, kShaLen))
        return false;
    size_t body = r.at;
    if (!r.take(st.sig, kSigLen) || r.at != n)
        return false;
    if (st.board.empty() || st.board.size() > kPlBoardMax || !printable(st.board) || st.version.empty() ||
        st.version.size() > kVersionMax || !printable(st.version) || st.pin_version.empty() ||
        st.pin_version.size() > kVersionMax || !printable(st.pin_version))
        return false;
    st.body.assign((const char*)p, body);
    return true;
}

PlCheck check_pl(const PlStatement& st, const char* board, uint64_t size)
{
    if (!known(Purpose::Player, st.id))
        return PlCheck::Key;
    if (st.board != board)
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

PlCheck pl_read(int fd, uint64_t size, const char* board, PlStatement& st, uint64_t& elf_size)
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
    elf_size = size - kFwTrailerTail - len;
    PlCheck c = check_pl(st, board, elf_size);
    return c == PlCheck::Ok ? verify_pl(st) : c;
}

bool pl_tail(int fd, uint64_t size)
{
    uint8_t end[kMagicLen];
    return size >= kFwTrailerTail && read_tail(fd, size - kMagicLen, end, kMagicLen) &&
           memcmp(end, kPlEnd, kMagicLen) == 0;
}

#endif

}
