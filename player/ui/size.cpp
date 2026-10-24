#include "size.h"

namespace fd {

namespace {

constexpr Role sized(Role r, fx size)
{
    r.size = size;
    return r;
}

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
                              role::npTitle,
                              role::npNext,
                              mixed(role::npAlbum),
                              tok::npLyricPitch,
                              tok::npNextPitch,
                              tok::npAlbumBaseline - tok::npTextTop};

constexpr SizeTable kLarge{tok::large_rowHeight,
                           tok::large_rowTextInset,
                           tok::large_rowRing,
                           tok::large_songIndent,
                           tok::large_settingsPitch,
                           tok::large_settingsLabelBaselineInset,
                           tok::large_btStateDrop,
                           tok::large_btRowDrop,
                           tok::large_settingsTitlePitch,
                           tok::large_toastHeight,
                           tok::large_toastArtistBaseline,
                           tok::large_toastTitleBaseline,
                           tok::large_motion_toastTravel,
                           sized(role::listPrimary, tok::large_type_listPrimary_size),
                           sized(role::listPlaylist, tok::large_type_listPlaylist_size),
                           sized(role::listSecondary, tok::large_type_listSecondary_size),
                           sized(role::listCount, tok::large_type_listCount_size),
                           sized(role::settingsItem, tok::large_type_settingsItem_size),
                           sized(role::settingsValue, tok::large_type_settingsValue_size),
                           sized(role::settingsSub, tok::large_type_settingsSub_size),
                           sized(role::dialogItem, tok::large_type_dialogItem_size),
                           sized(role::toastArtist, tok::large_type_toastArtist_size),
                           sized(role::toastTitle, tok::large_type_toastTitle_size),
                           sized(role::npTitle, tok::large_type_npTitle_size),
                           sized(role::npNext, tok::large_type_npNext_size),
                           sized(mixed(role::npAlbum), tok::large_type_npAlbum_size),
                           tok::large_npLyricPitch,
                           tok::large_npNextPitch,
                           tok::large_npAlbumPitch};

const SizeTable* g_size = &kStandard;
fx g_bottom = tok::canvasH;

}

const SizeTable& sz() { return *g_size; }

bool size_large() { return g_size == &kLarge; }

void set_size(bool large) { g_size = large ? &kLarge : &kStandard; }

fx content_bottom() { return g_bottom; }

void set_content_bottom(fx bottom) { g_bottom = bottom; }

}
