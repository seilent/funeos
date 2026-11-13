#include "cardlog.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "persist.h"
#include "util.h"

namespace fd {

namespace {

constexpr int64_t kJobPollMs = 1000;

std::string field(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c == '\t' || c == '\r' || c == '\n')
            c = ' ';
    return out;
}

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

bool pwrite_all(int fd, const std::string& b, off_t at)
{
    size_t done = 0;
    while (done < b.size()) {
        ssize_t n = pwrite(fd, b.data() + done, b.size() - done, at + (off_t)done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            if (n == 0)
                errno = EIO;
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

bool pread_all(int fd, std::string& b, size_t n, off_t at)
{
    b.assign(n, '\0');
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, &b[done], n - done, at + (off_t)done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        done += (size_t)r;
    }
    return true;
}

size_t landed(const std::string& tail, bool from_start, const std::string& lines)
{
    size_t nl = tail.rfind('\n');
    if (nl == std::string::npos && !from_start)
        return std::string::npos;
    std::string p = nl == std::string::npos ? tail : tail.substr(nl + 1);
    size_t start_end = std::string::npos;
    for (size_t i = 0, tabs = 0; i < lines.size() && lines[i] != '\n'; i++)
        if (lines[i] == '\t' && ++tabs == 7) {
            start_end = i;
            break;
        }
    for (size_t b = lines.size() + 1; b-- > 0;) {
        if (b ? lines[b - 1] != '\n' : start_end == std::string::npos || p.size() < start_end)
            continue;
        size_t k = b + p.size();
        if (k > lines.size() || k > tail.size() || lines.compare(b, p.size(), p) != 0)
            continue;
        size_t at = tail.size() - k;
        if (at ? tail[at - 1] != '\n' : !from_start)
            continue;
        if (tail.compare(at, k, lines, 0, k) == 0)
            return k;
    }
    return std::string::npos;
}

}

std::string scrobbler_header(const std::string& client)
{
    return "#AUDIOSCROBBLER/1.1\n#TZ/UNKNOWN\n#CLIENT/" + field(client) + "\n";
}

std::string scrobbler_line(const PlayEntry& e)
{
    std::string l = field(e.artist) + "\t" + field(e.album) + "\t" + field(e.title) + "\t";
    if (e.track_no)
        l += std::to_string(e.track_no);
    l += "\t" + std::to_string(e.dur_ms / 1000) + "\tL\t" + std::to_string(e.start_local_s) + "\t\n";
    return l;
}

CardDone card_append(const std::string& path, const std::string& header, const std::string& lines, const CardMark* rec)
{
    CardDone d;
    int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        d.err = errno;
        return d;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        d.err = errno;
        ::close(fd);
        return d;
    }
    uint64_t size = (uint64_t)st.st_size;
    std::string batch;
    off_t at = (off_t)size;
    bool ours = false;
    if (rec && size == rec->size) {
        batch = (size ? "" : header) + lines;
        ours = true;
    } else if (rec && size > rec->size) {
        std::string want = (rec->size ? "" : header) + lines, tail;
        if (size - rec->size <= want.size() && pread_all(fd, tail, (size_t)(size - rec->size), (off_t)rec->size)) {
            if (want.compare(0, tail.size(), tail) == 0) {
                at = (off_t)size;
                batch = want.substr(tail.size());
                ours = true;
            }
        }
    }
    if (!ours) {
        std::string last;
        size_t n = (size_t)std::min<uint64_t>(size, lines.size() + 1), k = std::string::npos;
        if (size && pread_all(fd, last, n, (off_t)(size - n)))
            k = landed(last, n == size, lines);
        if (k != std::string::npos)
            batch = lines.substr(k);
        else if (!size)
            batch = header + lines;
        else if (pread_all(fd, last, 1, (off_t)size - 1) && last[0] != '\n')
            batch = "\n" + lines;
        else
            batch = lines;
    }
    if (batch.empty()) {
        ::close(fd);
        d.ok = true;
        d.mark = {(uint64_t)at};
        return d;
    }
    if (!pwrite_all(fd, batch, at) || fsync(fd) != 0) {
        d.err = errno ? errno : EIO;
        ::close(fd);
        return d;
    }
    if (::close(fd) != 0) {
        d.err = errno;
        return d;
    }
    d.ok = true;
    d.mark = {(uint64_t)at + batch.size()};
    return d;
}

std::vector<uint8_t> card_marks_bytes(const std::map<std::string, CardMark>& m)
{
    std::vector<uint8_t> b;
    put(b, (uint32_t)m.size());
    for (const auto& kv : m) {
        put(b, (uint32_t)kv.first.size());
        b.insert(b.end(), kv.first.begin(), kv.first.end());
        put(b, kv.second.size);
    }
    return b;
}

std::map<std::string, CardMark> card_marks(const std::vector<uint8_t>& b)
{
    std::map<std::string, CardMark> m;
    size_t at = 0;
    auto get = [&](void* p, size_t n) {
        if (b.size() - at < n)
            return false;
        memcpy(p, b.data() + at, n);
        at += n;
        return true;
    };
    uint32_t count = 0;
    if (!get(&count, 4))
        return m;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t len = 0;
        if (!get(&len, 4) || b.size() - at < len)
            return {};
        std::string key((const char*)b.data() + at, len);
        at += len;
        CardMark k;
        if (!get(&k.size, 8))
            return {};
        m[key] = k;
    }
    return m;
}

CardLog::CardLog() {}

void CardLog::attach(Persist* p, const std::string& data_path, const std::string& root, const std::string& client)
{
    persist_ = p;
    root_ = root;
    client_ = client;
    store_.attach(p, data_path, "scrobbler log queue");
}

void CardLog::load()
{
    store_.load();
    marks_ = card_marks(store_.meta());
}

void CardLog::add(PlayEntry e) { store_.append(std::move(e)); }

void CardLog::edge(const CardState& st)
{
    bool mounted = st.mounts != mounts_;
    if (mounted && !store_.entries().empty()) {
        const std::string& key = store_.entries().front().card;
        uint32_t& n = missed_[key];
        n = key.empty() || key == st.key ? 0 : n + 1;
        if (n >= kCardLogMissMounts && !told_.count(key)) {
            told_.insert(key);
            size_t waiting = (size_t)std::count_if(store_.entries().begin(), store_.entries().end(),
                                                   [&](const PlayEntry& e) { return e.card == key; });
            fprintf(stderr, "funeos: scrobbler log: %zu plays wait for card %s, not mounted in %u mounts\n", waiting,
                    key.c_str(), kCardLogMissMounts);
        }
    }
    if (st.ready && (!ready_ || mounted)) {
        retry_at_ = -1;
        ro_ = false;
    }
    ready_ = st.ready;
    mounts_ = st.mounts;
}

void CardLog::finish(int64_t now, const CardState& st)
{
    if (!job_ || (persist_ && persist_->done_below() <= job_))
        return;
    job_ = 0;
    if (res_->state.load() == 1) {
        marks_[batch_key_] = res_->done.mark;
        store_.set_meta(card_marks_bytes(marks_));
        store_.drop(batch_);
        if (failing_)
            fprintf(stderr, "funeos: scrobbler log written again\n");
        failing_ = false;
        retry_ms_ = kPlayLogRetryMs;
        retry_at_ = -1;
    } else if (res_->done.err == EROFS) {
        if (!ro_ || ro_mount_ != st.mounts)
            fprintf(stderr, "funeos: scrobbler log waits, card read only\n");
        ro_ = true;
        ro_mount_ = st.mounts;
    } else {
        if (!failing_)
            fprintf(stderr, "funeos: scrobbler log write failed, retry in %lld s\n", (long long)(retry_ms_ / 1000));
        failing_ = true;
        retry_at_ = now + retry_ms_;
        retry_ms_ = std::min(retry_ms_ * 2, kPlayLogRetryMaxMs);
    }
    batch_.clear();
    res_.reset();
}

void CardLog::tick(int64_t now, const CardState& st)
{
    store_.tick(now);
    edge(st);
    finish(now, st);
    std::vector<uint32_t> stale;
    for (const PlayEntry& e : store_.entries())
        if (!e.timed && !e.this_boot)
            stale.push_back(e.seq);
    if (!stale.empty()) {
        fprintf(stderr, "funeos: scrobbler log: %zu plays with no clock from an earlier boot dropped\n", stale.size());
        store_.drop(stale);
    }
    waiting_ = false;
    if (!st.ready || job_ || ro_ || (retry_at_ >= 0 && now < retry_at_))
        return;
    std::string lines;
    std::vector<uint32_t> seqs;
    size_t served = store_.served_count(), i = 0;
    for (const PlayEntry& e : store_.entries()) {
        if (!e.card.empty() && e.card != st.key) {
            i++;
            continue;
        }
        if (i++ >= served) {
            waiting_ = waiting_ || (e.seq > store_.durable() && !store_.retrying(now));
            continue;
        }
        lines += scrobbler_line(e);
        seqs.push_back(e.seq);
    }
    if (seqs.empty())
        return;
    batch_ = std::move(seqs);
    batch_key_ = st.key;
    res_ = std::make_shared<Result>();
    auto it = marks_.find(st.key);
    CardMark rec = it != marks_.end() ? it->second : CardMark();
    std::string path = root_ + "/" + kScrobblerLog, header = scrobbler_header(client_);
    auto res = res_;
    CardAppend append = append_ ? append_ : card_append;
    auto fn = [res, path, header, lines = std::move(lines), rec, append] {
        res->done = append(path, header, lines, &rec);
        if (res->done.ok)
            res->state = 1;
        else if (!res->state.load())
            res->state = 2;
    };
    auto failed = [res] { res->state = 2; };
    if (persist_) {
        job_ = persist_->call(path, std::move(fn), std::move(failed));
    } else {
        fn();
        job_ = 1;
        finish(now, st);
    }
}

int64_t CardLog::due(int64_t now) const
{
    int64_t w = store_.due(now);
    auto take = [&](int64_t t) {
        if (t >= 0 && (w < 0 || t < w))
            w = t;
    };
    if (job_ || waiting_)
        take(now + kJobPollMs);
    if (retry_at_ >= 0 && !job_)
        take(retry_at_);
    return w;
}

}
