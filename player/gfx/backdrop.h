#pragma once
#include <cstdint>
#include <initializer_list>
#include <type_traits>

#include "canvas.h"
#if !defined(FD_ROT) && !defined(FD_PIX16)
#include "../core/prof.h"
#include "kernels.h"
#endif

namespace fd {

void shade_backdrop(const ImageT<X888, Rot>& img, const SurfaceT<X888, Rot>& dst, uint8_t* mask, Rect clip,
                    const int* shade, uint32_t bg);
void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<R565, Rows>& dst, uint8_t* mask, Rect clip,
                    const int* shade, uint32_t bg);
void shade_backdrop(const ImageT<X888, Rot>& img, const SurfaceT<X888, Rot>& dst, Rect clip, const int* shade,
                    uint32_t bg, int a);
void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<R565, Rows>& dst, Rect clip, const int* shade,
                    uint32_t bg, int a);

template <class F, class L> struct BackdropProgramT {
    SurfaceT<F, L> copy{};
    uint32_t fill = 0;
    SurfaceT<F, L> src[2]{};
    int a[2] = {0, 0};
    uint32_t dim = 0;
    int k = 0;
};

using BackdropProgram = BackdropProgramT<LiveF, LiveL>;

template <class F, class L> SurfaceT<F, L> frame_view(const ImageT<F, L>* img)
{
    SurfaceT<F, L> s{};
    if (img)
        s = {const_cast<typename F::T*>(img->mem.data()), std::is_same_v<L, Rot> ? img->h : img->w, img->w, img->h};
    return s;
}

template <class F, class L>
void backdrop_mix(const CanvasT<F, L>& dst, const Rect* rects, int n, const BackdropProgramT<F, L>& p);
template <class F, class L>
void backdrop_mix(const CanvasT<F, L>& dst, std::initializer_list<Rect> rects, const BackdropProgramT<F, L>& p)
{
    backdrop_mix(dst, rects.begin(), (int)rects.size(), p);
}

#if !defined(FD_ROT) && !defined(FD_PIX16)
inline void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<X888, Rows>& dst, uint8_t* mask, Rect clip,
                           const int* shade, uint32_t bg)
{
    prof::Scope ps(prof::Shade);
    Rect p = clip.intersect(dst.rect());
    if (p.empty() || img.w != dst.w || img.h != dst.h)
        return;
    int n = p.x1 - p.x0;
    for (int y = p.y0; y < p.y1; y++) {
        const uint32_t* s = img.mem.data() + img.index(p.x0, y);
        kern::scrim_span(dst.row(y) + p.x0, s, bg, shade[y], n);
        if (mask)
            std::fill_n(mask + dst.index(p.x0, y), n, (uint8_t)255);
    }
}

inline void shade_backdrop(const ImageT<X888, Rows>& img, const SurfaceT<X888, Rows>& dst, Rect clip, const int* shade,
                           uint32_t bg, int a)
{
    prof::Scope ps(prof::Shade);
    Rect p = clip.intersect(dst.rect());
    if (p.empty() || img.w != dst.w || img.h != dst.h)
        return;
    int n = p.x1 - p.x0;
    for (int y = p.y0; y < p.y1; y++) {
        const uint32_t* s = img.mem.data() + img.index(p.x0, y);
        uint32_t* d = dst.row(y) + p.x0;
        int k = shade[y];
        for (int i = 0; i < n; i++)
            d[i] = blend_px(d[i], blend_px(s[i], bg, k), a);
    }
}
#endif

}
