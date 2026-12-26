#include "size.h"

namespace fd {

namespace {

constexpr Role mixed(Role r)
{
    r.tcase = Case::Mixed;
    return r;
}

constexpr SizeTable kStandard{tok::rowHeight,
                              tok::rowTextInset,
                              tok::rowRing,
                              tok::songIndent,
                              tok::settingsPitch,
                              tok::settingsLabelBaselineInset,
                              tok::btStateDrop,
                              tok::btRowDrop,
                              tok::settingsTitlePitch,
                              tok::toastHeight,
                              tok::toastArtistBaseline,
                              tok::toastTitleBaseline,
                              tok::motion_toastTravel,
                              tok::toastLineHeight,
                              tok::toastLineBaseline,
                              tok::toastLineX,
                              tok::toastLineEnd,
                              role::listPrimary,
                              role::listPlaylist,
                              role::listSecondary,
                              role::listCount,
                              role::settingsItem,
                              role::settingsValue,
                              role::settingsSub,
                              role::dialogItem,
                              role::toastArtist,
                              role::toastTitle,
                              role::toastLine,
                              role::npTitle,
                              role::npNext,
                              mixed(role::npAlbum),
                              tok::npLyricPitch,
                              tok::npNextPitch,
                              tok::npAlbumBaseline - tok::npTextTop};

thread_local fx tl_page = tok::u;
fx g_bottom = tok::canvasH, g_bottom_ppu = tok::u;
thread_local int tl_kept = 0;
thread_local int tl_edge = kPortraitW;
#ifndef FD_ALSA
thread_local std::vector<ScopeNote>* tl_notes = nullptr;
thread_local int tl_leaks = 0;
#endif

}

const SizeTable& sz() { return kStandard; }

fx canvas_w()
{
    return tl_ppu == tok::u && tl_edge == kPortraitW ? tok::canvasW : fx_div(fx_int(tl_edge), tl_ppu);
}

int canvas_px() { return tl_edge; }

fx canvas_h() { return tl_ppu == tok::u ? tok::canvasH : fx_div(fx_int(kPortraitH), tl_ppu); }

Gesture::Edge edge_band(fx x)
{
    return x < std_u(tok::gesture_edge)                        ? Gesture::Edge::Left
           : x >= canvas_w() - std_u(tok::gesture_edgeRight) ? Gesture::Edge::Right
                                                             : Gesture::Edge::None;
}

bool low_band(fx y) { return y >= canvas_h() - std_u(tok::gesture_bottom); }

fx u_from(fx v, fx at)
{
    if (at == tl_ppu)
        return v;
    int p = fx_round(fx_mul(v, at));
    return p == kPortraitH ? canvas_h() : fx_div(fx_int(p), tl_ppu);
}

fx content_bottom() { return u_from(g_bottom, g_bottom_ppu); }

void set_content_bottom(fx bottom)
{
    g_bottom = bottom;
    g_bottom_ppu = tl_ppu;
}

Scope::Scope(Fit f, const char* site) : prev_(tl_ppu), kept_(f == Fit::Kept)
{
#ifndef FD_ALSA
    if (f == Fit::Page && tl_kept && tl_page != tok::u)
        tl_leaks++;
#endif
    tl_ppu = f == Fit::Page ? tl_page : tok::u;
    tl_kept += kept_;
#ifndef FD_ALSA
    if (tl_notes)
        tl_notes->push_back({site, f, tl_ppu});
#else
    (void)site;
#endif
}

Scope::~Scope()
{
    tl_ppu = prev_;
    tl_kept -= kept_;
}

EdgeScope::EdgeScope(int edge) : prev_(tl_edge) { tl_edge = edge; }

EdgeScope::~EdgeScope() { tl_edge = prev_; }

#ifndef FD_ALSA
void scope_notes(std::vector<ScopeNote>* out) { tl_notes = out; }

int scope_leaks() { return tl_leaks; }
#endif

}
