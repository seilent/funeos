#include "glscene.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <zlib.h>

#include "glproto.h"

namespace fd {

namespace {

constexpr char kMagic[4] = {'F', 'G', 'S', '2'};
constexpr uint32_t kHead = 1, kFamily = 2, kTex = 3, kFrame = 4, kEnd = 5;
constexpr uint32_t kFamilyFrames = 100000;
constexpr size_t kFrameRaw = sizeof(GlFrameCmd) + (size_t)kGlsW * kGlsH * 5;
constexpr size_t kHeadRaw = 28 + 2 * (4 + kGlsText);

void put32(std::vector<uint8_t>& v, uint32_t x)
{
    for (int k = 0; k < 4; k++)
        v.push_back((uint8_t)(x >> (8 * k)));
}

uint32_t set_draws(uint32_t proto) { return proto == 2 ? 64 : kGlMaxDraws; }

size_t set_cmd(uint32_t proto) { return offsetof(GlFrameCmd, draws) + set_draws(proto) * sizeof(GlDraw); }

size_t set_frame(uint32_t proto) { return kFrameRaw - sizeof(GlFrameCmd) + set_cmd(proto); }

void put_text(std::vector<uint8_t>& v, const std::string& s)
{
    put32(v, (uint32_t)s.size());
    v.insert(v.end(), s.begin(), s.end());
}

uint32_t get32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool get_text(const uint8_t*& p, const uint8_t* end, std::string& s)
{
    if (end - p < 4)
        return false;
    uint32_t n = get32(p);
    p += 4;
    if (n > kGlsText || (size_t)(end - p) < n)
        return false;
    s.assign((const char*)p, n);
    p += n;
    return true;
}

const char* const kClass[kGlsClasses] = {"exact", "fill", "blend", "linear", "edge"};

bool unpack(const uint8_t* in, size_t n, uint8_t* out, size_t m)
{
    uint8_t none = 0;
    z_stream z{};
    if (inflateInit(&z) != Z_OK)
        return false;
    z.next_in = const_cast<Bytef*>(in);
    z.avail_in = (uInt)n;
    z.next_out = m ? out : &none;
    z.avail_out = m ? (uInt)m : 1;
    bool ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == m && z.avail_in == 0;
    inflateEnd(&z);
    return ok;
}

}

GlsHead gls_head(uint32_t tex_w, uint32_t tex_h, const std::string& version)
{
    GlsHead h;
    h.proto = glproto::kProto;
    h.draw = sizeof(GlDraw);
    h.w = kGlsW;
    h.h = kGlsH;
    h.tex_w = tex_w;
    h.tex_h = tex_h;
    h.board = board::kName;
    h.version = version;
    return h;
}

std::string gls_mismatch(const GlsHead& set, const GlsHead& build)
{
    auto num = [](const char* what, uint32_t a, uint32_t b) {
        return std::string(what) + " " + std::to_string(a) + ", this build " + std::to_string(b);
    };
    bool pair = set.proto == build.proto ||
                (set.proto >= 2 && set.proto < build.proto && set.draw == sizeof(GlDraw));
    if (!pair)
        return num("proto", set.proto, build.proto);
    if (set.draw != build.draw)
        return num("draw size", set.draw, build.draw);
    if (set.w != build.w || set.h != build.h)
        return num("width", set.w, build.w) + ", " + num("height", set.h, build.h);
    if (set.board != build.board)
        return "board " + set.board + ", this build " + build.board;
    if (set.version != build.version)
        return "version " + set.version + ", this build " + build.version;
    return "";
}

std::string gls_head_line(const GlsHead& h)
{
    char b[320];
    snprintf(b, sizeof b, "proto %u, draw %u B, %ux%u, textures up to %ux%u, board %s, version %s, dirty bits %s",
             h.proto, h.draw, h.w, h.h, h.tex_w, h.tex_h, h.board.c_str(), h.version.c_str(),
             h.flags & kGlsDirtyKept ? "recorded" : "not recorded");
    return b;
}

void gls_dirty(GlFrameCmd& cmd, std::vector<uint32_t>& pend)
{
    uint32_t n = std::min(cmd.count, kGlMaxDraws);
    for (uint32_t d = 0; d < n; d++) {
        GlDraw& g = cmd.draws[d];
        g.dirty = 0;
        for (int k = 0; k < gl_srcs(g.op); k++)
            if (std::find(pend.begin(), pend.end(), g.src[k]) != pend.end())
                g.dirty |= 1u << k;
    }
    for (uint32_t d = 0; d < n; d++)
        for (int k = 0; k < gl_srcs(cmd.draws[d].op); k++)
            pend.erase(std::remove(pend.begin(), pend.end(), cmd.draws[d].src[k]), pend.end());
}

GlsWriter::~GlsWriter()
{
    if (f_)
        fclose(f_);
}

bool GlsWriter::open(const std::string& path, const GlsHead& head, int level)
{
    f_ = fopen(path.c_str(), "we");
    level_ = level;
    head_ = head;
    bytes_ = 0;
    ok_ = f_ && head.board.size() <= kGlsText && head.version.size() <= kGlsText && head.tex_w > 0 &&
          head.tex_h > 0 && head.tex_w <= kGlsTexCapW && head.tex_h <= kGlsTexCapH;
    std::vector<uint8_t> raw, out(kMagic, kMagic + sizeof kMagic);
    for (uint32_t v : {head.proto, head.draw, head.w, head.h, head.tex_w, head.tex_h})
        put32(raw, v);
    put_text(raw, head.board);
    put_text(raw, head.version);
    put32(raw, head.flags);
    if (!put(kHead, raw, out))
        return false;
    ok_ = fwrite(out.data(), 1, out.size(), f_) == out.size();
    bytes_ = out.size();
    return ok_;
}

bool GlsWriter::put(uint32_t type, const std::vector<uint8_t>& raw, std::vector<uint8_t>& to)
{
    if (!ok_)
        return false;
    std::vector<uint8_t> out(compressBound(raw.size()));
    uLongf n = out.size();
    if (compress2(out.data(), &n, raw.data(), raw.size(), level_) != Z_OK)
        return ok_ = false;
    put32(to, type);
    put32(to, (uint32_t)raw.size());
    put32(to, (uint32_t)n);
    to.insert(to.end(), out.begin(), out.begin() + (long)n);
    return true;
}

bool GlsWriter::flush()
{
    if (!fam_on_ || !ok_)
        return ok_;
    fam_on_ = false;
    if (frames_ == 0)
        return ok_ = false;
    std::vector<uint8_t> raw, out;
    put32(raw, frames_);
    raw.insert(raw.end(), fam_.begin(), fam_.end());
    if (!put(kFamily, raw, out))
        return false;
    ok_ = fwrite(out.data(), 1, out.size(), f_) == out.size() &&
          fwrite(pend_.data(), 1, pend_.size(), f_) == pend_.size();
    bytes_ += out.size() + pend_.size();
    pend_.clear();
    return ok_;
}

bool GlsWriter::family(const std::string& name)
{
    if (!flush() || name.empty() || name.size() > kGlsText)
        return ok_ = false;
    fam_ = name;
    frames_ = 0;
    fam_on_ = true;
    return true;
}

bool GlsWriter::tex(const GlsTex& t)
{
    if (!fam_on_ || t.id < 1 || t.id > kGlsTexIds || t.w <= 0 || t.h <= 0 || (uint32_t)t.w > head_.tex_w ||
        (uint32_t)t.h > head_.tex_h || t.px.size() != (size_t)t.w * t.h)
        return ok_ = false;
    std::vector<uint8_t> raw;
    raw.reserve(12 + t.px.size() * 4);
    put32(raw, t.id);
    put32(raw, (uint32_t)t.w);
    put32(raw, (uint32_t)t.h);
    for (uint32_t p : t.px)
        put32(raw, p);
    return put(kTex, raw, pend_);
}

bool GlsWriter::frame(const GlsFrame& f)
{
    size_t n = (size_t)kGlsW * kGlsH;
    if (!fam_on_ || f.cpu.size() != n || f.cls.size() != n || frames_ >= kFamilyFrames)
        return ok_ = false;
    if (f.cmd.count > set_draws(head_.proto))
        return ok_ = false;
    std::vector<uint8_t> raw(set_frame(head_.proto));
    memcpy(raw.data(), &f.cmd, set_cmd(head_.proto));
    uint8_t* p = raw.data() + set_cmd(head_.proto);
    for (uint32_t c : f.cpu) {
        for (int k = 0; k < 4; k++)
            p[k] = (uint8_t)(c >> (8 * k));
        p += 4;
    }
    memcpy(p, f.cls.data(), n);
    frames_++;
    return put(kFrame, raw, pend_);
}

void GlsWriter::drop()
{
    fam_on_ = false;
    frames_ = 0;
    pend_.clear();
}

bool GlsWriter::close()
{
    std::vector<uint8_t> out;
    bool ok = flush() && put(kEnd, {}, out) && fwrite(out.data(), 1, out.size(), f_) == out.size();
    bytes_ += out.size();
    if (f_) {
        ok = fclose(f_) == 0 && ok;
        f_ = nullptr;
    }
    return ok && ok_;
}

GlsReader::~GlsReader()
{
    if (f_)
        fclose(f_);
}

bool GlsReader::open(const std::string& path)
{
    f_ = fopen(path.c_str(), "re");
    char m[4];
    if (!f_ || fread(m, 1, sizeof m, f_) != sizeof m || memcmp(m, kMagic, sizeof m)) {
        why_ = f_ ? "not a scene set" : std::string("open: ") + strerror(errno);
        return false;
    }
    uint32_t type = 0, raw = 0;
    if (!read(type, raw))
        return false;
    if (type != kHead || raw < 24) {
        why_ = "the first record is not the head";
        return false;
    }
    const uint8_t* p = raw_.data();
    const uint8_t* end = p + raw;
    head.proto = get32(p);
    head.draw = get32(p + 4);
    head.w = get32(p + 8);
    head.h = get32(p + 12);
    head.tex_w = get32(p + 16);
    head.tex_h = get32(p + 20);
    p += 24;
    if (!get_text(p, end, head.board) || !get_text(p, end, head.version) || (p != end && end - p != 4)) {
        why_ = "head record layout";
        return false;
    }
    head.flags = p != end ? get32(p) : 0;
    if (head.w != (uint32_t)kGlsW || head.h != (uint32_t)kGlsH || head.tex_w < 1 || head.tex_h < 1 ||
        head.tex_w > kGlsTexCapW || head.tex_h > kGlsTexCapH) {
        why_ = "head sizes " + gls_head_line(head);
        return false;
    }
    return true;
}

GlsRec GlsReader::bad(const std::string& why)
{
    why_ = why;
    return GlsRec::Bad;
}

bool GlsReader::read(uint32_t& type, uint32_t& raw)
{
    uint8_t h[12];
    if (!f_ || fread(h, 1, sizeof h, f_) != sizeof h) {
        why_ = "truncated before its end record";
        return false;
    }
    type = get32(h);
    raw = get32(h + 4);
    uint32_t packed = get32(h + 8);
    size_t limit = 0;
    switch (type) {
    case kHead:
        limit = kHeadRaw;
        break;
    case kFamily:
        limit = 4 + kGlsText;
        break;
    case kTex:
        limit = 12 + (size_t)head.tex_w * head.tex_h * 4;
        break;
    case kFrame:
        limit = set_frame(head.proto);
        break;
    case kEnd:
        limit = 0;
        break;
    default:
        why_ = "unknown record type " + std::to_string(type);
        return false;
    }
    if (raw > limit || (type == kFrame && raw != limit) || packed == 0 || packed > compressBound(raw)) {
        why_ = "record " + std::to_string(type) + " sizes out of range";
        return false;
    }
    packed_.resize(packed);
    raw_.resize(raw);
    if (fread(packed_.data(), 1, packed, f_) != packed) {
        why_ = "truncated record";
        return false;
    }
    if (!unpack(packed_.data(), packed, raw_.data(), raw)) {
        why_ = "record does not inflate to its size";
        return false;
    }
    return true;
}

GlsRec GlsReader::next()
{
    uint32_t type = 0, raw = 0;
    if (!read(type, raw))
        return GlsRec::Bad;
    const uint8_t* p = raw_.data();
    switch (type) {
    case kFamily:
        if (raw < 5)
            return bad("short family record");
        frames = get32(p);
        name.assign((const char*)p + 4, raw - 4);
        if (frames < 1 || frames > kFamilyFrames)
            return bad("family frame count");
        return GlsRec::Family;
    case kTex:
        if (raw < 12)
            return bad("short texture record");
        tex.id = get32(p);
        tex.w = (int)get32(p + 4);
        tex.h = (int)get32(p + 8);
        if (tex.id < 1 || tex.id > kGlsTexIds || tex.w <= 0 || tex.h <= 0 || (uint32_t)tex.w > head.tex_w ||
            (uint32_t)tex.h > head.tex_h || raw != 12 + (size_t)tex.w * tex.h * 4)
            return bad("texture record sizes");
        tex.px.resize((size_t)tex.w * tex.h);
        for (size_t i = 0; i < tex.px.size(); i++)
            tex.px[i] = get32(p + 12 + i * 4);
        return GlsRec::Tex;
    case kFrame: {
        frame.cmd = GlFrameCmd{};
        memcpy(&frame.cmd, p, set_cmd(head.proto));
        if (frame.cmd.count > set_draws(head.proto))
            return bad("frame draw count");
        size_t n = (size_t)kGlsW * kGlsH;
        p += set_cmd(head.proto);
        frame.cpu.resize(n);
        for (size_t i = 0; i < n; i++)
            frame.cpu[i] = get32(p + i * 4);
        frame.cls.assign(p + n * 4, p + n * 5);
        for (uint8_t c : frame.cls)
            if ((c & ((1 << kGlsStackShift) - 1)) >= kGlsClasses)
                return bad("frame class map");
        return GlsRec::Frame;
    }
    case kEnd:
        if (fgetc(f_) != EOF)
            return bad("bytes after the end record");
        return GlsRec::End;
    default:
        return bad("a second head record");
    }
}

void GlsScore::add(const uint32_t* got, int stride, const GlsFrame& f)
{
    uint64_t lin = 0, lin2f = 0, edge = 0, edge2f = 0;
    for (int y = 0; y < kGlsH; y++)
        for (int x = 0; x < kGlsW; x++) {
            size_t i = (size_t)y * kGlsW + x;
            uint32_t c = f.cpu[i] & 0xFFFFFF, gv = got[(size_t)y * stride + x], g = gv & 0xFFFFFF;
            int w = 0;
            for (int s = 0; s < 24; s += 8)
                w = std::max(w, std::abs((int)(c >> s & 255) - (int)(g >> s & 255)));
            int k = f.cls[i] & ((1 << kGlsStackShift) - 1), n = f.cls[i] >> kGlsStackShift;
            px[k]++;
            max[k] = std::max(max[k], w);
            over[k] += w > 2;
            if (k == kGlsBlend && w > std::min(kGlsBlendStackMax, kGlsBlendMax + std::max(0, n - 1))) {
                blend_over++;
                blend_stack = std::max(blend_stack, n);
            }
            off += k == kGlsExact && w;
            xset += gv >> 24 != 0;
            if (k == kGlsLinear) {
                lin++;
                lin2f += w <= 2;
            } else if (k == kGlsEdge) {
                edge++;
                edge2f += w <= 2;
            }
            if (w > worst) {
                worst = w;
                wf = frames;
                wx = x;
                wy = y;
                wc = k;
                wcpu = c;
                wgot = gv;
            }
        }
    lin2 += lin2f;
    edge2 += edge2f;
    for (uint32_t d = 0; d < std::min(f.cmd.count, kGlMaxDraws); d++)
        lin_draws += f.cmd.draws[d].op != GlOp::Fill && f.cmd.draws[d].filter == GlFilter::Linear;
    if (lin)
        low = std::min(low, 100.0 * lin2f / lin);
    if (edge)
        elow = std::min(elow, 100.0 * edge2f / edge);
    frames++;
}

double GlsScore::share(int k) const
{
    uint64_t in = k == kGlsLinear ? lin2 : k == kGlsEdge ? edge2 : 0;
    return px[k] ? 100.0 * in / px[k] : 100;
}

bool GlsScore::pass() const
{
    return frames > 0 && frames == want && (px[kGlsLinear] > 0 || lin_draws == 0) && off == 0 && xset == 0 &&
           max[kGlsFill] <= kGlsFillMax && blend_over == 0 && max[kGlsLinear] <= kGlsLinearMax &&
           low >= kGlsLinearShare && max[kGlsEdge] <= kGlsEdgeMax;
}

std::string GlsScore::line(const std::string& family) const
{
    char b[768];
    snprintf(b, sizeof b,
             "RESULT gltest scene %s: %d frames; exact %llu px, %llu off; fill %llu px, max %d; blend %llu px, max %d; "
             "linear %llu px, max %d, %.3f%% within 2, lowest frame %.3f%%; edge %llu px, max %d, %.3f%% within 2, "
             "lowest frame %.3f%%; over 2: fill %llu, blend %llu, linear %llu, edge %llu px; blend over its stack "
             "bound %llu px, stack %d; X byte set %llu; largest %s (%d, %d) frame %d cpu %06x got %08x; %s",
             family.c_str(), frames, (unsigned long long)px[kGlsExact], (unsigned long long)off,
             (unsigned long long)px[kGlsFill], max[kGlsFill], (unsigned long long)px[kGlsBlend], max[kGlsBlend],
             (unsigned long long)px[kGlsLinear], max[kGlsLinear], share(kGlsLinear), low,
             (unsigned long long)px[kGlsEdge], max[kGlsEdge], share(kGlsEdge), elow, (unsigned long long)over[kGlsFill],
             (unsigned long long)over[kGlsBlend], (unsigned long long)over[kGlsLinear],
             (unsigned long long)over[kGlsEdge], (unsigned long long)blend_over, blend_stack, (unsigned long long)xset,
             kClass[wc], wx, wy, wf, wcpu, wgot,
             pass() ? "pass" : "fail");
    return b;
}

std::string GlsRun::line() const
{
    char b[320];
    snprintf(b, sizeof b, "RESULT gltest scene: %d families, %d frames, %d of them within bounds; %s%s%s", families,
             frames, passed, pass() ? "pass" : "fail", err.empty() ? "" : ": ", err.c_str());
    return b;
}

GlsRun gls_replay(GlsReader& rd, const GlsTexFn& tex, const GlsDrawFn& draw)
{
    GlsRun run;
    GlsScore sc;
    std::string fam;
    auto fail = [&](const std::string& why) {
        if (run.err.empty())
            run.err = why;
    };
    auto finish = [&] {
        if (fam.empty())
            return;
        printf("%s\n", sc.line(fam).c_str());
        if (sc.frames != sc.want)
            fail(fam + ": " + std::to_string(sc.frames) + " frames replayed, the set has " + std::to_string(sc.want));
        run.families++;
        run.frames += sc.frames;
        run.passed += sc.pass();
        fam.clear();
    };
    for (bool more = true; more && run.err.empty();) {
        switch (rd.next()) {
        case GlsRec::Family:
            finish();
            fam = rd.name;
            sc = GlsScore{};
            sc.want = (int)rd.frames;
            break;
        case GlsRec::Tex:
            if (fam.empty() || !tex(rd.tex))
                fail((fam.empty() ? std::string("a texture before any family") : fam) + ": texture " +
                     std::to_string(rd.tex.id) + " not taken");
            break;
        case GlsRec::Frame: {
            int stride = 0;
            const uint32_t* got = fam.empty() ? nullptr : draw(rd.frame, &stride);
            if (got)
                sc.add(got, stride, rd.frame);
            else
                fail((fam.empty() ? std::string("a frame before any family") : fam) + ": frame " +
                     std::to_string(sc.frames) + " not drawn");
            break;
        }
        case GlsRec::End:
            more = false;
            break;
        case GlsRec::Bad:
            fail(rd.why());
            break;
        }
    }
    finish();
    return run;
}

}
