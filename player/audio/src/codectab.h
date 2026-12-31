#pragma once
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>
#include "../../board/kinds.h"
#include "../../lib/md5.h"

namespace fa {

inline size_t read_to_end(const char* path, std::vector<char>& buf)
{
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    size_t n = 0;
    ssize_t r;
    char rest[256];
    while ((r = n < buf.size() ? read(fd, buf.data() + n, buf.size() - n) : read(fd, rest, sizeof rest)) > 0)
        n += size_t(r);
    ::close(fd);
    return n;
}

inline std::string head_text(const char* path)
{
    std::vector<char> buf(512);
    size_t n = std::min(read_to_end(path, buf), buf.size());
    return std::string(buf.data(), n);
}

inline std::string first_line(const char* path)
{
    std::string s = head_text(path);
    size_t end = s.find('\n');
    return end == std::string::npos ? std::string() : s.substr(0, end);
}

constexpr int kLevelRows = 121, kLevelEffects = 2, kLevelSetFirst = 1, kLevelSetLast = 4;
constexpr size_t kTableTail = 8;
constexpr uint8_t kCodeMute = 0x33;
constexpr int kRoomPipe = 1 << 24;
constexpr int kLevelRev = 1;
constexpr int kStartLate = 30;
constexpr int kInLow = -12, kInTop = -4, kHpLow = 2, kHpKnee = 25, kHpTop = 57, kPlayUnder = 79;

struct LevelCodes {
    uint8_t sdin1 = kCodeMute, play = kCodeMute, hpout = 4;
};

constexpr size_t level_bytes(const fd::board::LevelLayout& l)
{
    return size_t(kLevelEffects) * size_t(l.sets) * size_t(kLevelRows) * size_t(l.cols) + kTableTail;
}

constexpr LevelCodes level_codes(int row)
{
    if (row <= 0)
        return {};
    int want = 2 * (row - kLevelRows + 1) + kInTop + kHpTop, in = std::max(kInLow, want - kHpTop);
    int rest = want - kInLow;
    int hp = rest < kHpKnee ? std::clamp((rest + kPlayUnder) / 2, kHpLow, kHpKnee) : std::min(rest, kHpTop);
    return {uint8_t(in), uint8_t(want - in - hp), uint8_t(hp * 4)};
}

constexpr int half_db(uint8_t code) { return code < kCodeMute ? code : code - 256; }

constexpr bool codes_mute(const LevelCodes& c) { return c.sdin1 == kCodeMute || c.play == kCodeMute || !c.hpout; }

constexpr int level_db8(const LevelCodes& c)
{
    return 4 * (half_db(c.sdin1) + half_db(c.play) - kInTop - kHpTop) + c.hpout;
}

inline size_t level_at(const fd::board::LevelLayout& l, int effect, int set, int row)
{
    return size_t(((effect * l.sets + set) * kLevelRows + row) * l.cols);
}

inline LevelCodes codes_of(const std::vector<char>& b, const fd::board::LevelLayout& l, size_t at)
{
    return {uint8_t(b[at + size_t(l.sdin1)]), uint8_t(b[at + size_t(l.play)]), uint8_t(b[at + size_t(l.hpout)])};
}

inline void table_tail(const std::vector<char>& b, char (&tail)[kTableTail])
{
    uint32_t sum = 0, x = 0;
    for (size_t i = 0; i + kTableTail < b.size(); i++) {
        sum += uint8_t(b[i]);
        x ^= uint32_t(uint8_t(b[i])) << i % 4 * 8;
    }
    for (int i = 0; i < 4; i++) {
        tail[i] = char(sum >> i * 8);
        tail[i + 4] = char(x >> i * 8);
    }
}

inline bool tail_fits(const std::vector<char>& b)
{
    char tail[kTableTail];
    table_tail(b, tail);
    return b.size() > kTableTail && memcmp(tail, b.data() + b.size() - kTableTail, kTableTail) == 0 &&
           std::any_of(b.begin(), b.end(), [](char c) { return c != 0; });
}

constexpr bool same_codes(const LevelCodes& a, const LevelCodes& b)
{
    return a.sdin1 == b.sdin1 && a.play == b.play && a.hpout == b.hpout;
}

constexpr bool ladder_holds()
{
    LevelCodes was = level_codes(1);
    for (int q = 1; q < kLevelRows; q++) {
        LevelCodes c = level_codes(q);
        if (codes_mute(c) || c.hpout < 4 * kHpLow || level_db8(c) != 8 * (q - kLevelRows + 1) ||
            half_db(c.sdin1) < half_db(was.sdin1) || half_db(c.play) < half_db(was.play) || c.hpout < was.hpout)
            return false;
        was = c;
    }
    return codes_mute(level_codes(0));
}

static_assert(ladder_holds(), "our rows are 1 dB apart, none mute from row 1 up, no stage falls");

constexpr int rung_under(const LevelCodes& file, int row)
{
    int q = codes_mute(file) ? 0 : row;
    while (q > 0 && level_db8(level_codes(q)) > level_db8(file))
        q--;
    return q;
}

struct LevelCut {
    int rows = 0, most = 0;
};

inline bool levels_fit(const std::vector<char>& b, const std::vector<char>& file, const fd::board::LevelLayout& l)
{
    if (b.size() != level_bytes(l) || file.size() != b.size() || !tail_fits(b))
        return false;
    for (int e = 0; e < kLevelEffects; e++)
        for (int s = kLevelSetFirst; s <= kLevelSetLast; s++)
            for (int r = 0, last = 0; r < kLevelRows; r++) {
                size_t at = level_at(l, e, s, r);
                LevelCodes c = codes_of(b, l, at), f = codes_of(file, l, at);
                int q = last;
                while (q <= r && !same_codes(c, level_codes(q)))
                    q++;
                if (q > r || (q && (codes_mute(f) || level_db8(c) > level_db8(f))))
                    return false;
                last = q;
            }
    return true;
}

inline bool level_table(const std::vector<char>& file, const fd::board::LevelLayout& l, std::vector<char>& out,
                        LevelCut& cut)
{
    if (file.size() != level_bytes(l) || !tail_fits(file))
        return false;
    out = file;
    int low[kLevelRows];
    for (int r = 0; r < kLevelRows; r++)
        low[r] = r;
    for (int e = 0; e < kLevelEffects; e++)
        for (int s = kLevelSetFirst; s <= kLevelSetLast; s++) {
            const bool heard = !codes_mute(codes_of(file, l, level_at(l, e, s, kLevelRows - 1)));
            for (int r = kLevelRows - 1, q = r; r >= 0; r--) {
                size_t at = level_at(l, e, s, r);
                q = std::min(q, rung_under(codes_of(file, l, at), r));
                if (heard)
                    low[r] = std::min(low[r], q);
                LevelCodes c = level_codes(q);
                out[at + size_t(l.sdin1)] = char(c.sdin1);
                out[at + size_t(l.play)] = char(c.play);
                out[at + size_t(l.hpout)] = char(c.hpout);
            }
        }
    cut = {};
    for (int r = 0; r < kLevelRows; r++) {
        cut.rows += low[r] < r;
        cut.most = std::max(cut.most, r - low[r]);
    }
    char tail[kTableTail];
    table_tail(out, tail);
    std::copy(tail, tail + kTableTail, out.end() - kTableTail);
    return levels_fit(out, file, l);
}

inline std::string table_line(const std::vector<char>& b, const char* port)
{
    fd::Md5 sum;
    sum.update(b.data(), b.size());
    return sum.hex() + " " + port;
}

inline std::string level_mark(const std::string& mark) { return mark + ".tmp"; }

inline std::string level_word(const std::string& line) { return "funeos " + std::to_string(kLevelRev) + " " + line; }

struct PlayerStart {
    int pid = 0, at = -1;
};

inline PlayerStart own_start(const std::string& root)
{
    PlayerStart own;
    own.pid = getpid();
    std::string s = head_text((root + "/proc/self/stat").c_str());
    size_t end = s.rfind(')');
    unsigned long long ticks = 0;
    long hz = sysconf(_SC_CLK_TCK);
    const char* skip = " %*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu";
    if (end != std::string::npos && hz > 0 && sscanf(s.c_str() + end + 1, skip, &ticks) == 1)
        own.at = int(ticks / (unsigned long long)hz);
    return own;
}

inline bool same_start(const PlayerStart& a, const PlayerStart& b)
{
    return a.pid > 0 && a.pid == b.pid && a.at >= 0 && b.at >= 0 && std::abs(a.at - b.at) <= kStartLate;
}

inline std::string level_note(const std::string& line, const std::string& root)
{
    PlayerStart own = own_start(root);
    return level_word(line) + "\n" + std::to_string(own.pid) + " " + std::to_string(own.at) + "\n";
}

inline bool level_mark_stands(const std::string& mark)
{
    return first_line(level_mark(mark).c_str()) == level_word(first_line(mark.c_str()));
}

inline bool text_put(const std::string& path, const std::string& line)
{
    std::string tmp = path + ".new";
    int f = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (f < 0)
        return false;
    bool w = write(f, line.data(), line.size()) == ssize_t(line.size());
    ::close(f);
    if (w && rename(tmp.c_str(), path.c_str()) == 0)
        return true;
    unlink(tmp.c_str());
    return false;
}

inline PlayerStart start_before(const std::string& root, const PlayerStart& own)
{
    PlayerStart last;
    std::string rec = root + "/tmp/funeos/funeos-boot", old = root + "/tmp/funeos-boot";
    if (access(rec.c_str(), F_OK) != 0)
        rec = old;
    else if (access(old.c_str(), F_OK) == 0)
        return last;
    FILE* f = fopen(rec.c_str(), "re");
    if (!f)
        return last;
    char* line = nullptr;
    size_t room = 0;
    while (getline(&line, &room, f) > 0) {
        PlayerStart s;
        bool whole = strchr(line, '\n');
        if (!whole || sscanf(line, "%9d.%*9d funeos exec %d", &s.at, &s.pid) != 2) {
            if (whole && !strstr(line, "funeos exec"))
                continue;
            s = PlayerStart();
        }
        if (!same_start(own, s))
            last = s;
    }
    ::free(line);
    fclose(f);
    return last;
}

inline void level_mark_carry(const std::string& mark, const std::string& root)
{
    if (!level_mark_stands(mark))
        return;
    std::string second = level_mark(mark), text = head_text(second.c_str());
    PlayerStart left;
    if (sscanf(text.c_str() + text.find('\n') + 1, "%d %d", &left.pid, &left.at) != 2)
        left.at = -1;
    PlayerStart last = start_before(root, own_start(root));
    if (same_start(left, last)) {
        text_put(second, level_note(first_line(mark.c_str()), root));
        return;
    }
    fprintf(stderr, "funeos: codec table left by player %d at %d s, the last one was %d at %d s, it loads again\n",
            left.pid, left.at, last.pid, last.at);
    unlink(second.c_str());
}

inline int table_put(const char* port, const std::vector<char>& b)
{
    int out = ::open(port, O_WRONLY | O_CLOEXEC);
    if (out < 0)
        return errno;
    ssize_t n = write(out, b.data(), b.size());
    int e = n < 0 ? errno : n == ssize_t(b.size()) ? 0 : EIO;
    ::close(out);
    return e;
}

class TableRoom {
public:
    bool take()
    {
        for (int(&p)[2] : pipes_) {
            if (p[0] >= 0)
                continue;
            if (pipe2(p, O_CLOEXEC) != 0) {
                p[0] = p[1] = -1;
                return false;
            }
            if (fcntl(p[1], F_SETPIPE_SZ, kRoomPipe) < 0) {
                drop(p);
                return false;
            }
        }
        return true;
    }
    void release()
    {
        for (int(&p)[2] : pipes_)
            drop(p);
    }
    static bool clear(const std::string& root)
    {
        std::vector<char> buf(1 << 16);
        size_t n = std::min(read_to_end((root + "/proc/modules").c_str(), buf), buf.size());
        if (("\n" + std::string(buf.data(), n)).find("\nfuneos_swi ") == std::string::npos)
            return false;
        ::sync();
        bool a = put(root + "/proc/sys/vm/drop_caches", '3'), b = put(root + "/proc/sys/vm/compact_memory", '1');
        return a && b;
    }

private:
    static void drop(int (&p)[2])
    {
        for (int& fd : p) {
            if (fd >= 0)
                ::close(fd);
            fd = -1;
        }
    }
    static bool put(const std::string& path, char c)
    {
        int f = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
        bool ok = f >= 0 && write(f, &c, 1) == 1;
        if (f >= 0)
            ::close(f);
        return ok;
    }

    int pipes_[2][2] = {{-1, -1}, {-1, -1}};
};

enum class TableLoad { Failed, Unfit, Refused, Written, Unmarked, Kept };
enum class TableAs { File, Levels, Back };

inline TableLoad load_codec_table(const char* src, const char* port, size_t bytes, bool pinned, const std::string& mark,
                                  TableAs as, const fd::board::LevelLayout& lay, TableRoom& room,
                                  const std::string& root)
{
    std::vector<char> buf(bytes + 1);
    if (read_to_end(src, buf) != bytes)
        return TableLoad::Failed;
    buf.resize(bytes);
    bool levels = as == TableAs::Levels, back = as == TableAs::Back;
    LevelCut cut;
    if (levels) {
        std::vector<char> own;
        if (!level_table(buf, lay, own, cut))
            return TableLoad::Unfit;
        buf.swap(own);
    }
    std::string line = table_line(buf, port), second = level_mark(mark), stood, named;
    bool kept = !back && first_line(mark.c_str()) == line && (!levels || level_mark_stands(mark));
    if (kept && (!levels || pinned))
        return TableLoad::Kept;
    if (!pinned) {
        std::vector<char> cur(bytes + 1);
        if (read_to_end(port, cur) != bytes - kTableTail)
            return TableLoad::Failed;
        if (kept && std::equal(buf.begin(), buf.end() - kTableTail, cur.begin()))
            return TableLoad::Kept;
    }
    if (levels || back) {
        stood = head_text(second.c_str());
        named = head_text(mark.c_str());
        if (unlink(second.c_str()) != 0 && errno != ENOENT)
            return TableLoad::Failed;
        if (unlink(mark.c_str()) != 0 && errno != ENOENT) {
            if (!stood.empty())
                text_put(second, stood);
            return TableLoad::Failed;
        }
    }
    room.release();
    int e = table_put(port, buf);
    if (e == ENOMEM && TableRoom::clear(root))
        e = table_put(port, buf);
    if (e) {
        fprintf(stderr, "funeos: codec table not taken by %s: %s\n", port, strerror(e));
        if (!named.empty() && text_put(mark, named) && !stood.empty())
            text_put(second, stood);
        return TableLoad::Refused;
    }
    if (cut.rows)
        fprintf(stderr, "funeos: codec table %s is softer than ours in %d rows, those rows up to %d dB lower\n", src,
                cut.rows, cut.most);
    bool marked = text_put(mark, line + "\n") && (!levels || text_put(second, level_note(line, root)));
    return marked ? TableLoad::Written : TableLoad::Unmarked;
}

}
