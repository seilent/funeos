#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <utility>
#include <vector>

#include "../link/frame.h"
#include "../svc/builtin.h"

namespace fd {

class Persist;
class Snapshot;

constexpr int kWebDepthMax = 64;
constexpr size_t kWebNameUnits = 255;
constexpr int kWebWalkDepth = 16;
constexpr size_t kWebWalkDirs = 256;
constexpr const char* kWebCardfwLock = "/tmp/funeos-cardfw.lock";
constexpr const char* kWebDir = "web";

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
};

WebCardOps& web_card_ops();

bool web_split(const std::string& rel, std::vector<std::string>& parts);
std::string web_join(const std::vector<std::string>& parts, size_t n);
bool web_locked(const std::vector<std::string>& parts);
bool web_alias_shape(const std::string& name);
size_t web_units(const std::string& name);
bool web_name_ok(const std::string& name, bool vfat);
WebFs web_fs(long f_type);
bool web_cardfw_held(const std::string& lock = kWebCardfwLock, const std::string& proc = "/proc");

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

struct WebPathMap {
    std::vector<std::pair<uint64_t, uint32_t>> v;
    uint64_t music = 0, books = 0;
    uint32_t music_files = 0, book_files = 0;
    uint32_t gen = 0;
    uint32_t find(const std::string& rel) const;
};

std::shared_ptr<const WebPathMap> web_path_map(const Snapshot& s);
uint32_t web_track(const WebPathMap* m, const Snapshot* s, const std::string& rel);

struct WebCard {
    std::string root, dir, id;
    std::function<std::string()> cid;
    bool same() const { return !cid || cid() == id; }
};

struct WebCardJob {
    std::mutex mu;
    bool done = false;
    uint8_t code = 0;
    std::string text;
    LinkWriter body;

    bool ready()
    {
        std::lock_guard<std::mutex> l(mu);
        return done;
    }
    void fail(uint8_t c, const std::string& t);
    void finish(LinkWriter w);
};

struct WebSums {
    uint64_t lyrics = 0, art = 0, parts = 0, trash = 0;
    uint32_t lyrics_files = 0, art_files = 0, part_files = 0, trash_files = 0;
    uint32_t page = 0;
    bool walked = false;
};

class WebCards {
public:
    WebCards(Persist* persist, WebCardOps* ops = nullptr);
    ~WebCards();
    WebCards(const WebCards&) = delete;
    WebCards& operator=(const WebCards&) = delete;

    void set_card(std::function<WebCard()> f) { card_ = std::move(f); }
    void set_outer(std::function<uint32_t()> f);
    void page_open();
    uint32_t rev(uint32_t peer) const;
    void forget(uint32_t peer);
    std::shared_ptr<WebCardJob> list(const std::string& dir, uint32_t offset, bool has_rev, uint32_t rev,
                                     uint32_t peer, std::shared_ptr<const Snapshot> snap);
    std::shared_ptr<WebCardJob> storage(std::shared_ptr<const Snapshot> snap);
    uint32_t jobs() const;

    struct State;

private:
    uint64_t queue(const WebCard& c, std::shared_ptr<WebCardJob> job, std::function<void()> fn);

    Persist* persist_;
    std::function<WebCard()> card_;
    std::shared_ptr<State> st_;
};

}
