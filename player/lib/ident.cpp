#include "ident.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../core/log.h"
#include "../core/logevent.h"
#include "../core/rand.h"
#include "../net/clock.h"
#include "../sig/sig.h"
#include "cards.h"
#include "library.h"
#include "persist.h"
#include "util.h"

namespace fd {

namespace {

constexpr char kUnitMagic[6] = {'F', 'D', 'U', 'I', 'D', '1'};
constexpr char kCardMagic[6] = {'F', 'D', 'C', 'I', 'D', '1'};
constexpr size_t kUnitBytes = 35, kCardBytes = 65, kCardHead = 15, kCardPrefix = 37;

enum class CardRead : uint8_t { None, Valid, Bad, Newer, Unread };

struct CardFile {
    uint64_t id = 0, parent = 0, sect = 0, cid = 0;
    uint32_t ser = 0;
    uint8_t fs = 0, has = 0;
};

template <class T> void put_le(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

template <class T> T take(const uint8_t* p)
{
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

uint64_t sha64(const std::string& s)
{
    uint8_t h[sig::kShaLen];
    sig::sha256(s.data(), s.size(), h);
    uint64_t v = take<uint64_t>(h);
    return v ? v : 1;
}

uint8_t fs_code(const std::string& fs)
{
    return fs == "fat12" ? 1 : fs == "fat16" ? 2 : fs == "fat32" ? 3 : fs == "exfat" ? 4 : 0;
}

std::vector<uint8_t> card_bytes(const CardId& c, uint64_t id, uint64_t parent, int64_t made)
{
    std::vector<uint8_t> b(kCardMagic, kCardMagic + 6);
    b.push_back(1);
    put_le(b, id);
    b.push_back(fs_code(c.fs));
    put_le(b, c.has_serial ? c.serial : 0u);
    b.push_back(c.has_serial ? 1 : 0);
    put_le(b, c.sectors);
    put_le(b, birth_cid(cid_form(c.cid)));
    put_le(b, parent);
    put_le(b, made);
    put_le(b, uint64_t{0});
    put_le(b, crc32(b.data(), b.size()));
    return b;
}

CardRead card_read(const std::string& path, CardFile& f, int& err)
{
    std::vector<uint8_t> b;
    errno = 0;
    if (!read_file(path, b, 4096)) {
        err = errno;
        if (err == ENOENT || err == ENOTDIR)
            return CardRead::None;
        return err ? CardRead::Unread : CardRead::Bad;
    }
    bool head = b.size() >= 7 && memcmp(b.data(), kCardMagic, 6) == 0;
    if (head && b.size() >= kCardHead)
        f.id = take<uint64_t>(b.data() + 7);
    bool newer = head && b[6] > 1 && b.size() >= kCardPrefix;
    bool v1 = head && b[6] == 1 && b.size() == kCardBytes && take<uint32_t>(b.data() + 61) == crc32(b.data(), 61);
    if (!(v1 || newer) || !f.id || !take<uint64_t>(b.data() + 29))
        return CardRead::Bad;
    f.fs = b[15];
    f.ser = take<uint32_t>(b.data() + 16);
    f.has = b[20];
    f.sect = take<uint64_t>(b.data() + 21);
    f.cid = take<uint64_t>(b.data() + 29);
    if (newer)
        return CardRead::Newer;
    f.parent = take<uint64_t>(b.data() + 37);
    return CardRead::Valid;
}

}

std::string cid_form(const std::string& cid)
{
    if (cid.size() != 32)
        return "";
    for (char ch : cid)
        if (!isxdigit((unsigned char)ch))
            return "";
    std::string out = cid.substr(0, 30);
    for (char& ch : out)
        ch = (char)tolower((unsigned char)ch);
    return out;
}

uint64_t volume_id(const CardId& c)
{
    char serial[16] = "none";
    if (c.has_serial)
        snprintf(serial, sizeof serial, "%08x", c.serial);
    return sha64("funeos card 1\n" + c.fs + "\n" + serial + "\n" + std::to_string(c.sectors) + "\n" +
                 cid_form(c.cid));
}

uint64_t birth_cid(const std::string& form) { return sha64(form); }

StampIn Ident::read_input() const
{
    std::function<StampIn()> in;
    {
        std::lock_guard<std::mutex> l(mu_);
        in = input;
    }
    return in ? in() : StampIn{};
}

int64_t Ident::now_ms() const
{
    StampIn in = read_input();
    return in.ms >= 0 && (uint64_t)in.ms <= kHlcMaxMs ? in.ms : 0;
}

bool Ident::put(const std::string& path, const std::vector<uint8_t>& b, mode_t mode, WriteForm form) const
{
    return write ? write(path, b, mode, form) : write_atomic(path, b.data(), b.size(), "", mode, form);
}

Ident::~Ident()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (stop_ >= 0) {
        uint64_t one = 1;
        ssize_t r = ::write(stop_, &one, sizeof one);
        (void)r;
    }
    if (th_.joinable())
        th_.join();
    if (stop_ >= 0)
        close(stop_);
    if (persist_)
        persist_->stop();
}

void Ident::wire(Library& lib, Persist& p, const std::string& data_dir, const NetClock* clock)
{
    lib.card_pin = [this, &p, &lib](const std::string& root, const CardId& c,
                                    std::function<void(const CardPin&)> publish) {
        CardPlan pl = plan(root, c);
        publish(pl.pin);
        log_.mount(root, lib.card_data_dir(), pl.pin);
        if (pl.write)
            pin(p, root, pl, [publish, at = pl.pin](CardIdState s) mutable {
                at.state = s;
                publish(at);
            });
        return pl.pin;
    };
    lib.log_seam.change = [this](uint64_t card, LogKind k, uint64_t key, const LogItem& item, const LogProv& prov) {
        return log_.change(card, k, key, item, prov);
    };
    lib.log_seam.here = [this](uint64_t card, LogKind k, uint64_t key, bool on) { log_.here(card, k, key, on); };
    lib.log_seam.apply = [this](uint64_t card, const std::vector<uint8_t>& e) { return log_.apply(card, e); };
    lib.log_seam.reconcile = [this](const LogDiff& d) { log_.reconcile(d); };
    lib.log_seam.area = [this] { return log_.area(); };
    std::function<StampIn()> in;
    if (clock)
        in = [clock] {
            ClockSource src;
            int64_t ms = clock->utc_ms(src);
            return ms < 0 ? StampIn{} : StampIn{ms, (uint8_t)src};
        };
    {
        std::lock_guard<std::mutex> l(mu_);
        input = std::move(in);
    }
    std::string dir = data_dir + "/" + kIdentDir + "/";
    bool had = load(dir + kUnitFile);
    persist_ = &p;
    log_.wire(p, dir + kUnitLog);
    stop_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    th_ = std::thread([this, had] { run(had); });
    pthread_setname_np(th_.native_handle(), "fd-ident");
}

void Ident::area(const std::string& root, const std::string& dir)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        area_root_ = root;
        area_dir_ = dir;
    }
    area_open();
}

uint64_t Ident::area_id() const
{
    uint64_t id = unit();
    if (!id)
        return 0;
    char hex[20];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)id);
    return sha64(std::string("funeos internal 1\n") + hex);
}

void Ident::area_open()
{
    std::string root, dir;
    {
        std::lock_guard<std::mutex> l(mu_);
        root = area_root_;
        dir = area_dir_;
    }
    uint64_t id = root.empty() ? 0 : area_id();
    if (id && id != log_.area())
        log_.mount_area(root, dir, id);
}

void Ident::run(bool had)
{
    if (!had && !make())
        return;
    area_open();
    for (;;) {
        bool renew;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [this] { return stopping_ || renew_ || epochs_.size() < kEpochs; });
            if (stopping_)
                return;
            renew = renew_;
        }
        uint64_t v = 0;
        if (!(random ? random(v) : rand64_wait(v, stop_))) {
            if (!stopping_)
                fprintf(stderr, "funeos: ident: no random bytes, no log epochs\n");
            return;
        }
        if (!v)
            continue;
        int64_t made = renew ? now_ms() : 0;
        uint64_t old = 0;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (renew) {
                old = old_;
                id_ = v;
                made_ = made;
                ceiling_ = 0;
                said_ = false;
                renew_ = false;
                raise(hi_);
                log_event("funeos: ident: a new unit id in %s\n", path_.c_str());
            } else {
                epochs_.push_back(v);
            }
        }
        if (renew) {
            area_open();
            log_.renewed(old, v);
        }
        log_.ready();
    }
}

bool Ident::epoch(uint64_t& v)
{
    std::lock_guard<std::mutex> l(mu_);
    if (epochs_.empty())
        return false;
    v = epochs_.back();
    epochs_.pop_back();
    cv_.notify_all();
    return true;
}

void Ident::clash()
{
    std::lock_guard<std::mutex> l(mu_);
    if (!id_ || renew_)
        return;
    fprintf(stderr, "funeos: ident: an entry of this unit's id is above its clock, a new unit id\n");
    old_ = id_;
    id_ = 0;
    renew_ = true;
    cv_.notify_all();
}

bool Ident::load(const std::string& path)
{
    std::vector<uint8_t> b;
    bool had = read_file(path, b, 4096);
    std::lock_guard<std::mutex> l(mu_);
    path_ = path;
    if (had && b.size() == kUnitBytes && memcmp(b.data(), kUnitMagic, 6) == 0 && b[6] == 1 &&
        take<uint32_t>(b.data() + 31) == crc32(b.data(), 31) && take<uint64_t>(b.data() + 7) &&
        take<uint64_t>(b.data() + 15) != kHlcMax) {
        id_ = take<uint64_t>(b.data() + 7);
        ceiling_ = hi_ = take<uint64_t>(b.data() + 15);
        made_ = take<int64_t>(b.data() + 23);
        said_ = false;
        return true;
    }
    if (had)
        fprintf(stderr, "funeos: ident: %s is bad, a new unit id\n", path.c_str());
    return false;
}

bool Ident::make()
{
    uint64_t id = 0;
    while (!id) {
        if (!(random ? random(id) : rand64_wait(id, stop_))) {
            if (!stopping_)
                fprintf(stderr, "funeos: ident: no random bytes, no unit id\n");
            return false;
        }
    }
    int64_t made = now_ms();
    std::lock_guard<std::mutex> l(mu_);
    id_ = id;
    made_ = made;
    ceiling_ = 0;
    said_ = false;
    hi_ = (uint64_t)build_utc() * 1000 << 16;
    raise(hi_);
    log_event("funeos: ident: a new unit id in %s\n", path_.c_str());
    return true;
}

uint64_t Ident::unit() const
{
    std::lock_guard<std::mutex> l(mu_);
    return ceiling_ ? id_ : 0;
}

uint64_t Ident::ceiling() const
{
    std::lock_guard<std::mutex> l(mu_);
    return ceiling_;
}

uint64_t Ident::hlc() const
{
    std::lock_guard<std::mutex> l(mu_);
    return hi_;
}

bool Ident::raise(uint64_t hlc)
{
    if (ceiling_ && (hlc < ceiling_ || ceiling_ == kHlcMax))
        return true;
    uint64_t c = hlc > kHlcMax - (kCeilingMs << 16) ? kHlcMax : hlc + (kCeilingMs << 16);
    std::vector<uint8_t> b(kUnitMagic, kUnitMagic + 6);
    b.push_back(1);
    put_le(b, id_);
    put_le(b, c);
    put_le(b, made_);
    put_le(b, crc32(b.data(), b.size()));
    std::string dir = dir_of(path_);
    errno = 0;
    if ((::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST) && put(path_, b, 0600)) {
        ceiling_ = c;
        said_ = false;
        return true;
    }
    if (!said_)
        fprintf(stderr, "funeos: ident: %s not written: %s, no stamps until it is\n", path_.c_str(), strerror(errno));
    said_ = true;
    return false;
}

bool Ident::stamp(Stamp& out, uint8_t* clock)
{
    StampIn in = read_input();
    std::lock_guard<std::mutex> l(mu_);
    if (!id_)
        return false;
    uint64_t next;
    uint8_t label = kClockStep;
    if (in.ms >= 0 && (uint64_t)in.ms <= kHlcMaxMs && (uint64_t)in.ms > hi_ >> 16) {
        next = (uint64_t)in.ms << 16;
        label = in.clock;
    } else if (hi_ < kHlcMax) {
        next = hi_ + 1;
    } else {
        if (!said_)
            fprintf(stderr, "funeos: ident: the clock is at its cap, no stamps\n");
        said_ = true;
        return false;
    }
    if (!raise(next))
        return false;
    hi_ = next;
    out = Stamp{next, id_};
    if (clock)
        *clock = label;
    return true;
}

bool Ident::plausible(uint64_t hlc) const
{
    StampIn in = read_input();
    uint64_t ahead = (uint64_t)NetClock::kAheadS * 1000, now = (uint64_t)build_utc() * 1000;
    if (in.ms > 0 && (uint64_t)in.ms > now)
        now = (uint64_t)in.ms;
    std::lock_guard<std::mutex> l(mu_);
    return hlc <= hi_ || (hlc >> 16) <= std::min(now, kHlcMaxMs - ahead) + ahead;
}

bool Ident::see(const Stamp& s)
{
    if (!plausible(s.hlc))
        return false;
    std::lock_guard<std::mutex> l(mu_);
    if (!id_)
        return false;
    if (s.hlc <= hi_)
        return true;
    if (!raise(s.hlc))
        return false;
    hi_ = s.hlc;
    return true;
}

bool Ident::start_over()
{
    StampIn in = read_input();
    if (in.ms <= 0 || (uint64_t)in.ms > kHlcMaxMs - kAheadDayMs)
        return false;
    uint64_t now = (uint64_t)in.ms << 16, limit = ((uint64_t)in.ms + kAheadDayMs) << 16;
    return log_.start_over(limit, [this, now, limit](uint64_t low) {
        std::lock_guard<std::mutex> l(mu_);
        if (!id_ || hi_ <= limit)
            return false;
        uint64_t hi = hi_, ceiling = ceiling_;
        hi_ = std::max(now, low);
        ceiling_ = 0;
        if (raise(hi_)) {
            log_event("funeos: ident: the order of changes starts over, it was %llu s ahead\n",
                      (unsigned long long)(((hi >> 16) - (now >> 16)) / 1000));
            return true;
        }
        hi_ = hi;
        ceiling_ = ceiling;
        return false;
    });
}

CardPlan Ident::plan(const std::string& root, const CardId& c) const
{
    CardPlan p;
    if (c.fs.empty())
        return p;
    std::string path = root + "/" + kCardDir + "/" + kCardIdName, form = cid_form(c.cid);
    CardFile f;
    int err = 0;
    CardRead r = card_read(path, f, err);
    p.pin.id = volume_id(c);
    bool same = (r == CardRead::Valid || r == CardRead::Newer) && f.fs == fs_code(c.fs) &&
                f.has == (c.has_serial ? 1 : 0) && f.ser == (c.has_serial ? c.serial : 0u) && f.sect == c.sectors &&
                (form.empty() || f.cid == birth_cid(form));
    if (same) {
        p.pin = CardPin{f.id, r == CardRead::Valid ? f.parent : 0, CardIdState::Pinned};
        return p;
    }
    if (r == CardRead::Unread) {
        p.pin.state = CardIdState::IoError;
        fprintf(stderr, "funeos: card id: %s not read: %s\n", path.c_str(), strerror(err));
        return p;
    }
    p.pin.parent = f.id;
    if (r == CardRead::Bad) {
        p.pin.state = CardIdState::Bad;
        fprintf(stderr, "funeos: card id: %s is bad\n", path.c_str());
    }
    if (form.empty())
        return p;
    p.write = true;
    p.aside = r == CardRead::Bad;
    p.bytes = card_bytes(c, p.pin.id, p.pin.parent, now_ms());
    return p;
}

CardIdState Ident::put_card(const std::string& dir, const CardPlan& plan) const
{
    std::string path = dir + "/" + kCardIdName;
    if (plan.aside && rename_sync(path.c_str(), (dir + "/" + kCardIdBad).c_str()) != 0) {
        int e = errno;
        if (e == EROFS)
            return CardIdState::Bad;
        fprintf(stderr, "funeos: card id: %s not kept aside: %s\n", path.c_str(), strerror(e));
        return CardIdState::IoError;
    }
    errno = 0;
    if (mkdirs(dir) && put(path, plan.bytes, 0644, WriteForm::Synced))
        return CardIdState::Pinned;
    int e = errno;
    if (e == EROFS || e == ENOSPC)
        return CardIdState::Volume;
    fprintf(stderr, "funeos: card id: %s not written: %s\n", path.c_str(), strerror(e));
    return CardIdState::IoError;
}

uint64_t Ident::pin(Persist& p, const std::string& root, const CardPlan& plan, std::function<void(CardIdState)> done)
{
    std::string dir = root + "/" + kCardDir;
    return p.call(
        dir + "/" + kCardIdName,
        [this, dir, plan, done] {
            CardIdState s = put_card(dir, plan);
            if (done)
                done(s);
        },
        {}, false);
}

}
