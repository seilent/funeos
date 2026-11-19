#include "tls.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include "clock.h"

namespace fd {

namespace {

std::atomic<size_t> g_heap{0}, g_peak{0};
thread_local bool t_count = false;
std::atomic<NetClock*> g_clock{nullptr};
constexpr size_t kPad = alignof(std::max_align_t) > sizeof(size_t) ? alignof(std::max_align_t) : 2 * sizeof(size_t);

void* heap_calloc(size_t n, size_t size)
{
    if (size && n > (SIZE_MAX - kPad) / size)
        return nullptr;
    size_t b = n * size;
    uint8_t* p = (uint8_t*)calloc(1, b + kPad);
    if (!p)
        return nullptr;
    memcpy(p, &b, sizeof b);
    p[sizeof b] = t_count;
    if (t_count) {
        size_t now = g_heap.fetch_add(b) + b, peak = g_peak.load();
        while (now > peak && !g_peak.compare_exchange_weak(peak, now)) {
        }
    }
    return p + kPad;
}

void heap_free(void* q)
{
    if (!q)
        return;
    uint8_t* p = (uint8_t*)q - kPad;
    size_t b;
    memcpy(&b, p, sizeof b);
    if (p[sizeof b])
        g_heap.fetch_sub(b);
    free(p);
}

struct HeapSetup {
    HeapSetup() { mbedtls_platform_set_calloc_free(heap_calloc, heap_free); }
} g_heap_setup;

mbedtls_time_t net_time(mbedtls_time_t* t)
{
    NetClock* c = g_clock.load();
    mbedtls_time_t v = (mbedtls_time_t)(c ? c->tls_now() : build_utc());
    if (t)
        *t = v;
    return v;
}

uint32_t fnv(const uint8_t* p, size_t n)
{
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x01000193u;
    return h;
}

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

size_t der_len(const uint8_t* p, size_t avail)
{
    if (avail < 2 || p[0] != 0x30)
        return 0;
    size_t n = p[1], h = 2;
    if (n & 0x80) {
        size_t k = n & 0x7f;
        if (k < 1 || k > 3 || avail < 2 + k)
            return 0;
        n = 0;
        for (size_t i = 0; i < k; i++)
            n = n << 8 | p[2 + i];
        h += k;
    }
    return h + n <= avail ? h + n : 0;
}

struct Map {
    void* p = MAP_FAILED;
    size_t n = 0;
    bool open(const std::string& path, std::string& err)
    {
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) {
            err = path + ": " + (fd < 0 ? strerror(errno) : "empty");
            if (fd >= 0)
                ::close(fd);
            return false;
        }
        n = (size_t)st.st_size;
        p = mmap(nullptr, n, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (p == MAP_FAILED) {
            err = path + ": mmap " + strerror(errno);
            return false;
        }
        return true;
    }
    ~Map()
    {
        if (p != MAP_FAILED)
            munmap(p, n);
    }
    const uint8_t* data() const { return (const uint8_t*)p; }
};

const int kSuites[] = {MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
                       MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
                       MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
                       MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
                       MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
                       MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
                       MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
                       MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
                       MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
                       0};
const uint16_t kGroups[] = {MBEDTLS_SSL_IANA_TLS_GROUP_X25519, MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1,
                            MBEDTLS_SSL_IANA_TLS_GROUP_NONE};

}

bool tls_global(std::string& err, bool* entropy)
{
    static std::mutex mu;
    static bool up = false;
    std::lock_guard<std::mutex> l(mu);
    if (up)
        return true;
    mbedtls_platform_set_time(net_time);
    psa_status_t st = psa_crypto_init();
    up = st == PSA_SUCCESS;
    if (!up) {
        err = "psa_crypto_init " + std::to_string((int)st);
        if (entropy)
            *entropy = st == PSA_ERROR_INSUFFICIENT_ENTROPY;
    }
    return up;
}

void tls_set_clock(NetClock* c) { g_clock = c; }

TlsHeap tls_heap() { return {g_heap.load(), g_peak.load()}; }

void tls_heap_mark() { g_peak = g_heap.load(); }

void tls_heap_count_thread() { t_count = true; }

size_t tls_psa_keys()
{
    mbedtls_psa_stats_t s;
    mbedtls_psa_get_stats(&s);
    return s.MBEDTLS_PRIVATE(volatile_slots);
}

std::string tls_error_text(int code)
{
    char b[160];
    mbedtls_strerror(code, b, sizeof b);
    char h[16];
    snprintf(h, sizeof h, "-0x%04x ", (unsigned)-code);
    return std::string(h) + b;
}

struct CaStore::Impl {
    Map der, idx;
    uint32_t count = 0;
    const uint8_t* rows = nullptr;
};

CaStore::CaStore() : p_(new Impl) {}

CaStore::~CaStore() {}

bool CaStore::open(const std::string& der, const std::string& idx, std::string& err)
{
    p_.reset(new Impl);
    if (!tls_global(err))
        return false;
    if (!p_->der.open(der, err) || !p_->idx.open(idx, err))
        return false;
    const uint8_t* x = p_->idx.data();
    size_t xn = p_->idx.n;
    if (xn < 16 || memcmp(x, "FDCA1\0\0\0", 8) != 0) {
        err = idx + ": not a CA index";
        return false;
    }
    uint32_t count = le32(x + 8), total = le32(x + 12);
    if (count == 0 || (size_t)count * 12 + 16 != xn || total != p_->der.n) {
        err = idx + ": index does not match " + der;
        return false;
    }
    const uint8_t* rows = x + 16;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t off = le32(rows + i * 12 + 4), len = le32(rows + i * 12 + 8);
        if (off >= total || len > total - off || der_len(p_->der.data() + off, len) != len ||
            (i && le32(rows + i * 12) < le32(rows + (i - 1) * 12))) {
            err = idx + ": bad row " + std::to_string(i);
            return false;
        }
    }
    p_->count = count;
    p_->rows = rows;
    return true;
}

size_t CaStore::count() const { return p_->count; }

int CaStore::find(const void* issuer, size_t len, void** list) const
{
    *list = nullptr;
    if (!p_->count)
        return 0;
    uint32_t h = fnv((const uint8_t*)issuer, len);
    uint32_t lo = 0, hi = p_->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (le32(p_->rows + mid * 12) < h)
            lo = mid + 1;
        else
            hi = mid;
    }
    mbedtls_x509_crt* out = nullptr;
    for (uint32_t i = lo; i < p_->count && le32(p_->rows + i * 12) == h; i++) {
        const uint8_t* d = p_->der.data() + le32(p_->rows + i * 12 + 4);
        size_t n = le32(p_->rows + i * 12 + 8);
        mbedtls_x509_crt one;
        mbedtls_x509_crt_init(&one);
        bool match = mbedtls_x509_crt_parse_der_nocopy(&one, d, n) == 0 && one.subject_raw.len == len &&
                     memcmp(one.subject_raw.p, issuer, len) == 0;
        mbedtls_x509_crt_free(&one);
        if (!match)
            continue;
        if (!out) {
            out = (mbedtls_x509_crt*)mbedtls_calloc(1, sizeof *out);
            if (!out)
                return MBEDTLS_ERR_X509_ALLOC_FAILED;
            mbedtls_x509_crt_init(out);
        }
        mbedtls_x509_crt_parse_der_nocopy(out, d, n);
    }
    *list = out;
    return 0;
}

bool CaStore::has_subject(const std::string& s) const
{
    void* l = nullptr;
    find(s.data(), s.size(), &l);
    bool f = l != nullptr;
    if (l) {
        mbedtls_x509_crt_free((mbedtls_x509_crt*)l);
        mbedtls_free(l);
    }
    return f;
}

struct TlsContext::Impl {
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;
    CaStore ca;
    NetClock* clock = nullptr;
    bool ready = false;
    std::mutex mu;
    std::map<std::string, mbedtls_ssl_session*> sessions;
    Impl()
    {
        mbedtls_ssl_config_init(&conf);
        mbedtls_ctr_drbg_init(&drbg);
        mbedtls_entropy_init(&ent);
    }
    ~Impl()
    {
        drop();
        mbedtls_ssl_config_free(&conf);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&ent);
    }
    void drop()
    {
        for (auto& s : sessions) {
            mbedtls_ssl_session_free(s.second);
            mbedtls_free(s.second);
        }
        sessions.clear();
    }
    static int ca_cb(void* p, mbedtls_x509_crt const* child, mbedtls_x509_crt** out)
    {
        Impl* c = (Impl*)p;
        void* l = nullptr;
        int r = c->ca.find(child->issuer_raw.p, child->issuer_raw.len, &l);
        *out = (mbedtls_x509_crt*)l;
        return r;
    }
};

TlsContext::TlsContext() : p_(new Impl) {}

TlsContext::~TlsContext() {}

NetClock* TlsContext::clock() const { return p_->clock; }

size_t TlsContext::roots() const { return p_->ca.count(); }

void TlsContext::forget_sessions()
{
    std::lock_guard<std::mutex> l(p_->mu);
    p_->drop();
}

bool TlsContext::open(const std::string& ca_der, const std::string& ca_idx, NetClock* clock, std::string& err,
                      bool* entropy)
{
    if (entropy)
        *entropy = false;
    if (!tls_global(err, entropy) || !p_->ca.open(ca_der, ca_idx, err))
        return false;
    p_->clock = clock;
    mbedtls_ctr_drbg_free(&p_->drbg);
    mbedtls_ctr_drbg_init(&p_->drbg);
    int r = mbedtls_ctr_drbg_seed(&p_->drbg, mbedtls_entropy_func, &p_->ent, (const unsigned char*)"funeos-net", 10);
    if (r == MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED && entropy)
        *entropy = true;
    if (!r)
        r = mbedtls_ssl_config_defaults(&p_->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) {
        err = tls_error_text(r);
        return false;
    }
    mbedtls_ssl_conf_authmode(&p_->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_cb(&p_->conf, Impl::ca_cb, p_.get());
    mbedtls_ssl_conf_rng(&p_->conf, mbedtls_ctr_drbg_random, &p_->drbg);
    mbedtls_ssl_conf_ciphersuites(&p_->conf, kSuites);
    mbedtls_ssl_conf_groups(&p_->conf, kGroups);
    mbedtls_ssl_conf_min_tls_version(&p_->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&p_->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(&p_->conf,
                                                             MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
    p_->ready = true;
    return true;
}

struct TlsConn::Impl {
    TlsContext::Impl* ctx;
    mbedtls_ssl_context ssl;
    int fd;
    std::string host;
    bool bootstrap, ok = false, saved = false;
    uint32_t flags = 0, cleared = 0;
    int calls = 0, err = 0;
    size_t start = 0, kept = 0;

    static int send_cb(void* p, const unsigned char* b, size_t n)
    {
        Impl* c = (Impl*)p;
        for (;;) {
            ssize_t r = ::send(c->fd, b, n, MSG_NOSIGNAL);
            if (r >= 0)
                return (int)r;
            if (errno == EINTR)
                continue;
            return errno == EAGAIN || errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        }
    }
    static int recv_cb(void* p, unsigned char* b, size_t n)
    {
        Impl* c = (Impl*)p;
        for (;;) {
            ssize_t r = ::recv(c->fd, b, n, 0);
            if (r >= 0)
                return (int)r;
            if (errno == EINTR)
                continue;
            return errno == EAGAIN || errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        }
    }
    static int verify_cb(void* p, mbedtls_x509_crt*, int, uint32_t* f)
    {
        Impl* c = (Impl*)p;
        c->calls++;
        c->flags |= *f;
        if (c->bootstrap && !(c->ctx->clock && c->ctx->clock->tls_known()) && (*f & MBEDTLS_X509_BADCERT_FUTURE)) {
            c->cleared |= MBEDTLS_X509_BADCERT_FUTURE;
            *f &= ~(uint32_t)MBEDTLS_X509_BADCERT_FUTURE;
        }
        return 0;
    }
    void save()
    {
        if (bootstrap)
            return;
        mbedtls_ssl_session* s = (mbedtls_ssl_session*)mbedtls_calloc(1, sizeof *s);
        if (!s)
            return;
        mbedtls_ssl_session_init(s);
        if (mbedtls_ssl_get_session(&ssl, s) != 0) {
            mbedtls_ssl_session_free(s);
            mbedtls_free(s);
            return;
        }
        std::lock_guard<std::mutex> l(ctx->mu);
        auto it = ctx->sessions.find(host);
        if (it != ctx->sessions.end()) {
            mbedtls_ssl_session_free(it->second);
            mbedtls_free(it->second);
            it->second = s;
        } else {
            ctx->sessions[host] = s;
        }
        saved = true;
    }
    TlsIo map(int r)
    {
        if (r == MBEDTLS_ERR_SSL_WANT_READ)
            return TlsIo::WantRead;
        if (r == MBEDTLS_ERR_SSL_WANT_WRITE)
            return TlsIo::WantWrite;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF)
            return TlsIo::Closed;
        err = r;
        return TlsIo::Error;
    }
};

TlsConn::TlsConn(TlsContext& ctx, int fd, const std::string& host, bool bootstrap) : p_(new Impl)
{
    Impl& c = *p_;
    c.ctx = ctx.p_.get();
    c.fd = fd;
    c.host = host;
    c.bootstrap = bootstrap;
    c.start = g_heap.load();
    mbedtls_ssl_init(&c.ssl);
    if (!c.ctx->ready)
        return;
    int r = mbedtls_ssl_setup(&c.ssl, &c.ctx->conf);
    if (!r)
        r = mbedtls_ssl_set_hostname(&c.ssl, host.c_str());
    if (r) {
        c.err = r;
        return;
    }
    if (!bootstrap) {
        std::lock_guard<std::mutex> l(c.ctx->mu);
        auto it = c.ctx->sessions.find(host);
        if (it != c.ctx->sessions.end())
            mbedtls_ssl_set_session(&c.ssl, it->second);
    }
    mbedtls_ssl_set_verify(&c.ssl, Impl::verify_cb, &c);
    mbedtls_ssl_set_bio(&c.ssl, &c, Impl::send_cb, Impl::recv_cb, nullptr);
    c.ok = true;
}

TlsConn::~TlsConn() { mbedtls_ssl_free(&p_->ssl); }

bool TlsConn::ok() const { return p_->ok; }

TlsIo TlsConn::handshake()
{
    int r = mbedtls_ssl_handshake(&p_->ssl);
    if (r)
        return p_->map(r);
    p_->kept = g_heap.load() - std::min(p_->start, g_heap.load());
    if (mbedtls_ssl_get_version_number(&p_->ssl) == MBEDTLS_SSL_VERSION_TLS1_2)
        p_->save();
    return TlsIo::Done;
}

TlsIo TlsConn::write(const uint8_t* b, size_t n, size_t& done)
{
    done = 0;
    for (;;) {
        int r = mbedtls_ssl_write(&p_->ssl, b, n);
        if (r >= 0) {
            done = (size_t)r;
            return TlsIo::Done;
        }
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            p_->save();
            continue;
        }
        return p_->map(r);
    }
}

TlsIo TlsConn::read(uint8_t* b, size_t n, size_t& got)
{
    got = 0;
    for (;;) {
        int r = mbedtls_ssl_read(&p_->ssl, b, n);
        if (r > 0) {
            got = (size_t)r;
            return TlsIo::Done;
        }
        if (r == 0)
            return TlsIo::Closed;
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            p_->save();
            continue;
        }
        return p_->map(r);
    }
}

size_t TlsConn::pending() const { return mbedtls_ssl_get_bytes_avail(&p_->ssl); }

void TlsConn::close_notify() { mbedtls_ssl_close_notify(&p_->ssl); }

bool TlsConn::resumed() const { return p_->calls == 0; }

bool TlsConn::cleared() const { return p_->cleared != 0; }

uint32_t TlsConn::flags() const { return p_->flags; }

bool TlsConn::time_only() const
{
    uint32_t time = MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE;
    return (p_->flags & time) && !(p_->flags & ~time);
}

int TlsConn::error() const { return p_->err; }

std::string TlsConn::suite() const
{
    const char* s = mbedtls_ssl_get_ciphersuite(&p_->ssl);
    return s ? s : "";
}

std::string TlsConn::version() const
{
    const char* s = mbedtls_ssl_get_version(&p_->ssl);
    return s ? s : "";
}

size_t TlsConn::kept() const { return p_->kept; }

}
