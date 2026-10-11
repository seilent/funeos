#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>
#include "alsa.h"
#include "engine.h"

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

const char* out_name(OutFormat f)
{
    return f == OutFormat::S16 ? "S16_LE" : f == OutFormat::S24 ? "S24_LE" : "S32_LE";
}

void usage()
{
    fprintf(stderr, "usage: funeos-play FILE... [--vol N] [--eq FILE] [--seconds S] [--silent] [--params]\n");
}

}

int main(int argc, char** argv)
{
    std::vector<std::string> files;
    int vol = -1;
    const char* eqfile = nullptr;
    double seconds = 0;
    bool params = false;
    bool silent = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--vol") && i + 1 < argc)
            vol = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--eq") && i + 1 < argc)
            eqfile = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--params"))
            params = true;
        else if (!strcmp(argv[i], "--silent"))
            silent = true;
        else if (argv[i][0] == '-') {
            usage();
            return 2;
        } else
            files.push_back(argv[i]);
    }
    AlsaSink sink(0, 0);
    if (params) {
        printf("%s\n", sink.params().c_str());
        if (files.empty())
            return 0;
    }
    if (files.empty()) {
        usage();
        return 2;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_toggle);

    AlsaMixer mixer(0);
    Mixer* mx = mixer.ok() ? &mixer : nullptr;
    int l = -1, r = -1;
    bool mute = false;
    if (mx) {
        mx->get_volume(l, r);
        mx->get_mute(mute);
        printf("mixer left %d right %d mute %s\n", l, r, mute ? "on" : "off");
    } else {
        printf("mixer unavailable\n");
    }

    Engine eng(&sink, mx);
    eng.set_silent(silent);
    if (silent)
        printf("output forced to digital silence\n");
    if (eqfile) {
        EqProfile prof;
        std::vector<std::string> log;
        bool ok = load_autoeq(eqfile, prof, &log);
        for (const std::string& s : log)
            printf("eq: %s\n", s.c_str());
        if (!ok) {
            fprintf(stderr, "eq: %s rejected\n", eqfile);
            return 1;
        }
        printf("eq: preamp %.1f dB\n", prof.preamp);
        eng.set_eq(build_eq_set(&prof));
    }
    if (vol >= 0)
        eng.set_volume(vol, true);
    else if (l >= 0)
        eng.set_volume(l, false);
    if (!eng.start(10)) {
        fprintf(stderr, "engine start failed\n");
        return 1;
    }
    printf("output thread %s\n", eng.rt() ? "SCHED_FIFO 10" : "SCHED_OTHER (no rt permission)");
    TaskStat p0;
    read_stat("/proc/self/stat", p0);
    double t0 = now_sec();
    eng.play(files, 0);

    double last_print = t0;
    bool ended = false;
    uint32_t cur_rate = 0;
    while (!g_stop && !ended) {
        EngineEvent ev;
        while (eng.poll(ev)) {
            switch (ev.type) {
            case EngineEvent::Opened:
                cur_rate = ev.fmt.rate;
                printf("open rate %u in %u bit %u ch out %s %u ch period %u buffer %u\n", ev.fmt.rate, ev.fmt.bits,
                       ev.fmt.channels, out_name(ev.sink.format), ev.sink.channels, ev.sink.period, ev.sink.buffer);
                break;
            case EngineEvent::OpenFailed:
                printf("rejected rate %u in %u bit %u ch: %s\n", ev.fmt.rate, ev.fmt.bits, ev.fmt.channels,
                       sink.error().c_str());
                break;
            case EngineEvent::Started:
                printf("track %u %s at %.3f s\n", ev.track, files[ev.track].c_str(), now_sec() - t0);
                break;
            case EngineEvent::Ended:
                ended = true;
                break;
            case EngineEvent::Decoding:
                break;
            case EngineEvent::DecodeFailed:
                printf("decode failed: %s\n", files[ev.track].c_str());
                break;
            case EngineEvent::ReadFailed:
                printf("read failed: %s\n", files[ev.track].c_str());
                break;
            }
        }
        if (g_toggle) {
            g_toggle = 0;
            if (eng.paused())
                eng.resume();
            else
                eng.pause();
            printf("%s at %.3f s\n", eng.paused() ? "paused" : "resumed", now_sec() - t0);
        }
        double t = now_sec();
        if (seconds > 0 && t - t0 >= seconds)
            break;
        if (t - last_print >= 5) {
            last_print = t;
            printf("t %.0f s track %u pos %.2f s xruns %u\n", t - t0, eng.playing_track(),
                   cur_rate ? double(eng.position()) / cur_rate : 0.0, eng.xruns());
        }
        usleep(20000);
    }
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
    }
    printf("RESULT wall %.1f s xruns %u cpu %.1f%% decode %.1f%% output %.1f%% output majflt %lu read %u KiB in %u reads\n",
           wall, eng.xruns(), 100.0 * double(p1.utime + p1.stime - p0.utime - p0.stime) / hz / wall,
           100.0 * double(dec.utime + dec.stime) / hz / wall, 100.0 * double(out.utime + out.stime) / hz / wall,
           out.majflt, eng.read_kib(), eng.read_calls());
    if (mx) {
        mx->get_volume(l, r);
        mx->get_mute(mute);
        printf("mixer after left %d right %d mute %s\n", l, r, mute ? "on" : "off");
    }
    return 0;
}
