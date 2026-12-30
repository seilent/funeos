#include "state.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../core/ifaces.h"

namespace fa {

namespace {

constexpr off_t kQueueFileMax = off_t(64) << 20;

bool get32(const uint8_t* d, size_t end, size_t& at, uint32_t& v)
{
    if (end < 4 || at > end - 4)
        return false;
    memcpy(&v, d + at, 4);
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
    memcpy(w, fd::kQueueMagic, 4);
    w += 4;
    put32_at(w, rev);
    put32_at(w, index);
    put32_at(w, uint32_t(count));
    for (size_t i = 0; i < count; i++) {
        std::string_view p = path(i);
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

namespace {

uint32_t crc_add(uint32_t c, const void* data, size_t n)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (; n >= 4; n -= 4, p += 4) {
        c ^= uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        c = kCrc[3][c & 0xff] ^ kCrc[2][(c >> 8) & 0xff] ^ kCrc[1][(c >> 16) & 0xff] ^ kCrc[0][c >> 24];
    }
    for (; n; n--, p++)
        c = kCrc[0][(c ^ *p) & 0xff] ^ (c >> 8);
    return c;
}

}

uint32_t crc32(const void* data, size_t n) { return ~crc_add(0xffffffffu, data, n); }

std::shared_ptr<RowBlock> read_block(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return nullptr;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size > kQueueFileMax) {
        ::close(fd);
        return nullptr;
    }
    auto out = std::make_shared<RowBlock>(size_t(sb.st_size));
    size_t done = 0;
    while (done < out->cap) {
        ssize_t n = ::read(fd, out->mem.get() + done, out->cap - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += size_t(n);
    }
    ::close(fd);
    out->used = done;
    return done == out->cap ? out : nullptr;
}

namespace {

bool write_bytes(const std::string& path, const char* data, size_t size, mode_t mode = 0644)
{
    std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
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

bool write_atomic(const std::string& path, const std::string& data, mode_t mode)
{
    return write_bytes(path, data.data(), data.size(), mode);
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
        st.rev, st.index, st.rows.size(), [&](size_t i) { return st.rows.path(i); },
        [&](size_t i) { return st.rows.span(i); },
        [&](size_t i) { return i < st.entry_origin.size() ? st.entry_origin[i] : kNoOrigin; }, st.order, st.origins);
}

std::shared_ptr<QueueImage> image_queue(const PlayQueue& q)
{
    auto m = std::make_shared<QueueImage>();
    m->blocks = q.blocks();
    m->count = q.count();
    uint8_t* w = m->head;
    memcpy(w, fd::kQueueMagic, 4);
    w += 4;
    put32_at(w, q.rev());
    put32_at(w, q.current_row());
    put32_at(w, m->count);
    const std::vector<std::string>& origins = q.origins();
    std::vector<uint16_t> remap(origins.size(), kNoOrigin);
    std::vector<const std::string*> table;
    size_t orders = q.shuffle() ? q.order().size() : 0;
    size_t size = 4 + orders * 4 + 4 + size_t(m->count) * 2 + 4;
    for (uint32_t r = 0; r < m->count; r++) {
        const uint8_t* p = q.record(r);
        size_t n = q.record_size(r);
        if (!m->rows.empty() && m->rows.back().p + m->rows.back().n == p)
            m->rows.back().n += n;
        else
            m->rows.push_back({p, n});
        uint16_t o = q.origin_index(r);
        if (o < origins.size() && !origins[o].empty() && remap[o] == kNoOrigin) {
            remap[o] = uint16_t(table.size());
            table.push_back(&origins[o]);
            size += 4 + origins[o].size();
        }
    }
    m->tail.resize(size);
    w = m->tail.data();
    put32_at(w, uint32_t(orders));
    if (orders)
        memcpy(w, q.order().data(), orders * 4);
    w += orders * 4;
    put32_at(w, uint32_t(table.size()));
    for (const std::string* t : table) {
        put32_at(w, uint32_t(t->size()));
        memcpy(w, t->data(), t->size());
        w += t->size();
    }
    for (uint32_t r = 0; r < m->count; r++) {
        uint16_t o = q.origin_index(r);
        uint16_t v = o < remap.size() ? remap[o] : kNoOrigin;
        memcpy(w, &v, 2);
        w += 2;
    }
    return m;
}

bool QueueImage::seal()
{
    uint32_t found = 0;
    uint32_t c = crc_add(0xffffffffu, head, sizeof head);
    for (const QueuePiece& r : rows) {
        for (size_t at = 0; at < r.n; found++) {
            uint32_t n;
            if (!get32(r.p, r.n, at, n) || r.n - at < 8 || n > r.n - at - 8)
                return false;
            at += size_t(n) + 8;
        }
        c = crc_add(c, r.p, r.n);
    }
    if (found != count || tail.size() < 12)
        return false;
    c = ~crc_add(c, tail.data(), tail.size() - 4);
    memcpy(tail.data() + tail.size() - 4, &c, 4);
    return true;
}

std::shared_ptr<RowBlock> flatten(const QueueImage& m)
{
    size_t size = 0;
    std::vector<QueuePiece> all = m.segs<QueuePiece>();
    for (const QueuePiece& g : all)
        size += g.n;
    auto out = std::make_shared<RowBlock>(size);
    for (const QueuePiece& g : all) {
        memcpy(out->mem.get() + out->used, g.p, g.n);
        out->used += g.n;
    }
    return out;
}

bool decode_queue(std::shared_ptr<RowBlock> file, PlayState& st)
{
    if (!file)
        return false;
    const uint8_t* d = file->mem.get();
    size_t size = file->used;
    bool tagged = size >= 4 && !memcmp(d, fd::kQueueMagic, 4);
    bool spans = tagged || (size >= 4 && !memcmp(d, fd::kQueueMagic2, 4));
    if (size < 24 || (!spans && memcmp(d, fd::kQueueMagic1, 4)))
        return false;
    memcpy(&st.crc, d + size - 4, 4);
    if (st.crc != crc32(d, size - 4))
        return false;
    size_t end = size - 4, at = 4;
    uint32_t count, n;
    if (!get32(d, end, at, st.rev) || !get32(d, end, at, st.index) || !get32(d, end, at, count) ||
        count > (size - 24) / (spans ? 12 : 4))
        return false;
    st.rows = Rows();
    if (spans)
        st.rows.adopt(file, count);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* row = d + at;
        if (!get32(d, end, at, n) || n > end - at)
            return false;
        at += n;
        if (!spans) {
            st.rows.push(std::string_view(reinterpret_cast<const char*>(row) + 4, n), Span{});
            continue;
        }
        if (end - at < 8)
            return false;
        at += 8;
        st.rows.point(row);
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
            st.origins.emplace_back(reinterpret_cast<const char*>(d) + at, n);
            at += n;
        }
        if (end - at != size_t(count) * 2)
            return false;
        st.entry_origin.resize(count);
        for (uint32_t i = 0; i < count; i++) {
            memcpy(&st.entry_origin[i], d + at, 2);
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
    char buf[384], vol[48] = "", num[32] = "", hs[48] = "", jack[32] = "", usb[32] = "", rate[32] = "",
         save[32] = "";
    if (st.save)
        snprintf(save, sizeof save, ",\"save\":%u", st.save);
    if (st.volume >= 0 && st.gain >= 0)
        snprintf(vol, sizeof vol, ",\"volume\":%d,\"gain\":%d", st.volume, st.gain);
    else if (st.volume >= 0)
        snprintf(vol, sizeof vol, ",\"volume\":%d", st.volume);
    if (st.volume >= 0 && st.number >= 0)
        snprintf(num, sizeof num, ",\"volumeNumber\":%d", st.number);
    if (st.headset_volume >= 0)
        snprintf(hs, sizeof hs, ",\"headsetVolume\":%d,\"headsetKept\":1", st.headset_volume);
    if (st.jack_volume >= 0)
        snprintf(jack, sizeof jack, ",\"jackVolume\":%d", st.jack_volume);
    if (st.usb_volume >= 0)
        snprintf(usb, sizeof usb, ",\"usbVolume\":%d", st.usb_volume);
    if (st.rate)
        snprintf(rate, sizeof rate, ",\"rate\":%u", st.rate);
    snprintf(buf, sizeof buf,
             "{\"index\":%u,\"position\":%llu%s,\"shuffle\":%s,\"repeat\":\"%s\",\"status\":\"%s\",\"queueRev\":%u%s%s%s%s%s%s}\n",
             st.index, (unsigned long long)st.position, rate, st.shuffle ? "true" : "false", repeat_name(st.repeat),
             st.playing ? "playing" : "paused", st.rev, vol, num, hs, jack, usb, save);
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
    uint64_t hs;
    st.headset_volume = find_number(t, "headsetVolume", hs) && hs <= 255 ? int(hs) : -1;
    uint64_t jack;
    st.jack_volume = find_number(t, "jackVolume", jack) && jack <= 255 ? int(jack) : -1;
    uint64_t usb;
    st.usb_volume = find_number(t, "usbVolume", usb) && usb <= 255 ? int(usb) : -1;
    uint64_t kept;
    st.headset_kept = find_number(t, "headsetKept", kept) && kept == 1;
    st.rate = find_number(t, "rate", rate) && (rate == 1000 || (rate >= 8000 && rate <= 768000)) ? uint32_t(rate) : 0;
    uint64_t save;
    st.save = find_number(t, "save", save) ? uint32_t(std::min<uint64_t>(save, 0x7fffffff)) : 0;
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
    std::string s;
    PlayState fromq;
    if (!decode_queue(read_block(dir + "/queue.bin"), fromq) || fromq.rows.empty())
        return false;
    PlayState fs;
    uint32_t qrev = 0;
    bool have_state = read_all(dir + "/" + name, s) && decode_state(s, fs, qrev);
    uint32_t rev = fromq.rev;
    size_t count = fromq.rows.size();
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
    st.save = fs.save;
    if (qrev != rev || fs.index >= count)
        return true;
    st.index = fs.index;
    st.position = fs.position;
    st.rate = fs.rate;
    st.playing = fs.playing;
    return true;
}

bool load_volume(const std::string& dir, int& volume, int& gain, int* number, int* headset, bool* headset_kept,
                 int* jack, int* usb)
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
    if (headset)
        *headset = st.headset_volume;
    if (headset_kept)
        *headset_kept = st.headset_kept;
    if (jack)
        *jack = st.jack_volume;
    if (usb)
        *usb = st.usb_volume;
    return true;
}

std::string encode_levels(const std::vector<HeadsetLevel>& levels)
{
    std::string out;
    for (const HeadsetLevel& l : levels)
        out += l.address + " " + std::to_string(std::clamp(l.volume, 0, 255)) + "\n";
    return out;
}

std::vector<HeadsetLevel> load_levels(const std::string& dir)
{
    std::vector<HeadsetLevel> out;
    std::string s;
    if (!read_all(dir + "/bt.levels", s))
        return out;
    for (size_t at = 0, end; at < s.size() && out.size() < kHeadsetLevels; at = end + 1) {
        end = std::min(s.find('\n', at), s.size());
        std::string line = s.substr(at, end - at), a = line.substr(0, 17);
        bool ok = line.size() > 18 && line.size() < 22 && line[17] == ' ';
        for (size_t i = 0; ok && i < 17; i++)
            ok = i % 3 == 2 ? a[i] == ':' : isxdigit((unsigned char)a[i]) != 0;
        int v = 0;
        for (size_t i = 18; ok && i < line.size(); i++) {
            ok = line[i] >= '0' && line[i] <= '9';
            v = v * 10 + (line[i] - '0');
        }
        for (const HeadsetLevel& l : out)
            ok = ok && l.address != a;
        if (ok && v <= 255)
            out.push_back({a, v, false});
    }
    return out;
}

std::string encode_phone(int n, int gain)
{
    char buf[64];
    int k = snprintf(buf, sizeof buf, "{\"phoneVolume\":%d", std::clamp(n, 0, 255));
    if (gain >= 0)
        k += snprintf(buf + k, sizeof buf - size_t(k), ",\"gain\":%d", gain);
    snprintf(buf + k, sizeof buf - size_t(k), "}\n");
    return buf;
}

bool load_phone(const std::string& dir, int& n, int& gain)
{
    std::string s;
    uint64_t v = 0;
    if (!read_all(dir + "/phone.json", s) || !find_number(s, "phoneVolume", v) || v > 255)
        return false;
    n = int(v);
    gain = find_number(s, "gain", v) && (v == 0 || v == 1 || v == 3) ? int(v) : -1;
    return true;
}

namespace {

constexpr uint32_t kIdxHead = 20;
constexpr size_t kPathMax = 4096;
constexpr uint64_t kPointsMax = 1u << 17;

struct Rec {
    Mp3Index idx;
    uint32_t stamp = 0;
};

void put_n(std::string& s, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        s.push_back(char(v >> (8 * i)));
}

uint64_t get_n(const uint8_t* p, int n)
{
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

size_t dir_bytes(const Mp3Index& x)
{
    return 2 + x.key.path.size() + 8 + 8 + 4 + 8 + 1 + 4 + 4 + 4;
}

size_t rec_bytes(const Mp3Index& x)
{
    return dir_bytes(x) + x.at.size() * 8;
}

bool sane(const Mp3Index& x)
{
    if (x.key.path.empty() || x.key.path.size() > kPathMax || x.at.size() > kPointsMax)
        return false;
    if (x.at.size() != (x.frames + kMp3IndexEvery - 1) / kMp3IndexEvery)
        return false;
    for (size_t i = 1; i < x.at.size(); i++)
        if (x.at[i] <= x.at[i - 1])
            return false;
    return true;
}

bool pread_all(int fd, void* dst, size_t n, off_t off)
{
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < n) {
        ssize_t r = ::pread(fd, p + done, n - done, off + off_t(done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        done += size_t(r);
    }
    return true;
}

struct Entry {
    FileKey key;
    uint32_t stamp = 0;
    uint64_t frames = 0;
    bool whole = false;
    uint32_t n = 0, off = 0, crc = 0;
};

bool read_dir(int fd, uint64_t size, std::vector<Entry>& out)
{
    uint8_t h[kIdxHead];
    if (size < kIdxHead || size > kSeekIdxMax || !pread_all(fd, h, kIdxHead, 0) || memcmp(h, fd::kSeekIdxMagic, 4) ||
        get_n(h + 4, 4) != fd::kSeekIdxVersion)
        return false;
    uint32_t count = uint32_t(get_n(h + 8, 4)), len = uint32_t(get_n(h + 12, 4));
    if (len > size - kIdxHead)
        return false;
    std::vector<uint8_t> d(len);
    if (!pread_all(fd, d.data(), len, kIdxHead) || crc32(d.data(), len) != uint32_t(get_n(h + 16, 4)))
        return false;
    size_t at = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (len - at < 2)
            return false;
        size_t pl = size_t(get_n(&d[at], 2));
        if (pl > kPathMax || len - at < 2 + pl + 41)
            return false;
        Entry e;
        e.key.path.assign(reinterpret_cast<const char*>(&d[at + 2]), pl);
        const uint8_t* p = &d[at + 2 + pl];
        e.key.size = int64_t(get_n(p, 8));
        e.key.mtime = int64_t(get_n(p + 8, 8));
        e.stamp = uint32_t(get_n(p + 16, 4));
        e.frames = get_n(p + 20, 8);
        e.whole = p[28] != 0;
        e.n = uint32_t(get_n(p + 29, 4));
        e.off = uint32_t(get_n(p + 33, 4));
        e.crc = uint32_t(get_n(p + 37, 4));
        at += 2 + pl + 41;
        if (e.n > kPointsMax || uint64_t(e.off) + uint64_t(e.n) * 8 > size || e.off < kIdxHead + len)
            return false;
        out.push_back(std::move(e));
    }
    return true;
}

bool read_body(int fd, const Entry& e, Mp3Index& x)
{
    std::vector<uint8_t> b(size_t(e.n) * 8);
    if (!pread_all(fd, b.data(), b.size(), off_t(e.off)) || crc32(b.data(), b.size()) != e.crc)
        return false;
    x.key = e.key;
    x.frames = e.frames;
    x.whole = e.whole;
    x.at.resize(e.n);
    for (uint32_t i = 0; i < e.n; i++)
        x.at[i] = get_n(&b[size_t(i) * 8], 8);
    return sane(x);
}

int open_ro(const std::string& path, uint64_t& size)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return -1;
    }
    size = uint64_t(st.st_size);
    return fd;
}

bool read_idx(const std::string& path, std::vector<Rec>& out)
{
    uint64_t size = 0;
    int fd = open_ro(path, size);
    if (fd < 0)
        return false;
    std::vector<Entry> dir;
    bool ok = read_dir(fd, size, dir);
    for (size_t i = 0; ok && i < dir.size(); i++) {
        Rec r;
        if (read_body(fd, dir[i], r.idx)) {
            r.stamp = dir[i].stamp;
            out.push_back(std::move(r));
        }
    }
    ::close(fd);
    return ok;
}

std::string encode_idx(const std::vector<Rec>& recs)
{
    std::string dir, body;
    size_t dlen = 0;
    for (const Rec& r : recs)
        dlen += dir_bytes(r.idx);
    for (const Rec& r : recs) {
        const Mp3Index& x = r.idx;
        std::string b;
        for (uint64_t v : x.at)
            put_n(b, v, 8);
        put_n(dir, x.key.path.size(), 2);
        dir += x.key.path;
        put_n(dir, uint64_t(x.key.size), 8);
        put_n(dir, uint64_t(x.key.mtime), 8);
        put_n(dir, r.stamp, 4);
        put_n(dir, x.frames, 8);
        put_n(dir, x.whole ? 1 : 0, 1);
        put_n(dir, x.at.size(), 4);
        put_n(dir, kIdxHead + dlen + body.size(), 4);
        put_n(dir, crc32(b.data(), b.size()), 4);
        body += b;
    }
    std::string out(fd::kSeekIdxMagic, 4);
    put_n(out, fd::kSeekIdxVersion, 4);
    put_n(out, recs.size(), 4);
    put_n(out, dir.size(), 4);
    put_n(out, crc32(dir.data(), dir.size()), 4);
    return out + dir + body;
}

}

bool file_key(const std::string& path, FileKey& key)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    key.path = path;
    key.size = int64_t(st.st_size);
    key.mtime = int64_t(st.st_mtim.tv_sec);
    return true;
}

bool seekidx_get(const std::string& path, const FileKey& key, Mp3Index& out)
{
    uint64_t size = 0;
    int fd = open_ro(path, size);
    if (fd < 0)
        return false;
    std::vector<Entry> dir;
    bool ok = read_dir(fd, size, dir);
    bool found = false;
    for (size_t i = 0; ok && i < dir.size() && !found; i++)
        if (dir[i].key == key)
            found = read_body(fd, dir[i], out);
    ::close(fd);
    return found;
}

bool seekidx_list(const std::string& path, std::vector<Mp3Index>& out)
{
    std::vector<Rec> recs;
    if (!read_idx(path, recs))
        return false;
    for (Rec& r : recs)
        out.push_back(std::move(r.idx));
    return true;
}

bool seekidx_put(const std::string& path, const std::vector<Mp3Index>& add, const std::vector<FileKey>& used,
                 uint64_t cap, mode_t mode)
{
    if (add.empty() && used.empty())
        return true;
    std::vector<Rec> recs;
    read_idx(path, recs);
    uint32_t stamp = 0;
    for (const Rec& r : recs)
        stamp = std::max(stamp, r.stamp);
    bool changed = false;
    for (const FileKey& k : used)
        for (Rec& r : recs)
            if (r.idx.key == k) {
                r.stamp = ++stamp;
                changed = true;
            }
    for (const Mp3Index& x : add) {
        if (!sane(x))
            continue;
        auto it = std::find_if(recs.begin(), recs.end(), [&](const Rec& r) { return r.idx.key.path == x.key.path; });
        if (it != recs.end() && !x.rebuilt && it->idx.key == x.key && it->idx.frames >= x.frames &&
            (x.at.empty() || (!it->idx.at.empty() && it->idx.at[0] == x.at[0]))) {
            it->stamp = ++stamp;
            changed = true;
            continue;
        }
        if (it != recs.end())
            recs.erase(it);
        recs.push_back(Rec{x, ++stamp});
        changed = true;
    }
    if (!changed)
        return true;
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) { return a.stamp > b.stamp; });
    uint64_t total = kIdxHead;
    size_t keep = 0;
    while (keep < recs.size() && total + rec_bytes(recs[keep].idx) <= cap)
        total += rec_bytes(recs[keep++].idx);
    recs.resize(keep);
    return write_atomic(path, encode_idx(recs), mode);
}

}
