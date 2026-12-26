#pragma once
#include <vector>

#include "../core/fx.h"
#include "../core/gesture.h"
#include "../gfx/canvas.h"
#include "roles.h"

namespace fd {

struct SizeTable {
    fx rowHeight, rowTextInset, rowRing, songIndent;
    fx settingsPitch, settingsLabelBaselineInset, btStateDrop, btRowDrop, settingsTitlePitch;
    fx toastHeight, toastArtistBaseline, toastTitleBaseline, toastTravel;
    fx toastLineHeight, toastLineBaseline, toastLineX, toastLineEnd;
    Role listPrimary, listPlaylist, listSecondary, listCount;
    Role settingsItem, settingsValue, settingsSub, dialogItem, toastArtist, toastTitle, toastLine;
    Role npLyric, npLyricNext, npPlainAlbum;
    fx npLyricPitch, npNextPitch, npAlbumPitch;
};

const SizeTable& sz();
fx canvas_w();
int canvas_px();
fx canvas_h();
Gesture::Edge edge_band(fx x);
bool low_band(fx y);
fx u_from(fx v, fx at);
fx content_bottom();
void set_content_bottom(fx bottom);

enum class Fit : uint8_t { Std, Page, Kept };

class Scope {
public:
    Scope(Fit f, const char* site);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    fx prev_;
    bool kept_;
};

class EdgeScope {
public:
    explicit EdgeScope(int edge);
    ~EdgeScope();
    EdgeScope(const EdgeScope&) = delete;
    EdgeScope& operator=(const EdgeScope&) = delete;

private:
    int prev_;
};

#ifndef FD_ALSA
struct ScopeNote {
    const char* site;
    Fit fit;
    fx ppu;
};
void scope_notes(std::vector<ScopeNote>* out);
int scope_leaks();
#endif

}
