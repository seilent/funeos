#include "reader.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <type_traits>
#include <unistd.h>
#include <utility>

#include "../core/clock.h"
#include "../core/gesture.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../read/text.h"
#include "accent.h"
#include "palette.h"
#include "roles.h"
#include "size.h"

namespace fd {

namespace {

constexpr int kReadIoClass = 2, kReadIoLevel = 7, kReadThreadNice = 10;
constexpr size_t kReadThreadStack = 256u << 10;
constexpr int64_t kReadQuitMs = 1000;

std::string status_field(const std::string& s, const char* name)
{
    size_t at = s.find(name);
    if (at == std::string::npos)
        return "-";
    at += strlen(name);
    size_t end = s.find('\n', at);
    std::string v = s.substr(at, end == std::string::npos ? std::string::npos : end - at);
    size_t a = v.find_first_not_of(" \t"), b = v.find_last_not_of(" \t");
    return a == std::string::npos ? "-" : v.substr(a, b - a + 1);
}

std::string_view pool_str(const BookModel& m, const BlobStr& s) { return std::string_view(m.pool + s.off, s.len); }

}

BookReader::BookReader(ReadBase& base, std::string run_dir)
    : base_(base), owner_(ReadRole::Open, base), space_(base.room), run_(std::move(run_dir))
{
}

BookReader::~BookReader() { stop(); }

bool BookReader::start()
{
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    req_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    return efd_ >= 0 && req_ >= 0;
}

bool BookReader::run()
{
    if (th_on_ || run_tried_)
        return th_on_;
    run_tried_ = true;
#ifdef FD_ALSA
    if (!run_.empty())
        read_start(base_, run_);
#endif
    pthread_attr_t at;
    if (efd_ >= 0 && req_ >= 0 && pthread_attr_init(&at) == 0) {
        th_on_ =
            pthread_attr_setstacksize(&at, kReadThreadStack) == 0 && pthread_create(&th_, &at, entry, this) == 0;
        pthread_attr_destroy(&at);
    }
    if (th_on_)
        pthread_setname_np(th_, "fd-read");
    else
        fprintf(stderr, "funeos: read: fd-read not started, no book opens this run\n");
    return th_on_;
}

void BookReader::stop()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
        want_.gen = 0;
    }
    poke();
    if (th_on_)
        pthread_join(th_, nullptr);
    th_on_ = false;
    for (int* f : {&efd_, &req_})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
}

uint32_t BookReader::open(const std::string& path, uint64_t size, int64_t mtime)
{
    uint32_t gen;
    {
        std::lock_guard<std::mutex> l(mu_);
        gen = ++next_gen_ ? next_gen_ : ++next_gen_;
        want_ = Want{};
        want_.gen = gen;
        want_.path = path;
        want_.size = size;
        want_.mtime = mtime;
    }
    poke();
    return gen;
}

void BookReader::close(uint32_t gen)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (want_.gen != gen)
            return;
        want_.gen = 0;
    }
    poke();
}

void BookReader::load(uint32_t gen, uint32_t spine, uint32_t keep, bool shift, bool wait)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (want_.gen != gen)
            return;
        want_.seq++;
        want_.spine = spine;
        want_.keep = keep;
        want_.shift = shift;
        want_.wait = wait;
    }
    poke();
}

void BookReader::image(uint32_t gen, uint32_t entry)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (want_.gen != gen)
            return;
        want_.img_seq++;
        want_.img = entry;
    }
    poke();
}

std::vector<uint8_t> BookReader::take_image()
{
    std::lock_guard<std::mutex> l(mu_);
    return std::exchange(img_bytes_, {});
}

bool BookReader::take(BookNews& out)
{
    std::lock_guard<std::mutex> l(mu_);
    if (news_.empty()) {
        uint64_t v;
        ssize_t n = ::read(efd_, &v, sizeof v);
        (void)n;
        return false;
    }
    out = news_.front();
    news_.pop_front();
    return true;
}

void BookReader::poke()
{
    uint64_t one = 1;
    if (req_ >= 0) {
        ssize_t n = ::write(req_, &one, sizeof one);
        (void)n;
    }
}

void BookReader::post(BookNews n)
{
    std::lock_guard<std::mutex> l(mu_);
    news_.push_back(n);
    signal();
}

void BookReader::signal()
{
    uint64_t one = 1;
    ssize_t w = ::write(efd_, &one, sizeof one);
    (void)w;
}

void BookReader::room_note()
{
    bool on = wants_room();
    if (on != std::exchange(roomless_, on) && on)
        signal();
}

void* BookReader::entry(void* self)
{
    static_cast<BookReader*>(self)->loop();
    return nullptr;
}

void BookReader::loop()
{
    lower_priority(kReadThreadNice, false);
    syscall(SYS_ioprio_set, 1, (int)self_tid(), kReadIoClass << 13 | kReadIoLevel);
    int64_t quit_at = -1;
    for (;;) {
        Want w;
        bool quit;
        {
            std::lock_guard<std::mutex> l(mu_);
            w = want_;
            quit = quit_;
        }
        int64_t now = clock_ms(CLOCK_MONOTONIC);
        if (quit && quit_at < 0)
            quit_at = now;
        if (gen_ && w.gen != gen_)
            finish(now);
        if (!gen_ && !quit && w.gen && w.gen != served_)
            begin(w, now);
        if (gen_ && !ending_)
            serve(w, now);
        if (quit && (!gen_ || now - quit_at >= kReadQuitMs))
            return;
        room_note();
        wait(now);
    }
}

void BookReader::begin(const Want& w, int64_t now)
{
    gen_ = served_ = w.gen;
    seq_ = w.seq;
    img_seq_ = w.img_seq;
    img_part_ = 0;
    img_all_ = {};
    key_ = hash64(w.path);
    open_ = dead_ = ending_ = launching_ = false;
    need_open_ = full_ = book_full_ = false;
    ReadWhy why;
    ReadOpen o = read_book_open(w.path, w.size, w.mtime, book_, why);
    if (o != ReadOpen::Ok) {
        fail(o == ReadOpen::Refused ? ReadClass::Book : ReadClass::Run, "zip",
             o == ReadOpen::Absent    ? "absent"
             : o == ReadOpen::Changed ? "changed"
             : o == ReadOpen::Refused ? read_why_name(why)
                                      : "io",
             o == ReadOpen::Refused && why == ReadWhy::Big);
        return;
    }
    launch(now);
}

void BookReader::launch(int64_t now)
{
    ReadClass c = owner_.spawn(book_, &space_, now, full_ || book_full_);
    launching_ = c != ReadClass::None && owner_.room_held();
    if (launching_)
        return;
    if (c != ReadClass::None) {
        fail(c, "helper", "spawn");
        return;
    }
    spawn_ = owner_.spawns();
    full_ = false;
    if (!space_.open()) {
        fail(ReadClass::Run, "size", "arena");
        return;
    }
    need_open_ = true;
}

void BookReader::serve(const Want& w, int64_t now)
{
    ReadResult r;
    while (owner_.poll(now, r))
        if (!dead_)
            handle(r, now);
    if (launching_ && !dead_ && !owner_.live())
        launch(now);
    bool item = w.seq != seq_;
    if (dead_ || !open_ || (!item && w.img_seq == img_seq_) || owner_.busy())
        return;
    if (item && w.shift && shifted_ != w.seq) {
        shifted_ = w.seq;
        shift();
    }
    if (!owner_.live()) {
        ReadClass c = owner_.spawn(book_, &space_, now, full_ || book_full_, item && w.wait);
        if (c != ReadClass::None) {
            if (!owner_.room_held() && owner_.no_room())
                put_off(w, item);
            else if (!owner_.room_held())
                fail(c, "helper", "spawn");
            return;
        }
        spawn_ = owner_.spawns();
        full_ = false;
        need_open_ = true;
        return;
    }
    if (!owner_.ready() || need_open_)
        return;
    if (!item) {
        img_seq_ = w.img_seq;
        asked_img_ = w.img;
        img_part_ = 0;
        img_all_ = {};
        if (asked_img_ < model_.entries)
            ask(ReadKind::Image, asked_img_, now);
        return;
    }
    seq_ = w.seq;
    if (w.spine >= model_.spines) {
        fail(ReadClass::Book, "opf", "spine");
        return;
    }
    uint32_t keep = std::min({w.keep, depth_, kReadLoads - 1});
    space_.arena()->rewind(keep ? stack_[keep - 1].end : mark_);
    for (uint32_t i = keep; i < kReadLoads; i++)
        stack_[i] = Held{};
    depth_ = keep;
    asked_spine_ = w.spine;
    asked_keep_ = keep;
    ask(ReadKind::Item, w.spine, now);
}

bool BookReader::ask(ReadKind kind, uint32_t index, int64_t now)
{
    if (owner_.ask(kind, index, owner_.payload_size(), now))
        return true;
    ReadResult r;
    while (owner_.poll(now, r))
        if (!dead_ && r.spawn == spawn_ && r.cls != ReadClass::None)
            fail(r.cls, "helper", read_class_name(r.cls));
    fail(ReadClass::Run, "helper", "ask");
    return false;
}

void BookReader::again(ReadKind kind)
{
    full_ = full_ || owner_.full();
    if (kind == ReadKind::Item)
        seq_--;
    if (kind == ReadKind::Image)
        img_seq_--;
    asked_spine_ = asked_img_ = kReadNone;
    launching_ = !open_;
    owner_.end();
}

void BookReader::put_off(const Want& w, bool item)
{
    log_event("funeos: book %016llx: no memory for %s %u\n", (unsigned long long)key_, item ? "spine item" : "picture",
              (unsigned)(item ? w.spine : w.img));
    full_ = false;
    space_.settle();
    (item ? seq_ : img_seq_) = item ? w.seq : w.img_seq;
    BookNews n;
    n.kind = item ? BookNews::Kind::Short : BookNews::Kind::Image;
    n.gen = gen_;
    n.spine = item ? w.spine : w.img;
    n.cls = ReadClass::Run;
    post(n);
    poke();
}

bool BookReader::larger(const ReadResult& r)
{
    if (r.cls != ReadClass::Book || r.reply.status != (uint8_t)ReadStatus::Refused ||
        r.reply.part != (uint8_t)ReadPart::Size || r.reply.why != (uint8_t)ReadWhy::Arena || owner_.full())
        return false;
    log_event("funeos: book %016llx: %s over the first helper, a full one is asked\n", (unsigned long long)key_,
              r.kind == ReadKind::Open ? "index" : r.kind == ReadKind::Item ? "chapter" : "picture");
    full_ = true;
    book_full_ = book_full_ || r.kind == ReadKind::Open;
    again(r.kind);
    return true;
}

void BookReader::handle(const ReadResult& r, int64_t now)
{
    if (r.spawn != spawn_ || larger(r))
        return;
    if (r.kind == ReadKind::Image) {
        image_got(r, now);
        return;
    }
    if (r.cls != ReadClass::None) {
        bool refused = r.reply.status == (uint8_t)ReadStatus::Refused;
        bool large = refused && r.reply.part == (uint8_t)ReadPart::Size &&
                     (r.reply.why == (uint8_t)ReadWhy::Runs || r.reply.why == (uint8_t)ReadWhy::Big ||
                      r.reply.why == (uint8_t)ReadWhy::Arena);
        if (large && open_ && r.kind == ReadKind::Item && asked_spine_ != kReadNone) {
            fprintf(stderr, "funeos: book %016llx: %s %s, spine item %u left out\n", (unsigned long long)key_,
                    read_part_name((ReadPart)r.reply.part), read_why_name((ReadWhy)r.reply.why),
                    (unsigned)asked_spine_);
            BookNews n;
            n.kind = BookNews::Kind::Large;
            n.gen = gen_;
            n.spine = std::exchange(asked_spine_, kReadNone);
            post(n);
            return;
        }
        fail(r.cls, refused ? read_part_name((ReadPart)r.reply.part) : "helper",
             refused                                     ? read_why_name((ReadWhy)r.reply.why)
             : r.reply.status == (uint8_t)ReadStatus::Io ? "io"
                                                         : read_class_name(r.cls),
             large);
        return;
    }
    if (r.kind == ReadKind::Ready) {
        if (need_open_)
            ask(ReadKind::Open, 0, now);
        return;
    }
    if (r.kind == ReadKind::Open) {
        need_open_ = false;
        if (!open_ && opened(r)) {
            BookNews n;
            n.kind = BookNews::Kind::Opened;
            n.gen = gen_;
            post(n);
        }
        return;
    }
    if (r.kind == ReadKind::Item)
        item(r);
}

void BookReader::image_got(const ReadResult& r, int64_t now)
{
    BookNews n;
    n.kind = BookNews::Kind::Image;
    n.gen = gen_;
    n.spine = std::exchange(asked_img_, kReadNone);
    if (n.spine >= model_.entries)
        return;
    const BlobEntry& e = model_.entry[n.spine];
    const char* bad = r.cls != ReadClass::None ? read_class_name(r.cls)
                                               : blob_image(owner_.payload(), r.reply, owner_.seq(),
                                                            owner_.payload_size(), e, img_part_, img_all_);
    if (bad)
        fprintf(stderr, "funeos: book %016llx: picture %u not read, %s\n", (unsigned long long)key_,
                (unsigned)n.spine, bad);
    if (bad && r.cls == ReadClass::None)
        owner_.fail();
    n.at = !bad;
    n.cls = r.cls;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (want_.gen != gen_ || want_.img_seq != img_seq_)
            return;
        if (!bad && img_all_.size() == e.usize)
            img_bytes_ = std::exchange(img_all_, {});
    }
    if (!bad && !img_all_.empty()) {
        asked_img_ = n.spine;
        ask(ReadKind::Image, ++img_part_ << 16 | asked_img_, now);
        return;
    }
    post(n);
}

bool BookReader::opened(const ReadResult& r)
{
    if (!room_for(kReadOpenTakes - Arena::taken(kOpenBlobMax) + Arena::taken(r.reply.length)) && !space_.whole()) {
        space_.widen();
        again(ReadKind::Open);
        return false;
    }
    Arena& a = *space_.arena();
    if (const char* bad = blob_open(owner_.payload(), r.reply, owner_.seq(), book_.size, a, model_)) {
        owner_.fail();
        fail(ReadClass::Book, "open", bad);
        return false;
    }
    std::string_view ident = pool_str(model_, model_.meta->ident), title = pool_str(model_, model_.meta->title);
    if (!ident.empty())
        key_ = hash64_join(ident, '\n', title);
    firsts_ = (uint32_t*)a.alloc((size_t)model_.spines * sizeof(uint32_t));
    counts_ = (uint32_t*)a.alloc((size_t)model_.spines * sizeof(uint32_t));
    bool ok = firsts_ && counts_ && index_.exact(a, kPagesMax);
    for (FlowLaid& l : laid_)
        ok = ok && flow_laid(a, l);
    if (!ok || a.used() > kReadOpenTakes) {
        fail(ReadClass::Run, "size", "arena");
        return false;
    }
    std::fill(firsts_, firsts_ + model_.spines, kReadNone);
    std::fill(counts_, counts_ + model_.spines, kReadNone);
    mark_ = a.used();
    depth_ = 0;
    open_ = true;
    log_event("funeos: read open: %u spine items, %u toc entries, title %016llx\n", model_.spines, model_.tocs,
              (unsigned long long)hash64(title));
    helper_note();
    return true;
}

void BookReader::shift()
{
    size_t by = stack_[0].end - mark_;
    if (depth_ < kReadLoads || !space_.arena()->shift(stack_[0].end, mark_)) {
        depth_ = 0;
        return;
    }
    auto down = [by](auto& p) {
        if (p)
            p = (std::remove_reference_t<decltype(p)>)((const char*)p - by);
    };
    ItemRuns& r = stack_[1].runs;
    down(r.text);
    down(r.pool);
    down(r.style);
    down(r.span);
    down(r.block);
    down(r.ruby);
    down(r.pic);
    down(r.anchor);
    stack_[1].end -= by;
    stack_[0] = stack_[1];
    stack_[1] = Held{};
    depth_ = 1;
    BookNews n;
    n.kind = BookNews::Kind::Moved;
    n.gen = gen_;
    n.spine = stack_[0].spine;
    post(n);
}

void BookReader::item(const ReadResult& r)
{
    Arena& a = *space_.arena();
    BookNews n;
    n.gen = gen_;
    n.spine = asked_spine_;
    asked_spine_ = kReadNone;
    size_t takes = Arena::taken(r.reply.length);
    if (!room_for(takes)) {
        if (!asked_keep_ && !space_.whole()) {
            space_.widen();
            again(ReadKind::Item);
            return;
        }
        if (!asked_keep_) {
            fail(ReadClass::Run, "size", "arena");
            return;
        }
        n.kind = BookNews::Kind::Room;
        post(n);
        return;
    }
    Held& h = stack_[depth_];
    if (const char* bad = blob_item(owner_.payload(), r.reply, owner_.seq(), owner_.payload_size(), model_, n.spine, a,
                                    h.runs)) {
        owner_.fail();
        fail(ReadClass::Book, "item", bad);
        return;
    }
    h.spine = n.spine;
    h.end = a.used();
    n.kind = BookNews::Kind::Item;
    n.at = depth_++;
    post(n);
}

void BookReader::fail(ReadClass cls, const char* part, const char* why, bool large)
{
    if (dead_)
        return;
    dead_ = true;
    if (cls == ReadClass::Book)
        fprintf(stderr, "funeos: book %016llx: %s %s\n", (unsigned long long)key_, part, why);
    else
        log_event("funeos: book %016llx: busy, %s, %s %s\n", (unsigned long long)key_, read_class_name(cls), part, why);
    owner_.end();
    BookNews n;
    n.gen = gen_;
    n.cls = cls == ReadClass::Book ? cls : ReadClass::Run;
    n.large = large && cls == ReadClass::Book;
    auto is = [why](const char* w) { return strcmp(why, w) == 0; };
    n.stop = is("absent")                      ? BookNews::Stop::Absent
             : is("changed")                   ? BookNews::Stop::Changed
             : is("io")                        ? BookNews::Stop::Io
             : owner_.no_room() || is("arena") ? BookNews::Stop::Memory
                                               : BookNews::Stop::Busy;
    post(n);
}

void BookReader::finish(int64_t now)
{
    if (!ending_) {
        ending_ = true;
        owner_.end();
        roomless_ = false;
    }
    ReadResult r;
    while (owner_.poll(now, r)) {
    }
    if (owner_.live())
        return;
    read_book_close(book_);
    space_.close();
    model_ = BookModel{};
    index_ = ReadVec<FlowPage>{};
    for (FlowLaid& l : laid_)
        l = FlowLaid{};
    for (Held& h : stack_)
        h = Held{};
    img_all_ = {};
    take_image();
    firsts_ = counts_ = nullptr;
    depth_ = 0;
    mark_ = 0;
    open_ = dead_ = need_open_ = ending_ = launching_ = full_ = book_full_ = false;
    gen_ = shifted_ = 0;
}

void BookReader::wait(int64_t now)
{
    pollfd fds[3];
    nfds_t n = 0;
    fds[n++] = pollfd{req_, POLLIN, 0};
    if (owner_.ctl() >= 0)
        fds[n++] = pollfd{owner_.ctl(), POLLIN, 0};
    if (owner_.log() >= 0)
        fds[n++] = pollfd{owner_.log(), POLLIN, 0};
    int64_t at = owner_.next_at(now);
    int timeout = at < 0 ? -1 : (int)std::clamp<int64_t>(at - now, 0, 60000);
    if (::poll(fds, n, timeout) > 0 && (fds[0].revents & POLLIN)) {
        uint64_t v;
        ssize_t got = ::read(req_, &v, sizeof v);
        (void)got;
    }
}

void BookReader::helper_note()
{
    if (!log_info_on() || owner_.pid() <= 0)
        return;
    std::string s = read_small("/proc/" + std::to_string(owner_.pid()) + "/status");
    log_info("funeos: read open helper %d: vmpeak %s, seccomp %s\n", (int)owner_.pid(),
             status_field(s, "VmPeak:").c_str(), status_field(s, "Seccomp:").c_str());
}

void ReaderPage::open(const std::string& path, uint64_t size, int64_t mtime)
{
    close();
    if (!src_)
        return;
    size_t slash = path.rfind('/');
    std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
    if (name.size() > 5 && strcasecmp(name.c_str() + name.size() - 5, ".epub") == 0)
        name.resize(name.size() - 5);
    char shown[kShownMax];
    title_.assign(shown, shown_cut(name.data(), name.size(), shown, sizeof shown));
    path_ = path;
    bytes_ = size;
    mtime_ = mtime;
    gen_ = src_->open(path, size, mtime);
}

void ReaderPage::close()
{
    if (src_ && gen_)
        src_->close(gen_);
    gen_ = 0;
    opened_ = failed_ = jumping_ = chrome_ = dirty_ = touch_ = busy_ = stand_ = false;
    roomy_ = true;
    due_ = News::None;
    for (uint32_t k = 0; k < kReadLoads; k++) {
        flow_item_[k] = held_[k] = kReadNone;
        flow_slot_[k] = -1;
    }
    depth_ = paged_ = rows_ = 0;
    loading_ = moving_ = kReadNone;
    for (Slot& s : slot_) {
        uint32_t v = s.ver + 1;
        s = Slot{};
        s.ver = s.base = v;
    }
    pos_ = jump_ = Pos{};
    shown_ = 0;
    want_ = -1;
    seek_item_ = seek_row_ = kReadNone;
    seek_mark_ = false;
    pic_at_ = pic_gap_ = 0;
    bad_pics_.clear();
    if (fly_.id && pic_ask_)
        pic_ask_(DecodeAsk{DecodeFor::Book});
    fly_ = Fly{};
    toc_.clear();
    toc_at_.clear();
    big_.clear();
    back_item_ = kReadNone;
}

void ReaderPage::restart()
{
    uint32_t n = src_->model().spines, *counts = src_->counts(), *firsts = src_->firsts();
    std::fill(counts, counts + n, kReadNone);
    std::fill(firsts, firsts + n, kReadNone);
    for (uint32_t i = 0; i < n; i++)
        if (!linear(i))
            counts[i] = firsts[i] = 0;
    paged_ = next_linear(kReadNone);
    rows_ = 0;
    toc_at_.assign(toc_.size(), kReadNone);
    for (Big& b : big_)
        b = b == Big::Laid || b == Big::Short ? Big::No : b;
    toc_rev_++;
    for (uint32_t k = 0; k < kReadLoads; k++) {
        flow_item_[k] = kReadNone;
        flow_slot_[k] = -1;
    }
    pos_ = jump_ = Pos{};
    want_ = -1;
    jumping_ = false;
    for (int s = 0; s < kReadSlots; s++)
        if (!stand_ || s != shown_)
            aim(s, false, Pos{});
}

void ReaderPage::stand()
{
    if (stand_ || !slot_[shown_].laid)
        return;
    progress(shown_, stand_line_, sizeof stand_line_);
    if (!spot(stand_item_, stand_src_))
        stand_item_ = kReadNone;
    stand_ = true;
}

void ReaderPage::toc_rows()
{
    const BookModel& m = src_->model();
    toc_.reserve(m.tocs ? m.tocs : m.spines);
    for (uint32_t i = 0; i < m.tocs; i++)
        if (linear(m.toc[i].spine))
            toc_.push_back({m.toc[i].frag, m.toc[i].spine, i});
    for (uint32_t i = 0; i < m.spines && (toc_.empty() || toc_[0].label == kReadNone); i++)
        if (linear(i))
            toc_.push_back({0, i, kReadNone});
}

void ReaderPage::toc(BookToc& out) const
{
    const BookModel& m = src_->model();
    out.rows.reserve(toc_.size());
    for (const TocRow& t : toc_) {
        std::string_view label = t.label == kReadNone ? std::string_view() : pool_str(m, m.toc[t.label].label);
        out.rows.push_back({(uint32_t)out.pool.size(), (uint32_t)label.size()});
        out.pool.append(label);
    }
}

uint32_t ReaderPage::anchor_src(uint32_t item, uint64_t frag) const
{
    for (uint32_t k = 0; k < depth_; k++)
        if (held_[k] == item && flow_item_[k] == item) {
            const ItemRuns& r = src_->runs(k);
            for (uint32_t i = 0; i < r.anchors; i++)
                if (r.anchor[i].id == frag)
                    return flow(k).place(r.anchor[i]);
        }
    return 0;
}

uint32_t ReaderPage::page_at(uint32_t item, uint32_t src) const
{
    const ReadVec<FlowPage>& ix = src_->index();
    uint32_t first = src_->firsts()[item], lo = 0, hi = src_->counts()[item];
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        (ix[first + mid].at() <= src ? lo : hi) = mid;
    }
    return lo;
}

void ReaderPage::toc_place(uint32_t item)
{
    std::vector<std::pair<uint64_t, uint32_t>> rows;
    for (uint32_t i = 0; i < toc_.size(); i++)
        if (toc_[i].spine == item) {
            toc_at_[i] = 0;
            if (toc_[i].frag && src_->counts()[item])
                rows.push_back({toc_[i].frag, i});
        }
    std::sort(rows.begin(), rows.end());
    for (uint32_t k = 0; k < depth_ && !rows.empty(); k++) {
        if (held_[k] != item || flow_item_[k] != item)
            continue;
        const ItemRuns& r = src_->runs(k);
        for (uint32_t i = r.anchors; i-- > 0;)
            for (auto it = std::lower_bound(rows.begin(), rows.end(), std::make_pair(r.anchor[i].id, 0u));
                 it != rows.end() && it->first == r.anchor[i].id; ++it)
                toc_at_[it->second] = page_at(item, flow(k).place(r.anchor[i]));
    }
}

int ReaderPage::toc_row(int pressed) const
{
    const Pos& p = slot_[shown_].pos;
    if (!laid(shown_))
        return -1;
    int best = -1;
    uint32_t spine = 0, page = 0;
    for (uint32_t i = 0; i < toc_.size(); i++) {
        uint32_t s = toc_[i].spine, at = toc_at_[i];
        bool here = s == p.item;
        if (at == kReadNone && (!here || !toc_[i].frag))
            at = 0;
        if (s > p.item || at == kReadNone || (here && at > p.page))
            continue;
        bool same = best >= 0 && s == spine && at == page;
        if (best >= 0 && !same && (s < spine || (s == spine && at < page)))
            continue;
        if (same && here && (int)i != pressed)
            continue;
        best = (int)i;
        spine = s;
        page = at;
    }
    return best;
}

void ReaderPage::toc_pages(std::vector<uint32_t>& out) const
{
    out.clear();
    if (!opened_ || failed_)
        return;
    const BookModel& m = src_->model();
    const uint32_t* counts = src_->counts();
    std::vector<uint32_t> top(m.spines, 0);
    uint32_t at = 1;
    for (uint32_t i = 0; i < m.spines && at; i++) {
        if (!linear(i))
            continue;
        top[i] = at;
        at = counts[i] == kReadNone ? 0 : at + counts[i];
    }
    out.resize(toc_.size(), 0);
    for (uint32_t i = 0; i < toc_.size(); i++) {
        uint32_t page = toc_[i].frag ? toc_at_[i] : 0;
        if (uint32_t t = top[toc_[i].spine]; t && page != kReadNone)
            out[i] = t + page;
    }
}

void ReaderPage::show_first() { go(kReadNone, kReadNone); }

void ReaderPage::show_row(uint32_t row)
{
    if (opened_ && !failed_ && row < toc_.size())
        go(toc_[row].spine, row);
}

void ReaderPage::resume(uint32_t spine, uint32_t src)
{
    if (!opened_ || failed_ || spine >= src_->model().spines || !linear(spine))
        return;
    go(spine, kReadNone);
    seek_at_ = src;
}

bool ReaderPage::spot(uint32_t& spine, uint32_t& src) const
{
    if (!opened_ || !slot_[shown_].laid)
        return false;
    if (stand_) {
        spine = stand_item_;
        src = stand_src_;
        return stand_item_ != kReadNone;
    }
    const Pos& p = slot_[shown_].pos;
    uint32_t first = src_->firsts()[p.item];
    if (first == kReadNone || first + p.page >= src_->index().n)
        return false;
    spine = p.item;
    src = std::min(src_->index()[first + p.page].at(), kXhtmlMax);
    return true;
}

void ReaderPage::come_from()
{
    if (pos_.item == kReadNone || src_->firsts()[pos_.item] == kReadNone)
        return;
    back_item_ = pos_.item;
    back_at_ = src_->index()[src_->firsts()[pos_.item] + pos_.page].at();
}

void ReaderPage::go(uint32_t item, uint32_t row)
{
    if (!opened_ || failed_)
        return;
    come_from();
    seek_item_ = item;
    seek_row_ = row;
    seek_at_ = 0;
    seek_mark_ = row < toc_.size() && toc_[row].frag;
    pos_ = jump_ = Pos{};
    want_ = -1;
    jumping_ = stand_ = chrome_ = false;
    for (int s = 0; s < kReadSlots; s++)
        aim(s, false, Pos{});
}

void ReaderPage::set_box(Rect box, Rect text)
{
    auto same = [](const Rect& a, const Rect& b) {
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
    };
    if (same(box, box_) && same(text, text_))
        return;
    box_ = box;
    text_ = text;
    if (!opened_ || failed_)
        return;
    if (!stand_ && pos_.item != kReadNone) {
        seek_item_ = pos_.item;
        seek_at_ = src_->index()[src_->firsts()[pos_.item] + pos_.page].at();
        seek_mark_ = false;
        seek_row_ = kReadNone;
    }
    stand();
    restart();
    if (stand_)
        want_ = (shown_ + 1) % kReadSlots;
    dirty_ = true;
}

ReaderPage::News ReaderPage::news()
{
    BookNews n;
    while (src_ && src_->take(n)) {
        if (!gen_ || n.gen != gen_ || failed_)
            continue;
        switch (n.kind) {
        case BookNews::Kind::Opened: {
            opened_ = true;
            const BookModel& m = src_->model();
            if (m.meta->title.len)
                title_.assign(m.pool + m.meta->title.off, m.meta->title.len);
            head_.measure(fonts_, title_.c_str(), {});
            rtl_known_ = m.meta->dir != (uint8_t)ReadDir::Default || m.meta->mode != (uint8_t)ReadMode::Unset;
            rtl_ = flow_rtl((ReadDir)m.meta->dir, m.meta->mode == (uint8_t)ReadMode::Vertical);
            big_.assign(m.spines, Big::No);
            bad_pics_.assign(m.entries, false);
            toc_rows();
            restart();
            if (paged_ == kReadNone)
                refuse("opf", "spine");
            break;
        }
        case BookNews::Kind::Item:
            if (n.at < kReadLoads && n.spine == loading_) {
                held_[n.at] = n.spine;
                depth_ = n.at + 1;
                if (big_[n.spine] == Big::Short)
                    big_[n.spine] = Big::No;
            }
            loading_ = moving_ = kReadNone;
            break;
        case BookNews::Kind::Moved:
            if (n.spine == moving_ && loading_ != kReadNone) {
                held_[0] = n.spine;
                depth_ = 1;
            }
            moving_ = kReadNone;
            break;
        case BookNews::Kind::Room:
            roomy_ = false;
            loading_ = moving_ = kReadNone;
            break;
        case BookNews::Kind::Image:
            if (!fly_.id || fly_.entry != n.spine)
                break;
            if (n.at)
                pic_send(src_->take_image());
            else if (n.cls == ReadClass::Run)
                pic_later();
            else
                pic_bad();
            break;
        case BookNews::Kind::Large:
            loading_ = moving_ = kReadNone;
            skip(n.spine, Big::Read);
            break;
        case BookNews::Kind::Short:
            loading_ = moving_ = kReadNone;
            shortage(n.spine);
            break;
        case BookNews::Kind::Failed:
            failed_ = true;
            due_ = n.large                              ? News::TooLarge
                   : n.cls == ReadClass::Book           ? News::Unreadable
                   : n.stop == BookNews::Stop::Memory   ? News::NoMemory
                   : n.stop == BookNews::Stop::Absent   ? News::NotFound
                   : n.stop == BookNews::Stop::Changed  ? News::Changed
                   : n.stop == BookNews::Stop::Io       ? News::Unreadable
                                                        : News::Busy;
            break;
        }
    }
    News d = due_;
    due_ = News::None;
    return d;
}

bool ReaderPage::wanted(uint32_t item) const
{
    Pos p;
    uint32_t need = kReadNone;
    if (pos_.item == kReadNone)
        return seek_item_ != kReadNone ? item == seek_item_ : !first_page(p, need) && need == item;
    if (item == pos_.item)
        return true;
    if (want_ < 0 || want_ == shown_)
        return false;
    want_ == (shown_ + 1) % kReadSlots ? advance(pos_, p, need) : retreat(pos_, p, need);
    return need == item;
}

void ReaderPage::skip(uint32_t item, Big how)
{
    for (uint32_t k = 0; k < kReadLoads; k++)
        if (flow_item_[k] == item) {
            flow_item_[k] = kReadNone;
            flow_slot_[k] = -1;
        }
    bool now = wanted(item);
    big_[item] = how;
    if (paged_ == item)
        paged_ = unpaged(item);
    if (now)
        keep_out(item);
}

bool ReaderPage::turned_to(uint32_t item) const
{
    if (pos_.item == kReadNone)
        return wanted(item);
    if (item == pos_.item && (stand_ || !slot_[shown_].laid))
        return true;
    if (want_ < 0 || want_ == shown_ || slot_[want_].laid)
        return false;
    bool on = want_ == (shown_ + 1) % kReadSlots;
    if (on && jumping_)
        return jump_.item == item;
    Pos p;
    uint32_t need = kReadNone;
    return ((on ? advance(pos_, p, need) : retreat(pos_, p, need)) ? p.item : need) == item;
}

void ReaderPage::shortage(uint32_t item)
{
    bool now = waits_ && turned_to(item);
    if (big_[item] == Big::No)
        big_[item] = Big::Short;
    if (paged_ == item)
        paged_ = unpaged(item);
    if (!now)
        return;
    if (pos_.item == kReadNone || stand_ || !slot_[shown_].laid) {
        refuse("item", "memory", true);
        return;
    }
    slot_[want_].tried = Pos{};
    want_ = -1;
    jumping_ = false;
    due_ = News::ChapterMemory;
}

bool ReaderPage::barred(uint32_t item)
{
    if (big_[item] == Big::Laid)
        big_[item] = Big::No;
    if (!left_out(item))
        return false;
    keep_out(item);
    return true;
}

void ReaderPage::keep_out(uint32_t item)
{
    if (pos_.item != kReadNone && pos_.item != item) {
        due_ = News::Chapter;
        return;
    }
    uint32_t back = std::exchange(back_item_, kReadNone);
    bool other = back != kReadNone ? back != item : seek_item_ == item;
    if (pos_.item == item || !other) {
        failed_ = true;
        due_ = News::TooLarge;
        return;
    }
    go(back, kReadNone);
    seek_at_ = back == kReadNone ? 0 : back_at_;
    due_ = News::Chapter;
}

bool ReaderPage::linear(uint32_t i) const { return src_->model().spine[i].linear != 0; }

uint32_t ReaderPage::next_linear(uint32_t i) const
{
    uint32_t n = src_->model().spines;
    for (uint32_t j = i == kReadNone ? 0 : i + 1; j < n; j++)
        if (linear(j))
            return j;
    return kReadNone;
}

uint32_t ReaderPage::prev_linear(uint32_t i) const
{
    for (uint32_t j = i; j-- > 0;)
        if (linear(j))
            return j;
    return kReadNone;
}

bool ReaderPage::holds(uint32_t item) const
{
    for (uint32_t k = 0; k < depth_; k++)
        if (held_[k] == item)
            return true;
    return false;
}

uint32_t ReaderPage::known(uint32_t item, bool& all) const
{
    uint32_t c = src_->counts()[item];
    all = c != kReadNone;
    if (all)
        return c;
    for (uint32_t k = 0; k < depth_ && item == paged_; k++)
        if (held_[k] == item && flow_item_[k] == item) {
            uint32_t n = flow(k).pages();
            return n ? n - 1 : 0;
        }
    return 0;
}

bool ReaderPage::first_page(Pos& out, uint32_t& need) const
{
    need = kReadNone;
    for (uint32_t j = next_linear(kReadNone); j != kReadNone; j = next_linear(j)) {
        bool all;
        if (known(j, all)) {
            out = Pos{j, 0};
            return true;
        }
        if (!all) {
            need = j;
            return false;
        }
    }
    return false;
}

void ReaderPage::page_first(uint32_t item)
{
    if (item == paged_ || src_->counts()[item] != kReadNone)
        return;
    for (uint32_t k = 0; k < kReadLoads; k++)
        if (flow_item_[k] == paged_) {
            flow_item_[k] = kReadNone;
            flow_slot_[k] = -1;
        }
    paged_ = item;
}

uint32_t ReaderPage::unpaged(uint32_t after) const
{
    const uint32_t* counts = src_->counts();
    for (uint32_t j = next_linear(after); j != kReadNone; j = next_linear(j))
        if (counts[j] == kReadNone && big_[j] == Big::No)
            return j;
    for (uint32_t j = next_linear(kReadNone); j != kReadNone && j < after; j = next_linear(j))
        if (counts[j] == kReadNone && big_[j] == Big::No)
            return j;
    return kReadNone;
}

ReaderPage::Step ReaderPage::seek_mark()
{
    if (src_->counts()[seek_item_] != 0) {
        page_first(seek_item_);
        Step st = item_ready(seek_item_);
        if (st != Step::Done)
            return st;
        seek_at_ = anchor_src(seek_item_, toc_[seek_row_].frag);
    }
    seek_mark_ = false;
    return Step::Done;
}

bool ReaderPage::seek(Pos& out, uint32_t& need)
{
    bool all;
    uint32_t n = known(seek_item_, all);
    while (all && !n) {
        seek_item_ = next_linear(seek_item_);
        seek_at_ = 0;
        if (seek_item_ == kReadNone)
            return first_page(out, need);
        n = known(seek_item_, all);
    }
    need = seek_item_;
    if (!all && !n)
        return false;
    const ReadVec<FlowPage>& ix = src_->index();
    uint32_t first = src_->firsts()[seek_item_], lo = 0, hi = all ? n : n + 1;
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        (ix[first + mid].at() <= seek_at_ ? lo : hi) = mid;
    }
    if (!all && lo == n)
        return false;
    out = Pos{seek_item_, lo};
    need = kReadNone;
    return true;
}

bool ReaderPage::advance(Pos p, Pos& out, uint32_t& need) const
{
    need = kReadNone;
    bool all;
    if (p.page + 1 < known(p.item, all)) {
        out = Pos{p.item, p.page + 1};
        return true;
    }
    if (!all) {
        need = p.item;
        return false;
    }
    for (uint32_t j = next_linear(p.item); j != kReadNone; j = next_linear(j)) {
        if (known(j, all)) {
            out = Pos{j, 0};
            return true;
        }
        if (!all && !left_out(j)) {
            need = j;
            return false;
        }
    }
    return false;
}

bool ReaderPage::retreat(Pos p, Pos& out, uint32_t& need) const
{
    const uint32_t* counts = src_->counts();
    need = kReadNone;
    if (p.page > 0) {
        out = Pos{p.item, p.page - 1};
        return true;
    }
    for (uint32_t j = prev_linear(p.item); j != kReadNone; j = prev_linear(j)) {
        if (counts[j] == kReadNone && left_out(j))
            continue;
        if (counts[j] == kReadNone) {
            need = j;
            return false;
        }
        if (counts[j]) {
            out = Pos{j, counts[j] - 1};
            return true;
        }
    }
    return false;
}

void ReaderPage::aim(int s, bool has, Pos p)
{
    Slot& sl = slot_[s];
    if (!has)
        p = Pos{};
    if (sl.pos != p) {
        sl.pos = p;
        sl.laid = sl.set = sl.bare = sl.again = sl.blank = false;
        sl.got = 0;
        std::fill(std::begin(sl.pic), std::end(sl.pic), nullptr);
        sl.chrome = chrome_;
        sl.base = sl.pics = ++sl.ver;
        for (int& f : flow_slot_)
            if (f == s)
                f = -1;
    } else if (sl.chrome != chrome_) {
        sl.chrome = chrome_;
        sl.ver++;
    }
}

FlowLook ReaderPage::look_of(const ItemRuns& r) const
{
    FlowLook l;
    l.w = text_.x1 - text_.x0;
    l.h = text_.y1 - text_.y0;
    l.body = std_text_px(tok::readBody);
    l.unit = ppu();
    l.vertical = flow_vertical(r, (ReadMode)src_->model().meta->mode);
    return l;
}

void ReaderPage::ask_load(uint32_t item)
{
    if (loading_ != kReadNone)
        return;
    bool low = depth_ > 0 && held_[0] == pos_.item && pos_.item != kReadNone;
    bool high = roomy_ && !low && pos_.item != kReadNone && item != pos_.item && holds(pos_.item);
    uint32_t keep = roomy_ && (low || high) ? 1 : 0;
    for (uint32_t k = high ? 0 : keep; k < kReadLoads; k++) {
        held_[k] = flow_item_[k] = kReadNone;
        flow_slot_[k] = -1;
    }
    depth_ = high ? 0 : std::min(depth_, keep);
    moving_ = high ? pos_.item : kReadNone;
    loading_ = item;
    waits_ = turned_to(item);
    src_->load(gen_, item, keep, high, waits_);
}

ReaderPage::Step ReaderPage::laid_out(uint32_t item, ReadPart part)
{
    fprintf(stderr, "funeos: book %016llx: %s layout, spine item %u left out\n", (unsigned long long)src_->key(),
            read_part_name(part), (unsigned)item);
    skip(item, Big::Laid);
    return failed_ ? Step::Wait : Step::Need;
}

ReaderPage::Step ReaderPage::item_ready(uint32_t item)
{
    uint32_t k = kReadNone;
    for (uint32_t i = 0; i < depth_; i++)
        if (held_[i] == item)
            k = i;
    if (k == kReadNone) {
        ask_load(item);
        return Step::Wait;
    }
    if (flow_item_[k] == item)
        return Step::Done;
    uint32_t* counts = src_->counts();
    uint32_t* firsts = src_->firsts();
    Flow& f = flow(k);
    const ItemRuns& r = src_->runs(k);
    bool ok;
    if (counts[item] != kReadNone) {
        ok = f.reopen(r, look_of(r), src_->arena(), src_->index(), firsts[item], firsts[item] + counts[item], give_);
    } else if (item == paged_) {
        FlowLook look = look_of(r);
        if (!rtl_known_ && r.text_n) {
            rtl_ = look.vertical;
            rtl_known_ = true;
        }
        src_->index().n = rows_;
        ok = f.begin(r, look, src_->arena(), src_->index(), give_);
        firsts[item] = rows_;
    } else {
        return Step::Wait;
    }
    if (!ok)
        return laid_out(item, f.part());
    flow_item_[k] = item;
    flow_slot_[k] = -1;
    return Step::Done;
}

ReaderPage::Step ReaderPage::paginate()
{
    uint32_t item = paged_;
    if (item == kReadNone)
        return Step::Done;
    Step ready = item_ready(item);
    if (ready != Step::Done)
        return ready;
    uint32_t k = 0;
    for (uint32_t i = 0; i < depth_; i++)
        if (held_[i] == item)
            k = i;
    uint32_t* counts = src_->counts();
    uint32_t* firsts = src_->firsts();
    Flow& f = flow(k);
    FlowStep st = f.paginate();
    if (st == FlowStep::More)
        return Step::Need;
    if (st == FlowStep::Refused)
        return laid_out(item, f.part());
    auto lined = [this](int s) { return slot_[s].laid && slot_[s].chrome; };
    char was[kReadSlots][32], line[32];
    for (int s = 0; s < kReadSlots; s++)
        if (lined(s))
            progress(s, was[s], sizeof was[s]);
    firsts[item] = f.first();
    counts[item] = f.pages();
    rows_ = f.first() + f.pages();
    paged_ = unpaged(item);
    toc_place(item);
    toc_rev_++;
    for (int s = 0; s < kReadSlots; s++) {
        if (!lined(s))
            continue;
        progress(s, line, sizeof line);
        if (strcmp(was[s], line) == 0)
            continue;
        slot_[s].ver++;
        if (s == shown_ && want_ < 0)
            want_ = shown_;
    }
    return Step::Need;
}

ReaderPage::Step ReaderPage::lay(int s)
{
    Slot& sl = slot_[s];
    Step st = item_ready(sl.pos.item);
    if (st != Step::Done)
        return st;
    uint32_t k = 0;
    for (uint32_t i = 0; i < depth_; i++)
        if (held_[i] == sl.pos.item)
            k = i;
    Flow& f = flow(k);
    if (sl.pos.item == paged_ && sl.pos.page >= f.pages())
        return paginate();
    if (flow_slot_[k] != s) {
        f.drop_lay();
        flow_slot_[k] = s;
    }
    FlowStep fs = f.lay(sl.pos.page, src_->laid(s));
    if (fs == FlowStep::More)
        return Step::Need;
    flow_slot_[k] = -1;
    if (fs == FlowStep::Refused) {
        refuse(read_part_name(f.part()), "layout", f.part() == ReadPart::Size);
        return Step::Wait;
    }
    sl.set = true;
    sl.laid = !src_->laid(s).pics;
    sl.vertical = f.vertical();
    if (s == shown_)
        dirty_ = true;
    return Step::Need;
}

bool ReaderPage::make(int s)
{
    Slot& sl = slot_[s];
    if (!sl.set)
        return lay(s) == Step::Need;
    if (fly_.id)
        return false;
    if (pic_left() > 0) {
        if (sl.laid)
            return false;
        sl.laid = sl.again = true;
        dirty_ = dirty_ || s == shown_;
        return true;
    }
    const FlowLaid& l = src_->laid(s);
    uint32_t i = 0;
    while (i < l.pics && (sl.got >> i & 1))
        i++;
    if (i == l.pics) {
        dirty_ = dirty_ || (s == shown_ && !sl.laid);
        sl.laid = true;
        sl.again = false;
        return true;
    }
    const BookModel& m = src_->model();
    const BlobEntry& e = m.entry[l.pic[i].entry];
    fly_ = {(uint64_t)gen_ << 32 | (++pic_id_ & 0xFFFFFFFFu), s, i, sl.base, l.pic[i].entry};
    if (!pic_ask_ || bad_pics_[fly_.entry]) {
        pic_land(nullptr);
    } else if (!image_media(e.media) || (e.method != 0 && e.method != 8) || e.data > bytes_ ||
               e.csize > bytes_ - e.data || (e.method == 8 && e.usize > kImageBytesMax)) {
        fprintf(stderr, "funeos: book %016llx: picture %u not drawn, method %u, %u bytes\n",
                (unsigned long long)src_->key(), (unsigned)fly_.entry, (unsigned)e.method, (unsigned)e.usize);
        pic_bad();
    } else if (e.method == 8 &&
               !pic_room_(fly_.id, ground_need_kb(l.pic[i].w, l.pic[i].h, true) + (long)(e.usize >> 10))) {
        pic_later();
        return true;
    } else if (e.method == 8) {
        src_->image(gen_, fly_.entry);
    } else {
        pic_send({});
    }
    return !fly_.id;
}

void ReaderPage::pic_send(std::vector<uint8_t> bytes)
{
    const FlowPic& p = src_->laid(fly_.slot).pic[fly_.i];
    if (slot_[fly_.slot].base != fly_.base) {
        fly_ = Fly{};
        return;
    }
    const BlobEntry& e = src_->model().entry[fly_.entry];
    DecodeAsk a;
    a.kind = DecodeFor::Book;
    a.id = fly_.id;
    a.src.path = path_;
    a.src.off = e.data;
    a.src.len = e.csize;
    a.src.kind = e.media == (uint8_t)ReadMedia::Png ? ArtKind::Png : ArtKind::Jpeg;
    a.src.mtime = mtime_;
    a.src.size = (int64_t)bytes_;
    a.w = p.w;
    a.h = p.h;
    a.need = ground_need_kb(p.w, p.h, true);
    a.bytes = std::move(bytes);
    pic_ask_(std::move(a));
}

void ReaderPage::picture(const DecodeDone& d)
{
    if (!fly_.id || d.id != fly_.id)
        return;
    if (d.ok) {
        pic_gap_ = 0;
        pic_land(d.img);
        return;
    }
    if (d.room || d.held) {
        pic_later();
        return;
    }
    fprintf(stderr, "funeos: book %016llx: picture %u not drawn, %s\n", (unsigned long long)src_->key(),
            (unsigned)fly_.entry, d.why.empty() ? "stopped" : d.why.c_str());
    pic_bad();
}

void ReaderPage::pic_bad()
{
    bad_pics_[fly_.entry] = true;
    pic_land(nullptr);
}

void ReaderPage::pic_later()
{
    Fly f = std::exchange(fly_, Fly{});
    pic_gap_ = std::clamp(pic_gap_ * 2, kReadRoomMs, kPicGapMax);
    pic_at_ = clock_ms(CLOCK_MONOTONIC) + pic_gap_;
    Slot& sl = slot_[f.slot];
    if (sl.base != f.base || sl.laid)
        return;
    sl.laid = sl.again = true;
    if (f.slot == shown_)
        dirty_ = true;
}

int64_t ReaderPage::pic_left() const { return pic_at_ ? pic_at_ - clock_ms(CLOCK_MONOTONIC) : 0; }

bool ReaderPage::lacks(int s) const { return laid(s) && slot_[s].blank && slot_[s].again; }

bool ReaderPage::filling(int s) const { return lacks(s) && pic_left() <= 0; }

void ReaderPage::pic_land(std::shared_ptr<const Image> img)
{
    Fly f = std::exchange(fly_, Fly{});
    Slot& sl = slot_[f.slot];
    if (sl.base != f.base)
        return;
    sl.got |= 1u << f.i;
    sl.pic[f.i] = std::move(img);
    if (!sl.laid || !sl.blank || (f.slot != shown_ && sl.got + 1 != 1u << src_->laid(f.slot).pics))
        return;
    sl.blank = false;
    sl.pics = ++sl.ver;
    if (f.slot == shown_) {
        dirty_ = true;
        if (want_ < 0)
            want_ = shown_;
    }
}

void ReaderPage::drop_pics(int s)
{
    Slot& sl = slot_[s];
    if (!sl.laid || sl.again || sl.bare || !sl.got)
        return;
    std::fill(std::begin(sl.pic), std::end(sl.pic), nullptr);
    sl.bare = true;
}

void ReaderPage::refill(int s)
{
    Slot& sl = slot_[s];
    if (!std::exchange(sl.bare, false))
        return;
    sl.again = sl.blank = true;
    sl.got = 0;
}

void ReaderPage::draw_pics(Canvas& c, int s, int ox, int oy)
{
    Slot& sl = slot_[s];
    const FlowLaid& l = src_->laid(s);
    bool lack = false;
    for (uint32_t i = 0; i < l.pics; i++) {
        const FlowPic& p = l.pic[i];
        const Image* m = sl.pic[i].get();
        int x = ox + text_.x0 + p.x, y = oy + text_.y0 + p.y;
        if ((sl.bare || !(sl.got >> i & 1)) && !c.clip().intersect(Rect{x, y, x + p.w, y + p.h}).empty())
            lack = true;
        if (m && m->w == p.w && m->h == p.h)
            c.blit(*m, x, y);
        else if (m)
            c.blit_bilinear(*m, Rect64{x * 64, y * 64, (x + p.w) * 64, (y + p.h) * 64}, 256);
    }
    sl.blank = sl.blank || lack;
    if (lack && std::exchange(sl.bare, false)) {
        sl.again = true;
        sl.got = 0;
    }
}

bool ReaderPage::work(bool idle)
{
    busy_ = false;
    if (!opened_ || failed_)
        return false;
    uint32_t need = kReadNone;
    if (pos_.item == kReadNone) {
        if (seek_item_ != kReadNone && barred(seek_item_))
            return !failed_;
        if (seek_mark_)
            if (Step st = seek_mark(); st != Step::Done) {
                busy_ = true;
                return st == Step::Need;
            }
        Pos p;
        if (!(seek_item_ != kReadNone ? seek(p, need) : first_page(p, need))) {
            if (need == kReadNone) {
                refuse("item", "pages");
                return false;
            }
            busy_ = true;
            if (barred(need))
                return !failed_;
            page_first(need);
            return paginate() == Step::Need;
        }
        pos_ = p;
        back_item_ = kReadNone;
        if (seek_row_ < toc_at_.size() && seek_item_ == toc_[seek_row_].spine)
            toc_at_[seek_row_] = p.page;
        seek_row_ = kReadNone;
        if (!stand_)
            seek_item_ = kReadNone;
    }
    int nx = (shown_ + 1) % kReadSlots, pv = (shown_ + 2) % kReadSlots;
    if (stand_)
        want_ = nx;
    if (want_ >= 0 && slot_[want_].shed.item != kReadNone)
        slot_[want_].tried = std::exchange(slot_[want_].shed, Pos{});
    if (stand_) {
        aim(nx, true, pos_);
        aim(pv, false, Pos{});
        if (slot_[nx].laid && !filling(nx))
            return false;
        busy_ = true;
        return make(nx);
    }
    Pos np, pp;
    uint32_t need_n = kReadNone, need_p = kReadNone;
    bool hn = advance(pos_, np, need_n), hp = retreat(pos_, pp, need_p);
    if (jumping_) {
        np = jump_;
        hn = true;
        need_n = kReadNone;
    }
    aim(shown_, true, pos_);
    aim(nx, hn, np);
    aim(pv, hp, pp);
    if (want_ >= 0 && want_ != shown_ && slot_[want_].pos.item == kReadNone &&
        (want_ == nx ? need_n : need_p) == kReadNone)
        want_ = -1;
    int first = want_ >= 0 && want_ != shown_ ? want_ : nx;
    int order[kReadSlots] = {shown_, first, first == nx ? pv : nx};
    bool room = pic_left() <= 0;
    for (int rank = 0; rank < 3; rank++)
        for (int s : order) {
            const Slot& sl = slot_[s];
            if (sl.pos.item == kReadNone || (s != shown_ && sl.pos == sl.shed) || (sl.laid && (!sl.again || !room)) ||
                rank != (!sl.laid ? 0 : sl.blank ? 1 : 2))
                continue;
            if (!sl.set && s != shown_ && big_[sl.pos.item] == Big::Short && !holds(sl.pos.item) &&
                !turned_to(sl.pos.item))
                continue;
            busy_ = true;
            if (!sl.set)
                page_first(sl.pos.item);
            return make(s);
        }
    uint32_t ahead = next_linear(pos_.item);
    while (ahead != kReadNone && (src_->counts()[ahead] == 0 || left_out(ahead)))
        ahead = next_linear(ahead);
    bool back = want_ == pv && need_p != kReadNone, half = ahead != kReadNone && paged_ == ahead;
    for (uint32_t n : {back ? kReadNone : need_n, half && !back ? kReadNone : need_p}) {
        if (n == kReadNone || (big_[n] == Big::Short && !turned_to(n)))
            continue;
        if ((n != paged_ && n != pos_.item && src_->counts()[pos_.item] == kReadNone) ||
            (n != need_n && !roomy_ && !holds(n) && want_ < 0))
            continue;
        busy_ = true;
        page_first(n);
        return paginate() == Step::Need;
    }
    bool all;
    uint32_t left = known(pos_.item, all);
    bool near = all && ahead != kReadNone && big_[ahead] != Big::Short && pos_.page + 2 >= left;
    if (near && roomy_ && !holds(ahead)) {
        busy_ = true;
        ask_load(ahead);
        return false;
    }
    if (paged_ == kReadNone || (near && !holds(paged_)) || (!roomy_ && !holds(paged_)))
        return false;
    busy_ = true;
    if (!idle)
        return false;
    if (holds(paged_))
        return paginate() == Step::Need;
    if (held_[0] != pos_.item && big_[pos_.item] == Big::Short)
        return busy_ = false;
    ask_load(held_[0] == pos_.item ? paged_ : pos_.item);
    return false;
}

void ReaderPage::starve(int s)
{
    Slot& sl = slot_[s];
    if (s == shown_ || (s == want_ && sl.tried == sl.pos))
        return refuse("gl", "memory", true);
    sl.shed = sl.pos;
    aim(s, false, Pos{});
}

bool ReaderPage::settled() const
{
    return !gen_ || failed_ || (opened_ && !busy_ && loading_ == kReadNone);
}

ReaderPage::Act ReaderPage::event(const Event& e, int64_t)
{
    switch (e.kind) {
    case Ev::KnobCw:
    case Ev::KnobCcw:
        turn(e.kind == Ev::KnobCw ? 1 : -1);
        return Act::None;
    case Ev::TouchDown:
        touch_ = true;
        tx_ = e.x;
        ty_ = e.y;
        edge_ = edge_hit_;
        return Act::None;
    case Ev::TouchUp: {
        if (!std::exchange(touch_, false))
            return Act::None;
        if (touch_tap(tx_, ty_, e.x, e.y)) {
            if (chrome_ && head_.header_hit(tx_, ty_))
                return Act::Back;
            if (tx_ >= cut(0) && tx_ < cut(1))
                return Act::Chrome;
            turn((tx_ < cut(0)) == rtl_ ? 1 : -1);
            return Act::None;
        }
        Swipe s = edge_ ? Swipe::None : swipe_of((int64_t)e.x - tx_, (int64_t)e.y - ty_);
        if (s == Swipe::Left || s == Swipe::Right)
            turn((s == Swipe::Right) == rtl_ ? 1 : -1);
        return Act::None;
    }
    default:
        return Act::None;
    }
}

bool ReaderPage::turn(int dir)
{
    Pos p;
    uint32_t need;
    if (!ready() || want_ >= 0)
        return false;
    uint32_t to = (dir > 0 ? advance(pos_, p, need) : retreat(pos_, p, need)) ? p.item : need;
    auto step = [&](uint32_t i) { return dir > 0 ? next_linear(i) : prev_linear(i); };
    for (uint32_t j = to == pos_.item ? to : step(pos_.item); j != to; j = step(j))
        if (left_out(j))
            due_ = News::Chapter;
    if (to == kReadNone)
        return false;
    want_ = dir > 0 ? (shown_ + 1) % kReadSlots : (shown_ + 2) % kReadSlots;
    return true;
}

void ReaderPage::start_over()
{
    Pos p;
    uint32_t need;
    if (!ready() || want_ >= 0)
        return;
    if (!first_page(p, need) && need != kReadNone) {
        stand();
        come_from();
        seek_item_ = need;
        seek_at_ = 0;
        seek_row_ = kReadNone;
        seek_mark_ = false;
        pos_ = jump_ = Pos{};
        for (int s = 0; s < kReadSlots; s++)
            if (s != shown_)
                aim(s, false, Pos{});
        want_ = (shown_ + 1) % kReadSlots;
        return;
    }
    if (need != kReadNone || p == pos_)
        return;
    jump_ = p;
    jumping_ = true;
    want_ = (shown_ + 1) % kReadSlots;
}

void ReaderPage::toggle_chrome()
{
    if (!ready() || stand_)
        return;
    chrome_ = !chrome_;
    for (Slot& s : slot_)
        if (s.chrome != chrome_) {
            s.chrome = chrome_;
            s.ver++;
        }
    if (want_ < 0)
        want_ = shown_;
}

void ReaderPage::retry_chrome()
{
    for (Slot& s : slot_)
        if (s.laid && s.chrome)
            s.ver++;
}

void ReaderPage::apply(int s)
{
    if (s != want_)
        return;
    want_ = -1;
    if (s == shown_)
        return;
    bool stood = std::exchange(stand_, false);
    shown_ = s;
    pos_ = slot_[s].pos;
    jumping_ = false;
    if (stood)
        seek_item_ = kReadNone;
    slot_[s].tried = Pos{};
    if (Slot& sl = slot_[s]; std::exchange(sl.bare, false)) {
        sl.again = true;
        sl.got = 0;
    }
    for (int k = 0; k < kReadSlots; k++)
        if (k != shown_ && (stood || !aimed(k)))
            aim(k, false, Pos{});
}

bool ReaderPage::aimed(int s) const
{
    const Slot& sl = slot_[s];
    if (pos_.item == kReadNone)
        return false;
    if (stand_)
        return s == want_ && s != shown_ && sl.pos == pos_;
    bool next = s == (shown_ + 1) % kReadSlots;
    if (s == shown_ || (next && jumping_))
        return sl.pos == (s == shown_ ? pos_ : jump_);
    Pos p;
    uint32_t need;
    return (next ? advance(pos_, p, need) : retreat(pos_, p, need)) && sl.pos == p;
}

bool ReaderPage::paint(Canvas& c, int s, int ox, int oy)
{
    if (!laid(s))
        return true;
    const FlowLaid& l = src_->laid(s);
    PageInk ink(c, InkRole::Plane, kPgTitle);
    fa_.paint(c, l, ox + text_.x0, oy + text_.y0, kWhite);
    draw_pics(c, s, ox, oy);
    return !slot_[s].chrome || chrome_lines(c, s, ox, oy);
}

void ReaderPage::paint_text(Canvas& c, uint32_t rgb)
{
    if (!laid(shown_))
        return;
    fa_.paint(c, src_->laid(shown_), text_.x0, text_.y0, rgb);
    draw_pics(c, shown_, 0, 0);
}

int ReaderPage::lines(Rect* out, int cap) const
{
    if (!laid(shown_) || cap < 1)
        return 0;
    if (slot_[shown_].vertical) {
        out[0] = {box_.x0, text_.y0, box_.x1, text_.y1};
        return 1;
    }
    const FlowLaid& l = src_->laid(shown_);
    bool ink[kPortraitH] = {};
    for (uint32_t i = 0; i < l.n; i++) {
        int y = text_.y0 + l.g[i].y, y0 = std::clamp(y - l.g[i].px, 0, kPortraitH);
        std::fill(ink + y0, ink + std::clamp(y + l.g[i].px / 4, y0, kPortraitH), true);
    }
    for (uint32_t i = 0; i < l.pics; i++) {
        int y0 = std::clamp(text_.y0 + (int)l.pic[i].y, 0, kPortraitH);
        std::fill(ink + y0, ink + std::clamp(y0 + (int)l.pic[i].h, y0, kPortraitH), true);
    }
    int n = 0, k = 0;
    for (int y = 0; y < kPortraitH; y++)
        n += ink[y] && (!y || !ink[y - 1]);
    int each = (n + cap - 1) / cap;
    for (int y = 0; y < kPortraitH; y++) {
        if (!ink[y])
            continue;
        int y0 = y;
        while (y < kPortraitH && ink[y])
            y++;
        if (k % each)
            out[k / each].y1 = y;
        else
            out[k / each] = {box_.x0, y0, box_.x1, y};
        k++;
    }
    return each ? (k + each - 1) / each : 0;
}

std::string ReaderPage::place() const
{
    char line[32] = {};
    if (laid(shown_))
        progress(shown_, line, sizeof line);
    return line;
}

bool ReaderPage::chrome_lines(Canvas& c, int s, int ox, int oy)
{
    char line[32];
    progress(s, line, sizeof line);
    Rect b[2];
    for (int i = 0, n = line[0] ? chrome_bands(b) : 1; i < n; i++)
        page_fill(c, Rect{b[i].x0 + ox, b[i].y0 + oy, b[i].x1 + ox, b[i].y1 + oy});
    PageInk title(c, InkRole::Plane, kPgChrome);
    uint32_t misses = fonts_.fallback_misses();
    bool head = head_.paint_header(c, fonts_, ox, oy, alpha256(head_.header_alpha()));
    if (!line[0])
        return head;
    PageInk at(c, InkRole::Sub, kPgStatus);
    TextStyle ts = role::quickplayHint.std_style();
    int base = box_.y1 - std_px(tok::edge) - fonts_.descent(ts.px);
    return fonts_.draw(c, ts, line, std64(tok::hubEdge) + ox * 64, base + oy, kWhite,
                       alpha256(role::quickplayHint.alpha)) &&
           head && fonts_.fallback_misses() == misses;
}

int ReaderPage::chrome_bands(Rect* out) const
{
    TextStyle ts = role::quickplayHint.std_style();
    int edge = std_px(tok::edge), base = box_.y1 - edge - fonts_.descent(ts.px);
    out[0] = Chrome::header_band();
    out[1] = Rect{0, base - fonts_.ascent(ts.px) - edge, kPortraitW, box_.y1};
    return 2;
}

void ReaderPage::progress(int s, char* out, size_t n) const
{
    const Slot& sl = slot_[s];
    if (stand_ && s == shown_) {
        snprintf(out, n, "%s", stand_line_);
        return;
    }
    uint32_t at;
    bool whole = paged_ == kReadNone;
    for (uint32_t i = 0; whole && i < big_.size(); i++)
        whole = big_[i] == Big::No || (big_[i] == Big::Short && src_->counts()[i] != kReadNone);
    if (!page_no(sl.pos, at))
        out[0] = 0;
    else if (whole)
        snprintf(out, n, "%u / %u", (unsigned)at, (unsigned)rows_);
    else
        snprintf(out, n, "%u / ...", (unsigned)at);
}

bool ReaderPage::page_no(const Pos& p, uint32_t& out) const
{
    const uint32_t* counts = src_->counts();
    out = p.page + 1;
    for (uint32_t j = prev_linear(p.item); j != kReadNone; j = prev_linear(j)) {
        if (counts[j] == kReadNone)
            return false;
        out += counts[j];
    }
    return true;
}

void ReaderPage::refuse(const char* part, const char* why, bool run)
{
    if (failed_)
        return;
    if (run)
        log_event("funeos: book %016llx: busy, %s, %s %s\n", (unsigned long long)src_->key(),
                  read_class_name(ReadClass::Run), part, why);
    else
        fprintf(stderr, "funeos: book %016llx: %s %s\n", (unsigned long long)src_->key(), part, why);
    failed_ = true;
    due_ = run ? News::NoMemory : News::Unreadable;
}

}
