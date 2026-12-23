#include "marks.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../lib/cards.h"
#include "../lib/chglog.h"
#include "../lib/persist.h"
#include "../lib/util.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr size_t kOffCap = 4096;
constexpr const char* kThroughFile = "through.txt";
constexpr size_t kHistCap = (size_t)(tok::history_tableCap >> 16);
constexpr size_t kBooksHead = 21, kBookRec = 71, kBooksMax = kBooksHead + kBooksCap * kBookRec + 4;
constexpr uint32_t kSaveMax = 0x7fffffff;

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

std::vector<uint8_t> frame(const char* magic, uint32_t n, const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> out(magic, magic + 8);
    put(out, n);
    out.insert(out.end(), body.begin(), body.end());
    put(out, crc32(out.data(), out.size()));
    return out;
}

template <class T> void take(const uint8_t*& p, T& v)
{
    memcpy(&v, p, sizeof v);
    p += sizeof v;
}

enum class BooksAt : uint8_t { Ok, Bad, Newer, Absent, Unread };

void settle_books(std::vector<BookSpot>& books)
{
    std::sort(books.begin(), books.end(), [](const BookSpot& a, const BookSpot& b) {
        return a.key != b.key ? a.key < b.key : a.seq > b.seq;
    });
    books.erase(std::unique(books.begin(), books.end(),
                            [](const BookSpot& a, const BookSpot& b) { return a.key == b.key; }),
                books.end());
}

BooksAt read_books(const std::string& path, std::vector<BookSpot>& out, uint32_t& save, uint8_t& repeat, int& err)
{
    out.clear();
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
    uint32_t version, n, crc;
    if ((size_t)got != sizeof head || memcmp(head, kBooksMagic, 8) != 0)
        return BooksAt::Bad;
    memcpy(&version, head + 8, 4);
    if (version > kBooksVersion && version <= 0xff)
        return BooksAt::Newer;
    if (st.st_size > (off_t)kBooksMax)
        return BooksAt::Bad;
    std::vector<uint8_t> in;
    errno = 0;
    if (!read_file(path, in, kBooksMax)) {
        err = errno ? errno : EIO;
        return BooksAt::Unread;
    }
    if (in.size() < kBooksHead + 4 || memcmp(in.data(), kBooksMagic, 8) != 0)
        return BooksAt::Bad;
    memcpy(&crc, in.data() + in.size() - 4, 4);
    if (crc != crc32(in.data(), in.size() - 4))
        return BooksAt::Bad;
    memcpy(&n, in.data() + 12, 4);
    if (version != kBooksVersion || n > kBooksCap || in.size() != kBooksHead + (size_t)n * kBookRec + 4)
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
    settle_books(out);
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

bool keep_aside(Persist& p, const std::string& dir, std::string& name, int& err)
{
    std::string from = dir + "/" + kBooksFile, stamp = std::string(kBooksFile) + "." + std::to_string(card_stamp(dir));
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

bool unframe(const std::vector<uint8_t>& in, const char* magic, size_t rec, uint32_t& n, const uint8_t*& body)
{
    if (in.size() < 16 || memcmp(in.data(), magic, 8) != 0)
        return false;
    memcpy(&n, in.data() + 8, 4);
    if (n > (in.size() - 16) / rec || in.size() != 16 + (size_t)n * rec)
        return false;
    uint32_t crc;
    memcpy(&crc, in.data() + in.size() - 4, 4);
    if (crc != crc32(in.data(), in.size() - 4))
        return false;
    body = in.data() + 12;
    return true;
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
    return book_join(std::string(v.begin(), v.end()), file);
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

void Marks::attach_card(const std::string& dir)
{
    off_owed_.clear();
    unit_only_ = true;
    flush();
    unit_only_ = false;
    dir_ = dir;
    card_ = log_ ? log_->card() : 0;
    load();
}

void Marks::load()
{
    std::vector<uint8_t> in;
    uint32_t n;
    const uint8_t* body;
    history_.clear();
    pins_.clear();
    offsets_.clear();
    through_.clear();
    off_dirty_ = false;
    if (!dir_.empty() && read_file(dir_ + "/history.bin", in, 16 + kHistCap * 8) &&
        unframe(in, kHistMagic, 8, n, body)) {
        history_.resize(n);
        if (n)
            memcpy(history_.data(), body, (size_t)n * 8);
    }
    unit_ok_[0] = !dir_.empty() && read_file(dir_ + "/pins.bin", in, kMarkCaps[0]) && parse_pins(in, pins_);
    unit_ok_[1] = !dir_.empty() && read_file(dir_ + "/lyroff.bin", in, kMarkCaps[1]) && parse_offsets(in, offsets_);
    if (!dir_.empty() && read_file(dir_ + "/" + kThroughFile, in, 4096)) {
        through_.assign(in.begin(), in.end());
        size_t end = through_.find_first_of("\r\n");
        if (end != std::string::npos)
            through_.resize(end);
    }
    load_books();
    merge_card();
    rev_++;
    off_rev_++;
}

void Marks::load_books()
{
    books_.clear();
    books_save_ = 0;
    books_repeat_ = 0;
    books_ro_ = false;
    books_unread_ = false;
    rekey_seen_ = 0;
    if (dir_.empty())
        return;
    int err = 0;
    std::string kept;
    BooksAt at = read_books(dir_ + "/" + kBooksFile, books_, books_save_, books_repeat_, err);
    if (at == BooksAt::Bad && persist_ && keep_aside(*persist_, dir_, kept, err)) {
        fprintf(stderr, "funeos: %s/%s is bad, kept as %s, book spots start empty\n", dir_.c_str(), kBooksFile,
                kept.c_str());
    } else if (at == BooksAt::Bad && persist_) {
        books_ro_ = books_unread_ = true;
        fprintf(stderr, "funeos: %s/%s is bad, not kept aside: %s, no book spots loaded and nothing written over it\n",
                dir_.c_str(), kBooksFile, strerror(err));
    } else if (at == BooksAt::Bad) {
        books_ro_ = books_unread_ = true;
        fprintf(stderr, "funeos: %s/%s is bad, no book spots loaded and nothing written over it\n", dir_.c_str(),
                kBooksFile);
    } else if (at == BooksAt::Unread) {
        books_ro_ = books_unread_ = true;
        fprintf(stderr, "funeos: %s/%s: %s, no book spots loaded and nothing written over it\n", dir_.c_str(),
                kBooksFile, strerror(err));
    } else if (at == BooksAt::Newer) {
        books_ro_ = true;
        fprintf(stderr, "funeos: %s/%s is a newer version, book spots kept in memory only\n", dir_.c_str(),
                kBooksFile);
    }
}

BookSpot* Marks::find_book(uint64_t key)
{
    auto it = std::lower_bound(books_.begin(), books_.end(), key,
                               [](const BookSpot& b, uint64_t k) { return b.key < k; });
    return it != books_.end() && it->key == key ? &*it : nullptr;
}

const BookSpot* Marks::book(uint64_t key) const { return const_cast<Marks*>(this)->find_book(key); }

void Marks::set_book(BookSpot b, uint32_t save, LogBy by)
{
    if (reading_ && !replaying_)
        verbs_.push_back([this, b, save] { set_book(b, save); });
    b.seq = save;
    books_save_ = std::max(books_save_, save);
    if (BookSpot* was = find_book(b.key)) {
        b.flags = (uint8_t)((b.flags & ~kBookPinned) | (was->flags & kBookPinned));
        *was = b;
    } else {
        books_.insert(std::lower_bound(books_.begin(), books_.end(), b.key,
                                       [](const BookSpot& x, uint64_t k) { return x.key < k; }),
                      b);
        if (books_.size() > kBooksCap) {
            auto low = books_.end();
            for (auto it = books_.begin(); it != books_.end(); ++it)
                if (!(it->flags & kBookPinned) && (low == books_.end() || it->seq < low->seq))
                    low = it;
            if (low == books_.end())
                low = std::min_element(books_.begin(), books_.end(),
                                       [](const BookSpot& x, const BookSpot& y) { return x.seq < y.seq; });
            books_.erase(low);
        }
    }
    save_books();
    if (const BookSpot* kept = find_book(b.key))
        log_book(*kept, by);
}


void Marks::set_kept_repeat(uint8_t r, uint32_t save)
{
    if (r == books_repeat_)
        return;
    books_repeat_ = r;
    books_save_ = std::max(books_save_, save);
    save_books();
}

void Marks::pin_book(uint64_t key, uint64_t name, bool on, LogBy by)
{
    pin(Kind::Album, key, on, by);
    BookSpot* b = find_book(key);
    if (!b && !on)
        return;
    if (!b) {
        BookSpot n;
        n.key = key;
        n.name = name;
        n.flags = kBookPinned;
        set_book(n, books_save_, by);
        return;
    }
    uint8_t f = (uint8_t)(on ? b->flags | kBookPinned : b->flags & ~kBookPinned);
    if (f == b->flags)
        return;
    if (reading_ && !replaying_)
        verbs_.push_back([this, key, on] {
            if (BookSpot* x = find_book(key))
                x->flags = (uint8_t)(on ? x->flags | kBookPinned : x->flags & ~kBookPinned);
        });
    b->flags = f;
    save_books();
    log_book(*b, by);
}

bool Marks::books_owed() const
{
    return books_on() && std::any_of(books_.begin(), books_.end(), [this](const BookSpot& b) {
               return (b.flags & kBookPinned) && !pinned(Kind::Album, b.key);
           });
}

void Marks::repin_books(const Snapshot& s, size_t cap, const std::vector<Pin>& dormant)
{
    auto owed = [this](const BookSpot& b) { return (b.flags & kBookPinned) && !pinned(Kind::Album, b.key); };
    if (!books_owed())
        return;
    std::unordered_set<uint64_t> keys;
    for (uint32_t i = s.music_albums(); i < s.albums(); i++)
        keys.insert(album_key(s, s.album_order(i)));
    bool moved = false;
    size_t d = 0;
    for (const BookSpot& b : books_) {
        if (!owed(b) || !keys.count(b.key))
            continue;
        while (pins_.size() >= cap && d < dormant.size()) {
            auto it = std::find(pins_.begin(), pins_.end(), dormant[d++]);
            if (it != pins_.end()) {
                pins_.erase(it);
                moved = true;
            }
        }
        if (pins_.size() < cap) {
            pins_.push_back({Kind::Album, b.key});
            moved = true;
        }
    }
    if (!moved)
        return;
    rev_++;
    save_pins();
}

void Marks::rekey_books(const Snapshot& s, const Snapshot* was, const std::vector<std::string>& not_read)
{
    if (!books_on() || books_.empty() || s.music_albums() >= s.albums())
        return;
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
    for (const BookSpot& b : books_) {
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
    for (BookSpot& b : books_) {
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
        if (!held.count(k)) {
            open.push_back(a);
            sig.push_back(k);
        }
    std::sort(sig.begin(), sig.end());
    uint64_t seen = sig.empty() ? 0 : hash64(std::string((const char*)sig.data(), sig.size() * sizeof sig[0]));
    if (open.empty() || sig.size() == open.size() || seen == rekey_seen_) {
        rekey_seen_ = seen;
        if (named)
            save_books();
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
                    save_books();
                return;
            }
            last = s.track(t).path;
            std::vector<uint32_t>& at = files[{(uint64_t)pr.size, pr.mtime, hash64(base_of(pr.path))}];
            if (at.empty() || at.back() != a)
                at.push_back(a);
        }
    }
    rekey_seen_ = seen;
    std::unordered_set<uint32_t> taken;
    bool moved = false;
    for (int pass = 0; pass < 2; pass++)
        for (BookSpot& b : books_) {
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
            for (Pin& p : pins_)
                if (p.kind == Kind::Album && p.key == b.key)
                    p.key = k;
            b.key = k;
            b.name = book_name(s, hit);
            moved = true;
        }
    if (!moved) {
        if (named)
            save_books();
        return;
    }
    settle_books(books_);
    std::vector<Pin> kept;
    for (const Pin& p : pins_)
        if (std::find(kept.begin(), kept.end(), p) == kept.end())
            kept.push_back(p);
    pins_.swap(kept);
    rev_++;
    save_pins();
    save_books();
}

void Marks::played(uint64_t id)
{
    if (!history_.empty() && history_[0] == id)
        return;
    auto it = std::find(history_.begin(), history_.end(), id);
    if (it != history_.end())
        history_.erase(it);
    history_.insert(history_.begin(), id);
    if (history_.size() > kHistCap)
        history_.resize(kHistCap);
    rev_++;
    save_history();
    log_played(id);
}

void Marks::forget(uint64_t id)
{
    auto it = std::find(history_.begin(), history_.end(), id);
    if (it == history_.end())
        return;
    history_.erase(it);
    rev_++;
    save_history();
}

void Marks::clear_history()
{
    if (history_.empty())
        return;
    history_.clear();
    rev_++;
    save_history();
}

bool Marks::pinned(Kind k, uint64_t key) const { return std::find(pins_.begin(), pins_.end(), Pin{k, key}) != pins_.end(); }

void Marks::pin(Kind k, uint64_t key, bool on, LogBy by)
{
    if (reading_ && !replaying_)
        verbs_.push_back([this, k, key, on] { pin(k, key, on); });
    auto it = std::find(pins_.begin(), pins_.end(), Pin{k, key});
    if (on == (it != pins_.end()))
        return;
    if (on)
        pins_.push_back({k, key});
    else
        pins_.erase(it);
    rev_++;
    save_pins();
    log_pin(k, key, on, by);
}

void Marks::drop_pin(Kind k, uint64_t key)
{
    auto it = std::find(pins_.begin(), pins_.end(), Pin{k, key});
    if (it == pins_.end())
        return;
    pins_.erase(it);
    rev_++;
    save_pins();
}

void Marks::move_albums(const AlbumMoves& moves)
{
    bool moved = false, books = false;
    for (const auto& m : moves) {
        for (Pin& p : pins_)
            if (p.kind == Kind::Album && p.key == m.first) {
                p.key = m.second;
                moved = true;
            }
        for (BookSpot& b : books_)
            if (books_on() && b.key == m.first) {
                b.key = m.second;
                books = true;
            }
    }
    if (books) {
        settle_books(books_);
        save_books();
    }
    if (!moved)
        return;
    std::vector<Pin> kept;
    for (const Pin& p : pins_)
        if (std::find(kept.begin(), kept.end(), p) == kept.end())
            kept.push_back(p);
    pins_.swap(kept);
    rev_++;
    save_pins();
}

void Marks::move_ids(const IdMoves& moves)
{
    if (moves.empty())
        return;
    std::unordered_map<uint64_t, uint64_t> moved(moves.begin(), moves.end());
    auto to = [&](uint64_t id) {
        auto it = moved.find(id);
        return it == moved.end() ? id : it->second;
    };
    std::unordered_set<uint64_t> seen;
    std::vector<uint64_t> history;
    for (uint64_t was : history_) {
        uint64_t id = to(was);
        if (seen.insert(id).second)
            history.push_back(id);
    }
    std::set<std::pair<int, uint64_t>> held;
    std::vector<Pin> pins;
    for (Pin p : pins_) {
        if (p.kind == Kind::Song)
            p.key = to(p.key);
        if (held.insert({(int)p.kind, p.key}).second)
            pins.push_back(p);
    }
    seen.clear();
    std::vector<std::pair<uint64_t, int32_t>> offsets;
    for (const auto& e : offsets_) {
        uint64_t id = to(e.first);
        if (seen.insert(id).second)
            offsets.push_back({id, e.second});
    }
    if (history != history_) {
        history_.swap(history);
        rev_++;
        save_history();
    }
    if (pins != pins_) {
        pins_.swap(pins);
        rev_++;
        save_pins();
    }
    if (offsets != offsets_) {
        offsets_.swap(offsets);
        off_rev_++;
        save_offsets();
    }
}

void Marks::clear()
{
    history_.clear();
    pins_.clear();
    offsets_.clear();
    through_.clear();
    bool had = !books_.empty() || books_repeat_;
    books_.clear();
    books_repeat_ = 0;
    rev_++;
    off_rev_++;
    save_history();
    save_pins();
    save_offsets();
    save_through();
    if (had)
        save_books();
}

int32_t Marks::lyric_offset(uint64_t id) const
{
    for (const auto& e : offsets_)
        if (e.first == id)
            return e.second;
    return 0;
}

bool Marks::set_lyric_offset(uint64_t id, int32_t ms, bool save, LogBy by)
{
    if (reading_ && !replaying_)
        verbs_.push_back([this, id, ms] { set_lyric_offset(id, ms); });
    auto it = std::find_if(offsets_.begin(), offsets_.end(), [id](const auto& e) { return e.first == id; });
    if (it == offsets_.end() ? ms == 0 : it->second == ms)
        return false;
    if (it != offsets_.end())
        offsets_.erase(it);
    if (ms != 0)
        offsets_.push_back({id, ms});
    if (offsets_.size() > kOffCap)
        offsets_.erase(offsets_.begin());
    off_rev_++;
    if (save) {
        save_offsets();
        log_offset(id, ms, by);
    } else {
        off_dirty_ = true;
        auto o = std::find_if(off_owed_.begin(), off_owed_.end(), [id](const auto& e) { return e.first == id; });
        if (o != off_owed_.end())
            o->second = by;
        else
            off_owed_.push_back({id, by});
    }
    return true;
}

void Marks::log_pin(Kind k, uint64_t key, bool on, LogBy by)
{
    uint64_t card = log_ && !replaying_ ? log_->card() : 0;
    if (!card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, k, key, on, by] {
        std::string name = mark_name(*s, k, key);
        if (name.empty())
            return;
        LogItem it;
        it.flags = on ? 0 : kLogGone;
        it.name = name;
        it.value = std::string(1, (char)k);
        LogProv pv;
        pv.by_kind = by;
        log->change(card, LogKind::Pin, hash64(name), it, pv);
    });
}

void Marks::log_offset(uint64_t id, int32_t ms, LogBy by)
{
    uint64_t card = log_ && !replaying_ ? log_->card() : 0;
    if (!card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, id, ms, by] {
        std::string name = path_of(*s, {id})[0];
        if (name.empty())
            return;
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

void Marks::log_book(const BookSpot& b, LogBy by)
{
    uint64_t card = log_ && !replaying_ ? log_->card() : 0;
    if (!sync_books_ || !card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, b, by] {
        std::string name = mark_name(*s, Kind::Album, b.key);
        if (name.empty())
            return;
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
    uint64_t card = log_ ? log_->card() : 0;
    if (!sync_history_ || !card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    persist_->call([log, s, card, id] {
        std::string name = path_of(*s, {id})[0];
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

void Marks::set_synced(LogKind kind, bool on)
{
    if (kind != LogKind::Book && kind != LogKind::History)
        return;
    bool& sw = kind == LogKind::Book ? sync_books_ : sync_history_;
    bool was = sw;
    sw = on;
    uint64_t card = log_ ? log_->card() : 0;
    if (!on || was || !card || !persist_ || !snap_)
        return;
    ChgLog* log = log_;
    std::shared_ptr<const Snapshot> s = snap_;
    std::vector<BookSpot> books = kind == LogKind::Book ? books_ : std::vector<BookSpot>();
    std::vector<uint64_t> history = kind == LogKind::History ? history_ : std::vector<uint64_t>();
    persist_->call([log, s, card, books, history] {
        LogProv pv;
        pv.by_kind = LogBy::Unit;
        auto catch_up = [&](uint64_t scope, LogKind k, uint64_t key, LogItem it) {
            LogRec cur;
            LogEntry e;
            bool got = log->find(scope, k, key, cur);
            if (got && !cur.tomb && log_parse(cur.entry, e) && !(e.item.flags & kLogGone) &&
                e.item.value == it.value)
                return;
            it.flags = got ? 0 : kLogSeed;
            log->change(scope, k, key, it, pv);
        };
        std::unordered_map<uint64_t, uint32_t> albums;
        for (uint32_t a = 0; !books.empty() && a < s->albums(); a++)
            albums.emplace(album_key(*s, a), a);
        for (const BookSpot& b : books) {
            auto at = albums.find(b.key);
            if (at == albums.end())
                continue;
            std::string name = album_name(*s, at->second);
            if (name.empty())
                continue;
            LogItem it;
            it.name = name;
            it.value = book_value(*s, b, at->second);
            catch_up(card, LogKind::Book, hash64(name), it);
        }
        std::string ref = le_text(card);
        for (const std::string& name : path_of(*s, std::vector<uint64_t>(history.rbegin(), history.rend()))) {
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
    if (off_dirty_)
        save_offsets();
    std::vector<std::pair<uint64_t, LogBy>> owed;
    owed.swap(off_owed_);
    for (const auto& o : owed)
        log_offset(o.first, lyric_offset(o.first), o.second);
}

void Marks::save_history()
{
    if (!persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body(history_.size() * 8);
    if (!body.empty())
        memcpy(body.data(), history_.data(), body.size());
    persist_->write(dir_ + "/history.bin", frame(kHistMagic, (uint32_t)history_.size(), body), "", board::kDataMode);
}

std::vector<uint8_t> Marks::pins_bytes() const
{
    std::vector<uint8_t> body;
    for (const Pin& p : pins_) {
        body.push_back((uint8_t)p.kind);
        put(body, p.key);
    }
    return frame(kPinsMagic, (uint32_t)pins_.size(), body);
}

std::vector<uint8_t> Marks::offsets_bytes() const
{
    std::vector<uint8_t> body;
    for (const auto& e : offsets_) {
        put(body, e.first);
        put(body, e.second);
    }
    return frame(kLyrOffMagic, (uint32_t)offsets_.size(), body);
}

void Marks::save_pins()
{
    if (!persist_ || dir_.empty() || replaying_)
        return;
    unit_ok_[0] = true;
    std::vector<uint8_t> b = pins_bytes();
    card_put(0, b);
    persist_->write(dir_ + "/" + kMarkFiles[0], std::move(b), "", board::kDataMode);
}

void Marks::save_offsets()
{
    if (replaying_)
        return;
    off_dirty_ = false;
    if (!persist_ || dir_.empty())
        return;
    unit_ok_[1] = true;
    std::vector<uint8_t> b = offsets_bytes();
    card_put(1, b);
    persist_->write(dir_ + "/" + kMarkFiles[1], std::move(b), "", board::kDataMode);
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
        {});
}

void Marks::merge_card()
{
    for (bool& k : card_keep_)
        k = true;
    finds_due_ = finds_wait_ = false;
    finds_ran_.reset();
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
        });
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
    std::vector<uint8_t> ub[kMarkKinds] = {pins_bytes(), offsets_bytes(), books_bytes()};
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
            for (const Pin& p : pins_)
                if (std::find(pins.begin(), pins.end(), p) == pins.end()) {
                    pins.push_back(p);
                    log_pin(p.kind, p.key, true);
                }
        if (card_moved[0])
            pins_.swap(pins);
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
            for (const auto& e : offsets_)
                if (std::none_of(offs.begin(), offs.end(), [&e](const auto& o) { return o.first == e.first; })) {
                    offs.push_back(e);
                    log_offset(e.first, e.second);
                }
        if (card_moved[1])
            offsets_.swap(offs);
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
        for (const BookSpot& u : unit_moved[2] && !books_unread_ ? books_ : std::vector<BookSpot>()) {
            auto c = std::lower_bound(books.begin(), books.end(), u.key,
                                      [](const BookSpot& x, uint64_t k) { return x.key < k; });
            if (c != books.end() && c->key == u.key && (!u.paused || (c->paused && u.paused <= c->paused)))
                continue;
            if (c != books.end() && c->key == u.key)
                *c = u;
            else
                books.insert(c, u);
            log_book(u);
        }
        books_.swap(books);
        books_save_ = std::max(books_save_, r.save);
        books_repeat_ = r.repeat;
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
    std::vector<uint8_t> now[kMarkKinds] = {pins_bytes(), offsets_bytes(), books_bytes()};
    ChgLog* log = log_;
    uint64_t card = card_;
    for (size_t i = 0; i < kMarkKinds; i++) {
        bool empty = now[i].size() <= 16 || (i == 2 && books_.empty() && !books_repeat_);
        if (now[i] != ub[i] && (i != 2 || !books_ro_))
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
                           {});
    }
    rev_++;
    off_rev_++;
    finds_due_ = true;
}

void Marks::maybe_finds()
{
    if (finds_ran_) {
        int v = finds_ran_->load();
        if (!v)
            return;
        finds_ran_.reset();
        if (v == 1)
            finds_due_ = false;
        else
            finds_wait_ = true;
    }
    if (!finds_due_ || !snap_ || !snap_->tracks() || !log_ || (finds_wait_ && log_->opened() == finds_at_))
        return;
    if (log_->card() != card_)
        return;
    finds_wait_ = false;
    marks_finds();
}

void Marks::marks_finds()
{
    ChgLog* log = log_;
    uint64_t card = card_;
    std::shared_ptr<const Snapshot> s = snap_;
    std::vector<Pin> pins = pins_;
    std::vector<std::pair<uint64_t, int32_t>> offsets = offsets_;
    std::vector<BookSpot> books = sync_books_ ? books_ : std::vector<BookSpot>();
    bool with_books = sync_books_;
    auto ran = std::make_shared<std::atomic<int>>(0);
    finds_ran_ = ran;
    finds_at_ = log_->opened();
    persist_->call([log, s, card, pins, offsets, books, with_books, ran] {
        if (!log->findable(card)) {
            ran->store(2);
            return;
        }
        std::unordered_map<uint64_t, uint32_t> albums;
        for (uint32_t a = 0; a < s->albums(); a++)
            albums.emplace(album_key(*s, a), a);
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
                    names.push_back(e.item.name);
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
                bool named = kinds[i] == Kind::Song ? ids[j++] != 0 : !name_of(kinds[i], hash64(names[i])).empty();
                if (named)
                    note(log->found(card, kind, left[i].key, gone, pv, &left[i]));
            }
            for (size_t i = 0; ok && i < want.size(); i++)
                if (!seen[i])
                    note(log->found(card, kind, want[i].first, want[i].second, pv));
            if (ok && clean)
                log->walked(kind);
        };
        std::vector<std::pair<uint64_t, LogItem>> want;
        for (const Pin& p : pins) {
            std::string name = name_of(p.kind, p.key);
            if (name.empty())
                continue;
            LogItem it;
            it.name = name;
            it.value = std::string(1, (char)p.kind);
            want.push_back({hash64(name), it});
        }
        pass(LogKind::Pin, std::move(want));
        want.clear();
        std::vector<uint64_t> ids;
        for (const auto& e : offsets)
            ids.push_back(e.first);
        std::vector<std::string> names = path_of(*s, ids);
        for (size_t i = 0; i < offsets.size(); i++) {
            if (names[i].empty())
                continue;
            LogItem it;
            it.name = names[i];
            it.value = le_text(offsets[i].second);
            want.push_back({hash64(names[i]), it});
        }
        pass(LogKind::Offset, std::move(want));
        if (with_books) {
            want.clear();
            for (const BookSpot& b : books) {
                auto it = albums.find(b.key);
                std::string name = it == albums.end() ? std::string() : album_name(*s, it->second);
                if (name.empty())
                    continue;
                LogItem li;
                li.name = name;
                li.value = book_value(*s, b, it->second);
                want.push_back({hash64(name), li});
            }
            pass(LogKind::Book, std::move(want));
        }
        ran->store(1);
    });
}

std::vector<uint8_t> Marks::books_bytes() const
{
    std::vector<uint8_t> out(kBooksMagic, kBooksMagic + 8);
    put(out, kBooksVersion);
    put(out, (uint32_t)books_.size());
    put(out, books_save_);
    out.push_back(books_repeat_);
    for (const BookSpot& b : books_) {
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

void Marks::save_books()
{
    if (!persist_ || dir_.empty() || books_ro_ || replaying_)
        return;
    unit_ok_[2] = true;
    std::vector<uint8_t> b = books_bytes();
    card_put(2, b);
    persist_->write(dir_ + "/" + kBooksFile, std::move(b), "", board::kDataMode);
}

void Marks::set_through(const std::string& source)
{
    if (source == through_)
        return;
    through_ = source;
    save_through();
}

void Marks::save_through()
{
    if (!persist_ || dir_.empty())
        return;
    std::string line = through_ + "\n";
    persist_->write(dir_ + "/" + kThroughFile, std::vector<uint8_t>(line.begin(), line.end()), "", board::kDataMode);
}

}
