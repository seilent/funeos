#pragma once
#include "roles.h"

namespace fd {

struct SizeTable {
    fx rowHeight, rowTextInset, rowRing, songIndent;
    fx settingsPitch, settingsLabelBaselineInset, btStateDrop, btRowDrop, settingsTitlePitch;
    fx toastHeight, toastArtistBaseline, toastTitleBaseline, toastTravel;
    Role listPrimary, listPlaylist, listSecondary, listCount;
    Role settingsItem, settingsValue, settingsSub, dialogItem, toastArtist, toastTitle;
    Role npLyric, npLyricNext, npPlainAlbum;
    fx npLyricPitch, npNextPitch, npAlbumPitch;
};

const SizeTable& sz();
bool size_large();
void set_size(bool large);
fx content_bottom();
void set_content_bottom(fx bottom);

}
