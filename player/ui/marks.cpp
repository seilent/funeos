#include "marks.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <map>
#include <set>
#include <strings.h>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../lib/cards.h"
#include "../lib/chglog.h"
#include "../lib/fileframe.h"
#include "../lib/persist.h"
#include "../lib/taken.h"
#include "../lib/util.h"
#include "../read/caps.h"
#include "lyroff.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr size_t kOffCap = 4096;
constexpr const char* kThroughFile = "through.txt";
constexpr const char* kHistFile = "history.bin";
constexpr const char* kOrderFile = "order.bin";
constexpr const char* kPlaysFile = "plays.bin";
constexpr uint8_t kPlayed = 3;
constexpr int kInCard = Marks::kInCard, kInUnit = Marks::kInUnit, kInBoth = kInCard | kInUnit;
constexpr size_t kOrderRow = 13, kUnitHistRow = 12;
constexpr size_t kHistCap = (size_t)(tok::history_tableCap >> 16), kPlaysCap = 1000;
constexpr size_t kBooksHead = 21, kBookRec = 71, kBooksMax = kBooksHead + kBooksCap * kBookRec + 4;
constexpr size_t kReadsHead = 16, kReadRec = 53, kReadsMax = kReadsHead + kBooksCap * kReadRec + 4;
constexpr uint32_t kSaveMax = 0x7fffffff;
constexpr size_t kOrderMax = 1u << 20;
constexpr size_t kTextPlace = 25;

uint64_t order_key(uint8_t kind, uint64_t key) { return key + (kind + 1ull) * 0x9e3779b97f4a7c15ull; }

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

template <class T> void put_le(std::vector<uint8_t>& out, T v)
{
    for (size_t i = 0; i < sizeof v; i++)
        out.push_back((uint8_t)((uint64_t)v >> (8 * i)));
}

template <class T> std::string le_text(T v)
{
    std::vector<uint8_t> b;
    put_le(b, v);
    return std::string(b.begin(), b.end());
}

template <class T> void take(const uint8_t*& p, T& v)
{
    memcpy(&v, p, sizeof v);
    p += sizeof v;
}

template <class T> T from_le(const std::string& s, size_t at)
{
    uint64_t v = 0;
    for (size_t i = 0; i < sizeof(T); i++)
        v |= (uint64_t)(uint8_t)s[at + i] << (8 * i);
    return (T)v;
}

std::string text_value(const TextSpot& t)
{
    std::vector<uint8_t> v;
    put_le(v, t.key == t.path ? (uint64_t)0 : t.key);
    put_le(v, t.spine);
    put_le(v, t.src);
    put_le(v, t.flags);
    put_le(v, t.read);
    return std::string(v.begin(), v.end());
}

bool no_file(const BookSpot& b, const std::string& value) { return b.path && value.size() == kBookHead + 2; }

std::unordered_map<uint64_t, std::string> text_names(ChgLog& log, uint64_t card, const std::string& root)
{
    std::unordered_map<uint64_t, std::string> out;
    log.scan(card, LogKind::File, [&](const LogRec& r) {
        LogEntry e;
        if (r.tomb || !r.here || !log_parse(r.entry, e) || (e.item.flags & kLogGone))
            return true;
        const std::string& n = e.item.name;
        if (n.size() > 5 && strcasecmp(n.c_str() + n.size() - 5, ".epub") == 0)
            out[hash64(root + "/" + n)] = n;
        return true;
    });
    return out;
}

enum class BooksAt : uint8_t { Ok, Bad, Newer, Absent, Unread };

template <class T> void settle_spots(std::vector<T>& books)
{
    std::sort(books.begin(), books.end(), [](const T& a, const T& b) {
        return a.key != b.key ? a.key < b.key : a.seq > b.seq;
    });
    books.erase(std::unique(books.begin(), books.end(),
                            [](const T& a, const T& b) { return a.key == b.key; }),
                books.end());
}

template <class T> T* find_in(std::vector<T>& books, uint64_t key)
{
    auto it = std::lower_bound(books.begin(), books.end(), key,
                               [](const T& b, uint64_t k) { return b.key < k; });
    return it != books.end() && it->key == key ? &*it : nullptr;
}

std::vector<Pin> once(const std::vector<Pin>& pins)
{
    std::vector<Pin> kept;
    for (const Pin& p : pins)
        if (std::find(kept.begin(), kept.end(), p) == kept.end())
            kept.push_back(p);
    return kept;
}

BooksAt read_spots(const std::string& path, const char (&magic)[8], uint32_t now, size_t least, size_t most,
                   std::vector<uint8_t>& in, int& err)
{
    uint8_t head[12];
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        err = errno;
        return err == ENOENT ? BooksAt::Absent : BooksAt::Unread;
    }
    struct stat st;
    ssize_t got = fstat(fd, &st) == 0 ? ::read(fd, head, sizeof head) : -1;
    err = got < 0 ? errno : 0;
    ::close(fd);
    if (got < 0)
        return BooksAt::Unread;
    uint32_t version, crc;
    if ((size_t)got != sizeof head || memcmp(head, magic, 8) != 0)
        return BooksAt::Bad;
    memcpy(&version, head + 8, 4);
    if (version > now && version <= 0xff)
        return BooksAt::Newer;
    if (st.st_size > (off_t)most)
        return BooksAt::Bad;
    errno = 0;
    if (!read_file(path, in, most)) {
        err = errno ? errno : EIO;
        return BooksAt::Unread;
    }
    if (in.size() < least || memcmp(in.data(), magic, 8) != 0)
        return BooksAt::Bad;
    memcpy(&crc, in.data() + in.size() - 4, 4);
    return version == now && crc == crc32(in.data(), in.size() - 4) ? BooksAt::Ok : BooksAt::Bad;
}

BooksAt read_books(const std::string& path, std::vector<BookSpot>& out, uint32_t& save, uint8_t& repeat, int& err)
{
    out.clear();
    std::vector<uint8_t> in;
    BooksAt at = read_spots(path, kBooksMagic, kBooksVersion, kBooksHead + 4, kBooksMax, in, err);
    if (at != BooksAt::Ok)
        return at;
    uint32_t n;
    memcpy(&n, in.data() + 12, 4);
    if (n > kBooksCap || in.size() != kBooksHead + (size_t)n * kBookRec + 4)
        return BooksAt::Bad;
    memcpy(&save, in.data() + 16, 4);
    save = std::min(save, kSaveMax);
    repeat = in[20];
    const uint8_t* p = in.data() + kBooksHead;
    out.resize(n);
    for (BookSpot& b : out) {
        take(p, b.key);
        take(p, b.name);
        take(p, b.path);
        take(p, b.size);
        take(p, b.mtime);
        take(p, b.base);
        take(p, b.file_ms);
        take(p, b.book_ms);
        take(p, b.speed);
        take(p, b.flags);
        take(p, b.paused);
        take(p, b.seq);
        b.seq = std::min(b.seq, kSaveMax);
    }
    settle_spots(out);
    return BooksAt::Ok;
}

BooksAt read_reads(const std::string& path, std::vector<TextSpot>& out, int& err)
{
    out.clear();
    std::vector<uint8_t> in;
    BooksAt at = read_spots(path, kReadsMagic, kReadsVersion, kReadsHead + 4, kReadsMax, in, err);
    if (at != BooksAt::Ok)
        return at;
    uint32_t n;
    memcpy(&n, in.data() + 12, 4);
    if (n > kBooksCap || in.size() != kReadsHead + (size_t)n * kReadRec + 4)
        return BooksAt::Bad;
    const uint8_t* p = in.data() + kReadsHead;
    out.resize(n);
    for (TextSpot& t : out) {
        take(p, t.key);
        take(p, t.path);
        take(p, t.size);
        take(p, t.mtime);
        take(p, t.spine);
        take(p, t.src);
        take(p, t.flags);
        take(p, t.read);
        take(p, t.seq);
        t.seq = std::min(t.seq, kSaveMax);
    }
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](const TextSpot& t) { return t.spine >= kSpineMax || t.src > kXhtmlMax; }),
              out.end());
    settle_spots(out);
    return BooksAt::Ok;
}

uint64_t card_stamp(const std::string& dir)
{
    std::vector<uint8_t> in;
    CardId c;
    if (!read_file(dir + "/" + kCardIdFile, in, 4096) || !card_parse(std::string(in.begin(), in.end()), c))
        return 0;
    return c.used;
}

bool keep_aside(Persist& p, const std::string& dir, const char* file, std::string& name, int& err)
{
    std::string from = dir + "/" + file, stamp = std::string(file) + "." + std::to_string(card_stamp(dir));
    for (int n = 1; n < 100; n++) {
        name = stamp + (n > 1 ? "-" + std::to_string(n) : "");
        if (p.rename_at(AT_FDCWD, from.c_str(), (dir + "/" + name).c_str(), true) == 0) {
            fsync_dir(dir);
            return true;
        }
        err = errno;
        if (err != EEXIST)
            return false;
    }
    return false;
}

constexpr const char* kMarksDir = "marks";
constexpr const char* kMarksSeen = "chglog.marks";
constexpr char kMarksSeenMagic[6] = {'F', 'D', 'C', 'L', 'M', '1'};
constexpr size_t kMarkKinds = 3, kMarksSeenBytes = 6 + kMarkKinds * 5 + 4;
const char* const kMarkFiles[kMarkKinds] = {"pins.bin", "lyroff.bin", kBooksFile};
constexpr size_t kMarkCaps[kMarkKinds] = {1u << 20, 16 + kOffCap * 12, kBooksMax};

struct MarksSeen {
    bool has[kMarkKinds] = {};
    uint32_t crc[kMarkKinds] = {};
};

bool parse_pins(const std::vector<uint8_t>& in, std::vector<Pin>& out)
{
    uint32_t n;
    const uint8_t* body;
    out.clear();
    if (!unframe(in, kPinsMagic, 9, n, body))
        return false;
    for (uint32_t i = 0; i < n; i++) {
        Pin p;
        p.kind = (Kind)body[i * 9];
        memcpy(&p.key, body + i * 9 + 1, 8);
        if (p.kind <= Kind::Artist)
            out.push_back(p);
    }
    return true;
}

bool parse_offsets(const std::vector<uint8_t>& in, std::vector<std::pair<uint64_t, int32_t>>& out)
{
    uint32_t n;
    const uint8_t* body;
    out.clear();
    if (!unframe(in, kLyrOffMagic, 12, n, body))
        return false;
    for (uint32_t i = 0; i < n; i++) {
        std::pair<uint64_t, int32_t> e;
        memcpy(&e.first, body + i * 12, 8);
        memcpy(&e.second, body + i * 12 + 8, 4);
        out.push_back(e);
    }
    return true;
}

uint32_t read_order(const std::string& path, std::unordered_map<uint64_t, uint32_t>* out)
{
    std::vector<uint8_t> in;
    uint32_t n, top = 0;
    const uint8_t* body;
    if (!read_file(path, in, kOrderMax) || !unframe(in, kMarkOrderMagic, kOrderRow, n, body))
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t key;
        uint32_t seq;
        memcpy(&key, body + i * kOrderRow + 1, 8);
        memcpy(&seq, body + i * kOrderRow + 9, 4);
        top = std::max(top, seq);
        if (out)
            (*out)[order_key(body[i * kOrderRow], key)] = seq;
    }
    return top;
}

MarksSeen seen_read(const std::string& path)
{
    MarksSeen m;
    std::vector<uint8_t> b;
    uint32_t crc = 0;
    if (read_file(path, b, 4096) && b.size() == kMarksSeenBytes)
        memcpy(&crc, b.data() + b.size() - 4, 4);
    if (b.size() != kMarksSeenBytes || memcmp(b.data(), kMarksSeenMagic, 6) != 0 ||
        crc != crc32(b.data(), b.size() - 4))
        return m;
    for (size_t i = 0; i < kMarkKinds; i++) {
        m.has[i] = b[6 + i * 5] != 0;
        memcpy(&m.crc[i], b.data() + 7 + i * 5, 4);
    }
    return m;
}

void seen_put(const std::string& path, size_t i, uint32_t crc)
{
    MarksSeen m = seen_read(path);
    m.has[i] = true;
    m.crc[i] = crc;
    std::vector<uint8_t> b(kMarksSeenMagic, kMarksSeenMagic + 6);
    for (size_t k = 0; k < kMarkKinds; k++) {
        b.push_back(m.has[k] ? 1 : 0);
        put(b, m.crc[k]);
    }
    put(b, crc32(b.data(), b.size()));
    if (!write_atomic(path, b.data(), b.size(), "", board::kDataMode))
        fprintf(stderr, "funeos: marks: %s not written: %s\n", path.c_str(), strerror(errno ? errno : EIO));
}

}

uint64_t artist_key(const Snapshot& s, uint32_t artist) { return hash64(artist_name(s, artist)); }

uint32_t artist_of_key(const Snapshot& s, const AlbumArtistList* l, uint64_t key)
{
    for (uint32_t i = 0; i < s.artists(); i++)
        if (artist_key(s, i) == key)
            return i;
    return l && l->various != kNone && artist_key(s, kVariousRow) == key ? kVariousRow : kNone;
}

uint64_t book_name(const Snapshot& s, uint32_t album)
{
    const LibAlbum& a = s.album(album);
    return hash64_join(s.str(a.title), '\n', s.str(a.artist));
}

std::string mark_name(const Snapshot& s, Kind k, uint64_t key)
{
    switch (k) {
    case Kind::Song:
        return path_of(s, {key})[0];
    case Kind::Album:
        for (uint32_t a = 0; a < s.albums(); a++)
            if (album_key(s, a) == key)
                return album_name(s, a);
        return "";
    case Kind::Artist: {
        uint32_t a = artist_of_key(s, nullptr, key);
        return a == kNone ? "" : artist_name(s, a);
    }
    }
    return "";
}

std::string book_value(const Snapshot& s, const BookSpot& b, uint32_t album)
{
    std::string file;
    PathRec pr;
    for (uint32_t a = album == kNone ? 0 : album; a < s.albums() && file.empty() && (album == kNone || a == album);
         a++) {
        if (album_key(s, a) != b.key)
            continue;
        const LibAlbum& al = s.album(a);
        for (uint32_t j = 0; j < al.count && file.empty(); j++)
            if (s.path(s.album_track(al.first + j), pr) && hash64(pr.path) == b.path)
                file = pr.path;
    }
    static_assert(sizeof b.name + sizeof b.size + sizeof b.mtime + sizeof b.base + sizeof b.file_ms + sizeof b.book_ms +
                      sizeof b.speed + sizeof b.flags + sizeof b.paused ==
                  kBookHead);
    std::vector<uint8_t> v;
    put_le(v, b.name);
    put_le(v, b.size);
    put_le(v, b.mtime);
    put_le(v, b.base);
    put_le(v, b.file_ms);
    put_le(v, b.book_ms);
    put_le(v, b.speed);
    put_le(v, b.flags);
    put_le(v, b.paused);
    return book_join(std::string(v.begin(), v.end()), log_rel(file));
}

uint64_t mark_key(const Snapshot& s, Kind k, uint32_t index)
{
    switch (k) {
    case Kind::Song:
        return s.track(index).id;
    case Kind::Album:
        return album_key(s, index);
    case Kind::Artist:
        return artist_key(s, index);
    }
    return 0;
}

void Marks::attach(Persist* p, const std::string& dir)
{
    persist_ = p;
    dir_ = dir;
}

void Marks::set_unit(const std::string& dir, const std::string& cards)
{
    if (!mkdirs(dir, dir_mode(board::kDataMode)))
        fprintf(stderr, "funeos: marks: %s not made: %s\n", dir.c_str(), strerror(errno));
    unit_dir_ = dir;
    us_.unit = true;
    if (DIR* d = opendir(cards.c_str())) {
        while (const dirent* e = readdir(d))
            if (e->d_name[0] != '.')
                seq_ = std::max(seq_, read_order(cards + "/" + e->d_name + "/" + kOrderFile, nullptr));
        closedir(d);
    }
    load_unit();
    join_history();
    join_pins();
    join_offsets();
}

void Marks::set_library(std::shared_ptr<const Snapshot> s)
{
    snap_ = std::move(s);
    area_of_ = nullptr;
    std::vector<std::pair<uint64_t, int32_t>> was = offsets_;
    join_offsets();
    if (was != offsets_)
        off_rev_++;
    maybe_finds();
}

uint32_t Marks::area_at() const
{
    if (area_of_ == snap_.get())
        return area_at_;
    uint32_t lo = 0, hi = snap_->tracks();
    PathRec pr;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (snap_->path(mid, pr) && area_rel(pr.path))
            hi = mid;
        else
            lo = mid + 1;
    }
    area_of_ = snap_.get();
    area_at_ = lo;
    return lo;
}

int Marks::song_in(uint64_t id) const
{
    for (uint32_t i = 0; snap_ && i < snap_->tracks(); i++)
        if (snap_->track(i).id == id)
            return i < area_at() ? kInCard : kInUnit;
    return 0;
}

int Marks::where(Kind k, uint64_t key) const
{
    if (!two())
        return kInCard;
    int w = 0;
    uint32_t n = snap_ ? snap_->tracks() : 0;
    if (k == Kind::Song) {
        w = song_in(key);
    } else if (k == Kind::Album) {
        for (uint32_t a = 0; n && a < snap_->albums(); a++) {
            if (album_key(*snap_, a) != key)
                continue;
            const LibAlbum& al = snap_->album(a);
            for (uint32_t j = 0; j < al.count && w != kInBoth; j++)
                w |= snap_->album_track(al.first + j) < area_at() ? kInCard : kInUnit;
            break;
        }
    } else if (key == hash64(kVariousArtists)) {
        w = n ? (area_at() ? kInCard : 0) | (area_at() < n ? kInUnit : 0) : 0;
    } else if (uint32_t a = n ? artist_of_key(*snap_, nullptr, key) : kNone; a != kNone) {
        for (uint32_t i = 0; i < n && w != kInBoth; i++)
            for (uint32_t l = snap_->track(i).artist_first; l < snap_->track_artists_end(i); l++)
                if (snap_->track_artist(l) == a)
                    w |= i < area_at() ? kInCard : kInUnit;
        const std::string name = artist_name(*snap_, a);
        for (uint32_t i = 0; !w && i < snap_->albums(); i++)
            if (const LibAlbum& al = snap_->album(i); al.count && name == snap_->str(al.artist))
                w = snap_->album_track(al.first) < area_at() ? kInCard : kInUnit;
    }
    if (dir_.empty())
        return kInUnit;
    return w ? w : kInCard;
}

void Marks::number(MarkSet& s, uint8_t kind, uint64_t key)
{
    if (two())
        s.order[order_key(kind, key)] = ++seq_;
}

void Marks::renumber(MarkSet& s, uint8_t kind, uint64_t from, uint64_t to)
{
    auto it = s.order.find(order_key(kind, from));
    if (it == s.order.end())
        return;
    uint32_t n = it->second;
    auto [at, fresh] = s.order.emplace(order_key(kind, to), n);
    if (!fresh)
        at->second = kind == kPlayed ? std::max(at->second, n) : std::min(at->second, n);
}

void Marks::join_history()
{
    if (!two())
        return;
    const MarkSet* in[2] = {&cs_, &us_};
    std::vector<uint32_t> n[2];
    for (int i = 0; i < 2; i++) {
        const std::vector<uint64_t>& h = in[i]->history;
        n[i].resize(h.size());
        uint32_t low = 0;
        for (size_t j = h.size(); j-- > 0;) {
            auto it = in[i]->order.find(order_key(kPlayed, h[j]));
            n[i][j] = low = std::max(low, it == in[i]->order.end() ? 0 : it->second);
        }
    }
    history_.clear();
    std::unordered_set<uint64_t> seen;
    size_t c = 0, u = 0;
    while ((c < n[0].size() || u < n[1].size()) && history_.size() < kHistCap) {
        bool card = u == n[1].size() || (c < n[0].size() && n[0][c] >= n[1][u]);
        uint64_t id = card ? cs_.history[c++] : us_.history[u++];
        if (seen.insert(id).second)
            history_.push_back(id);
    }
}

void Marks::join_pins()
{
    if (!two())
        return;
    const MarkSet* in[2] = {&cs_, &us_};
    std::vector<uint32_t> n[2];
    for (int i = 0; i < 2; i++) {
        uint32_t low = 0;
        for (const Pin& p : in[i]->pins) {
            auto it = in[i]->order.find(order_key((uint8_t)p.kind, p.key));
            low = std::max(low, it == in[i]->order.end() ? 0 : it->second);
            n[i].push_back(low);
        }
    }
    pins_.clear();
    std::set<std::pair<int, uint64_t>> seen;
    size_t c = 0, u = 0;
    while (c < n[0].size() || u < n[1].size()) {
        bool card = u == n[1].size() || (c < n[0].size() && n[0][c] <= n[1][u]);
        const Pin& p = card ? cs_.pins[c++] : us_.pins[u++];
        if (seen.insert({(int)p.kind, p.key}).second)
            pins_.push_back(p);
    }
}

void Marks::join_offsets()
{
    if (!two())
        return;
    offsets_ = cs_.offsets;
    for (const auto& e : us_.offsets) {
        auto it = std::find_if(offsets_.begin(), offsets_.end(), [&e](const auto& o) { return o.first == e.first; });
        if (it == offsets_.end())
            offsets_.push_back(e);
        else if (song_in(e.first) == kInUnit)
            it->second = e.second;
    }
}

void Marks::load_unit()
{
    auto get = [this](const char* file, const char* magic, size_t rec, size_t cap, bool& ro, auto&& row) {
        std::string path = unit_dir_ + "/" + file;
        std::vector<uint8_t> in;
        uint32_t n;
        const uint8_t* body;
        struct stat st;
        if (stat(path.c_str(), &st) != 0 && errno == ENOENT)
            return;
        errno = 0;
        if (!read_file(path, in, cap)) {
            ro = true;
            fprintf(stderr, "funeos: marks: %s not read: %s, nothing written over it\n", path.c_str(),
                    strerror(errno ? errno : EIO));
            return;
        }
        if (!unframe(in, magic, rec, n, body)) {
            ro = in.size() >= 8 && memcmp(in.data(), magic, 6) == 0 && in[6] != (uint8_t)magic[6];
            fprintf(stderr, "funeos: marks: %s is %s\n", path.c_str(),
                    ro ? "a newer version, kept as it is" : "bad, it starts empty");
            return;
        }
        for (uint32_t i = 0; i < n; i++)
            row(body + i * rec);
    };
    get(kHistFile, kUnitHistMagic, kUnitHistRow, 16 + kHistCap * kUnitHistRow, us_.ro[0], [this](const uint8_t* b) {
        uint64_t id;
        uint32_t seq;
        memcpy(&id, b, 8);
        memcpy(&seq, b + 8, 4);
        us_.history.push_back(id);
        us_.order[order_key(kPlayed, id)] = seq;
        seq_ = std::max(seq_, seq);
    });
    get(kMarkFiles[0], kUnitPinsMagic, kOrderRow, kMarkCaps[0], us_.ro[1], [this](const uint8_t* b) {
        Pin p{(Kind)b[0], 0};
        uint32_t seq;
        memcpy(&p.key, b + 1, 8);
        memcpy(&seq, b + 9, 4);
        seq_ = std::max(seq_, seq);
        if (p.kind > Kind::Artist)
            return;
        us_.pins.push_back(p);
        us_.order[order_key(b[0], p.key)] = seq;
    });
    get(kMarkFiles[1], kLyrOffMagic, 12, kMarkCaps[1], us_.ro[2], [this](const uint8_t* b) {
        std::pair<uint64_t, int32_t> e;
        memcpy(&e.first, b, 8);
        memcpy(&e.second, b + 8, 4);
        us_.offsets.push_back(e);
    });
    std::vector<uint8_t> in;
    if (read_file(unit_dir_ + "/" + kThroughFile, in, 4096)) {
        us_.through.assign(in.begin(), in.end());
        us_.through.resize(std::min(us_.through.size(), us_.through.find_first_of("\r\n")));
    }
    load_books(us_);
    load_reads(us_);
}

void Marks::load_order()
{
    cs_.order.clear();
    if (two() && !dir_.empty())
        seq_ = std::max(seq_, read_order(dir_ + "/" + kOrderFile, &cs_.order));
}

void Marks::save_order()
{
    if (!two() || !persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body;
    std::unordered_map<uint64_t, uint32_t> kept;
    auto row = [&](uint8_t kind, uint64_t key) {
        auto it = cs_.order.find(order_key(kind, key));
        if (it == cs_.order.end())
            return;
        kept.insert(*it);
        body.push_back(kind);
        put(body, key);
        put(body, it->second);
    };
    for (uint64_t id : cs_.history)
        row(kPlayed, id);
    for (const Pin& p : cs_.pins)
        row((uint8_t)p.kind, p.key);
    cs_.order.swap(kept);
    persist_->write(dir_ + "/" + kOrderFile, frame(kMarkOrderMagic, (uint32_t)(body.size() / kOrderRow), body), "",
                    board::kDataMode);
}

void Marks::files_ahead(const std::string& dir)
{
    if (dir.empty())
        return;
    for (const char* f : {kHistFile, kMarkFiles[0], kMarkFiles[1], kThroughFile, kBooksFile, kReadsFile, kPlaysFile})
        file_ahead(dir + "/" + f);
    if (*board::kUserArea)
        file_ahead(dir + "/" + kOrderFile);
}

void Marks::attach_card(const std::string& dir)
{
    for (OffsetOwed& o : off_owed_)
        o.in &= kInUnit;
    unit_only_ = true;
    flush();
    unit_only_ = false;
    dir_ = dir;
    named_ = log_ ? log_->named() : 0;
    card_ = log_ ? log_->card(dir_) : 0;
    load();
}

void Marks::load()
{
    std::vector<uint8_t> in;
    uint32_t n;
    const uint8_t* body;
    touch_++;
    cs_.history.clear();
    cs_.pins.clear();
    cs_.offsets.clear();
    cs_.through.clear();
    cs_.off_dirty = false;
    if (!dir_.empty() && read_file(dir_ + "/" + kHistFile, in, 16 + kHistCap * 8) &&
        unframe(in, kHistMagic, 8, n, body)) {
        cs_.history.resize(n);
        if (n)
            memcpy(cs_.history.data(), body, (size_t)n * 8);
    }
    unit_ok_[0] = !dir_.empty() && read_file(dir_ + "/pins.bin", in, kMarkCaps[0]) && parse_pins(in, cs_.pins);
    unit_ok_[1] = !dir_.empty() && read_file(dir_ + "/lyroff.bin", in, kMarkCaps[1]) && parse_offsets(in, cs_.offsets);
    for (int i = 0; i < 2; i++)
        unit_bad_[i] = !dir_.empty() && !unit_ok_[i] && access((dir_ + "/" + kMarkFiles[i]).c_str(), F_OK) == 0;
    if (!dir_.empty() && read_file(dir_ + "/" + kThroughFile, in, 4096)) {
        cs_.through.assign(in.begin(), in.end());
        size_t end = cs_.through.find_first_of("\r\n");
        if (end != std::string::npos)
            cs_.through.resize(end);
    }
    load_books(cs_);
    load_reads(cs_);
    load_order();
    merge_card();
    join_history();
    join_pins();
    join_offsets();
    load_plays();
    rev_++;
    off_rev_++;
}

void Marks::load_books(MarkSet& s)
{
    s.books.clear();
    s.save = 0;
    s.repeat = 0;
    s.books_ro = false;
    s.books_unread = false;
    s.rekey_seen = 0;
    if (!s.unit)
        unit_ok_[2] = false;
    const std::string& dir = dir_at(s);
    if (dir.empty())
        return;
    int err = 0;
    std::string kept;
    BooksAt at = read_books(dir + "/" + kBooksFile, s.books, s.save, s.repeat, err);
    if (!s.unit)
        unit_ok_[2] = at == BooksAt::Ok;
    if (at == BooksAt::Bad && persist_ && keep_aside(*persist_, dir, kBooksFile, kept, err)) {
        fprintf(stderr, "funeos: %s/%s is bad, kept as %s, book spots start empty\n", dir.c_str(), kBooksFile,
                kept.c_str());
    } else if (at == BooksAt::Bad && persist_) {
        s.books_ro = s.books_unread = true;
        fprintf(stderr, "funeos: %s/%s is bad, not kept aside: %s, no book spots loaded and nothing written over it\n",
                dir.c_str(), kBooksFile, strerror(err));
    } else if (at == BooksAt::Bad) {
        s.books_ro = s.books_unread = true;
        fprintf(stderr, "funeos: %s/%s is bad, no book spots loaded and nothing written over it\n", dir.c_str(),
                kBooksFile);
    } else if (at == BooksAt::Unread) {
        s.books_ro = s.books_unread = true;
        fprintf(stderr, "funeos: %s/%s: %s, no book spots loaded and nothing written over it\n", dir.c_str(),
                kBooksFile, strerror(err));
    } else if (at == BooksAt::Newer) {
        s.books_ro = true;
        fprintf(stderr, "funeos: %s/%s is a newer version, book spots kept in memory only\n", dir.c_str(),
                kBooksFile);
    }
}

void Marks::load_reads(MarkSet& s)
{
    s.reads.clear();
    s.reads_ro = false;
    const std::string& dir = dir_at(s);
    if (!board::kReader || dir.empty())
        return;
    int err = 0;
    std::string kept;
    BooksAt at = read_reads(dir + "/" + kReadsFile, s.reads, err);
    if (at == BooksAt::Ok || at == BooksAt::Absent)
        return;
    if (at == BooksAt::Bad && persist_ && keep_aside(*persist_, dir, kReadsFile, kept, err)) {
        fprintf(stderr, "funeos: %s/%s is bad, kept as %s, reading spots start empty\n", dir.c_str(), kReadsFile,
                kept.c_str());
        return;
    }
    s.reads_ro = true;
    std::string why = at == BooksAt::Newer ? "is a newer version"
                      : (at == BooksAt::Bad ? "is bad, not kept aside: " : "not read: ") + std::string(strerror(err));
    fprintf(stderr, "funeos: %s/%s %s, reading spots kept in memory only\n", dir.c_str(), kReadsFile, why.c_str());
}

const TextSpot* Marks::text_spot(uint64_t key, bool unit) const
{
    return find_in(const_cast<Marks*>(this)->set_of(unit).reads, key);
}

void Marks::set_text_spot(TextSpot t, bool unit, const std::string& path)
{
    touch_++;
    MarkSet& s = set_of(unit);
    put_text(s, t);
    save_reads(s);
    log_text(s.unit, t, path);
}

void Marks::put_text(MarkSet& s, TextSpot t)
{
    t.seq = 0;
    for (const TextSpot& x : s.reads)
        t.seq = std::max(t.seq, x.seq);
    t.seq = std::min(t.seq + 1, kSaveMax);
    if (TextSpot* was = find_in(s.reads, t.key)) {
        *was = t;
    } else {
        if (s.reads.size() >= kBooksCap)
            s.reads.erase(std::min_element(s.reads.begin(), s.reads.end(),
                                           [](const TextSpot& a, const TextSpot& b) { return a.seq < b.seq; }));
        s.reads.insert(std::lower_bound(s.reads.begin(), s.reads.end(), t.key,
                                        [](const TextSpot& x, uint64_t k) { return x.key < k; }),
                       t);
    }
}

std::string Marks::root_at(bool unit) const { return unit ? board::kUserArea : root_; }

Marks::Wrote Marks::write(const std::string& path, std::vector<uint8_t> b)
{
    Wrote w{path, b.size(), crc32(b.data(), b.size())};
    persist_->write(path, std::move(b), "", board::kDataMode);
    return w;
}

bool Marks::there(const Wrote& w)
{
    std::vector<uint8_t> b;
    return read_file(w.path, b, w.size + 1) && b.size() == w.size && crc32(b.data(), b.size()) == w.crc;
}

Marks::Wrote Marks::save_reads(const MarkSet& s)
{
    const std::string& dir = dir_at(s);
    if (!persist_ || dir.empty() || s.reads_ro)
        return {};
    std::vector<uint8_t> out(kReadsMagic, kReadsMagic + 8);
    put(out, kReadsVersion);
    put(out, (uint32_t)s.reads.size());
    for (const TextSpot& t : s.reads) {
        put(out, t.key);
        put(out, t.path);
        put(out, t.size);
        put(out, t.mtime);
        put(out, t.spine);
        put(out, t.src);
        put(out, t.flags);
        put(out, t.read);
        put(out, t.seq);
    }
    put(out, crc32(out.data(), out.size()));
    return write(dir + "/" + kReadsFile, std::move(out));
}

const BookSpot* Marks::book(uint64_t key) const
{
    BookSpot* c = find_in(const_cast<Marks*>(this)->cs_.books, key);
    BookSpot* u = find_in(const_cast<Marks*>(this)->us_.books, key);
    if (!c || !u)
        return c ? c : u;
    if (!c->path != !u->path)
        return c->path ? c : u;
    return c->paused && u->paused && c->paused > u->paused ? c : u;
}

bool Marks::books_unread(uint64_t key) const
{
    return where(Kind::Album, key) & kInUnit && two() ? us_.books_unread : cs_.books_unread;
}

void Marks::set_book(BookSpot b, uint32_t save, LogBy by)
{
    int w = where(Kind::Album, b.key);
    if (w & kInCard)
        set_in(cs_, b, save, by);
    if (w & kInUnit)
        set_in(us_, b, save, by);
}

void Marks::set_in(MarkSet& s, BookSpot b, uint32_t save, LogBy by)
{
    touch_++;
    if (!s.unit && reading_ && !replaying_)
        verbs_.push_back([this, b, save] { set_in(cs_, b, save, LogBy::Unit); });
    b.seq = save;
    if (const BookSpot* was = find_in(s.books, b.key))
        b.flags = (uint8_t)((b.flags & ~kBookPinned) | (was->flags & kBookPinned));
    put_spot(s, b);
    save_books(s);
    if (const BookSpot* kept = find_in(s.books, b.key))
        log_book(s.unit, *kept, by);
}

void Marks::put_spot(MarkSet& s, const BookSpot& b)
{
    s.save = std::max(s.save, b.seq);
    if (BookSpot* was = find_in(s.books, b.key)) {
        *was = b;
    } else {
        std::vector<BookSpot>& books = s.books;
        books.insert(std::lower_bound(books.begin(), books.end(), b.key,
                                      [](const BookSpot& x, uint64_t k) { return x.key < k; }),
                     b);
        if (books.size() > kBooksCap) {
            auto low = books.end();
            for (auto it = books.begin(); it != books.end(); ++it)
                if (!(it->flags & kBookPinned) && (low == books.end() || it->seq < low->seq))
                    low = it;
            if (low == books.end())
                low = std::min_element(books.begin(), books.end(),
                                       [](const BookSpot& x, const BookSpot& y) { return x.seq < y.seq; });
            books.erase(low);
        }
    }
}

void Marks::set_kept_repeat(uint8_t r, uint32_t save)
{
    MarkSet& s = lone() ? us_ : cs_;
    if (r == s.repeat)
        return;
    s.repeat = r;
    s.save = std::max(s.save, save);
    save_books(s);
}

void Marks::pin_book(uint64_t key, uint64_t name, bool on, LogBy by)
{
    int w = !two() ? kInCard : on ? where(Kind::Album, key) : kInBoth;
    pin(Kind::Album, key, on, by);
    if (w & kInCard)
        flag_book(cs_, key, name, on, by);
    if (w & kInUnit)
        flag_book(us_, key, name, on, by);
}

void Marks::flag_book(MarkSet& s, uint64_t key, uint64_t name, bool on, LogBy by)
{
    BookSpot* b = find_in(s.books, key);
    if (!b && !on)
        return;
    if (!b) {
        BookSpot n;
        n.key = key;
        n.name = name;
        n.flags = kBookPinned;
        set_in(s, n, s.save, by);
        return;
    }
    uint8_t f = (uint8_t)(on ? b->flags | kBookPinned : b->flags & ~kBookPinned);
    if (f == b->flags)
        return;
    if (!s.unit && reading_ && !replaying_)
        verbs_.push_back([this, key, on] {
            if (BookSpot* x = find_in(cs_.books, key))
                x->flags = (uint8_t)(on ? x->flags | kBookPinned : x->flags & ~kBookPinned);
        });
    b->flags = f;
    touch_++;
    save_books(s);
    log_book(s.unit, *b, by);
}

bool Marks::books_owed() const
{
    auto owed = [this](const BookSpot& b) { return (b.flags & kBookPinned) && !pinned(Kind::Album, b.key); };
    return books_on() && (std::any_of(cs_.books.begin(), cs_.books.end(), owed) ||
                          std::any_of(us_.books.begin(), us_.books.end(), owed));
}

void Marks::repin_books(const Snapshot& s, size_t cap, const std::vector<Pin>& dormant)
{
    if (!books_owed())
        return;
    std::unordered_set<uint64_t> keys;
    for (uint32_t i = s.music_albums(); i < s.albums(); i++)
        keys.insert(album_key(s, s.album_order(i)));
    bool moved[2] = {};
    size_t d = 0;
    for (MarkSet* set : {&cs_, &us_})
        for (const BookSpot& b : set->books) {
            if (!(b.flags & kBookPinned) || pinned(Kind::Album, b.key) || !keys.count(b.key))
                continue;
            while (pins().size() >= cap && d < dormant.size()) {
                const Pin& old = dormant[d++];
                for (MarkSet* from : {&cs_, &us_}) {
                    auto it = std::find(from->pins.begin(), from->pins.end(), old);
                    if (it == from->pins.end())
                        continue;
                    from->pins.erase(it);
                    moved[from->unit] = true;
                    log_info("funeos: marks: hidden pin %d %016llx of the %s gives its place to a book\n",
                             (int)old.kind, (unsigned long long)old.key, from->unit ? "internal storage" : "card");
                }
                join_pins();
            }
            if (pins().size() < cap) {
                set->pins.push_back({Kind::Album, b.key});
                number(*set, (uint8_t)Kind::Album, b.key);
                moved[set->unit] = true;
                join_pins();
            }
        }
    for (MarkSet* set : {&cs_, &us_})
        if (moved[set->unit])
            save_pins(*set);
    if (moved[0] || moved[1])
        rev_++;
}

void Marks::rekey_books(const Snapshot& s, const Snapshot* was, const std::vector<std::string>& not_read)
{
    rekey(cs_, s, was, not_read);
}

void Marks::rekey_unit(const Snapshot& s, const Snapshot* was, const std::vector<std::string>& not_read)
{
    if (two())
        rekey(us_, s, was, not_read);
}

void Marks::rekey(MarkSet& set, const Snapshot& s, const Snapshot* was, const std::vector<std::string>& not_read)
{
    if (!books_on() || set.books.empty() || s.music_albums() >= s.albums())
        return;
    auto mine = [&](uint32_t a) {
        const LibAlbum& al = s.album(a);
        return !two() || !al.count || (s.album_track(al.first) >= area_at()) == set.unit;
    };
    std::unordered_map<uint64_t, uint32_t> keys, before;
    for (uint32_t i = s.music_albums(); i < s.albums(); i++) {
        uint32_t a = s.album_order(i);
        keys.emplace(album_key(s, a), a);
    }
    for (uint32_t i = was ? was->music_albums() : 0; !not_read.empty() && was && i < was->albums(); i++) {
        uint32_t a = was->album_order(i);
        before.emplace(album_key(*was, a), a);
    }
    std::unordered_set<uint64_t> waits;
    for (const BookSpot& b : set.books) {
        if (not_read.empty() || keys.count(b.key))
            continue;
        auto it = before.find(b.key);
        std::vector<uint32_t> tracks;
        for (uint32_t j = 0; it != before.end() && j < was->album(it->second).count; j++)
            tracks.push_back(was->album_track(was->album(it->second).first + j));
        if (it == before.end() || not_read_tracks(*was, tracks, not_read))
            waits.insert(b.key);
    }
    bool named = false;
    std::unordered_set<uint64_t> held;
    std::vector<uint64_t> sig;
    for (BookSpot& b : set.books) {
        held.insert(b.key);
        auto it = keys.find(b.key);
        if (it == keys.end()) {
            if (!waits.count(b.key))
                sig.push_back(b.key);
            continue;
        }
        uint64_t n = book_name(s, it->second);
        if (n != b.name) {
            b.name = n;
            named = true;
        }
    }
    std::vector<uint32_t> open;
    for (const auto& [k, a] : keys)
        if (!held.count(k) && mine(a)) {
            open.push_back(a);
            sig.push_back(k);
        }
    std::sort(sig.begin(), sig.end());
    uint64_t seen = sig.empty() ? 0 : hash64(std::string((const char*)sig.data(), sig.size() * sizeof sig[0]));
    if (open.empty() || sig.size() == open.size() || seen == set.rekey_seen) {
        set.rekey_seen = seen;
        if (named)
            save_books(set);
        return;
    }
    std::map<std::tuple<uint64_t, int64_t, uint64_t>, std::vector<uint32_t>> files;
    std::unordered_map<uint64_t, std::vector<uint32_t>> names;
    for (uint32_t a : open) {
        names[book_name(s, a)].push_back(a);
        const LibAlbum& al = s.album(a);
        uint32_t last = kNone;
        PathRec pr;
        for (uint32_t j = 0; j < al.count; j++) {
            uint32_t t = s.album_track(al.first + j);
            if (s.track(t).path == last)
                continue;
            if (!s.path(t, pr)) {
                fprintf(stderr, "funeos: books re-key skipped this time, a path record could not be read\n");
                if (named)
                    save_books(set);
                return;
            }
            last = s.track(t).path;
            std::vector<uint32_t>& at = files[{(uint64_t)pr.size, pr.mtime, hash64(base_of(pr.path))}];
            if (at.empty() || at.back() != a)
                at.push_back(a);
        }
    }
    set.rekey_seen = seen;
    std::unordered_set<uint32_t> taken;
    bool moved = false;
    for (int pass = 0; pass < 2; pass++)
        for (BookSpot& b : set.books) {
            if (keys.count(b.key) || waits.count(b.key))
                continue;
            uint32_t hit = kNone;
            auto f = pass == 0 && b.size ? files.find({b.size, b.mtime, b.base}) : files.end();
            auto n = pass == 1 && b.name ? names.find(b.name) : names.end();
            if (f != files.end() && f->second.size() == 1)
                hit = f->second[0];
            else if (n != names.end() && n->second.size() == 1)
                hit = n->second[0];
            if (hit == kNone || !taken.insert(hit).second)
                continue;
            uint64_t k = album_key(s, hit);
            for (Pin& p : set.pins)
                if (p.kind == Kind::Album && p.key == b.key)
                    p.key = k;
            renumber(set, (uint8_t)Kind::Album, b.key, k);
            b.key = k;
            b.name = book_name(s, hit);
            moved = true;
        }
    if (!moved) {
        if (named)
            save_books(set);
        return;
    }
    settle_spots(set.books);
    set.pins = once(set.pins);
    join_pins();
    rev_++;
    save_pins(set);
    save_books(set);
}

void Marks::played(uint64_t id)
{
    if (!history().empty() && history()[0] == id)
        return;
    touch_++;
    int w = where(Kind::Song, id);
    for (MarkSet* set : {&cs_, &us_}) {
        if (!(w & (set->unit ? kInUnit : kInCard)))
            continue;
        std::vector<uint64_t>& h = set->history;
        auto it = std::find(h.begin(), h.end(), id);
        if (it != h.end())
            h.erase(it);
        h.insert(h.begin(), id);
        if (h.size() > kHistCap)
            h.resize(kHistCap);
        number(*set, kPlayed, id);
        save_history(*set);
    }
    join_history();
    rev_++;
    log_played(id);
}

void Marks::counted(uint64_t id)
{
    plays_.insert(plays_.begin(), id);
    if (plays_.size() > kPlaysCap)
        plays_.resize(kPlaysCap);
    plays_rev_++;
    save_plays();
}

void Marks::forget(uint64_t id)
{
    if (auto end = std::remove(plays_.begin(), plays_.end(), id); end != plays_.end()) {
        plays_.erase(end, plays_.end());
        plays_rev_++;
        save_plays();
    }
    bool any = false;
    for (MarkSet* set : {&cs_, &us_}) {
        auto it = std::find(set->history.begin(), set->history.end(), id);
        if (it == set->history.end())
            continue;
        set->history.erase(it);
        save_history(*set);
        any = true;
    }
    if (!any)
        return;
    join_history();
    rev_++;
}

void Marks::clear_history()
{
    if (!plays_.empty()) {
        plays_.clear();
        plays_rev_++;
        save_plays();
    }
    if (cs_.history.empty() && us_.history.empty())
        return;
    for (MarkSet* set : {&cs_, &us_}) {
        if (set->history.empty())
            continue;
        set->history.clear();
        save_history(*set);
    }
    join_history();
    rev_++;
}

bool Marks::pinned(Kind k, uint64_t key) const
{
    return std::find(pins().begin(), pins().end(), Pin{k, key}) != pins().end();
}

int Marks::pin_in(Kind k, uint64_t key) const
{
    auto has = [&](const MarkSet& s) { return std::find(s.pins.begin(), s.pins.end(), Pin{k, key}) != s.pins.end(); };
    return (has(cs_) ? kInCard : 0) | (has(us_) ? kInUnit : 0);
}

bool Marks::edit_pin(MarkSet& s, Kind k, uint64_t key, bool on)
{
    touch_++;
    auto it = std::find(s.pins.begin(), s.pins.end(), Pin{k, key});
    if (on == (it != s.pins.end()))
        return false;
    if (on) {
        s.pins.push_back({k, key});
        number(s, (uint8_t)k, key);
    } else {
        s.pins.erase(it);
    }
    save_pins(s);
    return true;
}

bool Marks::pin_card(Kind k, uint64_t key, bool on, LogBy by)
{
    if (reading_ && !replaying_)
        verbs_.push_back([this, k, key, on] { pin_card(k, key, on, LogBy::Unit); });
    if (!edit_pin(cs_, k, key, on))
        return false;
    log_pin(false, k, key, on, by);
    return true;
}

void Marks::pin(Kind k, uint64_t key, bool on, LogBy by)
{
    int w = !two() ? kInCard : on ? where(k, key) : kInBoth;
    bool moved = w & kInCard && pin_card(k, key, on, by);
    if (w & kInUnit && edit_pin(us_, k, key, on)) {
        log_pin(true, k, key, on, by);
        moved = true;
    }
    if (!moved)
        return;
    join_pins();
    rev_++;
}

void Marks::drop_pin(Kind k, uint64_t key)
{
    bool moved = edit_pin(cs_, k, key, false);
    moved = edit_pin(us_, k, key, false) || moved;
    if (!moved)
        return;
    join_pins();
    rev_++;
}

void Marks::move_albums(const AlbumMoves& moves, const Snapshot& s)
{
    if (!move_albums(cs_, moves, s))
        return;
    join_pins();
    rev_++;
}

bool Marks::move_albums(MarkSet& set, const AlbumMoves& moves, const Snapshot& s)
{
    if (moves.empty())
        return false;
    bool moved = false, books = false;
    std::unordered_set<uint64_t> keys;
    auto end_of = [&](uint64_t key, bool book, bool artist = false) {
        for (const AlbumMove& m : moves)
            if (key == m.first && (m.books || !book) && m.artist == artist)
                key = m.second;
        return key;
    };
    for (Pin& p : set.pins) {
        if (p.kind == Kind::Artist) {
            uint64_t to = end_of(p.key, false, true);
            if (to != p.key) {
                renumber(set, (uint8_t)Kind::Artist, p.key, to);
                p.key = to;
                moved = true;
            }
            continue;
        }
        if (p.kind != Kind::Album)
            continue;
        const BookSpot* b = find_in(set.books, p.key);
        uint64_t to = end_of(p.key, b && (b->flags & kBookPinned));
        if (to == p.key)
            continue;
        renumber(set, (uint8_t)Kind::Album, p.key, to);
        p.key = to;
        moved = true;
    }
    for (BookSpot& b : set.books) {
        uint64_t to = end_of(b.key, true);
        if (to == b.key)
            continue;
        if (keys.empty())
            for (uint32_t i = s.music_albums(); i < s.albums(); i++)
                keys.insert(album_key(s, s.album_order(i)));
        if (!keys.count(to))
            continue;
        b.key = to;
        books = true;
    }
    if (books) {
        settle_spots(set.books);
        save_books(set);
    }
    if (!moved)
        return false;
    set.pins = once(set.pins);
    save_pins(set);
    return true;
}

void Marks::move_ids(const IdMoves& moves)
{
    move_ids(cs_, moves);
    move_plays(moves);
}

void Marks::move_unit(const IdMoves& ids, const AlbumMoves& albums, const AlbumMoves& card_albums, const Snapshot& area)
{
    if (!two())
        return;
    bool moved = move_albums(us_, albums, area);
    moved = move_albums(cs_, card_albums, area) || moved;
    if (moved) {
        join_pins();
        rev_++;
    }
    move_ids(us_, ids);
    move_ids(cs_, ids);
    move_plays(ids);
}

void Marks::move_ids(MarkSet& set, const IdMoves& moves)
{
    if (moves.empty())
        return;
    std::unordered_map<uint64_t, uint64_t> moved(moves.begin(), moves.end());
    auto to = [&](uint64_t id) {
        auto it = moved.find(id);
        return it == moved.end() ? id : it->second;
    };
    std::unordered_map<uint64_t, uint32_t> was = set.order;
    auto carry = [&](uint8_t kind, uint64_t from, uint64_t at) {
        auto it = was.find(order_key(kind, from));
        if (from != at && it != was.end())
            set.order[order_key(kind, at)] = it->second;
    };
    std::unordered_set<uint64_t> seen;
    std::vector<uint64_t> history;
    for (uint64_t from : set.history) {
        uint64_t id = to(from);
        if (!seen.insert(id).second)
            continue;
        history.push_back(id);
        carry(kPlayed, from, id);
    }
    std::set<std::pair<int, uint64_t>> held;
    std::vector<Pin> pins;
    for (Pin p : set.pins) {
        uint64_t from = p.key;
        if (p.kind == Kind::Song)
            p.key = to(p.key);
        if (!held.insert({(int)p.kind, p.key}).second)
            continue;
        pins.push_back(p);
        carry((uint8_t)p.kind, from, p.key);
    }
    seen.clear();
    std::vector<std::pair<uint64_t, int32_t>> offsets;
    for (const auto& e : set.offsets) {
        uint64_t id = to(e.first);
        if (seen.insert(id).second)
            offsets.push_back({id, e.second});
    }
    if (history != set.history) {
        set.history.swap(history);
        join_history();
        rev_++;
        save_history(set);
    }
    if (pins != set.pins) {
        set.pins.swap(pins);
        join_pins();
        rev_++;
        save_pins(set);
    }
    if (offsets != set.offsets) {
        set.offsets.swap(offsets);
        join_offsets();
        off_rev_++;
        save_offsets(set);
    }
}

void Marks::clear()
{
    cs_.history.clear();
    plays_.clear();
    plays_rev_++;
    cs_.pins.clear();
    cs_.offsets.clear();
    cs_.through.clear();
    bool had = !cs_.books.empty() || cs_.repeat, read = !cs_.reads.empty();
    cs_.books.clear();
    cs_.reads.clear();
    cs_.repeat = 0;
    join_history();
    join_pins();
    join_offsets();
    rev_++;
    off_rev_++;
    save_history(cs_);
    save_plays();
    save_pins(cs_);
    save_offsets(cs_);
    if (!lone())
        save_through();
    if (had)
        save_books(cs_);
    if (read)
        save_reads(cs_);
}

int32_t Marks::lyric_offset(uint64_t id) const
{
    for (const auto& e : two() ? offsets_ : cs_.offsets)
        if (e.first == id)
            return e.second;
    return 0;
}

void Marks::edit_offset(MarkSet& s, uint64_t id, int32_t ms)
{
    auto it = std::find_if(s.offsets.begin(), s.offsets.end(), [id](const auto& e) { return e.first == id; });
    if (it != s.offsets.end())
        s.offsets.erase(it);
    if (ms != 0)
        s.offsets.push_back({id, ms});
    if (s.offsets.size() > kOffCap)
        s.offsets.erase(s.offsets.begin());
}

void Marks::offset_card(uint64_t id, int32_t ms)
{
    auto it = std::find_if(cs_.offsets.begin(), cs_.offsets.end(), [id](const auto& e) { return e.first == id; });
    if (it == cs_.offsets.end() ? ms != 0 : it->second != ms)
        edit_offset(cs_, id, ms);
}

bool Marks::set_lyric_offset(uint64_t id, int32_t ms, bool save, LogBy by)
{
    auto has = [id](const MarkSet& s) {
        return std::any_of(s.offsets.begin(), s.offsets.end(), [id](const auto& e) { return e.first == id; });
    };
    int in = two() ? song_in(id) : kInCard, w = in ? in : dir_.empty() ? kInUnit : kInCard;
    if (two() && (!in || ms == 0))
        w |= (has(cs_) ? kInCard : 0) | (has(us_) ? kInUnit : 0);
    if (w & kInCard && reading_ && !replaying_)
        verbs_.push_back([this, id, ms] { offset_card(id, ms); });
    if (lyric_offset(id) == ms)
        return false;
    touch_++;
    for (MarkSet* set : {&cs_, &us_}) {
        if (!(w & (set->unit ? kInUnit : kInCard)))
            continue;
        edit_offset(*set, id, ms);
        if (save)
            save_offsets(*set);
        else
            set->off_dirty = true;
    }
    join_offsets();
    off_rev_++;
    if (save) {
        for (bool unit : {false, true})
            if (w & (unit ? kInUnit : kInCard))
                log_offset(unit, id, ms, by);
    } else {
        auto o = std::find_if(off_owed_.begin(), off_owed_.end(), [id](const auto& e) { return e.id == id; });
        if (o != off_owed_.end())
            *o = {id, by, o->in | w};
        else
            off_owed_.push_back({id, by, w});
    }
    return true;
}

uint64_t Marks::log_of(bool unit) const { return !log_ ? 0 : unit ? log_->area() : replaying_ ? 0 : log_->card(); }

namespace {

bool elsewhere(const std::string& name, Kind k, bool unit)
{
    return k == Kind::Song ? area_rel(name) != unit : k == Kind::Album && !unit && log_rel(name) != name;
}

}

void Marks::log_pin(bool unit, Kind k, uint64_t key, bool on, LogBy by)
{
    uint64_t card = log_of(unit);
    if (!card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, unit, k, key, on, by] {
        std::string name = mark_name(*s, k, key);
        if (name.empty() || elsewhere(name, k, unit))
            return;
        name = log_rel(name);
        LogItem it;
        it.flags = on ? 0 : kLogGone;
        it.name = name;
        it.value = std::string(1, (char)k);
        LogProv pv;
        pv.by_kind = by;
        log->change(card, LogKind::Pin, hash64(name), it, pv);
    });
}

void Marks::log_offset(bool unit, uint64_t id, int32_t ms, LogBy by)
{
    uint64_t card = log_of(unit);
    if (!card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, unit, id, ms, by] {
        std::string name = path_of(*s, {id})[0];
        if (name.empty() || elsewhere(name, Kind::Song, unit))
            return;
        name = log_rel(name);
        LogItem it;
        it.flags = ms ? 0 : kLogGone;
        it.name = name;
        if (ms)
            it.value = le_text(ms);
        LogProv pv;
        pv.by_kind = by;
        log->change(card, LogKind::Offset, hash64(name), it, pv);
    });
}

void Marks::log_book(bool unit, const BookSpot& b, LogBy by)
{
    uint64_t card = log_of(unit);
    if (!sync_books_ || !card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, unit, b, by] {
        std::string name = mark_name(*s, Kind::Album, b.key);
        if (name.empty() || elsewhere(name, Kind::Album, unit))
            return;
        name = log_rel(name);
        LogItem it;
        it.name = name;
        it.value = book_value(*s, b);
        LogProv pv;
        pv.by_kind = by;
        log->change(card, LogKind::Book, hash64(name), it, pv);
    });
}

void Marks::log_played(uint64_t id)
{
    uint64_t card = log_of(two() && song_in(id) == kInUnit);
    if (!sync_history_ || !card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, id] {
        std::string name = log_rel(path_of(*s, {id})[0]);
        if (name.empty())
            return;
        LogItem it;
        it.name = name;
        it.value = le_text(card);
        LogProv pv;
        pv.by_kind = LogBy::Unit;
        log->change(0, LogKind::History, hash64(name, card), it, pv);
    });
}

void Marks::log_text(bool unit, const TextSpot& t, const std::string& path)
{
    uint64_t card = log_of(unit);
    std::string root = root_at(unit) + "/";
    if (!sync_books_ || !card || !persist_ || root.size() < 2 || path.compare(0, root.size(), root) != 0)
        return;
    persist_->call([log = log_, card, t, name = path.substr(root.size())] {
        LogItem it;
        it.name = name;
        it.value = text_value(t);
        LogProv pv;
        pv.by_kind = LogBy::Unit;
        log->change(card, LogKind::Book, hash64(name), it, pv);
    });
}

void Marks::log_texts(bool unit, std::vector<TextSpot> reads)
{
    uint64_t card = log_of(unit);
    if (!sync_books_ || !card || !persist_ || reads.empty())
        return;
    persist_->call([log = log_, card, root = root_at(unit), reads = std::move(reads)] {
        std::unordered_map<uint64_t, std::string> names = text_names(*log, card, root);
        LogProv pv;
        pv.by_kind = LogBy::Unit;
        for (const TextSpot& t : reads) {
            auto n = names.find(t.path);
            if (n == names.end())
                continue;
            LogItem it;
            it.name = n->second;
            it.value = text_value(t);
            log->change(card, LogKind::Book, hash64(it.name), it, pv);
        }
    });
}

void Marks::set_synced(LogKind kind, bool on)
{
    if (kind != LogKind::Book && kind != LogKind::History)
        return;
    bool& sw = kind == LogKind::Book ? sync_books_ : sync_history_;
    bool was = sw;
    sw = on;
    if (on && !was && persist_ && snap_)
        for (const MarkSet* set : {&cs_, &us_})
            catch_up(*set, kind);
}

void Marks::catch_up(const MarkSet& set, LogKind kind)
{
    uint64_t card = !log_ ? 0 : set.unit ? log_->area() : log_->card();
    if (!card)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    std::vector<BookSpot> books = kind == LogKind::Book ? set.books : std::vector<BookSpot>();
    std::vector<uint64_t> history = kind == LogKind::History ? set.history : std::vector<uint64_t>();
    std::vector<TextSpot> reads = kind == LogKind::Book ? set.reads : std::vector<TextSpot>();
    const bool whole = kind == LogKind::Book && !set.books_unread && !set.books_ro && !set.reads_ro;
    persist_->call([log, s, card, books, history, reads, whole, root = root_at(set.unit)] {
        LogProv pv;
        bool clean = log->findable(card);
        pv.by_kind = LogBy::Unit;
        auto catch_up = [&](uint64_t scope, LogKind k, uint64_t key, LogItem it) {
            LogRec cur;
            LogEntry e;
            bool got = log->find(scope, k, key, cur);
            if (got && !cur.tomb && log_parse(cur.entry, e) && !(e.item.flags & kLogGone) &&
                e.item.value == it.value)
                return;
            it.flags = got ? 0 : kLogSeed;
            LogPut p = log->change(scope, k, key, it, pv);
            clean = clean && p != LogPut::Full && p != LogPut::NotReady;
        };
        std::unordered_map<uint64_t, uint32_t> albums;
        for (uint32_t a = 0; !books.empty() && a < s->albums(); a++)
            albums.emplace(album_key(*s, a), a);
        for (const BookSpot& b : books) {
            auto at = albums.find(b.key);
            if (at == albums.end())
                continue;
            std::string name = log_rel(album_name(*s, at->second));
            if (name.empty())
                continue;
            LogItem it;
            it.name = name;
            it.value = book_value(*s, b, at->second);
            if (!no_file(b, it.value))
                catch_up(card, LogKind::Book, hash64(name), it);
        }
        std::unordered_map<uint64_t, std::string> names;
        if (!reads.empty())
            names = text_names(*log, card, root);
        for (const TextSpot& t : reads) {
            auto n = names.find(t.path);
            if (n == names.end())
                continue;
            LogItem it;
            it.name = n->second;
            it.value = text_value(t);
            catch_up(card, LogKind::Book, hash64(it.name), it);
        }
        if (whole && clean)
            log->walked(card, LogKind::Book);
        std::string ref = le_text(card);
        for (const std::string& path : path_of(*s, std::vector<uint64_t>(history.rbegin(), history.rend()))) {
            std::string name = log_rel(path);
            if (name.empty())
                continue;
            LogItem it;
            it.name = name;
            it.value = ref;
            catch_up(0, LogKind::History, hash64(name, card), it);
        }
    });
}

void Marks::flush()
{
    if (cs_.off_dirty)
        save_offsets(cs_);
    if (us_.off_dirty)
        save_offsets(us_);
    std::vector<OffsetOwed> owed;
    owed.swap(off_owed_);
    for (const OffsetOwed& o : owed)
        for (bool unit : {false, true})
            if (o.in & (unit ? kInUnit : kInCard))
                log_offset(unit, o.id, lyric_offset(o.id), o.by);
}

Marks::Wrote Marks::save_history(MarkSet& s)
{
    const std::string& dir = dir_at(s);
    if (!persist_ || dir.empty() || s.ro[0])
        return {};
    std::vector<uint8_t> body;
    for (uint64_t id : s.history) {
        put(body, id);
        if (s.unit) {
            auto it = s.order.find(order_key(kPlayed, id));
            put(body, it == s.order.end() ? 0u : it->second);
        }
    }
    Wrote w = write(dir + "/" + kHistFile,
                    frame(s.unit ? kUnitHistMagic : kHistMagic, (uint32_t)s.history.size(), body));
    if (!s.unit)
        save_order();
    return w;
}

void Marks::load_plays()
{
    std::vector<uint8_t> in;
    uint32_t n;
    const uint8_t* body;
    const std::string& dir = dir_at(home());
    const std::vector<uint64_t>& heard = history();
    plays_.clear();
    if (!dir.empty() && read_file(dir + "/" + kPlaysFile, in, 16 + kPlaysCap * 8) &&
        unframe(in, kPlaysMagic, 8, n, body)) {
        plays_.resize(n);
        if (n)
            memcpy(plays_.data(), body, (size_t)n * 8);
    } else if (!heard.empty()) {
        plays_.assign(heard.begin(), heard.begin() + (ptrdiff_t)std::min(heard.size(), kPlaysCap));
    }
    plays_rev_++;
}

void Marks::move_plays(const IdMoves& moves)
{
    std::unordered_map<uint64_t, uint64_t> moved(moves.begin(), moves.end());
    bool any = false;
    for (uint64_t& id : plays_)
        if (auto it = moved.find(id); it != moved.end() && it->second != id) {
            id = it->second;
            any = true;
        }
    if (!any)
        return;
    plays_rev_++;
    save_plays();
}

void Marks::save_plays()
{
    const std::string& dir = dir_at(home());
    if (!persist_ || dir.empty())
        return;
    std::vector<uint8_t> body(plays_.size() * 8);
    if (!body.empty())
        memcpy(body.data(), plays_.data(), body.size());
    persist_->write(dir + "/" + kPlaysFile, frame(kPlaysMagic, (uint32_t)plays_.size(), body), "", board::kDataMode);
}

std::vector<uint8_t> Marks::pins_bytes() const
{
    std::vector<uint8_t> body;
    for (const Pin& p : cs_.pins) {
        body.push_back((uint8_t)p.kind);
        put(body, p.key);
    }
    return frame(kPinsMagic, (uint32_t)cs_.pins.size(), body);
}

std::vector<uint8_t> Marks::offsets_bytes(const MarkSet& s) const
{
    std::vector<uint8_t> body;
    for (const auto& e : s.offsets) {
        put(body, e.first);
        put(body, e.second);
    }
    return frame(kLyrOffMagic, (uint32_t)s.offsets.size(), body);
}

Marks::Wrote Marks::save_pins(MarkSet& s)
{
    if (s.unit) {
        if (!persist_ || unit_dir_.empty() || s.ro[1])
            return {};
        std::vector<uint8_t> body;
        for (const Pin& p : s.pins) {
            auto it = s.order.find(order_key((uint8_t)p.kind, p.key));
            body.push_back((uint8_t)p.kind);
            put(body, p.key);
            put(body, it == s.order.end() ? 0u : it->second);
        }
        return write(unit_dir_ + "/" + kMarkFiles[0], frame(kUnitPinsMagic, (uint32_t)s.pins.size(), body));
    }
    if (!persist_ || dir_.empty() || replaying_)
        return {};
    unit_ok_[0] = true;
    std::vector<uint8_t> b = pins_bytes();
    card_put(0, b);
    Wrote w = write(dir_ + "/" + kMarkFiles[0], std::move(b));
    save_order();
    return w;
}

Marks::Wrote Marks::save_offsets(MarkSet& s)
{
    if (s.unit) {
        s.off_dirty = false;
        if (persist_ && !unit_dir_.empty() && !s.ro[2])
            return write(unit_dir_ + "/" + kMarkFiles[1], offsets_bytes(s));
        return {};
    }
    if (replaying_)
        return {};
    s.off_dirty = false;
    if (!persist_ || dir_.empty())
        return {};
    unit_ok_[1] = true;
    std::vector<uint8_t> b = offsets_bytes(s);
    card_put(1, b);
    return write(dir_ + "/" + kMarkFiles[1], std::move(b));
}

void Marks::card_put(size_t i, const std::vector<uint8_t>& b)
{
    if (!persist_ || root_.empty() || dir_.empty() || unit_only_ || card_keep_[i] || !card_ || !unit_ok_[i])
        return;
    std::string path = root_ + "/" + kCardDir + "/" + kMarksDir + "/" + kMarkFiles[i], seen = dir_ + "/" + kMarksSeen;
    ChgLog* log = log_;
    uint64_t card = card_;
    persist_->call(
        path,
        [path, seen, i, b, log, card] {
            if (!log || log->card() != card || access(dir_of(dir_of(path)).c_str(), F_OK) != 0)
                return;
            errno = 0;
            if (mkdirs(dir_of(path)) && write_atomic(path, b.data(), b.size(), "", 0644, WriteForm::Synced))
                seen_put(seen, i, crc32(b.data(), b.size()));
            else if (errno != EROFS)
                fprintf(stderr, "funeos: marks: %s not written: %s\n", path.c_str(), strerror(errno ? errno : EIO));
        },
        {}, false);
}

void Marks::merge_card()
{
    for (bool& k : card_keep_)
        k = true;
    finds_[0] = Finds{};
    card_gen_++;
    verbs_.clear();
    reading_ = false;
    if (root_.empty() || dir_.empty() || !persist_ || !card_)
        return;
    reading_ = true;
    auto r = std::make_shared<CardRead>();
    r->card = card_;
    r->gen = card_gen_;
    std::string cdir = root_ + "/" + kCardDir + "/" + kMarksDir, seen = dir_ + "/" + kMarksSeen;
    ChgLog* log = log_;
    persist_->call(
        cdir + "/" + kMarkFiles[0],
        [r, cdir, seen, log, box = box_] {
            struct statvfs vs;
            r->ro = statvfs(dir_of(dir_of(cdir)).c_str(), &vs) == 0 && (vs.f_flag & ST_RDONLY);
            if (!log || log->card() != r->card) {
                r->card = 0;
            } else if (!r->ro) {
                MarksSeen m = seen_read(seen);
                for (size_t i = 0; i < kMarkKinds; i++) {
                    r->has[i] = m.has[i];
                    r->crc[i] = m.crc[i];
                    std::string path = cdir + "/" + kMarkFiles[i];
                    struct stat st;
                    if (stat(path.c_str(), &st) == 0 && (uint64_t)st.st_size > kMarkCaps[i])
                        continue;
                    errno = 0;
                    bool got = read_file(path, r->bytes[i], kMarkCaps[i]);
                    r->got[i] = got ? 1 : errno == ENOENT || errno == ENOTDIR ? 0 : -1;
                }
                int err = 0;
                r->books_at = (uint8_t)(r->got[2] > 0
                                            ? read_books(cdir + "/" + kBooksFile, r->books, r->save, r->repeat, err)
                                            : BooksAt::Absent);
            }
            std::lock_guard<std::mutex> l(box->mu);
            box->read = r;
        },
        [r, box = box_] {
            r->card = 0;
            std::lock_guard<std::mutex> l(box->mu);
            box->read = r;
        },
        false);
}

bool Marks::unnamed() const { return log_ && !dir_.empty() && named_ != log_->named(); }

void Marks::card_named()
{
    named_ = log_->named();
    uint64_t card = log_->card(dir_);
    if (!card || card == card_)
        return;
    card_ = card;
    merge_card();
}

void Marks::poll()
{
    std::shared_ptr<CardRead> r;
    {
        std::lock_guard<std::mutex> l(box_->mu);
        r.swap(box_->read);
    }
    if (r && r->gen == card_gen_)
        merge_apply(*r);
    maybe_finds();
}

void Marks::merge_apply(const CardRead& r)
{
    std::vector<std::function<void()>> verbs;
    verbs.swap(verbs_);
    reading_ = false;
    if (!r.card || r.card != card_ || r.ro)
        return;
    std::string cdir = root_ + "/" + kCardDir + "/" + kMarksDir, seen = dir_ + "/" + kMarksSeen;
    std::vector<uint8_t> ub[kMarkKinds] = {pins_bytes(), offsets_bytes(cs_), books_bytes(cs_)};
    const std::vector<uint8_t>* cb = r.bytes;
    int got[kMarkKinds];
    bool card_moved[kMarkKinds], unit_moved[kMarkKinds];
    for (size_t i = 0; i < kMarkKinds; i++) {
        got[i] = r.got[i];
        card_keep_[i] = got[i] < 0;
        card_moved[i] = !r.has[i] || r.crc[i] != crc32(cb[i].data(), cb[i].size());
        unit_moved[i] = !r.has[i] || r.crc[i] != crc32(ub[i].data(), ub[i].size());
        if (got[i] < 0)
            fprintf(stderr, "funeos: marks: %s/%s not read, the card copy is left as it is\n", cdir.c_str(),
                    kMarkFiles[i]);
    }
    auto newer = [&](size_t i, const char* magic) {
        return cb[i].size() >= 8 && memcmp(cb[i].data(), magic, 6) == 0 && cb[i][6] != (uint8_t)magic[6];
    };
    std::vector<Pin> pins;
    if (got[0] > 0 && parse_pins(cb[0], pins)) {
        if (!unit_ok_[0]) {
            card_moved[0] = true;
            unit_moved[0] = false;
        }
        if (card_moved[0] && unit_moved[0])
            for (const Pin& p : cs_.pins)
                if (std::find(pins.begin(), pins.end(), p) == pins.end()) {
                    pins.push_back(p);
                    log_pin(false, p.kind, p.key, true);
                }
        if (card_moved[0])
            cs_.pins.swap(pins);
    } else if (got[0] > 0 && newer(0, kPinsMagic)) {
        card_keep_[0] = true;
    } else if (got[0] > 0) {
        got[0] = 0;
    }
    std::vector<std::pair<uint64_t, int32_t>> offs;
    if (got[1] > 0 && parse_offsets(cb[1], offs)) {
        if (!unit_ok_[1]) {
            card_moved[1] = true;
            unit_moved[1] = false;
        }
        if (card_moved[1] && unit_moved[1])
            for (const auto& e : cs_.offsets)
                if (std::none_of(offs.begin(), offs.end(), [&e](const auto& o) { return o.first == e.first; })) {
                    offs.push_back(e);
                    log_offset(false, e.first, e.second);
                }
        if (card_moved[1])
            cs_.offsets.swap(offs);
    } else if (got[1] > 0 && newer(1, kLyrOffMagic)) {
        card_keep_[1] = true;
    } else if (got[1] > 0) {
        got[1] = 0;
    }
    BooksAt at = (BooksAt)r.books_at;
    if (at == BooksAt::Newer || at == BooksAt::Unread)
        card_keep_[2] = true;
    if (at == BooksAt::Ok && !unit_ok_[2]) {
        card_moved[2] = true;
        unit_moved[2] = false;
    }
    if (at == BooksAt::Ok && card_moved[2]) {
        std::vector<BookSpot> books = r.books;
        for (const BookSpot& u : unit_moved[2] && !cs_.books_unread ? cs_.books : std::vector<BookSpot>()) {
            auto c = std::lower_bound(books.begin(), books.end(), u.key,
                                      [](const BookSpot& x, uint64_t k) { return x.key < k; });
            if (c != books.end() && c->key == u.key && (!u.paused || (c->paused && u.paused <= c->paused)))
                continue;
            if (c != books.end() && c->key == u.key)
                *c = u;
            else
                books.insert(c, u);
            log_book(false, u);
        }
        cs_.books.swap(books);
        cs_.save = std::max(cs_.save, r.save);
        cs_.repeat = r.repeat;
    } else if (at == BooksAt::Bad) {
        got[2] = 0;
    }
    replaying_ = true;
    for (const auto& f : verbs)
        f();
    replaying_ = false;
    for (size_t i = 0; i < kMarkKinds; i++)
        if (got[i] > 0 && card_moved[i] && !unit_moved[i] && (i != 2 || at == BooksAt::Ok))
            unit_ok_[i] = true;
    std::vector<uint8_t> now[kMarkKinds] = {pins_bytes(), offsets_bytes(cs_), books_bytes(cs_)};
    ChgLog* log = log_;
    uint64_t card = card_;
    for (size_t i = 0; i < kMarkKinds; i++) {
        bool empty = now[i].size() <= 16 || (i == 2 && cs_.books.empty() && !cs_.repeat);
        if (now[i] != ub[i] && (i != 2 || !cs_.books_ro))
            persist_->write(dir_ + "/" + kMarkFiles[i], now[i], "", board::kDataMode);
        if (card_keep_[i] || (got[i] <= 0 && empty))
            continue;
        if (got[i] <= 0 || now[i] != cb[i])
            card_put(i, now[i]);
        else if (card_moved[i])
            persist_->call(cdir + "/" + kMarkFiles[i],
                           [seen, i, c = crc32(cb[i].data(), cb[i].size()), log, card] {
                               if (log && log->card() == card)
                                   seen_put(seen, i, c);
                           },
                           {}, false);
    }
    if (now[0] != ub[0])
        save_order();
    join_history();
    join_pins();
    join_offsets();
    rev_++;
    off_rev_++;
    finds_[0].due = true;
    finds_[0].id = card_;
}

void Marks::maybe_finds()
{
    maybe_finds(false);
    if (two())
        maybe_finds(true);
}

void Marks::maybe_finds(bool unit)
{
    Finds& f = finds_[unit];
    if (f.ran) {
        int v = f.ran->load();
        if (!v)
            return;
        f.ran.reset();
        if (v == 1)
            f.due = false;
        else
            f.wait = true;
    }
    if (!log_)
        return;
    uint64_t id = unit ? log_->area() : log_->card();
    uint32_t open = log_->opened();
    if (unit && id && f.id != id) {
        f = Finds{};
        f.id = id;
        f.due = true;
    }
    if (!f.due && id && f.id == id && f.at != open) {
        f.due = log_->wants_marks(id);
        f.at = open;
    }
    if (!f.due || !snap_ || (unit ? snap_->tracks() <= area_at() : !area_at()) || (f.wait && open == f.at) || !id || id != f.id)
        return;
    f.wait = false;
    marks_finds(unit);
}

void Marks::marks_finds(bool unit)
{
    ChgLog* log = log_;
    Finds& f = finds_[unit];
    uint64_t card = f.id;
    const MarkSet& set = unit ? us_ : cs_;
    std::shared_ptr<const Snapshot> s = snap_;
    std::vector<Pin> pins = set.pins;
    std::vector<std::pair<uint64_t, int32_t>> offsets = set.offsets;
    std::vector<BookSpot> books = sync_books_ ? set.books : std::vector<BookSpot>();
    bool with_books = sync_books_ && !set.books_unread && !set.books_ro;
    std::vector<TextSpot> reads = with_books && !set.reads_ro ? set.reads : std::vector<TextSpot>();
    bool with_pins = unit ? !set.ro[1] : unit_ok_[0] || !(card_keep_[0] || unit_bad_[0]);
    bool with_offsets = unit ? !set.ro[2] : unit_ok_[1] || !(card_keep_[1] || unit_bad_[1]);
    uint32_t split = two() ? area_at() : s->tracks();
    auto ran = std::make_shared<std::atomic<int>>(0);
    f.ran = ran;
    f.at = log_->opened();
    persist_->call([log, s, card, unit, pins, offsets, books, reads, root = root_at(unit), with_books, with_pins,
                     with_offsets, split, ran] {
        if (!log->findable(card)) {
            ran->store(2);
            return;
        }
        std::unordered_map<uint64_t, uint32_t> albums;
        std::unordered_set<uint64_t> own;
        for (uint32_t a = 0; a < s->albums(); a++) {
            albums.emplace(album_key(*s, a), a);
            const LibAlbum& al = s->album(a);
            for (uint32_t j = 0; j < al.count; j++)
                if ((s->album_track(al.first + j) >= split) == unit) {
                    own.insert(album_key(*s, a));
                    break;
                }
        }
        auto name_of = [&](Kind k, uint64_t key) {
            if (k != Kind::Album)
                return mark_name(*s, k, key);
            auto it = albums.find(key);
            return it == albums.end() ? std::string() : album_name(*s, it->second);
        };
        LogProv pv;
        auto pass = [&](LogKind kind, std::vector<std::pair<uint64_t, LogItem>> want) {
            bool clean = true;
            auto note = [&clean](LogPut p) {
                if (p == LogPut::Full || p == LogPut::NotReady)
                    clean = false;
            };
            std::unordered_map<uint64_t, size_t> at;
            for (size_t i = 0; i < want.size(); i++)
                at[want[i].first] = i;
            std::vector<uint8_t> seen(want.size(), 0);
            std::vector<LogRec> left;
            std::vector<Kind> kinds;
            std::vector<std::string> names;
            bool ok = log->scan(card, kind, [&](const LogRec& x) {
                auto it = at.find(x.key);
                if (it != at.end()) {
                    seen[it->second] = 1;
                    note(log->found(card, kind, x.key, want[it->second].second, pv, &x));
                    return true;
                }
                LogEntry e;
                if (kind == LogKind::Pin && !x.tomb && log_parse(x.entry, e) && !(e.item.flags & kLogGone) &&
                    e.item.value.size() == 1) {
                    left.push_back(x);
                    kinds.push_back((Kind)e.item.value[0]);
                    names.push_back(unit && kinds.back() == Kind::Song ? log_view(e.item.name) : e.item.name);
                }
                return true;
            });
            std::vector<std::string> songs;
            for (size_t i = 0; i < left.size(); i++)
                if (kinds[i] == Kind::Song)
                    songs.push_back(names[i]);
            std::vector<uint64_t> ids = songs.empty() ? std::vector<uint64_t>() : track_of(*s, songs);
            LogItem gone;
            gone.flags = kLogGone;
            for (size_t i = 0, j = 0; ok && i < left.size(); i++) {
                bool named = kinds[i] == Kind::Song    ? ids[j++] != 0
                             : kinds[i] == Kind::Album ? own.count(hash64(names[i])) ||
                                                             own.count(hash64(log_view_album(names[i])))
                                                       : !name_of(kinds[i], hash64(names[i])).empty();
                if (named)
                    note(log->found(card, kind, left[i].key, gone, pv, &left[i]));
            }
            for (size_t i = 0; ok && i < want.size(); i++)
                if (!seen[i])
                    note(log->found(card, kind, want[i].first, want[i].second, pv));
            if (ok && clean)
                log->walked(card, kind);
        };
        std::vector<std::pair<uint64_t, LogItem>> want;
        for (const Pin& p : pins) {
            std::string name = name_of(p.kind, p.key);
            if (name.empty() || elsewhere(name, p.kind, unit))
                continue;
            name = log_rel(name);
            LogItem it;
            it.name = name;
            it.value = std::string(1, (char)p.kind);
            want.push_back({hash64(name), it});
        }
        if (with_pins)
            pass(LogKind::Pin, std::move(want));
        else
            log->skipped(card, LogKind::Pin);
        want.clear();
        std::vector<uint64_t> ids;
        for (const auto& e : offsets)
            ids.push_back(e.first);
        std::vector<std::string> names = path_of(*s, ids);
        for (size_t i = 0; i < offsets.size(); i++) {
            if (names[i].empty() || elsewhere(names[i], Kind::Song, unit))
                continue;
            names[i] = log_rel(names[i]);
            LogItem it;
            it.name = names[i];
            it.value = le_text(offsets[i].second);
            want.push_back({hash64(names[i]), it});
        }
        if (with_offsets)
            pass(LogKind::Offset, std::move(want));
        else
            log->skipped(card, LogKind::Offset);
        if (!with_books)
            log->skipped(card, LogKind::Book);
        if (with_books) {
            want.clear();
            for (const BookSpot& b : books) {
                auto it = albums.find(b.key);
                std::string name = it == albums.end() ? std::string() : album_name(*s, it->second);
                if (name.empty() || elsewhere(name, Kind::Album, unit))
                    continue;
                name = log_rel(name);
                LogItem li;
                li.name = name;
                li.value = book_value(*s, b, it->second);
                if (!no_file(b, li.value))
                    want.push_back({hash64(name), li});
            }
            std::unordered_map<uint64_t, std::string> files;
            if (!reads.empty())
                files = text_names(*log, card, root);
            for (const TextSpot& t : reads) {
                auto n = files.find(t.path);
                if (n == files.end())
                    continue;
                LogItem li;
                li.name = n->second;
                li.value = text_value(t);
                want.push_back({hash64(li.name), li});
            }
            pass(LogKind::Book, std::move(want));
        }
        ran->store(1);
    });
}

struct Marks::Put {
    uint64_t scope = 0;
    LogEntry entry;
    bool own = false;
};

void Marks::later(ChgLog& log, const MarksIn& in, std::unordered_set<uint64_t>& out)
{
    for (const MarkIn& m : in.marks)
        for (uint64_t scope : {log.card(), log.area()}) {
            bool plays = in.kind == LogKind::History;
            uint64_t key = plays ? hash64(m.entry.item.name, scope) : m.entry.key;
            RowHad theirs{key, m.entry.hlc, m.entry.origin};
            if (scope && mine_later(log, plays ? 0 : scope, in.kind, key, theirs, m.own, in.seen))
                out.insert(m.entry.key);
        }
}

struct Marks::Was {
    LogKind kind = LogKind::Pin;
    uint32_t touch = 0;
    std::vector<Pin> pins[2];
    std::vector<std::pair<uint64_t, int32_t>> offsets[2];
    std::vector<BookSpot> books[2];
    std::vector<TextSpot> reads[2];
    std::vector<uint64_t> history[2];
    bool list[2] = {}, spots[2] = {}, text[2] = {};
};

std::vector<Marks::Wrote> Marks::save_taken(const Was& w)
{
    std::vector<Wrote> files;
    for (bool unit : {false, true}) {
        MarkSet& s = set_of(unit);
        if (w.list[unit])
            files.push_back(w.kind == LogKind::Pin      ? save_pins(s)
                            : w.kind == LogKind::Offset ? save_offsets(s)
                                                        : save_history(s));
        if (w.spots[unit])
            files.push_back(save_books(s));
        if (w.text[unit])
            files.push_back(save_reads(s));
    }
    return files;
}

bool Marks::back(const Was& w)
{
    if (touch_ != w.touch)
        return false;
    for (bool unit : {false, true}) {
        MarkSet& s = unit ? us_ : cs_;
        if (w.kind == LogKind::Pin)
            s.pins = w.pins[unit];
        else if (w.kind == LogKind::Offset)
            s.offsets = w.offsets[unit];
        else if (w.kind == LogKind::History)
            s.history = w.history[unit];
        else if (w.kind == LogKind::Book)
            std::tie(s.books, s.reads) = std::tie(w.books[unit], w.reads[unit]);
    }
    join_history();
    join_pins();
    join_offsets();
    rev_++;
    off_rev_++;
    return true;
}

struct Marks::Taking {
    MarksIn& in;
    size_t cap = 0, pins = 0;
    bool dirty[2] = {};
    std::vector<Put> puts;
};

const char* Marks::take_pin(Taking& t, const MarkIn& m, const std::vector<uint32_t>& albums)
{
    const LogItem& i = m.entry.item;
    if (i.value.size() != 1 || (uint8_t)i.value[0] > (uint8_t)Kind::Artist)
        return "not known here";
    Kind k = (Kind)i.value[0];
    bool on = !(i.flags & kLogGone);
    std::vector<std::pair<uint64_t, int>> at;
    if (k == Kind::Song) {
        at.push_back({hash64(m.area && two() ? log_view(i.name) : i.name), m.area && two() ? kInUnit : kInCard});
    } else if (k == Kind::Artist) {
        at.push_back({hash64(i.name), where(k, hash64(i.name))});
    } else {
        for (uint32_t a : albums)
            at.push_back({album_key(*snap_, a), where(k, album_key(*snap_, a))});
        if (at.empty())
            at.push_back({hash64(i.name), lone() ? kInUnit : kInCard});
    }
    size_t more = 0;
    for (const auto& x : at)
        for (bool unit : {false, true}) {
            if (!(x.second & (unit ? kInUnit : kInCard)))
                continue;
            const MarkSet& s = set_of(unit);
            if (!log_of(unit) || dir_at(s).empty())
                return "no storage";
            if (s.ro[1])
                return "not readable";
            more += on && std::find(s.pins.begin(), s.pins.end(), Pin{k, x.first}) == s.pins.end();
        }
    if (t.pins + more > t.cap)
        return "too many pins";
    for (const auto& x : at)
        for (bool unit : {false, true}) {
            if (!(x.second & (unit ? kInUnit : kInCard)))
                continue;
            MarkSet& s = set_of(unit);
            auto p = std::find(s.pins.begin(), s.pins.end(), Pin{k, x.first});
            if (on && p == s.pins.end()) {
                s.pins.push_back({k, x.first});
                number(s, (uint8_t)k, x.first);
                t.pins++;
            } else if (!on && p != s.pins.end()) {
                s.pins.erase(p);
            }
            t.dirty[unit] = true;
            t.puts.push_back({log_of(unit), m.entry, m.own});
        }
    return nullptr;
}

const char* Marks::take_offset(Taking& t, const MarkIn& m)
{
    const LogItem& i = m.entry.item;
    bool on = !(i.flags & kLogGone), unit = m.area && two();
    int32_t ms = on && i.value.size() == sizeof ms ? from_le<int32_t>(i.value, 0) : 0;
    if (on && (!ms || ms > kLyrOffsetMax || ms < -kLyrOffsetMax))
        return "not known here";
    MarkSet& s = set_of(unit);
    if (!log_of(unit) || dir_at(s).empty())
        return "no storage";
    if (s.ro[2])
        return "not readable";
    edit_offset(s, hash64(unit ? log_view(i.name) : i.name), ms);
    t.dirty[unit] = true;
    t.puts.push_back({log_of(unit), m.entry, m.own});
    return nullptr;
}

const char* Marks::take_book(Taking& t, const MarkIn& m, const std::vector<uint32_t>& albums)
{
    const LogItem& i = m.entry.item;
    bool on = !(i.flags & kLogGone);
    std::string head, file;
    if (on && !book_split(i.value, head, file))
        return "not known here";
    if (on && !albums.empty() && !m.here)
        return "song not here";
    BookSpot b;
    if (on) {
        size_t at = 0;
        auto get = [&head, &at](auto& v) {
            v = from_le<std::remove_reference_t<decltype(v)>>(head, at);
            at += sizeof v;
        };
        get(b.name);
        get(b.size);
        get(b.mtime);
        get(b.base);
        get(b.file_ms);
        get(b.book_ms);
        get(b.speed);
        get(b.flags);
        get(b.paused);
        b.path = file.empty() ? 0 : hash64(m.area && two() ? log_view(file) : file);
        if (b.speed < fa::kStretchMin || b.speed > fa::kStretchMax)
            return "not known here";
    }
    std::vector<std::pair<uint64_t, int>> at;
    for (uint32_t a : albums)
        at.push_back({album_key(*snap_, a), where(Kind::Album, album_key(*snap_, a))});
    if (at.empty())
        at.push_back({hash64(i.name), lone() ? kInUnit : kInCard});
    for (int pass = 0; pass < 2; pass++)
        for (const auto& x : at)
            for (bool unit : {false, true}) {
                if (!(x.second & (unit ? kInUnit : kInCard)))
                    continue;
                MarkSet& s = set_of(unit);
                const BookSpot* was = find_in(s.books, x.first);
                if (!pass) {
                    if (!log_of(unit) || dir_at(s).empty())
                        return "no storage";
                    if (s.books_ro)
                        return "not readable";
                    if (on && !t.in.losses && was && b.paused && was->paused > b.paused)
                        return "changed";
                    continue;
                }
                if (on) {
                    b.key = x.first;
                    b.seq = std::min(s.save + 1, kSaveMax);
                    put_spot(s, b);
                } else if (was) {
                    s.books.erase(s.books.begin() + (was - s.books.data()));
                }
                t.dirty[unit] = true;
                t.puts.push_back({log_of(unit), m.entry, m.own});
            }
    return nullptr;
}

const char* Marks::take_text(Taking& t, const MarkIn& m)
{
    const LogItem& i = m.entry.item;
    bool on = !(i.flags & kLogGone), unit = m.area && two();
    if (on && i.value.size() != kTextPlace)
        return "not known here";
    MarkSet& s = set_of(unit);
    if (!log_of(unit) || dir_at(s).empty() || root_at(unit).empty())
        return "no storage";
    if (s.reads_ro)
        return "not readable";
    TextSpot x;
    x.path = hash64(root_at(unit) + "/" + i.name);
    if (on) {
        x.key = from_le<uint64_t>(i.value, 0);
        x.spine = from_le<uint32_t>(i.value, 8);
        x.src = from_le<uint32_t>(i.value, 12);
        x.flags = from_le<uint8_t>(i.value, 16);
        x.read = from_le<int64_t>(i.value, 17);
        if (x.spine >= kSpineMax || x.src > kXhtmlMax)
            return "not known here";
        if (!x.key)
            x.key = x.path;
        const TextSpot* was = find_in(s.reads, x.key);
        if (was && !t.in.losses && x.read && was->read > x.read)
            return "changed";
        put_text(s, x);
    } else {
        s.reads.erase(std::remove_if(s.reads.begin(), s.reads.end(),
                                     [&x](const TextSpot& r) { return r.path == x.path; }),
                      s.reads.end());
    }
    t.dirty[unit] = true;
    t.puts.push_back({log_of(unit), m.entry, m.own});
    return nullptr;
}

void Marks::take_history(Taking& t)
{
    struct Song {
        uint64_t id = 0, stamp = 0;
    };
    std::unordered_set<uint64_t> here;
    for (const MarkIn& m : t.in.marks)
        here.insert(hash64(m.area && two() ? log_view(m.entry.item.name) : m.entry.item.name));
    std::unordered_set<uint64_t> want = std::exchange(here, {});
    for (uint32_t i = 0; i < snap_->tracks(); i++)
        if (want.count(snap_->track(i).id))
            here.insert(snap_->track(i).id);
    for (bool unit : {false, true}) {
        if (unit && !two())
            continue;
        MarkSet& s = set_of(unit);
        std::vector<Song> in;
        for (const MarkIn& m : t.in.marks) {
            const LogItem& i = m.entry.item;
            if ((m.area && two()) != unit)
                continue;
            uint64_t card = log_of(unit), id = hash64(unit ? log_view(i.name) : i.name);
            const char* why = !card || dir_at(s).empty() ? "no storage" : s.ro[0] ? "not readable" : nullptr;
            if (why) {
                t.in.took.no.push_back({i.name, why});
                t.in.took.unfit.push_back(m.entry.key);
                continue;
            }
            Put p{0, m.entry, m.own};
            p.entry.key = hash64(i.name, card);
            p.entry.item.value = le_text(card);
            t.puts.push_back(std::move(p));
            auto had = std::find(s.history.begin(), s.history.end(), id);
            if (i.flags & kLogGone && had != s.history.end()) {
                s.history.erase(had);
                t.dirty[unit] = true;
            } else if (!(i.flags & kLogGone) && had == s.history.end() && here.count(id)) {
                in.push_back({id, m.entry.hlc});
                t.dirty[unit] = true;
            }
        }
        if (in.empty())
            continue;
        std::stable_sort(in.begin(), in.end(), [](const Song& a, const Song& b) { return a.stamp > b.stamp; });
        std::vector<std::string> names = path_of(*snap_, s.history);
        std::vector<Song> mine(s.history.size());
        uint64_t low = 0;
        for (size_t j = mine.size(); j-- > 0;) {
            uint64_t key = hash64(log_rel(names[j]));
            auto h = std::lower_bound(t.in.had.begin(), t.in.had.end(), key,
                                      [](const RowHad& x, uint64_t k) { return x.key < k; });
            if (h != t.in.had.end() && h->key == key)
                low = std::max(low, h->stamp);
            mine[j] = {s.history[j], low};
        }
        std::vector<uint64_t> out;
        size_t a = 0, b = 0;
        while (out.size() < kHistCap && (a < mine.size() || b < in.size())) {
            bool old = b == in.size() || (a < mine.size() && mine[a].stamp >= in[b].stamp);
            out.push_back(old ? mine[a++].id : in[b++].id);
        }
        uint32_t n = 0;
        for (size_t j = out.size(); two() && j-- > 0;) {
            auto [o, fresh] = s.order.emplace(order_key(kPlayed, out[j]), n);
            if (!fresh)
                n = o->second = std::max(n, o->second);
        }
        s.history = std::move(out);
    }
}

bool Marks::take(const std::shared_ptr<MarksIn>& in, size_t cap, std::string& why)
{
    if (!persist_ || !log_ || !snap_) {
        why = persist_ && log_ ? "in use" : "not written";
        return false;
    }
    if (reading_)
        return false;
    flush();
    if (!take_looked(*persist_, in->look, touch_, [log = log_, in](TakeLook& l) { later(*log, *in, l.later); }))
        return false;
    const std::unordered_set<uint64_t>& newer = in->look->later;
    in->marks.erase(std::remove_if(in->marks.begin(), in->marks.end(),
                                   [&](const MarkIn& m) {
                                       if (!newer.count(m.entry.key))
                                           return false;
                                       in->took.no.push_back({m.entry.item.name, "changed"});
                                       return true;
                                   }),
                    in->marks.end());
    size_t before = in->took.no.size();
    auto had = std::make_shared<Was>();
    had->kind = in->kind;
    had->touch = touch_;
    for (bool unit : {false, true}) {
        const MarkSet& s = unit ? us_ : cs_;
        if (in->kind == LogKind::Pin)
            had->pins[unit] = s.pins;
        else if (in->kind == LogKind::Offset)
            had->offsets[unit] = s.offsets;
        else if (in->kind == LogKind::History)
            had->history[unit] = s.history;
        else
            std::tie(had->books[unit], had->reads[unit]) = std::tie(s.books, s.reads);
    }
    Taking t{*in, cap, pins().size(), {}, {}};
    auto album = [&](const MarkIn& m) {
        const LogItem& i = m.entry.item;
        return i.name.find('\n') != std::string::npos &&
               (in->kind == LogKind::Book || (i.value.size() == 1 && (Kind)i.value[0] == Kind::Album));
    };
    std::unordered_map<uint64_t, std::vector<size_t>> want;
    for (size_t n = 0; n < in->marks.size(); n++)
        if (const std::string& name = in->marks[n].entry.item.name; album(in->marks[n])) {
            want[hash64(name)].push_back(n);
            if (std::string view = log_view_album(name); view != name)
                want[hash64(view)].push_back(n);
        }
    std::vector<std::vector<uint32_t>> albums(in->marks.size());
    for (uint32_t a = 0; !want.empty() && a < snap_->albums(); a++)
        if (auto it = want.find(album_key(*snap_, a)); it != want.end())
            for (size_t n : it->second)
                albums[n].push_back(a);
    bool text[2] = {}, spots[2] = {};
    if (in->kind == LogKind::History)
        take_history(t);
    for (size_t n = 0; in->kind != LogKind::History && n < in->marks.size(); n++) {
        const MarkIn& m = in->marks[n];
        bool words = in->kind == LogKind::Book && !album(m), was[2] = {t.dirty[0], t.dirty[1]};
        t.dirty[0] = t.dirty[1] = false;
        const char* no = in->kind == LogKind::Pin      ? take_pin(t, m, albums[n])
                         : in->kind == LogKind::Offset ? take_offset(t, m)
                         : words                       ? take_text(t, m)
                                                       : take_book(t, m, albums[n]);
        if (no)
            in->took.no.push_back({m.entry.item.name, no});
        if (no && strcmp(no, "changed") != 0)
            in->took.unfit.push_back(m.entry.key);
        for (int u = 0; u < 2; u++) {
            (words ? text : spots)[u] |= t.dirty[u];
            t.dirty[u] |= was[u];
        }
    }
    for (bool unit : {false, true}) {
        had->list[unit] = t.dirty[unit] && in->kind != LogKind::Book;
        had->spots[unit] = t.dirty[unit] && spots[unit];
        had->text[unit] = t.dirty[unit] && text[unit];
    }
    std::vector<Wrote> files = save_taken(*had);
    join_history();
    join_pins();
    if (in->kind == LogKind::Offset) {
        join_offsets();
        off_rev_++;
    }
    rev_++;
    in->took.end = [this, took = &in->took, had] {
        if (took->failed && back(*had))
            (void)save_taken(*had);
    };
    persist_->call([in, log = log_, before, files = std::move(files), puts = std::move(t.puts)] {
        Took& took = in->took;
        size_t refused = took.no.size() - before;
        const char* no = std::all_of(files.begin(), files.end(), there) ? nullptr : "not saved";
        LogProv pv;
        pv.by_kind = LogBy::Unit;
        for (const Put& p : puts) {
            if (no)
                break;
            LogItem it = p.entry.item;
            it.flags &= kLogGone;
            LogPut r = p.own ? log->change(p.scope, p.entry.kind, p.entry.key, it, pv)
                             : log->apply(p.scope, log_bytes(p.entry));
            if (r != LogPut::Stored && r != LogPut::Older)
                no = "not entered";
        }
        took.failed = no != nullptr;
        took.held = no && std::any_of(puts.begin(), puts.end(), [log](const Put& p) {
            return p.scope && p.scope != log->card() && p.scope != log->area();
        });
        if (no)
            took.no.push_back({"", no});
        else
            took.took = in->marks.size() - refused;
        took.done = true;
    });
    return true;
}

bool Marks::bring_back(const std::string& from, bool unit, size_t cap, uint32_t& n)
{
    if (!persist_ || !snap_ || reading_ || (unit && !two()) || dir_at(set_of(unit)).empty())
        return false;
    MarkSet& s = set_of(unit);
    auto done = [this, &from](size_t i, bool wrote, const Wrote& w) {
        persist_->call([path = from + "/" + kMarkOldFiles[i], wrote, w] {
            if (wrote && !there(w))
                return;
            if (unlink(path.c_str()) == 0)
                fsync_dir(dir_of(path));
            else if (errno != ENOENT)
                fprintf(stderr, "funeos: marks: %s not removed: %s\n", path.c_str(), strerror(errno));
        });
    };
    std::vector<uint8_t> in;
    std::vector<Pin> pins, fresh;
    uint32_t rows = 0;
    const uint8_t* body = nullptr;
    if (!s.ro[1] && read_file(from + "/" + kMarkOldFiles[0], in, kMarkCaps[0])) {
        if (unit && unframe(in, kUnitPinsMagic, kOrderRow, rows, body))
            for (uint32_t i = 0; i < rows; i++) {
                Pin p{(Kind)body[i * kOrderRow], 0};
                memcpy(&p.key, body + i * kOrderRow + 1, sizeof p.key);
                if (p.kind <= Kind::Artist)
                    pins.push_back(p);
            }
        else if (!unit)
            parse_pins(in, pins);
        bool full = false;
        for (const Pin& p : pins) {
            if (pinned(p.kind, p.key))
                continue;
            full = full || this->pins().size() + fresh.size() >= cap;
            if (!full)
                fresh.push_back(p);
        }
        for (const Pin& p : fresh) {
            s.pins.push_back(p);
            number(s, (uint8_t)p.kind, p.key);
            log_pin(unit, p.kind, p.key, true);
        }
        n += (uint32_t)fresh.size();
        Wrote w = fresh.empty() ? Wrote() : save_pins(s);
        if (!full)
            done(0, !fresh.empty(), w);
        else
            fprintf(stderr, "funeos: marks: quickplay is full, %zu pins brought back\n", fresh.size());
    }
    std::vector<std::pair<uint64_t, int32_t>> offsets;
    if (!s.ro[2] && read_file(from + "/" + kMarkOldFiles[1], in, kMarkCaps[1])) {
        bool any = false;
        parse_offsets(in, offsets);
        for (const auto& e : offsets) {
            if (!e.second || lyric_offset(e.first))
                continue;
            edit_offset(s, e.first, e.second);
            log_offset(unit, e.first, e.second);
            any = true;
            n++;
        }
        done(1, any, any ? save_offsets(s) : Wrote());
    }
    std::vector<BookSpot> books;
    uint32_t save = 0;
    uint8_t repeat = 0;
    int err = 0;
    if (!s.books_ro && read_books(from + "/" + kMarkOldFiles[2], books, save, repeat, err) == BooksAt::Ok) {
        bool any = false;
        for (BookSpot& b : books) {
            const BookSpot* was = find_in(s.books, b.key);
            if (!b.path || (was && was->path))
                continue;
            b.flags = (uint8_t)((b.flags & ~kBookPinned) | (was ? was->flags & kBookPinned : 0));
            b.seq = std::min(s.save + 1, kSaveMax);
            put_spot(s, b);
            log_book(unit, b);
            any = true;
            n++;
        }
        done(2, any, any ? save_books(s) : Wrote());
    }
    std::vector<TextSpot> reads, back;
    if (!s.reads_ro && read_reads(from + "/" + kMarkOldFiles[3], reads, err) == BooksAt::Ok) {
        for (const TextSpot& t : reads)
            if (!find_in(s.reads, t.key)) {
                put_text(s, t);
                back.push_back(t);
            }
        n += (uint32_t)back.size();
        bool any = !back.empty();
        done(3, any, any ? save_reads(s) : Wrote());
        log_texts(unit, std::move(back));
    }
    join_pins();
    join_offsets();
    rev_++;
    off_rev_++;
    return true;
}

std::vector<uint8_t> Marks::books_bytes(const MarkSet& s) const
{
    std::vector<uint8_t> out(kBooksMagic, kBooksMagic + 8);
    put(out, kBooksVersion);
    put(out, (uint32_t)s.books.size());
    put(out, s.save);
    out.push_back(s.repeat);
    for (const BookSpot& b : s.books) {
        put(out, b.key);
        put(out, b.name);
        put(out, b.path);
        put(out, b.size);
        put(out, b.mtime);
        put(out, b.base);
        put(out, b.file_ms);
        put(out, b.book_ms);
        put(out, b.speed);
        put(out, b.flags);
        put(out, b.paused);
        put(out, b.seq);
    }
    put(out, crc32(out.data(), out.size()));
    return out;
}

Marks::Wrote Marks::save_books(MarkSet& s)
{
    const std::string& dir = dir_at(s);
    if (!persist_ || dir.empty() || s.books_ro || (replaying_ && !s.unit))
        return {};
    std::vector<uint8_t> b = books_bytes(s);
    if (!s.unit) {
        unit_ok_[2] = true;
        card_put(2, b);
    }
    return write(dir + "/" + kBooksFile, std::move(b));
}

void Marks::set_through(const std::string& source)
{
    std::string& at = lone() ? us_.through : cs_.through;
    if (source == at)
        return;
    at = source;
    save_through();
}

void Marks::save_through()
{
    const MarkSet& s = home();
    const std::string& dir = dir_at(s);
    if (!persist_ || dir.empty())
        return;
    std::string line = s.through + "\n";
    persist_->write(dir + "/" + kThroughFile, std::vector<uint8_t>(line.begin(), line.end()), "", board::kDataMode);
}

}
