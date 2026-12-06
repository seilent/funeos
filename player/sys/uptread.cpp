#include "uptread.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "isoread.h"

namespace fd {

namespace {

using namespace iso;

constexpr uint32_t kOtaKernelMax = 5u << 20, kOtaRootfsMax = 45u << 20, kOtaLoad = 0x80f00000;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3]; }

bool hex32(const std::string& s) { return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

struct OtaImage {
    std::string type, name, size, md5;
};

UptCheck ota_chain(int fd, const Dir& ota, const OtaImage& img, UptImage& out)
{
    std::string list;
    if (!read_text(fd, ota, "ota_md5_" + img.name + "." + img.md5, list, 1 << 16))
        return UptCheck::Bad;
    std::vector<std::string> sums;
    for (const std::string& l : lines(list))
        if (!l.empty())
            sums.push_back(l);
    std::string pre = img.md5;
    uint64_t total = 0;
    size_t i = 0;
    for (; total < out.size; i++) {
        char num[8];
        snprintf(num, sizeof num, "%04zu", i);
        auto f = ota.find(img.name + "." + num + "." + pre);
        if (i >= sums.size() || i > 9999 || f == ota.end() || f->second.dir || f->second.size == 0 ||
            total + f->second.size > out.size)
            return UptCheck::Bad;
        out.chunks.push_back({f->second.lba, f->second.size, total, sums[i]});
        pre = sums[i];
        total += f->second.size;
    }
    return i == sums.size() ? UptCheck::Ok : UptCheck::Bad;
}

}

UptCheck v1_images(int fd, std::vector<UptImage>& out)
{
    out.clear();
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
        UptImage m;
        m.kernel = imgs[i].type == "kernel";
        m.size = sizes[i];
        m.md5 = imgs[i].md5;
        UptCheck r = ota_chain(fd, ota, imgs[i], m);
        if (r != UptCheck::Ok)
            return r;
        out.push_back(std::move(m));
    }
    return UptCheck::Ok;
}

UptCheck check_v1(int fd, const std::atomic<bool>* cancel)
{
    std::vector<UptImage> imgs;
    UptCheck r = v1_images(fd, imgs);
    if (r != UptCheck::Ok)
        return r;
    for (const UptImage& m : imgs) {
        uint8_t h[64];
        const UptChunk& c = m.chunks[0];
        if (c.size < sizeof h || !read_at(fd, (uint64_t)c.lba * kSector, h, sizeof h))
            return UptCheck::Bad;
        if (m.kernel && (be32(h) != 0x27051956 || h[28] != 5 || h[29] != 5 || h[30] != 2 || be32(h + 16) != kOtaLoad))
            return UptCheck::Bad;
        if (!m.kernel && memcmp(h, "hsqs", 4) != 0)
            return UptCheck::Bad;
        Md5 whole;
        for (const UptChunk& k : m.chunks) {
            std::string got;
            if (!extent_md5(fd, {k.lba, k.size, false}, got, cancel, &whole))
                return cancel && cancel->load() ? UptCheck::Cancelled : UptCheck::Bad;
            if (got != k.md5)
                return UptCheck::Bad;
        }
        if (whole.hex() != m.md5)
            return UptCheck::Bad;
    }
    return UptCheck::Ok;
}

}
