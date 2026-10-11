#pragma once
#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <string>
#include <vector>
#include "eq.h"
#include "format.h"
#include "ring.h"
#include "sink.h"
#include "source.h"

namespace fa {

constexpr int kSafeVolume = 114;

struct EngineEvent {
    enum Type : uint8_t { Opened, OpenFailed, Started, Ended, DecodeFailed, ReadFailed } type;
    uint32_t gen = 0;
    uint32_t track = 0;
    PcmFormat fmt;
    SinkInfo sink;
};

struct StreamStat {
    PcmFormat fmt;
    SinkInfo sink;
    uint64_t frames = 0;
    double seconds = 0;
    double ppm = 0;
    double wall_ppm = 0;
    double tstamp_lag_ms = 0;
    uint32_t hw_step_min = 0;
    uint32_t hw_step_max = 0;
    bool measured = false;
    uint32_t xruns = 0;
};

struct DecodeCmd {
    enum Type : uint8_t { Play, Edit, Seek } type;
    std::vector<std::string>* queue;
    uint32_t index;
    uint64_t frame;
};

struct OutputCmd {
    enum Type : uint8_t { Drop, Volume } type;
    uint32_t lo;
    uint32_t hi;
    bool flush;
    int value;
};

class Engine {
public:
    Engine(Sink* sink, Mixer* mixer);
    ~Engine();

    void set_silent(bool on) { silent_ = on; }
    bool start(int rt_priority);
    void stop();

    void play(const std::vector<std::string>& queue, uint32_t index);
    void edit(const std::vector<std::string>& queue, uint32_t current);
    void seek(uint64_t frame);
    void set_volume(int value, bool known);
    void set_eq(EqSet* set);
    bool poll(EngineEvent& ev);

    bool rt() const { return rt_; }
    int output_tid() const { return out_tid_.load(); }
    int decode_tid() const { return dec_tid_.load(); }
    uint32_t xruns() const { return xruns_.load(); }
    uint32_t playing_gen() const { return play_gen_.load(); }
    uint32_t playing_track() const { return play_track_.load(); }
    uint64_t position() const;
    uint32_t written_gen() const { return written_gen_.load(); }
    const std::vector<StreamStat>& streams() const { return streams_; }
    uint32_t read_kib() const { return read_kib_.load(); }
    uint32_t read_calls() const { return read_calls_.load(); }

private:
    static void* decode_main(void* self);
    static void* output_main(void* self);
    static void* mixer_main(void* self);
    void decode_loop();
    void output_loop();
    void mixer_loop();

    void post(const EngineEvent& ev);
    void free_retired();

    Sink* sink_;
    Mixer* mixer_;
    PcmRing ring_;
    ReadAhead ra_;
    SpscQueue<DecodeCmd, 32> dec_cmds_;
    SpscQueue<OutputCmd, 32> ui_out_;
    SpscQueue<OutputCmd, 64> dec_out_;
    SpscQueue<EngineEvent, 256> events_out_;
    SpscQueue<EngineEvent, 64> events_dec_;
    SpscQueue<EqSet*, 16> retired_;
    std::atomic<EqSet*> eq_next_{nullptr};
    EqSet* eq_out_ = nullptr;

    pthread_t dec_thread_{};
    pthread_t out_thread_{};
    pthread_t mix_thread_{};
    bool mix_started_ = false;
    std::atomic<int> mix_want_{-1};
    int orig_volume_ = -1;
    bool orig_mute_ = false;
    bool have_mute_ = false;
    bool started_ = false;
    bool rt_ = false;
    bool silent_ = false;
    std::atomic<bool> quit_{false};
    std::atomic<int> out_tid_{0};
    std::atomic<int> dec_tid_{0};
    std::atomic<uint32_t> xruns_{0};
    std::atomic<uint32_t> play_gen_{0};
    std::atomic<uint32_t> play_track_{0};
    std::atomic<uint32_t> pos_lo_{0};
    std::atomic<uint32_t> pos_hi_{0};
    std::atomic<uint32_t> pos_seq_{0};
    std::atomic<uint32_t> written_gen_{0};
    std::atomic<uint32_t> read_kib_{0};
    std::atomic<uint32_t> read_calls_{0};
    std::vector<StreamStat> streams_;
};

}
