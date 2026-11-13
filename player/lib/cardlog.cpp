#include "cardlog.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "persist.h"
#include "util.h"

namespace fd {

namespace {

constexpr int64_t kJobPollMs = 1000;
constexpr size_t kBlock = 65536, kLineMax = 16384;
constexpr int64_t kDayS = 86400;
constexpr const char* kNoId = "noid";
constexpr const char kSection[4] = {'C', 'L', 'S', '1'};
constexpr const char kDoneSection[4] = {'C', 'D', 'N', '1'};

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

bool pread_some(int fd, std::string& b, size_t n, off_t at)
{
    b.assign(n, '\0');
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, &b[done], n - done, at + (off_t)done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return false;
        if (r == 0)
            break;
        done += (size_t)r;
    }
    b.resize(done);
    return true;
}

std::string_view strip(std::string_view v)
{
    if (!v.empty() && v.back() == '\n')
        v.remove_suffix(1);
    if (!v.empty() && v.back() == '\r')
        v.remove_suffix(1);
    return v;
}

struct Cursor {
    const std::vector<uint8_t>& b;
    size_t at;
    bool ok = true;

    bool raw(void* p, size_t n)
    {
        ok = ok && b.size() - at >= n;
        if (ok) {
            memcpy(p, b.data() + at, n);
            at += n;
        }
        return ok;
    }
    template <class T> T get()
    {
        T v{};
        raw(&v, sizeof v);
        return v;
    }
    std::string str()
    {
        uint32_t len = get<uint32_t>();
        ok = ok && b.size() - at >= len;
        if (!ok)
            return {};
        std::string s((const char*)b.data() + at, len);
        at += len;
        return s;
    }
};

void put_key(std::vector<uint8_t>& out, const std::string& k)
{
    put(out, (uint32_t)k.size());
    out.insert(out.end(), k.begin(), k.end());
}

std::map<std::string, CardMark> marks_at(const std::vector<uint8_t>& b, size_t& at)
{
    std::map<std::string, CardMark> m;
    Cursor c{b, 0};
    uint32_t count = c.get<uint32_t>();
    for (uint32_t i = 0; c.ok && i < count; i++) {
        std::string key = c.str();
        CardMark k;
        k.size = c.get<uint64_t>();
        if (c.ok)
            m[key] = k;
    }
    at = c.ok ? c.at : b.size();
    return c.ok ? m : std::map<std::string, CardMark>();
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

CardLine card_line(const std::string& text, uint64_t off)
{
    std::string_view v = strip(text);
    return {off, (uint32_t)v.size(), hash64(v)};
}

CardDone card_append(const std::string& path, const std::string& header, const std::string& lines, const CardMark* rec,
                     bool hold)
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
    uint64_t size = (uint64_t)st.st_size, base = 0;
    std::string batch;
    off_t at = (off_t)size;
    bool ours = false;
    if (rec && size == rec->size) {
        batch = (size ? "" : header) + lines;
        base = size + (size ? 0 : header.size());
        ours = true;
    } else if (rec && size > rec->size) {
        std::string want = (rec->size ? "" : header) + lines, tail;
        if (size - rec->size <= want.size() && pread_all(fd, tail, (size_t)(size - rec->size), (off_t)rec->size)) {
            if (want.compare(0, tail.size(), tail) == 0) {
                at = (off_t)size;
                batch = want.substr(tail.size());
                base = rec->size + (rec->size ? 0 : header.size());
                ours = true;
            }
        }
    } else if (rec && hold && size) {
        ::close(fd);
        d.ok = d.held = true;
        d.mark = *rec;
        return d;
    }
    if (!ours) {
        std::string last;
        size_t n = (size_t)std::min<uint64_t>(size, lines.size() + 1), k = std::string::npos;
        if (size && pread_all(fd, last, n, (off_t)(size - n)))
            k = landed(last, n == size, lines);
        if (k != std::string::npos) {
            batch = lines.substr(k);
            base = size - k;
        } else if (!size) {
            batch = header + lines;
            base = header.size();
            d.missing = rec && rec->size;
        } else if (pread_all(fd, last, 1, (off_t)size - 1) && last[0] != '\n') {
            batch = "\n" + lines;
            base = size + 1;
        } else {
            batch = lines;
            base = size;
        }
    }
    for (size_t i = 0; i < lines.size();) {
        d.at.push_back(base + i);
        size_t nl = lines.find('\n', i);
        i = nl == std::string::npos ? lines.size() : nl + 1;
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

CardFound card_find(const std::string& path, const std::vector<CardLine>& want)
{
    CardFound f;
    f.at.assign(want.size(), -1);
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        f.err = errno;
        f.ok = errno == ENOENT;
        if (f.ok)
            f.pattern = CardPattern::Missing;
        return f;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        f.err = errno;
        ::close(fd);
        return f;
    }
    f.size = (uint64_t)st.st_size;
    std::set<uint64_t> claimed;
    bool miss = false;
    std::string b;
    for (size_t i = 0; i < want.size(); i++) {
        const CardLine& w = want[i];
        uint64_t from = w.off ? w.off - 1 : 0, skip = w.off ? 1 : 0;
        if (from >= f.size || claimed.count(w.off)) {
            miss = true;
            continue;
        }
        size_t n = (size_t)std::min<uint64_t>(skip + w.len + 2, f.size - from);
        if (!pread_some(fd, b, n, (off_t)from)) {
            f.err = errno ? errno : EIO;
            ::close(fd);
            return f;
        }
        std::string_view v(b);
        bool ok = !v.empty() && (!skip || v[0] == '\n') && v.size() >= skip + w.len;
        if (ok) {
            std::string_view rest = v.substr(skip + w.len), body = v.substr(skip, w.len);
            ok = (rest.empty() || rest[0] == '\n' || rest == "\r" || rest.substr(0, 2) == "\r\n") &&
                 body.find('\n') == std::string_view::npos && hash64(body) == w.hash;
        }
        if (ok) {
            claimed.insert(w.off);
            f.at[i] = (int64_t)w.off;
        } else {
            miss = true;
        }
    }
    if (!miss) {
        ::close(fd);
        f.ok = true;
        return f;
    }
    f.streamed = true;
    std::map<std::pair<uint32_t, uint64_t>, std::deque<size_t>> waiting;
    for (size_t i = 0; i < want.size(); i++)
        if (f.at[i] < 0)
            waiting[{want[i].len, want[i].hash}].push_back(i);
    bool header = true, over = false;
    uint64_t start = 0;
    std::string line;
    auto take = [&] {
        std::string_view v = strip(line);
        auto it = over ? waiting.end() : waiting.find({(uint32_t)v.size(), hash64(v)});
        if (it != waiting.end() && !it->second.empty() && !claimed.count(start)) {
            claimed.insert(start);
            f.at[it->second.front()] = (int64_t)start;
            it->second.pop_front();
        }
        if ((!line.empty() && line[0] != '#') || claimed.count(start))
            header = false;
        line.clear();
        over = false;
    };
    for (uint64_t pos = 0; pos < f.size;) {
        size_t n = (size_t)std::min<uint64_t>(kBlock, f.size - pos);
        if (!pread_some(fd, b, n, (off_t)pos)) {
            f.err = errno ? errno : EIO;
            ::close(fd);
            return f;
        }
        if (b.empty())
            break;
        for (size_t i = 0; i < b.size(); i++) {
            if (b[i] == '\n') {
                take();
                start = pos + i + 1;
            } else if (line.size() < kLineMax) {
                line += b[i];
            } else {
                over = true;
            }
        }
        pos += b.size();
    }
    if (!line.empty() || over)
        take();
    ::close(fd);
    f.pattern = header ? CardPattern::Header : CardPattern::None;
    f.ok = true;
    return f;
}

CardCut card_clear(const std::string& path, const std::vector<CardLine>& ranges, const std::vector<CardLine>& placed)
{
    CardCut c;
    c.cut.assign(ranges.size(), false);
    int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        c.err = errno;
        c.ok = c.missing = errno == ENOENT;
        return c;
    }
    struct stat st;
    std::string buf;
    if (fstat(fd, &st) != 0 || (st.st_size && !pread_all(fd, buf, 1, st.st_size - 1))) {
        c.err = errno ? errno : EIO;
        ::close(fd);
        return c;
    }
    uint64_t size = (uint64_t)st.st_size, have = size ? size - 1 : 0, cut = size;
    c.size = size;
    std::vector<bool> taken(ranges.size(), false);
    bool tail = size && buf[0] == '\n';
    for (uint64_t end = size - 1; tail;) {
        uint64_t s = 0;
        bool found = false;
        while (!found) {
            size_t k = end > have ? buf.rfind('\n', (size_t)(end - have) - 1) : std::string::npos;
            if (k != std::string::npos || !have) {
                s = k != std::string::npos ? have + k + 1 : 0;
                found = true;
            } else if (end - have > kLineMax) {
                break;
            } else {
                size_t n = (size_t)std::min<uint64_t>(kBlock, have);
                std::string blk;
                if (!pread_all(fd, blk, n, (off_t)(have - n))) {
                    c.err = errno ? errno : EIO;
                    ::close(fd);
                    return c;
                }
                buf = blk + buf;
                have -= n;
            }
        }
        if (!found)
            break;
        std::string_view v = strip(std::string_view(buf).substr((size_t)(s - have), (size_t)(end - s)));
        uint64_t h = hash64(v);
        bool held = false;
        for (const CardLine& p : placed)
            held = held || (p.off == s && p.len == v.size() && p.hash == h);
        size_t j = 0;
        while (j < ranges.size() && (taken[j] || ranges[j].len != v.size() || ranges[j].hash != h))
            j++;
        if (held || j == ranges.size())
            break;
        taken[j] = true;
        cut = s;
        if (!s)
            break;
        end = s - 1;
    }
    if (cut == size) {
        ::close(fd);
        c.ok = true;
        return c;
    }
    std::string again;
    if (fstat(fd, &st) != 0 || (uint64_t)st.st_size != size || !pread_all(fd, again, (size_t)(size - cut), (off_t)cut) ||
        std::string_view(again) != std::string_view(buf).substr((size_t)(cut - have))) {
        c.err = errno ? errno : EAGAIN;
        ::close(fd);
        return c;
    }
    if (ftruncate(fd, (off_t)cut) != 0 || fsync(fd) != 0) {
        c.err = errno ? errno : EIO;
        ::close(fd);
        return c;
    }
    if (::close(fd) != 0) {
        c.err = errno;
        return c;
    }
    c.cut = taken;
    c.size = cut;
    c.ok = true;
    return c;
}

bool card_root(const std::string& root, uint64_t dev, bool mount)
{
    errno = ENODEV;
    if (!dev)
        return false;
    struct stat a, b;
    if (stat(root.c_str(), &a) != 0)
        return false;
    errno = ENODEV;
    if ((uint64_t)a.st_dev != dev)
        return false;
    return !mount || (stat(dir_of(root).c_str(), &b) == 0 && b.st_dev != a.st_dev);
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
    size_t at = 0;
    return marks_at(b, at);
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
    const std::vector<uint8_t>& b = store_.meta();
    size_t at = 0;
    marks_ = marks_at(b, at);
    cards_.clear();
    fresh_ = b.size() - at < sizeof kSection || memcmp(b.data() + at, kSection, sizeof kSection) != 0;
    if (fresh_)
        return;
    Cursor c{b, at + sizeof kSection};
    reader_s_ = c.get<int64_t>();
    record_ = reader_s_ > 0;
    comp_ = c.get<uint8_t>();
    std::deque<PlayEntry>& q = store_.edit();
    uint32_t keys = c.get<uint32_t>();
    for (uint32_t k = 0; c.ok && k < keys; k++) {
        std::string key = c.str();
        uint32_t n = c.get<uint32_t>();
        for (uint32_t i = 0; c.ok && i < n; i++) {
            uint32_t seq = c.get<uint32_t>();
            uint64_t off = c.get<uint64_t>();
            uint32_t len = c.get<uint32_t>();
            uint64_t hash = c.get<uint64_t>();
            uint8_t flags = c.get<uint8_t>();
            auto it = std::lower_bound(q.begin(), q.end(), seq, [](const PlayEntry& e, uint32_t s) { return e.seq < s; });
            if (!c.ok || it == q.end() || it->seq != seq || it->card != key)
                continue;
            it->placed = true;
            it->place_off = off;
            it->place_len = len;
            it->place_hash = hash;
            it->place_flags = flags;
            owe(key);
        }
    }
    keys = c.get<uint32_t>();
    for (uint32_t k = 0; c.ok && k < keys; k++) {
        std::string key = c.str();
        uint32_t n = c.get<uint32_t>();
        for (uint32_t i = 0; c.ok && i < n; i++) {
            Range r;
            r.line.off = c.get<uint64_t>();
            r.line.len = c.get<uint32_t>();
            r.line.hash = c.get<uint64_t>();
            r.n = ++order_;
            if (c.ok) {
                cards_[key].clear.push_back(r);
                owe(key);
            }
        }
    }
    done_.clear();
    if (c.ok && b.size() - c.at >= sizeof kDoneSection && memcmp(b.data() + c.at, kDoneSection, sizeof kDoneSection) == 0) {
        c.at += sizeof kDoneSection;
        uint32_t logs = c.get<uint32_t>();
        for (uint32_t l = 0; c.ok && l < logs; l++) {
            DoneLog d;
            d.id = c.get<uint64_t>();
            d.key = c.str();
            d.lost = c.get<uint8_t>() != 0;
            uint32_t n = c.get<uint32_t>();
            for (uint32_t i = 0; c.ok && i < n; i++) {
                ScrobDoneItem it;
                it.seq = c.get<uint32_t>();
                it.start_s = c.get<int64_t>();
                it.artist = c.str();
                it.title = c.str();
                it.sent_to = c.get<uint8_t>();
                if (c.ok && d.items.size() < kScrobDone)
                    d.items.push_back(std::move(it));
            }
            if (c.ok && done_.size() < 2 * kScrobDoneLogs)
                done_.push_back(std::move(d));
        }
    }
    if (!c.ok)
        fprintf(stderr, "funeos: scrobbler log queue card record bad, read in part\n");
}

void CardLog::add(PlayEntry e) { store_.append(std::move(e)); }

void CardLog::owe(const std::string& key)
{
    Card& c = cards_[key];
    c.owed = c.wait = true;
    kick_ = true;
}

void CardLog::expose()
{
    epoch_++;
    owe(key_);
}

bool CardLog::exposed(const PlayEntry& e, bool hosted) const
{
    if (!e.placed)
        return false;
    return (e.place_flags & (kPlaceLost | kPlaceMtp)) || !e.this_boot || hosted || e.place_epoch != epoch_;
}

bool CardLog::verified(const std::string& key) const
{
    auto it = cards_.find(key);
    return it != cards_.end() && it->second.found && it->second.found_epoch == epoch_;
}

bool CardLog::waits(const std::string& key) const
{
    auto it = cards_.find(key);
    return it != cards_.end() && it->second.wait;
}

uint64_t CardLog::sub_id(const std::string& key) const
{
    uint64_t id = store_.id();
    std::string s((const char*)&id, sizeof id);
    return hash64(s + key);
}

bool CardLog::sub_key(uint64_t id, const std::string& adopted, std::string& key) const
{
    std::set<std::string> keys = {adopted};
    for (const PlayEntry& e : store_.entries())
        keys.insert(e.card);
    for (const auto& kv : cards_)
        if (!kv.second.clear.empty())
            keys.insert(kv.first);
    for (const DoneLog& d : done_)
        if (!d.items.empty() || d.lost)
            keys.insert(d.key);
    for (const std::string& k : keys)
        if (sub_id(k) == id) {
            key = k;
            return true;
        }
    return false;
}

void CardLog::serve(const std::string& key, uint32_t after, const std::function<bool(const PlayEntry&)>& fn, bool get)
{
    size_t served = store_.served_count(), i = 0;
    bool ok = verified(key);
    for (const PlayEntry& e : store_.entries()) {
        if (i++ >= served)
            break;
        if (!e.card.empty() && e.card != key)
            continue;
        if (job_ && kind_ == Kind::Append && std::find(batch_.begin(), batch_.end(), e.seq) != batch_.end())
            break;
        if (!win_.empty() && e.card == win_key_ && std::find(win_.begin(), win_.end(), e.seq) != win_.end())
            break;
        if (e.placed && !(e.place_flags & kPlaceLost) && !ok) {
            Card& c = cards_[key];
            if (!(job_ && kind_ == Kind::Find) && (get || (!c.owed && find_back_.at < 0))) {
                c.owed = true;
                find_back_.at = -1;
                kick_ = true;
            }
            break;
        }
        if (e.seq > after && !fn(e))
            break;
    }
}

uint32_t CardLog::newest(const std::string& key, bool get)
{
    uint32_t last = 0;
    serve(
        key, 0,
        [&last](const PlayEntry& e) {
            last = e.seq;
            return true;
        },
        get);
    return last;
}

uint32_t CardLog::held(const std::string& key) const
{
    for (const PlayEntry& e : store_.entries())
        if (e.card.empty() || e.card == key)
            return e.seq;
    return 0;
}

void CardLog::served(const std::string& key, const std::vector<uint32_t>& seqs)
{
    if (key.empty())
        return;
    bool moved = false;
    for (PlayEntry& e : store_.edit())
        if (e.card.empty() && std::find(seqs.begin(), seqs.end(), e.seq) != seqs.end()) {
            e.card = key;
            moved = true;
        }
    if (moved)
        store_.changed();
}

void CardLog::clear_add(const std::string& key, const CardLine& l) { cards_[key].clear.push_back({l, ++order_}); }

void CardLog::trim_clears()
{
    size_t total = 0;
    for (const auto& kv : cards_)
        total += kv.second.clear.size();
    std::map<std::string, size_t> left;
    for (; total > kCardClearMax; total--) {
        Card* old = nullptr;
        const std::string* name = nullptr;
        for (auto& kv : cards_)
            if (!kv.second.clear.empty() && (!old || kv.second.clear.front().n < old->clear.front().n)) {
                old = &kv.second;
                name = &kv.first;
            }
        old->clear.erase(old->clear.begin());
        left[*name]++;
    }
    for (const auto& kv : left)
        fprintf(stderr, "funeos: scrobbler log: %zu sent lines left on card %s\n", kv.second, kv.first.c_str());
}

size_t CardLog::clear_count(const std::string& key) const
{
    auto it = cards_.find(key);
    return it == cards_.end() ? 0 : it->second.clear.size();
}

void CardLog::ack(const std::string& key, uint32_t up_to)
{
    std::vector<uint32_t> drop;
    bool moved = false;
    for (const PlayEntry& e : store_.entries()) {
        if (e.seq > up_to)
            break;
        if (e.card != key)
            continue;
        if (job_ && kind_ == Kind::Append && std::find(batch_.begin(), batch_.end(), e.seq) != batch_.end()) {
            batch_acked_.push_back(e.seq);
            continue;
        }
        if (e.placed && !(e.place_flags & kPlaceLost)) {
            clear_add(key, {e.place_off, e.place_len, e.place_hash});
            moved = true;
        }
        drop.push_back(e.seq);
    }
    if (moved) {
        trim_clears();
        cards_[key].cut = true;
        kick_ = true;
    }
    if (drop.empty())
        return;
    store_.drop(drop);
    save();
}

void CardLog::window(const std::string& key, std::vector<uint32_t> seqs)
{
    win_key_ = key;
    win_ = std::move(seqs);
}

CardLog::DoneLog* CardLog::done_log(const std::string& key)
{
    uint64_t id = sub_id(key);
    for (DoneLog& d : done_)
        if (d.key == key && d.id == id)
            return &d;
    return nullptr;
}

void CardLog::lose(const std::string& key)
{
    if (DoneLog* d = done_log(key)) {
        d->lost = true;
        return;
    }
    DoneLog d;
    d.id = sub_id(key);
    d.key = key;
    d.lost = true;
    done_.push_back(std::move(d));
}

void CardLog::done_prune()
{
    std::set<std::string> gone;
    for (auto it = done_.begin(); it != done_.end();)
        if (it->id != sub_id(it->key)) {
            if (!it->items.empty() || it->lost)
                gone.insert(it->key);
            it = done_.erase(it);
        } else {
            ++it;
        }
    for (const std::string& k : gone)
        lose(k);
    size_t held = 0;
    for (const DoneLog& d : done_)
        held += !d.items.empty();
    for (DoneLog& d : done_) {
        if (held <= kScrobDoneLogs)
            break;
        if (d.items.empty())
            continue;
        d.items.clear();
        d.lost = true;
        held--;
    }
    for (auto it = done_.begin(); done_.size() > 2 * kScrobDoneLogs && it != done_.end();)
        it = it->items.empty() ? done_.erase(it) : it + 1;
}

void CardLog::done_add(const std::string& key, const std::vector<ScrobDoneItem>& items)
{
    if (items.empty())
        return;
    done_prune();
    DoneLog* d = done_log(key);
    if (!d) {
        DoneLog n;
        n.id = sub_id(key);
        n.key = key;
        done_.push_back(std::move(n));
        d = &done_.back();
    }
    for (const ScrobDoneItem& it : items)
        d->items.push_back(it);
    while (d->items.size() > kScrobDone) {
        d->items.pop_front();
        d->lost = true;
    }
    done_prune();
}

const std::deque<ScrobDoneItem>* CardLog::done(const std::string& key)
{
    done_prune();
    DoneLog* d = done_log(key);
    return d && !d->items.empty() ? &d->items : nullptr;
}

bool CardLog::done_lost(const std::string& key)
{
    done_prune();
    DoneLog* d = done_log(key);
    return d && d->lost;
}

void CardLog::done_ack(const std::string& key, uint32_t up_to, bool lost_said)
{
    DoneLog* d = done_log(key);
    if (!d)
        return;
    while (!d->items.empty() && d->items.front().seq <= up_to)
        d->items.pop_front();
    if (lost_said)
        d->lost = false;
    if (d->items.empty() && !d->lost)
        done_.erase(done_.begin() + (d - done_.data()));
    save();
}

void CardLog::done_wipe()
{
    bool any = false;
    for (DoneLog& d : done_)
        if (!d.items.empty()) {
            d.items.clear();
            d.lost = any = true;
        }
    if (any)
        save();
}

void CardLog::reader(int64_t wall, bool timed)
{
    if (!timed)
        return;
    fresh_ = false;
    record_ = moded_ = true;
    if (reader_s_ > wall || wall - reader_s_ >= kDayS) {
        reader_s_ = wall;
        save();
    }
}

void CardLog::set_comp(uint8_t c)
{
    if (c == comp_)
        return;
    comp_ = c;
    save();
}

void CardLog::save()
{
    std::vector<uint8_t> b = card_marks_bytes(marks_);
    if (!fresh_) {
        b.insert(b.end(), kSection, kSection + sizeof kSection);
        put(b, reader_s_);
        put(b, comp_);
        std::map<std::string, std::vector<const PlayEntry*>> by;
        for (const PlayEntry& e : store_.entries())
            if (e.placed)
                by[e.card].push_back(&e);
        put(b, (uint32_t)by.size());
        for (const auto& kv : by) {
            put_key(b, kv.first);
            put(b, (uint32_t)kv.second.size());
            for (const PlayEntry* e : kv.second) {
                put(b, e->seq);
                put(b, e->place_off);
                put(b, e->place_len);
                put(b, e->place_hash);
                put(b, e->place_flags);
            }
        }
        uint32_t keys = 0;
        for (const auto& kv : cards_)
            keys += !kv.second.clear.empty();
        put(b, keys);
        for (const auto& kv : cards_) {
            if (kv.second.clear.empty())
                continue;
            put_key(b, kv.first);
            put(b, (uint32_t)kv.second.clear.size());
            for (const Range& r : kv.second.clear) {
                put(b, r.line.off);
                put(b, r.line.len);
                put(b, r.line.hash);
            }
        }
        if (!done_.empty()) {
            b.insert(b.end(), kDoneSection, kDoneSection + sizeof kDoneSection);
            put(b, (uint32_t)done_.size());
            for (const DoneLog& d : done_) {
                put(b, d.id);
                put_key(b, d.key);
                put(b, (uint8_t)d.lost);
                put(b, (uint32_t)d.items.size());
                for (const ScrobDoneItem& it : d.items) {
                    put(b, it.seq);
                    put(b, it.start_s);
                    put_key(b, it.artist);
                    put_key(b, it.title);
                    put(b, it.sent_to);
                }
            }
        }
    }
    store_.set_meta(std::move(b));
}

void CardLog::mode(const CardState& st)
{
    if (!st.timed) {
        record_ = record_ || (fresh_ && st.phone);
        return;
    }
    if (fresh_) {
        fresh_ = false;
        if (st.phone)
            reader_s_ = st.wall;
        save();
    }
    if (reader_s_ > st.wall) {
        reader_s_ = st.wall;
        save();
    }
    bool on = reader_s_ > 0 && st.wall - reader_s_ < kCardReaderDays * kDayS;
    if (!on && (record_ || !moded_)) {
        bool back = false;
        for (PlayEntry& e : store_.edit())
            if (e.placed && (e.place_flags & kPlaceLost)) {
                e.placed = false;
                e.place_flags = 0;
                back = true;
            }
        if (back)
            save();
    }
    record_ = on;
    moded_ = true;
}

void CardLog::edge(const CardState& st)
{
    bool mounted = st.mounts != mounts_;
    const PlayEntry* front = nullptr;
    for (auto it = store_.entries().begin(); mounted && !front && it != store_.entries().end(); ++it)
        if (!it->placed)
            front = &*it;
    if (front) {
        const std::string& key = front->card;
        uint32_t& n = missed_[key];
        n = key.empty() || key == st.key ? 0 : n + 1;
        if (n >= kCardLogMissMounts && !told_.count(key)) {
            told_.insert(key);
            size_t waiting = (size_t)std::count_if(store_.entries().begin(), store_.entries().end(),
                                                   [&](const PlayEntry& e) { return !e.placed && e.card == key; });
            fprintf(stderr, "funeos: scrobbler log: %zu plays wait for card %s, not mounted in %u mounts\n", waiting,
                    key.c_str(), kCardLogMissMounts);
        }
    }
    bool moved = st.key != key_;
    key_ = st.key;
    if (st.ready && (!ready_ || mounted || moved)) {
        retry_at_ = find_back_.at = cut_back_.at = -1;
        ro_ = false;
        expose();
        if (!cards_[st.key].clear.empty())
            cards_[st.key].cut = true;
    } else if (ready_ && !st.ready) {
        epoch_++;
    }
    if (st.mtp != mtp_) {
        expose();
        if (!st.mtp && !cards_[st.key].clear.empty())
            cards_[st.key].cut = true;
    }
    if (st.mtp_edges != mtp_edges_) {
        expose();
        if (st.mtp_logs != mtp_logs_)
            cards_[st.key].touched = true;
    }
    mtp_ = st.mtp;
    mtp_edges_ = st.mtp_edges;
    mtp_logs_ = st.mtp_logs;
    ready_ = st.ready;
    mounts_ = st.mounts;
}

void CardLog::fail(Backoff& b, int64_t now, const char* what)
{
    if (b.ms == kPlayLogRetryMs)
        fprintf(stderr, "funeos: scrobbler log %s failed, retry in %lld s\n", what, (long long)(b.ms / 1000));
    b.at = now + b.ms;
    b.ms = std::min(b.ms * 2, kPlayLogRetryMaxMs);
}

void CardLog::finish_append(int64_t now, const CardState& st, bool ok)
{
    Card& c = cards_[batch_key_];
    if (ok && res_->done.held) {
        c.owed = c.wait = c.shrunk = true;
        store_.drop(batch_acked_);
    } else if (ok) {
        const CardDone& d = res_->done;
        marks_[batch_key_] = d.mark;
        c.below = false;
        if (d.missing) {
            c.hint = c.owed = true;
            kick_ = true;
        }
        std::vector<uint32_t> drop;
        std::deque<PlayEntry>& q = store_.edit();
        for (size_t j = 0; j < batch_.size(); j++) {
            uint32_t seq = batch_[j];
            auto it = std::lower_bound(q.begin(), q.end(), seq, [](const PlayEntry& e, uint32_t s) { return e.seq < s; });
            bool here = it != q.end() && it->seq == seq;
            bool acked = std::find(batch_acked_.begin(), batch_acked_.end(), seq) != batch_acked_.end();
            if (!here)
                continue;
            if (acked || !record_ || j >= d.at.size()) {
                if (acked && j < d.at.size())
                    clear_add(batch_key_, card_line(scrobbler_line(*it), d.at[j]));
                c.cut = c.cut || acked;
                drop.push_back(seq);
                continue;
            }
            CardLine l = card_line(scrobbler_line(*it), d.at[j]);
            it->card = batch_key_;
            it->placed = true;
            it->place_off = l.off;
            it->place_len = l.len;
            it->place_hash = l.hash;
            it->place_epoch = job_epoch_;
            it->place_flags = job_mtp_ || st.mtp ? kPlaceMtp : 0;
        }
        trim_clears();
        store_.drop(drop);
        save();
        if (failing_)
            fprintf(stderr, "funeos: scrobbler log written again\n");
        failing_ = false;
        retry_ms_ = kPlayLogRetryMs;
        retry_at_ = -1;
    } else {
        store_.drop(batch_acked_);
        if (res_->done.err == EROFS) {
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
    }
    batch_.clear();
    batch_acked_.clear();
}

void CardLog::finish_find(int64_t now, bool ok)
{
    Card& c = cards_[batch_key_];
    if (c.shrunk) {
        c.shrunk = false;
        c.below = true;
    }
    if (!ok) {
        fail(find_back_, now, "check");
        c.wait = false;
        return;
    }
    find_back_ = Backoff();
    const CardFound& f = res_->found;
    bool upload = f.pattern != CardPattern::None || job_hint_ || job_touched_, noid = batch_key_ == kNoId;
    size_t gone = 0, lost = 0;
    std::vector<uint32_t> drop;
    std::deque<PlayEntry>& q = store_.edit();
    for (size_t i = 0; i < want_.size() && i < f.at.size(); i++) {
        auto it = std::lower_bound(q.begin(), q.end(), want_[i], [](const PlayEntry& e, uint32_t s) { return e.seq < s; });
        if (it == q.end() || it->seq != want_[i] || !it->placed || it->card != batch_key_)
            continue;
        if (f.at[i] >= 0) {
            it->place_off = (uint64_t)f.at[i];
            it->place_flags &= (uint8_t)~kPlaceLost;
        } else if (it->place_flags & kPlaceLost) {
        } else if (upload && !noid) {
            drop.push_back(it->seq);
            gone++;
        } else if (record_) {
            it->place_flags |= kPlaceLost;
            lost++;
        } else {
            it->placed = false;
            it->place_flags = 0;
        }
    }
    for (size_t j = 0; j < want_cut_.size() && want_.size() + j < f.at.size(); j++) {
        int64_t at = f.at[want_.size() + j];
        for (size_t k = 0; k < c.clear.size(); k++) {
            if (c.clear[k].n != want_cut_[j])
                continue;
            if (at >= 0)
                c.clear[k].line.off = (uint64_t)at;
            else if (upload)
                c.clear.erase(c.clear.begin() + (long)k);
            break;
        }
    }
    if (gone)
        fprintf(stderr, "funeos: scrobbler log: %zu plays gone from card %s, taken as sent outside\n", gone,
                batch_key_.c_str());
    if (lost)
        fprintf(stderr, "funeos: scrobbler log: %zu plays missing from card %s, sent for a check\n", lost,
                batch_key_.c_str());
    c.found = true;
    c.found_epoch = job_epoch_;
    if (job_epoch_ == epoch_)
        c.owed = c.wait = false;
    if (job_hint_)
        c.hint = false;
    if (job_touched_ && !job_mtp_)
        c.touched = false;
    store_.drop(drop);
    save();
}

void CardLog::finish_cut(int64_t now, const CardState& st, bool ok)
{
    Card& c = cards_[batch_key_];
    if (!ok) {
        if (res_->cut.err == EROFS) {
            ro_ = true;
            ro_mount_ = st.mounts;
        } else {
            fail(cut_back_, now, "clear");
        }
        c.cut = true;
        return;
    }
    cut_back_ = Backoff();
    const CardCut& r = res_->cut;
    if (r.missing) {
        c.clear.clear();
    } else {
        bool any = false;
        for (size_t j = 0; j < want_cut_.size() && j < r.cut.size(); j++) {
            if (!r.cut[j])
                continue;
            any = true;
            for (size_t k = 0; k < c.clear.size(); k++)
                if (c.clear[k].n == want_cut_[j]) {
                    c.clear.erase(c.clear.begin() + (long)k);
                    break;
                }
        }
        if (any)
            marks_[batch_key_] = {r.size};
    }
    save();
}

void CardLog::finish(int64_t now, const CardState& st)
{
    if (!job_ || (persist_ && persist_->done_below() <= job_))
        return;
    job_ = 0;
    Kind k = kind_;
    kind_ = Kind::None;
    bool ok = res_->state.load() == 1;
    if (k == Kind::Append)
        finish_append(now, st, ok);
    else if (k == Kind::Find)
        finish_find(now, ok);
    else
        finish_cut(now, st, ok);
    res_.reset();
}

void CardLog::launch(int64_t now, const CardState& st, Kind k, std::function<void()> fn)
{
    kind_ = k;
    job_epoch_ = epoch_;
    job_mtp_ = st.mtp;
    batch_key_ = st.key;
    auto res = res_;
    auto failed = [res] { res->state = 2; };
    if (persist_) {
        job_ = persist_->call(root_ + "/" + kScrobblerLog, std::move(fn), std::move(failed));
    } else {
        fn();
        job_ = 1;
        finish(now, st);
    }
}

bool CardLog::start_find(int64_t now, const CardState& st)
{
    Card& c = cards_[st.key];
    if (!c.owed || (find_back_.at >= 0 && now < find_back_.at))
        return false;
    want_.clear();
    want_cut_.clear();
    std::vector<CardLine> w;
    for (const PlayEntry& e : store_.entries())
        if (e.placed && e.card == st.key) {
            want_.push_back(e.seq);
            w.push_back({e.place_off, e.place_len, e.place_hash});
        }
    for (const Range& r : c.clear) {
        want_cut_.push_back(r.n);
        w.push_back(r.line);
    }
    job_hint_ = c.hint;
    job_touched_ = c.touched;
    if (w.empty()) {
        c.owed = c.wait = c.hint = false;
        c.found = true;
        c.found_epoch = epoch_;
        if (c.shrunk) {
            c.shrunk = false;
            c.below = true;
        }
        if (!st.mtp)
            c.touched = false;
        return false;
    }
    res_ = std::make_shared<Result>();
    auto res = res_;
    std::string path = root_ + "/" + kScrobblerLog, root = root_;
    CardFind find = find_ ? find_ : card_find;
    uint64_t dev = st.dev;
    bool mount = st.mount;
    launch(now, st, Kind::Find, [res, path, root, dev, mount, w = std::move(w), find] {
        if (!card_root(root, dev, mount)) {
            res->found.err = errno;
            res->state = 2;
            return;
        }
        res->found = find(path, w);
        if (res->found.ok)
            res->state = 1;
        else if (!res->state.load())
            res->state = 2;
    });
    return true;
}

bool CardLog::start_cut(int64_t now, const CardState& st)
{
    Card& c = cards_[st.key];
    if (c.clear.empty())
        c.cut = false;
    if (!c.cut || c.owed || st.mtp || ro_ || store_.pending() || (cut_back_.at >= 0 && now < cut_back_.at))
        return false;
    c.cut = false;
    want_cut_.clear();
    std::vector<CardLine> ranges, placed;
    for (const Range& r : c.clear) {
        want_cut_.push_back(r.n);
        ranges.push_back(r.line);
    }
    for (const PlayEntry& e : store_.entries())
        if (e.placed && e.card == st.key)
            placed.push_back({e.place_off, e.place_len, e.place_hash});
    res_ = std::make_shared<Result>();
    auto res = res_;
    std::string path = root_ + "/" + kScrobblerLog, root = root_;
    CardClear clear = clear_ ? clear_ : card_clear;
    uint64_t dev = st.dev;
    bool mount = st.mount;
    launch(now, st, Kind::Clear,
           [res, path, root, dev, mount, ranges = std::move(ranges), placed = std::move(placed), clear] {
               if (!card_root(root, dev, mount)) {
                   res->cut.err = errno;
                   res->state = 2;
                   return;
               }
               res->cut = clear(path, ranges, placed);
               if (res->cut.ok)
                   res->state = 1;
               else if (!res->state.load())
                   res->state = 2;
           });
    return true;
}

void CardLog::start_append(int64_t now, const CardState& st)
{
    std::string lines;
    std::vector<uint32_t> seqs;
    size_t served = store_.served_count(), i = 0;
    for (const PlayEntry& e : store_.entries()) {
        if ((!e.card.empty() && e.card != st.key) || e.placed) {
            i++;
            continue;
        }
        if (i++ >= served) {
            waiting_ = waiting_ || (e.seq > store_.durable() && !store_.retrying(now));
            continue;
        }
        if (st.reader && e.queued_ms >= 0 && now - e.queued_ms < kCardHoldMs) {
            if (hold_at_ < 0 || e.queued_ms + kCardHoldMs < hold_at_)
                hold_at_ = e.queued_ms + kCardHoldMs;
            continue;
        }
        lines += scrobbler_line(e);
        seqs.push_back(e.seq);
    }
    if (seqs.empty())
        return;
    batch_ = std::move(seqs);
    res_ = std::make_shared<Result>();
    auto res = res_;
    auto it = marks_.find(st.key);
    CardMark rec = it != marks_.end() ? it->second : CardMark();
    std::string path = root_ + "/" + kScrobblerLog, header = scrobbler_header(client_), root = root_;
    CardAppend append = append_;
    uint64_t dev = st.dev;
    bool mount = st.mount, hold = !cards_[st.key].below;
    launch(now, st, Kind::Append,
           [res, path, root, dev, mount, header, lines = std::move(lines), rec, append, hold] {
               if (!card_root(root, dev, mount)) {
                   res->done.err = errno;
                   res->state = 2;
                   return;
               }
               res->done = append ? append(path, header, lines, &rec) : card_append(path, header, lines, &rec, hold);
               if (res->done.ok)
                   res->state = 1;
               else if (!res->state.load())
                   res->state = 2;
           });
}

void CardLog::tick(int64_t now, const CardState& st)
{
    store_.tick(now);
    edge(st);
    mode(st);
    finish(now, st);
    kick_ = false;
    std::deque<PlayEntry>& q = store_.edit();
    for (auto it = q.rbegin(); it != q.rend() && it->this_boot && it->queued_ms < 0; ++it)
        it->queued_ms = now;
    std::vector<uint32_t> stale;
    for (const PlayEntry& e : store_.entries())
        if (!e.timed && !e.this_boot)
            stale.push_back(e.seq);
    if (!stale.empty()) {
        fprintf(stderr, "funeos: scrobbler log: %zu plays with no clock from an earlier boot dropped\n", stale.size());
        store_.drop(stale);
    }
    waiting_ = false;
    hold_at_ = -1;
    if (!st.ready || job_ || (st.keyed && st.key.empty()))
        return;
    if (start_find(now, st) || start_cut(now, st))
        return;
    if (ro_ || (retry_at_ >= 0 && now < retry_at_) || waits(st.key))
        return;
    start_append(now, st);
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
    if (kick_)
        take(now);
    if (retry_at_ >= 0 && !job_)
        take(retry_at_);
    for (int64_t t : {find_back_.at, cut_back_.at, hold_at_})
        if (t > now && !job_)
            take(t);
    return w;
}

}
