#include "update.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../core/clock.h"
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
        checked_ = fw_check(card + "/" + img_.name, floor, img_, &cancel_);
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
