#include "shelfread.h"

#include <algorithm>
#include <cstdio>
#include <poll.h>
#include <string_view>
#include <sys/wait.h>

#include "../core/clock.h"
#include "../lib/util.h"

namespace fd {

namespace {

constexpr int kShelfPollMs = 25;
constexpr int64_t kShelfQuitMs = 1000;
constexpr int64_t kShelfKeepMs = 2000;
constexpr uint64_t kBookArtSalt = 0x65707562636f7665ull;

uint64_t book_art_id(const ReadBook& b)
{
    uint64_t v[3] = {b.size, (uint64_t)b.mtime, b.hash};
    return hash64(std::string_view((const char*)v, sizeof v), kBookArtSalt);
}

void refuse(ShelfRow& row, const std::string& path, ReadPart part, ReadWhy why, const char* word)
{
    row.state = ShelfState::Refused;
    row.part = (uint8_t)part;
    row.why = (uint8_t)why;
    fprintf(stderr, "funeos: book %016llx: %s %s\n", (unsigned long long)hash64(path),
            part == ReadPart::None ? "shelf" : read_part_name(part), word);
}

void no_cover(const std::string& path, const char* why)
{
    fprintf(stderr, "funeos: book %016llx: no cover, %s\n", (unsigned long long)hash64(path), why);
}

std::string ended(int st)
{
    if (st >= 0 && WIFSIGNALED(st))
        return "its helper ended, signal " + std::to_string(WTERMSIG(st));
    if (st >= 0 && WIFEXITED(st))
        return "its helper ended, exit " + std::to_string(WEXITSTATUS(st));
    return "its helper ended, status not read";
}

const char* cover_word(ShelfCover c)
{
    return c == ShelfCover::Slow ? "slow" : c == ShelfCover::Large ? "too large" : "broken";
}

void fill(ShelfRow& row, const ShelfRec& rec, const ReadBook& b)
{
    row.state = ShelfState::Ok;
    row.part = row.why = 0;
    row.title.assign(rec.title, rec.title_n);
    row.creator.assign(rec.creator, rec.creator_n);
    row.lang.assign(rec.lang, rec.lang_n);
    row.mode = (uint8_t)rec.mode;
    row.dir = (uint8_t)rec.dir;
    row.art = rec.px ? book_art_id(b) : 0;
}

}

ShelfReader::ShelfReader(ReadBase& base, std::string run_dir)
    : base_(base), owner_(ReadRole::Shelf, base), run_(std::move(run_dir))
{
}

const char* ShelfReader::rules() const { return FUNEOS_READ_RULES; }

ShelfGot ShelfReader::read(const std::string& path, ShelfRow& row, const std::function<ShelfStop()>& stop)
{
#ifdef FD_ALSA
    read_start(base_, run_);
#endif
    if (!read_usable(base_) || owner_.live())
        return ShelfGot::Off;
    ReadBook book;
    ReadWhy why;
    ReadOpen o = read_book_open(path, (uint64_t)row.size, row.mtime, book, why);
    if (o == ReadOpen::Refused) {
        refuse(row, path, ReadPart::Zip, why, read_why_name(why));
        return ShelfGot::Done;
    }
    if (o != ReadOpen::Ok)
        return ShelfGot::Run;
    std::string cut;
    ShelfGot got = run(path, book, true, row, stop, cut);
    if (!cut.empty()) {
        no_cover(path, cut.c_str());
        got = run(path, book, false, row, stop, cut);
    }
    read_book_close(book);
    return got;
}

ShelfGot ShelfReader::run(const std::string& path, const ReadBook& book, bool cover, ShelfRow& row,
                          const std::function<ShelfStop()>& stop, std::string& cut)
{
    cut.clear();
    int64_t now = clock_ms(CLOCK_MONOTONIC), quit_by = -1;
    if (owner_.spawn(book, nullptr, now) != ReadClass::None)
        return owner_.no_room() ? ShelfGot::Room : ShelfGot::Run;
    ShelfGot got = ShelfGot::Run;
    bool over = false;
    auto take = [&](const ReadResult& r) {
        if (over)
            return;
        if (r.cls == ReadClass::None && r.kind == ReadKind::Ready) {
            over = !owner_.ask(ReadKind::Shelf, cover ? 0 : kShelfNoCover, owner_.payload_size(), now);
            return;
        }
        over = true;
        if (r.cls == ReadClass::Run) {
            got = owner_.no_room() ? ShelfGot::Room : ShelfGot::Run;
            return;
        }
        if (cover && r.cls != ReadClass::None) {
            if (r.reply.status == (uint8_t)ReadStatus::Ok)
                cut = ended(owner_.end_status());
            else if (r.reply.status == (uint8_t)ReadStatus::Io)
                cut = "not read";
        }
        if (!cut.empty())
            return;
        got = ShelfGot::Done;
        row.hash = book.hash;
        if (r.cls == ReadClass::Time) {
            if (row.state == ShelfState::Slow)
                refuse(row, path, ReadPart::None, ReadWhy::None, "time");
            else
                row.state = ShelfState::Slow;
            return;
        }
        if (r.cls == ReadClass::Book) {
            bool refused = r.reply.status == (uint8_t)ReadStatus::Refused && r.reply.part < (uint8_t)ReadPart::Count &&
                           r.reply.why < (uint8_t)ReadWhy::Count;
            refuse(row, path, refused ? (ReadPart)r.reply.part : ReadPart::None,
                   refused ? (ReadWhy)r.reply.why : ReadWhy::None,
                   refused ? read_why_name((ReadWhy)r.reply.why) : "helper");
            return;
        }
        Arena a;
        ShelfRec rec;
        if (!a.init(Arena::taken(r.reply.length))) {
            got = ShelfGot::Run;
            owner_.end();
            return;
        }
        if (const char* bad = blob_shelf(owner_.payload(), r.reply, owner_.seq(), owner_.payload_size(), a, rec)) {
            owner_.fail();
            if (cover) {
                cut = std::string("bad reply, ") + bad;
                return;
            }
            refuse(row, path, ReadPart::None, ReadWhy::None, bad);
            return;
        }
        owner_.end();
        if (rec.px && keep) {
            ArtSource s;
            s.id = book_art_id(book);
            s.path = path;
            s.mtime = book.mtime;
            s.size = (int64_t)book.size;
            int64_t by = clock_ms(CLOCK_MONOTONIC) + kShelfKeepMs;
            while (!keep(s, rec.px)) {
                bool end = stop() != ShelfStop::Go;
                if (end || clock_ms(CLOCK_MONOTONIC) >= by) {
                    got = end ? ShelfGot::Stopped : ShelfGot::Room;
                    return;
                }
                ::poll(nullptr, 0, kShelfPollMs);
            }
        }
        fill(row, rec, book);
        if (rec.cover > ShelfCover::Ok)
            no_cover(path, cover_word(rec.cover));
    };
    ReadResult r;
    while (owner_.live()) {
        now = clock_ms(CLOCK_MONOTONIC);
        ShelfStop s = stop();
        if (s != ShelfStop::Go) {
            if (!over)
                got = ShelfGot::Stopped;
            over = true;
            owner_.end();
        }
        if (s == ShelfStop::Quit && quit_by < 0)
            quit_by = now + kShelfQuitMs;
        if (quit_by >= 0 && now >= quit_by)
            break;
        while (owner_.poll(now, r))
            take(r);
        if (!owner_.live())
            break;
        pollfd fds[2];
        nfds_t n = 0;
        for (int fd : {owner_.ctl(), owner_.log()})
            if (fd >= 0)
                fds[n++] = pollfd{fd, POLLIN, 0};
        int64_t at = owner_.next_at(now);
        ::poll(fds, n, at < 0 ? kShelfPollMs : (int)std::clamp<int64_t>(at - now, 0, kShelfPollMs));
    }
    while (owner_.poll(now, r))
        take(r);
    return got;
}

}
