#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace fd {

class NetClock;

struct TlsHeap {
    size_t now = 0, peak = 0;
};

bool tls_global(std::string& err, bool* entropy = nullptr);
void tls_set_clock(NetClock* c);
TlsHeap tls_heap();
void tls_heap_mark();
void tls_heap_count_thread();
size_t tls_psa_keys();

class CaStore {
public:
    CaStore();
    ~CaStore();
    CaStore(const CaStore&) = delete;
    CaStore& operator=(const CaStore&) = delete;
    bool open(const std::string& der, const std::string& idx, std::string& err);
    size_t count() const;
    int find(const void* issuer, size_t len, void** list) const;
    bool has_subject(const std::string& der_subject) const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

enum class TlsIo : uint8_t { Done, WantRead, WantWrite, Closed, Error };

class TlsContext {
public:
    TlsContext();
    ~TlsContext();
    TlsContext(const TlsContext&) = delete;
    TlsContext& operator=(const TlsContext&) = delete;
    bool open(const std::string& ca_der, const std::string& ca_idx, NetClock* clock, std::string& err,
              bool* entropy = nullptr);
    void forget_sessions();
    NetClock* clock() const;
    size_t roots() const;
    struct Impl;

private:
    friend class TlsConn;
    std::unique_ptr<Impl> p_;
};

class TlsConn {
public:
    TlsConn(TlsContext& ctx, int fd, const std::string& host, bool bootstrap);
    ~TlsConn();
    TlsConn(const TlsConn&) = delete;
    TlsConn& operator=(const TlsConn&) = delete;
    bool ok() const;
    TlsIo handshake();
    TlsIo write(const uint8_t* p, size_t n, size_t& done);
    TlsIo read(uint8_t* p, size_t n, size_t& got);
    size_t pending() const;
    void close_notify();
    bool resumed() const;
    bool cleared() const;
    uint32_t flags() const;
    bool time_only() const;
    int error() const;
    std::string suite() const;
    std::string version() const;
    size_t kept() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

std::string tls_error_text(int code);

}
