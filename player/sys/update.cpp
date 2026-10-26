#include "update.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "../board/board.h"
#include "../lib/md5.h"
#include "../lib/util.h"
#include "../sig/sig.h"
#include "../ui/tokens.h"
#include "a105upt.h"

namespace fd {

namespace {

constexpr uint32_t kSector = 2048;

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool read_at(int fd, uint64_t off, void* dst, size_t n)
{
    uint8_t* d = (uint8_t*)dst;
    while (n > 0) {
        ssize_t r = pread(fd, d, n, (off_t)off);
        if (r <= 0)
            return false;
        d += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

struct Extent {
    uint32_t lba = 0, size = 0;
    bool dir = false;
};

using Dir = std::map<std::string, Extent>;

constexpr uint32_t kOtaKernelMax = 5u << 20, kOtaRootfsMax = 45u << 20, kOtaLoad = 0x80f00000;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3]; }

bool extent_md5(int fd, const Extent& e, std::string& out, const std::atomic<bool>* cancel, Md5* whole = nullptr)
{
    std::vector<uint8_t> buf(1 << 16);
    Md5 m;
    uint64_t off = (uint64_t)e.lba * kSector;
    uint32_t left = e.size;
    while (left > 0) {
        if (cancel && cancel->load())
            return false;
        size_t n = std::min<size_t>(left, buf.size());
        if (!read_at(fd, off, buf.data(), n))
            return false;
        m.update(buf.data(), n);
        if (whole)
            whole->update(buf.data(), n);
        off += n;
        left -= (uint32_t)n;
    }
    out = m.hex();
    return true;
}

bool read_dir(int fd, const Extent& at, bool joliet, Dir& out)
{
    if (at.size == 0 || at.size > (1u << 16))
        return false;
    std::vector<uint8_t> dir(at.size);
    if (!read_at(fd, (uint64_t)at.lba * kSector, dir.data(), dir.size()))
        return false;
    for (size_t i = 0; i < dir.size();) {
        uint8_t len = dir[i];
        if (len == 0) {
            i = (i / kSector + 1) * kSector;
            continue;
        }
        if (len < 34 || i + len > dir.size())
            return false;
        size_t nl = std::min<size_t>(dir[i + 32], len - 33);
        const uint8_t* n = &dir[i + 33];
        std::string name;
        if (!joliet)
            name.assign((const char*)n, nl);
        for (size_t k = 0; joliet && nl > 1 && k + 1 < nl; k += 2) {
            if (n[k] != 0 || n[k + 1] >= 0x80)
                return false;
            name += (char)n[k + 1];
        }
        size_t semi = name.find(';');
        if (semi != std::string::npos)
            name.resize(semi);
        out[name] = {le32(&dir[i + 2]), le32(&dir[i + 10]), (dir[i + 25] & 2) != 0};
        i += len;
    }
    return true;
}

bool read_text(int fd, const Dir& files, const std::string& name, std::string& out, uint32_t cap = 4096)
{
    auto f = files.find(name);
    if (f == files.end() || f->second.dir || f->second.size > cap)
        return false;
    out.assign(f->second.size, '\0');
    return read_at(fd, (uint64_t)f->second.lba * kSector, &out[0], out.size());
}

std::vector<std::string> lines(const std::string& t)
{
    std::vector<std::string> out;
    size_t a = 0;
    while (a < t.size()) {
        size_t b = t.find('\n', a);
        out.push_back(trim(std::string_view(t).substr(a, b == std::string::npos ? std::string::npos : b - a)));
        a = b == std::string::npos ? t.size() : b + 1;
    }
    return out;
}

bool hex32(const std::string& s) { return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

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

bool joliet_root(int fd, Extent& root)
{
    for (uint32_t s = 16; s < 32; s++) {
        uint8_t vd[kSector];
        if (!read_at(fd, (uint64_t)s * kSector, vd, kSector) || memcmp(vd + 1, "CD001", 5) != 0 || vd[0] == 255)
            return false;
        if (vd[0] == 2 && vd[88] == 0x25 && vd[89] == 0x2f && (vd[90] == 0x40 || vd[90] == 0x43 || vd[90] == 0x45)) {
            root = {le32(vd + 156 + 2), le32(vd + 156 + 10), true};
            return true;
        }
    }
    return false;
}

struct OtaImage {
    std::string type, name, size, md5;
};

UptCheck ota_chain(int fd, const Dir& ota, const OtaImage& img, uint32_t size, const std::atomic<bool>* cancel)
{
    std::string list;
    if (!read_text(fd, ota, "ota_md5_" + img.name + "." + img.md5, list, 1 << 16))
        return UptCheck::Bad;
    std::vector<std::string> sums;
    for (const std::string& l : lines(list))
        if (!l.empty())
            sums.push_back(l);
    Md5 whole;
    std::string pre = img.md5;
    uint64_t total = 0;
    size_t i = 0;
    for (; total < size; i++) {
        char num[8];
        snprintf(num, sizeof num, "%04zu", i);
        auto f = ota.find(img.name + "." + num + "." + pre);
        if (i >= sums.size() || i > 9999 || f == ota.end() || f->second.dir || f->second.size == 0 ||
            total + f->second.size > size)
            return UptCheck::Bad;
        if (i == 0) {
            uint8_t h[64];
            if (f->second.size < sizeof h || !read_at(fd, (uint64_t)f->second.lba * kSector, h, sizeof h))
                return UptCheck::Bad;
            bool kernel = img.type == "kernel";
            if (kernel && (be32(h) != 0x27051956 || h[28] != 5 || h[29] != 5 || h[30] != 2 || be32(h + 16) != kOtaLoad))
                return UptCheck::Bad;
            if (!kernel && memcmp(h, "hsqs", 4) != 0)
                return UptCheck::Bad;
        }
        if (!extent_md5(fd, f->second, pre, cancel, &whole))
            return cancel && cancel->load() ? UptCheck::Cancelled : UptCheck::Bad;
        if (pre != sums[i])
            return UptCheck::Bad;
        total += f->second.size;
    }
    return i == sums.size() && whole.hex() == img.md5 ? UptCheck::Ok : UptCheck::Bad;
}

UptCheck check_v1(int fd, const std::atomic<bool>* cancel)
{
    Extent root;
    Dir top, ota;
    std::string cfg, in, ver;
    if (!joliet_root(fd, root) || !read_dir(fd, root, true, top) || !read_text(fd, top, "ota_config.in", cfg))
        return UptCheck::Bad;
    for (const std::string& l : lines(cfg))
        if (l.compare(0, 16, "current_version=") == 0)
            ver = l.substr(16);
    if (ver.empty() || ver.size() > 4 || ver.find_first_not_of("0123456789") != std::string::npos)
        return UptCheck::Bad;
    auto d = top.find("ota_v" + ver);
    if (d == top.end() || !d->second.dir || !read_dir(fd, d->second, true, ota) || !ota.count("ota_v" + ver + ".ok") ||
        !read_text(fd, ota, "ota_update.in", in))
        return UptCheck::Bad;
    std::vector<OtaImage> imgs;
    bool version = false;
    for (const std::string& l : lines(in)) {
        size_t eq = l.find('=');
        if (l.empty() || eq == std::string::npos)
            continue;
        std::string k = l.substr(0, eq), v = l.substr(eq + 1);
        if (k == "ota_version") {
            if (version || v != ver)
                return UptCheck::Bad;
            version = true;
        } else if (k == "img_type") {
            imgs.push_back({v});
        } else if (k == "img_name" || k == "img_size" || k == "img_md5") {
            if (imgs.empty())
                return UptCheck::Bad;
            OtaImage& m = imgs.back();
            std::string& slot = k == "img_name" ? m.name : k == "img_size" ? m.size : m.md5;
            if (!slot.empty())
                return UptCheck::Bad;
            slot = v;
        }
    }
    int kernels = 0, rootfs = 0;
    std::vector<uint32_t> sizes;
    for (const OtaImage& m : imgs) {
        bool kernel = m.type == "kernel";
        if (!kernel && m.type != "rootfs")
            return UptCheck::Bad;
        (kernel ? kernels : rootfs)++;
        if (m.name.empty() || m.name.find('/') != std::string::npos || !hex32(m.md5) || m.size.empty() ||
            m.size.size() > 9 || m.size.find_first_not_of("0123456789") != std::string::npos)
            return UptCheck::Bad;
        uint32_t size = (uint32_t)std::stoul(m.size);
        if (size == 0 || size > (kernel ? kOtaKernelMax : kOtaRootfsMax))
            return UptCheck::Bad;
        sizes.push_back(size);
    }
    if (!version || kernels != 1 || rootfs != 1)
        return UptCheck::Bad;
    for (size_t i = 0; i < imgs.size(); i++) {
        UptCheck r = ota_chain(fd, ota, imgs[i], sizes[i], cancel);
        if (r != UptCheck::Ok)
            return r;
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
        return UptCheck::Bad;
    }
    return UptCheck::Bad;
}

UptCheck upt_sign(int fd, const std::string& path, uint64_t size, uint32_t floor, const std::atomic<bool>* cancel,
                  UptInfo& info)
{
    info.sign = UptSign::Unsigned;
    info.version.clear();
    sig::Sha256 h;
    std::vector<uint8_t> buf(64u << 10);
    for (uint64_t at = 0; at < size;) {
        if (cancel && cancel->load())
            return UptCheck::Cancelled;
        ssize_t r = pread(fd, buf.data(), buf.size(), (off_t)at);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return UptCheck::Bad;
        h.add(buf.data(), (size_t)r);
        at += (uint64_t)r;
    }
    uint8_t sum[sig::kShaLen];
    h.end(sum);
    int sfd = ::open((path + ".sig").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (sfd < 0)
        return UptCheck::Ok;
    struct stat st;
    std::vector<uint8_t> b(sig::kFwStatementMax + 1);
    ssize_t n = fstat(sfd, &st) == 0 && S_ISREG(st.st_mode) ? read(sfd, b.data(), b.size()) : -1;
    close(sfd);
    sig::FwStatement s;
    if (n <= 0 || !sig::parse_fw(b.data(), (size_t)n, s) || sig::check_fw(s, board::kName, size) != sig::FwCheck::Ok ||
        sig::verify_fw(s) != sig::FwCheck::Ok || memcmp(s.sha, sum, sizeof sum) != 0)
        return UptCheck::Ok;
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

int update_battery_min() { return tok::update_batteryMin >> 16; }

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
                   uint32_t floor)
{
    if constexpr (board::kUpdateKind == board::UpdateKind::A105Ab)
        return a105_check_upt(path, cancel, stamp, info, floor);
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

UptChecker::~UptChecker() { stop(); }

void UptChecker::stop()
{
    cancel_ = true;
    if (th_.joinable())
        th_.join();
}

bool UptChecker::start(const std::string& card_root, uint32_t floor)
{
    if (th_.joinable() && !done_.load())
        return false;
    if (th_.joinable())
        th_.join();
    done_ = false;
    cancel_ = false;
    th_ = std::thread([this, card_root, floor] {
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
            result_ = check_upt(card_root + "/" + names[0], &cancel_, &stamp_, &info_, floor);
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
