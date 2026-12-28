#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include "alsa.h"
#include "decoder.h"
#include "engine.h"
#include "jack.h"
#include "jackext.h"
#include "queue.h"
#include "session.h"
#include "state.h"

using namespace fa;

namespace {

volatile sig_atomic_t g_stop = 0;
volatile sig_atomic_t g_toggle = 0;

void on_signal(int)
{
    g_stop = 1;
}

void on_toggle(int)
{
    g_toggle = 1;
}

double now_sec()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

struct TaskStat {
    unsigned long utime = 0, stime = 0, majflt = 0, minflt = 0;
};

bool read_stat(const char* path, TaskStat& s)
{
    FILE* f = fopen(path, "r");
    if (!f)
        return false;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char* p = strrchr(buf, ')');
    if (!p)
        return false;
    unsigned long v[16] = {};
    int i = 0;
    char* save = nullptr;
    for (char* t = strtok_r(p + 2, " ", &save); t && i < 16; t = strtok_r(nullptr, " ", &save), i++)
        v[i] = strtoul(t, nullptr, 10);
    s.minflt = v[7];
    s.majflt = v[9];
    s.utime = v[11];
    s.stime = v[12];
    return true;
}

bool task_stat(int tid, TaskStat& s)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    return read_stat(path, s);
}

bool load_stage(const char* path, EqProfile& out)
{
    std::vector<std::string> log;
    std::string text;
    FILE* f = fopen(path, "rb");
    bool read = f != nullptr;
    if (f) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (1u << 20))
            text.append(buf, n);
        fclose(f);
    }
    std::vector<double> fq, gn;
    bool ok = read && parse_autoeq(text, out, &log);
    if (read && !ok && parse_graphiceq(text, fq, gn, nullptr)) {
        EqFitOptions opt;
        opt.budget_ms = INT_MAX;
        EqFitStats st;
        ok = fit_graphiceq(fq, gn, out, opt, &st) == EqFitEnd::Done;
        printf("eq: %s fitted in %d iterations, %.2f dB rms\n", path, st.iterations, st.rms);
        log.clear();
    }
    for (const std::string& m : log)
        printf("eq: %s\n", m.c_str());
    return ok;
}

bool graphic_stage(const char* s, EqProfile& out)
{
    out = EqProfile{};
    const char* p = s;
    for (int i = 0; i < kEqStageBands; i++) {
        char* end = nullptr;
        double g = strtod(p, &end);
        if (end == p || !(g >= -24 && g <= 12))
            return false;
        out.bands[i] = EqBand{BandType::MatchedPeak, 31.25 * pow(2.0, i), g, 0.92};
        p = end;
        if (i + 1 < kEqStageBands && *p++ != ',')
            return false;
    }
    if (*p)
        return false;
    double peak = eq_boost_peak(out);
    out.preamp = peak > 0 ? -std::ceil((peak + 0.05) * 10) / 10 : 0;
    out.auto_preamp = true;
    return true;
}

EqSet* build_set(const EqProfile& both, const EqProfile* alone)
{
    double t = now_sec();
    EqSet* set = build_eq_set(&both, alone);
    printf("EQSET built in %.1f ms", (now_sec() - t) * 1000);
    for (uint32_t rate : {352800u, 384000u}) {
        const EqRateRow* r = eq_row(set, rate);
        printf(", %u low %d %s", rate, eq_split_low(set, both, rate), r && r->split ? "split" : "whole");
    }
    printf("\n");
    return set;
}

struct Swap {
    uint64_t at = 0;
    const char* file = nullptr;
    EqProfile both, alone;
};

const char* out_name(OutFormat f)
{
    return f == OutFormat::S16 ? "S16_LE" : f == OutFormat::S24 ? "S24_LE" : "S32_LE";
}

void usage()
{
    fprintf(stderr, "usage: funeos-play FILE... [--vol N] [--eq FILE | --graphic G1,...,G10] [--correction FILE]\n"
                    "       [--seconds S] [--silent] [--tap [--tapfile PATH]] [--dop] [--batch] [--params]\n"
                    "       [--shuffle] [--repeat off|all|one] [--seed N] [--state DIR] [--jack PATH] [--crossfade MS]\n"
                    "       [--period N] [--periods C] [--at PCT] [--skip S] [--speed PCT] [--exact]\n"
                    "       [--swap FRAME FILE] [--eqoff FRAME] [--quiet FRAME] [--cut FRAME]\n");
    if constexpr (fd::board::kLpaIdleWake)
        fprintf(stderr, "       [--deep]\n");
}

}

int main(int argc, char** argv)
{
    std::vector<std::string> files;
    int vol = -1;
    const char* eqfile = nullptr;
    const char* earfile = nullptr;
    const char* graphic = nullptr;
    const char* statedir = nullptr;
    constexpr bool extcon_jack = fd::board::kJackKind == fd::board::JackKind::Extcon;
    const char* jack = extcon_jack ? fd::board::kJackExtcon : fd::board::kJackSwitch;
    double seconds = 0;
    double at_pct = -1, skip_s = 0;
    uint32_t speed = kStretchUnity;
    uint32_t crossfade = 0;
    SinkRequest req;
    bool params = false;
    bool silent = false;
    bool tap = false;
    const char* tapfile = nullptr;
    bool dop = false;
    bool batch = false;
    bool exact = false;
    bool deep = false;
    int tapch = -1;
    bool nocap = false;
    std::vector<Swap> swaps;
    uint64_t quiet_at = 0, cut_at = 0;
    bool shuffle = false;
    Repeat repeat = Repeat::Off;
    uint32_t seed = uint32_t(time(nullptr));
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--vol") && i + 1 < argc)
            vol = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--eq") && i + 1 < argc)
            eqfile = argv[++i];
        else if (!strcmp(argv[i], "--correction") && i + 1 < argc)
            earfile = argv[++i];
        else if (!strcmp(argv[i], "--graphic") && i + 1 < argc)
            graphic = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--at") && i + 1 < argc)
            at_pct = atof(argv[++i]);
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc)
            skip_s = atof(argv[++i]);
        else if (!strcmp(argv[i], "--speed") && i + 1 < argc) {
            speed = uint32_t(atoi(argv[++i]));
            if (speed < kStretchMin || speed > kStretchMax) {
                usage();
                return 2;
            }
        } else if (!strcmp(argv[i], "--state") && i + 1 < argc)
            statedir = argv[++i];
        else if (!strcmp(argv[i], "--jack") && i + 1 < argc)
            jack = argv[++i];
        else if (!strcmp(argv[i], "--crossfade") && i + 1 < argc)
            crossfade = uint32_t(strtoul(argv[++i], nullptr, 10));
        else if (!strcmp(argv[i], "--period") && i + 1 < argc)
            req.period = uint32_t(strtoul(argv[++i], nullptr, 10));
        else if (!strcmp(argv[i], "--periods") && i + 1 < argc)
            req.count = uint32_t(strtoul(argv[++i], nullptr, 10));
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc)
            seed = uint32_t(strtoul(argv[++i], nullptr, 10));
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) {
            const char* m = argv[++i];
            repeat = !strcmp(m, "all") ? Repeat::All : !strcmp(m, "one") ? Repeat::One : Repeat::Off;
        } else if (!strcmp(argv[i], "--shuffle"))
            shuffle = true;
        else if (!strcmp(argv[i], "--params"))
            params = true;
        else if (!strcmp(argv[i], "--silent"))
            silent = true;
        else if (!strcmp(argv[i], "--tap"))
            tap = true;
        else if (!strcmp(argv[i], "--tapfile") && i + 1 < argc)
            tapfile = argv[++i];
        else if (!strcmp(argv[i], "--dop"))
            dop = true;
        else if (!strcmp(argv[i], "--batch"))
            batch = true;
        else if (!strcmp(argv[i], "--exact"))
            exact = true;
        else if (fd::board::kLpaIdleWake && !strcmp(argv[i], "--deep"))
            deep = true;
        else if (!strcmp(argv[i], "--nocap"))
            nocap = true;
        else if (!strcmp(argv[i], "--tapch") && i + 1 < argc)
            tapch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--swap") && i + 2 < argc) {
            Swap s;
            s.at = strtoull(argv[++i], nullptr, 10);
            s.file = argv[++i];
            swaps.push_back(s);
        } else if (!strcmp(argv[i], "--quiet") && i + 1 < argc) {
            quiet_at = strtoull(argv[++i], nullptr, 10);
        } else if (!strcmp(argv[i], "--cut") && i + 1 < argc) {
            cut_at = strtoull(argv[++i], nullptr, 10);
        } else if (!strcmp(argv[i], "--eqoff") && i + 1 < argc) {
            Swap s;
            s.at = strtoull(argv[++i], nullptr, 10);
            swaps.push_back(s);
        } else if (argv[i][0] == '-') {
            usage();
            return 2;
        } else
            files.push_back(argv[i]);
    }
    if (!fd::board::kPcmCleared) {
        fprintf(stderr, "funeos-play: no pcm on %s before its silent checks\n", fd::board::kName);
        return 1;
    }
    AlsaSink sink(fd::board::kPcmCard, fd::board::kPcmDevice);
    if (params) {
        printf("%s\n", sink.params().c_str());
        if (files.empty() && !statedir)
            return 0;
    }
    PlayState restored;
    bool have_state = false;
    if (statedir) {
        clean_tmp(statedir);
        have_state = files.empty() && load_state(statedir, restored);
        if (have_state)
            printf("state: %zu tracks, index %u, position %llu\n", restored.rows.size(), restored.index,
                   (unsigned long long)restored.position);
    }
    if (files.empty() && !have_state) {
        usage();
        return 2;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_toggle);

    BoardMixer mixer(fd::board::kPcmCard);
    Mixer* mx = mixer.ok() ? &mixer : nullptr;
    int l = -1, r = -1;
    bool mute = false;
    if (mx) {
        bool read = mx->get_volume(l, r);
        mx->get_mute(mute);
        if (read)
            printf("mixer left %d right %d mute %s\n", l, r, mute ? "on" : "off");
        else
            printf("mixer volume unread, start at %d\n", kSafeVolume);
    } else {
        printf("mixer unavailable\n");
        if (fd::board::kMixerStrict)
            return 1;
    }

    std::conditional_t<extcon_jack, ExtconJack, Headset> headset;
    bool have_jack = headset.open(jack);
    if (have_jack)
        printf("headset %d, %s\n", headset.state(), headset.fd() < 0 ? "polled" : "uevents");
    auto jack_read = [&]() {
        return headset.state() > 0 ? JackRead::In : headset.state() == 0 ? JackRead::Out : JackRead::Unknown;
    };

    Engine eng(&sink, mx);
    eng.set_silent(silent);
    eng.set_tap(tap);
    eng.set_dop(dop);
    eng.set_refill_batch(batch);
    if (dop && !fd::board::kDop)
        printf("dop: not on %s, dsd plays as pcm\n", fd::board::kName);
    eng.set_crossfade(crossfade);
    eng.set_sink_request(req);
    eng.set_run_ahead_ms(fd::board::kRunAheadMs);
    eng.set_out_pace(fd::board::kOutPace);
    eng.set_rt_required(fd::board::kRtGrant);
    if (have_jack && fd::board::kPcmNeedsJack)
        eng.set_jack(jack_read());
    if (silent)
        printf("output forced to digital silence\n");
    if ((eqfile && graphic) || (tapfile && !tap) || (tapch != -1 && (!tapfile || tapch < 0 || tapch > 1)) ||
        (!swaps.empty() && !eqfile && !earfile && !graphic)) {
        usage();
        return 2;
    }
    int tf = tapfile ? open(tapfile, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    if (tapfile && tf < 0) {
        fprintf(stderr, "tapfile: open of %s failed: %s\n", tapfile, strerror(errno));
        return 1;
    }
    if (eqfile || earfile || graphic) {
        EqProfile prof[2];
        const char* paths[2] = {earfile, eqfile};
        for (int i = 0; i < 2; i++) {
            if (paths[i] && !load_stage(paths[i], prof[i])) {
                fprintf(stderr, "eq: %s rejected\n", paths[i]);
                return 1;
            }
        }
        if (graphic && !graphic_stage(graphic, prof[1])) {
            fprintf(stderr, "eq: --graphic %s rejected, want 10 gains from -24 to 12 dB\n", graphic);
            return 1;
        }
        bool user = eqfile || graphic;
        EqProfile both, alone;
        combine_eq(earfile ? &prof[0] : nullptr, user ? &prof[1] : nullptr, both);
        combine_eq(earfile ? &prof[0] : nullptr, nullptr, alone);
        EqSet* set = build_set(both, earfile && user ? &alone : nullptr);
        for (Swap& s : swaps) {
            if (!s.file)
                continue;
            EqProfile stage;
            if (!load_stage(s.file, stage)) {
                fprintf(stderr, "eq: %s rejected\n", s.file);
                return 1;
            }
            combine_eq(earfile ? &prof[0] : nullptr, &stage, s.both);
            s.alone = alone;
        }
        printf("eq: preamp %.1f dB\n", both.preamp);
        printf("eq: loudness %.2f dB\n", eq_loudness(*eq_row(set, 352800), both.preamp));
        eng.set_eq(set);
    }
    if (nocap)
        eng.uncap_eq();
    if (vol >= 0)
        eng.set_volume(vol, true);
    else if (l >= 0)
        eng.set_volume(l, false);
    std::vector<uint8_t> keep;
    if (tapfile) {
        keep.assign(size_t(16) << 20, 0);
        if (mlock(keep.data(), keep.size()) != 0) {
            fprintf(stderr, "tapfile: mlock of %zu bytes failed: %s\n", keep.size(), strerror(errno));
            return 1;
        }
        eng.set_tap_keep(keep.data(), keep.size());
        if (tapch >= 0) {
            eng.set_tap_ch(tapch);
            printf("TAPCH %d\n", tapch);
        }
    }
    sigset_t async;
    sigemptyset(&async);
    for (int sig : {SIGINT, SIGTERM, SIGHUP, SIGUSR1})
        sigaddset(&async, sig);
    pthread_sigmask(SIG_BLOCK, &async, nullptr);
    bool up = eng.start(10);
    pthread_sigmask(SIG_UNBLOCK, &async, nullptr);
    if (!up) {
        fprintf(stderr, "engine start failed\n");
        return 1;
    }
    if (deep)
        eng.set_long_buffer(true);
    printf("output thread %s, locked %zu KiB, rt section %zu KiB\n", eng.rt() ? "SCHED_FIFO 10" : "SCHED_OTHER (no rt permission)",
           eng.locked_bytes() >> 10, eng.rt_bytes() >> 10);
    TaskStat p0;
    read_stat("/proc/self/stat", p0);
    double t0 = now_sec();
    PlayQueue queue(seed);
    Session session(&eng, &queue);
    session.set_speed([speed](uint32_t) { return speed; });
    uint64_t at_frame = 0;
    uint32_t at_rate = 0;
    if (at_pct >= 0 && !files.empty()) {
        double o0 = now_sec();
        ReadAhead ra;
        std::string err;
        std::unique_ptr<Decoder> d = ra.open_current(files[0]) ? make_decoder(ra.current(), err) : nullptr;
        if (!d) {
            fprintf(stderr, "funeos-play: %s: %s\n", files[0].c_str(), err.empty() ? "open failed" : err.c_str());
            eng.stop();
            return 1;
        }
        at_rate = d->format().rate;
        at_frame = uint64_t(double(d->length()) * std::min(at_pct, 100.0) / 100.0);
        printf("open %.1f ms, length %llu at %u Hz, start at %llu\n", (now_sec() - o0) * 1000,
               (unsigned long long)d->length(), at_rate, (unsigned long long)at_frame);
    }
    double seek_t = -1, skip_t = -1, skip_due = -1;
    bool skipped = false;
    if (have_state) {
        session.restore(std::move(restored), exact);
        session.set_exact([exact](uint32_t) { return exact; });
        if (exact)
            session.play_slot(queue.current_slot(), session.position(), false, session.position_rate());
    } else {
        queue.set(files, 0, shuffle);
        queue.set_repeat(repeat);
        session.set_exact([exact](uint32_t) { return exact; });
        seek_t = at_pct >= 0 ? now_sec() : -1;
        session.play_slot(0, at_frame, false, at_rate);
    }

    size_t next_swap = 0;
    uint32_t saved_rev = queue.rev() - 1;
    double last_print = t0, last_save = t0, last_jack = t0;
    uint32_t cur_rate = 0;
    auto save = [&]() {
        if (!statedir)
            return;
        PlayState st = session.snapshot();
        if (st.rev != saved_rev && save_queue(statedir, st))
            saved_rev = st.rev;
        if (!save_state(statedir, st))
            printf("state: write failed\n");
        last_save = now_sec();
    };
    auto path_of = [&](uint32_t key) -> std::string {
        int row = queue.row_of_key(key);
        return row < 0 ? "?" : std::string(queue.path(uint32_t(row)));
    };
    save();
    while (!g_stop && session.status() != Session::Status::Stopped) {
        EngineEvent ev;
        while (eng.poll(ev)) {
            session.handle(ev);
            switch (ev.type) {
            case EngineEvent::Opened:
                cur_rate = ev.fmt.rate;
                printf("open rate %u in %u bit %u ch out %s %u ch period %u buffer %u", ev.fmt.rate, ev.fmt.bits,
                       ev.fmt.channels, out_name(ev.sink.format), ev.sink.channels, ev.sink.period, ev.sink.buffer);
                if (ev.fmt.pad & kDopFlag)
                    printf(" dop trim %d", eng.dop_stream_trim());
                printf("\n");
                break;
            case EngineEvent::OpenFailed:
                printf("rejected rate %u in %u bit %u ch: %s\n", ev.fmt.rate, ev.fmt.bits, ev.fmt.channels,
                       sink.error());
                break;
            case EngineEvent::Started:
                cur_rate = ev.fmt.rate;
                printf("track %u %s at %.3f s\n", queue.current_slot(), path_of(ev.track).c_str(), now_sec() - t0);
                if (speed != kStretchUnity)
                    printf("applied speed %u\n", ev.speed);
                if (seek_t >= 0) {
                    printf("seek %.0f ms to first frame\n", (now_sec() - seek_t) * 1000);
                    seek_t = -1;
                }
                if (skip_t >= 0) {
                    printf("skip %.0f ms to first frame\n", (now_sec() - skip_t) * 1000);
                    skip_t = -1;
                } else if (skip_s > 0 && !skipped && skip_due < 0) {
                    skip_due = now_sec() + 2;
                }
                save();
                break;
            case EngineEvent::SinkLost:
                printf("sink lost: %s\n", lost_why_name(ev.token));
                break;
            case EngineEvent::Ended:
            case EngineEvent::LiveEnded:
            case EngineEvent::LaneEnded:
            case EngineEvent::LiveDelay:
            case EngineEvent::Decoding:
            case EngineEvent::Buffering:
            case EngineEvent::BufferingEnd:
            case EngineEvent::StallTimeout:
            case EngineEvent::Parked:
            case EngineEvent::Drained:
            case EngineEvent::Reopened:
            case EngineEvent::Retuned:
                break;
            case EngineEvent::DecodeFailed:
                printf("decode failed: %s\n", path_of(ev.track).c_str());
                break;
            case EngineEvent::ReadFailed:
                printf("read failed: %s\n", path_of(ev.track).c_str());
                break;
            case EngineEvent::LpaWake:
                if (ev.fresh) {
                    printf("lpa idle wait overslept %u ms, %u queued\n", ev.token, ev.track);
                    break;
                }
                printf("lpa wake after %u ms asleep, first step %u ms later, hw +%llu, %u queued\n", ev.token, ev.delay,
                       (unsigned long long)ev.frame, ev.track);
                break;
            case EngineEvent::LpaGuard:
                printf("lpa guard window, %u rebases, closed by %s after %u ms, lead %lld ms, main %u ms\n", ev.token,
                       ev.fresh ? "hw" : "time", ev.ms, (long long)int64_t(ev.frame), ev.delay);
                break;
            case EngineEvent::LpaTrace: {
                char line[320];
                if (lpa_trace_line(ev, line, sizeof line))
                    printf("%s\n", line);
                break;
            }
            }
        }
        if (g_toggle) {
            g_toggle = 0;
            session.toggle();
            printf("%s at %.3f s\n", eng.paused() ? "paused" : "resumed", now_sec() - t0);
            save();
        }
        double t = now_sec();
        bool jack_changed = false;
        int tick_ms = quiet_at || cut_at ? 2 : 20;
        if (have_jack && headset.fd() >= 0) {
            pollfd pfd{headset.fd(), POLLIN, 0};
            if (poll(&pfd, 1, tick_ms) > 0)
                jack_changed = headset.handle();
        } else {
            usleep(tick_ms * 1000);
        }
        if (have_jack && t - last_jack >= 1) {
            last_jack = t;
            jack_changed |= headset.reread();
        }
        if (jack_changed) {
            printf("headset %d at %.3f s\n", headset.state(), now_sec() - t0);
            if (fd::board::kPcmNeedsJack)
                eng.set_jack(jack_read());
            if (headset.state() == 0 && session.status() == Session::Status::Playing) {
                session.pause();
                printf("paused on unplug\n");
                save();
            }
        }
        if (!skipped && skip_due >= 0 && t >= skip_due && session.status() == Session::Status::Playing) {
            skipped = true;
            skip_t = now_sec();
            session.seek(session.position() + uint64_t(skip_s * cur_rate), cur_rate);
        }
        while (next_swap < swaps.size() && session.status() == Session::Status::Playing &&
               session.position() >= swaps[next_swap].at) {
            const Swap& s = swaps[next_swap++];
            printf("SWAP %s at %llu\n", s.file ? s.file : "eq off", (unsigned long long)session.position());
            eng.set_eq(s.file ? build_set(s.both, earfile ? &s.alone : nullptr) : build_eq_set(nullptr));
        }
        if (quiet_at && session.status() == Session::Status::Playing && session.position() >= quiet_at) {
            printf("QUIET at %llu\n", (unsigned long long)session.position());
            eng.quiet();
            quiet_at = 0;
        }
        if (cut_at && session.status() == Session::Status::Playing && session.position() >= cut_at) {
            printf("CUT at %llu\n", (unsigned long long)session.position());
            while (queue.count() > queue.current_slot() + 1)
                queue.remove_slot(queue.count() - 1);
            session.requeue();
            cut_at = 0;
        }
        if (seconds > 0 && t - t0 >= seconds)
            break;
        if (session.status() == Session::Status::Playing && t - last_save >= 60)
            save();
        if (t - last_print >= 5) {
            last_print = t;
            printf("t %.0f s track %u pos %.2f s xruns %u\n", t - t0, queue.current_slot(),
                   cur_rate ? double(session.position()) / cur_rate : 0.0, eng.xruns());
        }
    }
    save();
    double wall = now_sec() - t0;
    TaskStat dec{}, out{};
    task_stat(eng.decode_tid(), dec);
    task_stat(eng.output_tid(), out);
    TaskStat p1;
    read_stat("/proc/self/stat", p1);
    eng.stop();

    double hz = double(sysconf(_SC_CLK_TCK));
    for (const StreamStat& s : eng.streams()) {
        printf("RATE %u in %u bit out %s period %u buffer %u frames %llu xruns %u", s.fmt.rate, s.fmt.bits,
               out_name(s.sink.format), s.sink.period, s.sink.buffer, (unsigned long long)s.frames, s.xruns);
        if (s.measured)
            printf(" drift %.1f ppm wall %.1f ppm over %.1f s tstamp lag %.1f ms hw step %u to %u\n", s.ppm,
                   s.wall_ppm, s.seconds, s.tstamp_lag_ms, s.hw_step_min, s.hw_step_max);
        else
            printf(" drift unmeasured\n");
        if (s.tapped) {
            printf("TAP rate %u frames %llu md5 ", s.fmt.rate, (unsigned long long)s.frames);
            for (uint8_t b : s.tap)
                printf("%02x", b);
            if (s.dsp_frames && s.peak)
                printf(" peak %.2f dBFS clips %llu sat %llu dsp %llu", 20 * std::log10(double(s.peak) / (1 << 27)),
                       (unsigned long long)s.clips, (unsigned long long)s.sat, (unsigned long long)s.dsp_frames);
            else if (s.dsp_frames)
                printf(" peak silent clips 0 sat 0 dsp %llu", (unsigned long long)s.dsp_frames);
            else
                printf(" peak none");
            printf(" rerenders %u\n", s.rerenders);
        }
    }
    if (tapfile) {
        size_t n = eng.tap_kept();
        FILE* f = fdopen(tf, "wb");
        if (!f)
            close(tf);
        bool wrote = f && fwrite(keep.data(), 1, n, f) == n;
        wrote = f && fclose(f) == 0 && wrote;
        printf("TAPFILE %s bytes %zu%s\n", tapfile, n, wrote ? "" : " write failed");
        if (!wrote)
            return 1;
    }
    uint32_t cap = eng.eq_capped();
    if (cap && eq_cap_dsd(cap))
        printf("eq capped at %u Hz dsd%d: %s\n", eq_cap_rate(cap), 32 << eq_cap_dsd(cap),
               (cap & 3) == 1 ? "correction stage only" : "no eq");
    else if (cap)
        printf("eq capped at %u Hz: %s\n", eq_cap_rate(cap), (cap & 3) == 1 ? "correction stage only" : "no eq");
#ifdef FD_LPA_FALLS
    printf("RESULT wall %.1f s xruns %u cpu %.1f%% decode %.1f%% output %.1f%% output majflt %lu read %u KiB in %u reads\n",
           wall, eng.xruns(), 100.0 * double(p1.utime + p1.stime - p0.utime - p0.stime) / hz / wall,
           100.0 * double(dec.utime + dec.stime) / hz / wall, 100.0 * double(out.utime + out.stime) / hz / wall,
           out.majflt, eng.read_kib(), eng.read_calls());
#else
    WaitStats ow = eng.wait_stats(EngineThread::Output);
    printf("RESULT wall %.1f s xruns %u cpu %.1f%% decode %.1f%% output %.1f%% output majflt %lu"
           " read %u KiB in %u reads output waits %u timeouts %u\n",
           wall, eng.xruns(), 100.0 * double(p1.utime + p1.stime - p0.utime - p0.stime) / hz / wall,
           100.0 * double(dec.utime + dec.stime) / hz / wall, 100.0 * double(out.utime + out.stime) / hz / wall,
           out.majflt, eng.read_kib(), eng.read_calls(), ow.waits, ow.timeouts);
#endif
    if (mx && mx->get_volume(l, r)) {
        mx->get_mute(mute);
        printf("mixer after left %d right %d mute %s\n", l, r, mute ? "on" : "off");
    }
    return 0;
}
