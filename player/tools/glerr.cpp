#include "../gfx/glcmd.h"
#include "../gfx/glpan.h"
#include "../gfx/png.h"
#include "../ui/qppan.h"
#include "glcommon.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace glc;
using namespace fd;

namespace {

constexpr int kTimes = 10;

const char* kVsC = "attribute vec2 p;\n"
                   "uniform mat4 m;\n"
                   "varying highp vec2 v;\n"
                   "void main() { gl_Position = m * vec4(p, 0.0, 1.0); v = p; }\n";

const char* kFsC = "precision highp float;\n"
                   "uniform sampler2D s;\n"
                   "uniform float a;\n"
                   "varying highp vec2 v;\n"
                   "void main() { gl_FragColor = texture2D(s, v) * a; }\n";

bool load_raw(const char* path, std::vector<uint32_t>& v)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    bool ok = fread(v.data(), 4, v.size(), f) == v.size();
    fclose(f);
    for (uint32_t& p : v)
        p &= 0xFFFFFF;
    return ok;
}

bool load_mask(const std::string& path, std::vector<uint8_t>& m)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    bool ok = fread(m.data(), 1, m.size(), f) == m.size();
    fclose(f);
    return ok;
}

Rect info_bar(const std::string& path)
{
    Rect r;
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return r;
    char line[128];
    int x0, y0, x1, y1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "bar=%d %d %d %d", &x0, &y0, &x1, &y1) == 4) {
            r = Rect{x0, y0, x1, y1}.intersect(kScreen);
            break;
        }
    fclose(f);
    return r;
}

GLuint upload(Gl& gl, const GlPanTex& t)
{
    std::vector<uint8_t> b(t.px.size() * 4);
    for (size_t i = 0; i < t.px.size(); i++) {
        uint32_t p = t.px[i];
        b[i * 4] = (uint8_t)(p >> 16);
        b[i * 4 + 1] = (uint8_t)(p >> 8);
        b[i * 4 + 2] = (uint8_t)p;
        b[i * 4 + 3] = (uint8_t)(p >> 24);
    }
    GLuint id;
    gl.GenTextures(1, &id);
    gl.BindTexture(GL_TEXTURE_2D, id);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
    return id;
}

struct PanLayer {
    GlPanTex tex[2];
    GLuint id[2] = {};
};

struct Map {
    uint32_t handle = 0, pitch = 0;
    uint64_t size = 0;
    uint32_t* px = nullptr;
};

bool dumb(int dfd, int w, int h, Map& m)
{
    drm_mode_create_dumb c{};
    c.width = (uint32_t)w;
    c.height = (uint32_t)h;
    c.bpp = 32;
    drm_mode_map_dumb md{};
    if (ioctl(dfd, DRM_IOCTL_MODE_CREATE_DUMB, &c))
        return false;
    m.handle = c.handle;
    m.pitch = c.pitch;
    m.size = c.size;
    md.handle = c.handle;
    if (ioctl(dfd, DRM_IOCTL_MODE_MAP_DUMB, &md))
        return false;
    void* v = mmap(nullptr, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, (off_t)md.offset);
    m.px = v == MAP_FAILED ? nullptr : (uint32_t*)v;
    return m.px != nullptr;
}

void undumb(int dfd, Map& m)
{
    if (m.px)
        munmap(m.px, m.size);
    if (m.handle) {
        drm_mode_destroy_dumb d{};
        d.handle = m.handle;
        ioctl(dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
    }
    m = Map{};
}

double median(std::vector<int64_t> v)
{
    std::sort(v.begin(), v.end());
    return v[v.size() / 2] / 1e6;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 4) {
        fprintf(stderr, "usage: %s menu.raw qp.raw outdir [libdir]\n", argv[0]);
        return 2;
    }
    const char* libdir = argc > 4 ? argv[4] : "/vendor/lib64";
    std::string outdir = argv[3];
    mkdir(outdir.c_str(), 0755);
    size_t n = (size_t)kPortraitW * kPortraitH;
    uint32_t bg = tok::color_bg & 0xFFFFFF;
    std::vector<uint32_t> rm(n), rq(n), rb(n);
    if (!load_raw(argv[1], rm) || !load_raw(argv[2], rq)) {
        printf("RESULT glerr want menu and qp as %dx%d XRGB rows\n", kPortraitW, kPortraitH);
        return 2;
    }
    SurfaceT<X888, Rows> sm{rm.data(), kPortraitW}, sq{rq.data(), kPortraitW}, sb{rb.data(), kPortraitW};
    Rect qpr{0, 0, px(tok::qpW), kPortraitH};
    std::string a1 = argv[1], dir = a1.rfind('/') == std::string::npos ? "." : a1.substr(0, a1.rfind('/'));
    std::vector<uint8_t> mm(n), qm(n);
    bool masks = load_mask(dir + "/menu.mask", mm) && load_mask(dir + "/qp.mask", qm);
    if (!masks)
        for (size_t i = 0; i < n; i++) {
            mm[i] = rm[i] == bg ? 0 : 255;
            qm[i] = rq[i] == bg ? 0 : 255;
        }
    Rect bar = info_bar(dir + "/info.txt");
    MipLevelT<X888> mq1, mm1;
    MipBlocks mm0, mq0;
    MipScratch msc;
    mip_alloc(mq1, qpr, true);
    mip_alloc(mm1, kScreen, true);
    mip_build(sm, mm.data(), kScreen, bg, mm1);
    mip_blocks(sm, mm.data(), kScreen, bg, kScreen, mm0);
    mip_build(sq, qm.data(), qpr, bg, mq1);
    mip_blocks(sq, qm.data(), qpr, bg, qpr, mq0);
    MipLayerT<X888> lq{mip_view(sq, qm.data(), qpr, bg, &mq0), mip_view(mq1)};
    MipLayerT<X888> lm{mip_view(sm, mm.data(), kScreen, bg, &mm0), mip_view(mm1)};
    MipLayerT<X888> lb{bar.empty() ? MipViewT<X888>{} : mip_view(sm, mm.data(), bar, bg), MipViewT<X888>{}};
    printf("RESULT glerr layers %s %s bg %06x qp %dx%d, masks %s, bar %d %d %d %d\n", argv[1], argv[2], bg, qpr.x1,
           qpr.y1, masks ? "menu.mask qp.mask" : "binary (not bg)", bar.x0, bar.y0, bar.x1, bar.y1);

    if (!load_libs(libdir))
        return 2;
    Egl egl{};
    Gl gl{};
    EGLDisplay dpy = nullptr;
    EGLConfig cfg = nullptr;
    if (!bind_api(egl, gl) || !egl_init(egl, &dpy, &cfg) || !gl.Uniform1f)
        return 2;
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = egl.CreateContext(dpy, cfg, nullptr, ctx_attr);
    if (!ctx || !egl.MakeCurrent(dpy, nullptr, nullptr, ctx)) {
        printf("RESULT glerr context fail 0x%x\n", egl.GetError());
        return 2;
    }
    GLuint vs = shader(gl, GL_VERTEX_SHADER, kVsC), fs = shader(gl, GL_FRAGMENT_SHADER, kFsC);
    if (!vs || !fs)
        return 2;
    GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    GLint linked = 0;
    gl.GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        printf("RESULT glerr link fail\n");
        return 2;
    }
    gl.UseProgram(prog);
    GLint ap = gl.GetAttribLocation(prog, "p"), um = gl.GetUniformLocation(prog, "m");
    GLint ua = gl.GetUniformLocation(prog, "a"), us = gl.GetUniformLocation(prog, "s");
    static const float quad[] = {0, 0, 1, 0, 0, 1, 1, 1};
    gl.VertexAttribPointer((GLuint)ap, 2, GL_FLOAT, 0, 0, quad);
    gl.EnableVertexAttribArray((GLuint)ap);
    gl.Uniform1i(us, 0);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.Enable(GL_BLEND);
    gl.BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    PanLayer q, m, qo;
    gl_pan_texture(lq.l0, true, q.tex[0]);
    gl_pan_texture(lq.l1, true, q.tex[1]);
    gl_pan_texture(lm.l0, true, m.tex[0]);
    gl_pan_texture(lm.l1, true, m.tex[1]);
    gl_pan_texture(lq.l0, false, qo.tex[0]);
    gl_pan_texture(lq.l1, false, qo.tex[1]);
    for (PanLayer* l : {&q, &m, &qo})
        for (int i = 0; i < 2; i++)
            l->id[i] = upload(gl, l->tex[i]);
    GlPanTex bt;
    GLuint bid = 0;
    if (lb.l0.v) {
        gl_pan_texture(lb.l0, true, bt);
        bid = upload(gl, bt);
    }
    {
        const MipViewT<X888>* views[4] = {&lq.l0, &lq.l1, &lm.l0, &lm.l1};
        bool cov[4] = {true, true, true, true};
        int dfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
        Map maps[4];
        bool ok = dfd >= 0;
        for (int i = 0; ok && i < 4; i++)
            ok = dumb(dfd, i < 2 ? q.tex[i].w : m.tex[i - 2].w, i < 2 ? q.tex[i].h : m.tex[i - 2].h, maps[i]);
        std::vector<int64_t> tw;
        for (int r = 0; ok && r < kTimes; r++) {
            int64_t a = now_ns();
            for (int i = 0; i < 4; i++)
                gl_pan_write_rect(*views[i], cov[i], views[i]->r.grow(1), maps[i].px, (int)(maps[i].pitch / 4));
            tw.push_back(now_ns() - a);
        }
        bool same = ok;
        for (int i = 0; same && i < 4; i++) {
            const GlPanTex& t = i < 2 ? q.tex[i] : m.tex[i - 2];
            for (int y = 0; same && y < t.h; y++)
                same = memcmp(maps[i].px + (size_t)y * (maps[i].pitch / 4), t.px.data() + (size_t)y * t.w,
                              (size_t)t.w * 4) == 0;
        }
        if (ok)
            printf("RESULT glerr pan level textures, 4 levels: fused write into dumb maps %.3f ms (median of %d), "
                   "equal to the reference %s\n",
                   median(tw), kTimes, same ? "yes" : "no");
        else
            printf("RESULT glerr layer write timing skipped: no dumb buffers on /dev/dri/card0\n");
        for (Map& mp : maps)
            undumb(dfd, mp);
        if (dfd >= 0)
            close(dfd);
    }
    GLuint target;
    gl.GenTextures(1, &target);
    gl.BindTexture(GL_TEXTURE_2D, target);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kPortraitW, kPortraitH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    GLuint fbo;
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        printf("RESULT glerr fbo incomplete\n");
        return 2;
    }
    GLenum e0 = gl.GetError();
    if (e0)
        printf("RESULT glerr setup gl_err 0x%x\n", e0);
    printf("RESULT glerr textures qp %dx%d %dx%d menu %dx%d %dx%d\n", q.tex[0].w, q.tex[0].h, q.tex[1].w,
           q.tex[1].h, m.tex[0].w, m.tex[0].h, m.tex[1].w, m.tex[1].h);
    printf("RESULT glerr pan out runs the same pan_frame(t) as pan in, so its eighths are these frames\n");

    std::vector<uint8_t> rgba(n * 4);
    int worst_t = 0, worst = -1;
    std::vector<uint32_t> worst_gpu, worst_cpu;
    bool bad = false;
    for (int k = 1; k <= 7; k++) {
        fx t = kOne * k / 8;
        Projection pq = qp_projection(t), pm = menu_projection(t);
        int aq = alpha256(tok::qpPeekAlpha + fx_mul(kOne - tok::qpPeekAlpha, t));
        fx fa = kOne + fx_mul(t, tok::motion_quickplayAlpha - kOne);
        int am = alpha256(fa), ab = lb.l0.v ? alpha256(fx_mul(fa, kOne - t)) : 0;
        int vq = mip_pick(qpr, pq, kMipSwitch), vm = mip_pick(kScreen, pm, kMipSwitch);
        auto cpu = [&] {
            mip_pan(lq, lm, sb, pq, aq, MipForm::Bilinear, vq, pm, am, MipForm::Bilinear, vm, bg, msc);
            if (ab > 0)
                mip_menu(lb, sb, pm, ab, MipForm::Bilinear, 0, msc, kScreen);
        };
        std::vector<int64_t> tc, tg;
        for (int i = 0; i < kTimes; i++) {
            int64_t a = now_ns();
            cpu();
            tc.push_back(now_ns() - a);
        }
        float mq[16], mmx[16], mb[16];
        double hq[9], hm[9], hb[9];
        gl_pan_forward(pq, q.tex[vq], hq);
        gl_pan_forward(pm, m.tex[vm], hm);
        gl_homography(mq, hq, kPortraitW, kPortraitH);
        gl_homography(mmx, hm, kPortraitW, kPortraitH);
        if (bid) {
            gl_pan_forward(pm, bt, hb);
            gl_homography(mb, hb, kPortraitW, kPortraitH);
        }
        auto draw = [&](GLuint id, const float* mx, int a) {
            if (a <= 0)
                return;
            gl.BindTexture(GL_TEXTURE_2D, id);
            gl.UniformMatrix4fv(um, 1, 0, mx);
            gl.Uniform1f(ua, a / 256.0f);
            gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        };
        auto clear = [&] {
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl.Viewport(0, 0, kPortraitW, kPortraitH);
            gl.ClearColor((bg >> 16 & 255) / 255.0f, (bg >> 8 & 255) / 255.0f, (bg & 255) / 255.0f, 1);
            gl.Clear(GL_COLOR_BUFFER_BIT);
        };
        auto gpu = [&] {
            clear();
            draw(m.id[vm], mmx, am);
            draw(q.id[vq], mq, aq);
            if (bid)
                draw(bid, mb, ab);
            gl.Finish();
        };
        for (int i = 0; i < kTimes; i++) {
            int64_t a = now_ns();
            gpu();
            tg.push_back(now_ns() - a);
        }
        gl.ReadPixels(0, 0, kPortraitW, kPortraitH, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        GLenum e = gl.GetError();
        double iq[9], im[9];
        gl_pan_inverse(pq, iq);
        gl_pan_inverse(pm, im);
        const MipViewT<X888>& cq = vq ? lq.l1 : lq.l0;
        const MipViewT<X888>& cm = vm ? lm.l1 : lm.l0;
        struct Err {
            int fmax[3] = {}, emax[3] = {};
            uint64_t full = 0, edge = 0, le[3] = {};
            double pct(int b) const { return full ? 100.0 * le[b] / full : 0.0; }
        };
        std::vector<uint32_t> g(n);
        auto measure = [&](Err& r, bool keep) {
            for (int y = 0; y < kPortraitH; y++)
                for (int x = 0; x < kPortraitW; x++) {
                    size_t i = (size_t)y * kPortraitW + x;
                    const uint8_t* p = &rgba[i * 4];
                    if (keep)
                        g[i] = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
                    bool is_edge = (aq > 0 && gl_pan_cover(cq, true, iq, x, y) == 1) ||
                                   (am > 0 && gl_pan_cover(cm, true, im, x, y) == 1) ||
                                   (ab > 0 && gl_pan_cover(lb.l0, true, im, x, y) == 1);
                    int worst_c = 0;
                    for (int c = 0; c < 3; c++) {
                        int err = std::abs((int)p[c] - (int)(rb[i] >> (16 - 8 * c) & 255));
                        worst_c = std::max(worst_c, err);
                        int* mx = is_edge ? r.emax : r.fmax;
                        mx[c] = std::max(mx[c], err);
                    }
                    if (is_edge) {
                        r.edge++;
                        continue;
                    }
                    r.full++;
                    for (int b = 0; b < 3; b++)
                        r.le[b] += worst_c <= (1 << b);
                }
        };
        Err r;
        measure(r, true);
        printf("RESULT glerr t %d/8 levels qp %d menu %d alpha qp %d menu %d bar %d full %llu max %d %d %d within1 "
               "%.3f%% within2 %.3f%% within4 %.3f%% edge %llu max %d %d %d gpu %.3f ms cpu %.3f ms gl_err 0x%x\n",
               k, vq, vm, aq, am, ab, (unsigned long long)r.full, r.fmax[0], r.fmax[1], r.fmax[2], r.pct(0), r.pct(1),
               r.pct(2), (unsigned long long)r.edge, r.emax[0], r.emax[1], r.emax[2], median(tg), median(tc), e);
        clear();
        draw(qo.id[vq], mq, aq);
        draw(m.id[vm], mmx, am);
        gl.Finish();
        gl.ReadPixels(0, 0, kPortraitW, kPortraitH, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        Err o;
        measure(o, false);
        printf("RESULT glerr t %d/8 old order (qp opaque, then the menu, no bar) against the same CPU frame: full max "
               "%d %d %d within2 %.3f%%\n",
               k, o.fmax[0], o.fmax[1], o.fmax[2], o.pct(1));
        bad |= e != 0 || gl.GetError() != 0;
        int score = std::max({r.fmax[0], r.fmax[1], r.fmax[2]});
        if (score > worst) {
            worst = score;
            worst_t = k;
            worst_gpu = g;
            worst_cpu = rb;
        }
    }
    std::vector<uint32_t> diff(n);
    for (size_t i = 0; i < n; i++) {
        uint32_t d = 0;
        for (int sh = 0; sh < 24; sh += 8) {
            int e = std::abs((int)(worst_gpu[i] >> sh & 255) - (int)(worst_cpu[i] >> sh & 255));
            d |= (uint32_t)std::min(255, 16 * e) << sh;
        }
        diff[i] = d;
    }
    char nm[32];
    snprintf(nm, sizeof nm, "/t%d-", worst_t);
    bool png = write_png(outdir + nm + "gpu.png", SurfaceT<X888, Rows>{worst_gpu.data(), kPortraitW}) &&
               write_png(outdir + nm + "cpu.png", SurfaceT<X888, Rows>{worst_cpu.data(), kPortraitW}) &&
               write_png(outdir + nm + "diff16.png", SurfaceT<X888, Rows>{diff.data(), kPortraitW});
    printf("RESULT glerr worst t %d/8 max %d, pngs %s in %s (diff16 is 16 x the abs error per channel)\n", worst_t,
           worst, png ? "written" : "FAILED", outdir.c_str());
    printf("RESULT glerr %s\n", bad || !png ? "fail" : "done");
    return bad || !png ? 1 : 0;
}
