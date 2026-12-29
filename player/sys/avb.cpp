#include "avb.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

#include "../lib/instwords.h"
#include "../lib/md5.h"
#include "../sig/sig.h"
#include "mbedtls/sha1.h"

namespace fd {

namespace {

constexpr size_t kHeader = 256, kDescHead = 16, kSha1Len = 20, kCmdText = 24, kDmBuf = 16384;
constexpr uint32_t kBlockMin = 512, kBlockMax = 65536, kFecRoots = 2;
constexpr uint64_t kTagTree = 1, kTagHash = 2, kTagCmdline = 3, kTagChain = 4;
constexpr uint32_t kLoopFlags = LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR | LO_FLAGS_DIRECT_IO;
constexpr const char* kRelockName = "funeos-relock-";
constexpr const char* kUuid = "PARTUUID=$(ANDROID_SYSTEM_PARTUUID)";
static_assert(kCopyChunk % kBlockMax == 0, "a scan chunk holds whole blocks");

struct Layout {
    uint64_t tag;
    size_t fixed, size, alg, lens;
};

constexpr Layout kTree = {kTagTree, 180, 20, 72, 104};
constexpr Layout kHash = {kTagHash, 132, 16, 24, 56};

struct Desc {
    uint64_t tag = 0, at = 0;
    bool cut = false;
    std::string name, alg, salt, digest, text;
    uint64_t image_size = 0, tree_offset = 0, tree_size = 0, fec_offset = 0, fec_size = 0;
    uint32_t version = 0, data_block = 0, hash_block = 0, fec_roots = 0, flags = 0;
};

struct Levels {
    bool sha1 = false;
    size_t ds = 0, step = 1;
    uint64_t have = 0, blocks = 0, total = 0;
    std::vector<uint64_t> sizes;
};

struct Leaves {
    bool compared = false;
    uint64_t nonzero = 0;
};

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

std::string parse(const uint8_t* h, std::vector<Desc>& all)
{
    if (memcmp(h, "AVB0", 4) != 0)
        return "vbmeta has no AVB0 magic";
    uint64_t auth = be64(h + 12), aux = be64(h + 20);
    if (auth > kAvbHead || aux > kAvbHead || kHeader + auth + aux > kAvbHead)
        return "vbmeta blocks past " + std::to_string(kAvbHead) + " bytes";
    uint64_t off = be64(h + 96), size = be64(h + 104);
    if (off > aux || size > aux - off)
        return "vbmeta descriptors past the auxiliary block";
    const uint8_t* x = h + kHeader + auth + off;
    for (uint64_t at = 0; at < size;) {
        if (size - at < kDescHead)
            return "vbmeta descriptor at " + std::to_string(at) + " cut";
        const uint8_t* d = x + at;
        uint64_t tag = be64(d), follow = be64(d + 8);
        if (follow > size - at - kDescHead || follow % 8)
            return "vbmeta descriptor at " + std::to_string(at) + " past the descriptors";
        uint64_t n = kDescHead + follow;
        Desc e;
        e.tag = tag;
        e.at = at;
        const Layout* l = tag == kTree.tag ? &kTree : tag == kHash.tag ? &kHash : nullptr;
        if (l) {
            if (n < l->fixed)
                return "vbmeta descriptor at " + std::to_string(at) + " shorter than its fields";
            uint64_t nl = be32(d + l->lens), sl = be32(d + l->lens + 4), dl = be32(d + l->lens + 8);
            if (nl + sl + dl > n - l->fixed)
                return "vbmeta descriptor at " + std::to_string(at) + " name, salt or digest past its end";
            const char* p = (const char*)d + l->fixed;
            e.name.assign(p, nl);
            e.alg.assign((const char*)d + l->alg, strnlen((const char*)d + l->alg, 32));
            e.image_size = be64(d + l->size);
            e.flags = be32(d + l->lens + 12);
            if (l == &kTree) {
                e.version = be32(d + 16);
                e.tree_offset = be64(d + 28);
                e.tree_size = be64(d + 36);
                e.data_block = be32(d + 44);
                e.hash_block = be32(d + 48);
                e.fec_roots = be32(d + 52);
                e.fec_offset = be64(d + 56);
                e.fec_size = be64(d + 64);
            }
            e.salt.assign(p + nl, sl);
            e.digest.assign(p + nl + sl, dl);
        } else if (tag == kTagCmdline) {
            e.cut = n < kCmdText || be32(d + 20) > n - kCmdText;
            if (!e.cut) {
                e.flags = be32(d + 16);
                e.text.assign((const char*)d + kCmdText, be32(d + 20));
            }
        }
        all.push_back(e);
        at += n;
    }
    return "";
}

const Desc* find(const std::vector<Desc>& all, uint64_t tag, const std::string& name)
{
    for (const Desc& d : all)
        if (d.tag == tag && d.name == name)
            return &d;
    return nullptr;
}

bool digest(bool sha1, const std::string& salt, const uint8_t* d, size_t n, size_t block, uint8_t* out)
{
    static const uint8_t zero[kBlockMax] = {};
    if (!sha1) {
        sig::Sha256 h;
        h.add(salt.data(), salt.size());
        h.add(d, n);
        h.add(zero, block - n);
        h.end(out);
        return true;
    }
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    bool ok = mbedtls_sha1_starts(&c) == 0 &&
              mbedtls_sha1_update(&c, (const uint8_t*)salt.data(), salt.size()) == 0 &&
              mbedtls_sha1_update(&c, d, n) == 0 && mbedtls_sha1_update(&c, zero, block - n) == 0 &&
              mbedtls_sha1_finish(&c, out) == 0;
    mbedtls_sha1_free(&c);
    return ok;
}

std::string tree_layout(const std::string& path, const Desc& t, const MiscIo& io, Levels& v)
{
    v.sha1 = t.alg == "sha1";
    v.ds = v.sha1 ? kSha1Len : sig::kShaLen;
    while (v.step < v.ds)
        v.step <<= 1;
    uint32_t bs = t.data_block;
    if (t.version != 1)
        return "verity version " + std::to_string(t.version);
    if (!v.sha1 && t.alg != "sha256")
        return "hash " + t.alg;
    if (bs != t.hash_block || bs < kBlockMin || bs > kBlockMax || (bs & (bs - 1)))
        return "blocks " + std::to_string(t.data_block) + " and " + std::to_string(t.hash_block);
    if (t.digest.size() != v.ds)
        return "root digest of " + std::to_string(t.digest.size()) + " bytes";
    if (!block_size(path, v.have, io))
        return "no size";
    if (t.image_size <= bs)
        return "data of " + std::to_string(t.image_size) + " bytes, one block or less";
    if (t.image_size > v.have)
        return std::to_string(v.have) + " bytes, the descriptor has " + std::to_string(t.image_size);
    if (t.image_size % bs)
        return "data of " + std::to_string(t.image_size) + " bytes, not whole blocks";
    v.blocks = t.image_size / bs;
    for (uint64_t n = v.blocks;; n = v.sizes.back() / bs) {
        v.sizes.push_back((n * v.step + bs - 1) / bs * bs);
        v.total += v.sizes.back();
        if (v.sizes.back() <= bs)
            break;
    }
    if (t.tree_offset != t.image_size)
        return "tree at " + std::to_string(t.tree_offset) + ", data ends at " + std::to_string(t.image_size);
    if (t.tree_size != v.total)
        return "tree of " + std::to_string(t.tree_size) + " bytes, the levels need " + std::to_string(v.total);
    if (t.tree_size > v.have - t.tree_offset)
        return std::to_string(v.have) + " bytes, the tree ends at " + std::to_string(t.tree_offset) + " + " +
               std::to_string(t.tree_size);
    return "";
}

std::string tree_check(const std::string& path, const Desc& t, const MiscIo& io, volatile sig_atomic_t* stop,
                       Leaves* out = nullptr, uint64_t bytes = 0, const AvbFeed& feed = {})
{
    Levels v;
    std::string why = tree_layout(path, t, io, v);
    if (why.empty() && feed && bytes < t.tree_offset + t.tree_size)
        why = std::to_string(bytes) + " bytes, the tree ends at " + std::to_string(t.tree_offset) + " + " +
              std::to_string(t.tree_size);
    if (!why.empty())
        return why;
    uint32_t bs = t.data_block;
    auto halted = [stop] { return stop && *stop; };
    std::vector<uint8_t> tree;
    tree.reserve((size_t)v.total);
    auto keep = [&](const uint8_t* d, size_t n) {
        tree.insert(tree.end(), d, d + n);
        return !halted();
    };
    AbError r = block_scan(path, t.tree_offset, t.tree_size, keep, io);
    if (halted())
        return "stopped";
    if (r != AbError::Ok)
        return "unreadable";
    std::vector<uint64_t> at(v.sizes.size());
    for (size_t i = 0, end = (size_t)v.total; i < v.sizes.size(); i++) {
        end -= (size_t)v.sizes[i];
        at[i] = end;
    }
    uint8_t h[sig::kShaLen] = {}, zero[sig::kShaLen] = {};
    if (!digest(v.sha1, t.salt, tree.data() + at.back(), bs, bs, h))
        return "hash failed";
    if (memcmp(h, t.digest.data(), v.ds) != 0)
        return "tree differs";
    for (size_t i = v.sizes.size() - 1; i > 0; i--)
        for (uint64_t j = 0; j < v.sizes[i - 1] / bs; j++) {
            if (!digest(v.sha1, t.salt, tree.data() + at[i - 1] + j * bs, bs, bs, h))
                return "hash failed";
            if (memcmp(h, tree.data() + at[i] + j * v.step, v.ds) != 0)
                return "tree differs";
        }
    if (!digest(v.sha1, t.salt, tree.data(), 0, bs, zero))
        return "hash failed";
    uint64_t k = 0, nonzero = 0;
    bool hashed = true, same = true;
    auto leaf = [&](const uint8_t* d, size_t n) {
        if (feed && !feed(d, n))
            return false;
        for (size_t o = 0; o < n; o += bs, k++) {
            if (k >= v.blocks)
                return false;
            if (!digest(v.sha1, t.salt, d + o, std::min<size_t>(bs, n - o), bs, h)) {
                hashed = false;
                return false;
            }
            const uint8_t* l = tree.data() + at[0] + k * v.step;
            if (memcmp(l, zero, v.ds) == 0)
                nonzero += memcmp(h, zero, v.ds) != 0;
            else
                same = same && memcmp(l, h, v.ds) == 0;
        }
        return !halted();
    };
    r = block_scan(path, 0, t.image_size, leaf, io);
    if (halted())
        return "stopped";
    if (r != AbError::Ok)
        return hashed ? "unreadable" : "hash failed";
    if (k != v.blocks)
        return "unreadable";
    if (out) {
        out->compared = true;
        out->nonzero = nonzero;
    }
    uint64_t end = t.tree_offset + t.tree_size;
    if (same && feed &&
        (!feed(tree.data(), tree.size()) ||
         (bytes > end && block_scan(path, end, bytes - end, feed, io) != AbError::Ok)))
        return halted() ? "stopped" : "unreadable";
    return same ? "ok" : "differs";
}

std::string hash_check(const std::string& path, const Desc& t, const MiscIo& io)
{
    uint64_t have = 0;
    if (t.alg != "sha256")
        return "hash " + t.alg;
    if (t.digest.size() != sig::kShaLen)
        return "digest of " + std::to_string(t.digest.size()) + " bytes";
    if (!block_size(path, have, io))
        return "no size";
    if (t.image_size > have)
        return std::to_string(have) + " bytes, the descriptor has " + std::to_string(t.image_size);
    sig::Sha256 h;
    h.add(t.salt.data(), t.salt.size());
    auto add = [&h](const uint8_t* d, size_t n) {
        h.add(d, n);
        return true;
    };
    if (block_scan(path, 0, t.image_size, add, io) != AbError::Ok)
        return "unreadable";
    uint8_t got[sig::kShaLen];
    h.end(got);
    return memcmp(got, t.digest.data(), sig::kShaLen) == 0 ? "ok" : "differs";
}

std::string read_head(const std::string& path, const MiscIo& io, uint8_t* head)
{
    uint64_t size = 0, got = 0;
    auto take = [&](const uint8_t* d, size_t n) {
        memcpy(head + got, d, n);
        got += n;
        return true;
    };
    if (!block_size(path, size, io))
        return "vbmeta has no size";
    if (size < kAvbHead)
        return "vbmeta " + std::to_string(size) + " bytes";
    if (block_scan(path, 0, kAvbHead, take, io) != AbError::Ok)
        return "vbmeta unreadable";
    return "";
}

std::string head_md5(const uint8_t* head)
{
    Md5 m;
    m.update(head, kAvbHead);
    return m.hex();
}

std::string hex(const std::string& s)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : s) {
        out += kDigits[c >> 4];
        out += kDigits[c & 15];
    }
    return out;
}

std::string relock_guard(const std::vector<Desc>& all)
{
    static const char* const kParts[] = {"boot", "dtbo", "system", "vendor"};
    int seen[4] = {};
    std::vector<uint32_t> lines;
    for (const Desc& d : all) {
        std::string at = std::to_string(d.at);
        if (d.tag == kTagCmdline) {
            if (d.cut)
                return "vbmeta descriptor at " + at + " text past its end";
            lines.push_back(d.flags);
            continue;
        }
        if (d.tag == kTagChain)
            return "vbmeta chain descriptor at " + at;
        if (d.tag != kTagTree && d.tag != kTagHash) {
            if (d.tag)
                return "vbmeta descriptor at " + at + " tag " + std::to_string(d.tag);
            continue;
        }
        std::string kind = d.tag == kTagTree ? "hashtree" : "hash";
        int i = d.tag == kTagHash ? 0 : 2, last = i + 2;
        while (i < last && d.name != kParts[i])
            i++;
        if (i == last)
            return "vbmeta " + kind + " descriptor at " + at + " for another part";
        if (seen[i]++)
            return "vbmeta " + kind + " for " + kParts[i] + " twice";
        if (d.flags)
            return "vbmeta " + kind + " for " + kParts[i] + " with flags " + std::to_string(d.flags);
    }
    for (int i = 0; i < 4; i++)
        if (!seen[i])
            return std::string("vbmeta has no ") + (i < 2 ? "hash" : "hashtree") + " for " + kParts[i];
    if (lines.size() != 2)
        return "vbmeta has " + std::to_string(lines.size()) + " kernel cmdlines";
    if (std::min(lines[0], lines[1]) != 1 || std::max(lines[0], lines[1]) != 2)
        return "vbmeta kernel cmdlines with flags " + std::to_string(lines[0]) + " and " + std::to_string(lines[1]);
    return "";
}

std::string fec_layout(const Desc& t, uint64_t have)
{
    uint64_t end = t.tree_offset + t.tree_size;
    if (t.fec_roots != kFecRoots)
        return "fec of " + std::to_string(t.fec_roots) + " roots";
    if (t.fec_offset != end)
        return "fec at " + std::to_string(t.fec_offset) + ", the tree ends at " + std::to_string(end);
    if (t.fec_size > have - t.fec_offset)
        return std::to_string(have) + " bytes, fec ends at " + std::to_string(t.fec_offset) + " + " +
               std::to_string(t.fec_size);
    return "";
}

std::string verity_head(const Desc& t, const std::string& dev)
{
    return "1 " + dev + " " + dev + " " + std::to_string(t.data_block) + " " + std::to_string(t.hash_block) + " " +
           std::to_string(t.image_size / t.data_block) + " " + std::to_string(t.image_size / t.hash_block) + " " +
           t.alg + " " + hex(t.digest) + " " + hex(t.salt);
}

std::string fec_words(const Desc& t, const std::string& dev)
{
    std::string at = std::to_string(t.fec_offset / t.data_block);
    return "use_fec_from_device " + dev + " fec_roots " + std::to_string(t.fec_roots) + " fec_blocks " + at +
           " fec_start " + at;
}

std::string line_check(const std::vector<Desc>& all, const Desc& t)
{
    std::string want = "dm=\"1 vroot none ro 1,0 " + std::to_string(t.image_size / 512) + " verity " +
                       verity_head(t, kUuid) + " 10 $(ANDROID_VERITY_MODE) ignore_zero_blocks " + fec_words(t, kUuid) +
                       "\" root=/dev/dm-0";
    const Desc *on = nullptr, *off = nullptr;
    for (const Desc& d : all) {
        if (d.tag != kTagCmdline)
            continue;
        if (d.flags == 1)
            on = &d;
        else
            off = &d;
    }
    if (!on || on->text.find("dm=") == std::string::npos)
        return "no verity line";
    if (on->text != want || !off || off->text != std::string("root=") + kUuid)
        return "verity line differs";
    return "";
}

std::string part_word(const std::string& why)
{
    for (const char* w : {"stopped", "unreadable", "hash failed", "no size"})
        if (why == w)
            return "unread " + why;
    return why;
}

dm_ioctl* dm_head(char* b, size_t n, const std::string& name, uint32_t flags)
{
    memset(b, 0, n);
    dm_ioctl* d = (dm_ioctl*)b;
    d->version[0] = 4;
    d->data_size = (uint32_t)n;
    d->data_start = sizeof(dm_ioctl);
    d->flags = flags;
    memcpy(d->name, name.data(), std::min(name.size(), sizeof(d->name) - 1));
    return d;
}

int dm_cmd(int ctl, unsigned long cmd, const std::string& name, uint64_t* dev = nullptr)
{
    alignas(8) char b[sizeof(dm_ioctl)];
    dm_ioctl* d = dm_head(b, sizeof(b), name, 0);
    if (ioctl(ctl, cmd, d) != 0)
        return errno;
    if (dev)
        *dev = d->dev;
    return 0;
}

int dm_load(int ctl, const std::string& name, uint64_t sectors, const std::string& params)
{
    alignas(8) char b[kDmBuf];
    size_t spec = sizeof(dm_ioctl), text = spec + sizeof(dm_target_spec), end = (text + params.size() + 8) / 8 * 8;
    if (end > sizeof(b))
        return E2BIG;
    dm_ioctl* d = dm_head(b, end, name, DM_READONLY_FLAG);
    d->target_count = 1;
    dm_target_spec* s = (dm_target_spec*)(b + spec);
    s->length = sectors;
    s->next = (uint32_t)(end - spec);
    memcpy(s->target_type, "verity", 7);
    memcpy(b + text, params.c_str(), params.size() + 1);
    return ioctl(ctl, DM_TABLE_LOAD, d) == 0 ? 0 : errno;
}

struct DmTarget {
    uint32_t count = 0;
    uint64_t start = 0, length = 0;
    std::string type, text;
};

int dm_status(int ctl, const std::string& name, uint32_t flags, DmTarget& out)
{
    alignas(8) char b[kDmBuf];
    dm_ioctl* d = dm_head(b, sizeof(b), name, flags);
    if (ioctl(ctl, DM_TABLE_STATUS, d) != 0)
        return errno;
    out = DmTarget{};
    out.count = d->target_count;
    size_t at = d->data_start, end = std::min<size_t>(d->data_size, sizeof(b));
    if (out.count != 1 || (d->flags & DM_BUFFER_FULL_FLAG) || at < sizeof(dm_ioctl) ||
        at + sizeof(dm_target_spec) >= end)
        return 0;
    const dm_target_spec* s = (const dm_target_spec*)(b + at);
    const char* t = (const char*)(s + 1);
    out.start = s->sector_start;
    out.length = s->length;
    out.type.assign(s->target_type, strnlen(s->target_type, sizeof(s->target_type)));
    out.text.assign(t, strnlen(t, end - at - sizeof(dm_target_spec)));
    return 0;
}

int loop_clear(int f)
{
    loop_info64 li{};
    if (ioctl(f, LOOP_CLR_FD, 0UL) != 0)
        return errno;
    return ioctl(f, LOOP_GET_STATUS64, &li) != 0 && errno == ENXIO ? 0 : -1;
}

std::string relock_clean(int ctl)
{
    alignas(8) char b[kDmBuf];
    dm_ioctl* d = dm_head(b, sizeof(b), "", 0);
    if (ioctl(ctl, DM_LIST_DEVICES, d) != 0)
        return std::string("DM_LIST_DEVICES ") + strerror(errno);
    if (d->flags & DM_BUFFER_FULL_FLAG)
        return "DM_LIST_DEVICES buffer full";
    std::vector<std::string> names;
    size_t end = std::min<size_t>(d->data_size, sizeof(b)), name_at = offsetof(dm_name_list, name);
    for (size_t at = d->data_start; at >= sizeof(dm_ioctl) && at + name_at < end;) {
        const dm_name_list* l = (const dm_name_list*)(b + at);
        if (!l->dev)
            break;
        std::string name(l->name, strnlen(l->name, end - at - name_at));
        if (name.rfind(kRelockName, 0) == 0)
            names.push_back(name);
        if (!l->next)
            break;
        at += l->next;
    }
    for (const std::string& n : names)
        if (dm_cmd(ctl, DM_DEV_REMOVE, n) != 0)
            return "left " + n;
    std::string why;
    DIR* dir = opendir("/sys/block");
    for (dirent* e = dir ? readdir(dir) : nullptr; e && why.empty(); e = readdir(dir)) {
        std::string n = e->d_name;
        if (n.rfind("loop", 0) != 0)
            continue;
        std::string back = read_text("/sys/block/" + n + "/loop/backing_file");
        if (back.empty())
            continue;
        bool ours = back.rfind("/dev/mmcblk2p", 0) == 0;
        int f = open(("/dev/" + n).c_str(), O_RDONLY | O_CLOEXEC);
        loop_info64 li{};
        if (f >= 0 && ioctl(f, LOOP_GET_STATUS64, &li) == 0)
            ours = ours || strncmp((const char*)li.lo_file_name, kRelockName, strlen(kRelockName)) == 0;
        if (ours && (f < 0 || loop_clear(f) != 0))
            why = "left " + n;
        if (f >= 0)
            close(f);
    }
    if (dir)
        closedir(dir);
    return why;
}

std::string kernel_pass(int ctl, const std::string& part, const std::string& path, const Desc& t, bool system,
                        volatile sig_atomic_t* stop)
{
    if (stop && *stop)
        return "unread stopped";
    std::string name = kRelockName + part;
    int src = -1, loop = -1, node = -1;
    bool bound = false, made = false;
    auto err = [](const char* what, int e) { return std::string("unread ") + what + " " + strerror(e); };
    auto run = [&]() -> std::string {
        struct stat ss {}, ls {}, ns {};
        uint64_t size = 0, lsize = 0, dev = 0;
        src = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (src < 0)
            return err("open", errno);
        if (fstat(src, &ss) != 0)
            return err("fstat", errno);
        if (!block_size(path, size))
            return "unread no size";
        int lc = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
        int n = lc >= 0 ? ioctl(lc, LOOP_CTL_GET_FREE) : -1;
        if (lc >= 0)
            close(lc);
        if (n >= 0)
            loop = open(("/dev/loop" + std::to_string(n)).c_str(), O_RDONLY | O_CLOEXEC);
        if (loop < 0)
            return "unread no loop";
        if (ioctl(loop, LOOP_SET_FD, (unsigned long)src) != 0)
            return err("LOOP_SET_FD", errno);
        bound = true;
        loop_info64 li{};
        li.lo_flags = LO_FLAGS_AUTOCLEAR;
        memcpy(li.lo_file_name, name.data(), std::min<size_t>(name.size(), LO_NAME_SIZE - 1));
        if (ioctl(loop, LOOP_SET_STATUS64, &li) != 0)
            return err("LOOP_SET_STATUS64", errno);
        if (ioctl(loop, LOOP_SET_DIRECT_IO, 1UL) != 0)
            return err("LOOP_SET_DIRECT_IO", errno);
        li = loop_info64{};
        if (ioctl(loop, LOOP_GET_STATUS64, &li) != 0)
            return err("LOOP_GET_STATUS64", errno);
        const char* back = li.lo_number != (uint32_t)n  ? "number"
                           : li.lo_offset                ? "offset"
                           : li.lo_sizelimit             ? "size limit"
                           : li.lo_flags != kLoopFlags   ? "flags"
                           : li.lo_device != ss.st_dev   ? "device"
                           : li.lo_inode != ss.st_ino    ? "inode"
                           : li.lo_rdevice != ss.st_rdev ? "rdevice"
                                                         : nullptr;
        if (!back && (ioctl(loop, BLKGETSIZE64, &lsize) != 0 || lsize != size))
            back = "size";
        if (back)
            return std::string("unread loop reads back ") + back;
        if (fstat(loop, &ls) != 0)
            return err("fstat", errno);
        std::string d = std::to_string(major(ls.st_rdev)) + ":" + std::to_string(minor(ls.st_rdev));
        int e = dm_cmd(ctl, DM_DEV_CREATE, name, &dev);
        if (e)
            return err("DM_DEV_CREATE", e);
        made = true;
        std::string fec = fec_words(t, d);
        std::string table =
            verity_head(t, d) + (system ? " 9 ignore_zero_blocks " + fec : " 9 " + fec + " ignore_zero_blocks");
        e = dm_load(ctl, name, t.image_size / 512, table);
        if (e)
            return err("DM_TABLE_LOAD", e);
        e = dm_cmd(ctl, DM_DEV_SUSPEND, name);
        if (e)
            return err("DM_DEV_SUSPEND", e);
        DmTarget g;
        e = dm_status(ctl, name, DM_STATUS_TABLE_FLAG, g);
        if (e)
            return err("DM_TABLE_STATUS", e);
        std::string at = std::to_string(t.fec_offset / t.data_block);
        std::string want = verity_head(t, d) + " 9 ignore_zero_blocks use_fec_from_device " + d + " fec_blocks " + at +
                           " fec_start " + at + " fec_roots " + std::to_string(t.fec_roots);
        if (g.count != 1)
            return "unread table reads back " + std::to_string(g.count) + " targets";
        if (g.start || g.length != t.image_size / 512 || g.type != "verity" || g.text != want)
            return "unread table reads back " + std::to_string(g.start) + " " + std::to_string(g.length) + " " +
                   g.type + " " + g.text;
        std::string dm = "/dev/dm-" + std::to_string(minor(dev));
        node = open(dm.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECT);
        if (node < 0 || fstat(node, &ns) != 0 || !S_ISBLK(ns.st_mode) || ns.st_rdev != dev)
            return "unread no node";
        uint64_t done = 0;
        auto count = [&](const uint8_t*, size_t k) {
            done += k;
            return !(stop && *stop);
        };
        AbError r = scan(node, 0, t.image_size, {}, count);
        if (stop && *stop)
            return "unread stopped";
        if (r != AbError::Ok)
            return "unreadable at " + std::to_string(done);
        e = dm_status(ctl, name, 0, g);
        if (e)
            return err("DM_TABLE_STATUS", e);
        if (g.count != 1 || g.text.empty())
            return "unread status reads back " + std::to_string(g.count) + " targets";
        return g.text == "V" ? "ok" : "status " + g.text;
    };
    std::string word = run(), end;
    if (node >= 0)
        close(node);
    int e = made ? dm_cmd(ctl, DM_DEV_REMOVE, name) : 0;
    if (e)
        end = err("DM_DEV_REMOVE", e);
    e = bound ? loop_clear(loop) : 0;
    if (e && end.empty())
        end = e < 0 ? "unread LOOP_CLR_FD left bound" : err("LOOP_CLR_FD", e);
    if (loop >= 0)
        close(loop);
    if (src >= 0)
        close(src);
    return word == "ok" && !end.empty() ? end : word;
}

int say_all(const AvbRelock& r, const AvbSay& say, const std::string& word)
{
    for (const std::string& p : r.parts)
        say(instwords::kAvb + p + " " + word);
    return 1;
}

int relock_parts(const AvbRelock& r, int ctl, const AvbSay& say, volatile sig_atomic_t* stop)
{
    std::string why = ctl >= 0 ? relock_clean(ctl) : "";
    if (!why.empty())
        return say_all(r, say, "unread " + why);
    uint8_t head[kAvbHead] = {};
    why = read_head(r.vbmeta, r.io, head);
    if (!why.empty())
        return say_all(r, say, "unread " + why);
    std::string md5 = head_md5(head);
    if (!r.vbmeta_md5.empty() && md5 != r.vbmeta_md5)
        return say_all(r, say, "vbmeta md5 " + md5 + ", the row has " + r.vbmeta_md5);
    say(r.model.empty() ? instwords::kAvbNoAnchor : instwords::avb_model(r.model, r.slot.empty() ? "none" : r.slot));
    say(instwords::kAvbVbmeta + md5);
    std::vector<Desc> all;
    why = parse(head, all);
    if (why.empty() && be32(head + 120))
        why = "vbmeta flags " + std::to_string(be32(head + 120));
    if (why.empty())
        why = relock_guard(all);
    if (!why.empty())
        return say_all(r, say, why);
    int rc = 0;
    for (size_t i = 0; i < r.parts.size(); i++) {
        const std::string& p = r.parts[i];
        bool tree = p == "system" || p == "vendor";
        const Desc* d = find(all, tree ? kTagTree : kTagHash, p);
        if (stop && *stop) {
            say(instwords::kAvb + p + " unread stopped");
            rc = 1;
            continue;
        }
        if (!tree) {
            std::string w = part_word(d ? hash_check(r.paths[i], *d, r.io) : "no " + p + " hash in vbmeta");
            say(instwords::kAvb + p + " " + w);
            rc |= w != "ok";
            continue;
        }
        Levels v;
        why = d ? tree_layout(r.paths[i], *d, r.io, v) : "no " + p + " hashtree in vbmeta";
        if (why.empty())
            why = fec_layout(*d, v.have);
        if (why.empty() && p == "system")
            why = line_check(all, *d);
        bool held = why.empty();
        Leaves leaves;
        if (held)
            why = tree_check(r.paths[i], *d, r.io, stop, &leaves);
        std::string w = part_word(why), k;
        say(instwords::kAvb + p + " " + w);
        if (leaves.compared)
            say(instwords::kAvbZero + p + " " + std::to_string(leaves.nonzero));
        if (held) {
            k = !r.kernel || w != "ok" ? "none"
                : ctl < 0              ? "unread no control"
                                       : kernel_pass(ctl, p, r.paths[i], *d, p == "system", stop);
            say(instwords::kAvbKernel + p + " " + k);
        }
        rc |= w != "ok" || (held && k != "ok" && k != "none");
    }
    return rc;
}

}

AvbParts avb_check(const std::string& vbmeta, const std::string& vbmeta_md5, const std::string& vendor,
                   const std::string& dtbo, const MiscIo& io, volatile sig_atomic_t* stop, uint64_t bytes,
                   const AvbFeed& feed)
{
    auto both = [&dtbo](const std::string& why) { return AvbParts{why, dtbo.empty() ? "" : why}; };
    uint8_t head[kAvbHead] = {};
    std::string why = read_head(vbmeta, io, head);
    if (!why.empty())
        return both(why);
    if (!vbmeta_md5.empty()) {
        std::string got = head_md5(head);
        if (got != vbmeta_md5)
            return both("vbmeta md5 " + got + ", the row has " + vbmeta_md5);
    }
    std::vector<Desc> all;
    why = parse(head, all);
    if (!why.empty())
        return both(why);
    const Desc *tree = find(all, kTagTree, "vendor"), *hash = find(all, kTagHash, "dtbo");
    AvbParts out;
    out.vendor = tree ? tree_check(vendor, *tree, io, stop, nullptr, bytes, feed) : "no vendor hashtree in vbmeta";
    if (!dtbo.empty())
        out.dtbo = hash ? hash_check(dtbo, *hash, io) : "no dtbo hash in vbmeta";
    return out;
}

AvbParts stock_avb(const StockCopyIo& c, bool dtbo, uint64_t bytes, const AvbFeed& feed)
{
    static const char* const kNames[] = {"vbmeta", "vendor", "dtbo"};
    int f = -1;
    std::string model, path[3];
    StockRows rows;
    std::string why = stock_source(c, f, model, rows);
    if (why.empty() && (rows.vbmeta_md5.empty() || rows.vbmeta_bytes != kAvbHead))
        why = "no relock vbmeta row of " + std::to_string(kAvbHead) + " bytes for " + model;
    for (int i = 0; i < 2 && why.empty(); i++) {
        std::string name = kNames[i] + slot_suffix(1 - f);
        path[i] = block_path(name, c.sys_block, c.dev_dir);
        if (path[i].empty())
            why = name + " not one partition on mmcblk2";
    }
    std::string dtbo_name = kNames[2] + slot_suffix(1 - f);
    if (why.empty() && dtbo)
        path[2] = block_path(dtbo_name, c.sys_block, c.dev_dir);
    AvbParts out = why.empty() ? avb_check(path[0], rows.vbmeta_md5, path[1], path[2], c.io, c.stop, bytes, feed)
                               : AvbParts{why, dtbo ? why : ""};
    if (why.empty() && dtbo && path[2].empty())
        out.dtbo = dtbo_name + " not one partition on mmcblk2";
    out.model = model;
    if (f >= 0)
        out.slot = std::string(1, (char)('a' + 1 - f));
    return out;
}

AvbRelock relock_unit(const StockCopyIo& c, const std::vector<std::string>& parts)
{
    AvbRelock r;
    r.parts = parts;
    r.io = c.io;
    r.kernel = true;
    int f = -1;
    StockRows rows;
    r.why = stock_source(c, f, r.model, rows);
    if (r.why.empty() && (rows.vbmeta_md5.empty() || rows.vbmeta_bytes != kAvbHead))
        r.why = "no relock vbmeta row of " + std::to_string(kAvbHead) + " bytes for " + r.model;
    std::string s = slot_suffix(1 - f);
    if (r.why.empty())
        r.vbmeta = block_path("vbmeta" + s, c.sys_block, c.dev_dir);
    if (r.why.empty() && r.vbmeta.empty())
        r.why = "vbmeta" + s + " not one partition on mmcblk2";
    for (const std::string& p : parts) {
        r.paths.push_back(r.why.empty() ? block_path(p + s, c.sys_block, c.dev_dir) : "");
        if (r.why.empty() && r.paths.back().empty())
            r.why = p + s + " not one partition on mmcblk2";
    }
    r.vbmeta_md5 = rows.vbmeta_md5;
    if (f >= 0)
        r.slot = std::string(1, (char)('a' + 1 - f));
    return r;
}

int avb_relock(const AvbRelock& r, const AvbSay& say, volatile sig_atomic_t* stop)
{
    if (!r.why.empty())
        return say_all(r, say, "unread " + r.why);
    int ctl = r.kernel ? open("/dev/mapper/control", O_RDWR | O_CLOEXEC) : -1;
    int rc = ctl >= 0 && flock(ctl, LOCK_EX | LOCK_NB) != 0 ? say_all(r, say, "unread busy")
                                                           : relock_parts(r, ctl, say, stop);
    if (ctl >= 0)
        close(ctl);
    return rc;
}

}
