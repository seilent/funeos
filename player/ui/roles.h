#pragma once
#include "../core/fx.h"
#include "../gfx/font.h"
#include "tokens.h"

namespace fd {

inline constexpr int kStemUpem = 2048;
inline constexpr int kStem[] = {92, 164, 316, 128};

constexpr fx stem_px(Weight w, int px) { return (fx)((int64_t)kStem[(int)w] * fx_int(px) / kStemUpem); }

constexpr Weight stem_weight(Weight w, int px)
{
    while ((w == Weight::Light || w == Weight::SemiLight) && stem_px(w, px) < tok::minStemPx)
        w = w == Weight::Light ? Weight::SemiLight : Weight::Regular;
    return w;
}

struct Role {
    fx size;
    Weight weight;
    Case tcase;
    fx alpha;
    fx tracking;
    fx ink_cap = 0;
    fx ink_x = 0;
#ifndef FD_ALSA
    const char* name = "";
#endif

    TextStyle style() const
    {
        int p = text_px(size);
        TextStyle s{stem_weight(weight, p), p, fx_round(to_px(tracking) * 64), tcase};
        if (ink_cap) {
            s.ink_cap = px(ink_cap);
            s.ink_x64 = (to_px(ink_x) + 512) >> 10;
            s.ink_room = px(tok::canvasW);
            s.ink_low = px(tok::pivotTop) - px(ink_cap);
        }
#ifndef FD_ALSA
        s.name = name;
#endif
        return s;
    }
    TextStyle std_style() const
    {
        int p = std_text_px(size);
        TextStyle s{stem_weight(weight, p), p, fx_round(std_to_px(tracking) * 64), tcase};
        if (ink_cap) {
            s.ink_cap = std_px(ink_cap);
            s.ink_x64 = std64(ink_x);
            s.ink_room = std_px(tok::canvasW);
            s.ink_low = std_px(tok::pivotTop) - std_px(ink_cap);
        }
#ifndef FD_ALSA
        s.name = name;
#endif
        return s;
    }
};

Weight unknown_weight_word(std::string_view s);

constexpr Weight weight_of(std::string_view s)
{
    if (s == "Light")
        return Weight::Light;
    if (s == "Regular")
        return Weight::Regular;
    if (s == "Bold")
        return Weight::Bold;
    if (s == "SemiLight")
        return Weight::SemiLight;
    if (s == "SemiBold")
        return Weight::SemiBold;
    return unknown_weight_word(s);
}
constexpr Case case_of(const char* s) { return s[0] == 'l' ? Case::Lower : s[0] == 'u' ? Case::Upper : Case::Mixed; }

#ifndef FD_ALSA
#define FD_ROLE_NAME(n) , #n
#else
#define FD_ROLE_NAME(n)
#endif

#define FD_ROLE(n, track)                                                                                              \
    Role                                                                                                               \
    {                                                                                                                  \
        tok::type_##n##_size, weight_of(tok::type_##n##_style), case_of(tok::type_##n##_case), tok::type_##n##_alpha, \
            track, 0, 0 FD_ROLE_NAME(n)                                                                                \
    }
#define FD_HEAD_ROLE(n, track, x)                                                                                       \
    Role                                                                                                               \
    {                                                                                                                  \
        tok::type_##n##_size, weight_of(tok::type_##n##_style), case_of(tok::type_##n##_case), tok::type_##n##_alpha, \
            track, tok::page_headerBaseline, x FD_ROLE_NAME(n)                                                         \
    }

namespace role {
inline constexpr Role hubHeader = FD_ROLE(hubHeader, tok::trackingHeader);
inline constexpr Role pageHeader = FD_HEAD_ROLE(pageHeader, tok::trackingHeader, tok::page_headerX);
inline constexpr Role albumHeader =
    FD_HEAD_ROLE(albumHeader, (fx)((int64_t)tok::tracking * tok::type_albumHeader_size / tok::type_pivotActive_size),
                 tok::page_albumHeaderX);
inline constexpr Role homeItem = FD_ROLE(homeItem, tok::tracking);
inline constexpr Role homeSubtitle = FD_ROLE(homeSubtitle, tok::tracking);
inline constexpr Role pivotActive = FD_ROLE(pivotActive, tok::tracking);
inline constexpr Role pivotInactive = FD_ROLE(pivotInactive, tok::tracking);
inline constexpr Role watermark = FD_ROLE(watermark, tok::tracking);
inline constexpr Role quickplayHeader = FD_ROLE(quickplayHeader, tok::tracking);
inline constexpr Role quickplayHint = FD_ROLE(quickplayHint, tok::tracking);
inline constexpr Role qpHint = FD_ROLE(qpHint, tok::tracking);
inline constexpr Role sectionLabel = FD_ROLE(sectionLabel, tok::tracking);
inline constexpr Role settingsItem = FD_ROLE(settingsItem, tok::tracking);
inline constexpr Role pageRowTitle{tok::page_rowTitle, settingsItem.weight, settingsItem.tcase, settingsItem.alpha,
                                   settingsItem.tracking, 0, 0 FD_ROLE_NAME(pageRowTitle)};
inline constexpr Role settingsValue = FD_ROLE(settingsValue, tok::tracking);
inline constexpr Role settingsSub = FD_ROLE(settingsSub, tok::tracking);
inline constexpr Role detailName = FD_ROLE(detailName, tok::tracking);
inline constexpr Role detailLabel = FD_ROLE(detailLabel, tok::tracking);
inline constexpr Role detailTitle = FD_ROLE(detailTitle, tok::tracking);
inline constexpr Role detailSub = FD_ROLE(detailSub, tok::tracking);
inline constexpr Role albcolTitle = FD_ROLE(albcolTitle, tok::tracking);
inline constexpr Role albcolArtist = FD_ROLE(albcolArtist, tok::tracking);
inline constexpr Role listPrimary = FD_ROLE(listPrimary, tok::tracking);
inline constexpr Role listSecondary = FD_ROLE(listSecondary, tok::tracking);
inline constexpr Role listCount = FD_ROLE(listCount, tok::tracking);
inline constexpr Role listPlaylist = FD_ROLE(listPlaylist, tok::tracking);
inline constexpr Role listCollection = FD_ROLE(listCollection, tok::tracking);
inline constexpr Role listCollectionCount = FD_ROLE(listCollectionCount, tok::tracking);
inline constexpr Role listLibSecondary = FD_ROLE(listLibSecondary, tok::tracking);
inline constexpr Role listSong = FD_ROLE(listSong, tok::tracking);
inline constexpr Role listSongSub = FD_ROLE(listSongSub, tok::tracking);
inline constexpr Role letterGlyph = FD_ROLE(letterGlyph, tok::tracking);
inline constexpr Role jumpLetter = FD_ROLE(jumpLetter, tok::tracking);
inline constexpr Role boxCaption = FD_ROLE(boxCaption, tok::tracking);
inline constexpr Role boxCaptionLib = FD_ROLE(boxCaptionLib, tok::tracking);
inline constexpr Role gridCaption = FD_ROLE(gridCaption, tok::tracking);
inline constexpr Role dialogTitle = FD_ROLE(dialogTitle, tok::tracking);
inline constexpr Role dialogItem = FD_ROLE(dialogItem, tok::tracking);
inline constexpr Role pickerTitle = FD_ROLE(pickerTitle, tok::tracking);
inline constexpr Role pickerNumber = FD_ROLE(pickerNumber, tok::tracking);
inline constexpr Role pickerName = FD_ROLE(pickerName, tok::tracking);
inline constexpr Role overlayLabel = FD_ROLE(overlayLabel, tok::tracking);
inline constexpr Role jumpExit = FD_ROLE(jumpExit, tok::tracking);
inline constexpr Role jumpCell = FD_ROLE(jumpCell, tok::tracking);
inline constexpr Role npArtist = FD_ROLE(npArtist, tok::tracking);
inline constexpr Role npAlbum = FD_ROLE(npAlbum, tok::tracking);
inline constexpr Role npTitle = FD_ROLE(npTitle, tok::tracking);
inline constexpr Role npNext = FD_ROLE(npNext, tok::tracking);
inline constexpr Role npCount = FD_ROLE(npCount, tok::tracking);
inline constexpr Role npRingText{tok::type_npViewNext_size, weight_of(tok::type_npViewTime_style), Case::Mixed,
                                 tok::alpha_full, tok::tracking};
inline constexpr Role time = FD_ROLE(time, tok::tracking);
inline constexpr Role toastArtist = FD_ROLE(toastArtist, tok::tracking);
inline constexpr Role toastTitle = FD_ROLE(toastTitle, tok::tracking);
inline constexpr Role toastLine = FD_ROLE(toastLine, tok::tracking);
inline constexpr Role volArtist = FD_ROLE(volArtist, tok::tracking);
inline constexpr Role volTitle = FD_ROLE(volTitle, tok::tracking);
inline constexpr Role volSeek = FD_ROLE(volSeek, tok::tracking);
#define FD_ROLE_MIXED(n) \
    Role { tok::type_##n##_size, weight_of(tok::type_##n##_style), Case::Mixed, tok::type_##n##_alpha, tok::tracking }
inline constexpr Role saverClock = FD_ROLE_MIXED(saverClock);
inline constexpr Role lockTitle = FD_ROLE_MIXED(lockTitle);
inline constexpr Role lockArtist = FD_ROLE_MIXED(lockArtist);
inline constexpr Role lockAlbum = FD_ROLE_MIXED(lockAlbum);
#undef FD_ROLE_MIXED
inline constexpr Role saverFourth = FD_ROLE(saverFourth, tok::tracking);
inline constexpr Role overlayNumber{tok::type_overlayNumber_size, weight_of(tok::type_overlayNumber_style), Case::Mixed,
                                    tok::overlayLit, tok::tracking};
inline constexpr Role volNumber{tok::vol_number, overlayNumber.weight, overlayNumber.tcase, overlayNumber.alpha,
                                overlayNumber.tracking};
inline constexpr Role volLabel{tok::vol_label, overlayLabel.weight, overlayLabel.tcase, overlayLabel.alpha,
                               overlayLabel.tracking};
inline constexpr Role volExit{tok::vol_exit, overlayLabel.weight, overlayLabel.tcase, overlayLabel.alpha,
                              overlayLabel.tracking};
}

#undef FD_ROLE

constexpr uint32_t kWhite = 0xFFFFFF;

}
