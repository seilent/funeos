#include "engine.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "decoder.h"

namespace fa {

namespace {

constexpr uint32_t kChunkBytes = 32 * 1024;
constexpr uint32_t kMaxBlock = 8192;
constexpr uint32_t kMaxDrops = 16;
constexpr uint32_t kMaxBounds = 32;
constexpr uint32_t kMaxStreams = 256;
constexpr int kRampMs = 300;

int thread_id()
{
    return int(syscall(SYS_gettid));
}

__attribute__((noinline)) void lock_stack()
{
    volatile uint8_t touch[64 * 1024];
    for (size_t i = 0; i < sizeof touch; i += 1024)
        touch[i] = 0;
    mlock(const_cast<uint8_t*>(touch), sizeof touch);
}

void sleep_us(long us)
{
    timespec ts{us / 1000000, (us % 1000000) * 1000};
    nanosleep(&ts, nullptr);
}

double ts_sec(const timespec& t)
{
    return double(t.tv_sec) + double(t.tv_nsec) * 1e-9;
}

struct Fit {
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    void add(double x, double y)
    {
        n++;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    double slope() const
    {
        double d = n * sxx - sx * sx;
        return d > 0 ? (n * sxy - sx * sy) / d : 0;
    }
};

int32_t sat(int64_t v, int64_t lo, int64_t hi)
{
    return int32_t(v < lo ? lo : v > hi ? hi : v);
}

void copy_work(const uint8_t* src, const PcmFormat& f, uint32_t n, int32_t* w, uint32_t ch)
{
    if (f.bytes == 2) {
        const int16_t* s = reinterpret_cast<const int16_t*>(src);
        if (f.channels == ch) {
            for (uint32_t i = 0; i < n * ch; i++)
                w[i] = int32_t(s[i]) * (1 << 11);
        } else {
            for (uint32_t i = 0; i < n; i++)
                w[2 * i] = w[2 * i + 1] = int32_t(s[i]) * (1 << 11);
        }
    } else {
        const int32_t* s = reinterpret_cast<const int32_t*>(src);
        if (f.channels == ch) {
            for (uint32_t i = 0; i < n * ch; i++)
                w[i] = s[i] >> 4;
        } else {
            for (uint32_t i = 0; i < n; i++)
                w[2 * i] = w[2 * i + 1] = s[i] >> 4;
        }
    }
}

template <typename O, typename F>
void copy_map(const uint8_t* src, const PcmFormat& f, uint32_t n, O* o, uint32_t ch, F map)
{
    if (f.bytes == 2) {
        const int16_t* s = reinterpret_cast<const int16_t*>(src);
        if (f.channels == ch) {
            for (uint32_t i = 0; i < n * ch; i++)
                o[i] = map(int32_t(s[i]) * 65536);
        } else {
            for (uint32_t i = 0; i < n; i++)
                o[2 * i] = o[2 * i + 1] = map(int32_t(s[i]) * 65536);
        }
    } else {
        const int32_t* s = reinterpret_cast<const int32_t*>(src);
        if (f.channels == ch) {
            for (uint32_t i = 0; i < n * ch; i++)
                o[i] = map(s[i]);
        } else {
            for (uint32_t i = 0; i < n; i++)
                o[2 * i] = o[2 * i + 1] = map(s[i]);
        }
    }
}

void copy_out(const uint8_t* src, const PcmFormat& f, uint32_t n, uint8_t* out, OutFormat of, uint32_t ch)
{
    if (of == OutFormat::S16) {
        if (f.bytes == 2 && f.channels == ch) {
            memcpy(out, src, size_t(n) * ch * 2);
            return;
        }
        copy_map(src, f, n, reinterpret_cast<int16_t*>(out), ch,
                 [](int32_t v) { return int16_t(sat((int64_t(v) + 0x8000) >> 16, -32768, 32767)); });
    } else if (of == OutFormat::S24) {
        copy_map(src, f, n, reinterpret_cast<int32_t*>(out), ch, [](int32_t v) { return v >> 8; });
    } else {
        copy_map(src, f, n, reinterpret_cast<int32_t*>(out), ch, [](int32_t v) { return v; });
    }
}

}

Engine::Engine(Sink* sink, Mixer* mixer) : sink_(sink), mixer_(mixer)
{
    streams_.reserve(kMaxStreams);
}

Engine::~Engine()
{
    stop();
    EqSet* e;
    while (retired_.pop(e))
        delete e;
    delete eq_next_.exchange(nullptr);
    delete eq_out_;
    eq_out_ = nullptr;
    DecodeCmd c;
    while (dec_cmds_.pop(c))
        delete c.queue;
}

bool Engine::start(int rt_priority)
{
    if (started_)
        return true;
    mlock(ring_.data(), ring_.capacity());
    quit_ = false;
    if (mixer_) {
        int r = -1;
        mixer_->get_volume(orig_volume_, r);
        have_mute_ = mixer_->get_mute(orig_mute_);
        mix_started_ = pthread_create(&mix_thread_, nullptr, mixer_main, this) == 0;
    }
    if (pthread_create(&dec_thread_, nullptr, decode_main, this) != 0)
        return false;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    rt_ = false;
    if (rt_priority > 0) {
        sched_param sp{};
        sp.sched_priority = rt_priority;
        pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
        pthread_attr_setschedparam(&attr, &sp);
        rt_ = pthread_create(&out_thread_, &attr, output_main, this) == 0;
    }
    if (!rt_) {
        pthread_attr_destroy(&attr);
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 256 * 1024);
        if (pthread_create(&out_thread_, &attr, output_main, this) != 0) {
            pthread_attr_destroy(&attr);
            quit_ = true;
            pthread_join(dec_thread_, nullptr);
            if (mix_started_)
                pthread_join(mix_thread_, nullptr);
            mix_started_ = false;
            return false;
        }
    }
    pthread_attr_destroy(&attr);
    started_ = true;
    return true;
}

void Engine::stop()
{
    if (!started_)
        return;
    quit_ = true;
    pthread_join(dec_thread_, nullptr);
    pthread_join(out_thread_, nullptr);
    if (mix_started_)
        pthread_join(mix_thread_, nullptr);
    mix_started_ = false;
    if (mixer_) {
        if (orig_volume_ >= 0)
            mixer_->set_volume(std::min(orig_volume_, kSafeVolume));
        if (have_mute_)
            mixer_->set_mute(orig_mute_);
    }
    started_ = false;
}

static void push_cmd(SpscQueue<DecodeCmd, 32>& q, const DecodeCmd& c)
{
    while (!q.push(c))
        sleep_us(1000);
}

void Engine::play(const std::vector<std::string>& queue, uint32_t index)
{
    push_cmd(dec_cmds_, DecodeCmd{DecodeCmd::Play, new std::vector<std::string>(queue), index, 0});
}

void Engine::edit(const std::vector<std::string>& queue, uint32_t current)
{
    push_cmd(dec_cmds_, DecodeCmd{DecodeCmd::Edit, new std::vector<std::string>(queue), current, 0});
}

void Engine::seek(uint64_t frame)
{
    push_cmd(dec_cmds_, DecodeCmd{DecodeCmd::Seek, nullptr, 0, frame});
}

void Engine::set_volume(int value, bool known)
{
    int v = std::max(0, std::min(255, value));
    if (!known)
        v = std::min(v, kSafeVolume);
    OutputCmd c{OutputCmd::Volume, 0, 0, false, v};
    while (!ui_out_.push(c))
        sleep_us(1000);
}

void Engine::free_retired()
{
    EqSet* e;
    while (retired_.pop(e))
        delete e;
}

void Engine::set_eq(EqSet* set)
{
    free_retired();
    delete eq_next_.exchange(set);
}

bool Engine::poll(EngineEvent& ev)
{
    free_retired();
    return events_dec_.pop(ev) || events_out_.pop(ev);
}

uint64_t Engine::position() const
{
    for (;;) {
        uint32_t s0 = pos_seq_.load(std::memory_order_acquire);
        uint32_t lo = pos_lo_.load(std::memory_order_relaxed);
        uint32_t hi = pos_hi_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        uint32_t s1 = pos_seq_.load(std::memory_order_relaxed);
        if (s0 == s1 && !(s0 & 1))
            return uint64_t(hi) << 32 | lo;
    }
}

void* Engine::decode_main(void* self)
{
    static_cast<Engine*>(self)->decode_loop();
    return nullptr;
}

void* Engine::output_main(void* self)
{
    static_cast<Engine*>(self)->output_loop();
    return nullptr;
}

void* Engine::mixer_main(void* self)
{
    static_cast<Engine*>(self)->mixer_loop();
    return nullptr;
}

void Engine::mixer_loop()
{
    int last = -1;
    while (!quit_) {
        int v = mix_want_.load();
        if (v >= 0 && v != last) {
            mixer_->set_volume(v);
            last = v;
        }
        sleep_us(5000);
    }
}

void Engine::decode_loop()
{
    dec_tid_ = thread_id();
    setpriority(PRIO_PROCESS, id_t(dec_tid_.load()), -5);
    std::vector<std::string> queue;
    std::unique_ptr<Decoder> dec;
    uint32_t cur = 0;
    uint32_t gen = 0;
    uint32_t next_gen = 1;
    uint64_t frame = 0;
    std::string next_path;
    bool end_pending = false;
    struct Hist {
        uint32_t gen, track;
    } hist[32] = {};
    uint32_t hn = 0;

    auto drop = [&](uint32_t lo, uint32_t hi, bool flush) {
        OutputCmd c{OutputCmd::Drop, lo, hi, flush, 0};
        while (!dec_out_.push(c) && !quit_)
            sleep_us(1000);
    };
    auto event = [&](EngineEvent::Type t, uint32_t track) {
        EngineEvent ev;
        ev.type = t;
        ev.track = track;
        events_dec_.push(ev);
    };
    auto track_of = [&](uint32_t g, uint32_t& t) {
        for (uint32_t i = 0; i < 32; i++)
            if (hist[i].gen == g && g) {
                t = hist[i].track;
                return true;
            }
        return false;
    };
    auto open_track = [&](uint32_t i, uint64_t at) {
        dec.reset();
        while (i < queue.size()) {
            const std::string& p = queue[i];
            bool ok = (ra_.has_next() && next_path == p) ? ra_.rotate() : ra_.open_current(p);
            next_path.clear();
            if (i + 1 < queue.size() && ra_.open_next(queue[i + 1]))
                next_path = queue[i + 1];
            if (!ok) {
                event(EngineEvent::ReadFailed, i);
                i++;
                continue;
            }
            std::string err;
            dec = make_decoder(ra_.current(), err);
            if (dec && at && !dec->seek(at))
                dec.reset();
            if (!dec) {
                event(EngineEvent::DecodeFailed, i);
                i++;
                at = 0;
                continue;
            }
            cur = i;
            gen = next_gen++;
            hist[hn++ % 32] = Hist{gen, cur};
            frame = at;
            return;
        }
        cur = i;
        end_pending = true;
    };

    while (!quit_) {
        DecodeCmd c;
        while (dec_cmds_.pop(c)) {
            if (c.type == DecodeCmd::Play) {
                queue = std::move(*c.queue);
                delete c.queue;
                dec.reset();
                end_pending = false;
                drop(0, next_gen, true);
                open_track(c.index, 0);
            } else if (c.type == DecodeCmd::Edit) {
                uint32_t keep = written_gen_.load();
                queue = std::move(*c.queue);
                delete c.queue;
                if (!keep) {
                    dec.reset();
                    end_pending = false;
                    drop(0, next_gen, true);
                    open_track(c.index, 0);
                    continue;
                }
                end_pending = false;
                drop(keep + 1, next_gen, false);
                if (dec && gen == keep) {
                    cur = c.index;
                    next_path.clear();
                    if (cur + 1 < queue.size() && ra_.open_next(queue[cur + 1]))
                        next_path = queue[cur + 1];
                } else {
                    open_track(c.index + 1, 0);
                }
            } else if (c.type == DecodeCmd::Seek) {
                uint32_t keep = written_gen_.load();
                uint32_t t = cur;
                if (!track_of(keep, t))
                    t = cur;
                end_pending = false;
                drop(0, next_gen, true);
                if (dec && gen == keep && dec->seek(c.frame)) {
                    gen = next_gen++;
                    hist[hn++ % 32] = Hist{gen, cur};
                    frame = c.frame;
                } else {
                    open_track(t, c.frame);
                }
            }
        }
        read_kib_ = uint32_t(ra_.bytes_read() >> 10);
        read_calls_ = uint32_t(ra_.reads());
        if (end_pending) {
            RecHeader* r = ring_.reserve(0);
            if (!r) {
                sleep_us(2000);
                continue;
            }
            r->kind = REC_END;
            r->gen = next_gen++;
            r->track = cur;
            r->fmt = PcmFormat{};
            r->frames = 0;
            r->start_frame = 0;
            ring_.commit(r);
            end_pending = false;
            continue;
        }
        if (!dec) {
            if (!ra_.pump())
                sleep_us(5000);
            continue;
        }
        const PcmFormat& f = dec->format();
        uint32_t fb = frame_bytes(f);
        uint32_t frames = kChunkBytes / fb;
        RecHeader* r = ring_.reserve(frames * fb);
        if (!r) {
            if (!ra_.pump())
                sleep_us(2000);
            continue;
        }
        int64_t n = dec->read(rec_payload(r), frames);
        if (n <= 0) {
            if (n < 0 || (dec->length() && frame < dec->length()))
                event(EngineEvent::DecodeFailed, cur);
            open_track(cur + 1, 0);
            continue;
        }
        r->kind = REC_DATA;
        r->gen = gen;
        r->track = cur;
        r->fmt = f;
        r->frames = uint32_t(n);
        r->start_frame = frame;
        ring_.commit(r);
        frame += uint64_t(n);
    }
    ra_.close_all();
}

void Engine::post(const EngineEvent& ev)
{
    events_out_.push(ev);
}

void Engine::output_loop()
{
    out_tid_ = thread_id();
    lock_stack();

    std::unique_ptr<int32_t[]> work(new int32_t[kMaxBlock * 2]);
    std::unique_ptr<uint8_t[]> outbuf(new uint8_t[kMaxBlock * 2 * 4]);
    mlock(work.get(), kMaxBlock * 2 * sizeof(int32_t));
    mlock(outbuf.get(), kMaxBlock * 2 * 4);

    struct Range {
        uint32_t lo, hi;
    } drops[kMaxDrops];
    uint32_t ndrops = 0;
    auto dead = [&](uint32_t g) {
        for (uint32_t i = 0; i < ndrops; i++)
            if (g >= drops[i].lo && g < drops[i].hi)
                return true;
        return false;
    };
    auto add_drop = [&](uint32_t lo, uint32_t hi) {
        if (lo >= hi)
            return;
        if (ndrops == kMaxDrops) {
            drops[0].lo = std::min(drops[0].lo, drops[1].lo);
            drops[0].hi = std::max(drops[0].hi, drops[1].hi);
            memmove(&drops[1], &drops[2], sizeof(Range) * (kMaxDrops - 2));
            ndrops--;
        }
        drops[ndrops++] = Range{lo, hi};
    };

    struct Bound {
        uint64_t pos;
        uint64_t start_frame;
        uint32_t gen, track;
        PcmFormat fmt;
    } bounds[kMaxBounds];
    uint32_t nb = 0;
    Bound playing{};
    bool have_playing = false;

    bool open = false;
    PcmFormat fmt{};
    SinkInfo info{};
    uint32_t block = 0;
    uint32_t fill = 0;
    uint64_t written = 0;
    uint32_t last_gen = 0;
    uint32_t consumed = 0;
    uint32_t xr_base = 0;
    bool blk_bypass = true;

    const bool orig_mute = orig_mute_;
    const bool have_mute = have_mute_;
    int vol_target = -1;
    int vol_cur = -1;
    int vol_step = 1;
    bool unmute_pending = false;

    EqSet* eq = nullptr;
    const EqRateRow* row = nullptr;
    EqState eqst;
    eq_reset(eqst);
    EqSet* retire_pending = nullptr;

    bool anchored = false;
    uint64_t a_pos = 0, l_hw = 0;
    double a_sec = 0, l_sec = 0, lag_sum = 0;
    Fit fit_ts, fit_wall;
    uint32_t step_min = 0, step_max = 0;
    StreamStat cur_stat;

    auto publish_pos = [&](uint64_t v) {
        uint32_t s = pos_seq_.load(std::memory_order_relaxed);
        pos_seq_.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        pos_lo_.store(uint32_t(v), std::memory_order_relaxed);
        pos_hi_.store(uint32_t(v >> 32), std::memory_order_relaxed);
        pos_seq_.store(s + 2, std::memory_order_release);
    };

    auto select_row = [&]() {
        row = (eq && eq->active && open) ? eq_row(eq, fmt.rate) : nullptr;
        if (row && row->count == 0 && eq->preamp_q == (1 << kCoefFrac))
            row = nullptr;
    };

    auto close_stat = [&]() {
        if (!open)
            return;
        cur_stat.frames = written;
        cur_stat.xruns = sink_->xruns() - xr_base;
        if (anchored && l_sec > 1.0 && fit_ts.n > 16) {
            cur_stat.seconds = l_sec;
            cur_stat.ppm = (fit_ts.slope() / double(fmt.rate) - 1.0) * 1e6;
            cur_stat.wall_ppm = (fit_wall.slope() / double(fmt.rate) - 1.0) * 1e6;
            cur_stat.tstamp_lag_ms = lag_sum / fit_ts.n * 1e3;
            cur_stat.hw_step_min = step_min;
            cur_stat.hw_step_max = step_max;
            cur_stat.measured = true;
        }
        if (streams_.size() < kMaxStreams)
            streams_.push_back(cur_stat);
    };

    auto ramp_step = [&]() {
        double block_ms = open ? 1000.0 * block / fmt.rate : 20.0;
        int steps = std::max(1, int(kRampMs / std::max(1.0, block_ms)));
        int span = std::abs(vol_target - std::max(0, vol_cur));
        vol_step = std::max(1, (span + steps - 1) / steps);
    };

    auto apply_volume = [&]() {
        if (!mixer_ || vol_target < 0 || vol_cur == vol_target)
            return;
        if (vol_cur < 0)
            vol_cur = 0;
        if (vol_cur < vol_target)
            vol_cur = std::min(vol_target, vol_cur + vol_step);
        else
            vol_cur = std::max(vol_target, vol_cur - vol_step);
        mix_want_ = vol_cur;
    };

    auto update_position = [&]() {
        uint32_t delay = 0;
        timespec ts{};
        if (!sink_->position(delay, ts))
            return;
        uint64_t hw = written > delay ? written - delay : 0;
        while (nb && hw >= bounds[0].pos) {
            playing = bounds[0];
            have_playing = true;
            memmove(&bounds[0], &bounds[1], sizeof(Bound) * (nb - 1));
            nb--;
            play_gen_ = playing.gen;
            play_track_ = playing.track;
            EngineEvent ev;
            ev.type = EngineEvent::Started;
            ev.gen = playing.gen;
            ev.track = playing.track;
            ev.fmt = playing.fmt;
            ev.sink = info;
            post(ev);
        }
        if (have_playing && hw >= playing.pos)
            publish_pos(playing.start_frame + (hw - playing.pos));
        if (ts.tv_sec || ts.tv_nsec) {
            timespec wall;
            clock_gettime(CLOCK_MONOTONIC, &wall);
            if (!anchored && written >= uint64_t(info.buffer) * 4 && hw > 0) {
                anchored = true;
                a_pos = l_hw = hw;
                a_sec = ts_sec(wall);
                fit_ts = Fit{};
                fit_wall = Fit{};
                lag_sum = 0;
                step_min = step_max = 0;
            }
            if (anchored && hw != l_hw) {
                uint32_t step = uint32_t(hw - l_hw);
                step_min = step_min ? std::min(step_min, step) : step;
                step_max = std::max(step_max, step);
                l_hw = hw;
                double y = double(hw - a_pos);
                l_sec = ts_sec(wall) - a_sec;
                fit_wall.add(l_sec, y);
                fit_ts.add(ts_sec(ts) - a_sec, y);
                lag_sum += ts_sec(wall) - ts_sec(ts);
            }
        }
        xruns_ = sink_->xruns();
    };

    auto write_block = [&](uint32_t frames, bool bypass) {
        if (!frames)
            return;
        uint32_t ch = info.channels;
        uint32_t samples = frames * ch;
        int32_t* w = work.get();
        if (!bypass) {
            if (row) {
                if (eq->preamp_q != (1 << kCoefFrac))
                    gain_run(eq->preamp_q, w, samples);
                eq_run(*row, eqst, w, frames, ch);
            }
            if (info.format == OutFormat::S16) {
                int16_t* o = reinterpret_cast<int16_t*>(outbuf.get());
                for (uint32_t i = 0; i < samples; i++)
                    o[i] = int16_t(sat((int64_t(w[i]) + (1 << 10)) >> 11, -32768, 32767));
            } else if (info.format == OutFormat::S24) {
                int32_t* o = reinterpret_cast<int32_t*>(outbuf.get());
                for (uint32_t i = 0; i < samples; i++)
                    o[i] = sat((int64_t(w[i]) + 8) >> 4, -(1 << 23), (1 << 23) - 1);
            } else {
                int32_t* o = reinterpret_cast<int32_t*>(outbuf.get());
                for (uint32_t i = 0; i < samples; i++)
                    o[i] = int32_t(uint32_t(sat(w[i], -(1 << 27), (1 << 27) - 1)) << 4);
            }
        }
        if (silent_)
            memset(outbuf.get(), 0, size_t(samples) * out_bytes(info.format));
        apply_volume();
        sink_->write(outbuf.get(), frames);
        written += frames;
        if (unmute_pending) {
            mixer_->set_mute(orig_mute);
            unmute_pending = false;
        }
        update_position();
    };

    auto drain_close = [&](bool mute_around) {
        if (!open)
            return;
        if (fill) {
            write_block(fill, blk_bypass);
            fill = 0;
        }
        sink_->drain();
        update_position();
        close_stat();
        if (mute_around && mixer_ && have_mute)
            mixer_->set_mute(true);
        sink_->close();
        open = false;
        nb = 0;
        last_gen = 0;
        row = nullptr;
    };

    auto open_stream = [&](const RecHeader* r, bool after_mute) {
        SinkInfo si;
        if (!sink_->open(r->fmt, si)) {
            if (after_mute && mixer_ && have_mute)
                mixer_->set_mute(orig_mute);
            EngineEvent ev;
            ev.type = EngineEvent::OpenFailed;
            ev.gen = r->gen;
            ev.track = r->track;
            ev.fmt = r->fmt;
            post(ev);
            return false;
        }
        info = si;
        fmt = r->fmt;
        block = std::max(1u, std::min(info.period ? info.period : 1024u, kMaxBlock));
        fill = 0;
        written = 0;
        nb = 0;
        last_gen = 0;
        anchored = false;
        xr_base = sink_->xruns();
        cur_stat = StreamStat{};
        cur_stat.fmt = fmt;
        cur_stat.sink = info;
        eq_reset(eqst);
        open = true;
        select_row();
        unmute_pending = after_mute && mixer_ && have_mute;
        if (mixer_ && vol_cur < 0 && vol_target >= 0) {
            vol_cur = 0;
            mix_want_ = 0;
            mixer_->set_volume(0);
            ramp_step();
        }
        EngineEvent ev;
        ev.type = EngineEvent::Opened;
        ev.gen = r->gen;
        ev.track = r->track;
        ev.fmt = fmt;
        ev.sink = info;
        post(ev);
        return true;
    };

    auto handle_drop = [&](const OutputCmd& c) {
        add_drop(c.lo, c.hi);
        if (c.flush) {
            if (open) {
                sink_->flush();
                written = 0;
                fill = 0;
                nb = 0;
                last_gen = 0;
                have_playing = false;
                anchored = false;
                eq_reset(eqst);
            }
            return;
        }
        if (!open)
            return;
        for (uint32_t i = 0; i < nb; i++) {
            if (!dead(bounds[i].gen))
                continue;
            if (bounds[i].pos >= written) {
                fill = uint32_t(bounds[i].pos - written);
            } else {
                uint32_t delay = 0;
                timespec ts{};
                uint64_t hw = sink_->position(delay, ts) && written > delay ? written - delay : 0;
                if (bounds[i].pos > hw) {
                    sink_->flush();
                    for (uint32_t j = 0; j < i; j++)
                        bounds[j].pos = bounds[j].pos > written ? bounds[j].pos - written : 0;
                    written = 0;
                    anchored = false;
                }
            }
            nb = i;
            if (last_gen && dead(last_gen))
                last_gen = nb ? bounds[nb - 1].gen : (have_playing ? playing.gen : 0);
            break;
        }
    };

    while (!quit_) {
        OutputCmd oc;
        while (ui_out_.pop(oc)) {
            if (oc.type == OutputCmd::Volume) {
                vol_target = oc.value;
                ramp_step();
            }
        }
        if (EqSet* n = eq_next_.exchange(nullptr)) {
            if (retire_pending) {
                if (retired_.push(retire_pending))
                    retire_pending = nullptr;
            }
            if (eq) {
                if (!retired_.push(eq))
                    retire_pending = eq;
            }
            eq = n;
            eq_out_ = n;
            select_row();
        } else if (retire_pending && retired_.push(retire_pending)) {
            retire_pending = nullptr;
        }

        const RecHeader* r = ring_.peek();
        bool got_cmd = false;
        while (dec_out_.pop(oc)) {
            handle_drop(oc);
            got_cmd = true;
        }
        if (got_cmd)
            r = ring_.peek();
        if (!r) {
            sleep_us(open ? 1000 : 5000);
            continue;
        }
        if (dead(r->gen)) {
            ring_.release();
            consumed = 0;
            continue;
        }
        if (r->kind == REC_END) {
            EngineEvent ev;
            ev.type = EngineEvent::Ended;
            ev.gen = r->gen;
            drain_close(false);
            ring_.release();
            consumed = 0;
            post(ev);
            continue;
        }
        if (open && !joinable(fmt, r->fmt)) {
            drain_close(true);
            if (!open_stream(r, true)) {
                add_drop(r->gen, r->gen + 1);
                continue;
            }
        } else if (!open) {
            if (!open_stream(r, false)) {
                add_drop(r->gen, r->gen + 1);
                continue;
            }
        }
        if (r->gen != last_gen) {
            if (nb == kMaxBounds) {
                memmove(&bounds[0], &bounds[1], sizeof(Bound) * (kMaxBounds - 1));
                nb--;
            }
            bounds[nb++] = Bound{written + fill, r->start_frame + consumed, r->gen, r->track, r->fmt};
            last_gen = r->gen;
            written_gen_ = r->gen;
        }
        uint32_t n = std::min(block - fill, r->frames - consumed);
        uint32_t ch = info.channels;
        const uint8_t* src = rec_payload(r) + size_t(consumed) * frame_bytes(r->fmt);
        if (fill == 0)
            blk_bypass = row == nullptr;
        if (blk_bypass)
            copy_out(src, r->fmt, n, outbuf.get() + size_t(fill) * ch * out_bytes(info.format), info.format, ch);
        else
            copy_work(src, r->fmt, n, work.get() + size_t(fill) * ch, ch);
        fill += n;
        consumed += n;
        if (consumed >= r->frames) {
            ring_.release();
            consumed = 0;
        }
        if (fill == block) {
            uint32_t b = fill;
            fill = 0;
            write_block(b, blk_bypass);
        }
    }

    if (open) {
        if (mixer_) {
            mix_want_ = 0;
            mixer_->set_volume(0);
        }
        close_stat();
        sink_->flush();
        sink_->close();
        open = false;
    }
    if (retire_pending)
        retired_.push(retire_pending);
}

}
