#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <utility>
#include <vector>

#include "../core/ifaces.h"
#include "../lib/cards.h"
#include "../lib/hold.h"
#include "../lib/m3u.h"
#include "../link/frame.h"
#include "../svc/builtin.h"
#include "swap.h"

namespace fd {

class Persist;
enum class SongUse : uint8_t;
class Snapshot;
class WebStreams;
struct WebPart;

constexpr int kWebDepthMax = 64;
constexpr size_t kWebNameUnits = 255;
constexpr int kWebWalkDepth = 16;
constexpr size_t kWebWalkDirs = 256;
constexpr const char* kWebDir = "web";
constexpr const char* kWebDevJail = "funeos/devtest/webui";
constexpr const char* kWebDevDir = ".web";
constexpr const char* kWebFatSync = "fat.sync";
constexpr uint64_t kWebDataMargin = 1 << 20;
constexpr uint64_t kWebPathRecBytes = 100;
constexpr const char* kWebTrashDir = "trash";
constexpr const char* kWebGoneDir = "gone";
constexpr const char* kWebSlots[2] = {"idx.a", "idx.b"};
constexpr uint64_t kWebSlotBytes = 1 << 20;
constexpr size_t kWebTrashBytes = 1 << 20;
constexpr size_t kWebSlotHead = 32;

enum class WebOrigin : uint8_t { File, List, Tracks };
enum class WebState : uint8_t { Intent, Done, Recovered };

enum class WebFs : uint8_t { Vfat, Exfat, Other };

struct WebEntry {
    std::string name;
    bool dir = false;
};

class WebCardOps : public SvcBrokerOps {
public:
    virtual int renameat(int from, const char* a, int to, const char* b);
    virtual ssize_t pwrite(int fd, const void* p, size_t n, off_t at);
    virtual ssize_t write(int fd, const void* p, size_t n);
    virtual ssize_t pread(int fd, void* p, size_t n, off_t at);
    virtual int fstatvfs(int fd, struct statvfs* st);
    virtual bool list(int dir, std::vector<WebEntry>& out);
    virtual int sync_range(int fd, off_t at, off_t n);
    virtual int fdatasync(int fd);
    virtual int futimens(int fd, const struct timespec* t);
};

WebCardOps& web_card_ops();

std::string card_fold(const std::string& s);
bool web_split(const std::string& rel, std::vector<std::string>& parts);
std::string web_join(const std::vector<std::string>& parts, size_t n);
bool web_locked(const std::vector<std::string>& parts, bool card = false);
bool web_area(const std::string& rel);
bool web_alias_shape(const std::string& name);
size_t web_units(const std::string& name);
bool web_name_ok(const std::string& name, bool vfat);
WebFs web_fs(long f_type);

class WebWalk {
public:
    WebWalk(WebCardOps& o, int root) : o_(o), root_(root) {}
    ~WebWalk();
    WebWalk(const WebWalk&) = delete;
    WebWalk& operator=(const WebWalk&) = delete;

    int dir(const std::vector<std::string>& parts, size_t n, int& err);
    const std::vector<WebEntry>* entries(int dir);
    const WebEntry* has(int dir, const std::string& name);
    bool taken(int dir, const std::string& name);
    void added(int dir, const WebEntry& e);
    void removed(int dir, const std::string& name);
    WebCardOps& ops() { return o_; }
    int root() const { return root_; }
    uint32_t lists() const { return lists_; }
    size_t held() const;
    void reset();

private:
    struct Dir {
        std::vector<std::string> parts;
        int fd = -1;
        bool listed = false;
        std::vector<WebEntry> names;
    };
    Dir* find(int fd);

    WebCardOps& o_;
    int root_;
    std::vector<Dir> dirs_;
    uint32_t lists_ = 0;
};

struct WebShare {
    uint64_t music = 0, books = 0;
    uint32_t music_files = 0, book_files = 0;
};

struct WebPathMap {
    std::vector<std::pair<uint64_t, uint32_t>> v;
    std::vector<int64_t> added;
    std::vector<uint32_t> newest;
    WebShare share[2];
    uint32_t gen = 0;
    uint32_t find(const std::string& rel) const;
};

std::shared_ptr<const WebPathMap> web_path_map(const Snapshot& s);
uint32_t web_track(const WebPathMap* m, const Snapshot* s, const std::string& rel);

struct WebCard {
    std::string root, dir, id, data, jail;
    bool area = false;
    uint64_t key = 0;
    uint32_t hold = 0;
    AppendKind append = AppendKind::Proven;
    std::function<std::string()> cid;
    std::function<uint64_t()> need, reserve;
    bool same() const { return !cid || cid() == id; }
    std::string web_parent() const { return jail.empty() ? dir : root + "/" + jail; }
    const char* web_name() const { return jail.empty() ? kWebDir : kWebDevDir; }
    std::string web() const { return web_parent() + "/" + web_name(); }
    bool foreign(const std::string& rel) const;
    bool split(const std::string& rel, std::vector<std::string>& parts) const;
    std::string join(const std::vector<std::string>& parts, size_t n) const;
    bool inside(const std::string& rel, bool self = false) const;
};

using WebMove = M3uMove;

struct WebOpReq {
    uint8_t op = 0;
    WebOrigin origin = WebOrigin::File;
    std::vector<std::string> paths;
    std::vector<uint32_t> ids;
    std::string to;
    bool has_rev = false;
    uint32_t rev = 0, peer = 0;
    std::vector<std::string> busy, cached;
    std::vector<uint32_t> queue;
    std::shared_ptr<const Snapshot> snap;
    bool album = false, keyed = false, dry = false, sides = false;
    uint64_t key = 0;
};

struct WebPutReq {
    std::string path;
    uint64_t size = 0, booked = 0;
    int64_t mtime = 0;
    bool replace = false, restart = false;
    std::vector<std::string> busy;
};

struct WebTrashPut {
    std::string path, text, from;
    uint64_t size = 0;
    uint32_t crc = 0;
    WebOrigin origin = WebOrigin::File;
    bool once = false;
};

struct WebKeep {
    int64_t mtime = -1;
    std::function<std::string(uint32_t seq)> before;
    std::function<bool(int64_t mtime)> after;
};

struct WebCancel {
    std::string name;
    uint32_t id = 0;
    uint64_t key = 0;
};

struct WebPlanReq {
    std::string dir;
    uint64_t bytes = 0, booked = 0;
    uint32_t files = 0, dirs = 0;
    std::shared_ptr<const Snapshot> snap;
};

struct WebCardJob {
    std::mutex mu;
    bool done = false;
    uint8_t code = 0;
    std::string text;
    LinkWriter body;
    uint32_t count = 0, failed = 0, lists = 0, files = 0;
    std::vector<std::string> failed_paths, changed, drop_paths, trashed;
    std::vector<uint8_t> failed_why;
    std::vector<WebMove> moved;
    std::map<std::string, uint32_t> wrote;
    bool fold = false, writes = false;
    std::vector<uint32_t> drop_tracks, uploads;
    bool data_low = false, more = false, copy = false;
    uint64_t offset = 0, durable = 0;

    bool ready()
    {
        std::lock_guard<std::mutex> l(mu);
        return done;
    }
    void fail(uint8_t c, const std::string& t);
    void finish(LinkWriter w);
    void finish();
};

struct WebOpenJob : WebCardJob {
    int fd = -1;
    uint64_t size = 0;
    bool cancel = false;
};

struct WebTrashEntry {
    uint32_t seq = 0;
    WebOrigin origin = WebOrigin::File;
    WebState state = WebState::Intent;
    bool dir = false;
    uint64_t bytes = 0, card = 0;
    uint32_t files = 0;
    std::vector<std::string> paths;
};

struct WebTrashSum {
    uint32_t entries = 0, files = 0, gone = 0;
    uint64_t bytes = 0, gone_bytes = 0, card = 0;
    std::vector<uint32_t> ids;
    bool read = false;
    uint32_t gen = 0;
    bool area = false;
};

void web_put_le(std::vector<uint8_t>& v, uint64_t x, int n);
void web_set_le(uint8_t* p, uint64_t x, int n);
uint64_t web_get_le(const uint8_t* p, int n);
struct WebSeen {
    std::string name;
    uint32_t seq = 0, idle = 0;
};

std::vector<uint8_t> web_slot_bytes(uint64_t seq, uint32_t counter, const std::vector<WebTrashEntry>& entries,
                                    const std::vector<WebSeen>& seen = {});
bool web_slot_parse(const uint8_t* p, size_t n, uint64_t& seq, uint32_t& counter, std::vector<WebTrashEntry>& out,
                    std::vector<WebSeen>* seen = nullptr);

struct WebMaps {
    std::mutex mu;
    std::shared_ptr<const WebPathMap> map;
};

struct WebSums {
    uint64_t lyrics = 0, art = 0, parts = 0, trash = 0;
    uint32_t lyrics_files = 0, art_files = 0, part_files = 0, trash_files = 0;
    uint32_t page = 0, hold = 0;
    bool walked = false;
};

class WebCards : public CardUser {
public:
    WebCards(Persist* persist, WebCardOps* ops = nullptr);
    ~WebCards() override;
    WebCards(const WebCards&) = delete;
    WebCards& operator=(const WebCards&) = delete;

    void set_card(std::function<WebCard()> f) { card_ = std::move(f); }
    void set_outer(std::function<uint32_t()> f);
    void set_moving(std::function<bool()> f);
    void set_owed(bool owed);
    void set_swap(CardSwap* s);
    CardSwap* swap() const;
    bool cardfw_held() const;
    bool held() const;
    void page_open();
    uint32_t rev(uint32_t peer) const;
    void forget(uint32_t peer);
    std::shared_ptr<WebCardJob> list(const std::string& dir, uint32_t offset, bool has_rev, uint32_t rev,
                                     uint32_t peer, std::shared_ptr<const Snapshot> snap);
    std::shared_ptr<WebCardJob> storage(std::shared_ptr<const Snapshot> snap);
    std::shared_ptr<WebCardJob> op(WebOpReq q);
    std::shared_ptr<WebCardJob> follow(std::vector<WebMove> moved, std::vector<std::string> cached);
    std::shared_ptr<WebCardJob> plan(WebPlanReq q);
    std::shared_ptr<WebCardJob> prep();
    std::shared_ptr<WebCardJob> settle(std::vector<std::string> cached);
    std::shared_ptr<WebCardJob> shift(SwapRecord r, WebOpReq q, std::function<std::string(const SwapItem&)> before);
    std::shared_ptr<WebCardJob> remove(SwapRecord r, WebOpReq q, std::function<std::string(SwapItem&)> before);
    std::shared_ptr<WebCardJob> close_swap();
    std::shared_ptr<WebCardJob> retime(const std::string& rel, WebKeep keep);
    std::shared_ptr<WebCardJob> trash_list(uint32_t offset);
    std::shared_ptr<WebCardJob> empty(std::vector<uint32_t> ids, uint64_t key);
    std::shared_ptr<WebCardJob> put_trash(WebTrashPut q);
    std::shared_ptr<WebCardJob> sum();
    WebTrashSum trash_head() const;
    std::shared_ptr<WebCardJob> drain();
    std::shared_ptr<WebCardJob> put_check(WebPutReq q);
    std::shared_ptr<WebCardJob> put_open(WebPutReq q, std::shared_ptr<WebPart> part);
    std::shared_ptr<WebCardJob> put_data(std::shared_ptr<WebPart> part, uint64_t offset, std::string data);
    std::shared_ptr<WebCardJob> put_mark(std::shared_ptr<WebPart> part, uint64_t offset, std::string sha);
    std::shared_ptr<WebCardJob> put_end(std::shared_ptr<WebPart> part, std::string sha, WebOpReq trash,
                                        WebKeep keep = {});
    std::shared_ptr<WebCardJob> put_close(std::shared_ptr<WebPart> part, bool sync);
    std::shared_ptr<WebCardJob> put_cancel(std::vector<WebCancel> parts, std::vector<std::string> dirs,
                                           std::vector<std::string> named);
    void set_build(uint64_t build);
    void set_jail(std::string rel) { jail_ = std::move(rel); }
    void share_map(const WebCards& o);
    std::shared_ptr<WebCardJob> map(std::shared_ptr<const Snapshot> snap);
    std::shared_ptr<const WebPathMap> path_map() const;
    std::shared_ptr<WebOpenJob> open_stream(const std::string& rel) { return open_read(rel, false); }
    std::shared_ptr<WebOpenJob> open_file(const std::string& rel) { return open_read(rel, true); }
    void close_stream(int fd, const std::string& rel);
    void close_fd(int fd);
    void unstream(const std::string& rel);
    std::vector<std::string> streamed() const;
    void set_streams(WebStreams* s) { streams_ = s; }
    uint32_t holds() const { return holds_; }
    WebTrashSum trash_sum() const;
    void set_hold(bool on);
    bool drain_held() const;
    void page_close();
    bool take_resumed() { return std::exchange(resumed_, false); }
    bool writable() const { return writable_; }
    uint64_t key() const { return key_; }
    bool copying() const;
    void copy_stop();

    void card_hold() override;
    bool card_held() override;
    pid_t card_holder() override;
    void card_resume() override { resumed_ = true; }
    void card_dir(const std::string& path) override { (void)path; }
    void card_writable(bool on) override { writable_ = on; }
    void card_masked(bool on) override { (void)on; }
    void card_key(uint64_t key) override { key_ = key; }
    void card_unkeyed() override { key_ = 0; }
    void card_append(AppendKind a) override { append_ = a; }

    struct State;

private:
    std::shared_ptr<WebOpenJob> open_read(const std::string& rel, bool asked);
    WebCard card() const;
    uint64_t queue(const WebCard& c, std::shared_ptr<WebCardJob> job, std::function<void()> fn,
                   bool keyed = true, bool gated = true, SongUse songs = SongUse());
    void close_fat(bool held);

    Persist* persist_;
    WebStreams* streams_ = nullptr;
    uint32_t holds_ = 0;
    std::function<WebCard()> card_;
    std::shared_ptr<State> st_;
    std::string jail_;
    uint64_t key_ = 0;
    AppendKind append_;
    bool writable_ = true, resumed_ = false;
};

}
