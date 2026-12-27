#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "../sig/sig.h"
#include "hex.h"
#include "nwa.h"
#include "upt.h"

namespace fd {

constexpr uint64_t kBootMax = 33554432, kRecoveryMax = 42774528, kBootPage = 2048;
constexpr char kWriterSum[] = "/etc/funeos/writer";
constexpr char kRkWriterRamdisk[] = "/usr/libexec/funeos-writer/ramdisk.img";

struct DX160Head {
    std::string kind, fw, sha, system_sha;
    uint64_t seq = 0, off = 0, len = 0, system_len = 0;
};

struct RkSpan {
    const uint8_t* data;
    size_t size;
};

using RkSha1 = std::function<bool(const RkSpan*, size_t, uint8_t*)>;

inline uint32_t rk_le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

inline uint64_t rk_paged(uint64_t n) { return (n + kBootPage - 1) / kBootPage * kBootPage; }

inline bool dec(const std::string& s, uint64_t& v)
{
    if (s.empty() || s.size() > 10 || (s.size() > 1 && s[0] == '0') ||
        s.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = 0;
    for (char c : s)
        v = v * 10 + (uint64_t)(c - '0');
    return true;
}

inline bool length_ok(const std::string& s, uint64_t cap, uint64_t& v) { return dec(s, v) && v && v <= cap; }

inline bool fw_form(const std::string& v)
{
    bool dot = false;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == '.' && (!i || i + 1 == v.size() || v[i - 1] == '.'))
            return false;
        if (v[i] != '.' && (v[i] < '0' || v[i] > '9'))
            return false;
        dot = dot || v[i] == '.';
    }
    return dot;
}

inline std::string dx160_heads(const std::string& text, uint64_t boots, std::vector<DX160Head>& out)
{
    out.clear();
    if (text.empty() || text.back() != '\n')
        return "the last line has no newline";
    int stage = 0;
    for (size_t at = 0, n = 1; at < text.size(); n++) {
        size_t nl = text.find('\n', at);
        std::vector<std::string> w = spaced(text.substr(at, nl - at));
        at = nl + 1;
        DX160Head h;
        h.kind = w[0];
        int k = h.kind == "ibasso" ? 0 : h.kind == "boot" ? 1 : h.kind == "funeos" ? 2 : h.kind == "writer" ? 3 : -1;
        bool ok = k == 0 ? w.size() == 5 && fw_form(w[1]) && w[2] == "image" && length_ok(w[3], kBootMax, h.len) &&
                               sha_form(w[4])
                  : k == 1 ? w.size() == 5 && fw_form(w[1]) && dec(w[2], h.off) && length_ok(w[3], kBootMax, h.len) &&
                                 sha_form(w[4])
                  : k == 2 ? w.size() == 9 && dec(w[1], h.seq) && fw_form(w[2]) && w[3] == "boot" &&
                                 length_ok(w[4], kBootMax, h.len) && sha_form(w[5]) && w[6] == "system" &&
                                 length_ok(w[7], kDX160Caps[2], h.system_len) && sha_form(w[8])
                  : k == 3 ? w.size() == 5 && dec(w[1], h.seq) && fw_form(w[2]) &&
                                 length_ok(w[3], kRecoveryMax, h.len) && sha_form(w[4])
                           : false;
        if (!ok || k < stage)
            return "line " + std::to_string(n) + " is no ibasso, boot, funeos or writer row in its place";
        stage = k;
        h.fw = w[k >= 2 ? 2 : 1];
        h.sha = w[k == 2 ? 5 : 4];
        if (k == 2)
            h.system_sha = w[8];
        out.push_back(h);
    }
    std::vector<const DX160Head*> ib, bo, fu, wr;
    for (const DX160Head& h : out)
        (h.kind == "ibasso" ? ib : h.kind == "boot" ? bo : h.kind == "funeos" ? fu : wr).push_back(&h);
    if (ib.empty() || bo.size() != ib.size())
        return "the boot rows are not one per ibasso row";
    uint64_t at = 0;
    for (size_t i = 0; i < ib.size(); i++) {
        for (size_t k = 0; k < i; k++)
            if (ib[k]->fw == ib[i]->fw)
                return "firmware " + ib[i]->fw + " has two ibasso rows";
        if (bo[i]->fw != ib[i]->fw || bo[i]->off != at)
            return "the boot row of " + bo[i]->fw + " is not in its ibasso row's place";
        at += (bo[i]->len + kUptHead - 1) / kUptHead * kUptHead;
    }
    if (at != boots)
        return "the boot rows cover " + std::to_string(at) + " bytes, the boots entry " + std::to_string(boots);
    for (size_t i = 0; i < fu.size(); i++) {
        bool known = false;
        for (const DX160Head* b : ib)
            known = known || b->fw == fu[i]->fw;
        if (!known || (i && fu[i]->seq < fu[i - 1]->seq))
            return "funeos row " + std::to_string(i + 1) + " names no ibasso firmware or falls in seq";
        for (size_t k = 0; k < i; k++)
            if (fu[k]->seq == fu[i]->seq && fu[k]->fw == fu[i]->fw)
                return "funeos row " + std::to_string(i + 1) + " comes twice";
    }
    if (wr.size() != fu.size())
        return "the writer rows are not one per funeos row";
    for (size_t i = 0; i < wr.size(); i++) {
        bool known = false;
        for (const DX160Head* f : fu)
            known = known || (f->seq == wr[i]->seq && f->fw == wr[i]->fw);
        if (!known || (i && wr[i]->seq < wr[i - 1]->seq))
            return "writer row " + std::to_string(i + 1) + " names no funeos row or falls in seq";
        for (size_t k = 0; k < i; k++)
            if (wr[k]->seq == wr[i]->seq && wr[k]->fw == wr[i]->fw)
                return "writer row " + std::to_string(i + 1) + " comes twice";
    }
    return "";
}

inline std::string rk_form(const uint8_t* d, size_t n, uint64_t cap = kBootMax)
{
    if (n < kBootPage || n > cap || memcmp(d, "ANDROID!", 8) != 0)
        return "no Android boot image of at most " + std::to_string(cap) + " bytes";
    uint32_t ks = rk_le32(d + 8), rs = rk_le32(d + 16), ss = rk_le32(d + 24), ps = rk_le32(d + 36);
    if (ps != kBootPage || ks % 4 || rs % 4 || ss % 4)
        return "page size " + std::to_string(ps) + " or a kernel, ramdisk or second size off a 4 byte word";
    uint64_t ro = kBootPage + rk_paged(ks), so = ro + rk_paged(rs);
    return so + rk_paged(ss) > n ? "its header sizes end past the image" : "";
}

inline bool rk_menu(const uint8_t* d, size_t n)
{
    static constexpr uint8_t kGzip[] = {0x1f, 0x8b, 8, 8};
    static constexpr char kName[] = "funeos-menu-1";
    uint64_t ro = kBootPage + rk_paged(rk_le32(d + 8));
    return ro + 10 + sizeof kName <= n && memcmp(d + ro, kGzip, sizeof kGzip) == 0 &&
           memcmp(d + ro + 10, kName, sizeof kName) == 0;
}

inline bool rk_id(const uint8_t* d, const RkSha1& sha1, uint8_t* id)
{
    uint32_t ks = rk_le32(d + 8), rs = rk_le32(d + 16), ss = rk_le32(d + 24);
    uint64_t ro = kBootPage + rk_paged(ks), so = ro + rk_paged(rs);
    const RkSpan spans[] = {{d + kBootPage, ks}, {d + 8, 4}, {d + ro, rs}, {d + 16, 4},
                            {d + so, ss}, {d + 24, 4}, {d + 32, 8}, {d + 40, 536}};
    return sha1(spans, std::size(spans), id);
}

inline std::string boot_rule(const uint8_t* d, size_t n, const RkSha1& sha1, uint64_t cap = kBootMax)
{
    std::string why = rk_form(d, n, cap);
    if (!why.empty())
        return why;
    uint8_t id[20];
    return rk_id(d, sha1, id) && memcmp(id, d + 576, sizeof id) == 0 ? "" : "its Rockchip id does not match its header";
}

inline const DX160Head* dx160_head_of(const uint8_t* boot, size_t n, const std::vector<DX160Head>& rows)
{
    for (const DX160Head& h : rows) {
        uint8_t sha[32];
        if ((h.kind != "ibasso" && h.kind != "funeos") || h.len > n)
            continue;
        sig::sha256(boot, (size_t)h.len, sha);
        if (hex_str(sha, sizeof sha) == h.sha)
            return &h;
    }
    return nullptr;
}

inline std::string rk_kernel_fw(const uint8_t* boot, size_t n, const std::vector<DX160Head>& rows,
                                const std::function<std::string(const DX160Head&, std::vector<uint8_t>&)>& image)
{
    if (n < kBootPage || memcmp(boot, "ANDROID!", 8) != 0 || kBootPage + (uint64_t)rk_le32(boot + 8) > n)
        return "";
    uint32_t ks = rk_le32(boot + 8);
    std::string fw;
    for (const DX160Head& h : rows) {
        std::vector<uint8_t> img;
        if (h.kind != "boot" || !image(h, img).empty() || rk_le32(img.data() + 8) != ks ||
            memcmp(img.data() + kBootPage, boot + kBootPage, ks) != 0)
            continue;
        if (!fw.empty())
            return "";
        fw = h.fw;
    }
    return fw;
}

inline std::string rk_compose(const uint8_t* boot, size_t n, const uint8_t* ramdisk, size_t rn, const RkSha1& sha1,
                              std::vector<uint8_t>& out)
{
    out.clear();
    std::string why = rk_form(boot, n);
    if (!why.empty())
        return "the boot image: " + why;
    uint32_t ks = rk_le32(boot + 8), rs = rk_le32(boot + 16), ss = rk_le32(boot + 24);
    uint64_t ro = kBootPage + rk_paged(ks), so = ro + rk_paged(rs), end = ro + rk_paged(rn) + rk_paged(ss);
    if (rn % 4 || end > kRecoveryMax)
        return "a ramdisk of " + std::to_string(rn) + " bytes is off a 4 byte word or ends past " +
               std::to_string(kRecoveryMax) + " bytes";
    out.assign((size_t)end, 0);
    memcpy(out.data(), boot, (size_t)ro);
    memcpy(out.data() + ro, ramdisk, rn);
    memcpy(out.data() + ro + rk_paged(rn), boot + so, (size_t)rk_paged(ss));
    for (int i = 0; i < 4; i++)
        out[16 + i] = (uint8_t)(rn >> 8 * i);
    uint8_t id[20];
    if (!rk_id(out.data(), sha1, id)) {
        out.clear();
        return "the Rockchip id did not compute";
    }
    memcpy(out.data() + 576, id, sizeof id);
    memset(out.data() + 576 + sizeof id, 0, 12);
    return "";
}

inline bool rk_writer_listed(const uint8_t* boot, size_t n, const uint8_t* ramdisk, size_t rn, const std::string& rows,
                             const RkSha1& sha1, std::vector<uint8_t>& out, uint8_t* sha, std::string& why,
                             std::string* fw = nullptr)
{
    why = rk_compose(boot, n, ramdisk, rn, sha1, out);
    if (!why.empty())
        return false;
    sig::sha256(out.data(), out.size(), sha);
    std::string bytes = std::to_string(out.size()), want = hex_str(sha, 32);
    for (size_t at = 0, nl = 0; at < rows.size(); at = nl + 1) {
        nl = rows.find('\n', at);
        if (nl == std::string::npos)
            nl = rows.size();
        std::vector<std::string> w = spaced(rows.substr(at, nl - at));
        if (w.size() == 3 && w[1] == bytes && w[2] == want) {
            if (fw)
                *fw = w[0];
            return true;
        }
    }
    out.clear();
    return false;
}

}
