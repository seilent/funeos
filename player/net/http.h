#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd {

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpResponse {
    int status = 0, minor = 1;
    std::string reason, url;
    HttpHeaders headers;
    int64_t length = -1, range_start = -1, range_end = -1, range_total = -1;
    const std::string* header(const std::string& lower_name) const;
};

constexpr size_t kHttpHeadCap = 16384;
constexpr int kHttpInfoCap = 8;

class HttpParser {
public:
    enum class Ev : uint8_t { Need, Head, Body, Done, Error };
    void reset(bool head_request, bool icy = false);
    Ev feed(const uint8_t* p, size_t n, size_t max_body, size_t& used, const uint8_t*& body, size_t& body_n);
    Ev eof();
    const HttpResponse& response() const { return r_; }
    bool keep_alive() const { return keep_; }
    bool started() const { return started_; }
    const char* error() const { return error_; }

private:
    enum class St : uint8_t { Head, Fixed, ChunkSize, ChunkData, ChunkEnd, Trailer, Close, Done, Error };
    Ev fail(const char* why);
    bool head_done();
    St st_ = St::Head;
    HttpResponse r_;
    std::string line_;
    bool head_req_ = false, icy_ = false, keep_ = false, started_ = false;
    uint64_t left_ = 0;
    int info_ = 0, trailers_ = 0;
    const char* error_ = "";
};

std::string http_request(const std::string& method, const std::string& host, const std::string& target,
                         const HttpHeaders& extra, int64_t range_from, int64_t range_to, int64_t body_size);
bool http_header_ok(const std::string& name, const std::string& value);
bool http_content_range(const std::string& v, int64_t& start, int64_t& end, int64_t& total);
bool http_date(const std::string& v, int64_t& utc_s);

}
