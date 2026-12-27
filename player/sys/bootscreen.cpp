#include "bootscreen.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "../lib/md5.h"
#include "../lib/util.h"
#include "gpt.h"

namespace fd {

namespace {

constexpr const ScreenBoard& kBoard = kScreenBoard;
constexpr size_t kDirectAlign = 4096;
constexpr int kTries = 3;

struct Place {
    size_t at, bytes;
};

class Part {
public:
    Part(const std::string& dev, const MiscIo& io) : io_(io), dev_(dev)
    {
        fd_ = dev.empty() ? -1 : io.open(dev.c_str(), O_RDWR | O_CLOEXEC | O_DSYNC | io.direct);
        if (fd_ >= 0 && flock(fd_, LOCK_EX) != 0) {
            close(fd_);
            fd_ = -1;
        }
    }
    ~Part()
    {
        if (fd_ >= 0)
            close(fd_);
    }
    Part(const Part&) = delete;
    Part& operator=(const Part&) = delete;
    bool load() { return fd_ >= 0 && screen_read(dev_, kBoard.bytes, want, io_); }

    bool put(size_t at, const uint8_t* p, size_t n)
    {
        memcpy(want.data() + at, p, n);
        uint8_t* b = (uint8_t*)aligned_alloc(kDirectAlign, (n + kDirectAlign - 1) / kDirectAlign * kDirectAlign);
        if (!b)
            return false;
        memcpy(b, p, n);
        size_t done = 0;
        while (done < n) {
            ssize_t w = io_.write(fd_, b + done, n - done, (off_t)(at + done));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                break;
            done += (size_t)w;
        }
        free(b);
        return done == n && io_.sync(fd_) == 0;
    }

    bool same(size_t at = 0, size_t n = kBoard.bytes) const
    {
        std::vector<uint8_t> have;
        return screen_read(dev_, kBoard.bytes, have, io_) && !memcmp(have.data() + at, want.data() + at, n);
    }

    bool stop(size_t at)
    {
        std::vector<uint8_t> head(kBoard.stop.begin(), kBoard.stop.end());
        head.resize(kSector, 0);
        for (int i = 0; i < kTries; i++)
            if (put(at, head.data(), kSector) && same(at, kSector))
                return true;
        return false;
    }

    bool put_file(const ScreenPlace& p, const std::vector<uint8_t>& gz)
    {
        std::vector<uint8_t> file = gz;
        file.resize(p.bytes, 0);
        if (kBoard.order == ScreenOrder::Whole)
            return put(p.file, file.data(), p.bytes) && same();
        return stop(p.file) && put(p.file + kSector, file.data() + kSector, p.bytes - kSector) && same() &&
               put(p.file, file.data(), kSector) && same();
    }

    std::vector<uint8_t> want;

private:
    const MiscIo& io_;
    std::string dev_;
    int fd_ = -1;
};

std::vector<uint8_t> cut(const std::vector<uint8_t>& v, const Place& p)
{
    return {v.begin() + (long)p.at, v.begin() + (long)(p.at + p.bytes)};
}

void tell(const ScreenIo& s, const std::string& line)
{
    if (s.say)
        s.say("bootscreen " + line);
}

bool put_all(Part& part, size_t at, const std::vector<uint8_t>& bytes)
{
    for (int i = 0; i < kTries; i++) {
        part.put(at, bytes.data(), bytes.size());
        if (part.same())
            return true;
    }
    return false;
}

std::vector<uint8_t> fune_file(const std::vector<uint8_t>& part, const std::vector<uint8_t>& art, const ScreenPlace& at)
{
    std::vector<uint8_t> file = cut(part, {at.file, at.bytes});
    std::fill(std::copy(art.begin(), art.end(), file.begin()), file.end() - (long)at.after, 0);
    return file;
}

std::string whose(const char* text)
{
    std::string s = text;
    size_t at = s.find('%');
    return at == std::string::npos ? s : s.replace(at, 1, kBoard.whose);
}

bool spare(const ScreenIo& s) { return kBoard.spare && kBoard.spare(s); }

ScreenEnd draw_stock(const ScreenIo& s, Part& part, const ScreenPlace& at)
{
    const std::vector<uint8_t> stock = cut(part.want, {at.copy, at.bytes});
    for (int i = 0; i < 2; i++)
        if (part.put_file(at, stock))
            return ScreenEnd::Done;
    if (kBoard.order != ScreenOrder::HeadLast) {
        tell(s, "picture not proven");
        return ScreenEnd::PictureUnproven;
    }
    bool head = part.stop(at.file);
    tell(s, std::string("picture not proven, its first sector ") + (head ? "cleared" : "not cleared"));
    return ScreenEnd::PictureUnproven;
}

ScreenEnd fune_picture(const ScreenIo& s, Part& part, const ScreenPlace& at)
{
    ScreenPicture p = screen_picture(part.want, s.art, at);
    if (p == ScreenPicture::Fune) {
        tell(s, "picture fune already");
        return ScreenEnd::Done;
    }
    bool bare = p == ScreenPicture::Bare && spare(s);
    if (p == ScreenPicture::Unlike || p == ScreenPicture::Damaged || (p == ScreenPicture::Bare && !bare)) {
        tell(s, std::string("picture refused, ") + kBoard.part + " reads " + screen_picture_name(p));
        return ScreenEnd::Refused;
    }
    if (s.art.empty() || s.art.size() > at.size) {
        tell(s, "picture refused, no fune picture that fits in this image");
        return ScreenEnd::Refused;
    }
    if (kBoard.unpacks && !kBoard.unpacks(part.want, fune_file(part.want, s.art, at))) {
        tell(s, "picture refused, the fune picture does not unpack");
        return ScreenEnd::Refused;
    }
    if (at.stock) {
        std::vector<uint8_t> stock = cut(part.want, {at.file, at.bytes});
        stock.resize(kBoard.room, 0);
        if (!put_all(part, at.copy, stock)) {
            put_all(part, at.copy, std::vector<uint8_t>(kBoard.room, 0));
            tell(s, whose("picture kept, the copy of % did not read back"));
            return ScreenEnd::Kept;
        }
    }
    if (part.put_file(at, fune_file(part.want, s.art, at))) {
        tell(s, "picture fune written");
        return ScreenEnd::Done;
    }
    if (bare) {
        bool head = part.stop(at.file) || part.same(at.file, kSector);
        tell(s, head ? "picture kept, the fune one did not read back" : whose("picture not proven, no copy of %"));
        return head ? ScreenEnd::Kept : ScreenEnd::PictureUnproven;
    }
    if (draw_stock(s, part, at) != ScreenEnd::Done)
        return ScreenEnd::PictureUnproven;
    tell(s, "picture put back, the fune one did not read back");
    return ScreenEnd::Kept;
}

ScreenEnd stock_picture(const ScreenIo& s, Part& part, const ScreenPlace& at)
{
    ScreenPicture p = screen_picture(part.want, s.art, at);
    if (p == ScreenPicture::Stock) {
        tell(s, whose("picture % already"));
        return ScreenEnd::Done;
    }
    if (p == ScreenPicture::Bare || (p == ScreenPicture::Fune && !at.copied)) {
        if (!spare(s)) {
            tell(s, whose("picture untouched, % copy is gone"));
            return ScreenEnd::Refused;
        }
        bool head = p == ScreenPicture::Bare || put_all(part, at.file, std::vector<uint8_t>(kSector, 0));
        tell(s, head ? whose("picture % from the bootloader, its copy is gone") : "picture not proven, its copy is gone");
        return head ? ScreenEnd::Done : ScreenEnd::PictureUnproven;
    }
    if (p == ScreenPicture::Unread || p == ScreenPicture::Unlike || p == ScreenPicture::Damaged) {
        tell(s, std::string("picture untouched, ") + kBoard.part + " reads " + screen_picture_name(p));
        return ScreenEnd::Refused;
    }
    if (p != ScreenPicture::Copying && draw_stock(s, part, at) != ScreenEnd::Done)
        return ScreenEnd::PictureUnproven;
    bool clear = put_all(part, at.copy, std::vector<uint8_t>(kBoard.room, 0));
    tell(s, whose(clear ? "picture % put back" : "picture % put back, its copy not cleared"));
    return clear ? ScreenEnd::Done : ScreenEnd::Kept;
}

ScreenEnd change(bool fune, const ScreenIo& s)
{
    Part part(kBoard.node(s), s.io);
    ScreenPlace at;
    if (!part.load()) {
        tell(s, std::string("picture untouched, ") + kBoard.part + " not read");
        return ScreenEnd::Kept;
    }
    screen_place(part.want, at);
    return fune ? fune_picture(s, part, at) : stock_picture(s, part, at);
}

}

std::string screen_md5(const uint8_t* p, size_t n)
{
    Md5 m;
    m.update(p, n);
    return m.hex();
}

bool screen_blank(const uint8_t* p, size_t n)
{
    return std::all_of(p, p + n, [](uint8_t v) { return v == 0; });
}

bool screen_read(const std::string& dev, size_t bytes, std::vector<uint8_t>& out, const MiscIo& io)
{
    uint64_t have = 0;
    out.clear();
    if (dev.empty() || !block_size(dev, have, io) || have != bytes)
        return false;
    out.reserve(bytes);
    AbError e = block_scan(dev, 0, bytes, [&out](const uint8_t* p, size_t n) {
        out.insert(out.end(), p, p + n);
        return true;
    }, io);
    if (e == AbError::Ok && out.size() == bytes)
        return true;
    out.clear();
    return false;
}

bool screen_cut_slot(const uint8_t* slot, const uint8_t* file, size_t bytes, size_t room)
{
    for (size_t at = 0; at < room; at += kSector)
        if (!screen_blank(slot + at, kSector) && (at >= bytes || memcmp(slot + at, file + at, kSector) != 0))
            return false;
    return true;
}

const char* screen_picture_name(ScreenPicture p)
{
    switch (p) {
    case ScreenPicture::Unread:
        return "unread";
    case ScreenPicture::Unlike:
        return "unlike";
    case ScreenPicture::Stock:
        return kBoard.word;
    case ScreenPicture::Copying:
        return "copying";
    case ScreenPicture::Fune:
        return "fune";
    case ScreenPicture::Partial:
        return "partial";
    case ScreenPicture::Bare:
        return "bare";
    case ScreenPicture::Damaged:
        return "damaged";
    }
    return "unread";
}

bool screen_place(const std::vector<uint8_t>& part, ScreenPlace& out)
{
    out = ScreenPlace{};
    return part.size() == kBoard.bytes && kBoard.place(part, out);
}

ScreenPicture screen_picture(const std::vector<uint8_t>& part, const std::vector<uint8_t>& art, const ScreenPlace& at)
{
    using P = ScreenPicture;
    if (part.size() != kBoard.bytes)
        return P::Unread;
    if (!at.file || (at.stock && !at.copy))
        return P::Unlike;
    const uint8_t* file = part.data() + at.file;
    if (at.stock)
        return screen_blank(part.data() + at.copy, kBoard.room) ? P::Stock : P::Copying;
    if (!art.empty() && art.size() <= at.size && cut(part, {at.file, at.bytes}) == fune_file(part, art, at))
        return P::Fune;
    return at.copied ? P::Partial : screen_blank(file, kSector) ? P::Bare : P::Damaged;
}

std::vector<std::string> screen_facts(const ScreenIo& s)
{
    std::vector<uint8_t> part;
    ScreenPlace at;
    screen_read(kBoard.node(s), kBoard.bytes, part, s.io);
    screen_place(part, at);
    std::vector<std::string> f = kBoard.facts(s, part, at);
    f.push_back(std::string("facts picture ") + screen_picture_name(screen_picture(part, s.art, at)));
    return f;
}

ScreenEnd screen_fune(const ScreenIo& s) { return change(true, s); }

ScreenEnd screen_stock(const ScreenIo& s) { return change(false, s); }

ScreenEnd screen_run(bool fune, std::function<void(const std::string&)> say)
{
    const std::string data = kBoard.data, path = data + "/bootscreen.log";
    std::string log;
    ScreenIo s = screen_io();
    s.say = [&log, &say](const std::string& line) {
        log += line + "\n";
        say(line);
    };
    for (const std::string& line : screen_facts(s))
        tell(s, line);
    ScreenEnd end = fune ? screen_fune(s) : screen_stock(s);
    std::string last = std::string("bootscreen ") + (fune ? "fune" : "stock") + " end " + std::to_string((int)end);
    log += last + "\n";
    if (access((data + "/.funeos-dir").c_str(), F_OK) == 0 && !write_atomic(path, log.data(), log.size()))
        fprintf(stderr, "funeos: %s not written\n", path.c_str());
    say(last);
    return end;
}

int screen_verb(const std::string& op)
{
    if (op != "show" && op != "fune" && op != "stock")
        return -1;
    auto say = [](const std::string& line) {
        printf("%s\n", line.c_str());
        fflush(stdout);
    };
    if (op == "show") {
        for (const std::string& line : screen_facts(screen_io()))
            say("bootscreen " + line);
        return 0;
    }
    for (int sig : {SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGPIPE})
        signal(sig, SIG_IGN);
    return (int)screen_run(op == "fune", say);
}

ScreenIo screen_io()
{
    ScreenIo s;
    s.art = kBoard.art();
    return s;
}

}
