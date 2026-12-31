#include "update.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/clock.h"
#include "../core/ifaces.h"
#include "../core/logevent.h"
#include "../lib/cards.h"
#include "../lib/hex.h"
#include "../lib/inflate.h"
#include "../lib/instwords.h"
#include "../lib/md5.h"
#include "../lib/rkboot.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105update.h"
#include "a105upt.h"
#include "battery.h"
#include "fwid.h"
#include "imgchanges.h"
#include "initupt.h"
#include "isoread.h"
#include "logstream.h"
#include "nwinstallers.h"

namespace fd {

namespace {

using namespace iso;

UptCheck check_ap80(int fd, const std::atomic<bool>* cancel)
{
    uint8_t pvd[kSector];
    if (!read_at(fd, 16ull * kSector, pvd, kSector) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5) != 0)
        return UptCheck::Bad;
    Dir files;
    if (!read_dir(fd, {le32(pvd + 156 + 2), le32(pvd + 156 + 10), true}, false, files))
        return UptCheck::Bad;
    std::string text, version;
    if (!read_text(fd, files, "UPDATE.TXT", text) || !read_text(fd, files, "VERSION.TXT", version))
        return UptCheck::Bad;
    bool ours = false;
    for (const std::string& l : lines(version))
        ours = ours || l == board::kUpdateProduct;
    if (!ours)
        return UptCheck::Bad;
    struct Block {
        std::string path, md5;
    };
    std::vector<Block> blocks;
    bool open = false;
    for (const std::string& l : lines(text)) {
        if (l.empty())
            continue;
        if (l.size() > 2 && l.compare(l.size() - 2, 2, "={") == 0) {
            if (open)
                return UptCheck::Bad;
            open = true;
            blocks.push_back({});
        } else if (l == "}") {
            if (!open)
                return UptCheck::Bad;
            open = false;
        } else if (!open) {
            return UptCheck::Bad;
        } else if (l.compare(0, 10, "file_path=") == 0) {
            blocks.back().path = l.substr(10);
        } else if (l.compare(0, 4, "md5=") == 0) {
            blocks.back().md5 = l.substr(4);
        }
    }
    if (open || blocks.empty())
        return UptCheck::Bad;
    for (const Block& b : blocks) {
        std::string name = base_of(b.path);
        for (char& c : name)
            if (c >= 'a' && c <= 'z')
                c = (char)(c - 'a' + 'A');
        auto f = files.find(name);
        std::string got;
        if (b.md5.size() != 32 || f == files.end())
            return UptCheck::Bad;
        if (!extent_md5(fd, f->second, got, cancel))
            return cancel && cancel->load() ? UptCheck::Cancelled : UptCheck::Bad;
        if (got != b.md5)
            return UptCheck::Bad;
    }
    return UptCheck::Ok;
}

UptCheck check_fd(int fd, const std::atomic<bool>* cancel)
{
    switch (board::kUpdateKind) {
    case board::UpdateKind::Ap80Iso:
        return check_ap80(fd, cancel);
    case board::UpdateKind::V1Ota:
        return check_v1(fd, cancel);
    case board::UpdateKind::A105Ab:
    case board::UpdateKind::NwRec:
    case board::UpdateKind::InitUpt:
    case board::UpdateKind::RkRec:
    case board::UpdateKind::None:
        return UptCheck::Bad;
    }
    return UptCheck::Bad;
}

UptCheck ota_fits(int fd, std::string& other)
{
    std::vector<UptImage> imgs;
    UptCheck r = v1_images(fd, imgs);
    for (size_t i = 0; r == UptCheck::Ok && i < imgs.size(); i++) {
        std::string d = std::string("/sys/class/mtd/") + (imgs[i].kernel ? "mtd1" : "mtd2");
        std::string v[3] = {trim(read_small(d + "/size")), trim(read_small(d + "/erasesize")),
                            trim(read_small(d + "/bad_blocks"))};
        for (const std::string& s : v)
            if (s.empty() || s.size() > 10 || s.find_first_not_of("0123456789") != std::string::npos) {
                fprintf(stderr, "funeos: %s size %s, block %s, bad blocks %s\n", d.c_str(), v[0].c_str(), v[1].c_str(),
                        v[2].c_str());
                other = "storage not read";
                return UptCheck::Bad;
            }
        int64_t good = std::stoll(v[0]) - std::stoll(v[1]) * std::stoll(v[2]);
        if ((int64_t)imgs[i].size > good) {
            fprintf(stderr, "funeos: %s holds %lld bytes with %s bad blocks, the image has %u\n", d.c_str(),
                    (long long)good, v[2].c_str(), imgs[i].size);
            other = "too large for this player";
            return UptCheck::Bad;
        }
    }
    return r;
}

UptCheck upt_sign(int fd, const std::string& path, uint64_t size, uint32_t floor, const std::atomic<bool>* cancel,
                  UptInfo& info)
{
    info.sign = UptSign::Unsigned;
    info.version.clear();
    sig::FwStatement s;
    uint64_t body = size;
    sig::FwForm form;
    sig::FwCheck c = sig::fw_read(fd, size, (path + ".sig").c_str(), board::kName, s, body, form);
    struct stat sst;
    if (form == sig::FwForm::None || form == sig::FwForm::Damaged) {
        info.why = form == sig::FwForm::Damaged                ? "trailer damaged"
                   : lstat((path + ".sig").c_str(), &sst) == 0 ? "statement unreadable"
                                                               : "no statement";
        return UptCheck::Ok;
    }
    if (c != sig::FwCheck::Ok) {
        info.why = c == sig::FwCheck::Layout ? "statement unreadable" : std::string("statement ") + sig::fw_reason(c);
        return UptCheck::Ok;
    }
    sig::Sha256 h;
    std::vector<uint8_t> buf(64u << 10);
    for (uint64_t at = 0; at < body;) {
        if (cancel && cancel->load())
            return UptCheck::Cancelled;
        ssize_t r = pread(fd, buf.data(), (size_t)std::min<uint64_t>(buf.size(), body - at), (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return UptCheck::Bad;
        h.add(buf.data(), (size_t)r);
        at += (uint64_t)r;
    }
    uint8_t sum[sig::kShaLen];
    h.end(sum);
    if (memcmp(s.sha, sum, sig::kShaLen) != 0) {
        info.why = "statement for other bytes";
        return UptCheck::Ok;
    }
    info.why.clear();
    info.version = s.version;
    info.seq = s.seq;
    if (sig::check_seq(s, floor) != sig::FwCheck::Ok)
        info.sign = UptSign::Older;
    else if (sig::test_key(sig::Purpose::Firmware, s.id))
        info.sign = UptSign::TestSigned;
    else
        info.sign = UptSign::Signed;
    return UptCheck::Ok;
}

static_assert(kPlslotIface == 4);

constexpr char kPlslot[] = "/usr/bin/funeos-plslot";
constexpr int64_t kPlCheckMs = 120000;

int pl_rank(const FwImage& m, std::vector<uint32_t>& v)
{
    std::string n = m.name.substr(m.name.rfind('/') + 1);
    for (char& c : n)
        c = (char)tolower((unsigned char)c);
    if (m.name.find('/') == std::string::npos && n == board::kPlayerFile)
        return 0;
    size_t d = n.rfind('-'), end = n.size() - 5;
    if (d == std::string::npos || d + 2 > end || n[d + 1] != 'v')
        return 1;
    for (size_t a = d + 2; a <= end; a++) {
        size_t b = std::min(n.find('.', a), end);
        if (b == a || b - a > 9 || n.find_first_not_of("0123456789", a) < b || v.size() == 4) {
            v.clear();
            return 1;
        }
        v.push_back((uint32_t)strtoul(n.substr(a, b - a).c_str(), nullptr, 10));
        a = b;
    }
    if (v.size() != 3 && v.size() != 4)
        v.clear();
    return v.empty() ? 1 : 2;
}

std::vector<FwImage> pl_list(const FwWalk& w, const std::atomic<bool>* cancel, FwList& L)
{
    struct Key {
        int rank;
        std::vector<uint32_t> v;
        size_t i;
    };
    std::vector<Key> keys;
    for (size_t i = 0; i < w.packages.size(); i++) {
        Key k{0, {}, i};
        k.rank = pl_rank(w.packages[i], k.v);
        keys.push_back(std::move(k));
    }
    std::sort(keys.begin(), keys.end(), [&](const Key& a, const Key& b) {
        if (a.rank != b.rank)
            return a.rank < b.rank;
        return a.v != b.v ? a.v > b.v : w.packages[a.i].path < w.packages[b.i].path;
    });
    std::vector<FwImage> pk, got;
    for (const Key& k : keys)
        pk.push_back(w.packages[k.i]);
    if (pk.size() > (size_t)kFwIdentify) {
        L.not_read += (int)pk.size() - kFwIdentify;
        L.pkg_cut = true;
        pk.resize(kFwIdentify);
    }
    if (pk.empty())
        return got;
    std::vector<std::string> argv = {kPlslot, "list"};
    for (const FwImage& m : pk)
        argv.push_back(m.path);
    std::string out;
    bool cut = false;
    int rc = spawn_for(argv, kFwBudgetMs, cancel, out, cut);
    std::vector<std::string> ls = lines(out);
    if (rc != 0)
        fprintf(stderr, "funeos: %s list exit %d%s, %zu of %zu read\n", kPlslot, rc, cut ? " at its bound" : "",
                ls.size(), pk.size());
    for (size_t i = 0; i < pk.size(); i++) {
        if (i >= ls.size()) {
            L.not_read++;
            L.timed = L.timed || cut;
            continue;
        }
        FwImage m = pk[i];
        if (!fw_pl_read(ls[i], m))
            m.word.clear();
        got.push_back(m);
    }
    return got;
}

UptCheck pl_check(const std::string& path, FwImage& m, const std::atomic<bool>* cancel, const char* mode = nullptr)
{
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (int64_t)st.st_size != m.size ||
        (int64_t)st.st_mtime != m.mtime) {
        m.word = "changed";
        return UptCheck::Bad;
    }
    std::string out;
    bool cut = false;
    std::vector<std::string> argv = {kPlslot, "check"};
    if (mode)
        argv.push_back(mode);
    argv.push_back(path);
    int rc = spawn_for(argv, kPlCheckMs, cancel, out, cut);
    if (cancel && cancel->load())
        return UptCheck::Cancelled;
    std::vector<std::string> ls = lines(out);
    FwImage c;
    bool read = !ls.empty() && fw_pl_read(ls[0], c);
    m.word = cut ? "bound" : read ? c.word : "";
    if (rc == 0 && m.word == "ok" && (c.version != m.version || c.seq != m.seq))
        m.word = "changed";
    if (rc == 0 && m.word == "ok") {
        m.changes = out.substr(out.find('\n') + 1);
        return UptCheck::Ok;
    }
    fprintf(stderr, "funeos: %s check exit %d%s, %s\n", kPlslot, rc, cut ? " at its bound" : "",
            ls.empty() ? "no line" : ls[0].c_str());
    return UptCheck::Bad;
}

constexpr char kDatafw[] = "/usr/libexec/funeos-datafw";
constexpr char kCardfw[] = "/usr/libexec/funeos-cardfw";
constexpr int64_t kPlFitMs = 5000, kPlBatteryMs = 10000, kLogsMs = 240000, kLogsTermMs = 5000;

bool pl_statement(const std::string& path, FwImage& m, sig::PlStatement& st, std::string& sha)
{
    m.path = path;
    m.package = true;
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat fs;
    if (fd < 0 || fstat(fd, &fs) != 0 || !S_ISREG(fs.st_mode)) {
        if (fd >= 0)
            close(fd);
        m.word = "file";
        return false;
    }
    m.size = (int64_t)fs.st_size;
    m.mtime = (int64_t)fs.st_mtime;
    uint64_t elf = 0;
    sig::PlCheck c =
        sig::pl_read(fd, (uint64_t)fs.st_size, board::kName, board::kBackend == board::BackendKind::Gl, st, elf);
    close(fd);
    if (!st.body.empty()) {
        std::string raw = st.body + std::string((const char*)st.sig, sizeof st.sig);
        uint8_t h[sig::kShaLen];
        sig::sha256(raw.data(), raw.size(), h);
        sha = hex_str(h, sizeof h);
    }
    if (c != sig::PlCheck::Ok) {
        m.word = sig::pl_reason(c);
        return false;
    }
    m.version = st.version;
    m.seq = st.seq;
    m.pin_version = st.pin_version;
    m.title = "fune " + st.version;
    return true;
}

UptCheck pl_allow_check(const std::string& path, FwImage& m, const std::string& data, const std::string& build,
                        const std::atomic<bool>* cancel)
{
    m.allow.clear();
    UptCheck c = pl_check(path, m, cancel);
    if (c != UptCheck::Bad || m.word != "older" || !fw_hex32(build))
        return c;
    FwImage s;
    sig::PlStatement st;
    std::string sha, allow = data + "/player.allow";
    if (!pl_statement(path, s, st, sha))
        return c;
    std::string line = sig::allow_text({build, st.version, sha, st.seq}) + "\n";
    if (!write_atomic(allow, line.data(), line.size(), allow + ".tmp", 0600))
        return c;
    c = pl_check(path, m, cancel);
    if (c == UptCheck::Ok)
        m.allow = line;
    else
        pl_allow_drop(data, line);
    return c;
}

bool pl_store_name(const std::string& n) { return !sig::pl_store_version(n, board::kName).empty(); }

void pl_prune(const PlJob& j, PlDone& d, const std::atomic<bool>* cancel)
{
    FwRecord k;
    std::string b = board::kName, kbuild;
    if (!fw_hex32(j.build))
        return;
    if (fw_record(read_small(j.card + "/" + b + ".upt.k"), b, k))
        kbuild = k.build;
    DIR* dir = opendir((j.card + "/funeos-player").c_str());
    if (!dir)
        return;
    std::vector<std::string> names;
    while (dirent* e = readdir(dir))
        if (pl_store_name(std::string("funeos-player/") + e->d_name))
            names.push_back(std::string("funeos-player/") + e->d_name);
    closedir(dir);
    for (const std::string& n : names) {
        if (cancel && cancel->load())
            return;
        FwImage m;
        sig::PlStatement st;
        std::string sha;
        if (!pl_statement(j.card + "/" + n, m, st, sha))
            continue;
        std::string pin = hex_str(st.pin, sizeof st.pin);
        if (((pin == j.build && st.seq < j.seq) || (pin != j.build && pin != kbuild)) &&
            unlink((j.card + "/" + n).c_str()) == 0) {
            fprintf(stderr, "funeos: %s removed, pinned to %s at seq %u\n", n.c_str(), st.pin_version.c_str(),
                    st.seq);
            d.removed++;
        }
    }
}

}

int pl_fit(uint64_t size, uint64_t need, const std::atomic<bool>* cancel)
{
    std::string out;
    bool cut = false;
    return spawn_for({kPlslot, "fit", std::to_string(size), std::to_string(need)}, kPlFitMs, cancel, out, cut);
}

std::string pl_back_dir(const std::string& card, const std::string& data)
{
    return board::kPlayerKeepData ? data + "/player.back" : card + "/" + kCardDir + "/player";
}

namespace {

constexpr char kOwnWriterMagic[] = "FNWRIMG1";
constexpr char kSelf[] = "/proc/self/exe";

bool image_player(const std::string& root)
{
    struct stat own, img;
    return stat(kSelf, &own) == 0 && stat((root + "/usr/bin/funeos").c_str(), &img) == 0 && own.st_dev == img.st_dev &&
           own.st_ino == img.st_ino;
}

int own_writer_open(std::string& want, uint64_t& at, uint64_t& size)
{
    constexpr size_t magic = sizeof kOwnWriterMagic - 1, sum = magic + 8, foot = sum + sig::kShaLen;
    std::string mark = sig::trust_mark();
    std::vector<uint8_t> tail(foot + mark.size());
    struct stat st;
    int fd = ::open(kSelf, O_RDONLY | O_CLOEXEC);
    if (fd >= 0 && fstat(fd, &st) == 0 && (uint64_t)st.st_size > tail.size()) {
        uint64_t end = (uint64_t)st.st_size - tail.size();
        if (read_at(fd, end, tail.data(), tail.size()) && memcmp(tail.data(), kOwnWriterMagic, magic) == 0 &&
            memcmp(tail.data() + foot, mark.data(), mark.size()) == 0) {
            size = le32(tail.data() + magic) | (uint64_t)le32(tail.data() + magic + 4) << 32;
            if (size > 0 && size <= kWriterImageMax && size < end) {
                at = end - size;
                want = hex_str(tail.data() + sum, sig::kShaLen);
                return fd;
            }
        }
    }
    if (fd >= 0)
        ::close(fd);
    fprintf(stderr, "funeos: this player carries no writer, no image installs with it\n");
    return -1;
}

int writer_open(const std::string& root, std::string& want, uint64_t& at, uint64_t& size)
{
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
    if (!*board::kSignFile)
        return -1;
#endif
    if constexpr (board::kUpdateKind == board::UpdateKind::NwRec) {
        if (!image_player(root))
            return own_writer_open(want, at, size);
    }
    std::string sum = root + kWriterSum, img = root + kWriterImage;
    struct stat st;
    bool there = lstat(sum.c_str(), &st) == 0;
    if (!there && errno == ENOENT)
        return -1;
    std::vector<uint8_t> raw;
    bool owned = there && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 022);
    want = owned && read_file(sum, raw, 4096, O_NOFOLLOW | O_NONBLOCK) ? trim(std::string(raw.begin(), raw.end())) : "";
    if (want.size() != 2 * sig::kShaLen || want.find_first_not_of("0123456789abcdef") != std::string::npos) {
        fprintf(stderr, "funeos: %s holds no sha256 sum, no image installs on this player\n", sum.c_str());
        return -1;
    }
    int fd = ::open(img.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "funeos: %s not opened: %s, no image installs on this player\n", img.c_str(), strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) || st.st_size <= 0 ||
        (uint64_t)st.st_size > kWriterImageMax) {
        fprintf(stderr, "funeos: %s is no root file of 1 to %llu bytes, no image installs on this player\n",
                img.c_str(), (unsigned long long)kWriterImageMax);
        ::close(fd);
        return -1;
    }
    size = (uint64_t)st.st_size;
    return fd;
}

}

bool upd_writer(const std::string& root)
{
    if constexpr (board::kUpdateKind == board::UpdateKind::RkRec)
        return rk_writer_ok(root);
    uint64_t at = 0, size = 0;
    uint8_t sha[sig::kShaLen];
    int fd = upd_writer_same(root, at, size, sha);
    if (fd < 0)
        return false;
    ::close(fd);
    return true;
}

int upd_writer_same(const std::string& root, uint64_t& at, uint64_t& size, uint8_t* sha, std::string* fw)
{
    at = 0;
    if constexpr (board::kUpdateKind == board::UpdateKind::RkRec)
        return rk_writer(root, size, sha, fw);
    std::string want;
    int fd = writer_open(root, want, at, size);
    if (fd < 0)
        return -1;
    sig::Sha256 h;
    std::vector<uint8_t> buf(64u << 10);
    uint64_t got = 0;
    while (got < size) {
        ssize_t r = pread(fd, buf.data(), (size_t)std::min<uint64_t>(buf.size(), size - got), (off_t)(at + got));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        h.add(buf.data(), (size_t)r);
        got += (uint64_t)r;
    }
    h.end(sha);
    struct stat st;
    bool kept = at || (fstat(fd, &st) == 0 && (uint64_t)st.st_size == size);
    if (got == size && kept && hex_str(sha, sig::kShaLen) == want)
        return fd;
    ::close(fd);
    fprintf(stderr, "funeos: %s %s, no image install\n",
            at ? "the writer this player carries" : (root + kWriterImage).c_str(),
            got != size ? "unreadable" : kept ? "differs from its sum" : "changed size while read");
    return -1;
}

namespace {

bool pl_room(const sig::PlStatement& st, uint64_t need, FwImage& m, const std::atomic<bool>* cancel)
{
    std::string out;
    bool cut = false;
    if (int rc = pl_fit(st.size + st.helper_size, need, cancel); rc != 0) {
        m.word = rc == 12 ? "space" : "fit";
        return false;
    }
    if (spawn_for({kDatafw, "battery"}, kPlBatteryMs, cancel, out, cut) != 0) {
        m.word = "battery";
        return false;
    }
    return true;
}

UptCheck pl_back_check(const std::string& path, const std::string& data, uint64_t need, FwImage& m,
                       const std::atomic<bool>* cancel)
{
    FwImage k;
    sig::PlStatement st;
    sig::PrevLine p;
    std::string sha;
    if (!sig::prev_parse(read_mark(data + "/player.prev"), p) || !pl_statement(path, k, st, sha) || sha != p.sha) {
        m.word = "changed";
        return UptCheck::Bad;
    }
    UptCheck c = pl_check(path, m, cancel, "--back");
    return c == UptCheck::Ok && !pl_room(st, need, m, cancel) ? UptCheck::Bad : c;
}

constexpr size_t kStageBlock = 128u << 10;

std::mutex stage_mu;

UptCheck stage_fail(FwImage& m, const char* what, const std::string& path)
{
    fprintf(stderr, "funeos: the way back for fune %s not written, %s %s: %s\n", m.version.c_str(), what, path.c_str(),
            strerror(errno));
    m.word = "keep";
    return UptCheck::Bad;
}

UptCheck no_keep(FwImage& m, const std::string& why, const std::string& log)
{
    fprintf(stderr, "funeos: no way back after fune %s, %s\n", m.version.c_str(), log.c_str());
    m.nokeep = why;
    return UptCheck::Ok;
}

bool sync_file(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    bool ok = fd >= 0 && fsync(fd) == 0;
    if (fd >= 0)
        ::close(fd);
    return ok;
}

UptCheck kept(FwImage& m, const std::string& dir, const std::string& name)
{
    struct stat st;
    if (lstat((dir + "/" + name).c_str(), &st) != 0)
        return stage_fail(m, "stat", dir + "/" + name);
    m.kept = name;
    m.kept_size = (int64_t)st.st_size;
    m.kept_mtime = (int64_t)st.st_mtime;
    return UptCheck::Ok;
}

UptCheck write_part(const std::string& part, const std::vector<std::string>& files, const std::string& tail,
                    FwImage& m, const std::atomic<bool>* cancel)
{
    int out = ::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out < 0)
        return stage_fail(m, "open", part);
    std::vector<uint8_t> buf(kStageBlock);
    int64_t t0 = clock_ms(CLOCK_MONOTONIC);
    uint64_t at = 0;
    auto put = [&](const uint8_t* p, size_t n) {
        while (n > 0) {
            ssize_t w = pwrite_at(out, p, n, (off_t)at);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                return false;
            p += w;
            at += (uint64_t)w;
            n -= (size_t)w;
        }
        return true;
    };
    for (const std::string& f : files) {
        int in = ::open(f.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (in < 0) {
            ::close(out);
            return stage_fail(m, "read", f);
        }
        for (;;) {
            if ((cancel && cancel->load()) || clock_ms(CLOCK_MONOTONIC) - t0 > kPlCheckMs) {
                ::close(in);
                ::close(out);
                if (cancel && cancel->load())
                    return UptCheck::Cancelled;
                m.word = "bound";
                return UptCheck::Bad;
            }
            ssize_t n = read(in, buf.data(), buf.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 || (n > 0 && !put(buf.data(), (size_t)n))) {
                ::close(in);
                ::close(out);
                return stage_fail(m, n < 0 ? "read" : "write", n < 0 ? f : part);
            }
            if (n == 0)
                break;
        }
        ::close(in);
    }
    if (!put((const uint8_t*)tail.data(), tail.size()) || fsync(out) != 0) {
        ::close(out);
        return stage_fail(m, "write", part);
    }
    if (::close(out) != 0)
        return stage_fail(m, "write", part);
    return UptCheck::Ok;
}

UptCheck part_in(const std::string& dir, const std::string& name, const std::string& sha, FwImage& m,
                 const std::atomic<bool>* cancel)
{
    std::string part = dir + "/" + name + ".part", to = dir + "/" + name, psha;
    FwImage p;
    sig::PlStatement ps;
    if (!pl_statement(part, p, ps, psha) || psha != sha) {
        fprintf(stderr, "funeos: %s does not hold the running statement %s\n", part.c_str(), sha.c_str());
        m.word = "keep";
        return UptCheck::Bad;
    }
    UptCheck c = pl_check(part, p, cancel, "--running");
    if (c == UptCheck::Cancelled)
        return c;
    if (c != UptCheck::Ok) {
        fprintf(stderr, "funeos: %s did not check, %s\n", part.c_str(), p.word.c_str());
        m.word = p.word == "bound" ? "bound" : "keep";
        return UptCheck::Bad;
    }
    if ((::unlink(to.c_str()) != 0 && errno != ENOENT) || !fsync_dir(dir) ||
        rename_sync(part.c_str(), to.c_str()) != 0 || !fsync_dir(dir) || !sync_file(to))
        return stage_fail(m, "rename", part);
    return kept(m, dir, name);
}

UptCheck pl_stage(const std::string& card, const std::string& data, bool writable, uint64_t need, uint32_t image,
                  const std::string& path, FwImage& m, const std::atomic<bool>* cancel)
{
    struct stat ls;
    if (sig::running_seq() == image || (lstat((data + "/player").c_str(), &ls) != 0 && errno == ENOENT))
        return UptCheck::Ok;
    if (m.seq <= sig::running_seq())
        return UptCheck::Ok;
    std::string raw = read_small(data + "/player/statement");
    sig::PlStatement run;
    if (raw.empty() || !sig::parse_pl((const uint8_t*)raw.data(), raw.size(), run) ||
        run.seq != sig::running_seq()) {
        std::string log = data + "/player/statement does not read as the running player " +
                          std::to_string(sig::running_seq());
        if constexpr (!board::kPlayerKeepData)
            return no_keep(m, "the running version is damaged", log);
        fprintf(stderr, "funeos: the way back for fune %s not written, %s\n", m.version.c_str(), log.c_str());
        m.word = "keep";
        return UptCheck::Bad;
    }
    uint8_t h[sig::kShaLen];
    sig::sha256(raw.data(), raw.size(), h);
    std::string sha = hex_str(h, sizeof h), dir = pl_back_dir(card, data), name[2], held[2], r = "fune " + run.version;
    std::lock_guard<std::mutex> l(stage_mu);
    sig::PrevLine p;
    std::string pp = data + "/player.prev";
    bool absent = lstat(pp.c_str(), &ls) != 0 && errno == ENOENT, prev = sig::prev_parse(read_mark(pp), p), gone[2];
    int own = -1;
    FwImage k[2];
    for (int i = 0; i < 2; i++) {
        name[i] = sig::pl_back_name(board::kName, i + 1);
        gone[i] = lstat((dir + "/" + name[i]).c_str(), &ls) != 0 && errno == ENOENT;
        sig::PlStatement s;
        pl_statement(dir + "/" + name[i], k[i], s, held[i]);
        if (held[i] == sha && own < 0)
            own = i;
    }
    if (own >= 0) {
        UptCheck c = pl_check(dir + "/" + name[own], k[own], cancel, "--running");
        if (c == UptCheck::Ok)
            return kept(m, dir, name[own]);
        if (c == UptCheck::Cancelled)
            return c;
        if (k[own].word == "bound") {
            m.word = "bound";
            return UptCheck::Bad;
        }
        fprintf(stderr, "funeos: %s/%s did not check, %s, written again\n", dir.c_str(), name[own].c_str(),
                k[own].word.c_str());
    }
    int at = own;
    for (int i = 1; own < 0 && i >= 0; i--)
        if (gone[i] || (!(held[i].empty() && k[i].word == "file") && (absent || (prev && held[i] != p.sha))))
            at = i;
    if (at < 0)
        return no_keep(m, board::kPlayerKeepData ? "internal storage error" : "card error",
                       "player.prev or a kept name in " + dir + " did not read, so none can be written over");
    const std::string& to = name[at];
    if constexpr (board::kPlayerKeepData) {
        FwImage x;
        sig::PlStatement xs;
        std::string xsha;
        if (!pl_statement(path, x, xs, xsha)) {
            m.word = x.word.empty() ? "file" : x.word;
            return UptCheck::Bad;
        }
        std::string tail = sig::pl_trailer(raw);
        uint64_t copy = run.size + run.notes_size + run.helper_size + tail.size();
        int rc = pl_fit(xs.size + xs.helper_size + copy, need, cancel);
        if (cancel && cancel->load())
            return UptCheck::Cancelled;
        if (rc == 12)
            return no_keep(m, "not enough room on the player", "the unit holds no room for " + std::to_string(copy) +
                                                                 " bytes beside the install");
        if (rc != 0) {
            m.word = "fit";
            return UptCheck::Bad;
        }
        struct statvfs v {};
        if (statvfs(data.c_str(), &v) != 0)
            return stage_fail(m, "statvfs", data);
        if ((uint64_t)v.f_bavail * v.f_frsize < copy + kUpdReserve)
            return no_keep(m, "not enough room on the player",
                           "the unit holds " + std::to_string((uint64_t)v.f_bavail * v.f_frsize) +
                               " bytes, the copy needs " + std::to_string(copy) + " and " +
                               std::to_string(kUpdReserve) + " to spare");
        std::vector<std::string> files = {data + "/player/funeos", data + "/player/notes"};
        if (run.helper_size > 0)
            files.push_back(data + "/player/funeos-gl");
        if (!mkdirs(dir, 0700))
            return stage_fail(m, "mkdir", dir);
        UptCheck c = write_part(dir + "/" + to + ".part", files, tail, m, cancel);
        return c == UptCheck::Ok ? part_in(dir, to, sha, m, cancel) : c;
    } else {
        if (!writable)
            return no_keep(m, "card read only", "the card is mounted read only");
        std::string store = card + "/funeos-player/" + board::kName + "-player-" + run.version + ".fnpl", from, fsha;
        FwImage s;
        sig::PlStatement st;
        pl_statement(store, s, st, fsha);
        if (fsha == sha) {
            from = store;
        } else {
            FwWalk w =
                fw_walk(card, board::kName, kFwEntries, kFwWalkMs, [] { return clock_ms(CLOCK_MONOTONIC); }, false);
            for (const FwImage& c : w.packages) {
                s = FwImage();
                fsha.clear();
                pl_statement(c.path, s, st, fsha);
                if (fsha == sha) {
                    from = c.path;
                    break;
                }
            }
        }
        if (from.empty())
            return no_keep(m, r + " is not on the card",
                           "no file with statement " + sha + " in funeos-player or the card walk");
        UptCheck c = pl_check(from, s, cancel, "--running");
        if (c == UptCheck::Cancelled)
            return c;
        if (c != UptCheck::Ok && s.word == "bound") {
            m.word = "bound";
            return UptCheck::Bad;
        }
        if (c != UptCheck::Ok)
            return no_keep(m, r + " on the card is damaged", from + " statement " + sha + " did not check, " + s.word);
        struct statvfs v {};
        if (statvfs(card.c_str(), &v) != 0)
            return stage_fail(m, "statvfs", card);
        if ((uint64_t)v.f_bavail * v.f_frsize < (uint64_t)s.size + kUpdReserve)
            return no_keep(m, "card full", "the card holds " + std::to_string((uint64_t)v.f_bavail * v.f_frsize) +
                                                " bytes, the copy needs " + std::to_string(s.size) + " and " +
                                                std::to_string(kUpdReserve) + " to spare");
        if (!mkdirs(dir))
            return stage_fail(m, "mkdir", dir);
        c = write_part(dir + "/" + to + ".part", {from}, "", m, cancel);
        return c == UptCheck::Ok ? part_in(dir, to, sha, m, cancel) : c;
    }
}

}

PlDone pl_job(const PlJob& j, const std::atomic<bool>* cancel)
{
    PlDone d;
    d.kind = j.kind;
    d.job = j;
    FwImage& m = d.img;
    m.name = j.name;
    std::string path = j.card + "/" + j.name, out;
    sig::PlStatement st;
    bool cut = false;
    switch (j.kind) {
    case PlJob::Ready:
        if (!pl_statement(path, m, st, d.sha)) {
            if (!d.sha.empty() && d.sha != j.sha)
                m.word = "changed";
            break;
        }
        if (d.sha != j.sha) {
            m.word = "changed";
            m.version = sig::pl_store_version(m.name, board::kName);
            break;
        }
        if (m.seq <= sig::running_seq()) {
            m.word = "running";
            break;
        }
        d.ok = pl_allow_check(path, m, j.data, j.build, cancel) == UptCheck::Ok &&
               pl_stage(j.card, j.data, j.writable, j.need, j.image, path, m, cancel) == UptCheck::Ok;
        break;
    case PlJob::Image: {
        struct stat fs;
        if (lstat(path.c_str(), &fs) != 0 || !S_ISREG(fs.st_mode)) {
            m.word = "file";
            break;
        }
        d.list =
            fw_list(j.card, board::kName, j.seq, j.left, j.build, [] { return clock_ms(CLOCK_MONOTONIC); }, cancel);
        m = fw_identify(path, board::kName, j.seq);
        m.name = j.name;
        m.size = (int64_t)fs.st_size;
        m.mtime = (int64_t)fs.st_mtime;
        m.root = j.name == board::kUpdateFile;
        m.title = fw_shown(m.version, m.build, m.name);
        d.ok = m.cls != FwClass::Hidden && fw_check(path, j.seq, m, cancel) == UptCheck::Ok;
        break;
    }
    case PlJob::Quiet:
        if (!pl_statement(path, m, st, d.sha)) {
            if (!d.sha.empty() && d.sha != j.sha)
                m.word = "changed";
            break;
        }
        if (d.sha != j.sha) {
            m.word = "changed";
            break;
        }
        if (pl_allow_check(path, m, j.data, j.build, cancel) != UptCheck::Ok ||
            !pl_room(st, j.need, m, cancel))
            break;
        d.ok = pl_stage(j.card, j.data, j.writable, j.need, j.image, path, m, cancel) == UptCheck::Ok;
        break;
    case PlJob::Arm: {
        FwMark k;
        if (!fw_mark(read_mark(j.record), k)) {
            m.word = "file";
            break;
        }
        m.name = k.name;
        path = j.card + "/" + m.name;
        if (!pl_store_name(m.name) || !pl_statement(path, m, st, d.sha) || d.sha != k.sha) {
            if (m.word.empty() || (!d.sha.empty() && d.sha != k.sha))
                m.word = "changed";
            m.version = sig::pl_store_version(m.name, board::kName);
            m.seq = k.seq;
            break;
        }
        d.matched = true;
        FwImage c;
        std::vector<std::string> ls;
        if (spawn_for({kPlslot, "list", path}, kFwBudgetMs, cancel, out, cut) == 0)
            ls = lines(out);
        bool read = !ls.empty() && fw_pl_read(ls[0], c);
        bool above = c.word == "ok" || (c.word == "older" && c.seq > sig::running_seq());
        d.ok = read && above && c.version == m.version && c.seq == m.seq && m.seq >= j.seq;
        m.word = d.ok ? "ok" : !c.word.empty() ? c.word : cut ? "bound" : "file";
        break;
    }
    case PlJob::Prune:
        pl_prune(j, d, cancel);
        d.ok = true;
        break;
    case PlJob::Prev: {
        sig::PrevLine& p = d.prev;
        std::vector<sig::FloorLine> lines;
        d.reach = sig::prev_parse(read_mark(j.record), p) && p.build == j.build && p.seq > j.image &&
                  p.seq != sig::running_seq() && sig::floor_load(j.data + "/player.floor", lines, nullptr) >= 0 &&
                  p.seq <= sig::floor_seq(lines, j.build);
        if (!d.reach || (!board::kPlayerKeepData && j.card.empty()))
            break;
        std::string dir = pl_back_dir(j.card, j.data);
        for (int i = 1; i <= 2 && !d.ok; i++) {
            m = FwImage();
            m.name = sig::pl_back_name(board::kName, i);
            d.ok = pl_statement(dir + "/" + m.name, m, st, d.sha) && d.sha == p.sha && m.seq == p.seq;
        }
        m.back = d.ok;
        break;
    }
    case PlJob::Drop: {
        std::string rec = read_mark(j.record);
        bool named = j.name.empty() || rec.compare(0, j.name.size() + 1, j.name + " ") == 0;
        d.ok = (!j.copy || !pl_store_name(j.name) || unlink(path.c_str()) == 0 || errno == ENOENT) &&
               (j.record.empty() || !named || unlink(j.record.c_str()) == 0 || errno == ENOENT);
        break;
    }
    }
    if (m.package && m.version.empty())
        m.version = sig::pl_store_version(m.name, board::kName);
    if (!m.allow.empty() && !d.ok) {
        pl_allow_drop(j.data, m.allow);
        m.allow.clear();
    }
    d.cancelled = j.kind != PlJob::Drop && cancel && cancel->load();
    return d;
}

PlWorker::~PlWorker() { stop(); }

void PlWorker::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool PlWorker::start(const PlJob& j)
{
    if (th_.joinable())
        return false;
    done_ = false;
    cancel_ = false;
    job_ = j;
    off_card_ = j.kind == PlJob::Prev && (board::kPlayerKeepData || j.card.empty());
    th_ = std::thread([this] {
        lower_priority(10, true);
        done_job_ = pl_job(job_, &cancel_);
        done_ = true;
    });
    return true;
}

bool PlWorker::take(PlDone& d)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    d = done_job_;
    return true;
}

std::string logs_line(const std::string& out)
{
    std::vector<std::string> ls = lines(out);
    for (size_t i = ls.size(); i-- > 0;) {
        std::string l = trim(ls[i]);
        for (const char* tag : {"cardfw: ", "datafw: "})
            if (l.compare(0, strlen(tag), tag) == 0)
                l = l.substr(strlen(tag));
        if (!l.empty() && l.compare(0, 4, "end ") != 0 && l.compare(0, 8, "journal:") != 0)
            return l;
    }
    return "";
}

const char* logs_helper() { return kDatafw; }

bool logs_form(const char* form)
{
    return read_small(kDatafw).find(std::string("\n") + form) != std::string::npos;
}

bool logs_area()
{
    static const bool has = *board::kUserArea && logs_form("logs_area()");
    return has;
}

bool logs_card_ro(const std::string& line)
{
    return line.compare(0, 5, "card ") == 0 && line.find(" not mounted rw") != std::string::npos;
}

LogCopier::~LogCopier() { stop(); }

void LogCopier::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool logs_card_full(const std::string& line)
{
    return line.compare(0, 10, "card free ") == 0 && line.find(", the logs need ") != std::string::npos;
}

bool LogCopier::start(LogStream* stream, bool card)
{
    if (board::kLogCopy == board::LogCopy::None || th_.joinable())
        return false;
    done_ = false;
    cancel_ = false;
    done_logs_ = LogsDone{};
    done_logs_.card = card;
    if (stream)
        stream->cancel();
    th_ = std::thread([this, stream, card] {
        lower_priority(10, true);
        if (stream)
            stream->settle(cancel_);
        constexpr bool cardfw = board::kLogCopy == board::LogCopy::Cardfw;
        auto run = [&](const char* helper, const std::vector<std::string>& argv, std::string& line) {
            std::string out;
            bool cut = false;
            int rc = spawn_for(argv, kLogsMs, &cancel_, out, cut, nullptr, kLogsTermMs);
            line = logs_line(out);
            if (rc != 0)
                fprintf(stderr, "funeos: %s logs exit %d%s, %s\n", helper, rc, cut ? ", stopped" : "",
                        line.empty() ? "no line" : line.c_str());
            return rc;
        };
        LogsDone& d = done_logs_;
        if (card && cardfw)
            d.rc = run(kCardfw, {kCardfw, "logs"}, d.line);
        else if (card)
            d.rc = run(kDatafw, {"/bin/sh", kDatafw, "logs", std::string(board::kMount) + "/funeos-logs"}, d.line);
        bool shut = !card || (d.rc != 0 && (logs_card_ro(d.line) || logs_card_full(d.line)));
        if (shut && logs_area() && !cancel_.load()) {
            std::string line;
            int rc = run(kDatafw, {"/bin/sh", kDatafw, "logs", "area", board::kUserArea}, line);
            d.area = rc == 0;
            if (rc == 0 || !card) {
                d.rc = rc;
                d.line = line;
            }
        }
        done_ = true;
    });
    return true;
}

bool LogCopier::take(LogsDone& d)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    d = done_logs_;
    return true;
}

std::string md5_hex(const void* data, size_t n)
{
    Md5 m;
    m.update(data, n);
    return m.hex();
}

bool pl_allow_drop(const std::string& data, const std::string& line)
{
    std::string allow = data + "/player.allow";
    if (line.empty() || read_small(allow) != line)
        return true;
    if (unlink(allow.c_str()) == 0 || errno == ENOENT)
        return true;
    fprintf(stderr, "funeos: %s not removed: %s\n", allow.c_str(), strerror(errno));
    return false;
}

const char* upt_sign_name(UptSign s)
{
    switch (s) {
    case UptSign::Signed:
        return "signed";
    case UptSign::TestSigned:
        return "test signed";
    case UptSign::Older:
        return "older";
    case UptSign::Unsigned:
        break;
    }
    return "unsigned";
}

std::vector<std::string> recovery_pick(const std::string& card_root)
{
    std::vector<std::string> out;
    struct stat st;
    for (const char* n : board::kRecoveryNames)
        if (lstat((card_root + "/" + n).c_str(), &st) == 0)
            out.push_back(n);
    return out;
}

bool upt_stamp(const std::string& path, UptStamp& out)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return false;
    out = {(int64_t)st.st_size, (int64_t)st.st_mtime, (uint64_t)st.st_ino};
    return true;
}

UptCheck check_upt(const std::string& path, const std::atomic<bool>* cancel, UptStamp* stamp, UptInfo* info,
                   uint32_t floor, const UpdEnv* env)
{
    if constexpr (board::a105_card(board::kUpdateKind)) {
        UptStamp seen;
        UptCheck r = a105_check_upt(path, cancel, &seen, info, floor, env);
        if (stamp)
            *stamp = seen;
        if constexpr (board::kUpdateKind == board::UpdateKind::NwRec)
            if (r == UptCheck::Ok && info && info->sign != UptSign::Unsigned)
                info->changes = image_changes(path, seen, info->changes_unread);
        return r;
    }
    if constexpr (board::kUpdateKind == board::UpdateKind::InitUpt)
        return init_check_upt(path, cancel, stamp, info, floor);
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return UptCheck::Missing;
    struct stat st;
    bool have = fstat(fd, &st) == 0;
    if (stamp && have)
        *stamp = {(int64_t)st.st_size, (int64_t)st.st_mtime, (uint64_t)st.st_ino};
    UptCheck r = check_fd(fd, cancel);
    if (r == UptCheck::Ok && info && have)
        r = upt_sign(fd, path, (uint64_t)st.st_size, floor, cancel, *info);
    if (r == UptCheck::Ok && info && have && info->sign != UptSign::Unsigned) {
        FwImage m;
        info->changes_unread = !fw_changes_again(fd, m);
        info->changes = m.changes;
    }
    if constexpr (board::kUpdateKind == board::UpdateKind::V1Ota)
        if (r == UptCheck::Ok && info && have)
            r = ota_fits(fd, info->other);
    close(fd);
    return r;
}

UptCheck fw_check(const std::string& path, uint32_t floor, FwImage& m, const std::atomic<bool>* cancel)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return UptCheck::Missing;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (int64_t)st.st_size != m.size ||
        (int64_t)st.st_mtime != m.mtime) {
        close(fd);
        return UptCheck::Missing;
    }
    UptCheck r = UptCheck::Ok;
    bool sum = true;
    if (m.cls == FwClass::Signed && !m.damaged) {
        UptInfo info;
        r = upt_sign(fd, path, (uint64_t)st.st_size, floor, cancel, info);
        if (r == UptCheck::Ok && info.sign == UptSign::Unsigned) {
            m.damaged = true;
            m.running = false;
            r = m.id ? UptCheck::Ok : UptCheck::Bad;
        } else if (r == UptCheck::Ok) {
            sum = false;
        }
    }
    if (r == UptCheck::Ok && sum)
        r = check_fd(fd, cancel);
    if (r == UptCheck::Ok)
        m.lines_bad = !fw_changes_again(fd, m);
    if (r == UptCheck::Ok && (fstat(fd, &st) != 0 || (int64_t)st.st_size != m.size || (int64_t)st.st_mtime != m.mtime))
        r = UptCheck::Missing;
    close(fd);
    return r;
}

namespace {

bool image_row(const std::string& path, const char* board, FwImage& m)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0)
            ::close(fd);
        return false;
    }
    m.path = path;
    m.name = base_of(path);
    m.size = (int64_t)st.st_size;
    m.mtime = (int64_t)st.st_mtime;
    sig::FwStatement s;
    uint64_t body = 0;
    sig::FwForm form;
    bool read = false, ok = false;
    if constexpr (board::card_image(board::kUpdateKind)) {
        UptHeader h;
        read = upt_open(fd, (uint64_t)st.st_size, h) == UptError::Ok && h.marked;
        ok = read && upt_inside_why(h, board, (uint64_t)st.st_size, s).empty();
    }
    if (!read)
        ok = sig::fw_read(fd, (uint64_t)st.st_size, (path + ".sig").c_str(), board, s, body, form,
                          !board::card_image(board::kUpdateKind)) == sig::FwCheck::Ok;
    if (ok) {
        m.cls = FwClass::Signed;
        m.version = s.version;
        m.seq = s.seq;
    }
    ::close(fd);
    return true;
}

bool image_before(const FwImage& a, const FwImage& b, uint32_t running)
{
    if (a.cls != b.cls || a.cls != FwClass::Signed)
        return a.cls == FwClass::Signed && b.cls != FwClass::Signed;
    if ((a.seq == running) != (b.seq == running))
        return b.seq == running;
    return a.seq > b.seq;
}

}

FwList fw_list(const std::string& card, const char* board, uint32_t floor, uint32_t left, const std::string& running,
               FwClock now, const std::atomic<bool>* cancel, const char* old_key, const std::string& data)
{
    FwList L;
    if constexpr (board::lists_image(board::kUpdateKind)) {
        FwWalk w = fw_walk(card, board, kFwEntries, kFwWalkMs, now, false);
        L.images = false;
        L.capped = w.capped;
        L.walk_timed = w.timed;
        std::vector<std::string> at;
        if constexpr (kUptJoint != nullptr)
            at.push_back(card + "/" + kUptJoint->file);
        at.push_back(card + "/" + board::kUpdateFile);
        size_t cards = at.size();
        if (board::kUpdateKind == board::UpdateKind::Ap80Iso)
            at.push_back(card + "/" + board::kUpdateOther);
        else if (!data.empty())
            at.push_back(data + "/" + board::kUpdateFile);
        for (size_t i = 0; i < at.size(); i++) {
            FwImage m;
            bool runs = L.recovery_row && L.recovery.cls == FwClass::Signed && L.recovery.seq == floor &&
                        board::kUpdateKind != board::UpdateKind::Ap80Iso;
            if ((L.recovery_row && (!kUptJoint || i >= cards) && !runs) || !image_row(at[i], board, m) ||
                (L.recovery_row && !image_before(m, L.recovery, floor)))
                continue;
            L.recovery = m;
            L.recovery_row = true;
        }
        if constexpr (board::kPlayerPkg)
            fw_packages(L, pl_list(w, cancel, L), left, sig::running_seq());
        return L;
    }
    int64_t t0 = now();
    std::string b = board, rec = card + "/" + b + ".upt.k";
    struct stat st;
    L.record = lstat(rec.c_str(), &st) == 0;
    FwRecord k;
    bool kok = L.record && fw_record(read_small(rec), b, k);
    int64_t ksize = kok && lstat((card + "/" + k.twin).c_str(), &st) == 0 ? (int64_t)st.st_size : -1;
    FwWalk w = fw_walk(card, board, kFwEntries, kFwWalkMs, now);
    std::vector<FwImage> cands = fw_candidates(card, w, kok ? &k : nullptr, false, L), got;
    for (const FwImage& c : cands) {
        FwImage m = c;
        bool late = !c.known && !c.root && !c.update && now() - t0 > kFwBudgetMs;
        if (!late && !(cancel && cancel->load())) {
            m = fw_identify(c.path, board, floor, old_key ? old_key : kNoCardfwKey);
            m.name = c.name;
            m.size = c.size;
            m.mtime = c.mtime;
            m.root = c.root;
            m.known = c.known;
            m.update = c.update;
        }
        got.push_back(m);
    }
    fw_collect(L, got, kok ? &k : nullptr, running, ksize);
    if constexpr (board::kPlayerPkg)
        fw_packages(L, pl_list(w, cancel, L), left, sig::running_seq());
    return L;
}

FwLister::~FwLister() { stop(); }

void FwLister::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool FwLister::begin()
{
    if (th_.joinable() && !done_.load())
        return false;
    if (th_.joinable())
        th_.join();
    done_ = false;
    cancel_ = false;
    return true;
}

bool FwLister::list(const std::string& card, uint32_t floor, uint32_t left, const std::string& running,
                    const std::string& data)
{
    if (!begin())
        return false;
    checking_ = off_card_ = false;
    th_ = std::thread([this, card, floor, left, running, data] {
        lower_priority(10, true);
        list_ = fw_list(card, board::kName, floor, left, running, [] { return clock_ms(CLOCK_MONOTONIC); }, &cancel_,
                        nullptr, data);
        checked_ = cancel_.load() ? UptCheck::Cancelled : UptCheck::Ok;
        done_ = true;
    });
    return true;
}

bool FwLister::check(const std::string& card, const FwImage& m, uint32_t floor, const std::string& data,
                     uint64_t need, bool writable, uint32_t image, const std::string& build)
{
    if (!begin())
        return false;
    checking_ = true;
    off_card_ = m.back && board::kPlayerKeepData;
    img_ = m;
    th_ = std::thread([this, card, floor, data, need, writable, image, build] {
        lower_priority(10, true);
        std::string path = (img_.back ? pl_back_dir(card, data) : card) + "/" + img_.name;
        checked_ = img_.back      ? pl_back_check(path, data, need, img_, &cancel_)
                   : img_.package ? pl_allow_check(path, img_, data, build, &cancel_)
                                  : fw_check(path, floor, img_, &cancel_);
        if (img_.package && !img_.back && checked_ == UptCheck::Ok)
            checked_ = pl_stage(card, data, writable, need, image, path, img_, &cancel_);
        if (!img_.allow.empty() && checked_ != UptCheck::Ok) {
            pl_allow_drop(data, img_.allow);
            img_.allow.clear();
        }
        done_ = true;
    });
    return true;
}

bool FwLister::take(FwList& list, FwImage& img, UptCheck& checked, bool& was_check)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    was_check = checking_;
    list = list_;
    img = img_;
    checked = checked_;
    return true;
}

UptChecker::~UptChecker() { stop(); }

void UptChecker::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool UptChecker::start(const std::string& card_root, uint32_t floor, const UpdEnv* env, const std::string& path)
{
    if (th_.joinable() && !done_.load())
        return false;
    if (th_.joinable())
        th_.join();
    done_ = false;
    cancel_ = false;
    th_ = std::thread([this, card_root, floor, env, path] {
        lower_priority(10, true);
        stamp_ = UptStamp{};
        info_ = UptInfo{};
        std::vector<std::string> names = path.empty() ? recovery_pick(card_root) : std::vector<std::string>{path};
        if (names.empty()) {
            result_ = UptCheck::Missing;
        } else if (names.size() > 1) {
            info_.name = names[0];
            info_.other = names[1];
            result_ = UptCheck::Other;
        } else {
            info_.name = names[0].substr(names[0].rfind('/') + 1);
            int hold = -1;
            if constexpr (board::kUpdateKind == board::UpdateKind::RkRec)
                hold = rk_hold(env ? *env : upd_env(), &cancel_);
            result_ = check_upt(path.empty() ? card_root + "/" + names[0] : path, &cancel_, &stamp_, &info_, floor,
                                env);
            if (hold >= 0)
                ::close(hold);
        }
        done_ = true;
    });
    return true;
}

bool UptChecker::take(UptCheck& out, UptStamp& stamp, UptInfo& info)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    out = result_;
    stamp = stamp_;
    info = info_;
    return true;
}

WriterCheck::~WriterCheck()
{
    if (th_.joinable())
        th_.join();
}

void WriterCheck::start(const std::string& root)
{
    th_ = std::thread([this, root] {
        lower_priority(10, true);
        ok_ = upd_writer(root);
    });
}

bool WriterCheck::present()
{
    if (th_.joinable())
        th_.join();
    return ok_;
}

#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
namespace {

constexpr size_t kSonyBytes = 0x1000000;

bool sony_updater(const std::vector<uint8_t>& b)
{
    constexpr uint32_t kPart = 0x58881688, kHead = 512;
    uint64_t page = le32(b.data() + 36), kernel = le32(b.data() + 8), ramdisk = le32(b.data() + 16);
    if (memcmp(b.data(), "ANDROID!", 8) != 0 || page != 2048 || ramdisk <= kHead)
        return false;
    uint64_t at = page + (kernel + page - 1) / page * page;
    if (at + ramdisk > b.size() || le32(b.data() + at) != kPart || le32(b.data() + at + 4) != ramdisk - kHead)
        return false;
    return gunzip_has(b.data() + at + kHead, (size_t)ramdisk - kHead, "install_update_script/icx_start_update.sh");
}

std::string own_installer(const std::string& root, const std::vector<uint8_t>& b)
{
    auto starts = [&b](uint64_t n, const std::string& want) {
        uint8_t sha[sig::kShaLen];
        if (n == 0 || n > b.size() || want.size() != 2 * sig::kShaLen)
            return false;
        sig::sha256(b.data(), (size_t)n, sha);
        return hex_str(sha, sizeof sha) == want;
    };
    uint64_t at = 0, size = 0;
    uint8_t sha[sig::kShaLen];
    int fd = upd_writer_same(root, at, size, sha);
    if (fd >= 0) {
        ::close(fd);
        std::string carried = hex_str(sha, sizeof sha);
        if (starts(size, carried))
            return carried;
    }
    struct stat st;
    std::string sum = trim(read_small(root + kWriterSum));
    if (lstat((root + kWriterImage).c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
        !(st.st_mode & 022) && starts((uint64_t)st.st_size, sum))
        return sum;
    for (const NwInstaller& i : kNwInstallers)
        if (strcmp(i.board, board::kName) == 0 && starts(i.size, i.sha))
            return i.sha;
    return "";
}

bool sony_dir(const std::string& dir)
{
    struct stat st;
    return mkdirs(dir, 0700) && lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && stage_dir_ok(st);
}

std::string mark_file(const UpdEnv& env) { return dir_of(nwa_sony_file(env)) + "/installer"; }

std::string mark_read(const UpdEnv& env)
{
    const std::string p = mark_file(env);
    struct stat st;
    std::vector<uint8_t> b;
    if (lstat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) ||
        !read_file(p, b, 256, O_NOFOLLOW | O_NONBLOCK))
        return "";
    constexpr size_t n = 2 * sig::kShaLen;
    std::string t(b.begin(), b.end());
    bool ok = t.size() > 2 * n + 3 && t.size() <= 2 * n + 13 && t[n] == ' ' && t[2 * n + 1] == ' ' && t.back() == '\n';
    for (size_t i = 0; ok && i + 1 < t.size(); i++)
        ok = i == n || i == 2 * n + 1 || (t[i] >= '0' && t[i] <= '9') || (i < 2 * n + 1 && t[i] >= 'a' && t[i] <= 'f');
    return ok ? t.substr(0, n) : "";
}

bool mark_put(const UpdEnv& env, const std::string& old, const std::string& next)
{
    const std::string p = mark_file(env), t = old + " " + next + " " + std::to_string(sig::running_seq()) + "\n";
    return sony_dir(dir_of(p)) && write_atomic(p, t.data(), t.size(), "", 0600) && fsync_dir(dir_of(dir_of(p)));
}

void mark_drop(const UpdEnv& env)
{
    const std::string p = mark_file(env);
    if (unlink(p.c_str()) == 0)
        fsync_dir(dir_of(p));
}

void mark_done(const UpdEnv& env, const UpdWriter& w)
{
    uint8_t got[sig::kShaLen];
    if (access(mark_file(env).c_str(), F_OK) == 0 && part_sha(slot_part(env, "recovery", 0), w.size, got, {}, env.io) &&
        memcmp(got, w.sha, sizeof got) == 0)
        mark_drop(env);
}

std::string sony_keep(const UpdEnv& env, const std::string& root, const UpdWriter* w = nullptr)
{
    const std::string to = nwa_sony_file(env), part = to + ".part", dir = dir_of(to);
    std::string why;
    struct stat st;
    bool there = lstat(to.c_str(), &st) == 0 || errno != ENOENT;
    if (there) {
        uint8_t sha[32];
        int fd = nwa_sony_open(env, sha, why);
        if (fd >= 0) {
            ::close(fd);
            mark_drop(env);
            return fsync_dir(dir) ? "" : "sony's recovery not saved: folder";
        }
    }
    std::vector<uint8_t> b(kSonyBytes);
    int fd = ::open(slot_part(env, "recovery", 0).c_str(), O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && read_at(fd, 0, b.data(), b.size());
    if (fd >= 0)
        ::close(fd);
    if (!ok) {
        if (mark_read(env).empty())
            return "recovery not read";
        std::fill(b.begin(), b.end(), 0);
    }
    const bool sony = sony_updater(b);
    const std::string own = sony ? "" : own_installer(root, b), old = sony || !own.empty() ? own : mark_read(env);
    if (!old.empty()) {
        const std::string next = w ? hex_str(w->sha, sizeof w->sha) : "";
        if (w && next == own)
            mark_drop(env);
        else if (w && !mark_put(env, old, next))
            return "installer mark not written";
        fprintf(stderr,
                "funeos: recovery holds %s and no good copy of sony's is saved: the install goes on, "
                "the way back to sony needs the computer installer's backup\n",
                own.empty() ? "our own installer, its last write cut off," : "our own installer");
        return "";
    }
    if (!sony && there && why != kSonyDiffers)
        return "sony's recovery " + why;
    if (!sony)
        return there ? "layout: sony's recovery " + why
                     : "layout: sony's recovery is not in its partition and was not saved";
    mark_drop(env);
    if (!sony_dir(dir))
        return "sony's recovery not saved: folder";
    if (there && rename_sync(to.c_str(), (to + ".bad").c_str()) != 0)
        return "sony's recovery not saved: old copy";
    unlink(part.c_str());
    uint64_t avail = 0, total = 0;
    if (dir_space(dir, avail, total) != 0)
        return "sony's recovery not saved: space not read";
    if (avail < kSonyBytes + (1u << 20))
        return "no room";
    Md5 want, got;
    want.update(b.data(), b.size());
    const std::string sum = want.hex();
    fd = ::open(part.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    ok = fd >= 0;
    for (size_t at = 0; ok && at < b.size();) {
        ssize_t n = write(fd, b.data() + at, b.size() - at);
        ok = n > 0;
        at += ok ? (size_t)n : 0;
    }
    ok = ok && fsync(fd) == 0 && posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) == 0 &&
         read_at(fd, 0, b.data(), b.size());
    if (fd >= 0)
        ::close(fd);
    got.update(b.data(), b.size());
    const std::string line = sum + "  recovery.img\n";
    ok = ok && got.hex() == sum && write_atomic(to + ".md5", line.data(), line.size(), "", 0600) &&
         rename_sync(part.c_str(), to.c_str()) == 0 && fsync_dir(dir) && fsync_dir(dir_of(dir));
    if (!ok) {
        unlink(part.c_str());
        return "sony's recovery not saved: write";
    }
    fprintf(stderr, "funeos: sony's recovery saved, md5 %s\n", sum.c_str());
    return "";
}

}
#endif

uint32_t image_seq(const std::string& root)
{
    return read_seq(root + "/etc/funeos/seq");
}

std::string image_gate(uint32_t seq)
{
    if constexpr (board::kImageInstallSeq > 0) {
        if (seq < board::kImageInstallSeq)
            return board::kImageInstallSeq == UINT32_MAX ? "image installs on the unit are off"
                                                         : "image seq " + std::to_string(seq) +
                                                               " is under the image install seq " +
                                                               std::to_string(board::kImageInstallSeq);
    }
    return "";
}

bool image_left(const std::string& data, uint32_t floor)
{
    std::string p = data + "/fw.left", t = std::to_string(floor) + "\n";
    if (write_atomic(p, t.data(), t.size(), p + ".tmp", 0600))
        return true;
    fprintf(stderr, "funeos: %s not written\n", p.c_str());
    return false;
}

namespace {

bool install_lock(const std::string& dir, int& fd)
{
    fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0)
        return true;
    ::close(std::exchange(fd, -1));
    return false;
}

}

bool image_armed(const UpdEnv& env)
{
    if constexpr (board::card_stage(board::kUpdateKind)) {
        uint8_t s[kMiscSector];
        UpdRecord r;
        return !env.misc.empty() && sector_read(env.misc, s, env.io) == AbError::Ok &&
               rec_decode(s, r) == RecRead::Mine && r.kind == RecKind::Update && r.state == RecState::Armed;
    }
    return false;
}

std::string image_arm(const std::string& root, const std::string& file, uint32_t seq, const UpdEnv* env, bool older,
                      const std::string& version, int* lock, const std::function<std::string(uint32_t)>& before)
{
    std::string why = "no image install on this board";
    if constexpr (board::kUpdateKind == board::UpdateKind::NwRec || board::kUpdateKind == board::UpdateKind::RkRec) {
        UpdEnv e = env ? *env : upd_env();
        e.image_seq = seq;
        e.version = version;
        int d = lock ? std::exchange(*lock, -1) : -1;
        if (d < 0 && !install_lock(e.data_dir, d)) {
            fprintf(stderr, "funeos: image arm %s, %s\n", file.c_str(), instwords::kBusy);
            return instwords::kBusy;
        }
        UpdWriter w;
        int hold = -1;
        if constexpr (board::kUpdateKind == board::UpdateKind::RkRec)
            hold = rk_hold(e);
        w.fd = upd_writer_same(root, w.at, w.size, w.sha, &w.fw);
        why = w.fd < 0 ? "writer differs from its sum" : "";
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
        if (why.empty())
            why = sony_keep(e, root, &w);
#endif
        if (why.empty()) {
            why = upd_arm(e, RecKind::Update, file, before, &w, older);
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
            mark_done(e, w);
#endif
        }
        if (w.fd >= 0)
            ::close(w.fd);
        if (hold >= 0)
            ::close(hold);
        if constexpr (board::kUpdateKind == board::UpdateKind::NwRec) {
            if (instwords::final_refusal(why)) {
                unlink(file.c_str());
                unlink((file + ".sig").c_str());
            }
        }
        if (lock && why.empty())
            *lock = d;
        else if (d >= 0)
            ::close(d);
    }
    if (!why.empty())
        fprintf(stderr, "funeos: image arm %s, %s\n", file.c_str(), why.c_str());
    return why;
}

namespace {

constexpr int64_t kArmPickMs = 10000, kArmGoMs = 60000;

int arm_refused(const std::string& why, const char* form = instwords::kArm)
{
    printf("%s%s\n", instwords::refused(form).c_str(), why.c_str());
    return 1;
}

bool arm_ending(const UpdEnv& env) { return access((env.run_dir + "/funeos.recovery").c_str(), F_OK) == 0; }

std::string arm_undo(const UpdEnv& env)
{
    return arm_ending(env) ? instwords::kEnding : upd_disarm(env);
}

std::string arm_drop(const UpdEnv& env)
{
    int d = -1;
    if (!install_lock(env.data_dir, d))
        return instwords::kBusy;
    std::string why = arm_undo(env);
    if (d >= 0)
        ::close(d);
    return why;
}

int arm_go(const UpdEnv& env)
{
    int d = -1;
    if (!install_lock(env.data_dir, d))
        return arm_refused(instwords::kBusy, instwords::kGo);
    if (arm_ending(env))
        return arm_refused(instwords::kEnding, instwords::kGo);
    if (!image_armed(env))
        return arm_refused("no armed image", instwords::kGo);
    std::string out;
    bool cut = false;
    int rc = spawn_for({"/bin/sh", "/usr/bin/funeos.sh", "armed"}, kArmGoMs, nullptr, out, cut);
    ::unlink((env.run_dir + "/" + kArmAsk).c_str());
    if (cut ? arm_ending(env) : rc == 0) {
        printf("going\n");
        return 0;
    }
    std::string why = trim(out), left = arm_undo(env);
    if (why.empty())
        why = cut ? "the player did not answer" : "funeos.sh exit " + std::to_string(rc);
    return arm_refused(left.empty() ? why : why + ", " + instwords::kNotBack + ": " + left, instwords::kGo);
}

bool alone(const std::string& file)
{
    if constexpr (board::card_image(board::kUpdateKind)) {
        struct stat st;
        UptHeader h;
        return lstat((file + ".sig").c_str(), &st) != 0 && errno == ENOENT && upt_marked(file, h);
    }
    return false;
}

std::string arm_place(const std::string& dir, const std::string& file)
{
    struct stat st, top;
    std::string up = dir_of(dir);
    if (lstat(up.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 022))
        return up + " is not the player's own directory";
    if (stat("/", &top) != 0 || top.st_dev == st.st_dev)
        return "internal storage is not mounted";
    if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || !stage_dir_ok(st))
        return dir + " is not a private directory";
    for (const std::string& p : {file, file + ".sig"}) {
        if (p != file && alone(file))
            continue;
        if (lstat(p.c_str(), &st) != 0)
            return "no " + p;
        if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1)
            return p + " is not a plain file of root";
    }
    return "";
}

bool arm_floor(uint32_t image, uint32_t& floor)
{
    floor = std::max(sig::running_seq(), image);
    if constexpr (board::kPlayerPkg) {
        std::string out;
        bool cut = false;
        int rc = spawn_for({kPlslot, "pick"}, kArmPickMs, nullptr, out, cut);
        std::string l = out.substr(0, out.find('\n'));
        if (l == "none" || l.rfind("off pin ", 0) == 0)
            return true;
        size_t a = l.rfind(instwords::kPickRun, 0) == 0 ? l.find(' ', strlen(instwords::kPickRun)) : std::string::npos;
        size_t b = a == std::string::npos ? a : l.find(' ', a + 1);
        std::string n = b == std::string::npos ? "" : l.substr(a + 1, b - a - 1);
        if (n.empty() || n.size() > 10 || n.find_first_not_of("0123456789") != std::string::npos ||
            strtoull(n.c_str(), nullptr, 10) > 0xffffffffull) {
            fprintf(stderr, "funeos: %s pick exit %d, %s\n", kPlslot, rc, l.c_str());
            return false;
        }
        floor = std::max(floor, (uint32_t)strtoull(n.c_str(), nullptr, 10));
    }
    return true;
}

}

int image_arm_command(const std::vector<std::string>& args, const std::string& dev)
{
    bool ready = args.size() == 1 && args[0] == "--ready", go = args.size() == 1 && args[0] == "--go";
    bool drop = args.size() == 1 && args[0] == "--drop", older = args.size() == 2 && args[1] == "--older";
    if (!ready && !go && !drop && !older && (args.size() != 1 || args[0].rfind("--", 0) == 0)) {
        fprintf(stderr, "usage: funeos-writer arm --ready | FILE [--older] | --go | --drop\n");
        return 64;
    }
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    lower_priority(10, true);
    if constexpr (board::card_stage(board::kUpdateKind)) {
        uint32_t seq = image_seq("");
        std::string why = geteuid() != 0 ? "not root" : drop ? "" : image_gate(seq);
        if (why.empty() && !go && !drop && !upd_writer(""))
            why = "no writer";
        if (ready) {
            if (why.empty() && !board::kArmProven)
                why = "not proven on this player";
            printf("%s\n", why.empty() ? instwords::kReady : ("no: " + why).c_str());
            return why.empty() ? 0 : 1;
        }
        if (!why.empty())
            return arm_refused(why, go ? instwords::kGo : drop ? instwords::kDrop : instwords::kArm);
        UpdEnv env = upd_env();
        if (go)
            return arm_go(env);
        if (drop) {
            why = arm_drop(env);
            if (!why.empty())
                return arm_refused(why, instwords::kDrop);
            printf("dropped\n");
            return 0;
        }
        const std::string& file = args[0];
        if (file != env.data_dir + "/" + board::kUpdateFile)
            return arm_refused("the file is not " + env.data_dir + "/" + board::kUpdateFile);
        if (image_armed(env))
            why = arm_drop(env);
        if (!why.empty())
            return arm_refused(std::string("the earlier image was ") + instwords::kNotBack + ": " + why);
        why = arm_place(env.data_dir, file);
        if (why.empty() && !(sync_file(file) && (alone(file) || sync_file(file + ".sig")) && fsync_dir(env.data_dir)))
            why = "the file is not saved";
        uint32_t floor = 0;
        if (why.empty() && !arm_floor(seq, floor))
            why = "the installed player update did not read";
        if (!why.empty())
            return arm_refused(why);
        env.own_seq = floor;
        UptStamp stamp, now;
        UptInfo info;
        UptCheck c = check_upt(file, nullptr, &stamp, &info, floor, &env);
        if (c != UptCheck::Ok)
            return arm_refused(!info.why.empty() ? info.why : c == UptCheck::Missing ? "no file" : "bad file");
        if (image_same(info, floor))
            return arm_refused("same as the running firmware");
        Battery batt(BatteryPaths::at("", dev));
        batt.read();
        if (!update_power_ok(batt.raw(), batt.charging(), batt.external()))
            return arm_refused("battery under " + std::to_string(update_battery_min()) + "%");
        why = upt_confirm(info);
        bool back = info.sign == UptSign::Older;
        if (why.empty() && back && !older)
            why = instwords::kOlder;
        if (why.empty() && (!upt_stamp(file, now) || !(now == stamp)))
            why = "file changed since the check";
        if (!why.empty())
            return arm_refused(why);
        if (back)
            image_left(dir_of(env.data_dir), floor);
        why = image_arm("", file, seq, &env, back, info.version);
        if (!why.empty())
            return arm_refused(why);
        printf("%s\n", instwords::armed(info.version, info.seq).c_str());
        return 0;
    }
    return arm_refused("no image install on this board");
}

constexpr uint32_t kArmRestMb =
    kUptCopyCost + (board::kUpdateKind == board::UpdateKind::NwRec ? 32 + 15 + 8 : 4 * 36 + 2 * 32);

ImageArmer::~ImageArmer()
{
    stop();
    if (lock_ >= 0)
        ::close(lock_);
}

void ImageArmer::stop()
{
    if (th_.joinable())
        th_.join();
}

bool ImageArmer::ready()
{
    if (th_.joinable() && !done_.load())
        return false;
    if (th_.joinable())
        th_.join();
    if (lock_ >= 0)
        ::close(std::exchange(lock_, -1));
    done_ = false;
    return true;
}

bool ImageArmer::keep(std::function<std::string()> job, uint64_t bytes)
{
    if (!ready())
        return false;
    if constexpr (kUptCounts)
        upt_work((uint32_t)((bytes + (1u << 20) - 1) >> 20) * kUptCopyCost);
    copying_ = true;
    th_ = std::thread([this, job] {
        lower_priority(10, true);
        auto began = std::chrono::steady_clock::now();
        why_ = job();
        auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
        log_event("funeos: update copy took %lld ms, %s\n", (long long)took.count(),
                  why_.empty() ? "saved" : why_.c_str());
        copying_ = false;
        done_ = true;
    });
    return true;
}

bool ImageArmer::start(const std::string& root, const std::string& file, uint32_t image_seq, const UpdEnv* env,
                       std::function<std::string()> copy, bool older, const std::string& version, uint64_t bytes)
{
    if (!ready())
        return false;
    if constexpr (kUptCounts) {
        uint32_t mb = (uint32_t)((bytes + (1u << 20) - 1) >> 20);
        upt_work(mb == 0 ? 0 : mb * ((copy ? kUptCopyCost : 0) + kUptScanCost + 1) + kArmRestMb);
    }
    copying_ = (bool)copy;
    th_ = std::thread([this, root, file, image_seq, env, copy, older, version] {
        lower_priority(10, true);
        using Clock = std::chrono::steady_clock;
        auto ms = [](Clock::time_point a, Clock::time_point b) {
            return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
        };
        Clock::time_point began = Clock::now(), copied = began, kept_at = began, checked = began;
        std::string first;
        if constexpr (board::card_stage(board::kUpdateKind)) {
            const UpdEnv e = env ? *env : upd_env();
            mkdirs(e.data_dir, 0700);
            if (!install_lock(e.data_dir, lock_))
                first = instwords::kBusy;
#if defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)
            if (first.empty())
                first = sony_keep(e, root);
#endif
        }
        kept_at = Clock::now();
        std::string kept = copy && first.empty() ? copy() : "";
        copied = checked = Clock::now();
        copying_ = false;
        if (first.empty() && kept.empty()) {
            why_ = image_arm(root, file, image_seq, env, older, version, &lock_, [&checked](uint32_t) {
                checked = Clock::now();
                return std::string();
            });
        } else {
            why_ = !first.empty() ? first : "copy " + kept;
            if constexpr (board::kUpdateKind == board::UpdateKind::NwRec) {
                if (instwords::final_refusal(why_)) {
                    unlink(file.c_str());
                    unlink((file + ".sig").c_str());
                }
            }
            if (lock_ >= 0)
                ::close(std::exchange(lock_, -1));
            fprintf(stderr, "funeos: image arm %s, %s\n", file.c_str(), why_.c_str());
        }
        if constexpr (kUptCounts)
            log_event("funeos: image arm took %lld ms: saved recovery %lld, copy %lld, check %lld, "
                      "installer %lld\n",
                      ms(began, Clock::now()), ms(began, kept_at), ms(kept_at, copied), ms(copied, checked),
                      ms(checked, Clock::now()));
        done_ = true;
    });
    return true;
}

bool ImageArmer::take(std::string& why)
{
    if (!th_.joinable() || !done_.load())
        return false;
    th_.join();
    why = why_;
    return true;
}

}
