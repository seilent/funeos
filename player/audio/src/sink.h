#pragma once
#include <algorithm>
#include <cstdint>
#include <ctime>
#include "format.h"

namespace fa {

enum class OutFormat : uint8_t { S16, S24, S32 };

struct SinkInfo {
    OutFormat format = OutFormat::S16;
    uint32_t channels = 2;
    uint32_t period = 0;
    uint32_t buffer = 0;
};

struct SinkRequest {
    uint32_t period = 0;
    uint32_t count = 0;
};

struct SinkGeometry {
    uint32_t period, count;
};

inline uint32_t pow2_near(uint32_t v)
{
    uint32_t p = 1;
    while (p * 2 <= v)
        p *= 2;
    return (v - p > p * 2 - v) ? p * 2 : p;
}

inline uint32_t within(uint32_t want, uint32_t lo, uint32_t hi)
{
    if (hi && want > hi)
        want = hi;
    return std::max(want, lo);
}

inline SinkGeometry sink_geometry(uint32_t rate, const SinkRequest& req, uint32_t pmin, uint32_t pmax, uint32_t cmin,
                                  uint32_t cmax)
{
    uint32_t least = uint32_t((uint64_t(rate) * 5 + 999) / 1000);
    uint32_t period = req.period ? (std::max(req.period, least) + 31) / 32 * 32 : pow2_near(std::max(512u, rate / 43));
    return SinkGeometry{within(period, pmin, pmax), within(req.count ? req.count : 4, cmin, cmax)};
}

class Sink {
public:
    virtual ~Sink() {}
    virtual bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req = SinkRequest{}) = 0;
    virtual bool prepare() = 0;
    virtual int write(const void* data, uint32_t frames) = 0;
    virtual bool position(uint32_t& delay, timespec& ts) = 0;
    virtual void flush() = 0;
    virtual void drain() = 0;
    virtual void close() = 0;
    virtual uint32_t xruns() const = 0;
    virtual bool stalled() const { return false; }
    virtual bool dac() const { return true; }
    virtual bool next_dac() const { return dac(); }
    virtual bool retune(const PcmFormat& in, SinkInfo& info)
    {
        (void)in;
        (void)info;
        return false;
    }
};

class Mixer {
public:
    virtual ~Mixer() {}
    virtual bool get_volume(int& left, int& right) = 0;
    virtual bool set_volume(int value) = 0;
    virtual bool get_mute(bool& on) = 0;
    virtual bool set_mute(bool on) = 0;
    virtual bool set_port(int value) = 0;
    virtual bool set_filter(int value) = 0;
    virtual bool set_dop(bool on) = 0;
    virtual bool set_dre(bool on) = 0;
    virtual bool set_nos(bool on) = 0;
    virtual bool has_full_scale() const = 0;
    virtual bool set_full_scale(int value) = 0;
    virtual void set_balance(int half_db) = 0;
};

inline uint32_t out_bytes(OutFormat f)
{
    return f == OutFormat::S16 ? 2 : 4;
}

inline int out_candidates(const PcmFormat& in, OutFormat out[3])
{
    out[0] = OutFormat::S32;
    out[1] = OutFormat::S24;
    out[2] = OutFormat::S16;
    return in.pad & kDopFlag ? 2 : 3;
}

}
