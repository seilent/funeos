#include "avb.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "../lib/md5.h"
#include "../sig/sig.h"
#include "mbedtls/sha1.h"

namespace fd {

namespace {

constexpr size_t kHeader = 256, kDescHead = 16, kSha1Len = 20;
constexpr uint32_t kBlockMin = 512, kBlockMax = 65536;

struct Layout {
    uint64_t tag;
    size_t fixed, size, alg, lens;
    const char* part;
};

constexpr Layout kTree = {1, 180, 20, 72, 104, "vendor"};
constexpr Layout kHash = {2, 132, 16, 24, 56, "dtbo"};

struct Desc {
    bool found = false;
    std::string alg, salt, digest;
    uint64_t image_size = 0;
    uint32_t data_block = 0, hash_block = 0;
};

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

std::string parse(const uint8_t* h, Desc& tree, Desc& hash)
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
        const Layout* l = tag == kTree.tag ? &kTree : tag == kHash.tag ? &kHash : nullptr;
        if (l) {
            if (n < l->fixed)
                return "vbmeta descriptor at " + std::to_string(at) + " shorter than its fields";
            uint64_t nl = be32(d + l->lens), sl = be32(d + l->lens + 4), dl = be32(d + l->lens + 8);
            if (nl + sl + dl > n - l->fixed)
                return "vbmeta descriptor at " + std::to_string(at) + " name, salt or digest past its end";
            const char* p = (const char*)d + l->fixed;
            Desc& out = l == &kTree ? tree : hash;
            if (!out.found && std::string(p, nl) == l->part) {
                out.found = true;
                out.alg.assign((const char*)d + l->alg, strnlen((const char*)d + l->alg, 32));
                out.image_size = be64(d + l->size);
                if (l == &kTree) {
                    out.data_block = be32(d + 44);
                    out.hash_block = be32(d + 48);
                }
                out.salt.assign(p + nl, sl);
                out.digest.assign(p + nl + sl, dl);
            }
        }
        at += n;
    }
    return "";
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

std::string tree_check(const std::string& path, const Desc& t, const MiscIo& io, volatile sig_atomic_t* stop)
{
    bool sha1 = t.alg == "sha1";
    size_t ds = sha1 ? kSha1Len : sig::kShaLen, step = 1;
    while (step < ds)
        step <<= 1;
    uint32_t bs = t.data_block;
    uint64_t have = 0;
    if (!sha1 && t.alg != "sha256")
        return "hash " + t.alg;
    if (bs != t.hash_block || bs < kBlockMin || bs > kBlockMax || (bs & (bs - 1)))
        return "blocks " + std::to_string(t.data_block) + " and " + std::to_string(t.hash_block);
    if (t.digest.size() != ds)
        return "root digest of " + std::to_string(t.digest.size()) + " bytes";
    if (!block_size(path, have, io))
        return "no size";
    if (t.image_size <= bs || t.image_size > have)
        return std::to_string(have) + " bytes, the descriptor has " + std::to_string(t.image_size);
    std::vector<uint8_t> level;
    level.reserve((size_t)((t.image_size + bs - 1) / bs * step));
    bool hashed = true;
    auto add = [&](const uint8_t* d, size_t n) {
        for (size_t o = 0; o < n && hashed; o += bs) {
            uint8_t h[sig::kShaLen] = {};
            hashed = digest(sha1, t.salt, d + o, std::min<size_t>(bs, n - o), bs, h);
            level.insert(level.end(), h, h + step);
        }
        return hashed && !(stop && *stop);
    };
    AbError r = block_scan(path, 0, t.image_size, add, io);
    if (stop && *stop)
        return "stopped";
    if (r != AbError::Ok)
        return hashed ? "unreadable" : "hash failed";
    level.resize((level.size() + bs - 1) / bs * bs);
    while (level.size() > bs && hashed) {
        std::vector<uint8_t> next;
        for (size_t o = 0; o < level.size() && hashed; o += bs) {
            uint8_t h[sig::kShaLen] = {};
            hashed = digest(sha1, t.salt, level.data() + o, bs, bs, h);
            next.insert(next.end(), h, h + step);
        }
        next.resize((next.size() + bs - 1) / bs * bs);
        level.swap(next);
    }
    uint8_t root[sig::kShaLen] = {};
    if (!hashed || !digest(sha1, t.salt, level.data(), bs, bs, root))
        return "hash failed";
    return memcmp(root, t.digest.data(), ds) == 0 ? "ok" : "differs";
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

}

AvbParts avb_check(const std::string& vbmeta, const std::string& vbmeta_md5, const std::string& vendor,
                   const std::string& dtbo, const MiscIo& io, volatile sig_atomic_t* stop)
{
    auto both = [&dtbo](const std::string& why) { return AvbParts{why, dtbo.empty() ? "" : why}; };
    uint8_t head[kAvbHead] = {};
    uint64_t size = 0, got = 0;
    auto take = [&](const uint8_t* d, size_t n) {
        memcpy(head + got, d, n);
        got += n;
        return true;
    };
    if (!block_size(vbmeta, size, io))
        return both("vbmeta has no size");
    if (size < kAvbHead)
        return both("vbmeta " + std::to_string(size) + " bytes");
    if (block_scan(vbmeta, 0, kAvbHead, take, io) != AbError::Ok)
        return both("vbmeta unreadable");
    if (!vbmeta_md5.empty()) {
        Md5 m;
        m.update(head, kAvbHead);
        std::string hex = m.hex();
        if (hex != vbmeta_md5)
            return both("vbmeta md5 " + hex + ", the row has " + vbmeta_md5);
    }
    Desc tree, hash;
    std::string why = parse(head, tree, hash);
    if (!why.empty())
        return both(why);
    AvbParts out;
    out.vendor = tree.found ? tree_check(vendor, tree, io, stop) : "no vendor hashtree in vbmeta";
    if (!dtbo.empty())
        out.dtbo = hash.found ? hash_check(dtbo, hash, io) : "no dtbo hash in vbmeta";
    return out;
}

AvbParts stock_avb(const StockCopyIo& c, bool dtbo)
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
    AvbParts out = why.empty() ? avb_check(path[0], rows.vbmeta_md5, path[1], path[2], c.io, c.stop)
                               : AvbParts{why, dtbo ? why : ""};
    if (why.empty() && dtbo && path[2].empty())
        out.dtbo = dtbo_name + " not one partition on mmcblk2";
    out.model = model;
    if (f >= 0)
        out.slot = std::string(1, (char)('a' + 1 - f));
    return out;
}

}
