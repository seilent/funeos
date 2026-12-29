#include "library.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

#include "../board/board.h"
#include "../core/ifaces.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../ui/tokens.h"
#include "artid.h"
#include "fileframe.h"
#include "section.h"
#include "tags.h"
#include "tagsave.h"
#include "util.h"

namespace fd {

namespace {

constexpr size_t kNewest = (size_t)(tok::history_rows >> 16);
constexpr size_t kTouchedMax = 4096;
constexpr uint32_t kShelfSaveRows = 32;
constexpr uint64_t kShelfKeySalt = 0x73686c66626f6f6bull;
constexpr int64_t kShelfGapMs = 1000, kShelfGapMaxMs = 60000;
constexpr char kMovesMagic[8] = {'F', 'D', 'M', 'O', 'V', 'E', 'S', '1'};
constexpr size_t kMoveRow = 17, kMovesMax = 16u << 20;
constexpr uint8_t kMoveAlbum = 1, kMoveBooks = 2, kMoveOwn = 4;

int64_t steady_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::shared_ptr<const SearchIndex> search_index(const std::shared_ptr<const Snapshot>& s)
{
    auto t0 = std::chrono::steady_clock::now();
    std::shared_ptr<const SearchIndex> x = SearchIndex::build(s);
    log_info("funeos: search index %u tracks in %lld ms, %zu kB\n", s->tracks(),
             (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(),
             x->bytes() / 1024);
    return x;
}

void put_u32(std::vector<uint8_t>& b, uint32_t v) { b.insert(b.end(), (const uint8_t*)&v, (const uint8_t*)&v + 4); }

std::vector<uint8_t> eq_files_bytes(const std::vector<std::string>& files)
{
    std::vector<uint8_t> b(kEqFilesMagic, kEqFilesMagic + 8);
    put_u32(b, kEqFilesVersion);
    put_u32(b, (uint32_t)files.size());
    for (const std::string& f : files) {
        put_u32(b, (uint32_t)f.size());
        b.insert(b.end(), f.begin(), f.end());
    }
    put_u32(b, crc32(b.data(), b.size()));
    return b;
}

bool load_eq_files(const std::string& dir, std::vector<std::string>& out)
{
    std::vector<uint8_t> b;
    if (!read_file(dir + "/" + kEqFilesFile, b, 1u << 20) || b.size() < 20 || memcmp(b.data(), kEqFilesMagic, 8) != 0)
        return false;
    uint32_t crc, ver, n;
    memcpy(&crc, b.data() + b.size() - 4, 4);
    memcpy(&ver, b.data() + 8, 4);
    memcpy(&n, b.data() + 12, 4);
    size_t at = 16, end = b.size() - 4;
    if (crc32(b.data(), end) != crc || ver != kEqFilesVersion || n > (end - at) / 4)
        return false;
    std::vector<std::string> files(n);
    for (std::string& f : files) {
        uint32_t k;
        if (end - at < 4)
            return false;
        memcpy(&k, b.data() + at, 4);
        at += 4;
        if (end - at < k)
            return false;
        f.assign((const char*)b.data() + at, k);
        at += k;
    }
    if (at != end)
        return false;
    out = std::move(files);
    return true;
}

void signal_fd(plat::WakeFd fd) { plat::wake_signal(fd); }

}

Library::~Library() { stop(); }

bool Library::start(const ScanOptions& o, Persist* persist, bool scan_now, bool cards)
{
    o_ = o;
    o_.cancel = &cancel_;
    set_books_on(o.books);
    persist_ = persist;
    cards_ = cards;
    scan_ok_ = !cards;
    if (cards) {
        store_.attach(o.data_dir, persist, o.pkg);
        store_.keep_spot();
        store_.tidy();
    }
    efd_ = plat::wake_open();
    if (!plat::wake_ok(efd_))
        return false;
    want_ = confirm_ = scan_now;
    asked_ = scan_now ? 1 : 0;
    th_ = std::thread([this] { run(); });
    plat::name_thread(th_.native_handle(), "fd-library");
    return true;
}

void Library::set_area(const ScanOptions& a)
{
    area_o_ = a;
    area_o_.cancel = &area_cancel_;
    area_on_ = !a.root.empty() && !a.data_dir.empty();
    join_root_ = dir_of(a.data_dir) + "/join";
    if (area_on_ && !mkdirs(a.data_dir, dir_mode(board::kDataMode)))
        fprintf(stderr, "funeos: library %s not made: %s\n", a.data_dir.c_str(), strerror(errno));
    area_want_ = area_full_ = tags_area_ = area_on_;
}

void Library::area_logged(uint64_t id)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!area_on_ || !id || !area_known_ || area_want_ || area_scanning_ || area_log_ == id)
            return;
        area_log_ = id;
        area_want_ = area_full_ = true;
        area_touched_.clear();
    }
    cv_.notify_all();
}

void Library::stop()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
        cancel_ = true;
        area_cancel_ = true;
    }
    cv_.notify_all();
    {
        std::lock_guard<std::mutex> l(boot_mu_);
        boot_hold_ = false;
    }
    boot_cv_.notify_all();
    if (th_.joinable())
        th_.join();
    if (plat::wake_ok(efd_)) {
        plat::wake_close(efd_);
        efd_ = plat::kNoWake;
    }
}

bool Library::mark_id(const std::string& path, std::string& id)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return false;
    id = std::to_string(st.st_ino) + " " + std::to_string(st.st_size) + " " + std::to_string(st.st_mtim.tv_sec) + "." +
         std::to_string(st.st_mtim.tv_nsec);
    std::vector<uint8_t> b;
    if (read_file(path, b, 64))
        id.append(" ").append(b.begin(), b.end());
    return true;
}

bool Library::lent_mark(const std::string& mark, std::string& id)
{
    std::string held = mark + ".done";
    if (access(mark.c_str(), F_OK) != 0 && ::rename(held.c_str(), mark.c_str()) == 0)
        fsync_dir(dir_of(mark));
    return mark_id(mark, id);
}

void Library::drop_mark(const std::string& mark, const std::string& seen)
{
    std::string held = mark + ".done", now;
    if (::rename(mark.c_str(), held.c_str()) != 0)
        return;
    if (!mark_id(held, now) || now != seen) {
        if (::link(held.c_str(), mark.c_str()) != 0 && errno != EEXIST)
            fprintf(stderr, "funeos: library %s not put back: %s\n", mark.c_str(), strerror(errno));
        else
            fsync_dir(dir_of(mark));
    }
    ::unlink(held.c_str());
    fsync_dir(dir_of(mark));
}

void Library::want(bool confirm)
{
    confirm_ = want_ ? confirm_ && confirm : confirm;
    want_ = true;
}

uint32_t Library::ask()
{
    uint32_t n = ++asked_;
    if (!scan_ok_ && !req_.present)
        close_asks(ScanStatus::CardOut, false);
    return n;
}

void Library::close_asks(ScanStatus s, bool ok)
{
    if (answered_ >= asked_)
        return;
    answered_ = asked_;
    answer_ = s;
    answer_ok_ = ok;
}

uint32_t Library::rescan(bool confirm, bool retry)
{
    uint32_t n;
    {
        std::lock_guard<std::mutex> l(mu_);
        want(confirm);
        retry_ = retry_ || retry;
        full_ = true;
        touched_.clear();
        area_fault_ = join_fault_ = ScanFault::None;
        n = ask();
        area_want_ = area_full_ = area_on_;
        area_touched_.clear();
    }
    cv_.notify_all();
    return n;
}

uint32_t Library::rescan_sourceless()
{
    uint32_t n;
    {
        std::lock_guard<std::mutex> l(mu_);
        touched_by_.clear();
        area_by_.clear();
        sourceless_ = area_sourceless_ = true;
        want(false);
        full_ = true;
        touched_.clear();
        n = ask();
        area_want_ = area_full_ = area_on_;
        area_touched_.clear();
    }
    cv_.notify_all();
    return n;
}

uint32_t Library::rebuild()
{
    uint32_t n;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (rebuilding_ > answered_)
            return rebuilding_;
        reparse_ = true;
        full_ = true;
        touched_.clear();
        want(false);
        n = ask();
        area_want_ = area_full_ = area_reparse_ = area_on_;
        area_touched_.clear();
    }
    cv_.notify_all();
    return n;
}

uint32_t Library::requested() const
{
    std::lock_guard<std::mutex> l(mu_);
    return asked_;
}

uint32_t Library::scan_done() const
{
    std::lock_guard<std::mutex> l(mu_);
    return answered_;
}

ScanStatus Library::scan_status() const
{
    std::lock_guard<std::mutex> l(mu_);
    return answer_;
}

bool Library::scan_ok() const
{
    std::lock_guard<std::mutex> l(mu_);
    return answer_ok_;
}

uint32_t Library::scan_not_read() const
{
    std::lock_guard<std::mutex> l(mu_);
    return not_read_n_;
}

void Library::fault(ScanFault& at, ScanFault f)
{
    fails_ += f != ScanFault::None && f != at;
    at = f;
}

ScanFault Library::scan_fault() const
{
    std::lock_guard<std::mutex> l(mu_);
    return card_fault_ != ScanFault::None ? card_fault_ : std::max(area_fault_, join_fault_);
}

uint32_t Library::scan_fails() const
{
    std::lock_guard<std::mutex> l(mu_);
    return fails_;
}

uint32_t Library::scan_raw_faults() const
{
    std::lock_guard<std::mutex> l(mu_);
    return raw_faults_;
}

std::string Library::scan_card() const
{
    std::lock_guard<std::mutex> l(mu_);
    return raw_card_;
}

void Library::rescan_paths(const std::vector<std::string>& paths, const std::vector<LogBy>& by)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (by.empty()) {
            touched_by_.clear();
            sourceless_ = true;
        }
        bool keep = !sourceless_, area = false;
        const std::string& ar = area_o_.root;
        for (size_t i = 0; i < paths.size(); i++) {
            const std::string& p = paths[i];
            if (!area_on_ || p.size() <= ar.size() || p.compare(0, ar.size(), ar) != 0 || p[ar.size()] != '/')
                continue;
            std::string rel = p.substr(ar.size() + 1);
            if (rel.empty() || rel[0] == '.' || rel.find("/.") != std::string::npos)
                continue;
            area = true;
            if (i < by.size())
                area_by_[rel] = by[i];
            else
                area_sourceless_ = true;
            if (!area_full_)
                area_touched_.push_back(rel);
        }
        if (area) {
            area_want_ = true;
            if (area_by_.size() > kTouchedMax) {
                area_by_.clear();
                area_sourceless_ = true;
            }
            if (area_touched_.size() > kTouchedMax) {
                area_full_ = true;
                area_touched_.clear();
            }
            cv_.notify_all();
        }
        for (size_t i = 0; i < paths.size() && (!full_ || (keep && i < by.size())); i++) {
            const std::string& p = paths[i];
            if (p.size() <= o_.root.size() || p.compare(0, o_.root.size(), o_.root) != 0 || p[o_.root.size()] != '/')
                continue;
            std::string rel = p.substr(o_.root.size() + 1);
            if (rel.empty() || rel[0] == '.' || rel.find("/.") != std::string::npos)
                continue;
            if (keep && i < by.size())
                touched_by_[rel] = by[i];
            if (!full_)
                touched_.push_back(rel);
        }
        if (touched_by_.size() > kTouchedMax)
            touched_by_.clear();
        if (!full_) {
            if (touched_.size() > kTouchedMax) {
                full_ = true;
                touched_.clear();
            } else if (touched_.empty() && !want_) {
                return;
            }
        }
        want(false);
        ask();
    }
    cv_.notify_all();
}

void Library::hold(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        held_ = on;
        cancel_ = on;
        holding_ = on;
        if (on) {
            touched_by_.clear();
            sourceless_ = true;
            gen_++;
            done_ = ArtistKeys{};
            done_ready_ = false;
            if (!scanning_.load() && !hashing_.load() && !touching_ && !shelving_)
                ack_ = gen_.load();
        }
    }
    cv_.notify_all();
}

void Library::card(const CardReq& r)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        card_gen_++;
        req_ = r;
        card_want_ = true;
        mseq_.answer = CardAnswer::Pending;
        mseq_.card = CardPin{};
        if (mount_want_)
            mseq_.done = mseq_.want;
        mount_want_ = false;
        scan_ok_ = false;
        close_asks(ScanStatus::CardOut, false);
        answer_ = ScanStatus::CardOut;
        card_fault_ = join_fault_ = ScanFault::None;
        confirm_ = true;
        touched_.clear();
        touched_by_.clear();
        sourceless_ = false;
        full_ = false;
        reparse_ = false;
        cancel_ = true;
        area_cancel_ = true;
        ready_.reset();
        search_.reset();
        artists_.reset();
        moves_.clear();
        id_moves_.clear();
        held_moves_.clear();
        held_ids_.clear();
        card_scanned_ = card_read_ = false;
        not_read_.clear();
        last_not_read_.clear();
        last_held_.clear();
        not_read_n_ = 0;
        raw_faults_ = 0;
        raw_card_.clear();
        lists_.reset();
        eq_.reset();
        shelf_list_.reset();
        done_ = ArtistKeys{};
        done_ready_ = false;
    }
    cv_.notify_all();
}

void Library::mounted(const std::string& names)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        names_ = names;
        mount_want_ = true;
        mseq_.want++;
    }
    cv_.notify_all();
}

void Library::formatted(const CardId& c)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        formatted_.push_back(c);
    }
    cv_.notify_all();
}

uint32_t Library::card_gen() const
{
    std::lock_guard<std::mutex> l(mu_);
    return card_gen_;
}

MountSeq Library::mount_seq() const
{
    std::lock_guard<std::mutex> l(mu_);
    MountSeq m = mseq_;
    m.unread = ready_ != nullptr;
    return m;
}

bool Library::take_done(ArtistKeys& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (!done_ready_)
        return false;
    out = std::move(done_);
    done_ = ArtistKeys{};
    done_ready_ = false;
    based_ = out.keep;
    return true;
}

std::shared_ptr<const Snapshot> Library::take_area()
{
    std::lock_guard<std::mutex> l(mu_);
    return std::exchange(area_done_, nullptr);
}

bool Library::take_area_news(AreaNews& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (!std::exchange(area_news_due_, false))
        return false;
    out = std::exchange(area_news_, AreaNews{});
    return true;
}

std::shared_ptr<const Snapshot> Library::take(std::vector<uint32_t>* newest, std::shared_ptr<const Folders>* folders,
                                              AlbumMoves* moves, std::shared_ptr<const SearchIndex>* search,
                                              CardView* card, IdMoves* ids, std::vector<std::string>* not_read,
                                              std::shared_ptr<const KeyTable>* keys,
                                              std::shared_ptr<const AlbumArtistList>* artists)
{
    if (plat::wake_ok(efd_))
        plat::wake_drain(plat::wake_fd(efd_));
    std::lock_guard<std::mutex> l(mu_);
    std::shared_ptr<const Snapshot> s;
    s.swap(ready_);
    if (s)
        taken_stamp_ = s->head().paths_stamp;
    if (card) {
        *card = ready_card_;
        card->latest = card_gen_;
    }
    if (newest)
        newest->swap(newest_);
    if (folders)
        folders->swap(folders_);
    if (keys)
        keys->swap(keys_);
    keys_.reset();
    if (moves)
        moves->swap(moves_);
    if (ids)
        ids->swap(id_moves_);
    if (not_read)
        not_read->swap(not_read_);
    if (search)
        search->swap(search_);
    if (artists)
        artists->swap(artists_);
    moves_.clear();
    id_moves_.clear();
    not_read_.clear();
    search_.reset();
    artists_.reset();
    return s;
}

void Library::set_artists(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (on == artists_on_)
            return;
        artists_on_ = on;
        artists_want_ = on;
        artists_.reset();
    }
    cv_.notify_all();
}

void Library::set_books(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (on == o_.books)
            return;
        o_.books = on;
        set_books_on(on);
        remode_ = true;
        if (scanning_.load())
            cancel_ = true;
        want(false);
        full_ = true;
        touched_.clear();
        area_want_ = area_full_ = area_remode_ = area_on_;
        area_touched_.clear();
    }
    cv_.notify_all();
}

std::shared_ptr<const PlaylistSet> Library::take_playlists()
{
    std::lock_guard<std::mutex> l(mu_);
    std::shared_ptr<const PlaylistSet> p;
    if (lists_ && lists_gen_ == card_gen_ && lists_->stamp != taken_stamp_)
        return p;
    p.swap(lists_);
    return lists_gen_ == card_gen_ ? p : nullptr;
}

std::shared_ptr<const std::vector<std::string>> Library::take_eq_files()
{
    std::lock_guard<std::mutex> l(mu_);
    std::shared_ptr<const std::vector<std::string>> p;
    p.swap(eq_);
    return eq_gen_ == card_gen_ ? p : nullptr;
}

std::shared_ptr<const BookGrid> book_grid(const Snapshot& s, std::shared_ptr<const ShelfList> shelf)
{
    auto g = std::make_shared<BookGrid>();
    size_t at = 0, n = shelf ? shelf->books.size() : 0;
    g->ids.reserve(s.albums() - s.music_albums() + n);
    auto put = [&g](uint32_t id, uint8_t section) {
        g->ids.push_back(id);
        g->sections.push_back(section);
    };
    auto epubs = [&](const std::string* before) {
        for (; at < n && (!before || shelf->books[at].sort < *before); at++)
            put(kShelfAlbum | (uint32_t)at, shelf->books[at].section);
    };
    for (uint32_t i = s.music_albums(); i < s.albums(); i++) {
        uint32_t a = s.album_order(i);
        if (at < n) {
            std::string sort = section_key(s.str(s.album(a).title), false).sort;
            epubs(&sort);
        }
        put(a, s.album(a).section);
    }
    epubs(nullptr);
    g->shelf = std::move(shelf);
    return g;
}

std::shared_ptr<const ShelfList> Library::take_shelf()
{
    std::lock_guard<std::mutex> l(mu_);
    std::shared_ptr<const ShelfList> p;
    p.swap(shelf_list_);
    return shelf_gen_ == card_gen_ ? p : nullptr;
}

void Library::publish_eq(std::vector<std::string> files, uint32_t gen)
{
    std::vector<uint8_t> b = eq_files_bytes(files);
    std::string path = o_.data_dir + "/" + kEqFilesFile;
    if (persist_)
        persist_->write(path, std::move(b), "", board::kDataMode);
    else
        write_atomic(path, b.data(), b.size(), "", board::kDataMode);
    std::lock_guard<std::mutex> l(mu_);
    if (gen != card_gen_)
        return;
    eq_ = std::make_shared<const std::vector<std::string>>(std::move(files));
    eq_gen_ = gen;
}

void Library::shelf_load(bool area)
{
    if constexpr (board::kReader) {
        Shelf& b = shelf_[area];
        if (b.unsaved)
            shelf_save(area, false);
        uint64_t seq = b.seq;
        if (persist_ && seq)
            persist_->wait_done(seq);
        b = Shelf{};
        b.seq = seq;
        b.dir = area ? area_o_.data_dir : dir_;
        b.kept = !b.dir.empty() && load_shelf(b.dir, shelf_parser ? shelf_parser->rules() : "", b.rows);
    }
}

void Library::shelf_watch(ScanOptions& so, bool area, uint32_t gen)
{
    if constexpr (board::kReader) {
        so.epubs_kept = shelf_[area].kept;
        so.on_epubs = [this, area, gen, &so](ScanStats& st) { return shelf_merge(area, gen, so, st); };
    }
}

bool Library::shelf_merge(bool area, uint32_t gen, const ScanOptions& so, ScanStats& st)
{
    Shelf& b = shelf_[area];
    std::vector<SideFile> found;
    found.swap(st.epubs);
    std::sort(found.begin(), found.end(), [](const SideFile& x, const SideFile& y) { return x.path < y.path; });
    std::vector<ShelfRow> rows;
    rows.reserve(found.size());
    size_t at = 0, fresh = 0, gone = 0;
    auto pass = [&](ShelfRow& r) {
        if (rows.size() < kShelfCap && not_read_has(st.not_read, r.path))
            rows.push_back(std::move(r));
        else
            gone++;
    };
    for (SideFile& f : found) {
        while (at < b.rows.size() && b.rows[at].path < f.path)
            pass(b.rows[at++]);
        if (!rows.empty() && rows.back().path == f.path)
            continue;
        ShelfRow* old = at < b.rows.size() && b.rows[at].path == f.path ? &b.rows[at++] : nullptr;
        if (rows.size() >= kShelfCap)
            continue;
        if (old && !so.reparse && old->size == f.size && old->mtime == f.mtime) {
            rows.push_back(std::move(*old));
            continue;
        }
        ShelfRow r;
        r.path = std::move(f.path);
        r.size = f.size;
        r.mtime = f.mtime;
        rows.push_back(std::move(r));
        fresh++;
    }
    while (at < b.rows.size())
        pass(b.rows[at++]);
    b.rows = std::move(rows);
    b.dir = so.data_dir;
    if (fresh || gone || !b.kept) {
        b.kept = shelf_save(area, true);
        shelf_publish(gen);
    }
    log_info("funeos: shelf%s %zu epub files, %zu new or changed, %zu gone\n", area ? " internal" : "", b.rows.size(),
             fresh, gone);
    return b.kept;
}

LogDiff scan_diff(const ScanOptions& so, ScanStats& st, const std::vector<ShelfRow>& epubs)
{
    LogDiff d;
    d.moves.swap(st.moved);
    d.side.swap(st.side);
    d.walked.swap(st.walked);
    d.status = st.status;
    d.partial = so.partial;
    d.side_lrc = st.side_lrc;
    d.lrc_all = st.lrc_all;
    d.lrc_dirs = st.lrc_dirs;
    d.playlists = st.playlists;
    d.not_read = st.not_read;
    d.faults = st.raw_faults || st.raw_defect;
    d.shelved = board::kReader || !d.walked.empty();
    if (!board::kReader)
        d.epubs.swap(st.epubs);
    d.epubs.reserve(d.epubs.size() + epubs.size());
    for (const ShelfRow& r : epubs)
        d.epubs.push_back({r.path, r.size, r.mtime});
    return d;
}

bool Library::shelf_save(bool area, bool wait)
{
    if constexpr (board::kReader) {
        Shelf& b = shelf_[area];
        b.unsaved = 0;
        std::vector<uint8_t> v = shelf_bytes(b.rows, shelf_parser ? shelf_parser->rules() : "");
        std::string path = b.dir + "/" + kShelfFile;
        if (!persist_) {
            if (write_atomic(path, v.data(), v.size(), "", board::kDataMode))
                return true;
            fprintf(stderr, "funeos: shelf: %s not written: %s\n", path.c_str(), strerror(errno));
            return false;
        }
        b.seq = persist_->write(path, std::move(v), "", board::kDataMode);
        if (wait) {
            persist_->wait_done(b.seq);
            return persist_->done_below() > b.seq && persist_->take_failed({b.seq}).empty();
        }
    }
    return true;
}

void Library::shelf_publish(uint32_t gen)
{
    if constexpr (board::kReader) {
        auto list = std::make_shared<ShelfList>();
        list->books.reserve(shelf_[0].rows.size() + shelf_[1].rows.size());
        for (bool area : {false, true}) {
            const ScanOptions& so = area ? area_o_ : o_;
            for (const ShelfRow& r : shelf_[area].rows) {
                ShelfBook b;
                b.path = so.root + "/" + r.path;
                b.title = shelf_name(r);
                b.creator = r.creator;
                SectionKey k = section_key(b.title, false);
                b.sort = std::move(k.sort);
                b.section = (uint8_t)k.letter;
                b.key = hash64(so.rel_prefix + r.path, kShelfKeySalt);
                b.art = r.art;
                b.size = r.size;
                b.mtime = r.mtime;
                b.why = r.why;
                b.state = r.state == ShelfState::Slow && !r.ran ? ShelfState::New : r.state;
                list->books.push_back(std::move(b));
            }
        }
        std::stable_sort(list->books.begin(), list->books.end(),
                         [](const ShelfBook& x, const ShelfBook& y) { return x.sort < y.sort; });
        {
            std::lock_guard<std::mutex> l(mu_);
            if (gen != card_gen_)
                return;
            shelf_list_ = list;
            shelf_gen_ = gen;
        }
        if (on_shelf)
            on_shelf(std::move(list));
        signal_fd(efd_);
    }
}

ShelfRow* Library::shelf_next(bool area)
{
    if (!shelf_parser || shelf_off_)
        return nullptr;
    for (ShelfRow& r : shelf_[area].rows)
        if (!r.ran && (r.state == ShelfState::New || r.state == ShelfState::Slow))
            return &r;
    return nullptr;
}

void Library::shelf_again(const std::vector<uint64_t>& arts)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        shelf_lost_.insert(shelf_lost_.end(), arts.begin(), arts.end());
    }
    cv_.notify_all();
}

void Library::shelf_lost()
{
    std::vector<uint64_t> lost;
    {
        std::lock_guard<std::mutex> l(mu_);
        lost.swap(shelf_lost_);
    }
    if (lost.empty())
        return;
    for (bool area : {false, true}) {
        if (shelf_keeps && !shelf_keeps(area))
            continue;
        for (ShelfRow& r : shelf_[area].rows)
            if (r.art && !r.again && std::find(lost.begin(), lost.end(), r.art) != lost.end()) {
                r.state = ShelfState::New;
                r.ran = false;
                r.again = true;
            }
    }
}

void Library::shelf_read(bool area, uint32_t gen)
{
    shelf_lost();
    Shelf& b = shelf_[area];
    ShelfRow* row = shelf_next(area);
    if (!row)
        return;
    auto stop = [this, gen] {
        std::lock_guard<std::mutex> l(mu_);
        return quit_ ? ShelfStop::Quit : held_ || gen != card_gen_ ? ShelfStop::End : ShelfStop::Go;
    };
    ShelfGot got = shelf_parser->read((area ? area_o_ : o_).root + "/" + row->path, *row, stop);
    if (got == ShelfGot::Room) {
        shelf_gap_ = std::min(std::max(shelf_gap_ * 2, kShelfGapMs), kShelfGapMaxMs);
        shelf_at_ = steady_ms() + shelf_gap_;
        return;
    }
    shelf_at_ = shelf_gap_ = 0;
    if (got == ShelfGot::Off) {
        shelf_off_ = true;
        log_event("funeos: shelf off, no book helper this run\n");
        return;
    }
    if (got == ShelfGot::Stopped)
        return;
    row->ran = true;
    if (got == ShelfGot::Done) {
        b.unsaved++;
        b.ok += row->state == ShelfState::Ok;
        b.refused += row->state == ShelfState::Refused;
    }
    b.failed += got == ShelfGot::Run || row->state == ShelfState::Slow;
    bool more = shelf_next(area) != nullptr;
    if (b.unsaved && (!more || b.unsaved >= kShelfSaveRows)) {
        shelf_save(area, false);
        shelf_publish(gen);
    }
    if (more)
        return;
    log_event("funeos: shelf%s read, %u books, %u refused, %u for the next start\n", area ? " internal" : "", b.ok,
              b.refused, b.failed);
    b.ok = b.refused = b.failed = 0;
}

void Library::publish_lists(PlaylistSet set, uint32_t gen, const std::shared_ptr<const Snapshot>& view, bool area)
{
    if (area) {
        area_sources(set, area_o_.rel_prefix);
        place_lists(set, std::move(set.order));
    }
    std::vector<uint8_t> b = playlists_bytes(set);
    std::string path = (area ? area_o_ : o_).data_dir + "/" + kPlaylistsFile;
    if (persist_)
        persist_->write(path, std::move(b), "", board::kDataMode);
    else
        write_atomic(path, b.data(), b.size(), "", board::kDataMode);
    if (area_on_)
        found_lists_[area] = std::make_shared<const PlaylistSet>(set);
    if (!area)
        joined_lists_.reset();
    if (!view || (view == join_ && join_due_) ||
        (set.stamp != view->head().paths_stamp && (view != join_ || !view_lists(view, set))))
        return;
    hand_lists(std::move(set), gen);
}

void Library::hand_lists(PlaylistSet set, uint32_t gen)
{
    std::lock_guard<std::mutex> l(mu_);
    if (gen != card_gen_)
        return;
    lists_ = std::make_shared<const PlaylistSet>(std::move(set));
    lists_gen_ = gen;
}

bool Library::store_lists(bool area, uint64_t stamp, PlaylistSet& out) const
{
    const std::shared_ptr<const PlaylistSet>& found = found_lists_[area];
    if (found && found->stamp == stamp)
        out = *found;
    else if (!stamp || !load_playlists(area ? area_o_.data_dir : o_.data_dir, stamp, out))
        return false;
    else if (area)
        area_sources(out, area_o_.rel_prefix);
    return true;
}

void Library::relist(const std::shared_ptr<const Snapshot>& card, uint32_t gen)
{
    std::shared_ptr<const Snapshot> view = lists_due_ && card ? view_of(card) : nullptr;
    PlaylistSet set;
    if (!view || view != join_ || join_due_ || !view_lists(view, set))
        return;
    hand_lists(std::move(set), gen);
    signal_fd(efd_);
}

void Library::join_lists(const Snapshot& s, PlaylistSet& out)
{
    if (joined_lists_ && joined_lists_->stamp == s.head().paths_stamp) {
        out = *joined_lists_;
        return;
    }
    std::vector<std::string> not_read = std::move(out.not_read);
    out.not_read.clear();
    not_read.insert(not_read.end(), area_not_read_.begin(), area_not_read_.end());
    bool any = false;
    lists_due_ = false;
    for (Playlist& p : out.lists)
        if (p.skipped) {
            any = true;
            if (holding_.load() || !resolve_area(p, s, dir_, o_.root, o_.fs, not_read))
                lists_due_ = true;
        }
    out.not_read = std::move(not_read);
    out.stamp = s.head().paths_stamp;
    if (any && !lists_due_)
        joined_lists_ = std::make_shared<const PlaylistSet>(out);
}

bool Library::view_lists(const std::shared_ptr<const Snapshot>& s, PlaylistSet& out)
{
    bool joined = s == join_, area = s == area_;
    if (!store_lists(area, joined ? join_card_stamp_ : s->head().paths_stamp, out))
        return false;
    if (joined)
        join_lists(*s, out);
    PlaylistSet in;
    if (joined && store_lists(true, join_area_stamp_, in)) {
        for (Playlist& p : in.lists) {
            for (uint32_t& t : p.tracks)
                t += join_base_;
            out.lists.push_back(std::move(p));
        }
        out.unread.insert(out.unread.end(), in.unread.begin(), in.unread.end());
        out.scanned = out.scanned && in.scanned;
    }
    out.stamp = s->head().paths_stamp;
    const ScanOptions& so = area ? area_o_ : o_;
    place_lists(out, read_list_order(so.root, so.fs));
    return true;
}

ScanStats Library::last() const
{
    std::lock_guard<std::mutex> l(mu_);
    return last_;
}

bool Library::publish(const std::shared_ptr<const Snapshot>& s, uint32_t gen, bool adopted, bool indexed)
{
    boot_gate("publish");
    std::vector<uint32_t> nw;
    std::shared_ptr<const Folders> fs;
    std::shared_ptr<KeyTable> ks = key_table(s);
    boot_gate("keys");
    ks->genres = genre_list(s);
    boot_gate("genres");
    PlaylistSet set;
    bool lists = false;
    std::vector<std::string> eq;
    const std::string& d = view_dir(s);
    if (!dir_.empty())
        load_eq_files(dir_, eq);
    if (s->tracks() && !d.empty()) {
        nw = newest_albums(*s, d, kNewest);
        boot_gate("newest");
        fs = Folders::build(*s, d + "/" + kPathsFile);
        boot_gate("folders");
        lists = view_lists(s, set);
        boot_gate("lists");
    }
    std::shared_ptr<const AlbumArtistList> al = s->tracks() ? artists_for(s) : nullptr;
    list_tables(*ks, s, al.get());
    std::shared_ptr<const Folders> named = fs;
    boot_gate("card");
    if (on_card && gen == card_gen() && (adopted || !ahead_ || dir_ != ahead_dir_)) {
        ahead_ = true;
        ahead_dir_ = dir_;
        on_card(dir_);
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        if (gen != card_gen_)
            return false;
        bool untold = ready_ && ready_card_.gen == gen && ready_card_.adopted;
        ready_ = s;
        ready_card_ = CardView{gen, gen, dir_, false, adopted || untold, indexed};
        not_read_ = all_not_read();
        card_scanned_ = card_scanned_ && !adopted;
        hand_moves();
        newest_.swap(nw);
        folders_ = std::move(fs);
        keys_ = std::move(ks);
        search_.reset();
        artists_ = artists_on_ ? std::move(al) : nullptr;
        if (artists_)
            artists_want_ = false;
        if (lists || cards_) {
            lists_ = std::make_shared<const PlaylistSet>(std::move(set));
            lists_gen_ = gen;
        }
        eq_ = std::make_shared<const std::vector<std::string>>(std::move(eq));
        eq_gen_ = gen;
    }
    signal_fd(efd_);
    boot_done();
    if (on_names) {
        on_names(s->pool());
        if (named)
            on_names(named->names());
    }
    if (s->tracks())
        publish_index(s);
    return true;
}

std::vector<std::string> Library::all_not_read() const
{
    std::vector<std::string> all = last_not_read_;
    all.insert(all.end(), area_not_read_.begin(), area_not_read_.end());
    std::sort(all.begin(), all.end());
    return all;
}

void Library::hand_moves()
{
    bool area = area_ && (ready_ == area_ || (ready_ == join_ && view_whole_));
    ready_card_.area = area ? area_->head().paths_stamp : 0;
    if (view_whole_ && (!held_moves_.empty() || !held_ids_.empty())) {
        moves_.insert(moves_.end(), held_moves_.begin(), held_moves_.end());
        join_moves(id_moves_, held_ids_);
        held_moves_.clear();
        held_ids_.clear();
    }
    ready_card_.moves = view_whole_ ? file_stamp_ : 0;
    if (!view_whole_)
        return;
    if (area_known_ || !area_ || !area_->tracks())
        ready_card_.scanned = ready_card_.scanned || card_scanned_;
}

void Library::load_moves(uint64_t stamp, uint32_t gen)
{
    if (!area_on_)
        return;
    uint64_t seq;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (gen != card_gen_)
            return;
        seq = file_seq_;
        held_moves_.clear();
        held_ids_.clear();
        if (file_dir_ == dir_ && file_stamp_ == stamp) {
            held_moves_ = file_moves_;
            held_ids_ = file_ids_;
            return;
        }
    }
    if (persist_ && seq)
        persist_->wait_done(seq);
    std::string path = dir_ + "/" + kMovesFile;
    std::vector<uint8_t> in;
    AlbumMoves albums;
    IdMoves ids;
    uint32_t n = 0;
    const uint8_t* p = nullptr;
    bool there = read_file(path, in, kMovesMax);
    bool ok = there && unframe(in, kMovesMagic, kMoveRow, n, p) && n > 0 && !memcmp(p, &stamp, sizeof stamp);
    for (uint32_t i = 1; ok && i < n; i++) {
        uint64_t v[2];
        memcpy(v, p + i * kMoveRow, sizeof v);
        uint8_t how = p[i * kMoveRow + sizeof v];
        if (how & kMoveAlbum)
            albums.push_back({v[0], v[1], (how & kMoveBooks) != 0, (how & kMoveOwn) != 0});
        else
            ids.push_back({v[0], v[1]});
    }
    if (there)
        log_event("funeos: library %s: %u moved songs and albums %s\n", kMovesFile, ok ? n - 1 : 0,
                  ok ? "not applied yet" : "of another scan, dropped");
    std::lock_guard<std::mutex> l(mu_);
    file_dir_ = dir_;
    file_stamp_ = ok ? stamp : 0;
    file_moves_ = albums;
    file_ids_ = ids;
    if (there && !ok && persist_)
        file_seq_ = persist_->remove(path, dir_);
    if (gen != card_gen_)
        return;
    held_moves_ = std::move(albums);
    held_ids_ = std::move(ids);
}

void Library::save_moves(uint64_t was, uint64_t stamp, const AlbumMoves& albums, const IdMoves& ids)
{
    if (!area_on_ || dir_.empty())
        return;
    std::vector<uint8_t> body;
    uint32_t n = 0;
    auto row = [&](uint64_t from, uint64_t to, uint8_t how) {
        for (uint64_t v : {from, to})
            body.insert(body.end(), (const uint8_t*)&v, (const uint8_t*)&v + sizeof v);
        body.push_back(how);
        n++;
    };
    std::lock_guard<std::mutex> l(mu_);
    if (file_dir_ != dir_ || file_stamp_ != was) {
        file_moves_.clear();
        file_ids_.clear();
        file_dir_ = dir_;
    }
    file_moves_.insert(file_moves_.end(), albums.begin(), albums.end());
    join_moves(file_ids_, ids);
    file_stamp_ = stamp;
    if (file_moves_.empty() && file_ids_.empty())
        return;
    row(stamp, 0, 0);
    for (const AlbumMove& m : file_moves_)
        row(m.first, m.second, kMoveAlbum | (m.books ? kMoveBooks : 0) | (m.own ? kMoveOwn : 0));
    for (const auto& m : file_ids_)
        row(m.first, m.second, 0);
    std::vector<uint8_t> b = frame(kMovesMagic, n, body);
    std::string path = dir_ + "/" + kMovesFile;
    if (persist_)
        file_seq_ = persist_->write(path, std::move(b), "", board::kDataMode);
    else
        write_atomic(path, b.data(), b.size(), "", board::kDataMode);
}

void Library::moves_applied(const std::string& dir, uint64_t stamp)
{
    std::lock_guard<std::mutex> l(mu_);
    if (!stamp || file_dir_ != dir || file_stamp_ != stamp)
        return;
    bool any = !file_moves_.empty() || !file_ids_.empty();
    file_moves_.clear();
    file_ids_.clear();
    if (any && persist_)
        file_seq_ = persist_->remove(dir + "/" + kMovesFile, dir);
}

void Library::boot_done()
{
    std::lock_guard<std::mutex> l(boot_mu_);
    if (!boot_)
        return;
    boot_ = false;
    booted_.store(true, std::memory_order_release);
    lower_priority(19, true);
}

bool Library::cpu_clock(clockid_t& id)
{
    return th_.joinable() && plat::cpu_clock(th_.native_handle(), &id) == 0;
}

void Library::boot_nice(int nice)
{
    std::lock_guard<std::mutex> l(boot_mu_);
    pid_t t = tid_.load();
    if (!boot_ || !t || nice == boot_nice_)
        return;
    int was = boot_nice_;
    boot_nice_ = nice;
    int rc = plat::set_nice(t, nice);
    if ((nice == 19 || was == 19) && log_info_on()) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch());
        log_info("funeos: library boot nice %d to %d rc %d reads %d at %lld ms\n", was, nice, rc,
                 ::getpriority(PRIO_PROCESS, (id_t)t), (long long)ms.count());
    }
}

void Library::boot_hold(bool on)
{
    {
        std::lock_guard<std::mutex> l(boot_mu_);
        if (on == boot_hold_)
            return;
        boot_hold_ = on;
    }
    boot_cv_.notify_all();
}

void Library::boot_gate(const char* at)
{
    std::unique_lock<std::mutex> l(boot_mu_);
    if (!boot_ || !boot_hold_)
        return;
    auto t0 = std::chrono::steady_clock::now();
    boot_cv_.wait(l, [this] { return !boot_ || !boot_hold_; });
    auto t1 = std::chrono::steady_clock::now();
    l.unlock();
    if (log_info_on())
        log_info("funeos: library boot held %lld ms at %s, free at %lld ms\n",
                 (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count(), at,
                 (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t1.time_since_epoch()).count());
}

std::shared_ptr<const Snapshot> Library::switch_to(const CardReq& r, uint32_t gen)
{
    id_ = r.id;
    dir_ = r.present ? store_.find(r.id) : "";
    o_.data_dir = dir_.empty() ? store_.root() : dir_;
    std::string err;
    bool named = !dir_.empty() && !id_.fs.empty();
    if (named)
        finish_pair(dir_);
    bool known = named && Snapshot::probe(dir_, &err);
    {
        std::lock_guard<std::mutex> l(mu_);
        if (gen == card_gen_)
            mseq_.answer = known ? CardAnswer::Yes : CardAnswer::No;
    }
    signal_fd(efd_);
    shelf_load(false);
    shelf_publish(gen);
    std::shared_ptr<const Snapshot> s;
    if (known) {
        boot_gate("load");
        auto t0 = std::chrono::steady_clock::now();
        if (log_info_on())
            log_info("funeos: library load start at %lld ms\n",
                     (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t0.time_since_epoch()).count());
        s = Snapshot::load(dir_, &err);
        if (log_info_on()) {
            auto t1 = std::chrono::steady_clock::now();
            log_info("funeos: library load end at %lld ms, %lld ms, %s\n",
                     (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t1.time_since_epoch()).count(),
                     (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count(),
                     s ? "loaded" : "none");
        }
    }
    if (s)
        log_event("funeos: library %u tracks from %s\n", s->tracks(), dir_.c_str());
    else if (!dir_.empty())
        log_event("funeos: library none in %s, %s\n", dir_.c_str(), id_.fs.empty() ? "no card id" : err.c_str());
    if (s)
        load_moves(s->head().paths_stamp, gen);
    std::shared_ptr<const Snapshot> v = view_of(s);
    if (!publish(v ? v : Snapshot::empty(), gen, false, s != nullptr))
        return nullptr;
    return s;
}

std::shared_ptr<const Snapshot> Library::view_of(const std::shared_ptr<const Snapshot>& card)
{
    join_due_ = false;
    bool over = area_ && area_->tracks() && card && card->tracks() && !dir_.empty() &&
                (uint64_t)card->tracks() + area_->tracks() > kJoinMax;
    if (over != join_over_.load()) {
        join_over_ = over;
        if (over)
            log_event("funeos: library %u card and %u internal tracks, over the %u joined tracks bound: card only\n",
                      card->tracks(), area_->tracks(), kJoinMax);
    }
    view_whole_ = true;
    auto whole = [&](const std::shared_ptr<const Snapshot>& v) {
        std::lock_guard<std::mutex> l(mu_);
        join_fault_ = ScanFault::None;
        return v;
    };
    if (!area_ || !area_->tracks())
        return whole(card);
    if (!card || !card->tracks() || dir_.empty())
        return whole(area_);
    if (over)
        return whole(card);
    std::string jd = join_root_ + "/" + base_of(dir_);
    if (join_dir_ != jd) {
        std::string err;
        join_dir_ = jd;
        finish_pair(jd);
        join_ = Snapshot::load(jd, &err);
        join_src_ = join_ ? read_small(jd + "/" + kJoinSrcFile) : "";
        join_card_stamp_ = join_area_stamp_ = 0;
        if (join_src_ == join_sources(*card, *area_))
            join_of(*card);
        if (join_)
            log_event("funeos: library %u joined tracks from %s\n", join_->tracks(), jd.c_str());
    }
    if (join_ && join_src_ == join_sources(*card, *area_))
        return whole(join_);
    join_due_ = true;
    view_whole_ = !join_;
    return join_ ? join_ : card;
}

const std::string& Library::view_dir(const std::shared_ptr<const Snapshot>& s) const
{
    return s && s == area_ ? area_o_.data_dir : s && s == join_ ? join_dir_ : dir_;
}

void Library::join_of(const Snapshot& card)
{
    join_card_stamp_ = card.head().paths_stamp;
    join_area_stamp_ = area_->head().paths_stamp;
    join_base_ = card.tracks();
}

void Library::join_job(const std::shared_ptr<const Snapshot>& card, uint32_t gen)
{
    bool due = card && card->tracks() && area_ && area_->tracks() && !dir_.empty() &&
               (uint64_t)card->tracks() + area_->tracks() <= kJoinMax;
    std::string jd = join_root_ + "/" + base_of(dir_), src = due ? join_sources(*card, *area_) : "";
    auto ended = [&](ScanFault f) {
        std::lock_guard<std::mutex> l(mu_);
        if (gen == card_gen_)
            fault(join_fault_, f);
    };
    if (!due || (join_ && join_dir_ == jd && join_src_ == src)) {
        area_scanning_ = false;
        return;
    }
    JoinStats st;
    std::shared_ptr<const Snapshot> j = join_library(*card, *area_, jd, &cancel_, st);
    log_event("funeos: library join %s: %u tracks, %u albums, %u artists of %u card and %u internal tracks in %lld ms, "
              "peak anon %ld kB%s%s\n",
              j ? "done" : st.error == "cancelled" ? "cancelled" : "failed", st.tracks, st.albums, st.artists,
              card->tracks(), area_->tracks(), (long long)st.ms, st.peak_anon_kb, st.error.empty() ? "" : ", ",
              st.error.c_str());
    area_scanning_ = false;
    if (!j) {
        if (st.error == "cancelled")
            join_due_ = true;
        else
            ended(st.no_room ? ScanFault::Room : ScanFault::None);
        return;
    }
    ended(ScanFault::None);
    join_ = j;
    join_dir_ = jd;
    join_src_ = src;
    join_of(*card);
    view_whole_ = true;
    publish(j, gen, false, true);
    if (!area_tags_.empty())
        tell_tags(gen, j, std::exchange(area_tags_, {}));
}

void Library::tell_tags(uint32_t gen, const std::shared_ptr<const Snapshot>& s, TagMoves tags, bool area)
{
    if (!tag_moved)
        return;
    uint64_t card;
    {
        std::lock_guard<std::mutex> l(mu_);
        card = gen == card_gen_ ? mseq_.card.id : 0;
    }
    if (card || area)
        tag_moved(card ? card : kTagsArea, s, std::move(tags));
}

bool Library::tags_ready() const { return tags_area_ || (!held_ && tags_want_ && !mount_want_ && scan_ok_); }

bool Library::tagging() const
{
    std::lock_guard<std::mutex> l(mu_);
    return tagging_ || tags_ready();
}

void Library::card_writable(bool on)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        tags_want_ = on;
    }
    cv_.notify_all();
}

void Library::finish_tags(bool area)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        (area ? tags_area_ : tags_want_) = true;
    }
    cv_.notify_all();
}

void Library::tags_job(bool area, uint32_t gen)
{
    const std::string root = area ? area_o_.root : o_.root;
    auto stop = [this, area, gen] {
        std::lock_guard<std::mutex> l(mu_);
        return quit_ || (!area && (held_ || gen != card_gen_));
    };
    std::vector<std::string> songs;
    tag_finish(root, stop, &songs);
    {
        std::lock_guard<std::mutex> l(mu_);
        tagging_ = false;
        if (!area)
            touching_ = false;
        if (!area && held_) {
            tags_want_ = true;
            ack_ = gen_.load();
        }
    }
    cv_.notify_all();
    for (std::string& s : songs)
        s = root + "/" + s;
    if (!songs.empty())
        rescan_paths(songs, std::vector<LogBy>(songs.size(), LogBy::Unit));
}

void Library::area_scan(const std::shared_ptr<const Snapshot>& card, uint32_t gen, ScanOptions so,
                        std::shared_ptr<const LogHint> hint, bool remode)
{
    found_ = 0;
    ScanStats st;
    shelf_watch(so, true, gen);
    std::shared_ptr<const Snapshot> next = scan_library(so, area_, persist_, &found_, st);
    std::string of = so.partial ? " of " + std::to_string(so.touched.size()) + " paths" : "";
    log_info("funeos: scan internal%s %s: %u tracks, %u parsed, %u reused, %u removed, %u not read in %lld ms, peak "
             "anon %ld kB%s%s\n",
             of.c_str(), st.status != ScanStatus::Done ? "failed" : st.unchanged ? "unchanged" : "done", st.tracks,
             st.parsed, st.reused, st.removed, not_read_count(st.not_read, st.not_read_held), (long long)st.ms,
             st.peak_anon_kb, st.error.empty() ? "" : ", ", st.error.c_str());
    bool done = next && st.status == ScanStatus::Done;
    LogDiff diff = scan_diff(so, st, shelf_[true].rows);
    diff.before = area_;
    diff.card = done && st.error != "cancelled" && log_seam.area ? log_seam.area() : 0;
    std::shared_ptr<const Snapshot> was = view_of(card);
    bool fresh = next && next != area_;
    if (fresh) {
        area_ = next;
        area_tags_.insert(area_tags_.end(), std::make_move_iterator(st.tags.begin()), std::make_move_iterator(st.tags.end()));
    }
    std::unordered_set<uint64_t> held;
    for (uint32_t a = 0; !st.moves.empty() && card && a < card->albums(); a++)
        held.insert(album_key(*card, a));
    for (uint32_t a = 0; !st.moves.empty() && card && a < card->artists(); a++)
        held.insert(hash64(card->str(card->artist(a).name)));
    std::shared_ptr<const Snapshot> view = view_of(card);
    if (done)
        publish_lists(build_playlists(*next, so.data_dir, so.root, st.playlists, so.fs, st.not_read), gen, view, true);
    bool told = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        area_scanning_ = false;
        if (diff.card)
            area_log_ = diff.card;
        if (done) {
            std::vector<std::string> unread;
            for (const std::string& e : st.not_read)
                unread.push_back(so.rel_prefix + (e == "/" ? "" : e));
            told = unread != area_not_read_;
            area_not_read_ = std::move(unread);
        }
        if (st.error != "cancelled") {
            fault(area_fault_, st.no_room ? ScanFault::Room : ScanFault::None);
            told = told || (!area_known_ && card_scanned_);
            area_known_ = true;
        }
        told = told && view_whole_ && !join_due_ && (gen || !cards_);
        if (done && st.not_read.empty())
            area_done_ = area_;
        if (next) {
            for (const AlbumMove& m : held_moves_)
                held.insert(m.first);
            for (const AlbumMove& m : st.moves)
                if (m.own || (card_read_ && !held.count(m.first)))
                    area_news_.card_albums.push_back(m);
            area_news_.albums.insert(area_news_.albums.end(), st.moves.begin(), st.moves.end());
            join_moves(area_news_.ids, st.ids);
            area_news_.area = area_;
            area_news_.scanned = done;
            area_news_.not_read = st.not_read;
            area_news_due_ = true;
        }
        if (st.error == "cancelled") {
            area_want_ = true;
            area_reparse_ = area_reparse_ || so.reparse;
            area_remode_ = area_remode_ || remode;
            area_sourceless_ = true;
            if (so.partial && !area_full_)
                area_touched_.insert(area_touched_.end(), so.touched.begin(), so.touched.end());
            else if (!so.partial)
                area_full_ = true;
        } else if (remode && done && st.reparse) {
            area_want_ = area_full_ = true;
            area_touched_.clear();
        }
    }
    cv_.notify_all();
    if (next)
        signal_fd(efd_);
    if (view != was || told || (fresh && view == area_))
        publish(view ? view : Snapshot::empty(), gen, false, card != nullptr);
    if (!area_tags_.empty() && !join_due_)
        tell_tags(gen, area_, std::exchange(area_tags_, {}), true);
    if (!diff.card || !log_seam.reconcile)
        return;
    diff.now = next;
    diff.tracks = next->tracks();
    if (hint && !hint->empty())
        diff.hint = std::move(hint);
    log_seam.reconcile(diff);
}

void Library::mount_card(const std::string& names, uint32_t gen, std::shared_ptr<const Snapshot>& cur)
{
    if (dir_.empty())
        return;
    store_.finish_tmp();
    CardId have;
    if (store_.read(dir_, have) && !have.names.empty() && have.names != names)
        fprintf(stderr, "funeos: sd names %s replaced by %s, the index is scanned again\n", have.names.c_str(),
                names.c_str());
    if (id_.fs.empty())
        store_.wipe(dir_);
    bool adopted = !id_.fs.empty() && store_.adopt(dir_, id_, o_.root);
    CardId c = id_;
    c.names = names;
    auto pinned = [this, gen](const CardPin& p) {
        std::lock_guard<std::mutex> l(mu_);
        if (gen == card_gen_)
            mseq_.card = p;
    };
    if (card_pin) {
        CardPin pin = card_pin(o_.root, id_, pinned);
        c.card = pin.state == CardIdState::IoError ? have.card : pin.id;
    }
    store_.claim(dir_, c);
    store_.prune(dir_);
    if (adopted || id_.fs.empty())
        shelf_load(false);
    shelf_publish(gen);
    if (adopted) {
        std::string err;
        std::shared_ptr<const Snapshot> s = Snapshot::load(dir_, &err);
        if (s)
            load_moves(s->head().paths_stamp, gen);
        std::shared_ptr<const Snapshot> v = view_of(s);
        if (publish(v ? v : Snapshot::empty(), gen, true, s != nullptr))
            cur = s;
    }
    std::lock_guard<std::mutex> l(mu_);
    if (gen == card_gen_)
        scan_ok_ = true;
}

void Library::run()
{
    plat::enter_thread("fd-library", plat::Role::Library);
    {
        std::lock_guard<std::mutex> l(boot_mu_);
        tid_ = self_tid();
        boot_ = true;
        boot_nice_ = 0;
    }
    std::string err;
    std::shared_ptr<const Snapshot> cur;
    bool marked = false;
    if (cards_)
        store_.finish_tmp();
    if (!cards_) {
        dir_ = o_.data_dir;
        shelf_load(false);
        shelf_publish(0);
        cur = Snapshot::load(o_.data_dir, &err);
        if (cur) {
            log_event("funeos: library %u tracks from %s\n", cur->tracks(), o_.data_dir.c_str());
            publish(cur, 0, false, true);
        } else {
            fprintf(stderr, "funeos: library.bin %s, scanning from scratch\n", err.c_str());
        }
    }
    if (area_on_) {
        shelf_load(true);
        shelf_publish(card_gen());
        area_ = Snapshot::load(area_o_.data_dir, &err, area_o_.rel_prefix);
        if (area_)
            log_event("funeos: library %u internal tracks from %s\n", area_->tracks(), area_o_.data_dir.c_str());
        else
            log_event("funeos: library no internal index in %s, %s\n", area_o_.data_dir.c_str(), err.c_str());
    }
    for (;;) {
        enum class Job { Card, Formatted, Artists, Mount, Tags, Scan, Area, Join, Shelf } job;
        ScanOptions so;
        LogHint sources;
        CardReq req;
        std::string names;
        std::vector<CardId> fmt;
        uint32_t gen, want = 0, asked = 0;
        bool lent = false, sourceless = false, remode = false, retry = false, shelf_area = false, tags_area = false;
        std::string mark0;
        for (int i = 0; i < 2; i++)
            shelf_[i].due = shelf_next(i) != nullptr;
        {
            std::unique_lock<std::mutex> l(mu_);
            auto wanted = [this] {
                return quit_ || card_want_ || !formatted_.empty() || artists_want_ || (mount_want_ && !held_) ||
                       (want_ && !held_ && scan_ok_) || area_want_ || join_due_.load() || tags_ready();
            };
            auto shelf = [this] {
                return !held_ && o_.books &&
                       ((shelf_[0].due && scan_ok_) || shelf_[1].due || !shelf_lost_.empty());
            };
            bool book = false;
            while (!wanted() && !book) {
                int64_t in = shelf_at_ ? shelf_at_ - steady_ms() : 0;
                book = shelf() && in <= 0;
                if (book)
                    break;
                if (shelf())
                    cv_.wait_for(l, std::chrono::milliseconds(in));
                else
                    cv_.wait(l);
            }
            if (quit_) {
                l.unlock();
                for (int i = 0; i < 2; i++)
                    if (shelf_[i].unsaved)
                        shelf_save(i, false);
                return;
            }
            gen = card_gen_;
            if (card_want_) {
                job = Job::Card;
                req = req_;
                card_want_ = false;
            } else if (!formatted_.empty()) {
                job = Job::Formatted;
                fmt.swap(formatted_);
            } else if (artists_want_) {
                job = Job::Artists;
                artists_want_ = false;
            } else if (mount_want_ && !held_) {
                job = Job::Mount;
                names = names_;
                mount_want_ = false;
                want = mseq_.want;
                touching_ = true;
            } else if (tags_ready()) {
                job = Job::Tags;
                tags_area = tags_area_;
                (tags_area ? tags_area_ : tags_want_) = false;
                tagging_ = true;
                touching_ = !tags_area;
            } else if (book) {
                job = Job::Shelf;
                shelf_area = !(shelf_[0].due && scan_ok_);
                shelving_ = true;
            } else if (!(want_ && !held_ && scan_ok_) && !area_want_) {
                job = Job::Join;
                join_due_ = false;
                cancel_ = false;
                area_scanning_ = true;
            } else if (!(want_ && !held_ && scan_ok_)) {
                job = Job::Area;
                area_want_ = false;
                area_cancel_ = false;
                area_scanning_ = true;
                so = area_o_;
                so.books = o_.books;
                so.reparse = area_reparse_;
                area_reparse_ = false;
                remode = area_remode_;
                area_remode_ = false;
                so.partial = !area_full_ && !area_touched_.empty();
                if (so.partial) {
                    so.touched.swap(area_touched_);
                    std::sort(so.touched.begin(), so.touched.end());
                    so.touched.erase(std::unique(so.touched.begin(), so.touched.end()), so.touched.end());
                }
                area_touched_.clear();
                sources.swap(area_by_);
                area_by_.clear();
                sourceless = area_sourceless_;
                area_sourceless_ = false;
                area_full_ = false;
            } else {
                job = Job::Scan;
                asked = asked_;
                want_ = false;
                cancel_ = false;
                scanning_ = true;
                so = o_;
                so.reparse = reparse_;
                reparse_ = false;
                remode = remode_;
                remode_ = false;
                retry = retry_;
                retry_ = false;
                rebuilding_ = so.reparse ? asked : 0;
                so.partial = !full_ && !touched_.empty();
                lent = !so.partial && !so.writer_mark.empty() && lent_mark(so.writer_mark, mark0);
                so.confirm = confirm_ && !so.partial && !lent && !so.reparse;
                so.raw_fails = raw_fails_;
                so.bad = &bad_;
                if (so.partial) {
                    so.touched.swap(touched_);
                    std::sort(so.touched.begin(), so.touched.end());
                    so.touched.erase(std::unique(so.touched.begin(), so.touched.end()), so.touched.end());
                }
                touched_.clear();
                sources.swap(touched_by_);
                sourceless = sourceless_;
                sourceless_ = false;
                full_ = false;
            }
        }
        if (job == Job::Card || job == Job::Mount || retry)
            bad_.clear();
        if (job == Job::Card) {
            found_lists_[0].reset();
            joined_lists_.reset();
            lists_due_ = false;
            cur.reset();
            cur = switch_to(req, gen);
            continue;
        }
        if (job == Job::Formatted) {
            for (const CardId& c : fmt)
                store_.drop(c);
            continue;
        }
        if (job == Job::Artists) {
            std::shared_ptr<const Snapshot> v = view_of(cur);
            if (v && v->tracks())
                publish_artists(v);
            continue;
        }
        if (job == Job::Mount) {
            mount_card(names, gen, cur);
            relist(cur, gen);
            {
                std::lock_guard<std::mutex> l(mu_);
                touching_ = false;
                mseq_.gen = gen;
                mseq_.done = std::max(mseq_.done, want);
                mseq_.outcome = cur ? MountOutcome::Index : MountOutcome::None;
                mseq_.scan_open = !cur && scan_ok_ && gen == card_gen_;
                if (held_)
                    ack_ = gen_.load();
            }
            cv_.notify_all();
            continue;
        }
        if (job == Job::Tags) {
            tags_job(tags_area, gen);
            continue;
        }
        boot_done();
        if (job == Job::Shelf) {
            shelf_read(shelf_area, gen);
            std::lock_guard<std::mutex> l(mu_);
            shelving_ = false;
            if (held_)
                ack_ = gen_.load();
            continue;
        }
        if (before_scan && (job == Job::Area || job == Job::Scan))
            before_scan(job == Job::Area, [this, area = job == Job::Area] {
                std::lock_guard<std::mutex> l(mu_);
                return quit_ || held_ || card_want_ || mount_want_ || tags_want_ || tags_area_ ||
                       (area ? area_cancel_.load() : cancel_.load());
            });
        if (job == Job::Area) {
            if (before_area && !before_area([this] {
                    std::lock_guard<std::mutex> l(mu_);
                    return quit_ || card_want_ || area_cancel_.load() || (mount_want_ && !held_) ||
                           (want_ && !held_ && scan_ok_);
                })) {
                std::lock_guard<std::mutex> l(mu_);
                area_scanning_ = false;
                area_want_ = area_full_ = area_sourceless_ = true;
                area_reparse_ = area_reparse_ || so.reparse;
                area_remode_ = area_remode_ || remode;
                continue;
            }
            before_area = nullptr;
            area_scan(cur, gen, std::move(so),
                      sourceless ? nullptr : std::make_shared<const LogHint>(std::move(sources)), remode);
            continue;
        }
        if (job == Job::Join) {
            join_job(cur, gen);
            continue;
        }
        if (cards_) {
            store_.prune(dir_);
            so.drop_seq = store_.drop_seq();
        }
        found_ = 0;
        so.on_file = [this, &cur](const std::atomic<bool>& cancel) {
            if (cancel.load())
                return;
            {
                std::lock_guard<std::mutex> l(mu_);
                if (!artists_want_)
                    return;
            }
            std::shared_ptr<const Snapshot> v = view_of(cur);
            if (v && v->tracks())
                publish_artists(v);
        };
        ScanStats st;
        shelf_watch(so, false, gen);
        std::shared_ptr<const Snapshot> next = scan_library(so, cur, persist_, &found_, st);
        if (next && next != cur)
            save_moves(cur ? cur->head().paths_stamp : 0, next->head().paths_stamp, st.moves, st.ids);
        if (st.raw_failed)
            raw_fails_ = st.raw_fails;
        if (so.partial || st.status != ScanStatus::Done || !st.error.empty())
            for (auto& b : bad_)
                st.bad.insert(b);
        bad_.swap(st.bad);
        st.bad.clear();
        TagMoves tags;
        tags.swap(st.tags);
        if (next && next != cur)
            tell_tags(gen, next, std::move(tags));
        AlbumMoves moves;
        moves.swap(st.moves);
        if (area_ && std::any_of(moves.begin(), moves.end(), [](const AlbumMove& m) { return m.artist; })) {
            std::unordered_set<uint64_t> here;
            for (uint32_t a = 0; a < area_->artists(); a++)
                here.insert(hash64(area_->str(area_->artist(a).name)));
            moves.erase(std::remove_if(moves.begin(), moves.end(),
                                       [&here](const AlbumMove& m) { return m.artist && here.count(m.first); }),
                        moves.end());
        }
        IdMoves ids;
        ids.swap(st.ids);
        LogDiff diff = scan_diff(so, st, shelf_[false].rows);
        std::string of = so.partial ? " of " + std::to_string(so.touched.size()) + " paths" : "";
        std::string raw = st.raw_why.empty() ? ""
                          : st.raw_failed
                              ? ", raw pass failed, " + std::to_string(st.raw_fails) + " since start: " + st.raw_why
                              : ", no raw pass: " + st.raw_why;
        log_event("funeos: scan%s %s: %u tracks, %u parsed, %u reused, %u removed, %u not read, %u unplayable in %lld "
                  "ms, raw %lld ms, %u changed dirs, peak anon %ld kB, %u books, %u to split, %u mp3 walks in %lld "
                  "ms%s%s%s%s%s%s%s%s\n",
                 of.c_str(),
                 st.status != ScanStatus::Done ? (st.status == ScanStatus::CardOut ? "card out" : "failed")
                 : st.confirmed                ? "unchanged (confirmed)"
                 : st.unchanged                ? "unchanged"
                                               : "done",
                 st.tracks, st.parsed, st.reused, st.removed, not_read_count(st.not_read, st.not_read_held),
                 st.unplayable,
                 (long long)st.ms, (long long)st.raw_ms, st.changed_dirs, st.peak_anon_kb,
                 next ? next->albums() - next->music_albums() : 0, st.reparse, st.walks, (long long)st.walk_ms,
                 st.sum_written ? ", tree.sum written" : "", st.sum_why.empty() ? "" : ", tree.sum not written: ",
                 st.sum_why.c_str(), raw.c_str(), st.unplayable ? ", unplayable first " : "",
                 st.unplayable_first.c_str(), st.error.empty() ? "" : ", ", st.error.c_str());
        bool fresh = next && next != cur, ids_left = true;
        if (o_.art_ids && fresh && st.status == ScanStatus::Done && ids_due(*next))
            next = first_ids(next, ids_left);
        std::shared_ptr<const Snapshot> view = next ? view_of(next) : nullptr;
        std::vector<uint32_t> nw;
        std::shared_ptr<const Folders> fs;
        std::shared_ptr<KeyTable> ks;
        std::shared_ptr<const AlbumArtistList> al;
        if (fresh) {
            const std::string& vd = view == next ? o_.data_dir : view_dir(view);
            nw = newest_albums(*view, vd, kNewest);
            fs = Folders::build(*view, vd + "/" + kPathsFile);
            ks = key_table(view);
            ks->genres = genre_list(view);
            al = artists_for(view);
            list_tables(*ks, view, al.get());
        }
        ArtistKeys keys;
        std::vector<uint64_t> base;
        bool done = next && st.status == ScanStatus::Done;
        if (lent && done && st.error.empty() && st.not_read.empty())
            drop_mark(so.writer_mark, mark0);
        long long keys_ms = 0;
        if (done) {
            publish_lists(build_playlists(*next, o_.data_dir, o_.root, st.playlists, o_.fs, st.not_read), gen, view);
            publish_eq(st.eq_files, gen);
            auto t0 = std::chrono::steady_clock::now();
            keys = artist_keys(*next);
            if (based_dir_ != dir_ && cur)
                base = keep_keys(*cur);
            auto t1 = std::chrono::steady_clock::now();
            keys_ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        }
        bool now_card, quitting, hash = false;
        bool due = o_.art_ids && done && ids_left && ids_due(*next);
        size_t kept = keys.keep.size(), left = 0, old = keys.old.size();
        {
            std::lock_guard<std::mutex> l(mu_);
            now_card = gen == card_gen_;
            quitting = quit_;
            sourceless = sourceless || sourceless_;
            diff.card = now_card ? mseq_.card.id : 0;
            fresh = fresh && now_card;
            last_ = st;
            if (now_card && (st.status == ScanStatus::Done || st.raw_defect)) {
                raw_faults_ = st.raw_faults;
                raw_card_ = dir_;
            }
            if (done && now_card) {
                if (based_dir_ != dir_) {
                    based_ = std::move(base);
                    based_dir_ = dir_;
                }
                std::vector<uint32_t> held = st.not_read_held;
                held.resize(st.not_read.size());
                for (size_t i = 0; i < held.size(); i++) {
                    auto it = std::lower_bound(last_not_read_.begin(), last_not_read_.end(), st.not_read[i]);
                    if (!held[i] && it != last_not_read_.end() && *it == st.not_read[i])
                        held[i] = last_held_[it - last_not_read_.begin()];
                }
                not_read_n_ = not_read_count(st.not_read, held);
                last_not_read_ = st.not_read;
                last_held_ = std::move(held);
                card_read_ = st.not_read.empty();
            }
            if (done && now_card && st.not_read.empty()) {
                std::set_difference(based_.begin(), based_.end(), keys.keep.begin(), keys.keep.end(),
                                    std::back_inserter(keys.left));
                left = keys.left.size();
                if (!held_) {
                    done_ = std::move(keys);
                    done_ready_ = true;
                }
            }
            if (fresh) {
                bool untold = ready_ && ready_card_.gen == gen && ready_card_.adopted;
                ready_ = view;
                ready_card_ = CardView{gen, gen, dir_, false, untold, true};
                newest_.swap(nw);
                folders_ = std::move(fs);
                keys_ = std::move(ks);
                search_.reset();
                artists_ = artists_on_ ? std::move(al) : nullptr;
                if (artists_)
                    artists_want_ = false;
                held_moves_.insert(held_moves_.end(), moves.begin(), moves.end());
                join_moves(held_ids_, ids);
                card_scanned_ = true;
                hand_moves();
                not_read_ = all_not_read();
            }
            bool again = st.error == "cancelled" && now_card;
            if (mseq_.scan_open && gen == mseq_.gen && !again) {
                mseq_.scan_open = false;
                mseq_.scan_end = st.status;
            }
            if (!again && asked > answered_) {
                answered_ = asked;
                answer_ = st.status;
                answer_ok_ = st.status == ScanStatus::Done && st.error.empty();
            }
            fails_ += !again && now_card &&
                      (st.status == ScanStatus::Failed || (st.status == ScanStatus::Done && !st.error.empty()));
            if (!again && now_card)
                card_fault_ = st.status != ScanStatus::Failed ? ScanFault::None
                              : st.no_room                    ? ScanFault::Room
                                                              : ScanFault::Failed;
            rebuilding_ = 0;
            if (again) {
                sourceless_ = sourceless;
                this->want(so.confirm);
                reparse_ = reparse_ || so.reparse;
                remode_ = remode_ || remode;
                if (so.partial && !full_)
                    touched_.insert(touched_.end(), so.touched.begin(), so.touched.end());
                else if (!so.partial)
                    full_ = true;
            } else if (remode && done && now_card && st.reparse) {
                this->want(false);
                full_ = true;
                touched_.clear();
            }
            hash = due && now_card && !held_;
            hashing_ = hash;
            scanning_ = false;
            if (held_)
                ack_ = gen_.load();
        }
        cv_.notify_all();
        if (on_scanned && !marked && !quitting) {
            marked = true;
            on_scanned();
        }
        if (done)
            log_info("funeos: scan artist keys %zu kept, %zu left, %zu old in %lld ms\n", kept, left, old, keys_ms);
        if (done && now_card && !quitting && st.error != "cancelled" && diff.card && log_seam.reconcile &&
            (!log_seam.area || diff.card != log_seam.area())) {
            struct statvfs v;
            diff.now = next;
            diff.before = cur;
            diff.read_only = statvfs(o_.root.c_str(), &v) == 0 && (v.f_flag & ST_RDONLY);
            diff.tracks = next->tracks();
            if (!sources.empty() && !sourceless)
                diff.hint = std::make_shared<const LogHint>(std::move(sources));
            log_seam.reconcile(diff);
        }
        if (fresh)
            cur = next;
        if (fresh || (done && now_card))
            signal_fd(efd_);
        if (fresh)
            publish_index(view);
        if (hash)
            art_ids(cur, gen);
    }
}

std::shared_ptr<const AlbumArtistList> Library::artists_for(const std::shared_ptr<const Snapshot>& s)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!artists_on_)
            return nullptr;
    }
    auto t0 = std::chrono::steady_clock::now();
    std::shared_ptr<const AlbumArtistList> a = album_artist_list(s);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    log_info("funeos: album artists %zu rows of %u in %lld ms\n", a->rows.size(), s->artists(), (long long)ms);
    return a;
}

void Library::publish_artists(const std::shared_ptr<const Snapshot>& s)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        artists_want_ = false;
    }
    std::shared_ptr<const AlbumArtistList> a = artists_for(s);
    if (!a)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!artists_on_)
            return;
        artists_ = std::move(a);
    }
    signal_fd(efd_);
}

void Library::publish_index(const std::shared_ptr<const Snapshot>& s)
{
    std::shared_ptr<const SearchIndex> x = search_index(s);
    {
        std::lock_guard<std::mutex> l(mu_);
        search_ = std::move(x);
    }
    signal_fd(efd_);
}

namespace {

constexpr int kFirstIdsMs = 300;

void say_ids(const IdsPass& p, const char* when)
{
    log_event("funeos: scan art ids %u albums, read %u, %llu bytes, carried %u, failed %u, pending %u, %u io errors in "
              "%lld ms%s%s\n",
              p.albums, p.read, (unsigned long long)p.bytes, p.carried, p.failed, p.pending, p.io, p.ms, when,
              p.stopped ? ", stopped" : "");
}

}

std::shared_ptr<const Snapshot> Library::first_ids(const std::shared_ptr<const Snapshot>& s, bool& left)
{
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(kFirstIdsMs);
    left = false;
    IdsPass p = ids_pass(*s, o_.root, cancel_, [this, &end, &left] {
        if (std::chrono::steady_clock::now() < end) {
            std::lock_guard<std::mutex> l(mu_);
            if (!want_ && !mount_want_ && formatted_.empty())
                return false;
        }
        left = true;
        return true;
    });
    left = left || p.stopped;
    say_ids(p, left ? ", more after the songs" : ", with the songs");
    std::shared_ptr<const Snapshot> ids = p.stopped ? nullptr : keep_ids(*s, std::move(p), !left);
    return ids ? ids : s;
}

std::shared_ptr<const Snapshot> Library::keep_ids(const Snapshot& s, IdsPass p, bool last)
{
    if (!p.ids)
        return nullptr;
    std::shared_ptr<const Snapshot> ids = Snapshot::with_album_cids(s, std::move(p.cids));
    if (!ids) {
        fprintf(stderr, "funeos: scan art ids: %u ids not published\n", p.ids);
        return nullptr;
    }
    std::string lib_path = o_.data_dir + "/" + kLibFile;
    bool lib = s.head().version != kLibVersion;
    std::string room = lib_room(o_.data_dir, lib ? (uint64_t)ids->head().body_bytes + sizeof(LibHeader) : 0);
    if (!room.empty())
        fprintf(stderr, "funeos: scan art ids: %s\n", room.c_str());
    else if (lib && !write_atomic(lib_path, ids->segments(), "", board::kDataMode))
        fprintf(stderr, "funeos: %s: write failed: %s\n", lib_path.c_str(), strerror(errno));
    else if (last)
        ids->write_ids(o_.data_dir, board::kDataMode);
    return ids;
}

void Library::art_ids(std::shared_ptr<const Snapshot>& cur, uint32_t gen)
{
    std::shared_ptr<const Snapshot> s = cur;
    IdsPass p = ids_pass(*s, o_.root, cancel_, [this, &s] {
        std::unique_lock<std::mutex> l(mu_);
        if (want_ || mount_want_ || !formatted_.empty())
            return true;
        if (!artists_want_ || !s->tracks())
            return false;
        l.unlock();
        publish_artists(s);
        return false;
    });
    say_ids(p, "");
    std::shared_ptr<const Snapshot> ids = p.stopped ? nullptr : keep_ids(*s, std::move(p), true);
    if (ids && publish_ids(ids, gen))
        cur = ids;
    {
        std::lock_guard<std::mutex> l(mu_);
        hashing_ = false;
        if (held_)
            ack_ = gen_.load();
    }
    cv_.notify_all();
}

bool Library::publish_ids(const std::shared_ptr<const Snapshot>& ids, uint32_t gen)
{
    std::shared_ptr<const Snapshot> v = view_of(ids);
    if (v != ids) {
        if (v && v == join_) {
            join_src_.clear();
            join_due_ = true;
        }
        return true;
    }
    std::vector<uint32_t> nw = newest_albums(*ids, o_.data_dir, kNewest);
    std::shared_ptr<const Folders> fs = Folders::build(*ids, o_.data_dir + "/" + kPathsFile);
    std::shared_ptr<KeyTable> ks = key_table(ids);
    ks->genres = genre_list(ids);
    std::shared_ptr<const AlbumArtistList> al = artists_for(ids);
    list_tables(*ks, ids, al.get());
    {
        std::lock_guard<std::mutex> l(mu_);
        if (gen != card_gen_)
            return false;
        if (!ready_) {
            ready_card_.scanned = false;
            ready_card_.adopted = false;
            ready_card_.ids = true;
            not_read_ = all_not_read();
            hand_moves();
        }
        ready_ = ids;
        newest_.swap(nw);
        folders_ = std::move(fs);
        keys_ = std::move(ks);
        search_.reset();
        artists_ = artists_on_ ? std::move(al) : nullptr;
        if (artists_)
            artists_want_ = false;
    }
    signal_fd(efd_);
    publish_index(ids);
    return true;
}

uint64_t album_key(const Snapshot& s, uint32_t album)
{
    const LibAlbum& a = s.album(album);
    if (!a.scope)
        return hash64_join(s.str(a.title), '\n', s.str(a.artist));
    return hash64(std::string(s.str(a.title)) + '\n' + s.str(a.artist) + '\n' + s.str(a.scope));
}

bool album_area(const Snapshot& s, uint32_t album)
{
    if (area_rel(s.prefix()))
        return true;
    PathRec pr;
    const LibAlbum& a = s.album(album);
    return s.prefix().empty() && a.count && s.path(s.album_track(a.first), pr) && area_rel(pr.path);
}

namespace {

uint32_t old_album_artist(const Snapshot& s, const LibTrack& tr)
{
    return !(tr.flags & kAlbumFixed) ? tr.artist : tr.album < s.albums() ? s.album(tr.album).artist : kNone;
}

}

std::vector<uint64_t> keep_keys(const Snapshot& s)
{
    std::vector<uint64_t> k;
    k.reserve(s.artists());
    for (uint32_t i = 0; i < s.artists(); i++)
        k.push_back(artist_key(s.str(s.artist(i).name)));
    std::sort(k.begin(), k.end());
    k.erase(std::unique(k.begin(), k.end()), k.end());
    return k;
}

std::vector<std::string> old_track_artists(const Snapshot& s, uint32_t track)
{
    const LibTrack& tr = s.track(track);
    uint32_t a = old_album_artist(s, tr);
    return split_artists({s.str(tr.artist)}, a != kNone ? s.str(a) : "");
}

ArtistKeys artist_keys(const Snapshot& s)
{
    ArtistKeys k;
    k.keep = keep_keys(s);
    std::vector<std::array<uint32_t, 3>> pairs;
    pairs.reserve(s.tracks());
    for (uint32_t i = 0; i < s.tracks(); i++) {
        const LibTrack& tr = s.track(i);
        pairs.push_back({tr.artist, old_album_artist(s, tr), i});
    }
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end(),
                            [](const auto& a, const auto& b) { return a[0] == b[0] && a[1] == b[1]; }),
                pairs.end());
    for (const auto& p : pairs)
        for (const std::string& n : old_track_artists(s, p[2]))
            k.old.push_back(artist_key(n));
    std::sort(k.old.begin(), k.old.end());
    k.old.erase(std::unique(k.old.begin(), k.old.end()), k.old.end());
    return k;
}

std::vector<uint32_t> newest_albums(const Snapshot& s, const std::string& dir, size_t n)
{
    std::vector<std::pair<uint32_t, uint32_t>> at(s.tracks());
    for (uint32_t i = 0; i < s.tracks(); i++)
        at[i] = {s.track(i).path, i};
    std::sort(at.begin(), at.end());
    std::vector<int64_t> newest(s.albums(), INT64_MIN);
    PathsReader r;
    PathRec rec;
    uint32_t off;
    if (r.open(dir + "/" + kPathsFile, s.head().paths_stamp))
        while (r.next(rec, off)) {
            auto it = std::lower_bound(at.begin(), at.end(), std::make_pair(off, 0u));
            if (it == at.end() || it->first != off || s.track(it->second).id != rec.id)
                continue;
            for (; it != at.end() && it->first == off; ++it) {
                const LibTrack& t = s.track(it->second);
                if (t.album < s.albums())
                    newest[t.album] = std::max(newest[t.album], rec.mtime);
            }
        }
    std::vector<uint32_t> order;
    for (uint32_t a = 0; a < s.albums(); a++)
        if (s.album(a).count)
            order.push_back(a);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) {
        return newest[x] != newest[y] ? newest[x] > newest[y] : x > y;
    });
    if (order.size() > n)
        order.resize(n);
    return order;
}

std::vector<Genre> genres(const Snapshot& s)
{
    std::vector<uint32_t> names;
    names.reserve(s.tracks());
    bool all = s.music_tracks() == s.tracks();
    for (uint32_t i = 0; i < s.tracks(); i++)
        if (s.track(i).genre && (all || !s.track(i).kind))
            names.push_back(s.track(i).genre);
    std::sort(names.begin(), names.end());
    std::vector<Genre> out;
    std::vector<uint32_t> held;
    std::unordered_map<uint64_t, size_t> at;
    for (size_t i = 0, j = 0; i < names.size(); i = j) {
        while (j < names.size() && names[j] == names[i])
            j++;
        uint32_t n = (uint32_t)(j - i);
        auto it = at.emplace(artist_key(s.str(names[i])), out.size());
        if (it.second) {
            out.push_back({names[i], n, 0});
            held.push_back(n);
            continue;
        }
        Genre& g = out[it.first->second];
        uint32_t& h = held[it.first->second];
        g.count += n;
        if (n > h || (n == h && strcmp(s.str(names[i]), s.str(g.name)) < 0)) {
            g.name = names[i];
            h = n;
        }
    }
    std::vector<std::string> keys;
    for (Genre& g : out) {
        SectionKey k = section_key(s.str(g.name), false);
        g.section = (uint8_t)k.letter;
        keys.push_back(std::move(k.sort));
    }
    std::vector<uint32_t> order(out.size());
    for (uint32_t i = 0; i < order.size(); i++)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        int c = keys[a].compare(keys[b]);
        if (c == 0)
            c = strcmp(s.str(out[a].name), s.str(out[b].name));
        return c != 0 ? c < 0 : a < b;
    });
    std::vector<Genre> sorted;
    sorted.reserve(out.size());
    for (uint32_t i : order)
        sorted.push_back(out[i]);
    return sorted;
}

std::shared_ptr<const GenreList> genre_list(const std::shared_ptr<const Snapshot>& s)
{
    auto l = std::make_shared<GenreList>();
    l->snap = s;
    if (!s)
        return l;
    l->rows = genres(*s);
    l->albums.resize(l->rows.size());
    std::unordered_map<uint64_t, size_t> at;
    for (size_t i = 0; i < l->rows.size(); i++)
        at[artist_key(s->str(l->rows[i].name))] = i;
    for (uint32_t i = 0; i < s->tracks(); i++) {
        uint32_t g = s->track(i).genre;
        if (g && !l->of.count(g)) {
            auto it = at.find(artist_key(s->str(g)));
            if (it != at.end())
                l->of[g] = it->second;
        }
    }
    for (uint32_t i = 0; i < s->music_albums(); i++) {
        uint32_t a = s->album_order(i);
        const LibAlbum& al = s->album(a);
        for (uint32_t k = 0; k < al.count; k++) {
            auto it = l->of.find(s->track(s->album_track(al.first + k)).genre);
            if (it == l->of.end())
                continue;
            std::vector<uint32_t>& v = l->albums[it->second];
            if (v.empty() || v.back() != a)
                v.push_back(a);
        }
    }
    return l;
}

uint32_t KeyTable::track(uint64_t id) const
{
    auto r = tracks(id);
    return r.first != r.second ? *r.first : kNone;
}

std::shared_ptr<KeyTable> key_table(const std::shared_ptr<const Snapshot>& s)
{
    auto k = std::make_shared<KeyTable>();
    k->snap = s;
    if (!s)
        return k;
    k->albums.resize(s->albums());
    for (uint32_t a = 0; a < s->albums(); a++)
        k->albums[a] = album_key(*s, a);
    k->ids.resize(s->tracks());
    for (uint32_t i = 0; i < s->tracks(); i++) {
        k->ids[i] = i;
        if (s->track(i).kind)
            k->books.push_back(i);
    }
    std::stable_sort(k->ids.begin(), k->ids.end(),
                     [&](uint32_t a, uint32_t b) { return s->track(a).id < s->track(b).id; });
    k->keys.reserve(k->ids.size());
    for (uint32_t i : k->ids)
        k->keys.push_back(s->track(i).id);
    return k;
}

std::shared_ptr<const SectionRows> song_rows(const Snapshot& s)
{
    auto r = std::make_shared<SectionRows>();
    r->rows.reserve(s.music_tracks() + (size_t)kSectionCount);
    for (uint32_t i = 0; i < s.music_tracks(); i++)
        r->push(s.track(s.song_order(i)).section, i);
    return r;
}

std::shared_ptr<const SectionRows> album_rows(const Snapshot& s)
{
    auto r = std::make_shared<SectionRows>();
    r->rows.reserve(s.music_albums() + (size_t)kSectionCount);
    for (uint32_t i = 0; i < s.music_albums(); i++)
        r->push(s.album(s.album_order(i)).section, s.album_order(i));
    return r;
}

std::shared_ptr<const SectionRows> artist_rows(const Snapshot& s, const AlbumArtistList* l)
{
    auto r = std::make_shared<SectionRows>();
    r->rows.reserve((l ? l->rows.size() : s.music_artists()) + (size_t)kSectionCount);
    if (l)
        for (uint32_t a : l->rows)
            r->push(a == kVariousRow ? l->various_section : s.artist(a).section, a);
    for (uint32_t i = 0; !l && i < s.music_artists(); i++)
        r->push(s.artist(s.artist_order(i)).section, s.artist_order(i));
    return r;
}

void list_tables(KeyTable& k, const std::shared_ptr<const Snapshot>& s, const AlbumArtistList* l)
{
    if (!s)
        return;
    k.song_rows = song_rows(*s);
    k.album_rows = album_rows(*s);
    if (!l)
        k.artist_rows = artist_rows(*s, nullptr);
}

std::shared_ptr<const GenreList> GenreCache::get(const std::shared_ptr<const Snapshot>& s)
{
    if (!s)
        return nullptr;
    if (!list_ || list_->snap.lock() != s)
        list_ = genre_list(s);
    return list_;
}

std::vector<uint32_t> genre_tracks(const Snapshot& s, uint32_t name)
{
    std::vector<uint32_t> out;
    if (name == 0)
        return out;
    uint64_t want = artist_key(s.str(name));
    std::unordered_map<uint32_t, bool> same;
    for (uint32_t i = 0; i < s.music_tracks(); i++) {
        uint32_t t = s.song_order(i), g = s.track(t).genre;
        if (!g)
            continue;
        auto it = same.find(g);
        if (it == same.end())
            it = same.emplace(g, artist_key(s.str(g)) == want).first;
        if (it->second)
            out.push_back(t);
    }
    return out;
}

std::vector<uint32_t> artist_albums(const Snapshot& s, uint32_t artist)
{
    std::vector<uint32_t> out;
    if (artist >= s.artists())
        return out;
    const LibArtist& a = s.artist(artist);
    for (uint32_t k = 0, n = s.artist_music(artist); k < n; k++) {
        uint32_t al = s.track(s.artist_track(a.first + k)).album;
        if (al < s.albums() && std::find(out.begin(), out.end(), al) == out.end())
            out.push_back(al);
    }
    return out;
}

std::shared_ptr<const AlbumArtistList> album_artist_list(const std::shared_ptr<const Snapshot>& s)
{
    auto l = std::make_shared<AlbumArtistList>();
    l->snap = s;
    if (!s)
        return l;
    const Snapshot& sn = *s;
    uint32_t nr = sn.artists(), na = sn.albums();
    std::unordered_map<uint64_t, uint32_t> rows;
    rows.reserve(nr);
    for (uint32_t i = 0; i < nr; i++)
        rows.emplace(artist_key(sn.str(sn.artist(i).name)), i);
    uint64_t various = artist_key(kVariousArtists);
    std::vector<uint32_t> order(sn.music_albums());
    for (uint32_t i = 0; i < order.size(); i++)
        order[i] = sn.album_order(i);
    std::sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) {
        uint16_t xy = sn.album(x).year, yy = sn.album(y).year;
        return xy != yy ? xy < yy : x < y;
    });
    std::unordered_map<uint32_t, uint32_t> head_of;
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    pairs.reserve(order.size());
    for (uint32_t a : order) {
        const LibAlbum& al = sn.album(a);
        if (!al.count)
            continue;
        auto it = head_of.find(al.artist);
        if (it == head_of.end()) {
            uint64_t k = artist_key(sn.str(al.artist));
            auto r = rows.find(k);
            it = head_of.emplace(al.artist, r != rows.end() ? r->second : k == various ? kVariousRow : kNone).first;
        }
        if (it->second != kNone) {
            pairs.push_back({it->second, a});
            continue;
        }
        size_t from = pairs.size();
        for (uint32_t k = 0; k < al.count; k++) {
            uint32_t t = sn.album_track(al.first + k);
            for (uint32_t j = sn.track(t).artist_first; j < sn.track_artists_end(t); j++) {
                uint32_t row = sn.track_artist(j);
                if (std::none_of(pairs.begin() + (long)from, pairs.end(),
                                 [&](const auto& p) { return p.first == row; }))
                    pairs.push_back({row, a});
            }
        }
    }
    std::vector<uint8_t> held(nr, 0);
    bool vheld = false;
    for (const auto& p : pairs) {
        if (p.first == kVariousRow)
            vheld = true;
        else
            held[p.first] = 1;
    }
    size_t music = 0;
    for (uint32_t i = 0; i < nr; i++) {
        uint32_t r = sn.artist_order(i);
        if (held[r])
            l->rows.push_back(r);
        if (i + 1 == sn.music_artists())
            music = l->rows.size();
    }
    if (vheld) {
        SectionKey vk = section_key(kVariousArtists, true);
        l->various_section = (uint8_t)vk.letter;
        auto at = std::upper_bound(l->rows.begin(), l->rows.begin() + (long)music, vk.sort,
                                   [&](const std::string& v, uint32_t r) {
                                       return v < section_key(sn.str(sn.artist(r).name), true).sort;
                                   });
        l->rows.insert(at, kVariousRow);
    }
    l->pos.assign(nr, kNone);
    for (uint32_t i = 0; i < l->rows.size(); i++)
        if (l->rows[i] == kVariousRow)
            l->various = i;
        else
            l->pos[l->rows[i]] = i;
    l->first.assign(l->rows.size() + 1, 0);
    l->head_first.assign((size_t)na + 1, 0);
    for (const auto& p : pairs) {
        l->first[l->at(p.first) + 1]++;
        l->head_first[p.second + 1]++;
    }
    for (size_t i = 1; i < l->first.size(); i++)
        l->first[i] += l->first[i - 1];
    for (size_t i = 1; i < l->head_first.size(); i++)
        l->head_first[i] += l->head_first[i - 1];
    l->albums.resize(pairs.size());
    l->heads.resize(pairs.size());
    std::vector<uint32_t> at(l->first.begin(), l->first.end() - 1);
    std::vector<uint32_t> head_at(l->head_first.begin(), l->head_first.end() - 1);
    for (const auto& p : pairs) {
        l->albums[at[l->at(p.first)]++] = p.second;
        l->heads[head_at[p.second]++] = p.first;
    }
    l->table = artist_rows(sn, l.get());
    return l;
}

const char* artist_name(const Snapshot& s, uint32_t artist)
{
    return artist == kVariousRow ? kVariousArtists : artist < s.artists() ? s.str(s.artist(artist).name) : "";
}

std::vector<uint32_t> artist_albums(const Snapshot& s, const AlbumArtistList* l, uint32_t artist)
{
    uint32_t at = l ? l->at(artist) : kNone;
    if (at == kNone)
        return artist_albums(s, artist);
    return std::vector<uint32_t>(l->albums.begin() + l->first[at], l->albums.begin() + l->first[at + 1]);
}

std::vector<uint32_t> artist_songs(const Snapshot& s, const AlbumArtistList* l, uint32_t artist)
{
    std::vector<uint32_t> out;
    uint32_t at = l ? l->at(artist) : kNone;
    if (at != kNone) {
        for (uint32_t i = l->first[at]; i < l->first[at + 1]; i++) {
            const LibAlbum& a = s.album(l->albums[i]);
            for (uint32_t k = 0; k < a.count; k++)
                out.push_back(s.album_track(a.first + k));
        }
        return out;
    }
    if (artist >= s.artists())
        return out;
    const LibArtist& a = s.artist(artist);
    for (uint32_t k = 0, n = s.artist_music(artist); k < n; k++)
        out.push_back(s.artist_track(a.first + k));
    return out;
}

std::vector<uint32_t> album_heads(const AlbumArtistList& l, uint32_t album)
{
    if ((uint64_t)album + 1 >= l.head_first.size())
        return {};
    return std::vector<uint32_t>(l.heads.begin() + l.head_first[album], l.heads.begin() + l.head_first[album + 1]);
}

bool artist_row(const Snapshot& s, const AlbumArtistList* l, uint32_t artist)
{
    return artist < s.artists() || (l && l->has(artist));
}

std::vector<std::string> track_info(const Snapshot& s, uint32_t track, std::string& path, int* genre_row,
                                    std::vector<std::string>* keys)
{
    static const char* const kCodec[] = {"", "flac", "alac", "mp3", "aac", "wav", "ape", "dsf", "dff", "vorbis",
                                         "opus", "wavpack", "aiff", "caf"};
    std::vector<std::string> out;
    auto put = [&](const char* key, std::string line) {
        if (keys)
            keys->push_back(key);
        out.push_back(std::move(line));
    };
    path.clear();
    if (keys)
        keys->clear();
    if (genre_row)
        *genre_row = -1;
    if (track >= s.tracks())
        return out;
    const LibTrack& t = s.track(track);
    if (t.album < s.albums() && *s.str(s.album(t.album).title))
        put("album", s.str(s.album(t.album).title));
    if (t.genre && *s.str(t.genre)) {
        if (genre_row)
            *genre_row = (int)out.size();
        put("genre", s.str(t.genre));
    }
    if (t.year)
        put("year", std::to_string(t.year));
    if (t.codec && t.codec < sizeof kCodec / sizeof *kCodec)
        put("format", kCodec[t.codec]);
    if (t.rate)
        put("rate", std::to_string(t.rate) + " hz");
    Codec c = (Codec)t.codec;
    if ((c == Codec::Dsf || c == Codec::Dff || (c == Codec::WavPack && t.depth == 1)) && t.rate >= 44100)
        put("dsd", "dsd" + std::to_string(t.rate / 44100));
    else if (((c == Codec::Flac || c == Codec::Alac || c == Codec::Wav || c == Codec::Ape || c == Codec::Aiff ||
               c == Codec::Caf) && t.depth) || (c == Codec::WavPack && t.depth > 1))
        put("bits", std::to_string(t.depth) + " bit");
    if (t.channels)
        put("channels", t.channels == 2   ? "stereo"
                        : t.channels == 1 ? "mono"
                                          : std::to_string(t.channels) + " channels");
    PathRec rec;
    if (!s.path(track, rec))
        return out;
    uint64_t file_ms = (uint64_t)t.begin_ms + t.dur_ms;
    if (track_sub(t))
        for (uint32_t i = 0; i < s.tracks() && file_ms; i++) {
            const LibTrack& o = s.track(i);
            if (o.path == t.path)
                file_ms = o.dur_ms ? std::max<uint64_t>(file_ms, (uint64_t)o.begin_ms + o.dur_ms) : 0;
        }
    if (file_ms && rec.size > 0)
        put("bitrate", std::to_string(((uint64_t)rec.size * 8 + file_ms / 2) / file_ms) + " kbps");
    if (t.dur_ms) {
        char d[32];
        snprintf(d, sizeof d, "%u:%02u", t.dur_ms / 60000, t.dur_ms / 1000 % 60);
        put("duration", d);
    }
    if (rec.size >= 0)
        put("size", size_mb_word((uint64_t)rec.size));
    path = rec.path;
    return out;
}

}
