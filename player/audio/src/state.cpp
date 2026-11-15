#include "state.h"
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fa {

namespace {

const char kQueueMagic[4] = {'F', 'D', 'Q', '3'};
const char kQueueMagic2[4] = {'F', 'D', 'Q', '2'};
const char kQueueMagic1[4] = {'F', 'D', 'Q', '1'};
constexpr off_t kQueueFileMax = off_t(64) << 20;

bool get32(const std::string& s, size_t end, size_t& at, uint32_t& v)
{
    if (end < 4 || at > end - 4)
        return false;
    memcpy(&v, s.data() + at, 4);
    at += 4;
    return true;
}

bool read_all(const std::string& path, std::string& out)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    out.clear();
    char buf[16384];
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ::close(fd);
            return n == 0;
        }
        out.append(buf, size_t(n));
    }
}

bool find_number(const std::string& t, const char* key, uint64_t& v)
{
    std::string k = std::string("\"") + key + "\":";
    size_t p = t.find(k);
    if (p == std::string::npos)
        return false;
    const char* s = t.c_str() + p + k.size();
    char* end = nullptr;
    v = strtoull(s, &end, 10);
    return end != s;
}

bool find_word(const std::string& t, const char* key, std::string& v)
{
    std::string k = std::string("\"") + key + "\":";
    size_t p = t.find(k);
    if (p == std::string::npos)
        return false;
    p += k.size();
    if (p < t.size() && t[p] == '"') {
        size_t e = t.find('"', p + 1);
        if (e == std::string::npos)
            return false;
        v = t.substr(p + 1, e - p - 1);
        return true;
    }
    size_t e = t.find_first_of(",}", p);
    if (e == std::string::npos)
        return false;
    v = t.substr(p, e - p);
    return true;
}

const char* repeat_name(Repeat r)
{
    return r == Repeat::All ? "all" : r == Repeat::One ? "one" : "off";
}

constexpr std::array<std::array<uint32_t, 256>, 4> crc_table()
{
    std::array<std::array<uint32_t, 256>, 4> t{};
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
        t[0][i] = c;
    }
    for (int k = 1; k < 4; k++)
        for (uint32_t i = 0; i < 256; i++)
            t[k][i] = t[0][t[k - 1][i] & 0xff] ^ (t[k - 1][i] >> 8);
    return t;
}

constexpr std::array<std::array<uint32_t, 256>, 4> kCrc = crc_table();

void put32_at(uint8_t*& w, uint32_t v)
{
    memcpy(w, &v, 4);
    w += 4;
}

template <class Path, class SpanAt, class OriginAt>
std::vector<uint8_t> encode(uint32_t rev, uint32_t index, size_t count, Path path, SpanAt span, OriginAt origin,
                            const std::vector<uint32_t>& order, const std::vector<std::string>& origins)
{
    std::vector<uint16_t> remap(origins.size(), kNoOrigin);
    std::vector<const std::string*> table;
    size_t size = 16 + 4 + order.size() * 4 + 4 + count * 2 + 4;
    for (size_t i = 0; i < count; i++) {
        size += 12 + path(i).size();
        uint16_t o = origin(i);
        if (o < origins.size() && !origins[o].empty() && remap[o] == kNoOrigin) {
            remap[o] = uint16_t(table.size());
            table.push_back(&origins[o]);
        }
    }
    for (const std::string* t : table)
        size += 4 + t->size();
    std::vector<uint8_t> s(size);
    uint8_t* w = s.data();
    memcpy(w, kQueueMagic, 4);
    w += 4;
    put32_at(w, rev);
    put32_at(w, index);
    put32_at(w, uint32_t(count));
    for (size_t i = 0; i < count; i++) {
        const std::string& p = path(i);
        Span sp = span(i);
        put32_at(w, uint32_t(p.size()));
        memcpy(w, p.data(), p.size());
        w += p.size();
        put32_at(w, sp.begin_ms);
        put32_at(w, sp.end_ms);
    }
    put32_at(w, uint32_t(order.size()));
    if (!order.empty())
        memcpy(w, order.data(), order.size() * 4);
    w += order.size() * 4;
    put32_at(w, uint32_t(table.size()));
    for (const std::string* t : table) {
        put32_at(w, uint32_t(t->size()));
        memcpy(w, t->data(), t->size());
        w += t->size();
    }
    for (size_t i = 0; i < count; i++) {
        uint16_t o = origin(i);
        uint16_t v = o < remap.size() ? remap[o] : kNoOrigin;
        memcpy(w, &v, 2);
        w += 2;
    }
    put32_at(w, crc32(s.data(), size - 4));
    return s;
}

}

uint32_t crc32(const void* data, size_t n)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = 0xffffffffu;
    for (; n >= 4; n -= 4, p += 4) {
        c ^= uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        c = kCrc[3][c & 0xff] ^ kCrc[2][(c >> 8) & 0xff] ^ kCrc[1][(c >> 16) & 0xff] ^ kCrc[0][c >> 24];
    }
    for (; n; n--, p++)
        c = kCrc[0][(c ^ *p) & 0xff] ^ (c >> 8);
    return ~c;
}

bool read_exact(const std::string& path, std::string& out)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size > kQueueFileMax) {
        ::close(fd);
        return false;
    }
    std::string().swap(out);
    out.resize(size_t(sb.st_size));
    size_t done = 0;
    while (done < out.size()) {
        ssize_t n = ::read(fd, &out[done], out.size() - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += size_t(n);
    }
    ::close(fd);
    return done == out.size();
}

namespace {

bool write_bytes(const std::string& path, const char* data, size_t size)
{
    std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    size_t done = 0;
    bool ok = true;
    while (done < size) {
        ssize_t n = ::write(fd, data + done, size - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ok = false;
            break;
        }
        done += size_t(n);
    }
    ok = ok && fsync(fd) == 0;
    ok = ::close(fd) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    size_t slash = path.rfind('/');
    std::string dir = slash == std::string::npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
    int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0)
        return false;
    bool synced = fsync(dfd) == 0;
    ::close(dfd);
    return synced;
}

}

bool write_atomic(const std::string& path, const std::string& data)
{
    return write_bytes(path, data.data(), data.size());
}

void clean_tmp(const std::string& dir)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d)) {
        size_t n = strlen(e->d_name);
        if (n > 4 && !strcmp(e->d_name + n - 4, ".tmp"))
            unlink((dir + "/" + e->d_name).c_str());
    }
    closedir(d);
}

std::vector<uint8_t> encode_queue(const PlayState& st)
{
    return encode(
        st.rev, st.index, st.paths.size(), [&](size_t i) -> const std::string& { return st.paths[i]; },
        [&](size_t i) { return i < st.spans.size() ? st.spans[i] : Span{}; },
        [&](size_t i) { return i < st.entry_origin.size() ? st.entry_origin[i] : kNoOrigin; }, st.order, st.origins);
}

std::vector<uint8_t> encode_queue(const PlayQueue& q)
{
    static const std::vector<uint32_t> kNoOrder;
    return encode(
        q.rev(), q.current_row(), q.count(), [&](size_t i) -> const std::string& { return q.path(uint32_t(i)); },
        [&](size_t i) { return q.span(uint32_t(i)); }, [&](size_t i) { return q.origin_index(uint32_t(i)); },
        q.shuffle() ? q.order() : kNoOrder, q.origins());
}

bool decode_queue(const std::string& d, PlayState& st)
{
    bool tagged = d.size() >= 4 && !memcmp(d.data(), kQueueMagic, 4);
    bool spans = tagged || (d.size() >= 4 && !memcmp(d.data(), kQueueMagic2, 4));
    if (d.size() < 24 || (!spans && memcmp(d.data(), kQueueMagic1, 4)))
        return false;
    uint32_t crc;
    memcpy(&crc, d.data() + d.size() - 4, 4);
    if (crc != crc32(d.data(), d.size() - 4))
        return false;
    size_t end = d.size() - 4, at = 4;
    uint32_t count, n;
    if (!get32(d, end, at, st.rev) || !get32(d, end, at, st.index) || !get32(d, end, at, count) ||
        count > (d.size() - 24) / (spans ? 12 : 4))
        return false;
    std::vector<std::string>().swap(st.paths);
    std::vector<Span>().swap(st.spans);
    st.paths.reserve(count);
    if (spans)
        st.spans.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        if (!get32(d, end, at, n) || n > end - at)
            return false;
        st.paths.emplace_back(d, at, n);
        at += n;
        Span sp;
        if (spans && (!get32(d, end, at, sp.begin_ms) || !get32(d, end, at, sp.end_ms)))
            return false;
        if (spans)
            st.spans.push_back(sp);
    }
    if (!get32(d, end, at, n) || n > (end - at) / 4 || (!tagged && n * 4 != end - at))
        return false;
    st.order.resize(n);
    for (uint32_t i = 0; i < n; i++)
        get32(d, end, at, st.order[i]);
    st.origins.clear();
    st.entry_origin.clear();
    if (tagged) {
        uint32_t items;
        if (!get32(d, end, at, items) || items > kMaxOrigins || items > (end - at) / 4)
            return false;
        st.origins.reserve(items);
        for (uint32_t i = 0; i < items; i++) {
            if (!get32(d, end, at, n) || n > end - at)
                return false;
            st.origins.emplace_back(d, at, n);
            at += n;
        }
        if (end - at != size_t(count) * 2)
            return false;
        st.entry_origin.resize(count);
        for (uint32_t i = 0; i < count; i++) {
            memcpy(&st.entry_origin[i], d.data() + at, 2);
            at += 2;
            if (st.entry_origin[i] != kNoOrigin && st.entry_origin[i] >= items)
                return false;
        }
    }
    if (st.index >= count)
        st.index = 0;
    return true;
}

std::string encode_state(const PlayState& st)
{
    char buf[256], vol[48] = "", num[32] = "", rate[32] = "";
    if (st.volume >= 0 && st.gain >= 0)
        snprintf(vol, sizeof vol, ",\"volume\":%d,\"gain\":%d", st.volume, st.gain);
    else if (st.volume >= 0)
        snprintf(vol, sizeof vol, ",\"volume\":%d", st.volume);
    if (st.volume >= 0 && st.number >= 0)
        snprintf(num, sizeof num, ",\"volumeNumber\":%d", st.number);
    if (st.rate)
        snprintf(rate, sizeof rate, ",\"rate\":%u", st.rate);
    snprintf(buf, sizeof buf,
             "{\"index\":%u,\"position\":%llu%s,\"shuffle\":%s,\"repeat\":\"%s\",\"status\":\"%s\",\"queueRev\":%u%s%s}\n",
             st.index, (unsigned long long)st.position, rate, st.shuffle ? "true" : "false", repeat_name(st.repeat),
             st.playing ? "playing" : "paused", st.rev, vol, num);
    return buf;
}

bool decode_state(const std::string& t, PlayState& st, uint32_t& queue_rev)
{
    uint64_t index, position, rev;
    std::string shuffle, repeat, status;
    if (!find_number(t, "index", index) || !find_number(t, "position", position) || !find_number(t, "queueRev", rev) ||
        !find_word(t, "shuffle", shuffle) || !find_word(t, "repeat", repeat) || !find_word(t, "status", status))
        return false;
    st.index = uint32_t(index);
    st.position = position;
    st.shuffle = shuffle == "true";
    st.repeat = repeat == "all" ? Repeat::All : repeat == "one" ? Repeat::One : Repeat::Off;
    st.playing = status == "playing";
    uint64_t vol, rate;
    st.volume = find_number(t, "volume", vol) && vol <= 255 ? int(vol) : -1;
    uint64_t gain, num;
    st.gain = find_number(t, "gain", gain) && (gain == 0 || gain == 1 || gain == 3) ? int(gain) : -1;
    st.number = find_number(t, "volumeNumber", num) && num <= 100 ? int(num) : -1;
    st.rate = find_number(t, "rate", rate) && rate >= 8000 && rate <= 768000 ? uint32_t(rate) : 0;
    queue_rev = uint32_t(rev);
    return true;
}

bool save_queue(const std::string& dir, const PlayState& st)
{
    std::vector<uint8_t> b = encode_queue(st);
    return write_bytes(dir + "/queue.bin", reinterpret_cast<const char*>(b.data()), b.size());
}

bool save_state(const std::string& dir, const PlayState& st, const char* name)
{
    return write_atomic(dir + "/" + name, encode_state(st));
}

bool load_state(const std::string& dir, PlayState& st, const char* name)
{
    std::string q, s;
    PlayState fromq;
    if (!read_exact(dir + "/queue.bin", q) || !decode_queue(q, fromq) || fromq.paths.empty())
        return false;
    std::string().swap(q);
    PlayState fs;
    uint32_t qrev = 0;
    bool have_state = read_all(dir + "/" + name, s) && decode_state(s, fs, qrev);
    uint32_t rev = fromq.rev;
    size_t count = fromq.paths.size();
    bool shuffled = !fromq.order.empty();
    st = std::move(fromq);
    st.shuffle = shuffled;
    st.repeat = Repeat::Off;
    st.position = 0;
    st.playing = false;
    if (!have_state)
        return true;
    st.shuffle = fs.shuffle;
    st.repeat = fs.repeat;
    st.volume = fs.volume;
    st.gain = fs.gain;
    st.number = fs.number;
    if (qrev != rev || fs.index >= count)
        return true;
    st.index = fs.index;
    st.position = fs.position;
    st.rate = fs.rate;
    st.playing = fs.playing;
    return true;
}

bool load_volume(const std::string& dir, int& volume, int& gain, int* number)
{
    std::string s;
    PlayState st;
    uint32_t qrev = 0;
    if (!read_all(dir + "/state.json", s) || !decode_state(s, st, qrev) || st.volume < 0)
        return false;
    volume = st.volume;
    gain = st.gain;
    if (number)
        *number = st.number;
    return true;
}

}
