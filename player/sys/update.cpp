#include "update.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../bt/spawn.h"
#include "../core/clock.h"
#include "../core/ifaces.h"
#include "../lib/md5.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "a105upt.h"
#include "fwid.h"
#include "isoread.h"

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
    case board::UpdateKind::None:
        return UptCheck::Bad;
    }
    return UptCheck::Bad;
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
    if (sig::check_seq(s, floor) != sig::FwCheck::Ok)
        info.sign = UptSign::Older;
    else if (sig::test_key(sig::Purpose::Firmware, s.id))
        info.sign = UptSign::TestSigned;
    else
        info.sign = UptSign::Signed;
    return UptCheck::Ok;
}

static_assert(kPlslotIface == 1);

constexpr char kPlslot[] = "/usr/bin/funeos-plslot";
constexpr int64_t kPlCheckMs = 120000;

int pl_run(const std::vector<std::string>& argv, int64_t bound_ms, const std::atomic<bool>* cancel, std::string& out,
           bool& cut)
{
    int p[2];
    cut = false;
    if (pipe2(p, O_CLOEXEC) != 0)
        return -1;
    pid_t pid = spawn(argv, p[1]);
    close(p[1]);
    if (pid < 0) {
        fprintf(stderr, "funeos: %s %s not started: %s\n", argv[0].c_str(), argv[1].c_str(), strerror(errno));
        close(p[0]);
        return -1;
    }
    int64_t end = clock_ms(CLOCK_MONOTONIC) + bound_ms;
    for (;;) {
        int64_t left = end - clock_ms(CLOCK_MONOTONIC);
        if (left <= 0 || (cancel && cancel->load())) {
            cut = true;
            break;
        }
        pollfd f{p[0], POLLIN, 0};
        int r = poll(&f, 1, (int)std::min<int64_t>(left, 100));
        if (r < 0 && errno != EINTR)
            break;
        if (r <= 0)
            continue;
        char buf[512];
        ssize_t n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        out.append(buf, (size_t)n);
    }
    close(p[0]);
    if (cut)
        ::kill(-pid, SIGKILL);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    out.erase(out.find_last_of('\n') + 1);
    return cut || !WIFEXITED(st) ? -1 : WEXITSTATUS(st);
}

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
    int rc = pl_run(argv, kFwBudgetMs, cancel, out, cut);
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

UptCheck pl_check(const std::string& path, FwImage& m, const std::atomic<bool>* cancel)
{
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (int64_t)st.st_size != m.size ||
        (int64_t)st.st_mtime != m.mtime) {
        m.word = "changed";
        return UptCheck::Bad;
    }
    std::string out;
    bool cut = false;
    int rc = pl_run({kPlslot, "check", path}, kPlCheckMs, cancel, out, cut);
    if (cancel && cancel->load())
        return UptCheck::Cancelled;
    std::vector<std::string> ls = lines(out);
    FwImage c;
    bool read = !ls.empty() && fw_pl_read(ls[0], c);
    m.word = cut ? "bound" : read ? c.word : "";
    if (rc == 0 && m.word == "ok" && (c.version != m.version || c.seq != m.seq))
        m.word = "changed";
    if (rc == 0 && m.word == "ok")
        return UptCheck::Ok;
    fprintf(stderr, "funeos: %s check exit %d%s, %s\n", kPlslot, rc, cut ? " at its bound" : "",
            ls.empty() ? "no line" : ls[0].c_str());
    return UptCheck::Bad;
}

}

std::string md5_hex(const void* data, size_t n)
{
    Md5 m;
    m.update(data, n);
    return m.hex();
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
    if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab)
        return a105_check_upt(path, cancel, stamp, info, floor, env);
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
    if (m.cls == FwClass::Signed && !m.damaged) {
        UptInfo info;
        r = upt_sign(fd, path, (uint64_t)st.st_size, floor, cancel, info);
        if (r == UptCheck::Ok && info.sign == UptSign::Unsigned) {
            m.damaged = true;
            m.running = false;
            r = m.id ? UptCheck::Ok : UptCheck::Bad;
        } else if (r == UptCheck::Ok) {
            close(fd);
            return r;
        }
    }
    if (r == UptCheck::Ok)
        r = check_fd(fd, cancel);
    close(fd);
    return r;
}

FwList fw_list(const std::string& card, const char* board, uint32_t floor, const std::string& running, FwClock now,
               const std::atomic<bool>* cancel, const char* old_key)
{
    FwList L;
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
        fw_packages(L, pl_list(w, cancel, L));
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

bool FwLister::list(const std::string& card, uint32_t floor, const std::string& running)
{
    if (!begin())
        return false;
    checking_ = false;
    th_ = std::thread([this, card, floor, running] {
        lower_priority(10, true);
        list_ = fw_list(card, board::kName, floor, running, [] { return clock_ms(CLOCK_MONOTONIC); }, &cancel_);
        checked_ = cancel_.load() ? UptCheck::Cancelled : UptCheck::Ok;
        done_ = true;
    });
    return true;
}

bool FwLister::check(const std::string& card, const FwImage& m, uint32_t floor)
{
    if (!begin())
        return false;
    checking_ = true;
    img_ = m;
    th_ = std::thread([this, card, floor] {
        lower_priority(10, true);
        checked_ = img_.package ? pl_check(card + "/" + img_.name, img_, &cancel_)
                                : fw_check(card + "/" + img_.name, floor, img_, &cancel_);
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

bool UptChecker::start(const std::string& card_root, uint32_t floor, const UpdEnv* env)
{
    if (th_.joinable() && !done_.load())
        return false;
    if (th_.joinable())
        th_.join();
    done_ = false;
    cancel_ = false;
    th_ = std::thread([this, card_root, floor, env] {
        lower_priority(10, true);
        stamp_ = UptStamp{};
        info_ = UptInfo{};
        std::vector<std::string> names = recovery_pick(card_root);
        if (names.empty()) {
            result_ = UptCheck::Missing;
        } else if (names.size() > 1) {
            info_.name = names[0];
            info_.other = names[1];
            result_ = UptCheck::Other;
        } else {
            info_.name = names[0];
            result_ = check_upt(card_root + "/" + names[0], &cancel_, &stamp_, &info_, floor, env);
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

}
