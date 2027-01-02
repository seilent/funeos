#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <thread>
#include <time.h>
#include <type_traits>
#include <utility>
#include <vector>

#include "glclient.h"
#include "gpualloc.h"
#include "gpuslot.h"

namespace fd {

struct PanDone;

using GpuAlloc = std::conditional_t<(board::kGlUpSpans > 0), ShmFile, DrmDumb>;
using GpuTargetAlloc = std::conditional_t<board::kGlReadOut, DrmDumb, GpuAlloc>;

template <class Pool, class Target> struct GpuAllocs {
    Pool pool_alloc;
    Target target_alloc;
    Pool& pool() { return pool_alloc; }
    Target& target() { return target_alloc; }
};

template <class One> struct GpuAllocs<One, One> {
    One alloc;
    One& pool() { return alloc; }
    One& target() { return alloc; }
};

inline bool gpu_pool_attach(DrmDumb&) { return true; }

inline bool gpu_pool_attach(ShmFile& a) { return a.attach(board::kGlBufDir); }

constexpr uint64_t kGpuPage = 4096;

constexpr int gpu_alloc_w(const GpuSlotSize& s)
{
    return (s.w + GpuAlloc::kWidthAlign - 1) & ~(GpuAlloc::kWidthAlign - 1);
}

constexpr uint64_t gpu_buf_bytes(int w, int h, uint64_t align)
{
    uint64_t pitch = ((uint64_t)w * 4 + align - 1) / align * align;
    return (pitch * (uint64_t)h + kGpuPage - 1) / kGpuPage * kGpuPage;
}

constexpr uint64_t gpu_dumb_bytes(int w, int h)
{
    return gpu_buf_bytes(w, h, GpuAlloc::kPitchAlign);
}

constexpr int kGpuTargetCopies = board::kGlReadOut ? 3 : 1;

constexpr uint64_t gpu_target_bytes() { return gpu_buf_bytes(kPortraitW, kPortraitH, GpuTargetAlloc::kPitchAlign); }

constexpr int kGpuWinLayers = board::kDisplay == board::Display::Fbdev ? 2 : 0;
constexpr int kGpuWinDumps = board::kDisplay == board::Display::Fbdev ? 2 : 0;
constexpr uint32_t kGpuPartMark = 0xFFFFFFFFu;

inline uint64_t gpu_pool_bytes(const std::vector<GpuSlotSize>& classes, int targets)
{
    uint64_t n = (uint64_t)(targets * kGpuTargetCopies) * gpu_target_bytes();
    n += (uint64_t)(kGpuWinLayers * GpuAlloc::kCpuCopies + kGpuWinDumps) * gpu_dumb_bytes(kPortraitW, kPortraitH);
    for (const GpuSlotSize& k : classes)
        n += (uint64_t)std::max(0, k.bufs) * (k.group ? 1 : GpuAlloc::kCpuCopies) *
             gpu_dumb_bytes(gpu_alloc_w(k), gpu_alloc_h(k));
    return n;
}

inline uint64_t gpu_file_bytes(const std::vector<GpuSlotSize>& classes)
{
    uint64_t n = (uint64_t)(kGpuWinLayers + kGpuWinDumps) * gpu_dumb_bytes(kPortraitW, kPortraitH);
    for (const GpuSlotSize& k : classes)
        if (!k.group)
            n += (uint64_t)std::max(0, k.bufs) * gpu_dumb_bytes(gpu_alloc_w(k), gpu_alloc_h(k));
    return n;
}

template <int N> struct GpuTails {
    std::vector<glproto::SpansT<N>> tails_, tails_out_;
    std::vector<glproto::Span> lost_spans_;
    std::vector<GlMissed> missed_spans_;
    struct {
        std::mutex mu;
        std::condition_variable cv;
        std::thread th;
        size_t want[2] = {};
        std::atomic<size_t> lack[2] = {SIZE_MAX, SIZE_MAX};
        bool quit = false;
        int64_t short_at = 0;
    } words_;
    struct Give {
        enum Step : uint8_t { Forget, Clear, Import, Ack };
        size_t at = 0;
        Step step = Forget;
    };
    std::vector<Give> gives_in_, gives_;
    std::atomic<int> giving_{0};
};

template <> struct GpuTails<0> {
};

template <bool> struct GpuWin {
    GpuBuf lay_[2], dump_[2];
};

template <> struct GpuWin<false> {
};

struct GpuMail {
    std::vector<std::pair<uint32_t, GlFrameCmd>> v;
    size_t n = 0;

    void clear() { n = 0; }
    void swap(GpuMail& o)
    {
        v.swap(o.v);
        std::swap(n, o.n);
    }
    void push(uint32_t seq, const GlFrameCmd& c)
    {
        if (n == v.size())
            v.emplace_back();
        v[n].first = seq;
        gl_copy(v[n++].second, c);
    }
};

class GpuDevice : GpuTails<board::kGlUpSpans>, GpuWin<board::kDisplay == board::Display::Fbdev> {
public:
    void gpu_open(const GlConfig& c, const std::vector<GpuSlotSize>& classes, bool nogpu, bool depth2 = false);
    std::vector<SlotBuf> gpu_pool(std::vector<int>* cls = nullptr) const;
    void gpu_attach(SlotTable* t);
    void gpu_detach();
    void gpu_depth(int d);
    void gpu_unqueue();
    int64_t gpu_due(int64_t now) const;
    int64_t gpu_vblank(int64_t now) const;
    int64_t gpu_last_ns(int64_t now, int64_t& due, uint32_t& seq) const;
    bool gpu_up() const { return gpu_up_.load(); }
    bool gpu_off() const;
    uint32_t gpu_made() const { return late_made_.load(std::memory_order_acquire); }
    void gpu_make(uint32_t late);
    const char* gpu_ground_lost() const
    {
        const uint32_t id = ground_lost_.load(std::memory_order_acquire);
        return id < glproto::kLates ? glproto::kLateNames[id] : nullptr;
    }
    bool gpu_after() const;
    void gpu_files();
    void gpu_word_room(int w, int h);
    bool gpu_word_short(int cols, int rows, int half) const;
    bool gpu_text_short(const uint32_t* ids, int n);
    long gpu_files_left() const;
    bool gpu_book_room(const uint32_t* ids, int n);
    bool gpu_gave() const { return gpu_gave_.load(std::memory_order_acquire); }
    void gpu_gave_read();
    void gpu_book(bool on) { gpu_book_.store(on, std::memory_order_release); }
    void gpu_give(uint32_t id);
    bool gpu_giving();
    GpuPost gpu_present(const GlFrameCmd& cmd, GlPostParts& parts, uint32_t& seq);
    GpuPost gpu_flatten(const GlFrameCmd& cmd, int slot, int buf, uint32_t& seq);
    bool gpu_rest_copy(uint32_t target, int slot = 0, uint32_t layer = 0, uint32_t version = 0, bool slim = false,
                       const Rect* rows = nullptr);
    GpuPost gpu_spans_only(uint32_t& seq);
    void gpu_part(const Rect* parts, const Rect* painted, int n);
    void gpu_part_end();
    void gpu_readback(bool on);
    const char* gpu_slot_read(int slot, int buf, int w, int h, std::vector<uint32_t>& out);
    uint32_t gpu_posted_seq() const;
    bool gpu_flats_idle() const;
    bool gpu_flats_fit(int n) const;
    uint32_t last_flat_seq() const;
    void gpu_flats_lost(std::vector<uint32_t>& out);
    GpuWhy gpu_why() const;
    GpuLand gpu_land(uint32_t seq) const;
    uint32_t gpu_lost_gen() const { return lost_gen_.load(std::memory_order_acquire); }
    uint32_t gpu_done_seq() const { return gdone_.load(std::memory_order_acquire); }
#ifndef FD_ALSA
    void gpu_keep_posted(bool on) { keep_posted_ = on; }
    bool gpu_posted(GlFrameCmd& out) const;
    static inline void (*shot_screen)(const GpuDevice& p, uint32_t seq, uint32_t* px, int stride) = nullptr;
    static inline std::atomic<void (*)(bool read)> event_hold{nullptr};
#endif
    GpuStats gpu_stats() const;
    bool gpu_short() { return gpu_short_.load(std::memory_order_acquire) && gpu_short_.exchange(false); }
#if FD_DEVCTL
    static inline std::atomic<int> dev_refuse{0};
#endif
    int gpu_fails() const { return gl_ ? gl_->fail_count() : 0; }
    int gpu_flights() const { return gpu_in_flight(); }

protected:
    GpuDevice() = default;
    GpuAlloc& gpu_alloc() { return alloc_.pool(); }
    GpuTargetAlloc& gpu_target_alloc() { return alloc_.target(); }
    inline bool gpu_poll(std::vector<pollfd>& f, int64_t& d);
    inline int64_t gpu_deadline(int64_t d) const;
    void gpu_service();
    void gpu_retire_lost();
    inline void gpu_unshow();
    inline void gpu_show(int t);
    inline void gpu_times(PanDone& d, bool target) const;
    void gpu_hand_at(int64_t shown)
    {
        hand_ = {shown - flip_post_ns_ - flip_gpu_ns_, flip_seq_};
        hand_at_ = shown;
        hand_idx_ = flip_idx_;
    }
    inline void gpu_frame_begin();
    inline bool gpu_cpu_frame(Rect p);
    bool gpu_scoped() const { return gscope_; }
    inline void gpu_stale();
    inline bool gpu_busy() const;
    inline bool gpu_deep() const;
    inline bool gpu_claimable(bool pending, int pend_buf) const;
    inline void gpu_sleep();
    void gpu_describe(std::string& out) const;
    bool gpu_stop();
    void gpu_joined();
    void gpu_close();
    GpuPost gpu_win_post(int b, Rect rows, Rect own, uint32_t seq, int& t);
    uint32_t* gpu_win_px(int b) const;
    int gpu_win_dump(int i) const;
    void gpu_win_mark(GlFrameCmd* c, uint32_t seq);
    void gpu_win_count(const Rect& r);
    int gpu_in_flight() const;

private:
    enum class GState { Free, Gpu, Ready, Flipping, Shown };
    struct PoolBuf : GpuBuf {
        int logical_h = 0, cls = 0, top = 0;
        bool opaque = false, group = false;
    };

    static int64_t now_ns()
    {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
    }
    void gpu_bump();
    void gpu_done_store();
    void gpu_own_at(int i);
    int gpu_open_rows() const;
    int64_t gpu_spare() const;
    GpuHand gpu_hand(uint32_t idx) const
    {
        constexpr int64_t kHandAgeNs = 34000000;
        return hand_at_ && idx - hand_idx_ <= 3 && now_ns() - hand_at_ <= kHandAgeNs ? hand_ : GpuHand{};
    }
    void gpu_mixed(const char* what);
    bool gpu_kept(const GlClient& g) const;
    int ntgt() const { return ngb_; }
    inline int gpu_queued() const;
    int64_t due_at(int64_t now) const;
    void gpu_flip();
    int gpu_cut();
    void gpu_retire();
    void gpu_lost(const GlClient& g);
    void gpu_off_say(const char* fault, const std::string& why);
    struct Refused {
        int n = 0;
        uint32_t id = 0;
        int64_t at = 0;
    };
    Refused& gpu_refusals(uint32_t target, bool flat) { return refused_[!flat ? 0 : target ? 1 : 2]; }
    bool gpu_refused(const GlClient& g, uint32_t seq, uint32_t target, uint32_t draws, bool flat, const char* why);
    bool gpu_drawn(const GlClient& g, uint32_t seq, bool flat, bool& screen);
    bool gpu_mark(const GlClient& g, const char* word);
    void gpu_spans_open();
    void gpu_gives(GlClient& g);
    void gpu_word_run();
    void gpu_word_stop();
    void gpu_spans_post();
    void gpu_spans_back();
    void gpu_spans_swap();
    void gpu_spans_next(GlClient& g, size_t i);
    void gpu_spans_lost(size_t i);
    bool gpu_spans_missed(GlClient& g);
    void gpu_spans_drop();
    bool gpu_win_open(uint32_t id);
    uint64_t gpu_win_size() const;
    void gpu_win_close();
    bool gpu_win_import(GlClient& g);
    bool gpu_win_imported(const GlClient& g) const;
    bool gpu_win_done(GlClient& g);
    bool gpu_win_moves();
    void gpu_win_lost(const GlFrameCmd& c);
    bool gpu_part_mask(GlFrameCmd* c);
    void gpu_part_srcs(GlFrameCmd* c);
    void gpu_part_tail(int t, uint32_t seq);

    GpuAllocs<GpuAlloc, GpuTargetAlloc> alloc_;
    GpuBuf gbuf_[3];
    int ngb_ = 0;
    GState gst_[3] = {GState::Free, GState::Free, GState::Free};
    uint32_t gseq_[3] = {};
    uint32_t gpost_n_ = 0, gidx_[3] = {}, tlast_[3] = {};
    bool tfull_[3] = {true, true, true}, tstale_[3] = {}, gframe_[3] = {};
    int depth_ = 1;
    struct GpuHist {
        Rect r, parts[4];
        int n = 0;
    };
    GpuHist thist_[8];
    GlFrameCmd gsplit_, gcmd_;
    void gpu_split(GlFrameCmd& c, GlPostParts& parts, const Rect* up, int un);
    int64_t gpost_[3] = {}, gready_[3] = {}, gdone_at_[3] = {}, gsent_at_[3] = {}, flip_gpu_ns_ = -1;
    int64_t flip_ready_ns_ = -1, flip_post_ns_ = -1, flip_done_ns_ = -1, flip_sent_ns_ = -1;
    int64_t gready_last_ = 0;
    std::atomic<int64_t> gown_ns_{-1};
    uint32_t flip_seq_ = 0, flip_idx_ = 0, hand_idx_ = 0;
    int64_t hand_at_ = 0;
    GpuHand hand_;
    std::vector<PoolBuf> pool_;
    SlotTable* table_ = nullptr;
    std::vector<uint32_t> dropped_;
    std::vector<GpuOwnRect> dropped_own_;
    void gpu_dropped();
    std::atomic<uint32_t> gdone_{0};
    std::unique_ptr<GlClient> gl_;
    std::atomic<GlClient*> glp_{nullptr};
    GpuMail mail_, mail_out_;
    std::vector<const char*> names_, names_out_;
    void gpu_mail(uint32_t seq, const GlFrameCmd& c, const char* name)
    {
        mail_.push(seq, c);
        names_.push_back(name);
    }
    std::vector<uint32_t> flat_, flat_out_, flat_bad_, flat_lost_;
    Refused refused_[3];
#ifndef FD_ALSA
    bool keep_posted_ = false, have_posted_ = false;
    std::unique_ptr<GlFrameCmd> posted_;
#endif
    std::string gpu_off_;
    std::atomic<bool> gpu_up_{false}, gpu_offed_{false}, gpu_short_{false}, gpu_gave_{false}, gpu_book_{false};
    std::atomic<uint32_t> lost_gen_{0}, late_made_{0}, late_want_{glproto::kLates},
        ground_lost_{glproto::kLates};
    bool gpu_gone_ = false, gpu_imported_ = false, gpu_keep_ = false, gpu_off_said_ = false;
    GpuStats gstats_;
    uint32_t gpu_seq_ = 0, flat_seq_ = 0, cut_seq_ = 0;
    bool gscope_ = false, gafter_ = false, mixed_said_ = false;
    GpuWhy gwhy_ = GpuWhy::None;
};

}
