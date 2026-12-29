#include "userarea.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../core/logevent.h"
#include "../lib/cards.h"
#include "../lib/lrcstore.h"
#include "../lib/tags.h"
#include "../lib/util.h"
#include "a105upt.h"

namespace fd {

namespace {

constexpr uint64_t kAreaThumbRoom = 256u << 20, kAreaIndexRoom = 32u << 20;

constexpr uint64_t image_room()
{
    uint64_t n = 0;
    if constexpr (board::staged_image(board::kUpdateKind))
        for (size_t i = 0; i < kUptBoard.entries; i++)
            n += kUptBoard.caps[i];
    return std::max(std::min(n, kUptBoard.total), kUpdReserve);
}

constexpr const char* kRecoveredDir = "recovered";
constexpr int kLostDepth = 16, kLostNames = 1000, kId3Tags = 4;
constexpr size_t kLostHead = 16, kLostLyric = 256u << 10, kStoreStem = 16;

struct Magic {
    size_t off;
    std::string_view text;
    Format format;
    const char* ending;
};

constexpr Magic kMagic[] = {
    {0, "fLaC", Format::Flac, "flac"}, {0, "MAC ", Format::Ape, "ape"},   {0, "wvpk", Format::WavPack, "wv"},
    {0, "DSD ", Format::Dsf, "dsf"},   {0, "FRM8", Format::Dff, "dff"},   {0, "caff", Format::Caf, "caf"},
    {0, "OggS", Format::Ogg, "ogg"},   {4, "ftyp", Format::Mp4, "m4a"},   {8, "WAVE", Format::Wav, "wav"},
    {8, "AIFF", Format::Aiff, "aiff"}, {8, "AIFC", Format::Aiff, "aiff"},
};

struct LostFd {
    int fd = -1;
    explicit LostFd(int f) : fd(f) {}
    LostFd(const LostFd&) = delete;
    LostFd& operator=(const LostFd&) = delete;
    ~LostFd()
    {
        if (fd >= 0)
            ::close(fd);
    }
};

struct LostKind {
    const char* ending = nullptr;
    Format format = Format::None;
};

size_t read_at(int fd, uint64_t off, void* to, size_t n)
{
    size_t have = 0;
    while (have < n) {
        ssize_t got = ::pread(fd, (char*)to + have, n - have, (off_t)(off + have));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        have += (size_t)got;
    }
    return have;
}

LostKind lost_song(int fd, uint64_t size)
{
    char h[kLostHead];
    uint64_t start = 0;
    size_t n = read_at(fd, 0, h, sizeof h);
    for (int k = 0; k < kId3Tags && n >= 10 && memcmp(h, "ID3", 3) == 0; k++) {
        const uint8_t* b = (const uint8_t*)h;
        if ((b[6] | b[7] | b[8] | b[9]) & 0x80)
            return {};
        start += 10 + (uint64_t)(b[6] << 21 | b[7] << 14 | b[8] << 7 | b[9]) + (b[5] & 0x10 ? 10 : 0);
        if (start >= size)
            return {};
        n = read_at(fd, start, h, sizeof h);
    }
    std::string_view head(h, n);
    for (const Magic& m : kMagic) {
        if (head.size() < m.off + m.text.size() || head.substr(m.off, m.text.size()) != m.text)
            continue;
        Tags t;
        if (!read_tags(fd, size, m.format, t) || t.codec == Codec::None || !t.rate)
            return {};
        if (t.codec == Codec::Opus)
            return {"opus", m.format};
        return {m.format == Format::Mp4 && head.substr(8, 4) == "M4B " ? "m4b" : m.ending, m.format};
    }
    bool sync = n >= 2 && (uint8_t)h[0] == 0xFF && ((uint8_t)h[1] & 0xE0) == 0xE0;
    if ((start || sync) && mpeg_sound(fd, size, start, size, true))
        return {"mp3", Format::Mp3};
    return {};
}

bool lost_lyric(int fd, uint64_t size)
{
    char h[4];
    size_t n = read_at(fd, 0, h, sizeof h), bom = n >= 3 && memcmp(h, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    if (size > kLostLyric || n <= bom || h[bom] != '[')
        return false;
    std::string text((size_t)size, 0);
    if (read_at(fd, 0, text.data(), text.size()) != text.size() || !utf8_valid(text.data(), text.size()) ||
        text.find('\0') != text.npos)
        return false;
    int timed = 0;
    for (size_t at = bom; at < text.size();) {
        size_t end = std::min(text.find('\n', at), text.size());
        std::string_view s = trim_view(std::string_view(text).substr(at, end - at));
        at = end + 1;
        if (s.empty())
            continue;
        if (s[0] != '[')
            return false;
        size_t i = 1;
        auto digits = [&] {
            size_t from = i;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9')
                i++;
            return i - from;
        };
        if (!digits())
            continue;
        bool ok = i < s.size() && s[i++] == ':' && digits() == 2;
        if (ok && i < s.size() && s[i] == '.') {
            i++;
            size_t n = digits();
            ok = n >= 1 && n <= 3;
        }
        if (!ok || i >= s.size() || s[i] != ']')
            return false;
        timed++;
    }
    return timed >= 2;
}

LostKind lost_kind(int fd, uint64_t size)
{
    LostKind k = lost_song(fd, size);
    if (k.ending)
        return k;
    uint8_t h[12];
    size_t n = read_at(fd, 0, h, sizeof h);
    ArtKind a = art_kind_of(h, n);
    if (a != ArtKind::None)
        return {a == ArtKind::Png ? "png" : "jpg"};
    if (n == sizeof h && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WEBP", 4) == 0)
        return {"webp"};
    if (lost_lyric(fd, size))
        return {"lrc"};
    return {};
}

bool store_stem(std::string_view name)
{
    std::string_view stem = name.substr(0, name.rfind('.'));
    return stem.size() == kStoreStem && stem.find_first_not_of("0123456789abcdef") == stem.npos;
}

std::string lost_name(const std::string& name, const LostKind& k, bool top)
{
    size_t dot = top ? name.npos : name.rfind('.');
    if (dot != name.npos) {
        const char* e = name.c_str() + dot + 1;
        if (k.format != Format::None ? format_of(name.c_str()) == k.format
                                     : strcasecmp(e, k.ending) == 0 ||
                                           (strcmp(k.ending, "jpg") == 0 && strcasecmp(e, "jpeg") == 0))
            return name;
    }
    return name + "." + k.ending;
}

std::string lost_nth(const std::string& name, int k, bool dir = false)
{
    if (k < 2)
        return name;
    size_t dot = dir ? name.npos : name.rfind('.');
    return name.substr(0, dot) + "-" + std::to_string(k) + (dot == name.npos ? "" : name.substr(dot));
}

struct LostWalk {
    const std::function<bool()>& stop;
    int area;
    dev_t dev;
    Recovered got;
    int err = 0;

    int dir_in(int at, const std::string& name, bool make)
    {
        for (int k = 1; k < kLostNames; k++) {
            std::string as = lost_nth(name, k, true);
            if (make && ::mkdirat(at, as.c_str(), 02775) != 0 && errno != EEXIST)
                break;
            int fd = ::openat(at, as.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0 && (errno == ENOTDIR || errno == ELOOP))
                continue;
            if (fd < 0)
                break;
            struct stat st;
            bool ok = fstat(fd, &st) == 0;
            bool own = ok && st.st_uid == 0 && st.st_gid == (gid_t)board::kMtpId;
            if (ok && !own)
                ok = ::fchown(fd, 0, (gid_t)board::kMtpId) == 0;
            if (ok && (!own || (st.st_mode & 07777) != 02775))
                ok = ::fchmod(fd, 02775) == 0;
            if (ok)
                return fd;
            err = errno;
            ::close(fd);
            return -1;
        }
        if (make || errno != ENOENT)
            err = errno;
        return -1;
    }

    int dir_of_path(const std::vector<std::string>& path, bool make)
    {
        int fd = dir_in(area, kRecoveredDir, make);
        for (size_t i = 0; fd >= 0 && i < path.size(); i++) {
            LostFd up(fd);
            fd = dir_in(up.fd, path[i], make);
        }
        return fd;
    }

    bool drop(int from, const std::string& name)
    {
        if (::unlinkat(from, name.c_str(), 0) == 0)
            return true;
        err = errno;
        return false;
    }

    bool move(int from, const std::string& name, int fd, const struct stat& st, const std::string& to,
              const std::vector<std::string>& path)
    {
        LostFd d(dir_of_path(path, st.st_nlink < 2));
        if (d.fd < 0)
            return false;
        for (int k = 1; st.st_nlink > 1; k++) {
            struct stat o;
            if (k >= kLostNames || ::fstatat(d.fd, lost_nth(to, k).c_str(), &o, AT_SYMLINK_NOFOLLOW) != 0)
                return false;
            if (o.st_dev == st.st_dev && o.st_ino == st.st_ino)
                return drop(from, name);
        }
        if (::fchown(fd, 0, (gid_t)board::kMtpId) != 0 || ::fchmod(fd, 0664) != 0) {
            err = errno;
            return false;
        }
        for (int k = 1; k < kLostNames; k++) {
            if (::linkat(from, name.c_str(), d.fd, lost_nth(to, k).c_str(), 0) == 0)
                return drop(from, name);
            if (errno != EEXIST)
                break;
        }
        err = errno;
        return false;
    }

    void walk(int dir, std::vector<std::string>& path)
    {
        int own = ::dup(dir);
        DIR* d = own >= 0 ? fdopendir(own) : nullptr;
        if (!d) {
            err = errno;
            if (own >= 0)
                ::close(own);
            return;
        }
        std::vector<std::string> names;
        while (dirent* e = readdir(d))
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
                names.push_back(e->d_name);
        closedir(d);
        std::sort(names.begin(), names.end());
        bool top = path.empty();
        for (const std::string& n : names) {
            if (stop()) {
                got.done = false;
                return;
            }
            struct stat st;
            LostFd f(n[0] == '.' ? -1 : ::openat(dir, n.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
            if (f.fd < 0 || fstat(f.fd, &st) != 0 || st.st_dev != dev) {
                got.left++;
                continue;
            }
            bool lost = top && n[0] == '#' && n.size() > 1 && n.find_first_not_of("0123456789", 1) == n.npos;
            std::string as = lost ? n.substr(1) : n;
            if (S_ISDIR(st.st_mode) && (int)path.size() < kLostDepth) {
                path.push_back(as);
                walk(f.fd, path);
                path.pop_back();
                if (!got.done)
                    return;
                ::unlinkat(dir, n.c_str(), AT_REMOVEDIR);
                continue;
            }
            LostKind k;
            if (S_ISREG(st.st_mode) && st.st_nlink <= 2 && !store_stem(n))
                k = lost_kind(f.fd, (uint64_t)st.st_size);
            if (!k.ending || !move(dir, n, f.fd, st, lost_name(as, k, lost), path))
                got.left++;
            else
                (k.format != Format::None ? got.songs : got.others)++;
        }
    }
};

}

Recovered recover_lost(const std::string& lost, const std::string& area, const std::function<bool()>& stop)
{
    LostFd from(::open(lost.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    LostFd to(::open(area.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat a, b;
    if (from.fd < 0 || to.fd < 0 || fstat(from.fd, &a) != 0 || fstat(to.fd, &b) != 0 || a.st_dev != b.st_dev)
        return {};
    LostWalk w{stop, to.fd, a.st_dev, {}, 0};
    std::vector<std::string> path;
    w.walk(from.fd, path);
    const Recovered& r = w.got;
    if (r.songs || r.others || w.err)
        log_event("funeos: storage repair: %d songs and %d pictures and lyrics moved to %s, %d files left in %s%s%s\n",
                  r.songs, r.others, kRecoveredDir, r.left, lost.c_str(), w.err ? ", " : "",
                  w.err ? strerror(w.err) : "");
    return r;
}

uint64_t area_floor(const std::string& data_dir)
{
    struct statvfs v;
    uint32_t mib = statvfs(data_dir.c_str(), &v) == 0 ? (uint32_t)((uint64_t)v.f_blocks * v.f_frsize >> 20) : 0;
    return stage_reserve(data_dir, board::kPlayerPkg) + image_room() + cover_store_cap(mib) + lrc_store_cap(mib) +
           kAreaThumbRoom + kAreaIndexRoom;
}

}
