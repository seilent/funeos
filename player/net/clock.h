#pragma once
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace fd {

int64_t build_utc();

struct ClockSeam {
    std::function<int64_t()> boot_ms, real_ms;
};

enum class ClockSource : uint8_t { Floor, Bootstrap, Wall, Sntp, Anchor };

class NetClock {
public:
    explicit NetClock(int64_t floor_s = build_utc(), ClockSeam seam = {});
    void set_zone(bool known, int32_t zone_s);
    bool anchor(int64_t utc_s);
    bool confirm(int64_t utc_s);
    bool told(int64_t utc_s);
    bool sntp(int64_t utc_ms);
    bool bootstrap(int64_t utc_s);
    void new_link();
    int64_t tls_now() const;
    int64_t utc_ms(ClockSource& src) const;
    bool tls_known() const;
    bool wants_sntp() const;
    ClockSource source() const;
    bool agreed_once() const;
    int64_t anchor_s() const;
    bool sntp_agrees() const;
    int64_t agreed_s() const;
    int64_t alone_s() const;
    int64_t local_s(bool timed, bool& guess) const;
    int64_t wall_target(int64_t wall_s) const;
    bool sntp_off(int64_t wall_s) const;
    bool distrust();
    bool doubt();
    void trust();
    int64_t floor_s() const { return floor_; }

    static constexpr int64_t kAgreeS = 300;
    static constexpr int64_t kAheadS = 20 * 31557600LL;
    static constexpr int64_t kClockAheadMs = 3600000;

private:
    struct Mark {
        bool on = false;
        int64_t utc_ms = 0, boot_ms = 0;
    };
    int64_t boot() const;
    int64_t real() const;
    int64_t at(const Mark& m, int64_t boot_now) const { return m.utc_ms + (boot_now - m.boot_ms); }
    ClockSource pick(int64_t boot_now, int64_t& ms) const;
    bool wall(int64_t& ms) const;
    int64_t sntp_s(bool agreed) const;
    void agree(const Mark& m);

    int64_t floor_;
    ClockSeam seam_;
    mutable std::mutex mu_;
    Mark anchor_, seen_, sntp_, boot_strap_;
    bool zone_known_ = false, sntp_agrees_ = false, distrusted_ = false, wall_bad_ = false, agreed_once_ = false;
    bool cert_doubt_ = false, date_doubt_ = false;
    int32_t zone_ = 0;
    uint32_t link_ = 0, sntp_link_ = 0;
};

constexpr int kSntpBytes = 48;
constexpr int64_t kNtpUnixS = 2208988800;

void sntp_request(uint8_t out[kSntpBytes], uint64_t xmit);
bool sntp_parse(const uint8_t* p, size_t n, uint64_t xmit, int64_t& unix_ms, std::string& why);

}
