#include "agmsink.h"
#include "../../board/board.h"
#include "engine.h"
#include "ratestage.h"
#include <agm/agm_api.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iterator>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>

namespace fa {

namespace {

constexpr uint32_t kSession = 100;
constexpr uint32_t kChannels = 2, kBits = 32;
constexpr uint32_t kFrameBytes = kChannels * kBits / 8;
constexpr const char* kIntf = "MI2S-LPAIF_VA-RX-PRIMARY";
constexpr uint32_t kKeyStream = 0xA1000000, kKeyDevice = 0xA2000000, kKeyVolume = 0xA4000000, kKeyRate = 0xA5000000,
                   kKeyBits = 0xA6000000, kKeyInstance = 0xAB000000, kKeyGain = 0xD2000000;
constexpr uint32_t kStreamUll = 0xA1000011, kDeviceHeadphone = 0xA2000002, kInstance = 1;
constexpr uint32_t kTagShmemEp = 0xC0000001, kTagHwEpRx = 0xC0000004, kTagPcmConv = 0xC0000010,
                   kTagVolume = 0xC000000D;
constexpr uint32_t kParamPcmOut = 0x08001008, kParamPowerMode = 0x08001176, kEventWatermark = 0x0800101C,
                   kParamGain = 0x08001035;
constexpr uint32_t kMediaPcm = 0x09001000, kPowerModeXoOff = 1;
constexpr uint32_t kMaxAifs = 64;
constexpr size_t kCtlStack = 1 << 20;
constexpr uint64_t kArmed = 0xfffffffffffffffeull;
constexpr uint32_t kStageCap = 640 * kRsLowTaps;
constexpr int64_t kStillNs = 10000000000;

uint32_t run_rate(uint32_t rate)
{
    uint32_t best = 0;
    for (uint32_t r : fd::board::kPcmRateList) {
        if (r != rate && !Resampler::fits(rate, r, kStageCap))
            continue;
        if (r >= rate)
            return r;
        best = r;
    }
    return best;
}

enum class Op : uint32_t { Open, Start, Close, Quit };

struct Kv {
    uint32_t key, value;
};

struct PosBuf {
    volatile uint32_t frames;
    volatile uint32_t index;
    volatile uint32_t wall_lo;
    volatile uint32_t wall_hi;
};

int64_t boot_ns()
{
    timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

uint32_t metadata(uint8_t* out, const Kv* gkv, uint32_t ng, const Kv* ckv, uint32_t nc)
{
    uint32_t o = 0;
    memcpy(out + o, &ng, 4);
    o += 4;
    memcpy(out + o, gkv, ng * sizeof(Kv));
    o += ng * sizeof(Kv);
    memcpy(out + o, &nc, 4);
    o += 4;
    memcpy(out + o, ckv, nc * sizeof(Kv));
    o += nc * sizeof(Kv);
    memset(out + o, 0, 8);
    return o + 8;
}

uint32_t miid_of(const uint8_t* info, size_t size, uint32_t tag)
{
    uint32_t n = 0;
    size_t o = 4;
    if (size < 4)
        return 0;
    memcpy(&n, info, 4);
    for (uint32_t i = 0; i < n && o + 8 <= size; i++) {
        uint32_t t = 0, m = 0;
        memcpy(&t, info + o, 4);
        memcpy(&m, info + o + 4, 4);
        o += 8;
        if (o + size_t(m) * 8 > size)
            return 0;
        if (t == tag && m > 0) {
            uint32_t iid = 0;
            memcpy(&iid, info + o + 4, 4);
            return iid;
        }
        o += size_t(m) * 8;
    }
    return 0;
}

int aif_param(uint32_t aif, uint32_t miid, uint32_t pid, const void* body, uint32_t len)
{
    uint8_t p[64] = {};
    uint32_t h[4] = {miid, pid, len, 0};
    size_t total = (sizeof h + len + 7) / 8 * 8;
    if (total > sizeof p)
        return -EINVAL;
    memcpy(p, h, sizeof h);
    memcpy(p + sizeof h, body, len);
    return agm_session_aif_set_params(kSession, aif, p, total);
}

int pcm_out(uint32_t aif, uint32_t miid)
{
    uint8_t b[12 + 16 + kChannels];
    uint32_t fh[3] = {AGM_DATA_FORMAT_FIXED_POINT, kMediaPcm, 16 + kChannels};
    int16_t pc[8] = {int16_t(kBits), 1, int16_t(kBits), int16_t(kBits - 1), 1, 3, 0, int16_t(kChannels)};
    memcpy(b, fh, sizeof fh);
    memcpy(b + 12, pc, sizeof pc);
    b[28] = 1;
    b[29] = 2;
    return aif_param(aif, miid, kParamPcmOut, b, sizeof b);
}

bool read_all(int fd, uint64_t& v)
{
    for (;;) {
        ssize_t r = ::read(fd, &v, sizeof v);
        if (r == ssize_t(sizeof v))
            return true;
        if (r >= 0 || errno != EINTR)
            return false;
    }
}

}

class AgmSink final : public Sink {
public:
    AgmSink();
    ~AgmSink() override;
    bool open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req) override;
    bool prepare() override { return open_ && !broken_; }
    int write(const void* data, uint32_t frames) override;
    bool position(uint32_t& delay, timespec& ts) override;
    bool flush() override;
    void drain() override;
    void close() override;
    uint32_t xruns() const override { return xruns_; }
    bool lpa() const override { return fd::board::kLpaLong; }
    bool own_dac() const override { return true; }
    bool native_rate(const PcmFormat& f) const override { return run_rate(f.rate) != 0; }
    uint32_t down_ratio(const PcmFormat& in, uint32_t top) override
    {
        uint32_t t = in.channels > 2 || (in.pad & kLiveFlag) ? 0 : down_rate(in, 2, top, 3);
        return t ? in.rate / t : 1;
    }
    int poll_fd() const override { return open_ ? efd_ : -1; }
    int64_t deep_wait_ns(int64_t period_ns) override;
    uint32_t tail() const override { return stage_.delay(); }
    void push_tail() override;
    bool started() const override { return started_; }
    bool broken() const override { return broken_; }
    int stream_state() const override { return open_ ? (started_ ? kStateRunning : kStatePrepared) : -1; }
    int last_errno() const override { return last_err_; }
    bool open_refused() const override { return refused_; }
    void bind_quit(const std::atomic<bool>* q) override { quit_ = q; }
    void bind_recover(void (*fn)(void*, uint32_t), void* ctx) override
    {
        recover_ = fn;
        recover_ctx_ = ctx;
    }
    int lock(bool required, const char*&, size_t&) override
    {
        stage_.require(required);
        return 0;
    }
    bool set_fine_gain(uint32_t q13) override;

private:
    static void* ctl_main(void* self);
    static void on_event(uint32_t session, agm_event_cb_params* p, void* self);
    static bool put(void* ctx, const uint8_t* bytes, uint32_t frames);
    int call(Op op);
    int fail(const char* step, int rc);
    bool agm_up();
    int do_open();
    void do_close();
    int put_gain();
    void tell_dac();
    bool read_index(uint32_t& index) const;
    bool start();
    void refresh();
    void zero(uint64_t from, uint64_t to);
    void copy_in(const uint8_t* p, uint32_t bytes);
    void arm(bool on);
    int put_frames(const uint8_t* p, uint32_t frames);
    uint64_t byte_rate() const { return uint64_t(rate_) * kFrameBytes; }

    RateStage stage_;
    int efd_ = -1, req_fd_ = -1, done_fd_ = -1, greq_fd_ = -1, gdone_fd_ = -1;
    pthread_t ctl_{};
    bool ctl_ok_ = false;
    std::atomic<uint32_t> op_{0};
    std::atomic<int> rc_{0};
    std::atomic<int> grc_{0};
    std::atomic<uint32_t> gain_q13_{8192};
    bool inited_ = false, connected_ = false, session_ = false;
    uint32_t aif_ = 0, want_period_ = 0, want_count_ = 0, vol_miid_ = 0;
    uint64_t handle_ = 0;
    uint8_t* ring_ = nullptr;
    PosBuf* pos_ = nullptr;
    agm_buf_info buf_{-1, 0, -1, 0};
    uint32_t ring_bytes_ = 0, mark_bytes_ = 0;
    uint8_t tags_[4096] = {};
    bool open_ = false, started_ = false, broken_ = false, refused_ = false;
    uint32_t period_bytes_ = 0, start_bytes_ = 0, in_rate_ = 48000, rate_ = 48000;
    uint64_t wpos_ = 0, rpos_ = 0;
    uint32_t last_index_ = 0;
    int64_t last_ns_ = 0;
    uint32_t xruns_ = 0;
    int last_err_ = 0;
    uint32_t put_left_ = 0;
    int put_err_ = 0;
    const std::atomic<bool>* quit_ = nullptr;
    void (*recover_)(void*, uint32_t) = nullptr;
    void* recover_ctx_ = nullptr;
};

AgmSink::AgmSink() : stage_(kStageCap)
{
    efd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    req_fd_ = eventfd(0, EFD_CLOEXEC);
    done_fd_ = eventfd(0, EFD_CLOEXEC);
    greq_fd_ = eventfd(0, EFD_CLOEXEC);
    gdone_fd_ = eventfd(0, EFD_CLOEXEC);
    if (efd_ < 0 || req_fd_ < 0 || done_fd_ < 0 || greq_fd_ < 0 || gdone_fd_ < 0) {
        fprintf(stderr, "funeos: agm eventfd failed: %s\n", strerror(errno));
        return;
    }
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, kCtlStack);
    int rc = pthread_create(&ctl_, &a, ctl_main, this);
    pthread_attr_destroy(&a);
    ctl_ok_ = rc == 0;
    if (!ctl_ok_)
        fprintf(stderr, "funeos: agm control thread failed: %s\n", strerror(rc));
}

AgmSink::~AgmSink()
{
    close();
    if (ctl_ok_) {
        call(Op::Quit);
        pthread_join(ctl_, nullptr);
    }
    for (int fd : {efd_, req_fd_, done_fd_, greq_fd_, gdone_fd_})
        if (fd >= 0)
            ::close(fd);
}

void* AgmSink::ctl_main(void* self)
{
    AgmSink* s = static_cast<AgmSink*>(self);
    for (;;) {
        pollfd p[2] = {{s->req_fd_, POLLIN, 0}, {s->greq_fd_, POLLIN, 0}};
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return nullptr;
        }
        uint64_t v = 0;
        if (p[1].revents & POLLIN) {
            if (!read_all(s->greq_fd_, v))
                return nullptr;
            s->grc_.store(s->put_gain(), std::memory_order_release);
            v = 1;
            ssize_t r = ::write(s->gdone_fd_, &v, sizeof v);
            (void)r;
        }
        if (!(p[0].revents & POLLIN))
            continue;
        if (!read_all(s->req_fd_, v))
            return nullptr;
        Op op = Op(s->op_.load(std::memory_order_acquire));
        int rc = 0;
        if (op == Op::Open)
            rc = s->do_open();
        else if (op == Op::Start) {
            s->tell_dac();
            rc = agm_session_start(s->handle_);
        } else if (op == Op::Close)
            s->do_close();
        s->rc_.store(rc, std::memory_order_release);
        v = 1;
        ssize_t r = ::write(s->done_fd_, &v, sizeof v);
        (void)r;
        if (op == Op::Quit)
            return nullptr;
    }
}

int AgmSink::call(Op op)
{
    if (!ctl_ok_)
        return -ECHILD;
    op_.store(uint32_t(op), std::memory_order_release);
    uint64_t v = 1;
    if (::write(req_fd_, &v, sizeof v) != ssize_t(sizeof v) || !read_all(done_fd_, v))
        return -EIO;
    return rc_.load(std::memory_order_acquire);
}

int AgmSink::put_gain()
{
    if (!session_ || !vol_miid_)
        return 0;
    uint32_t g = gain_q13_.load(std::memory_order_acquire);
    int rc = aif_param(aif_, vol_miid_, kParamGain, &g, sizeof g);
    if (rc)
        fail("volume gain", rc);
    return rc;
}

void AgmSink::tell_dac()
{
    if (!*fd::board::kDacRateFile)
        return;
    constexpr uint32_t kCodes[] = {32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
    const uint32_t* c = std::find(std::begin(kCodes), std::end(kCodes), rate_);
    if (c == std::end(kCodes))
        return;
    char w[24];
    int n = snprintf(w, sizeof w, "w 1000b %x", unsigned(c - kCodes));
    int f = ::open(fd::board::kDacRateFile, O_WRONLY | O_CLOEXEC);
    bool ok = f >= 0 && ::write(f, w, size_t(n)) == n;
    int e = errno;
    if (f >= 0)
        ::close(f);
    if (!ok)
        fprintf(stderr, "funeos: dac rate %u not written: %s\n", rate_, strerror(e));
}

bool AgmSink::set_fine_gain(uint32_t q13)
{
    gain_q13_.store(q13, std::memory_order_release);
    if (!ctl_ok_)
        return false;
    uint64_t v = 1;
    if (::write(greq_fd_, &v, sizeof v) != ssize_t(sizeof v) || !read_all(gdone_fd_, v))
        return false;
    return grc_.load(std::memory_order_acquire) == 0;
}

void AgmSink::on_event(uint32_t, agm_event_cb_params* p, void* self)
{
    if (!p || !self || p->event_id != kEventWatermark)
        return;
    uint64_t v = 0;
    ssize_t r = ::read(static_cast<AgmSink*>(self)->efd_, &v, sizeof v);
    (void)r;
}

int AgmSink::fail(const char* step, int rc)
{
    fprintf(stderr, "funeos: agm %s failed: %d\n", step, rc);
    return rc ? rc : -EIO;
}

bool AgmSink::agm_up()
{
    if (inited_)
        return true;
    int rc = agm_init();
    if (rc) {
        fail("init", rc);
        return false;
    }
    size_t n = 0;
    rc = agm_get_aif_info_list(nullptr, &n);
    if (rc || !n || n > kMaxAifs) {
        fail("aif count", rc ? rc : -ENODEV);
        return false;
    }
    aif_info list[kMaxAifs];
    rc = agm_get_aif_info_list(list, &n);
    if (rc) {
        fail("aif list", rc);
        return false;
    }
    for (size_t i = 0; i < n && !inited_; i++) {
        if (strncmp(list[i].aif_name, kIntf, AIF_NAME_MAX_LEN) == 0) {
            aif_ = uint32_t(i);
            inited_ = true;
        }
    }
    if (!inited_)
        fail("aif MI2S-LPAIF_VA-RX-PRIMARY", -ENODEV);
    return inited_;
}

int AgmSink::do_open()
{
    if (!agm_up())
        return -ENODEV;
    tell_dac();
    uint64_t ring = uint64_t(want_period_) * want_count_ * kFrameBytes;
    agm_media_config mc{rate_, kChannels, AGM_FORMAT_PCM_S32_LE, AGM_DATA_FORMAT_FIXED_POINT};
    uint8_t md[128];
    const Kv dg[] = {{kKeyDevice, kDeviceHeadphone}};
    const Kv dc[] = {{kKeyRate, rate_}, {kKeyBits, kBits}, {kKeyGain, 0}};
    const Kv sg[] = {{kKeyStream, kStreamUll}, {kKeyInstance, kInstance}};
    const Kv sc[] = {{kKeyVolume, 0}};
    const char* step = nullptr;
    int rc = 0;
    if ((rc = agm_aif_set_media_config(aif_, &mc)))
        step = "aif media config";
    else if ((rc = agm_aif_set_metadata(aif_, metadata(md, dg, 1, dc, 3), md)))
        step = "aif metadata";
    else if ((rc = agm_session_set_metadata(kSession, metadata(md, sg, 2, sc, 1), md)))
        step = "session metadata";
    else if ((rc = agm_session_aif_connect(kSession, aif_, true)))
        step = "aif connect";
    else
        connected_ = true;
    size_t tsize = 0;
    if (!step && (rc = agm_session_aif_get_tag_module_info(kSession, aif_, nullptr, &tsize)))
        step = "tag info size";
    if (!step && (!tsize || tsize > sizeof tags_)) {
        rc = -E2BIG;
        step = "tag info size";
    }
    if (!step && (rc = agm_session_aif_get_tag_module_info(kSession, aif_, tags_, &tsize)))
        step = "tag info";
    uint32_t ep = step ? 0 : miid_of(tags_, tsize, kTagShmemEp), hw = step ? 0 : miid_of(tags_, tsize, kTagHwEpRx),
             conv = step ? 0 : miid_of(tags_, tsize, kTagPcmConv);
    vol_miid_ = step || !kDspFineGain ? 0 : miid_of(tags_, tsize, kTagVolume);
    if (!step && (!ep || !hw || (kDspFineGain && !vol_miid_))) {
        rc = -ENOENT;
        step = "graph modules";
    }
    if (!step && (rc = agm_session_open(kSession, AGM_SESSION_DEFAULT, &handle_)))
        step = "session open";
    else if (!step)
        session_ = true;
    if (!step && conv && (rc = pcm_out(aif_, conv)))
        step = "pcm converter";
    uint32_t g = gain_q13_.load(std::memory_order_acquire);
    if (!step && vol_miid_ && (rc = aif_param(aif_, vol_miid_, kParamGain, &g, sizeof g)))
        step = "volume gain";
    uint32_t pm = kPowerModeXoOff;
    if (!step && (rc = aif_param(aif_, hw, kParamPowerMode, &pm, sizeof pm)))
        step = "power mode";
    if (!step) {
        agm_session_config cfg{};
        cfg.dir = RX;
        cfg.sess_mode = AGM_SESSION_DEFAULT;
        cfg.data_mode = AGM_DATA_PUSH_PULL;
        cfg.start_threshold = cfg.stop_threshold = uint32_t(ring);
        agm_buffer_config bc{want_count_, size_t(want_period_) * kFrameBytes, 0};
        if ((rc = agm_session_set_config(handle_, &cfg, &mc, &bc)))
            step = "set config";
    }
    if (!step && (rc = agm_session_get_buf_info(kSession, &buf_, DATA_BUF | POS_BUF)))
        step = "buffer info";
    if (!step && (buf_.data_buf_size != int32_t(ring) || buf_.pos_buf_size < int32_t(sizeof(PosBuf)))) {
        rc = -EINVAL;
        step = "buffer sizes";
    }
    if (!step) {
        void* r = mmap(nullptr, size_t(ring), PROT_READ | PROT_WRITE, MAP_SHARED, buf_.data_buf_fd, 0);
        void* p = r == MAP_FAILED ? MAP_FAILED
                                  : mmap(nullptr, size_t(buf_.pos_buf_size), PROT_READ | PROT_WRITE, MAP_SHARED,
                                         buf_.pos_buf_fd, 0);
        if (r == MAP_FAILED || p == MAP_FAILED) {
            rc = -errno;
            step = "mmap";
            if (r != MAP_FAILED)
                munmap(r, size_t(ring));
        } else {
            ring_ = static_cast<uint8_t*>(r);
            pos_ = static_cast<PosBuf*>(p);
            ring_bytes_ = uint32_t(ring);
            memset(ring_, 0, ring_bytes_);
        }
    }
    if (!step && (rc = agm_session_register_cb(kSession, on_event, AGM_EVENT_MODULE, this)))
        step = "event callback";
    if (!step) {
        mark_bytes_ = ring_bytes_ / 2 / kFrameBytes * kFrameBytes;
        uint32_t quarter = ring_bytes_ / 4 / kFrameBytes * kFrameBytes;
        uint32_t levels[3] = {2, quarter, quarter + mark_bytes_};
        alignas(agm_event_reg_cfg) uint8_t ev[sizeof(agm_event_reg_cfg) + sizeof levels] = {};
        agm_event_reg_cfg* er = reinterpret_cast<agm_event_reg_cfg*>(ev);
        er->module_instance_id = ep;
        er->event_id = kEventWatermark;
        er->event_config_payload_size = sizeof levels;
        er->is_register = 1;
        memcpy(er->event_config_payload, levels, sizeof levels);
        if ((rc = agm_session_register_for_events(kSession, er)))
            step = "watermark";
    }
    if (!step && (rc = agm_session_prepare(handle_)))
        step = "prepare";
    if (!step)
        return 0;
    rc = fail(step, rc);
    do_close();
    return rc;
}

void AgmSink::do_close()
{
    if (session_) {
        int rc = started_ ? agm_session_stop(handle_) : 0;
        if (rc)
            fprintf(stderr, "funeos: agm stop failed: %d\n", rc);
        agm_session_register_cb(kSession, nullptr, AGM_EVENT_MODULE, this);
        rc = agm_session_close(handle_);
        if (rc)
            fprintf(stderr, "funeos: agm close failed: %d\n", rc);
    } else if (connected_) {
        agm_session_aif_connect(kSession, aif_, false);
    }
    if (ring_)
        munmap(ring_, ring_bytes_);
    if (pos_)
        munmap(pos_, size_t(buf_.pos_buf_size));
    if (buf_.data_buf_fd >= 0)
        ::close(buf_.data_buf_fd);
    if (buf_.pos_buf_fd >= 0)
        ::close(buf_.pos_buf_fd);
    buf_ = agm_buf_info{-1, 0, -1, 0};
    ring_ = nullptr;
    pos_ = nullptr;
    ring_bytes_ = 0;
    handle_ = 0;
    vol_miid_ = 0;
    session_ = connected_ = false;
}

bool AgmSink::open(const PcmFormat& in, SinkInfo& info, const SinkRequest& req)
{
    close();
    refused_ = broken_ = false;
    last_err_ = 0;
    uint32_t rate = in.pad & kDopFlag || in.channels > kChannels ? 0 : run_rate(in.rate);
    bool staged_exact = req.exact && in.rate != rate;
    if (!rate ||
        (staged_exact && (!req.period || !req.count))) {
        refused_ = true;
        return false;
    }
    rate_ = rate;
    if (in.rate == rate_) {
        stage_.off();
    } else if (!stage_.setup(in.rate, rate_)) {
        if (!stage_.lock_err()) {
            refused_ = true;
            return false;
        }
        last_err_ = stage_.lock_err();
        fprintf(stderr, "funeos: agm rate stage lock failed: %s\n", strerror(last_err_));
        return false;
    }
    SinkGeometry g = sink_geometry(rate_, req, 32, 0, 2, 0);
    if (staged_exact) {
        uint64_t out = (uint64_t(req.period) * req.count * rate_ + in.rate - 1) / in.rate;
        g = SinkGeometry{req.period, uint32_t((out + req.period - 1) / req.period) + 1};
    }
    if (uint64_t(g.period) * g.count * kFrameBytes > UINT32_MAX / 2) {
        last_err_ = EINVAL;
        return false;
    }
    want_period_ = g.period;
    want_count_ = g.count;
    int rc = call(Op::Open);
    if (rc) {
        last_err_ = rc < 0 ? -rc : rc;
        stage_.off();
        return false;
    }
    uint32_t buffer = g.period * g.count;
    uint32_t start = req.start_one ? g.period
                     : req.start   ? uint32_t(std::min<uint64_t>(uint64_t(req.start) * rate_ / in.rate, buffer))
                                   : buffer;
    open_ = true;
    started_ = false;
    period_bytes_ = g.period * kFrameBytes;
    start_bytes_ = start * kFrameBytes;
    wpos_ = rpos_ = 0;
    last_index_ = 0;
    in_rate_ = in.rate;
    arm(false);
    info.format = OutFormat::S32;
    info.channels = kChannels;
    info.period = req.exact ? req.period : uint32_t(uint64_t(g.period) * in.rate / rate_);
    info.buffer = req.exact ? req.period * req.count : uint32_t(uint64_t(buffer) * in.rate / rate_);
    return true;
}

bool AgmSink::read_index(uint32_t& index) const
{
    for (int i = 0; i < 8; i++) {
        uint32_t a = pos_->frames;
        uint32_t r = pos_->index;
        uint32_t b = pos_->frames;
        if (a == b) {
            index = r;
            return true;
        }
    }
    return false;
}

bool AgmSink::start()
{
    uint32_t index = 0;
    if (!read_index(index) || index != 0) {
        broken_ = true;
        last_err_ = EPROTO;
        fprintf(stderr, "funeos: agm read index %u before the start\n", index);
        return false;
    }
    int rc = call(Op::Start);
    if (rc) {
        broken_ = true;
        last_err_ = rc < 0 ? -rc : rc;
        fprintf(stderr, "funeos: agm start failed: %d\n", rc);
        return false;
    }
    started_ = true;
    last_index_ = 0;
    last_ns_ = boot_ns();
    return true;
}

void AgmSink::refresh()
{
    uint32_t index = 0;
    if (!started_ || !read_index(index) || index >= ring_bytes_)
        return;
    int64_t now = boot_ns();
    uint64_t d = (uint64_t(index) + ring_bytes_ - last_index_) % ring_bytes_;
    int64_t el = now - last_ns_;
    if (el > 0) {
        uint64_t expect = uint64_t(el) * byte_rate() / 1000000000;
        if (expect > d + ring_bytes_ / 2)
            d += (expect - d + ring_bytes_ / 2) / ring_bytes_ * ring_bytes_;
    }
    last_index_ = index;
    last_ns_ = now;
    if (!d)
        return;
    zero(rpos_, std::min(rpos_ + d, wpos_));
    rpos_ += d;
}

void AgmSink::zero(uint64_t from, uint64_t to)
{
    if (to <= from)
        return;
    if (to - from >= ring_bytes_) {
        memset(ring_, 0, ring_bytes_);
        return;
    }
    uint32_t at = uint32_t(from % ring_bytes_), n = uint32_t(to - from);
    uint32_t first = std::min(n, ring_bytes_ - at);
    memset(ring_ + at, 0, first);
    memset(ring_, 0, n - first);
}

void AgmSink::copy_in(const uint8_t* p, uint32_t bytes)
{
    uint32_t at = uint32_t(wpos_ % ring_bytes_);
    uint32_t first = std::min(bytes, ring_bytes_ - at);
    memcpy(ring_ + at, p, first);
    memcpy(ring_, p + first, bytes - first);
}

void AgmSink::arm(bool on)
{
    uint64_t v = 0;
    ssize_t r = ::read(efd_, &v, sizeof v);
    if (on) {
        v = kArmed;
        r = ::write(efd_, &v, sizeof v);
    }
    (void)r;
}

int AgmSink::put_frames(const uint8_t* p, uint32_t frames)
{
    uint32_t done = 0, seen = last_index_;
    int64_t still = 0;
    while (done < frames) {
        refresh();
        if (started_ && rpos_ > wpos_) {
            xruns_++;
            wpos_ = rpos_ / kFrameBytes * kFrameBytes + period_bytes_;
            if (recover_)
                recover_(recover_ctx_, 0);
        }
        uint64_t ahead = wpos_ - rpos_;
        uint32_t room = ahead >= ring_bytes_ ? 0 : uint32_t((ring_bytes_ - ahead) / kFrameBytes);
        if (!room) {
            if (!started_) {
                if (!start())
                    return done ? int(done) : -1;
                continue;
            }
            if (quit_ && quit_->load(std::memory_order_relaxed))
                break;
            if (last_index_ != seen) {
                seen = last_index_;
                still = 0;
            }
            if (still > kStillNs) {
                last_err_ = ETIMEDOUT;
                break;
            }
            uint64_t need = uint64_t(std::min(frames - done, period_bytes_ / kFrameBytes)) * kFrameBytes;
            long ns = long(std::clamp<uint64_t>(need * 1000000000 / byte_rate(), 1000000,
                                                uint64_t(period_bytes_) * 1000000000 / byte_rate()));
            timespec s{0, ns};
            nanosleep(&s, nullptr);
            still += ns;
            continue;
        }
        uint32_t n = std::min(room, frames - done);
        copy_in(p + size_t(done) * kFrameBytes, n * kFrameBytes);
        wpos_ += uint64_t(n) * kFrameBytes;
        done += n;
        if (!started_ && wpos_ - rpos_ >= start_bytes_ && !start())
            return int(done);
    }
    if (started_ && wpos_ - rpos_ >= ring_bytes_)
        arm(true);
    return int(done);
}

bool AgmSink::put(void* ctx, const uint8_t* bytes, uint32_t frames)
{
    AgmSink* s = static_cast<AgmSink*>(ctx);
    int r = s->put_frames(bytes, frames);
    s->put_left_ = r > 0 ? frames - uint32_t(r) : frames;
    s->put_err_ = r < 0 ? r : 0;
    return s->put_left_ == 0;
}

int AgmSink::write(const void* data, uint32_t frames)
{
    if (!open_ || broken_)
        return -1;
    if (!stage_.active())
        return put_frames(static_cast<const uint8_t*>(data), frames);
    uint32_t used = 0;
    put_left_ = 0;
    put_err_ = 0;
    if (stage_.run(data, frames, OutFormat::S32, put, this, &used))
        return int(frames);
    uint32_t back = uint32_t(uint64_t(put_left_) * in_rate_ / rate_);
    if (used > back)
        return int(used - back);
    return put_err_;
}

bool AgmSink::position(uint32_t& delay, timespec& ts)
{
    if (!open_)
        return false;
    refresh();
    uint64_t q = (wpos_ > rpos_ ? wpos_ - rpos_ : 0) / kFrameBytes;
    delay = stage_.active() ? uint32_t(q * in_rate_ / rate_) + stage_.delay() : uint32_t(q);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return true;
}

int64_t AgmSink::deep_wait_ns(int64_t period_ns)
{
    if (!open_ || !started_)
        return period_ns;
    refresh();
    uint64_t ahead = wpos_ > rpos_ ? wpos_ - rpos_ : 0;
    if (ahead <= mark_bytes_)
        return period_ns;
    arm(true);
    return std::max(period_ns, int64_t((ahead - mark_bytes_) * 1000000000 / byte_rate()));
}

bool AgmSink::flush()
{
    if (!open_)
        return true;
    stage_.reset();
    refresh();
    memset(ring_, 0, ring_bytes_);
    if (started_) {
        wpos_ = rpos_ / kFrameBytes * kFrameBytes + period_bytes_;
    } else {
        wpos_ = rpos_ = 0;
    }
    arm(false);
    return true;
}

void AgmSink::push_tail()
{
    if (!open_ || broken_)
        return;
    if (stage_.active())
        stage_.flush(OutFormat::S32, put, this);
    if (!started_ && wpos_ > rpos_)
        start();
}

void AgmSink::drain()
{
    if (!open_)
        return;
    push_tail();
    if (!started_)
        return;
    long period_us = long(uint64_t(period_bytes_) * 1000000 / byte_rate());
    long limit_us = long(uint64_t(ring_bytes_) * 2000000 / byte_rate()) + 200000;
    for (long waited = 0; waited < limit_us; waited += period_us / 2 + 1) {
        refresh();
        if (wpos_ <= rpos_)
            break;
        timespec s{0, (period_us / 2 + 1) * 1000};
        nanosleep(&s, nullptr);
    }
}

void AgmSink::close()
{
    stage_.reset();
    if (open_)
        call(Op::Close);
    open_ = started_ = false;
    wpos_ = rpos_ = 0;
    if (efd_ >= 0)
        arm(false);
}

std::unique_ptr<Sink> agm_sink()
{
    return std::make_unique<AgmSink>();
}

}
