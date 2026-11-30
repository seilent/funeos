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
#include <unistd.h>

#include "../lib/cards.h"
#include "../lib/persist.h"
#include "../lib/util.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr char kHistMagic[8] = {'F', 'D', 'H', 'I', 'S', 'T', '1', 0};
constexpr char kPinMagic[8] = {'F', 'D', 'P', 'I', 'N', 'S', '1', 0};
constexpr char kOffMagic[8] = {'F', 'D', 'L', 'Y', 'O', 'F', '1', 0};
constexpr size_t kOffCap = 4096;
constexpr const char* kThroughFile = "through.txt";
constexpr size_t kHistCap = (size_t)(tok::history_tableCap >> 16);
constexpr char kBooksMagic[8] = {'F', 'D', 'B', 'O', 'O', 'K', 'S', 0};
constexpr uint32_t kBooksVersion = 1;
constexpr size_t kBooksHead = 21, kBookRec = 71, kBooksMax = kBooksHead + kBooksCap * kBookRec + 4;
constexpr uint32_t kSaveMax = 0x7fffffff;

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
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
    flush();
    dir_ = dir;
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
    if (!dir_.empty() && read_file(dir_ + "/pins.bin", in, 1u << 20) && unframe(in, kPinMagic, 9, n, body)) {
        for (uint32_t i = 0; i < n; i++) {
            Pin p;
            p.kind = (Kind)body[i * 9];
            memcpy(&p.key, body + i * 9 + 1, 8);
            if (p.kind <= Kind::Artist)
                pins_.push_back(p);
        }
    }
    if (!dir_.empty() && read_file(dir_ + "/lyroff.bin", in, 16 + kOffCap * 12) && unframe(in, kOffMagic, 12, n, body)) {
        for (uint32_t i = 0; i < n; i++) {
            std::pair<uint64_t, int32_t> e;
            memcpy(&e.first, body + i * 12, 8);
            memcpy(&e.second, body + i * 12 + 8, 4);
            offsets_.push_back(e);
        }
    }
    if (!dir_.empty() && read_file(dir_ + "/" + kThroughFile, in, 4096)) {
        through_.assign(in.begin(), in.end());
        size_t end = through_.find_first_of("\r\n");
        if (end != std::string::npos)
            through_.resize(end);
    }
    load_books();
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

void Marks::set_book(BookSpot b, uint32_t save)
{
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
}


void Marks::set_kept_repeat(uint8_t r, uint32_t save)
{
    if (r == books_repeat_)
        return;
    books_repeat_ = r;
    books_save_ = std::max(books_save_, save);
    save_books();
}

void Marks::pin_book(uint64_t key, uint64_t name, bool on)
{
    pin(Kind::Album, key, on);
    BookSpot* b = find_book(key);
    if (!b && !on)
        return;
    if (!b) {
        BookSpot n;
        n.key = key;
        n.name = name;
        n.flags = kBookPinned;
        set_book(n, books_save_);
        return;
    }
    uint8_t f = (uint8_t)(on ? b->flags | kBookPinned : b->flags & ~kBookPinned);
    if (f == b->flags)
        return;
    b->flags = f;
    save_books();
}

void Marks::repin_books(const Snapshot& s, size_t cap)
{
    auto owed = [this](const BookSpot& b) { return (b.flags & kBookPinned) && !pinned(Kind::Album, b.key); };
    if (!books_on() || std::none_of(books_.begin(), books_.end(), owed))
        return;
    std::unordered_set<uint64_t> keys;
    for (uint32_t i = s.music_albums(); i < s.albums(); i++)
        keys.insert(album_key(s, s.album_order(i)));
    bool moved = false;
    for (const BookSpot& b : books_)
        if (owed(b) && keys.count(b.key) && pins_.size() < cap) {
            pins_.push_back({Kind::Album, b.key});
            moved = true;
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
}

bool Marks::pinned(Kind k, uint64_t key) const { return std::find(pins_.begin(), pins_.end(), Pin{k, key}) != pins_.end(); }

void Marks::pin(Kind k, uint64_t key, bool on)
{
    auto it = std::find(pins_.begin(), pins_.end(), Pin{k, key});
    if (on == (it != pins_.end()))
        return;
    if (on)
        pins_.push_back({k, key});
    else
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

bool Marks::set_lyric_offset(uint64_t id, int32_t ms, bool save)
{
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
    if (save)
        save_offsets();
    else
        off_dirty_ = true;
    return true;
}

void Marks::flush()
{
    if (off_dirty_)
        save_offsets();
}

void Marks::save_history()
{
    if (!persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body(history_.size() * 8);
    if (!body.empty())
        memcpy(body.data(), history_.data(), body.size());
    persist_->write(dir_ + "/history.bin", frame(kHistMagic, (uint32_t)history_.size(), body));
}

void Marks::save_pins()
{
    if (!persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body;
    for (const Pin& p : pins_) {
        body.push_back((uint8_t)p.kind);
        put(body, p.key);
    }
    persist_->write(dir_ + "/pins.bin", frame(kPinMagic, (uint32_t)pins_.size(), body));
}

void Marks::save_offsets()
{
    off_dirty_ = false;
    if (!persist_ || dir_.empty())
        return;
    std::vector<uint8_t> body;
    for (const auto& e : offsets_) {
        put(body, e.first);
        put(body, e.second);
    }
    persist_->write(dir_ + "/lyroff.bin", frame(kOffMagic, (uint32_t)offsets_.size(), body));
}

void Marks::save_books()
{
    if (!persist_ || dir_.empty() || books_ro_)
        return;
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
    persist_->write(dir_ + "/" + kBooksFile, std::move(out));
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
    persist_->write(dir_ + "/" + kThroughFile, std::vector<uint8_t>(line.begin(), line.end()));
}

}
