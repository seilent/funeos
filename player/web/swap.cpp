#include "swap.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr size_t kMagicBytes = sizeof kSwapMagic - 1;
constexpr const char *kDir = "/sync", *kNames[] = {"/swap", "/swap.2"};
constexpr int64_t kVfatFirst = 315532800 + 2 * 86400;

template <class T> void put(std::vector<uint8_t>& b, T v)
{
    const uint8_t* p = (const uint8_t*)&v;
    b.insert(b.end(), p, p + sizeof v);
}

void put(std::vector<uint8_t>& b, const std::string& s)
{
    put(b, (uint16_t)s.size());
    b.insert(b.end(), s.begin(), s.end());
}

bool name_ok(const std::string& rel)
{
    if (rel.empty() || rel.find('\0') != std::string::npos)
        return false;
    for (size_t a = 0; a <= rel.size();) {
        size_t b = std::min(rel.find('/', a), rel.size());
        std::string part = rel.substr(a, b - a);
        if (part.empty() || part == "." || part == "..")
            return false;
        a = b + 1;
    }
    return true;
}

struct Reader {
    const std::vector<uint8_t>& b;
    size_t at, end;
    bool ok = true;

    template <class T> T get()
    {
        T v{};
        ok = ok && end - at >= sizeof v;
        if (ok) {
            memcpy(&v, b.data() + at, sizeof v);
            at += sizeof v;
        }
        return v;
    }
    std::string text()
    {
        size_t n = get<uint16_t>();
        ok = ok && end - at >= n;
        std::string s = ok ? std::string((const char*)b.data() + at, n) : std::string();
        at += s.size();
        return s;
    }
};

}

std::vector<uint8_t> swap_bytes(const SwapRecord& r)
{
    std::vector<uint8_t> b(kSwapMagic, kSwapMagic + kMagicBytes);
    put(b, r.storage);
    put(b, (uint8_t)r.kind);
    put(b, (uint16_t)r.items.size());
    for (const SwapItem& i : r.items) {
        put(b, i.pair.from);
        put(b, i.pair.to);
        put(b, i.mid);
        put(b, (uint8_t)(i.pair.dir | i.pair.theirs << 1 | i.own << 2));
        put(b, i.seq);
        put(b, i.size);
        put(b, i.mtime);
        put(b, i.hlc);
        put(b, i.origin);
        put(b, i.pair.gone_hlc);
        put(b, i.pair.gone_origin);
        bool entry = r.kind != SwapKind::Names || i.pair.theirs;
        std::vector<uint8_t> e = entry ? log_bytes(i.pair.entry) : std::vector<uint8_t>();
        put(b, (uint32_t)e.size());
        b.insert(b.end(), e.begin(), e.end());
    }
    put(b, crc32(b.data(), b.size()));
    return b;
}

bool swap_parse(const std::vector<uint8_t>& b, SwapRecord& r)
{
    if (b.size() < kMagicBytes + 15 || b.size() > kSwapBytes || memcmp(b.data(), kSwapMagic, kMagicBytes) != 0)
        return false;
    Reader in{b, kMagicBytes, b.size() - 4};
    uint32_t crc;
    memcpy(&crc, b.data() + in.end, sizeof crc);
    if (crc != crc32(b.data(), in.end))
        return false;
    SwapRecord out;
    out.storage = in.get<uint64_t>();
    uint8_t kind = in.get<uint8_t>();
    size_t n = in.get<uint16_t>();
    out.kind = (SwapKind)kind;
    if (kind < 1 || kind > 3 || !n || n > kSwapPairs)
        return false;
    for (size_t k = 0; k < n && in.ok; k++) {
        SwapItem i;
        i.pair.from = in.text();
        i.pair.to = in.text();
        i.mid = in.text();
        uint8_t flags = in.get<uint8_t>();
        i.pair.dir = flags & 1;
        i.pair.theirs = flags & 2;
        i.own = flags & 4;
        i.seq = in.get<uint32_t>();
        i.size = in.get<uint64_t>();
        i.mtime = in.get<int64_t>();
        i.hlc = in.get<uint64_t>();
        i.origin = in.get<uint64_t>();
        i.pair.gone_hlc = in.get<uint64_t>();
        i.pair.gone_origin = in.get<uint64_t>();
        size_t len = in.get<uint32_t>();
        if (!in.ok || in.end - in.at < len || !name_ok(i.pair.from) ||
            (out.kind == SwapKind::Names && (!name_ok(i.pair.to) || (!i.mid.empty() && !name_ok(i.mid)))))
            return false;
        if ((out.kind != SwapKind::Names || i.pair.theirs) &&
            !log_parse(std::vector<uint8_t>(b.begin() + (long)in.at, b.begin() + (long)(in.at + len)), i.pair.entry))
            return false;
        in.at += len;
        out.items.push_back(std::move(i));
    }
    if (!in.ok || in.at != in.end)
        return false;
    r = std::move(out);
    return true;
}

bool swap_same_time(int64_t a, int64_t b, bool vfat)
{
    return a >> 1 == b >> 1 || (vfat && a < kVfatFirst && b < kVfatFirst);
}

void CardSwap::mounted()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        stuck_name_.clear();
        stuck_error_.clear();
    }
    turn_++;
    set(SwapState::Unknown);
}

void CardSwap::set(SwapState s)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        state_ = s;
    }
    cv_.notify_all();
}

bool CardSwap::settling()
{
    std::lock_guard<std::mutex> l(mu_);
    if (state_ == SwapState::Open)
        state_ = SwapState::Settling;
    return state_ == SwapState::Settling;
}

void CardSwap::rest(const std::string& top, const std::function<bool()>& stop)
{
    if (state() == SwapState::Unknown) {
        struct stat st;
        bool none = true;
        for (const char* n : kNames)
            none = none && lstat((top + kDir + n).c_str(), &st) != 0 && (errno == ENOENT || errno == ENOTDIR);
        std::lock_guard<std::mutex> l(mu_);
        if (state_ == SwapState::Unknown)
            state_ = none ? SwapState::None : SwapState::Open;
    }
    while (state() == SwapState::Settling && !stop()) {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait_for(l, std::chrono::milliseconds(50), [this] { return state() != SwapState::Settling; });
    }
}

bool CardSwap::ready() const
{
    const uint64_t card = storage();
    return card && log_.findable(card);
}

int CardSwap::look(const std::string& top, SwapRecord& r)
{
    bool some = false, fault = false;
    for (const char* n : kNames) {
        std::vector<uint8_t> b;
        struct stat st;
        const std::string path = top + kDir + n;
        if (lstat(path.c_str(), &st) != 0) {
            if (errno != ENOENT && errno != ENOTDIR)
                return -1;
            continue;
        }
        some = true;
        errno = 0;
        if (read_file(path, b, kSwapBytes + 1) && swap_parse(b, r))
            return 1;
        if (errno) {
            fprintf(stderr, "funeos: %s: %s\n", path.c_str(), strerror(errno));
            fault = true;
        }
    }
    return fault ? -1 : some ? 2 : 0;
}

std::string CardSwap::write(const std::string& top, SwapRecord r)
{
    r.storage = storage();
    std::vector<uint8_t> b = swap_bytes(r);
    const std::string dir = top + kDir;
    struct stat st;
    if (b.size() > kSwapBytes)
        return "not written";
    if (lstat(dir.c_str(), &st) != 0) {
        if (!mkdirs(dir) || !fsync_dir(top)) {
            int e = errno;
            fprintf(stderr, "funeos: %s not made: %s\n", dir.c_str(), strerror(e ? e : EIO));
            (void)rmdir(dir.c_str());
            return e == ENOSPC ? "card full" : "not written";
        }
    }
    for (const char* n : kNames) {
        errno = 0;
        if (write_atomic(dir + n, b.data(), b.size(), "", 0644, WriteForm::Synced))
            continue;
        int e = errno;
        fprintf(stderr, "funeos: %s%s%s not written: %s\n", top.c_str(), kDir, n, strerror(e ? e : EIO));
        (void)clear(top, false);
        return e == ENOSPC ? "card full" : "not written";
    }
    set(SwapState::Running);
    return "";
}

bool CardSwap::clear(const std::string& top, bool relist)
{
    int err = 0;
    for (const char* n : kNames)
        if (unlink((top + kDir + n).c_str()) != 0 && errno != ENOENT)
            err = errno;
    if (!err && !fsync_dir(top + kDir))
        err = errno ? errno : EIO;
    if (err) {
        fprintf(stderr, "funeos: %s%s not cleared: %s\n", top.c_str(), kDir, strerror(err));
        set(SwapState::Open);
        return false;
    }
    set(SwapState::None);
    if (log_.swapped(storage(), relist))
        dropped_ = true;
    return true;
}

void CardSwap::bad(const std::string& top)
{
    const std::string path = top + kDir + kNames[0];
    if (rename(path.c_str(), (path + ".bad").c_str()) == 0)
        fprintf(stderr, "funeos: %s not readable, kept as swap.bad\n", path.c_str());
}

bool CardSwap::stored(const SwapItem& i, int64_t mtime)
{
    const LogEntry& e = i.pair.entry;
    const uint64_t card = storage();
    LogRec r;
    LogEntry mine, now = e;
    if (!ready())
        return false;
    bool have = log_.find(card, e.kind, e.key, r) && !r.tomb && log_parse(r.entry, mine);
    if (have && (r.hlc != i.hlc || r.origin != i.origin))
        return true;
    if (e.kind == LogKind::Playlist && (e.item.flags & kLogGone))
        return log_.list_gone(card, e, i.own);
    if (mtime >= 0 && !(e.item.flags & kLogGone))
        now.item.mtime = mtime;
    if (i.own)
        now.item.flags &= kLogGone;
    LogPut p = LogPut::Bad;
    for (int k = 0; k < 2 && p == LogPut::Bad; k++)
        p = i.own ? log_.change(card, now.kind, now.key, now.item, now.prov) : log_.apply(card, log_bytes(now));
    if (p == LogPut::Bad && !i.own) {
        now.item.flags &= kLogGone;
        p = log_.change(card, now.kind, now.key, now.item, now.prov);
    }
    if (p != LogPut::Stored && p != LogPut::Older) {
        fprintf(stderr, "funeos: sync entry of %s not stored: %d\n", e.item.name.c_str(), (int)p);
        return false;
    }
    return true;
}

void CardSwap::placed(SwapRecord r, bool relist)
{
    const uint64_t storage = this->storage();
    r.items.erase(std::remove_if(r.items.begin(), r.items.end(), [](const SwapItem& i) { return !i.there; }),
                  r.items.end());
    {
        std::lock_guard<std::mutex> l(mu_);
        rec_ = std::move(r);
        walk_ = LogWalk();
        relist_ = relist;
        rec_turn_ = turn_;
        rec_storage_ = storage;
    }
    set(SwapState::Placed);
}

int CardSwap::entries()
{
    const uint64_t card = storage();
    if (!ready() || rec_turn_ != turn_ || (rec_storage_ && rec_storage_ != card))
        return -1;
    rec_storage_ = card;
    if (rec_.kind != SwapKind::Names)
        return std::all_of(rec_.items.begin(), rec_.items.end(), [&](const SwapItem& i) { return stored(i, -1); }) &&
                       log_.put_now(card)
                   ? 0
                   : -1;
    std::vector<LogPair> pairs;
    for (const SwapItem& i : rec_.items)
        pairs.push_back(i.pair);
    return log_.moved_here(storage(), pairs, walk_);
}

void CardSwap::moved(const std::vector<std::string>& paths)
{
    std::lock_guard<std::mutex> l(mu_);
    moved_.insert(moved_.end(), paths.begin(), paths.end());
}

std::vector<std::string> CardSwap::take_moved()
{
    std::lock_guard<std::mutex> l(mu_);
    return std::exchange(moved_, {});
}

void CardSwap::note(const std::string& name, const std::string& error)
{
    std::lock_guard<std::mutex> l(mu_);
    stuck_name_ = name;
    stuck_error_ = error;
}

std::pair<std::string, std::string> CardSwap::stuck() const
{
    std::lock_guard<std::mutex> l(mu_);
    return {stuck_name_, stuck_error_};
}

}
