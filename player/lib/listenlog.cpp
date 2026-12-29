#include "listenlog.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/logevent.h"
#include "persist.h"
#include "util.h"

namespace fd {

namespace {

constexpr size_t kTail = 128u << 10, kPiece = 4096, kSongsKept = 2048;
constexpr size_t kTextCut = 512, kArtistsMax = 16, kBodyMax = kListenUnitsMax * kListenUnit - kListenUnit;
constexpr uint64_t kRoomLeft = 1u << 20;
constexpr size_t kIdBytes = 8 + 8 + 8 + 4 + 4;
constexpr mode_t kDirMode = 0700, kFileMode = 0600;
constexpr uint8_t kCounted = 1, kTimed = 2, kZone = 4;
constexpr int32_t kQuarter = 900;

using Bytes = std::vector<uint8_t>;

template <class T> void le(Bytes& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

template <class T> T get(const uint8_t* p)
{
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

void seal_one(Bytes& b) { le(b, (uint16_t)crc32(b.data() + b.size() - 14, 14)); }

bool one_ok(const uint8_t* p) { return get<uint16_t>(p + 14) == (uint16_t)crc32(p, 14); }

std::string_view cut(std::string_view s)
{
    if (s.size() <= kTextCut)
        return s;
    size_t n = kTextCut;
    while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80)
        n--;
    return s.substr(0, n);
}

void field(Bytes& b, ListenTag t, const void* p, size_t n)
{
    if (!n || b.size() + 3 + n > kBodyMax)
        return;
    le(b, (uint8_t)t);
    le(b, (uint16_t)n);
    b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n);
}

void text(Bytes& b, ListenTag t, std::string_view s)
{
    s = cut(s);
    field(b, t, s.data(), s.size());
}

template <class T> void number(Bytes& b, ListenTag t, T v)
{
    if (v)
        field(b, t, &v, sizeof v);
}

Bytes song_body(const PlaySong& s)
{
    Bytes b;
    text(b, ListenTag::Title, s.title);
    text(b, ListenTag::Artist, s.artist);
    if (s.artists.size() != 1 || s.artists[0] != s.artist)
        for (size_t i = 0; i < s.artists.size() && i < kArtistsMax; i++)
            text(b, ListenTag::OneArtist, s.artists[i]);
    text(b, ListenTag::Album, s.album);
    text(b, ListenTag::AlbumArtist, s.album_artist);
    text(b, ListenTag::Genre, s.genre);
    number(b, ListenTag::Year, s.year);
    number(b, ListenTag::TrackNo, s.track_no);
    number(b, ListenTag::Length, s.dur_ms);
    text(b, ListenTag::Service, s.service);
    number(b, ListenTag::Disc, s.disc_no);
    return b;
}

Bytes player_body(const std::string& name)
{
    Bytes b;
    text(b, ListenTag::Board, board::kName);
    text(b, ListenTag::Name, name);
    return b;
}

uint64_t body_key(uint64_t value, const Bytes& body)
{
    return hash64(std::string_view((const char*)body.data(), body.size()), value ^ 0x6c697374656e31ull);
}

void many(Bytes& out, ListenKind kind, uint64_t value, Bytes body)
{
    body.resize((body.size() + kListenUnit - 1) / kListenUnit * kListenUnit);
    Bytes h;
    le(h, (uint8_t)kind);
    le(h, (uint8_t)0);
    le(h, (uint16_t)(1 + body.size() / kListenUnit));
    le(h, value);
    uint32_t crc = crc32(body.data(), body.size(), crc32(h.data(), h.size()));
    out.insert(out.end(), h.begin(), h.end());
    le(out, crc);
    out.insert(out.end(), body.begin(), body.end());
}

void zone_bytes(Bytes& b, uint8_t flags, bool has, int32_t zone_s)
{
    has = has && zone_s % kQuarter == 0 && zone_s / kQuarter >= -128 && zone_s / kQuarter <= 127;
    le(b, (uint8_t)(flags | (has ? kZone : 0)));
    le(b, (int8_t)(has ? zone_s / kQuarter : 0));
}

void gone(Bytes& b, uint64_t id)
{
    b.insert(b.end(), {(uint8_t)ListenKind::Gone, 0, 0, 0});
    le(b, id);
    le(b, (uint16_t)0);
    seal_one(b);
}

void moment(Bytes& b, ListenKind kind, bool has_zone, int32_t zone_s, uint32_t v, uint32_t unit)
{
    b.insert(b.end(), {(uint8_t)kind, 0});
    zone_bytes(b, 0, has_zone, zone_s);
    le(b, v);
    le(b, unit);
    le(b, (uint16_t)0);
    seal_one(b);
}

uint32_t clamp_u32(int64_t v) { return (uint32_t)std::clamp<int64_t>(v, 0, UINT32_MAX); }

bool hex_id(std::string_view s, uint64_t& id)
{
    if (s.size() != 16)
        return false;
    id = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0)
            return false;
        id = id << 4 | (uint64_t)d;
    }
    return true;
}

std::string old_name(uint64_t id)
{
    char s[32];
    snprintf(s, sizeof s, "%s%016llx.bin", kListenOld, (unsigned long long)id);
    return s;
}

ssize_t read_at(int fd, void* p, size_t n, off_t at)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (char*)p + got, n - got, at + (off_t)got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return -1;
        if (!r)
            break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

std::vector<uint64_t> gone_in(int fd)
{
    std::vector<uint64_t> ids;
    listen_scan(fd, kListenHead / kListenUnit, UINT32_MAX, [&](const ListenRec& r) {
        if (r.kind != ListenKind::Gone)
            return false;
        ids.push_back(listen_u64(r, 4));
        return true;
    });
    return ids;
}

struct File {
    int fd = -1;
    explicit File(const std::string& path, int flags = O_RDONLY) : fd(::open(path.c_str(), flags | O_CLOEXEC)) {}
    ~File()
    {
        if (fd >= 0)
            ::close(fd);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

int64_t size_of(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? (int64_t)st.st_size : -1;
}

}

bool listen_head(const uint8_t* p, size_t n, ListenHead& out)
{
    if (n < kListenHead || memcmp(p, kListenMagic, 8) != 0 || get<uint32_t>(p + 28) != crc32(p, 28))
        return false;
    out.id = get<uint64_t>(p + 8);
    out.made = get<uint32_t>(p + 16);
    out.reader = get<uint16_t>(p + 20);
    return out.id != 0;
}

bool listen_play(const ListenRec& r, ListenPlay& out)
{
    if (r.kind != ListenKind::Play)
        return false;
    out.from = (PlayFrom)(r.p[1] & 15);
    out.out = (PlayOut)(r.p[1] >> 4);
    out.counted = r.p[2] & kCounted;
    out.timed = r.p[2] & kTimed;
    out.has_zone = r.p[2] & kZone;
    out.zone_q = (int8_t)r.p[3];
    out.start = get<uint32_t>(r.p + 4);
    out.song = get<uint32_t>(r.p + 8);
    out.heard_s = get<uint16_t>(r.p + 12);
    return true;
}

uint32_t listen_u32(const ListenRec& r, size_t at) { return at + 4 <= r.n ? get<uint32_t>(r.p + at) : 0; }
uint64_t listen_u64(const ListenRec& r, size_t at) { return at + 8 <= r.n ? get<uint64_t>(r.p + at) : 0; }

void listen_fields(const ListenRec& r, const std::function<void(ListenTag, std::string_view)>& fn)
{
    for (size_t at = kListenUnit; at + 3 <= r.n && r.p[at];) {
        size_t n = get<uint16_t>(r.p + at + 1);
        if (r.n - at - 3 < n)
            return;
        fn((ListenTag)r.p[at], std::string_view((const char*)r.p + at + 3, n));
        at += 3 + n;
    }
}

bool listen_scan(int fd, uint32_t from, uint32_t to, const std::function<bool(const ListenRec&)>& fn)
{
    Bytes buf(2 * kPiece);
    size_t have = 0, at = 0;
    uint32_t unit = from;
    bool end = false;
    auto fill = [&](size_t want) {
        while (!end && have - at < want) {
            if (at) {
                memmove(buf.data(), buf.data() + at, have - at);
                have -= at;
                at = 0;
            }
            size_t room = std::min(kPiece, buf.size() - have);
            ssize_t r = read_at(fd, buf.data() + have, room, (off_t)unit * (off_t)kListenUnit + (off_t)have);
            if (r < 0)
                return false;
            end = (size_t)r < room;
            have += (size_t)r;
        }
        return true;
    };
    while (unit < to) {
        if (!fill(kListenUnit))
            return false;
        if (have - at < kListenUnit)
            return true;
        const uint8_t* p = buf.data() + at;
        size_t units = 0;
        if (p[0] >= 1 && p[0] < 64) {
            units = one_ok(p) ? 1 : 0;
        } else if (p[0] >= 64) {
            size_t n = get<uint16_t>(p + 2);
            if (n >= 1 && n <= kListenUnitsMax && n <= to - unit) {
                if (!fill(n * kListenUnit))
                    return false;
                p = buf.data() + at;
                if (have - at >= n * kListenUnit &&
                    get<uint32_t>(p + 12) == crc32(p + kListenUnit, (n - 1) * kListenUnit, crc32(p, 12)))
                    units = n;
            }
        }
        if (units && !fn({(ListenKind)p[0], unit, p, units * kListenUnit}))
            return true;
        units = std::max<size_t>(units, 1);
        at += units * kListenUnit;
        unit += (uint32_t)units;
    }
    return true;
}

struct ListenLog::Store {
    std::string dir;
    std::function<uint64_t()> unit;
    std::shared_ptr<std::atomic<uint32_t>> rev;
    std::shared_ptr<std::atomic<bool>> any;
    bool ready = false, newer = false, said_room = false, said_fail = false, timed = false, untimed = false,
         step_zone = false;
    int64_t size = 0, step = 0;
    uint64_t id = 0, player = 0;
    uint32_t run_from = 0, untimed_from = 0;
    std::vector<uint64_t> keys;
    std::vector<uint32_t> units;
    size_t next = 0;

    std::string own() const { return dir + "/" + kListenOwn; }

    void fail(const char* what)
    {
        if (!said_fail)
            log_event("funeos: statistics: %s: %s\n", what, strerror(errno));
        said_fail = true;
    }

    bool read_id(uint64_t& file, uint64_t& under, uint32_t& served) const
    {
        Bytes b;
        if (!read_file(dir + "/" + kListenId, b, kIdBytes) || b.size() != kIdBytes ||
            memcmp(b.data(), kListenIdMagic, 8) != 0 ||
            get<uint32_t>(b.data() + kIdBytes - 4) != crc32(b.data(), kIdBytes - 4))
            return false;
        under = get<uint64_t>(b.data() + 8);
        file = get<uint64_t>(b.data() + 16);
        served = get<uint32_t>(b.data() + 24);
        return file != 0;
    }

    bool write_id(uint64_t file)
    {
        Bytes b(kListenIdMagic, kListenIdMagic + 8);
        le(b, unit ? unit() : (uint64_t)0);
        le(b, file);
        le(b, (uint32_t)0);
        le(b, crc32(b.data(), b.size()));
        return write_atomic(dir + "/" + kListenId, b.data(), b.size(), "", kFileMode);
    }

    bool head(ListenHead& h, bool& there, bool* read = nullptr) const
    {
        File f(own());
        there = f.fd >= 0;
        uint8_t b[kListenHead];
        ssize_t n = f.fd >= 0 ? read_at(f.fd, b, sizeof b, 0) : errno == ENOENT ? 0 : -1;
        if (read)
            *read = n >= 0;
        return n == (ssize_t)sizeof b && listen_head(b, sizeof b, h);
    }

    bool aside(uint64_t as)
    {
        std::string to = dir + "/" + old_name(as);
        bool ok = size_of(to) > size_of(own()) ? unlink(own().c_str()) == 0 : rename(own().c_str(), to.c_str()) == 0;
        if (!ok || !fsync_dir(dir)) {
            fail("file not moved aside");
            return false;
        }
        log_event("funeos: statistics: a new file starts, the one before is kept as %s\n", base_of(to).c_str());
        return true;
    }

    std::vector<uint64_t> old_ids() const
    {
        std::vector<uint64_t> ids;
        DIR* d = opendir(dir.c_str());
        if (!d)
            return ids;
        size_t pre = strlen(kListenOld);
        while (const dirent* e = readdir(d)) {
            std::string_view n = e->d_name;
            uint64_t v;
            if (n.size() == pre + 20 && n.substr(0, pre) == kListenOld && n.substr(pre + 16) == ".bin" &&
                hex_id(n.substr(pre, 16), v))
                ids.push_back(v);
        }
        closedir(d);
        return ids;
    }

    void drop_gone()
    {
        std::vector<uint64_t> old = old_ids();
        if (old.empty())
            return;
        std::vector<uint64_t> names;
        {
            File f(own());
            if (f.fd < 0)
                return;
            names = gone_in(f.fd);
        }
        bool any_gone = false;
        for (uint64_t v : old)
            if (std::find(names.begin(), names.end(), v) != names.end())
                any_gone = unlink((dir + "/" + old_name(v)).c_str()) == 0 || any_gone;
        if (any_gone)
            fsync_dir(dir);
    }

    bool fresh(const std::vector<uint64_t>& names, const std::string& name, int64_t local_s, bool clearing)
    {
        if (!clearing && !room(kPiece))
            return false;
        uint64_t nid = 0;
        if (!urandom_read(&nid, sizeof nid)) {
            fail("no random bytes");
            return false;
        }
        nid += !nid;
        Bytes b(kListenMagic, kListenMagic + 8);
        le(b, nid);
        le(b, clamp_u32(local_s));
        le(b, kListenReader);
        b.resize(28);
        le(b, crc32(b.data(), b.size()));
        for (uint64_t v : names)
            gone(b, v);
        Bytes body = player_body(name);
        uint64_t key = body_key(0, body);
        many(b, ListenKind::Player, 0, std::move(body));
        bool landed = false;
        if (!clearing && !write_id(nid)) {
            fail("id not written");
            return false;
        }
        if (!write_atomic(own(), b.data(), b.size(), "", kFileMode, WriteForm::Replace, &landed) && !landed) {
            fail("file not written");
            return false;
        }
        if (clearing && !write_id(nid))
            fail("id not written");
        id = nid;
        size = (int64_t)b.size();
        player = key;
        keys.clear();
        units.clear();
        next = 0;
        begin_run();
        return true;
    }

    void begin_run()
    {
        run_from = untimed_from = (uint32_t)(size / (int64_t)kListenUnit);
        timed = untimed = step_zone = false;
        step = 0;
    }

    void keep(uint64_t key, uint32_t at)
    {
        if (keys.size() < kSongsKept) {
            if (keys.empty()) {
                keys.reserve(kSongsKept);
                units.reserve(kSongsKept);
            }
            keys.push_back(key);
            units.push_back(at);
            return;
        }
        keys[next] = key;
        units[next] = at;
        next = (next + 1) % kSongsKept;
    }

    bool go_on(bool first)
    {
        File f(own(), O_RDWR);
        struct stat st;
        if (f.fd < 0 || fstat(f.fd, &st) != 0) {
            fail("file not opened");
            return false;
        }
        size = (int64_t)st.st_size / (int64_t)kListenUnit * (int64_t)kListenUnit;
        if (size != (int64_t)st.st_size && (ftruncate(f.fd, (off_t)size) != 0 || fdatasync(f.fd) != 0)) {
            fail("torn end not cut");
            return false;
        }
        keys.clear();
        units.clear();
        next = 0;
        player = 0;
        uint32_t end = (uint32_t)(size / (int64_t)kListenUnit), head_units = kListenHead / kListenUnit;
        uint32_t tail = kTail / kListenUnit, from = end > head_units + tail ? end - tail : head_units;
        listen_scan(f.fd, from, end, [&](const ListenRec& r) {
            bool song = r.kind == ListenKind::Song;
            if (!song && r.kind != ListenKind::Player)
                return true;
            size_t n = kListenUnit;
            listen_fields(r, [&](ListenTag, std::string_view s) { n = (size_t)((const uint8_t*)s.data() - r.p) + s.size(); });
            uint64_t v = listen_u64(r, 4);
            uint64_t key = body_key(v, Bytes(r.p + kListenUnit, r.p + n));
            song ? keep(key, r.unit) : (void)(player = key);
            return true;
        });
        if (first)
            begin_run();
        return true;
    }

    bool open(const std::string& name, int64_t local_s)
    {
        bool first = !run_from;
        if (!mkdirs(dir, kDirMode)) {
            fail("no folder");
            return false;
        }
        uint64_t file = 0, under = 0, mine = unit ? unit() : 0;
        uint32_t served = 0;
        bool have_id = read_id(file, under, served), there = false, read = false;
        ListenHead h;
        bool whole = head(h, there, &read);
        if (!read) {
            fail("file not read");
            return false;
        }
        if (whole && h.reader > kListenReader) {
            newer = true;
            log_event("funeos: statistics: the file is of a newer version, nothing is written\n");
            return false;
        }
        bool same_unit = !under || !mine || under == mine;
        if (whole && have_id && h.id != file) {
            File f(own());
            std::vector<uint64_t> names = f.fd >= 0 ? gone_in(f.fd) : std::vector<uint64_t>();
            if (std::find(names.begin(), names.end(), file) != names.end()) {
                if (!write_id(h.id)) {
                    fail("id not written");
                    return false;
                }
                file = h.id;
                served = 0;
                same_unit = true;
            }
        }
        if (there) {
            bool on = whole && have_id && h.id == file && same_unit &&
                      size_of(own()) >= (int64_t)served * (int64_t)kListenUnit;
            if (!on && !whole && !have_id && !urandom_read(&file, sizeof file)) {
                fail("no random bytes");
                return false;
            }
            if (!on && !aside(whole ? h.id : file))
                return false;
            there = on;
        }
        if (there) {
            id = h.id;
            ready = go_on(first);
        } else {
            ready = fresh({}, name, local_s, false);
        }
        if (ready)
            drop_gone();
        return ready;
    }

    bool ensure(const std::string& name, int64_t local_s)
    {
        if (newer)
            return false;
        if (ready && size_of(own()) == size)
            return true;
        ready = false;
        return open(name, local_s);
    }

    bool room(size_t need)
    {
        uint64_t left = 0;
        if (!fs_free(dir, left) || left >= need + kRoomLeft) {
            said_room = false;
            return true;
        }
        if (!said_room)
            log_event("funeos: statistics: %llu kB left on the data storage, plays are not kept\n",
                      (unsigned long long)(left / 1024));
        said_room = true;
        return false;
    }

    bool append(const Bytes& b)
    {
        if (!room(b.size()))
            return false;
        File f(own(), O_WRONLY);
        size_t put_n = 0;
        bool ok = f.fd >= 0;
        while (ok && put_n < b.size()) {
            ssize_t r = pwrite_at(f.fd, b.data() + put_n, b.size() - put_n, (off_t)size + (off_t)put_n);
            if (r < 0 && errno == EINTR)
                continue;
            ok = r > 0;
            put_n += ok ? (size_t)r : 0;
        }
        ok = ok && fdatasync(f.fd) == 0;
        if (!ok) {
            fail("play not written");
            if (f.fd >= 0 && ftruncate(f.fd, (off_t)size) != 0)
                ready = false;
            return false;
        }
        said_fail = false;
        size += (int64_t)b.size();
        any->store(true);
        rev->fetch_add(1);
        return true;
    }

    uint32_t at(const Bytes& b) const { return (uint32_t)((size + (int64_t)b.size()) / (int64_t)kListenUnit); }

    void play(const PlayHeard& h, const ListenWhen& w, const std::string& name)
    {
        if (!ensure(name, w.timed ? w.local_s : 0))
            return;
        Bytes b, body = player_body(name);
        uint64_t who = body_key(0, body);
        if (who != player)
            many(b, ListenKind::Player, 0, std::move(body));
        body = song_body(h.song);
        uint64_t key = body_key(h.song.id, body);
        auto it = std::find(keys.begin(), keys.end(), key);
        bool known = it != keys.end();
        uint32_t song = known ? units[(size_t)(it - keys.begin())] : at(b);
        if (!known)
            many(b, ListenKind::Song, h.song.id, std::move(body));
        le(b, (uint8_t)ListenKind::Play);
        le(b, (uint8_t)((uint8_t)h.song.from | (uint8_t)w.out << 4));
        zone_bytes(b, (uint8_t)((h.counted ? kCounted : 0) | (w.timed ? kTimed : 0)), w.timed && w.has_zone, w.zone_s);
        le(b, clamp_u32(w.timed ? w.local_s : w.boot_s));
        le(b, song);
        le(b, (uint16_t)std::min<uint32_t>((h.ms + 500) / 1000, UINT16_MAX));
        seal_one(b);
        if (!append(b))
            return;
        player = who;
        if (!known)
            keep(key, song);
        (w.timed ? timed : untimed) = true;
    }

    void clock(int64_t boot_local_s, bool has_zone, int32_t zone_s, int64_t step_s, bool rezone)
    {
        if (timed) {
            step += step_s;
            step_zone = step_zone || rezone;
        }
        if (!ready || newer || (!untimed && !step) || size_of(own()) != size)
            return;
        Bytes b;
        if (step)
            moment(b, ListenKind::Step, step_zone && has_zone, zone_s,
                   (uint32_t)(int32_t)std::clamp<int64_t>(step, INT32_MIN, INT32_MAX), run_from);
        if (untimed)
            moment(b, ListenKind::Clock, has_zone, zone_s, clamp_u32(boot_local_s), untimed_from);
        if (!append(b))
            return;
        step = 0;
        step_zone = false;
        if (untimed) {
            untimed_from = at({});
            untimed = false;
            timed = true;
        }
    }

    void clear(const std::string& name)
    {
        std::vector<uint64_t> names = old_ids();
        ListenHead h;
        bool there = false;
        if (head(h, there))
            names.push_back(h.id);
        auto add = [&](const std::string& path) {
            File f(path);
            if (f.fd < 0)
                return;
            for (uint64_t v : gone_in(f.fd))
                names.push_back(v);
        };
        for (uint64_t v : old_ids())
            add(dir + "/" + old_name(v));
        if (there)
            add(own());
        uint64_t file = 0, under = 0;
        uint32_t served = 0;
        if (read_id(file, under, served))
            names.push_back(file);
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        if (!mkdirs(dir, kDirMode) || !fresh(names, name, 0, true)) {
            log_event("funeos: statistics not cleared\n");
            return;
        }
        ready = true;
        newer = false;
        drop_gone();
        any->store(false);
        rev->fetch_add(1);
        log_event("funeos: statistics cleared\n");
    }

    void look()
    {
        bool found = !old_ids().empty();
        File f(own());
        if (!found && f.fd >= 0)
            listen_scan(f.fd, kListenHead / kListenUnit, UINT32_MAX, [&](const ListenRec& r) {
                found = r.kind != ListenKind::Gone && r.kind != ListenKind::Player;
                return !found;
            });
        any->store(found);
        rev->fetch_add(1);
    }
};

ListenLog::ListenLog()
    : store_(std::make_shared<Store>()), rev_(std::make_shared<std::atomic<uint32_t>>(0)),
      any_(std::make_shared<std::atomic<bool>>(false))
{
    store_->rev = rev_;
    store_->any = any_;
}

ListenLog::~ListenLog() {}

void ListenLog::attach(Persist* p, const std::string& data_dir, std::function<uint64_t()> unit)
{
    persist_ = p;
    dir_ = data_dir + "/" + kListenDir;
    store_->dir = dir_;
    store_->unit = std::move(unit);
    post([](Store& s) { s.look(); });
}

void ListenLog::post(std::function<void(Store&)> fn)
{
    if (persist_)
        persist_->call([st = store_, fn = std::move(fn)] { fn(*st); });
}

void ListenLog::put(const PlayHeard& h, const ListenWhen& w)
{
    post([h, w, name = name_](Store& s) { s.play(h, w, name); });
}

void ListenLog::clock_set(int64_t boot_local_s, bool has_zone, int32_t zone_s, int64_t step_s, bool rezone)
{
    post([=](Store& s) { s.clock(boot_local_s, has_zone, zone_s, step_s, rezone); });
}

void ListenLog::clear()
{
    post([name = name_](Store& s) { s.clear(name); });
}

}
