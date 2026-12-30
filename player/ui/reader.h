#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <pthread.h>
#include <string>

#include "../core/event.h"
#include "../gfx/flow.h"
#include "../lib/shelf.h"
#include "../read/owner.h"
#include "rows.h"
#include "size.h"

namespace fd {

constexpr int kReadSlots = 3;
constexpr uint32_t kReadLoads = 2;
constexpr uint32_t kReadNone = 0xFFFFFFFFu;
constexpr int64_t kPicGapMax = 16000;

constexpr size_t kReadOpenTakes = Arena::taken(kOpenBlobMax) + Arena::taken(kPageIndexMax) +
                                  (size_t)kReadSlots * Arena::taken((size_t)kPageGlyphs * sizeof(FlowGlyph)) +
                                  2 * Arena::taken((size_t)kSpineMax * sizeof(uint32_t));

static_assert(!board::kReader || ((size_t)board::kReadArenaKb << 10) >= kReadOpenTakes + Arena::taken(kRunsMax),
              "the reader arena holds an open book at its caps and one item's runs");

struct BookNews {
    enum class Stop : uint8_t { Busy, Memory, Absent, Changed, Io };
    enum class Kind : uint8_t { Opened, Item, Moved, Room, Large, Short, Image, Failed };
    Kind kind = Kind::Failed;
    uint32_t gen = 0, spine = kReadNone, at = 0;
    ReadClass cls = ReadClass::None;
    bool large = false;
    Stop stop = Stop::Busy;
};

class BookReader {
public:
    BookReader(ReadBase& base, std::string run_dir);
    ~BookReader();
    BookReader(const BookReader&) = delete;
    BookReader& operator=(const BookReader&) = delete;

    bool start();
    bool run();
    void stop();
    int event_fd() const { return efd_; }
    bool wants_room() const { return base_.room.open_waits(); }
    uint32_t open(const std::string& path, uint64_t size, int64_t mtime);
    void close(uint32_t gen);
    void load(uint32_t gen, uint32_t spine, uint32_t keep, bool shift, bool wait);
    void image(uint32_t gen, uint32_t entry);
    std::vector<uint8_t> take_image();
    bool take(BookNews& out);

    const BookModel& model() const { return model_; }
    const ItemRuns& runs(uint32_t at) const { return stack_[at].runs; }
    ReadVec<FlowPage>& index() { return index_; }
    FlowLaid& laid(int slot) { return laid_[slot]; }
    uint32_t* firsts() { return firsts_; }
    uint32_t* counts() { return counts_; }
    Arena& arena() { return *space_.arena(); }
    uint64_t key() const { return key_; }

private:
    struct Want {
        uint32_t gen = 0, seq = 0, spine = kReadNone, keep = 0, img_seq = 0, img = kReadNone;
        bool shift = false, wait = true;
        std::string path;
        uint64_t size = 0;
        int64_t mtime = 0;
    };
    struct Held {
        uint32_t spine = kReadNone;
        ItemRuns runs;
        size_t end = 0;
    };

    static void* entry(void* self);
    void loop();
    void poke();
    void post(BookNews n);
    void signal();
    void room_note();
    void begin(const Want& w, int64_t now);
    void launch(int64_t now);
    void serve(const Want& w, int64_t now);
    void handle(const ReadResult& r, int64_t now);
    bool larger(const ReadResult& r);
    void again(ReadKind kind);
    void put_off(const Want& w, bool item);
    bool room_for(size_t n) { return space_.fits(n) || space_.grow(owner_.touched_kb()); }
    bool ask(ReadKind kind, uint32_t index, int64_t now);
    void image_got(const ReadResult& r, int64_t now);
    bool opened(const ReadResult& r);
    void shift();
    void item(const ReadResult& r);
    void fail(ReadClass cls, const char* part, const char* why, bool large = false);
    void finish(int64_t now);
    void wait(int64_t now);
    void helper_note();

    ReadBase& base_;
    ReadOwner owner_;
    ReadSpace space_;
    ReadBook book_;
    BookModel model_;
    ReadVec<FlowPage> index_;
    FlowLaid laid_[kReadSlots];
    uint32_t* firsts_ = nullptr;
    uint32_t* counts_ = nullptr;
    Held stack_[kReadLoads];
    uint32_t depth_ = 0;
    size_t mark_ = 0;
    uint64_t key_ = 0;
    uint32_t gen_ = 0, served_ = 0, seq_ = 0, spawn_ = 0, asked_spine_ = kReadNone, asked_keep_ = 0, shifted_ = 0;
    uint32_t img_seq_ = 0, asked_img_ = kReadNone, img_part_ = 0;
    std::vector<uint8_t> img_all_;
    bool open_ = false, dead_ = false, need_open_ = false, ending_ = false, launching_ = false,
         roomless_ = false, full_ = false, book_full_ = false;

    std::mutex mu_;
    Want want_;
    uint32_t next_gen_ = 0;
    std::deque<BookNews> news_;
    std::vector<uint8_t> img_bytes_;
    bool quit_ = false;
    int efd_ = -1, req_ = -1;
    pthread_t th_{};
    std::string run_;
    bool th_on_ = false, run_tried_ = false;
};

class ReaderPage {
public:
    enum class Act : uint8_t { None, Back, Chrome };
    enum class News : uint8_t { None, Unreadable, TooLarge, Busy, NoMemory, NotFound, Changed, Chapter, ChapterMemory };

    static const char* word(News n)
    {
        return n == News::Unreadable                              ? "unreadable"
               : n == News::TooLarge || n == News::Chapter       ? "too large"
               : n == News::NoMemory || n == News::ChapterMemory ? "not enough memory, try again"
               : n == News::NotFound                             ? "not found"
               : n == News::Changed                              ? "changed, rescan library"
                                                                 : "busy, try again";
    }

    explicit ReaderPage(Fonts& fonts) : fonts_(fonts), fa_(fonts), fb_(fonts)
    {
        margin_ = std_px(tok::readMargin);
        head_.set_header_look(tok::page_headerX, role::pageHeader.alpha);
    }
    void set_source(BookReader* r) { src_ = r; }
    void set_give(std::function<void()> g) { give_ = std::move(g); }
    void set_pics(std::function<void(DecodeAsk)> ask, std::function<bool(uint64_t, long)> room)
    {
        pic_ask_ = std::move(ask);
        pic_room_ = std::move(room);
    }
    void picture(const DecodeDone& d);
    void drop_pics(int slot);
    void refill(int slot);
    int64_t pic_left() const;
    bool lacks(int slot) const;
    bool filling(int slot) const;
    bool bare(int slot) const { return laid(slot) && slot_[slot].bare; }
    void set_edge_hit(bool hit) { edge_hit_ = hit; }
    bool can_open() const { return src_ && src_->run(); }
    bool wants_room() const { return src_ && src_->wants_room(); }
    void open(const std::string& path, uint64_t size, int64_t mtime);
    void close();
    void set_box(Rect box, Rect text);
    Rect inset(Rect box) const { return box.grow(-margin_); }
    bool live() const { return gen_ != 0; }
    bool opened() const { return opened_; }
    bool failed() const { return failed_; }
    void toc(BookToc& out) const;
    bool ready() const { return opened_ && !failed_ && slot_[shown_].laid; }
    News news();
    bool work(bool idle);
    bool settled() const;
    bool slicing() const { return opened_ && !failed_ && busy_ && loading_ == kReadNone && !fly_.id; }
    bool loading() const { return loading_ != kReadNone; }
    Act event(const Event& e, int64_t now);
    fx cut(int i) const
    {
        fx w = box_.x1 >= kPortraitW ? canvas_w() : fx_div(fx_int(box_.x1), ppu());
        return i == 0 ? w / 3 : w - w / 3;
    }
#if FD_DEVCTL
    bool chrome_shown() const { return chrome_; }
    bool rtl() const { return rtl_; }
    const Chrome& head() const { return head_; }
    bool held_at(fx& x, fx& y) const
    {
        x = tx_;
        y = ty_;
        return touch_;
    }
#endif
    void cancel_touch() { touch_ = false; }
    bool touching() const { return touch_; }
    bool turn(int dir);
    void start_over();
    void show_first();
    void show_row(uint32_t row);
    void resume(uint32_t spine, uint32_t src);
    bool spot(uint32_t& spine, uint32_t& src) const;
    uint64_t key() const { return src_->key(); }
    uint32_t pictures() const { return laid(shown_) ? src_->laid(shown_).pics : 0; }
    int toc_row(int pressed) const;
    void toc_pages(std::vector<uint32_t>& out) const;
    uint32_t toc_rev() const { return toc_rev_; }
    void toggle_chrome();
    int shown() const { return shown_; }
    int want() const { return want_; }
    int target() const { return want_ >= 0 && want_ != shown_ ? want_ : (shown_ + 1) % kReadSlots; }
    void apply(int slot);
    bool laid(int slot) const { return ready() && slot_[slot].laid; }
    bool aimed(int slot) const;
    uint32_t ver(int slot) const { return slot_[slot].ver; }
    uint32_t base(int slot) const { return slot_[slot].base; }
    uint32_t pics(int slot) const { return slot_[slot].pics; }
    void retry_chrome();
    void starve(int slot);
    int chrome_bands(Rect* out) const;
    bool paint(Canvas& c, int slot, int ox, int oy);
    void paint_text(Canvas& c, uint32_t rgb);
    int lines(Rect* out, int cap) const;
    std::string place() const;
    const std::string& title() const { return title_; }
    bool dirty() const { return dirty_; }
    void clean() { dirty_ = false; }
    void invalidate() { dirty_ = true; }

private:
    struct Pos {
        uint32_t item = kReadNone, page = 0;
        bool operator==(const Pos& o) const { return item == o.item && page == o.page; }
        bool operator!=(const Pos& o) const { return !(*this == o); }
    };
    struct Slot {
        Pos pos, shed, tried;
        bool laid = false, chrome = false, vertical = false, set = false, bare = false, again = false,
             blank = false;
        uint32_t ver = 0, base = 0, pics = 0, got = 0;
        std::shared_ptr<const Image> pic[kPagePics];
    };
    struct Fly {
        uint64_t id = 0;
        int slot = 0;
        uint32_t i = 0, base = 0, entry = kReadNone;
    };
    enum class Step : uint8_t { Done, Wait, Need };
    enum class Big : uint8_t { No, Read, Laid, Short };
    struct TocRow {
        uint64_t frag = 0;
        uint32_t spine = 0, label = kReadNone;
    };

    Flow& flow(uint32_t k) { return k ? fb_ : fa_; }
    const Flow& flow(uint32_t k) const { return k ? fb_ : fa_; }
    bool holds(uint32_t item) const;
    uint32_t known(uint32_t item, bool& all) const;
    bool linear(uint32_t i) const;
    uint32_t next_linear(uint32_t i) const;
    uint32_t prev_linear(uint32_t i) const;
    bool first_page(Pos& out, uint32_t& need) const;
    bool seek(Pos& out, uint32_t& need);
    void page_first(uint32_t item);
    void stand();
    uint32_t unpaged(uint32_t after) const;
    bool page_no(const Pos& p, uint32_t& out) const;
    void restart();
    void come_from();
    void go(uint32_t item, uint32_t row);
    void toc_rows();
    bool wanted(uint32_t item) const;
    void skip(uint32_t item, Big how);
    void shortage(uint32_t item);
    bool turned_to(uint32_t item) const;
    bool left_out(uint32_t item) const { return big_[item] == Big::Read || big_[item] == Big::Laid; }
    bool barred(uint32_t item);
    void keep_out(uint32_t item);
    Step laid_out(uint32_t item, ReadPart part);
    uint32_t anchor_src(uint32_t item, uint64_t frag) const;
    uint32_t page_at(uint32_t item, uint32_t src) const;
    void toc_place(uint32_t item);
    Step seek_mark();
    bool advance(Pos p, Pos& out, uint32_t& need) const;
    bool retreat(Pos p, Pos& out, uint32_t& need) const;
    void aim(int slot, bool has, Pos p);
    Step item_ready(uint32_t item);
    Step paginate();
    Step lay(int slot);
    bool make(int slot);
    void pic_send(std::vector<uint8_t> bytes);
    void pic_land(std::shared_ptr<const Image> img);
    void pic_bad();
    void pic_later();
    void draw_pics(Canvas& c, int slot, int ox, int oy);
    void ask_load(uint32_t item);
    void refuse(const char* part, const char* why, bool run = false);
    bool chrome_lines(Canvas& c, int slot, int ox, int oy);
    void progress(int slot, char* out, size_t n) const;
    FlowLook look_of(const ItemRuns& r) const;

    Fonts& fonts_;
    BookReader* src_ = nullptr;
    std::function<void()> give_;
    std::function<void(DecodeAsk)> pic_ask_;
    std::function<bool(uint64_t, long)> pic_room_;
    Fly fly_;
    uint64_t pic_id_ = 0;
    int64_t pic_at_ = 0, pic_gap_ = 0;
    std::vector<bool> bad_pics_;
    std::string path_;
    uint64_t bytes_ = 0;
    int64_t mtime_ = 0;
    Flow fa_, fb_;
    uint32_t flow_item_[kReadLoads] = {kReadNone, kReadNone};
    int flow_slot_[kReadLoads] = {-1, -1};
    uint32_t held_[kReadLoads] = {kReadNone, kReadNone};
    uint32_t depth_ = 0;
    uint32_t gen_ = 0, paged_ = 0, rows_ = 0, loading_ = kReadNone, moving_ = kReadNone, seek_item_ = kReadNone;
    uint32_t seek_at_ = 0, seek_row_ = kReadNone, toc_rev_ = 0;
    uint32_t back_item_ = kReadNone, back_at_ = 0;
    std::vector<TocRow> toc_;
    std::vector<uint32_t> toc_at_;
    std::vector<Big> big_;
    bool opened_ = false, failed_ = false, roomy_ = true, rtl_ = false, rtl_known_ = false, chrome_ = false,
         jumping_ = false, waits_ = false;
    bool dirty_ = false, touch_ = false, busy_ = false, edge_hit_ = false, edge_ = false, stand_ = false,
         seek_mark_ = false;
    char stand_line_[32] = {};
    uint32_t stand_item_ = kReadNone, stand_src_ = 0;
    News due_ = News::None;
    Slot slot_[kReadSlots];
    Pos pos_, jump_;
    int shown_ = 0, want_ = -1;
    fx tx_ = 0, ty_ = 0;
    Chrome head_;
    std::string title_;
    int margin_ = 0;
    Rect box_ = kScreen, text_ = kScreen;
};

}
