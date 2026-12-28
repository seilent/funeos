#include "uirt.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <system_error>
#include <unistd.h>

#include "../core/log.h"
#include "../core/prof.h"

namespace fd {

namespace {

std::atomic<UiRt*> g_rt{nullptr};

int64_t ts_ns(const timespec& t) { return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec; }

timespec ns_ts(int64_t ns) { return timespec{time_t(ns / 1000000000), long(ns % 1000000000)}; }

int real_set(void* c, int who, int policy, int level)
{
    UiRt::Real* r = static_cast<UiRt::Real*>(c);
    if (who != kUiWho)
        return r->present.set ? r->present.set(r->present.p, policy, level) : 0;
    sched_param sp{};
    sp.sched_priority = level;
    return syscall(SYS_sched_setscheduler, r->tid, policy, &sp) == 0 ? 0 : errno;
}

int real_get(void* c, int who)
{
    UiRt::Real* r = static_cast<UiRt::Real*>(c);
    if (who != kUiWho)
        return r->present.get ? r->present.get(r->present.p) : -ESRCH;
    long v = syscall(SYS_sched_getscheduler, r->tid);
    return v < 0 ? -errno : int(v);
}

int64_t real_cpu(void* c, int who)
{
    UiRt::Real* r = static_cast<UiRt::Real*>(c);
    clockid_t k = CLOCK_THREAD_CPUTIME_ID;
    if (who != kUiWho && (!r->present.clock || !r->present.clock(r->present.p, &k)))
        return 0;
    timespec t;
    return clock_gettime(k, &t) == 0 ? ts_ns(t) : 0;
}

long real_switches(void*)
{
    rusage u{};
    return getrusage(RUSAGE_THREAD, &u) == 0 ? u.ru_nvcsw : -1;
}

int real_sleep(void*, int64_t ns)
{
    timespec t = ns_ts(ns);
    return clock_nanosleep(CLOCK_MONOTONIC, 0, &t, nullptr);
}

int64_t real_res(void*)
{
    timespec t;
    return clock_getres(CLOCK_MONOTONIC, &t) == 0 ? ts_ns(t) : -1;
}

int real_handler(void*)
{
    struct sigaction sa {};
    sa.sa_sigaction = UiRt::on_xcpu;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    return sigaction(SIGXCPU, &sa, nullptr) == 0 ? 0 : errno;
}

int real_timer(void* c, int op, int64_t ns)
{
    UiRt::Real* r = static_cast<UiRt::Real*>(c);
    if (op == kTimerMake) {
        sigevent ev{};
        ev.sigev_notify = SIGEV_THREAD_ID;
        ev.sigev_signo = SIGXCPU;
        ev.sigev_value.sival_int = kUiTimerTag;
#ifdef sigev_notify_thread_id
        ev.sigev_notify_thread_id = r->tid;
#else
        ev._sigev_un._tid = r->tid;
#endif
        if (timer_create(CLOCK_THREAD_CPUTIME_ID, &ev, &r->timer) != 0)
            return errno;
        r->made = true;
        return 0;
    }
    if (!r->made)
        return EINVAL;
    itimerspec it{};
    if (op == kTimerArmed) {
        if (timer_gettime(r->timer, &it) != 0)
            return -errno;
        return it.it_value.tv_sec || it.it_value.tv_nsec ? 1 : 0;
    }
    it.it_value = ns_ts(ns);
    return timer_settime(r->timer, 0, &it, nullptr) == 0 ? 0 : errno;
}

int real_limit(void*, int64_t soft, int64_t hard)
{
    rlimit l{rlim_t(soft), rlim_t(hard)};
    return setrlimit(RLIMIT_RTTIME, &l) == 0 ? 0 : errno;
}

int real_limits(void*, int64_t* soft, int64_t* hard)
{
    rlimit l{};
    if (getrlimit(RLIMIT_RTTIME, &l) != 0)
        return errno;
    *soft = int64_t(l.rlim_cur);
    *hard = int64_t(l.rlim_max);
    return 0;
}

}

UiRtSeam UiRt::real_seam(Real* r)
{
    UiRtSeam s;
    s.set = real_set;
    s.get = real_get;
    s.cpu = real_cpu;
    s.switches = real_switches;
    s.sleep = real_sleep;
    s.res = real_res;
    s.handler = real_handler;
    s.timer = real_timer;
    s.limit = real_limit;
    s.limits = real_limits;
    s.ctx = r;
    return s;
}

UiRt::~UiRt()
{
    UiRt* me = this;
    g_rt.compare_exchange_strong(me, nullptr);
}

void UiRt::open(const UiRtOpen& o)
{
    run_ = o.run;
    phase_ = o.phase;
    if (o.off) {
        fprintf(stderr, "funeos: ui rt off: %s\n", o.off);
        return;
    }
    tid_ = int(syscall(SYS_gettid));
    real_.tid = tid_;
    real_.present = o.present;
    seam_ = o.seam ? *o.seam : real_seam(&real_);
    present_ = o.present.p != nullptr;
    on_ = true;
}

int64_t UiRt::cpu(int who) const { return seam_.cpu(seam_.ctx, who); }

int UiRt::set(int who, int policy, int level) { return seam_.set(seam_.ctx, who, policy | SCHED_RESET_ON_FORK, level); }

void UiRt::on_xcpu(int, siginfo_t* si, void*)
{
    int e = errno;
    if (UiRt* r = g_rt.load(std::memory_order_acquire))
        r->xcpu(si);
    errno = e;
}

void UiRt::xcpu(const siginfo_t* si)
{
    bool timer = si->si_code == SI_TIMER && si->si_value.sival_int == kUiTimerTag;
    bool kernel = si->si_code == SI_KERNEL;
    if (!timer && !kernel)
        return;
    if (int(syscall(SYS_gettid)) != tid_) {
        if (kernel)
            mark();
        return;
    }
    if (!flag_) {
        if (kernel && stuck_) {
            if (set(kUiWho, SCHED_OTHER, 0)) {
                mark();
            } else {
                stuck_ = 0;
                ui_live_.store(false, std::memory_order_relaxed);
            }
        }
        return;
    }
    drop_us_.store(uint32_t(cpu(kUiWho) / 1000), std::memory_order_relaxed);
    int e = set(kUiWho, SCHED_OTHER, 0);
    if (e) {
        fail_err_.store(e, std::memory_order_relaxed);
        if (kernel) {
            mark();
            marked_.store(true, std::memory_order_relaxed);
        }
        fails_.fetch_add(1, std::memory_order_release);
        return;
    }
    flag_ = 0;
    ui_live_.store(false, std::memory_order_relaxed);
    (kernel ? softs_ : trips_).fetch_add(1, std::memory_order_release);
}

void UiRt::mark() const
{
    if (!path_[0])
        return;
    char line[48], d[12], comm[17] = {};
    int n = 0, k = 0;
    unsigned v = unsigned(syscall(SYS_gettid));
    do
        d[k++] = char('0' + v % 10);
    while ((v /= 10) && k < int(sizeof d));
    while (k)
        line[n++] = d[--k];
    line[n++] = ' ';
    prctl(PR_GET_NAME, comm, 0, 0, 0);
    for (int i = 0; i < 16 && comm[i]; i++)
        line[n++] = comm[i];
    line[n++] = '\n';
    int fd = ::open(tmp_, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    bool ok = ::write(fd, line, size_t(n)) == ssize_t(n);
    ok = ::close(fd) == 0 && ok;
    if (!ok || ::rename(tmp_, path_) != 0)
        ::unlink(tmp_);
}

void UiRt::unmark()
{
    if (ui_up_ || !marked_.load(std::memory_order_relaxed))
        return;
    marked_.store(false, std::memory_order_relaxed);
    char b[32] = {};
    int fd = ::open(path_, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    ssize_t n = ::read(fd, b, sizeof b - 1);
    ::close(fd);
    if (n > 0 && atoi(b) == tid_)
        ::unlink(path_);
}

void UiRt::off(const char* what, int err)
{
    if (dead_)
        return;
    dead_ = true;
    flag_ = 0;
    if (timer_ && fifo_)
        seam_.timer(seam_.ctx, kTimerArm, 0);
    if (ui_up_ && set(kUiWho, SCHED_OTHER, 0) == 0)
        ui_set(false);
    stuck_ = ui_up_;
    if (present_up_ && set(kPresentWho, SCHED_OTHER, 0) == 0)
        present_up_ = false;
    fifo_ = false;
    unmark();
    if (err)
        fprintf(stderr, "funeos: ui rt off: %s %s\n", what, strerror(err));
    else
        fprintf(stderr, "funeos: ui rt off: %s\n", what);
}

bool UiRt::setup()
{
    int64_t res = seam_.res(seam_.ctx);
    if (res < 0 || res > kUiResMaxNs) {
        char w[40];
        snprintf(w, sizeof w, "timer res %lld", (long long)res);
        off(w, 0);
        return false;
    }
    if (!run_.empty()) {
        std::string p = run_ + "/funeos.rtkill";
        if (p.size() + 5 > sizeof path_) {
            off("marker path", ENAMETOOLONG);
            return false;
        }
        memcpy(path_, p.c_str(), p.size() + 1);
        memcpy(tmp_, p.c_str(), p.size());
        memcpy(tmp_ + p.size(), ".tmp", 5);
    }
    g_rt.store(this, std::memory_order_release);
    int e = seam_.handler(seam_.ctx);
    if (e) {
        off("sigaction", e);
        return false;
    }
    if ((e = seam_.timer(seam_.ctx, kTimerMake, 0))) {
        off("timer", e);
        return false;
    }
    timer_ = true;
    if ((e = seam_.limit(seam_.ctx, kUiRtSoftUs, kUiRtHardUs))) {
        off("rlimit", e);
        return false;
    }
    ready_ = true;
    return true;
}

bool UiRt::read_back()
{
    int want = SCHED_FIFO | SCHED_RESET_ON_FORK;
    int64_t soft = 0, hard = 0;
    const char* bad = nullptr;
    if (seam_.get(seam_.ctx, kUiWho) != want)
        bad = "read back ui";
    else if (present_ && seam_.get(seam_.ctx, kPresentWho) != want)
        bad = "read back present";
    else if (seam_.limits(seam_.ctx, &soft, &hard) || soft != kUiRtSoftUs || hard != kUiRtHardUs)
        bad = "read back rlimit";
    else if (seam_.timer(seam_.ctx, kTimerArmed, 0) != 1)
        bad = "read back timer";
    if (bad) {
        off(bad, 0);
        return false;
    }
    char p[16] = "inline";
    if (present_)
        snprintf(p, sizeof p, "fifo %d", kPresentRtLevel);
    log_info("funeos: ui rt fifo %d, present %s, bound %lld ms, sleep %lld ms, kill %lld/%lld ms\n", kUiRtLevel, p,
             (long long)(kUiPassNs / 1000000), (long long)(kUiChainNs / 1000000), (long long)(kUiRtSoftUs / 1000),
             (long long)(kUiRtHardUs / 1000));
    return true;
}

void UiRt::raise()
{
    if (!ready_ && !setup())
        return;
    int e;
    if (present_) {
        if ((e = set(kPresentWho, SCHED_FIFO, kPresentRtLevel))) {
            off("present", e);
            return;
        }
        present_up_ = true;
    }
    if ((e = set(kUiWho, SCHED_FIFO, kUiRtLevel))) {
        off("ui", e);
        return;
    }
    ui_set(true);
    raises_++;
    long s0 = seam_.switches(seam_.ctx);
    int slept = seam_.sleep(seam_.ctx, kUiRaiseNs);
    long s1 = seam_.switches(seam_.ctx);
    if (slept || s1 <= s0) {
        failed_++;
        if ((e = set(kUiWho, SCHED_OTHER, 0))) {
            off("ui", e);
            return;
        }
        ui_set(false);
        if (present_up_ && (e = set(kPresentWho, SCHED_OTHER, 0))) {
            off("present", e);
            return;
        }
        present_up_ = false;
        return;
    }
    flag_ = 1;
    if ((e = seam_.timer(seam_.ctx, kTimerArm, kUiPassNs))) {
        off("timer", e);
        return;
    }
    fifo_ = true;
    mirror_ = 0;
    mark_ = pass0_ = ui_last_ = cpu(kUiWho);
    p_last_ = present_ ? cpu(kPresentWho) : 0;
    if (!checked_) {
        checked_ = true;
        if (!read_back())
            return;
    }
    if (log_info_on()) {
        std::string ex;
        char b[64];
        if (term_ms_ >= 0) {
            snprintf(b, sizeof b, ", start %lld ms", (long long)term_ms_);
            ex += b;
            if (term_full_ >= 0) {
                snprintf(b, sizeof b, ", full %d ms", (int)term_full_);
                ex += b;
            }
            const char* const gate[3] = {"queued", "opening", "restart"};
            for (int k = 0; k < 3; k++)
                if (gate_ms_[k] >= 0) {
                    snprintf(b, sizeof b, ", %s %lld ms", gate[k], (long long)gate_ms_[k]);
                    ex += b;
                }
        }
        if (floor_ms_ >= 0) {
            snprintf(b, sizeof b, ", floor %lld ms, low %u ms", (long long)floor_ms_, floor_low_ms_);
            ex += b;
        }
        if (rebuilt_)
            ex += ", rebuild";
        log_info("funeos: ui rt on%s, sum %lld\n", ex.c_str(), (long long)share_ms());
    }
    term_ms_ = floor_ms_ = -1;
    rebuilt_ = false;
}

void UiRt::fold()
{
    int64_t u = cpu(kUiWho);
    acc_ += std::max<int64_t>(0, u - ui_last_);
    ui_last_ = u;
    if (present_up_) {
        int64_t p = cpu(kPresentWho);
        acc_ += std::max<int64_t>(0, p - p_last_);
        p_last_ = p;
    }
}

void UiRt::drop(const char* why)
{
    flag_ = 0;
    int e = seam_.timer(seam_.ctx, kTimerArm, 0);
    if (e) {
        off("timer", e);
        return;
    }
    fold();
    if (ui_up_) {
        if ((e = set(kUiWho, SCHED_OTHER, 0))) {
            off("ui", e);
            return;
        }
        ui_set(false);
    }
    if (present_up_) {
        if ((e = set(kPresentWho, SCHED_OTHER, 0))) {
            off("present", e);
            return;
        }
        present_up_ = false;
    }
    fifo_ = false;
    log_info("funeos: ui rt off %s, sum %lld\n", why, (long long)share_ms());
}

void UiRt::take(int64_t now)
{
    uint32_t f = fails_.load(std::memory_order_acquire);
    if (f != fails_seen_) {
        fails_seen_ = f;
        off("ui", fail_err_.load(std::memory_order_relaxed));
        return;
    }
    uint32_t s = softs_.load(std::memory_order_acquire);
    if (s != softs_seen_) {
        softs_seen_ = s;
        ui_set(false);
        seam_.limit(seam_.ctx, kUiRtSoftUs, kUiRtHardUs);
        off("rttime", 0);
        return;
    }
    uint32_t t = trips_.load(std::memory_order_acquire);
    if (t == trips_seen_)
        return;
    trips_seen_ = t;
    if (!fifo_)
        return;
    ui_set(false);
    std::string ph = phase_ ? phase_() : std::string("-");
    char why[96];
    uint32_t at = drop_us_.load(std::memory_order_relaxed) - uint32_t(pass0_ / 1000);
    snprintf(why, sizeof why, "cpu %lld %s drop %u", (long long)((cpu(kUiWho) - pass0_) / 1000000), ph.c_str(),
             at / 1000);
    drop(why);
    trips_win_++;
    skip_pass_ = pass_no_ + kUiTripPasses;
    if (tripped_ && now - last_trip_ < kUiTripAgainNs)
        hold_until_ = now + kUiTripHoldNs;
    tripped_ = true;
    last_trip_ = now;
}

void UiRt::terms(const UiRtIn& in)
{
    bool moved = in.starts != starts_seen_;
    bool after = false;
    if (in.starting) {
        start_on_ = true;
        drain_at_ = -1;
    } else if (start_on_ || moved) {
        start_on_ = false;
        drain_at_ = in.frames;
    }
    if (drain_at_ >= 0) {
        if (in.frames == uint32_t(drain_at_) && !in.slides)
            after = true;
        else
            drain_at_ = -1;
    }
    bool holds = in.building || in.start || (term_ && in.restart) || in.starting || after;
    bool req = in.building && in.building != build_seen_;
    bool push = moved && !(build_seen_ && !in.building);
    build_seen_ = in.building;
    starts_seen_ = in.starts;
    if (holds && (!term_ || req || push)) {
        term_ = true;
        term_from_ = in.now;
        term_said_ = 0;
        starts_++;
        push_from_ = -1;
        gate_ms_[0] = gate_ms_[1] = gate_ms_[2] = -1;
    } else if (!holds && term_) {
        term_ = false;
        term_ms_ = (in.now - term_from_) / 1000000;
        term_full_ = in.full_ms;
    }
    bool rs = in.restart && !term_;
    if (rs && !restart_on_) {
        restart_on_ = true;
        restart_said_ = false;
        restart_from_ = in.now;
    }
    restart_on_ = rs;
    if (rs && !restart_said_ && in.now - restart_from_ >= kUiStartHeldNs) {
        restart_said_ = true;
        fprintf(stderr, "funeos: ui rt restart held %lld ms\n", (long long)((in.now - restart_from_) / 1000000));
    }
    if (!term_)
        return;
    if (moved)
        push_from_ = in.now;
    if (push_from_ >= 0) {
        int64_t at = (in.now - push_from_) / 1000000;
        if (in.start == kUiStartQueued)
            gate_ms_[0] = at;
        if (in.start == kUiStartTaken)
            gate_ms_[1] = at;
        if (in.restart)
            gate_ms_[2] = at;
    }
    int64_t age = in.now - term_from_;
    const char* ph = in.building                  ? "request"
                     : in.start == kUiStartQueued ? "cmd queued"
                     : in.start == kUiStartTaken  ? "cmd taken"
                     : in.restart                 ? "restart"
                                                  : "starting";
    if (term_said_ < 1 && age >= kUiStartOpenNs) {
        term_said_ = 1;
        log_info("funeos: ui rt start open %lld ms, %s\n", (long long)(age / 1000000), ph);
    }
    if (term_said_ < 2 && age >= kUiStartHeldNs) {
        term_said_ = 2;
        fprintf(stderr, "funeos: ui rt start held %lld ms, %s\n", (long long)(age / 1000000), ph);
    }
}

void UiRt::restores(const UiRtIn& in)
{
    if (restore_ == 0 && in.restore) {
        restore_ = 1;
        restore_from_ = in.now;
    }
    if (restore_ != 1)
        return;
    int64_t ms = (in.now - restore_from_) / 1000000;
    if (!in.restore) {
        restore_ = 2;
        log_info("funeos: ui rt restore %lld ms\n", (long long)ms);
    } else if (in.now - restore_from_ >= kUiRestoreNs) {
        restore_ = 2;
        fprintf(stderr, "funeos: ui rt restore held %lld ms\n", (long long)ms);
    }
}

void UiRt::spans(const UiRtIn& in)
{
    if (in.floor && !floor_on_) {
        floor_on_ = true;
        floor_from_ = in.now;
        floor_low_ = in.ring_ms;
    } else if (in.floor) {
        floor_low_ = std::min(floor_low_, in.ring_ms);
    } else if (floor_on_) {
        floor_on_ = false;
        floor_ms_ = (in.now - floor_from_) / 1000000;
        floor_low_ms_ = floor_low_;
    }
}

int64_t UiRt::share(int64_t now) const
{
    int64_t t0 = now - 1000000000;
    Pt hi{now, acc_};
    for (int k = 0; k < npts_; k++) {
        const Pt& p = pts_[(at_ - 1 - k + 2 * kPts) % kPts];
        if (p.t <= t0) {
            double part = hi.t > p.t ? double(t0 - p.t) / double(hi.t - p.t) : 0;
            return acc_ - (p.acc + int64_t(double(hi.acc - p.acc) * part));
        }
        hi = p;
    }
    return acc_ - hi.acc;
}

void UiRt::account(const UiRtIn& in)
{
    if (in.engine_cpu < 0) {
        share_err_ = int(-in.engine_cpu);
        return;
    }
    share_err_ = 0;
    if (eng_seen_)
        acc_ += in.engine_cpu >= eng_last_ ? in.engine_cpu - eng_last_ : in.engine_cpu;
    eng_seen_ = true;
    eng_last_ = in.engine_cpu;
    if (fifo_)
        fold();
    if (!npts_ || in.now - pts_[(at_ - 1 + kPts) % kPts].t >= kPtNs) {
        pts_[at_] = Pt{in.now, acc_};
        at_ = (at_ + 1) % kPts;
        npts_ = std::min(npts_ + 1, kPts);
    }
    share_ns_ = share(in.now);
    sum_max_ = std::max(sum_max_, share_ns_);
    if (share_ns_ > kUiShareOnNs)
        share_hold_ = true;
    else if (share_ns_ < kUiShareOffNs)
        share_hold_ = false;
}

int UiRt::hold(const UiRtIn& in, char* b, size_t n) const
{
    const char* w = !in.screen      ? "screen"
                    : in.live       ? "live"
                    : in.a2dp       ? "a2dp"
                    : !in.output_rt ? "output"
                    : restore_ == 1 ? "restore"
                    : term_         ? "start"
                    : in.restart    ? "restart"
                                    : nullptr;
    if (w) {
        snprintf(b, n, "%s", w);
        return kHoldOther;
    }
    if (in.heavy) {
        snprintf(b, n, "rebuild");
        return kHoldRebuild;
    }
    if (in.floor) {
        snprintf(b, n, "floor");
        return kHoldFloor;
    }
    if (share_err_) {
        snprintf(b, n, "share read %d", share_err_);
        return kHoldShare;
    }
    if (share_hold_) {
        snprintf(b, n, "share %lld mirror %lld", (long long)(share_ns_ / 1000000), (long long)(mirror_ / 1000000));
        return kHoldShare;
    }
    return kHoldNone;
}

void UiRt::top_source()
{
    src_ = "none";
    if (!prof::g_on || prof::g.nslices <= 0)
        return;
    const prof::Acc& a = prof::g.slices[prof::g.nslices - 1].a;
    int64_t most = 0;
    for (int s = 0; s < prof::kSrcs; s++)
        if (a.src[s] > most) {
            most = a.src[s];
            src_ = prof::kSrcName[s];
        }
}

void UiRt::decide(const UiRtIn& in)
{
    if (!on_ || dead_)
        return;
    framing_ = true;
    int64_t dt = prev_ ? in.now - prev_ : 0;
    if (fifo_)
        fifo_win_ += dt;
    else if (floor_on_)
        floor_win_ += dt;
    prev_ = now_ = in.now;
    take(in.now);
    if (dead_)
        return;
    unmark();
    if (!in.started)
        return;
    terms(in);
    restores(in);
    spans(in);
    account(in);
    char why[64];
    int h = hold(in, why, sizeof why);
    if (h == kHoldNone && gave_) {
        snprintf(why, sizeof why, "rebuild");
        h = kHoldRebuild;
    }
    gave_ = false;
    rebuilt_ = rebuilt_ || h == kHoldRebuild;
    if (fifo_) {
        int64_t chain = mirror_ + std::max<int64_t>(0, cpu(kUiWho) - mark_);
        if (h == kHoldNone && chain > kUiChainNs) {
            snprintf(why, sizeof why, "sleep %lld", (long long)(chain / 1000000));
            need_sleep_ = true;
            h = kHoldOther;
        }
        if (h != kHoldNone) {
            floors_ += h == kHoldFloor;
            shares_ += h == kHoldShare;
            rebuilds_ += h == kHoldRebuild;
            drop(why);
        }
    } else if (h == kHoldNone && !need_sleep_ && pass_no_ >= skip_pass_ && in.now >= hold_until_) {
        raise();
    }
    if (!fifo_)
        return;
    top_source();
    if (spin_) {
        spin_ = false;
        int64_t c0 = cpu(kUiWho);
        while (cpu(kUiWho) - c0 < kUiSpinNs) {
        }
    }
}

void UiRt::wait_in(int64_t now)
{
    if (!on_ || dead_)
        return;
    take(now);
    if (dead_)
        return;
    in_fifo_ = fifo_;
    if (fifo_) {
        int64_t c = cpu(kUiWho);
        mirror_ += std::max<int64_t>(0, c - mark_);
        mark_ = c;
        if (c - pass0_ > kUiPassLineNs)
            log_info("funeos: ui pass %lld cpu, %s\n", (long long)((c - pass0_) / 1000000), src_);
    }
    if (in_fifo_ || need_sleep_)
        sw_ = seam_.switches(seam_.ctx);
}

void UiRt::wait_out()
{
    if (!on_ || dead_)
        return;
    framing_ = false;
    pass_no_++;
    if (in_fifo_ || need_sleep_) {
        bool slept = seam_.switches(seam_.ctx) > sw_;
        if (in_fifo_ && slept)
            mirror_ = 0;
        if (!in_fifo_ && slept)
            need_sleep_ = false;
    }
    if (!fifo_)
        return;
    mark_ = pass0_ = cpu(kUiWho);
    if (int e = seam_.timer(seam_.ctx, kTimerArm, kUiPassNs))
        off("timer", e);
}

void UiRt::beat(int64_t now)
{
    if (!on_ || dead_ || !log_info_on())
        return;
    if (!line_at_)
        line_at_ = now;
    if (now - line_at_ < kUiRtLineNs)
        return;
    log_info("funeos: ui rt %lld of the last 10 s at fifo, %u raises (%u failed), %u cpu trips, %u floor, %u share, %u "
             "rebuild, %u starts held, %lld at other by floor, rt sum max %lld\n",
             (long long)(fifo_win_ / 1000000), raises_, failed_, trips_win_, floors_, shares_, rebuilds_, starts_,
             (long long)(floor_win_ / 1000000), (long long)(sum_max_ / 1000000));
    line_at_ = now;
    fifo_win_ = floor_win_ = sum_max_ = 0;
    raises_ = failed_ = trips_win_ = floors_ = shares_ = rebuilds_ = starts_ = 0;
}

void UiRt::give()
{
    if (!on_ || dead_)
        return;
    take(now_);
    gave_ = gave_ || !framing_;
    if (!fifo_)
        return;
    rebuilds_++;
    rebuilt_ = true;
    drop("rebuild");
}

void UiRt::stop()
{
    if (!on_ || dead_)
        return;
    take(now_);
    if (!dead_ && fifo_)
        drop("exit");
    on_ = false;
}

bool CfsCanary::start()
{
    if (th_.joinable())
        return true;
    tfd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (tfd_ >= 0 && efd_ >= 0) {
        try {
            th_ = std::thread(&CfsCanary::run, this);
            pthread_setname_np(th_.native_handle(), "fd-canary");
            return true;
        } catch (const std::system_error&) {
        }
    }
    stop();
    return false;
}

void CfsCanary::stop()
{
    if (th_.joinable()) {
        uint64_t one = 1;
        ssize_t n = ::write(efd_, &one, sizeof one);
        (void)n;
        th_.join();
    }
    if (tfd_ >= 0)
        ::close(tfd_);
    if (efd_ >= 0)
        ::close(efd_);
    tfd_ = efd_ = -1;
}

void CfsCanary::late(int64_t ns)
{
    b_[std::clamp<int64_t>(ns / 1000000, 0, kBuckets - 1)].fetch_add(1, std::memory_order_relaxed);
}

void CfsCanary::run()
{
    constexpr int64_t kStep = 10000000;
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t base = ts_ns(t) + kStep;
    itimerspec it{};
    it.it_value = ns_ts(base);
    it.it_interval = ns_ts(kStep);
    if (timerfd_settime(tfd_, TFD_TIMER_ABSTIME, &it, nullptr) != 0)
        return;
    uint64_t k = 0;
    pollfd p[2] = {{tfd_, POLLIN, 0}, {efd_, POLLIN, 0}};
    for (;;) {
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        if (p[1].revents)
            return;
        uint64_t n = 0;
        if (::read(tfd_, &n, sizeof n) != ssize_t(sizeof n) || !n)
            continue;
        clock_gettime(CLOCK_MONOTONIC, &t);
        late(ts_ns(t) - base - int64_t(k) * kStep);
        k += n;
    }
}

uint32_t CfsCanary::wakes() const
{
    uint32_t n = 0;
    for (const std::atomic<uint32_t>& b : b_)
        n += b.load(std::memory_order_relaxed);
    return n;
}

std::string CfsCanary::line(int slot) const
{
    if (slot < 0 || slot >= kSlots)
        return std::string();
    const Win& w = win_[slot];
    char b[96];
    snprintf(b, sizeof b, "funeos: cfs canary %u wakes, late p95 %u ms, max %u ms", w.n, w.p95, w.max);
    return b;
}

void CfsCanary::window(void* self, int slot, int edge)
{
    CfsCanary* c = static_cast<CfsCanary*>(self);
    if (slot < 0 || slot >= kSlots)
        return;
    if (edge == 0) {
        for (int i = 0; i < kBuckets; i++)
            c->snap_[i] = c->b_[i].load(std::memory_order_relaxed);
        return;
    }
    if (edge == 2) {
        log_info("%s\n", c->line(slot).c_str());
        return;
    }
    uint32_t d[kBuckets], n = 0;
    for (int i = 0; i < kBuckets; i++) {
        d[i] = c->b_[i].load(std::memory_order_relaxed) - c->snap_[i];
        n += d[i];
    }
    Win w;
    w.n = n;
    uint32_t want = uint32_t((uint64_t(n) * 95 + 99) / 100), sum = 0;
    for (int i = 0; i < kBuckets; i++) {
        if (d[i])
            w.max = uint32_t(i);
        if (sum < want && (sum += d[i]) >= want)
            w.p95 = uint32_t(i);
    }
    c->win_[slot] = w;
}

}
