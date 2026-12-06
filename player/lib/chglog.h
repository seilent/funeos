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

namespace fd {

class Ident;
class Persist;
struct ChgScope;

constexpr const char* kLogDir = "log";
constexpr const char* kLogPend = "chglog.pend";
constexpr const char* kLogSeen = "chglog.seen";
constexpr uint8_t kLogKinds = 14;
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

struct LogHooks {
    std::function<bool(LogKind, uint64_t, const LogItem&)> held;
    std::function<bool(uint64_t, uint64_t&)> cursor;
};

std::vector<uint8_t> log_bytes(const LogEntry& e);
bool log_parse(const std::vector<uint8_t>& b, LogEntry& e);
bool log_key(LogKind kind, const std::string& name, const std::string& value, uint64_t& key);
std::vector<std::string> path_of(const Snapshot& s, const std::vector<uint64_t>& ids);
std::vector<uint64_t> track_of(const Snapshot& s, const std::vector<std::string>& keys);

class ChgLog {
public:
    explicit ChgLog(Ident& ident) : ident_(ident) {}
    bool hooks_before_wire(LogHooks h);
    void wire(Persist& p, const std::string& unit_files);
    void mount(const std::string& root, const std::string& dir, const CardPin& pin);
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
    bool seeding(LogKind kind);
    void walked(LogKind kind);
    bool info(uint64_t card, LogInfo& out);
    bool page(uint64_t card, uint64_t epoch, uint64_t after, size_t count, std::vector<LogRec>& out, uint64_t& last,
              bool& more);
    bool page_pend(uint64_t card, uint64_t epoch, uint64_t after, size_t count, std::vector<LogRec>& out, bool& more);
    bool ahead(uint64_t origin);

private:
    using ScopeRef = std::shared_ptr<ChgScope>;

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
    bool flush(const ScopeRef& s);
    bool compact(const ScopeRef& s);
    void failed(const ScopeRef& s, int err);
    bool to_pend(const ScopeRef& s);
    void seen(const ScopeRef& s);
    void head_job(const ScopeRef& s);
    void reorigin(const ScopeRef& s, uint64_t old_id, uint64_t new_id, uint64_t low);
    int fetch(std::unique_lock<std::mutex>& l, const ScopeRef& s, uint8_t kind, uint64_t key, LogRec& out);
    LogPut store(const ScopeRef& s, const uint8_t* e, size_t n, uint8_t on, bool here_only, bool held);
    LogPut pend_put(const ScopeRef& s, const uint8_t* e, size_t n, uint8_t on, bool here_only);
    uint64_t top(const ChgScope& s) const;

    Ident& ident_;
    Persist* persist_ = nullptr;
    mutable std::mutex mu_;
    ScopeRef card_, unit_;
    LogHooks hooks_;
    std::vector<uint64_t> ahead_;
    std::vector<pid_t> in_;
    std::atomic<bool> hold_{false}, audible_{false};
    std::atomic<pid_t> tid_{0};
    bool wired_ = false;
    int refused_ = 0;
    uint64_t refused_card_ = 0;
};

}
