#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <utility>
#include <vector>

#include "cards.h"
#include "index.h"
#include "logseam.h"
#include "treepass.h"

namespace fd {

class Ident;
class Persist;
enum class ChgDone : uint8_t;
struct ChgBuilt;
struct ChgRewrite;
struct ChgScope;

constexpr const char* kLogDir = "log";
constexpr const char* kLogPend = "chglog.pend";
constexpr const char* kLogSeen = "chglog.seen";
constexpr const char* kLogOwed = "chglog.owed";
constexpr const char* kLogMoves = "chglog.moves";
constexpr uint8_t kLogKinds = 15;
constexpr size_t kLogEntryMax = 6144, kLogNameMax = 1024, kLogMetaMax = 256, kLogValueMax = 4096;

struct LogEntry {
    uint8_t version = 1, clock = 0;
    LogKind kind = LogKind::File;
    uint64_t hlc = 0, origin = 0, key = 0;
    LogItem item;
    LogProv prov;
};

struct LogRec {
    uint64_t pos = 0, key = 0, hlc = 0, origin = 0;
    LogKind kind = LogKind::File;
    bool here = false, tomb = false;
    std::vector<uint8_t> entry;
};

struct LogInfo {
    uint64_t card = 0, parent = 0, epoch = 0, pos = 0, floor = 0, pend_epoch = 0, pend_pos = 0;
    LogState state = LogState::NotReady;
    bool read_seeds = false;
    std::vector<std::pair<uint64_t, uint64_t>> drops;
};

struct LogKeep {
    uint64_t card = 0;
    LogKind kind = LogKind::File;
    uint64_t key = 0;
};

struct LogRest {
    bool settled = false, full = false, swap = false;
    const char* why = "";
};

struct LogPair {
    std::string from, to;
    bool dir = false, theirs = false;
    LogEntry entry;
    uint64_t gone_hlc = 0, gone_origin = 0;
};

struct LogWalk {
    size_t kind = 0;
    uint64_t after = 0;
    bool first = true;
};

enum class LogRowAs : uint8_t { Mine, Changed, Theirs };
using LogRowsAs = std::function<LogRowAs(const LogItem& item, LogEntry& e)>;

struct LogHooks {
    std::function<bool(LogKind, uint64_t, const LogItem&)> held;
    std::function<bool(uint64_t, uint64_t&)> cursor;
};

std::vector<uint8_t> log_bytes(const LogEntry& e);
bool log_parse(const std::vector<uint8_t>& b, LogEntry& e);
bool log_key(LogKind kind, const std::string& name, const std::string& value, uint64_t& key);
std::vector<std::string> path_of(const Snapshot& s, const std::vector<uint64_t>& ids);
std::vector<uint64_t> track_of(const Snapshot& s, const std::vector<std::string>& keys);
constexpr size_t kBookHead = 51;
std::string book_join(const std::string& head, const std::string& file);
bool book_split(const std::string& value, std::string& head, std::string& file);
std::string album_name(const Snapshot& s, uint32_t album);
bool log_file_ok(const std::string& rel);
bool log_side(const std::string& rel);
bool log_same_type(const std::string& a, const std::string& b);
std::string log_rel(const std::string& name);
std::string log_view(const std::string& name);
std::string log_view_album(const std::string& name);
std::string row_value(const std::string& row, uint32_t n, uint64_t anchor);
uint64_t row_act(const LogEntry& e);
uint64_t row_key(const std::string& list, const std::string& row, uint32_t n);

class ChgLog {
public:
    explicit ChgLog(Ident& ident) : ident_(ident) {}
    bool hooks_before_wire(LogHooks h);
    void wire(Persist& p, const std::string& unit_files);
    void mount(const std::string& root, const std::string& dir, const CardPin& pin);
    void mount_area(const std::string& root, const std::string& dir, uint64_t id);
    void hold(bool gone);
    bool held();
    void resume();
    void drop_card();
    pid_t tid() const { return tid_.load(); }
    void audible(bool on);
    void ready();
    void renewed(uint64_t old_id, uint64_t new_id);
    LogPut change(uint64_t card, LogKind kind, uint64_t key, const LogItem& item, const LogProv& prov);
    LogPut apply(uint64_t card, const std::vector<uint8_t>& entry);
    void here(uint64_t card, LogKind kind, uint64_t key, bool on);
    bool find(uint64_t card, LogKind kind, uint64_t key, LogRec& out);
    int lookup(uint64_t card, LogKind kind, uint64_t key, LogRec& out);
    bool rekey(uint64_t card, LogKind kind, uint64_t from, uint64_t to, const std::string& name);
    bool seeding(uint64_t card, LogKind kind);
    bool unread(uint64_t card, LogKind kind);
    void walked(uint64_t card, LogKind kind);
    void skipped(uint64_t card, LogKind kind);
    bool wants_marks(uint64_t card);
    bool shut(uint64_t card);
    bool info(uint64_t card, LogInfo& out);
    bool page(uint64_t card, uint64_t epoch, uint64_t after, size_t count, std::vector<LogRec>& out, uint64_t& last,
              bool& more);
    bool page_pend(uint64_t card, uint64_t epoch, uint64_t after, size_t count, std::vector<LogRec>& out, bool& more);
    bool ahead(uint64_t origin);
    uint64_t card() const;
    uint64_t card(const std::string& dir) const;
    uint32_t named() const { return named_.load(); }
    uint64_t area() const;
    bool findable(uint64_t card);
    uint32_t opened() const { return opened_.load(); }
    bool playing() const { return audible_.load(); }
    bool scan(uint64_t card, LogKind kind, const std::function<bool(const LogRec&)>& fn);
    int scan_from(uint64_t card, LogKind kind, uint64_t after, bool first,
                  const std::function<bool(const LogRec&)>& fn);
    LogPut found(uint64_t card, LogKind kind, uint64_t key, const LogItem& item, const LogProv& prov,
                 const LogRec* have = nullptr);
    bool rows(uint64_t card, const std::string& list, const std::vector<std::string>& was,
              const std::vector<std::string>& now, const LogProv& prov, const LogRowsAs& as = {});
    void reconcile(const LogDiff& d);
    LogRest rest(uint64_t card);
    bool swapped(uint64_t card, bool relist);
    int moved_here(uint64_t card, const std::vector<LogPair>& pairs, LogWalk& at);
    bool put_now(uint64_t card);
    bool list_gone(uint64_t card, const LogEntry& entry, bool own);
    bool list_later(uint64_t card, const std::string& list, uint64_t seen);
    std::shared_ptr<const std::atomic<int>> keep(std::vector<LogKeep> items);
    std::vector<bool> absent(uint64_t card, const std::vector<std::string>& rels,
                             const std::function<std::string(const std::string&)>& twin);
    bool start_over(uint64_t limit, const std::function<bool(uint64_t)>& lower);

    std::function<void(uint64_t, const std::vector<std::pair<std::string, std::string>>&)> lrc_moved;
    std::function<void()> log_ready;
    std::function<void()> unit_ready;
    std::function<bool(uint64_t)> swap_open;
    TreeLookFn raw_list;

private:
    using ScopeRef = std::shared_ptr<ChgScope>;
    struct Recon;

    ScopeRef scope(uint64_t card, uint8_t kind) const;
    void enter(const ChgScope& s);
    void leave(const ChgScope& s);
    void open(const ScopeRef& s);
    void open_job(const ScopeRef& s);
    void open_io(const ScopeRef& s);
    void reopen_job(const ScopeRef& s);
    void retry(const ScopeRef& s);
    void refuse(const ScopeRef& s, const std::string& what, int err, bool head);
    void schedule(const ScopeRef& s);
    void job(const ScopeRef& s, const std::string& path, std::function<void()> fn, std::function<void()> failed);
    bool flush(const ScopeRef& s);
    void compact(const ScopeRef& s);
    void next(const ScopeRef& s, const std::shared_ptr<ChgRewrite>& run);
    void compact_job(const ScopeRef& s, const std::shared_ptr<ChgRewrite>& run);
    void compacted(const ScopeRef& s, ChgRewrite& run, ChgBuilt& nb, size_t after);
    void again(const ScopeRef& s, const ChgRewrite& run, const char* why, bool now);
    void spoiled(const ScopeRef& s, const ChgRewrite& run, ChgDone r, ChgBuilt& nb, int err);
    static void forsake(ChgScope& s);
    bool rewriting(const ChgScope& s) const;
    void failed(const ScopeRef& s, int err);
    void lost_put(const ScopeRef& s);
    void part(const ScopeRef& s);
    void doubt_job(const ScopeRef& s);
    void moves_read(const ScopeRef& s);
    void moves_put(const ScopeRef& s);
    bool to_pend(const ScopeRef& s);
    void seen(const ScopeRef& s);
    void head_job(const ScopeRef& s);
    void reorigin(const ScopeRef& s, uint64_t old_id, uint64_t new_id, uint64_t low);
    int fetch(std::unique_lock<std::mutex>& l, const ScopeRef& s, uint8_t kind, uint64_t key, LogRec& out);
    LogPut store(const ScopeRef& s, const uint8_t* e, size_t n, uint8_t on, bool here_only, bool held);
    LogPut pend_put(const ScopeRef& s, const uint8_t* e, size_t n, uint8_t on, bool here_only);
    uint64_t top(const ChgScope& s) const;
    void kick();
    bool parked(const ChgScope& s) const;
    const std::atomic<bool>& stop_of(const ChgScope& s) const;
    void recon_job(const std::shared_ptr<Recon>& r);
    bool recon_step(Recon& r);
    void recon_moves(Recon& r);
    bool recon_ran(Recon& r);
    bool mounted(const ChgScope& s) const;
    int gone(Recon& r, const std::string& rel, uint64_t to = 0);
    int raw_gone(Recon& r, const std::string& rel);
    void raw_look(Recon& r);
    void raw_absent(const std::string& root, const std::atomic<bool>& stop, const std::vector<std::string>& rels,
                    const std::function<std::string(const std::string&)>& twin, std::vector<bool>& out);
    int rekey_at(uint64_t card, LogKind kind, uint64_t from, uint64_t to, const std::string& name);
    bool move_entry(uint64_t scope, const LogEntry& e, LogItem to, uint64_t key, const LogPair* theirs);
    bool move_gone(uint64_t scope, const LogEntry& e, const LogPair* theirs);
    int move_list(uint64_t card, const LogEntry& e, const std::string& to);
    bool list_rows(uint64_t card, const std::string& list, std::vector<LogEntry>& rows);
    bool restamp(uint64_t card, LogKind kind, uint64_t key, size_t& put);
    bool recon_lists(Recon& r);
    void recon_end(Recon& r);
    bool inherits(uint64_t card, LogKind kind);

    Ident& ident_;
    Persist* persist_ = nullptr;
    mutable std::mutex mu_;
    ScopeRef card_, area_, unit_;
    LogHooks hooks_;
    std::vector<uint64_t> ahead_;
    std::vector<pid_t> in_;
    std::atomic<bool> hold_{false}, audible_{false};
    std::atomic<pid_t> tid_{0};
    std::atomic<uint32_t> opened_{0}, swaps_{0}, holds_{0}, named_{0};
    std::shared_ptr<Recon> recon_[2], recon_next_[2], recon_late_[2];
    std::atomic<bool> recon_queued_[2] = {};
    bool wired_ = false;
    int refused_[2] = {};
    uint64_t refused_id_[2] = {};
};

}
