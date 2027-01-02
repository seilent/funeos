#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "../board/board.h"
#include "glproto.h"

namespace fd {

constexpr uint64_t kGlAsBytes = board::kGlAsFloorKb << 10;
constexpr uint64_t kGlLogCap = 65536;
constexpr uint64_t kGlNproc = 8;
constexpr size_t kGlSockBurst = 176;
constexpr size_t kGlSockNeed = kGlInFlight * 2 * glproto::kMsgMax + kGlSockBurst * 1024;

enum class GlState { Off, Starting, Up, Gone };

enum class GlFault { None, Refused, Init, Exit, Hung, Bad };
enum class GlRefuse { None, NotUp, Full, Known, Bad, Spans, NoTail, Pend, Again, Send };

struct GlConfig {
    std::string exe, libs = board::kGlLibDir, data_dir, run_dir, boot_id = "/proc/sys/kernel/random/boot_id", version;
    std::string nogpu, no_helper;
    uid_t uid = board::kGlId;
    gid_t gid = board::kGlId;
    bool drop = true, root_owned = true, debug = false, writer = false, slot_read = false, package = false;
    uint64_t as_bytes = kGlAsBytes, nofile = board::kGlNofile;
    int sock_buf = (int)kGlSockNeed;
    static constexpr bool kEnds = board::kGlLoss == board::GlLoss::End;
    int64_t init_ns = kEnds ? 10000000000 : 2000000000, ack_ns = kEnds ? board::kGlHungNs : 500000000;
    int64_t late_ns = board::kGlLateNs, hung_ns = board::kGlHungNs;
    int64_t reap_ns = board::kGlReapNs, quiet_ns = 35000000000, well_ns = 660000000000, init_reap_ns = 30000000000;
    uint64_t well_frames = 600;
    int64_t (*clock)() = nullptr;
    pid_t (*reap)(pid_t, int*) = nullptr;
    ssize_t (*sock_send)(int, const msghdr*, int) = nullptr;
    void (*write_hook)() = nullptr;
    std::vector<std::string> env;
};

struct GlStats {
    uint64_t frames = 0, done = 0, late = 0, hung = 0, exits = 0, bad = 0, extra_fds = 0;
    int fences = 0;
};

struct GlMissed {
    glproto::Missed m;
    int n = 0;
    uint32_t sent = 0;
    bool kept = false, again = false;
    int64_t at = 0;
};

template <int N> struct GlTail {
    const glproto::Spans* tail_ = nullptr;
    std::vector<GlMissed> missed_, missed_out_;
};

template <> struct GlTail<0> {
};

class GlClient : GlTail<board::kGlUpSpans> {
public:
    explicit GlClient(GlConfig c);
    ~GlClient();
    GlClient(const GlClient&) = delete;
    GlClient& operator=(const GlClient&) = delete;

    bool start();
    void stop();
    void abort(GlFault f, const std::string& why) { fail(f, why); }
    void service();
    void files();
    void flush_files();
    void pump(int max_ms);
    bool wait_up();
    bool wait_acks();
    bool wait_frame(uint32_t seq);

    bool import(uint32_t id, int dmabuf, uint32_t w, uint32_t h, uint32_t pitch, uint32_t fourcc, glproto::Role role);
    bool imported(uint32_t id) const;
    bool known(uint32_t id) const { return imps_.count(id) > 0; }
    bool forget(uint32_t id);
    bool make(uint32_t late);
    uint32_t made() const { return made_; }
    uint32_t making() const { return making_; }
    GlRefuse frame(uint32_t seq, const GlFrameCmd& cmd);
    GlRefuse spans(uint32_t seq);
    void named(const char* name) { next_name_ = name; }
    bool pend_ready();
    size_t queued_frames() const { return frames_.size(); }
    void set_tail(const glproto::Spans* t);
    void take_missed(std::vector<GlMissed>& out);
    bool complete(uint32_t seq) const;
    int fence(uint32_t seq) const;
    int64_t done_at(uint32_t seq) const;
    int64_t sent_at(uint32_t seq) const;
    void release(uint32_t seq);
    uint32_t failed(uint32_t seq, uint32_t& target, uint32_t& draws) const;

    void poll_fds(std::vector<pollfd>& out) const;
    int64_t next_deadline() const;

    GlState state() const { return state_; }
    GlFault fault() const { return fault_; }
    const std::string& why() const { return why_; }
    pid_t pid() const { return pid_; }
    bool reaped() const { return reaped_; }
    bool was_up() const { return was_up_; }
    const char* mark() const { return mark_; }
    const GlConfig& config() const { return cfg_; }
    uint32_t caps() const { return caps_; }
    const GlStats& stats() const { return stats_; }
    std::string pend_path() const { return cfg_.data_dir + "/gpu.pend"; }
    std::string hang_path() const { return cfg_.data_dir + "/gpu.hang"; }
    std::string down_path() const { return cfg_.data_dir + "/shutdown.id"; }
    std::string fail_path() const { return cfg_.data_dir + "/gpufail"; }
    std::string hung_path() const { return cfg_.run_dir + "/gpuhung"; }
    int fails() const;
    int fail_count() const { return fail_n_.load(); }
    int send_errno() const { return send_errno_; }

private:
    struct Imp {
        glproto::Role role = glproto::Role::Layer;
        uint32_t w = 0, h = 0;
        bool acked = false, forgetting = false;
        int64_t deadline = 0;
    };
    struct Pend {
        uint32_t seq = 0;
        bool done = false, signaled = false, late = false;
        int fence = -1;
        int64_t late_at = 0, hung_at = 0, done_at = -1, sent_at = -1;
        uint32_t err = 0, target = 0, draws = 0;
        const char* name = "";
        int64_t at = 0;
    };

    int64_t now() const;
    bool refuse(const std::string& why, const char* mark = "helper");
    void fail(GlFault f, const std::string& why);
    void sever(int64_t reap);
    bool reap_try();
    void stop_end();
    static std::string imp_words(uint32_t id, const Imp& i);
    std::string gone_work() const;
    std::string gone_memory() const;
    std::string gone_exit() const;
    void gone_say(const std::string& books);
    void mark_hung();
    bool write_pend();
    std::string pend_line() const { return pend_id_ + (well_ ? "\ndrawn\n" : "\n"); }
    std::string exempt(const std::string& id) const;
    void want_locked(int pend, std::string fail);
    std::string count_line(int n) const;
    void apply(int pend, const std::string& fail);
    void writer();
    void read_all();
    void on_msg(const unsigned char* m, ssize_t n, int fd);
    GlRefuse send(const void* m, size_t n, int fd = -1);
    GlRefuse send_spans(const void* head, size_t n);
    bool missed(const glproto::Missed& m);
    void missed_sent(uint32_t seq);
    void missed_done(uint32_t seq);
    GlRefuse sent_why();
    void track(uint32_t seq, int64_t t);
    void fence_say(const Pend& p, int64_t t);
    void close_fences();
    const Pend* find(uint32_t seq) const;

    GlConfig cfg_;
    GlState state_ = GlState::Off;
    GlFault fault_ = GlFault::None;
    std::string why_;
    int sock_ = -1, send_errno_ = 0, fence_lines_ = 0;
    pid_t pid_ = -1;
    bool reaped_ = true, hung_written_ = false, pend_on_ = false, pend_flush_ = false,
         fence_named_ = false, was_up_ = false, closed_ = false, stopping_ = false, gone_open_ = false,
         gone_keep_ = false;
    int exit_ = 0;
    int64_t gone_at_ = 0;
    const char* next_name_ = "";
    Pend sent_, done_;
    const char* mark_ = nullptr;
    uint32_t caps_ = 0, made_ = 0, making_ = glproto::kLates;
    int64_t make_at_ = 0, make_until_ = 0;
    int64_t init_at_ = 0, started_at_ = 0, reap_until_ = 0, reap_win_ = 0;
    uint64_t done_base_ = 0;
    std::atomic<bool> pend_drop_{false}, live_{false}, well_{false};
    std::atomic<int> inflight_{0};
    std::atomic<int64_t> busy_at_{0}, first_done_{-1};
    std::atomic<uint32_t> clean_{0};
    std::map<uint32_t, Imp> imps_;
    glproto::Frame out_;
    alignas(8) unsigned char in_[glproto::kMsgMax];
    std::vector<Pend> frames_;
    GlStats stats_;
    std::string pend_id_;
    std::atomic<int> fail_n_{0};
    std::thread wr_;
    std::mutex wmu_;
    std::condition_variable wcv_;
    int want_pend_ = -1;
    std::string want_fail_;
    bool wbusy_ = false, wquit_ = false;
};

const char* gl_fault_name(GlFault f);
const char* gl_refuse_name(GlRefuse r);
int gl_read_count(const std::string& path);
bool gl_execs(mode_t mode, uid_t fu, gid_t fg, uid_t uid, gid_t gid);
bool gl_write_count(const std::string& path, int v);
bool gl_write_down(const std::string& data_dir, const std::string& boot_id);
uint64_t gl_as_bytes(uint64_t pool_kb, uint64_t owned_kb);

}
