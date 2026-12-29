#pragma once
#include <cstddef>
#include <cstdint>

namespace fd {

constexpr uint32_t kLibVersion = 10;
constexpr uint32_t kLibReadVersion = 11;
constexpr char kLibMagic[8] = {'F', 'D', 'L', 'I', 'B', 'R', 'A', 'Y'};
constexpr char kAlbumIdsMagic[8] = {'F', 'D', 'A', 'L', 'B', 'I', 'D', '1'};
constexpr char kPathMagic[8] = {'F', 'D', 'P', 'A', 'T', 'H', 'S', '2'};
constexpr char kPathEnd[8] = {'F', 'D', 'P', 'A', 'T', 'H', 'E', 'N'};
constexpr char kTreeMagic[8] = {'F', 'D', 'T', 'R', 'E', 'E', 'S', '2'};
constexpr uint32_t kTreeVersion = 4;
constexpr char kPlaylistsMagic[8] = {'F', 'D', 'P', 'L', 'S', 'T', '1', 0};
constexpr char kEqFilesMagic[8] = {'F', 'D', 'E', 'Q', 'F', '1', 0, 0};
constexpr uint32_t kEqFilesVersion = 1;
constexpr char kPlayLogMagic[8] = {'F', 'D', 'P', 'L', 'O', 'G', '1', 0};
constexpr char kPlayLogSideMagic[8] = {'F', 'D', 'P', 'S', 'V', 'C', '1', 0};
constexpr char kPlayLogPhoneMagic[8] = {'F', 'D', 'P', 'P', 'H', 'N', '1', 0};
constexpr char kPhoneTracksMagic[8] = {'F', 'D', 'P', 'H', 'T', 'R', '1', 0};
constexpr char kListenMagic[8] = {'F', 'D', 'S', 'T', 'A', 'T', '1', 0};
constexpr char kListenIdMagic[8] = {'F', 'D', 'S', 'T', 'I', 'D', '1', 0};
constexpr char kCardLogSection[4] = {'C', 'L', 'S', '1'};
constexpr char kCardLogDoneSection[4] = {'C', 'D', 'N', '1'};
constexpr char kQueueMagic[4] = {'F', 'D', 'Q', '3'};
constexpr char kQueueMagic2[4] = {'F', 'D', 'Q', '2'};
constexpr char kQueueMagic1[4] = {'F', 'D', 'Q', '1'};
constexpr char kSeekIdxMagic[4] = {'F', 'D', 'S', 'I'};
constexpr uint32_t kSeekIdxVersion = 1;
constexpr char kHistMagic[8] = {'F', 'D', 'H', 'I', 'S', 'T', '1', 0};
constexpr char kPlaysMagic[8] = {'F', 'D', 'P', 'L', 'A', 'Y', 'S', 0};
constexpr char kPinsMagic[8] = {'F', 'D', 'P', 'I', 'N', 'S', '1', 0};
constexpr char kLyrOffMagic[8] = {'F', 'D', 'L', 'Y', 'O', 'F', '1', 0};
constexpr char kUnitHistMagic[8] = {'F', 'D', 'U', 'H', 'I', 'S', '1', 0};
constexpr char kUnitPinsMagic[8] = {'F', 'D', 'U', 'P', 'I', 'N', '1', 0};
constexpr char kMarkOrderMagic[8] = {'F', 'D', 'O', 'R', 'D', 'R', '1', 0};
constexpr char kLoudMagic[8] = {'F', 'D', 'L', 'O', 'U', 'D', '1', 0};
constexpr char kBooksMagic[8] = {'F', 'D', 'B', 'O', 'O', 'K', 'S', 0};
constexpr uint32_t kBooksVersion = 1;
constexpr char kShelfMagic[8] = {'F', 'D', 'S', 'H', 'E', 'L', 'F', 0};
constexpr uint32_t kShelfVersion = 1;
constexpr char kReadsMagic[8] = {'F', 'D', 'R', 'E', 'A', 'D', 'S', 0};
constexpr uint32_t kReadsVersion = 1;
constexpr char kHomeMagic[8] = {'F', 'D', 'H', 'O', 'M', 'E', '1', 0};
constexpr int kBackupFormat = 1;
constexpr int kDataTableVersion = 1;
constexpr uint64_t kArtBadMagic = 0x31444142454e5546ull;
constexpr int64_t kArtBadFormat = 2;
constexpr char kArtThumbMagic[8] = {'F', 'D', 'T', 'H', 'U', 'M', 'B', '1'};
constexpr char kArtThumb565Magic[8] = {'F', 'D', 'T', 'H', '5', '6', '5', '1'};
constexpr char kArtInfoMagic[6] = {'F', 'D', 'A', 'R', 'T', '3'};
constexpr char kArtInfoMagic2[6] = {'F', 'D', 'A', 'R', 'T', '2'};
constexpr char kArtSrcMagic[6] = {'F', 'D', 'S', 'R', 'C', '1'};
constexpr char kArtOriginMagic[6] = {'F', 'D', 'O', 'R', 'G', '1'};
constexpr char kArtBlockMagic[6] = {'F', 'D', 'S', 'B', 'K', '1'};
constexpr char kArtPhoneBlockMagic[6] = {'F', 'D', 'P', 'B', 'K', '1'};
constexpr char kArtIndexMagic[6] = {'F', 'D', 'A', 'I', 'X', '1'};
constexpr char kArtSrcIndexMagic[6] = {'F', 'D', 'S', 'I', 'X', '1'};
constexpr char kArtSumMagic[7] = {'F', 'D', 'A', 'S', 'U', 'M', '1'};
constexpr char kSvcTracksMagic[4] = {'F', 'D', 'S', 'T'};
constexpr uint32_t kSvcTracksVersion = 4;
constexpr char kSvcEventsMagic[4] = {'F', 'D', 'S', 'E'};
constexpr uint32_t kSvcEventsVersion = 2;
constexpr char kSvcStatementMagic[] = "FNSVCST2";
constexpr char kSvcArchiveMagic[] = "FNLUAAR1";
constexpr char kFloorMagic[] = "FSVCFLR2";
constexpr char kSealMagic[4] = {'F', 'T', 'V', '1'};
constexpr uint32_t kScrobAuthMagic = 0x31415346;
constexpr uint32_t kScrobStateMagic = 0x31535346;
constexpr uint32_t kScrobOwnMagic = 0x314f5346;
constexpr uint8_t kScrobAuthSealId = 7;
constexpr char kScrobAuthSealLabel[] = "funeos scrob auth.bin 1";
constexpr uint8_t kScrobAuthDevSealId = 8;
constexpr char kScrobAuthDevSealLabel[] = "funeos scrob authdev.bin 1";
constexpr uint32_t kScrobStateDevMagic = 0x31445346;
constexpr char kWebTokensMagic[] = "fwt2";
constexpr char kWebLoginMagic[] = "fwl1";
constexpr char kSyncIdMagic[] = "fsid";
constexpr char kSyncPeersMagic[] = "fspe";
constexpr char kSyncCtrMagic[] = "fsct";
constexpr char kSyncPendMagic[] = "fspd";
constexpr char kSyncGroupMagic[] = "fsgr";
constexpr char kSyncFirstMagic[] = "fspr";
constexpr char kSwapMagic[] = "FDSWP1";
constexpr uint32_t kSyncFileVersion = 1;
constexpr char kWebSlotMagic[] = "FWTRASH1";
constexpr char kWebInfMagic[] = "FWPART01";
constexpr uint32_t kPlslotIface = 4;
constexpr char kPlslotWords[] = "ok unsigned signature key board size older file firmware pin trust dev space changed "
                                "busy";
constexpr char kRemoveWhys[] = "user rescue flash";
constexpr char kHandoffQuiet[] = "quiet";
constexpr char kHandoffBack[] = "back";
constexpr uint32_t kCardfwIface = 1;
constexpr uint32_t kDatafwIface = 1;
constexpr uint32_t kFwsigIface = 1;
constexpr uint32_t kFatckIface = 9;
constexpr uint32_t kLauncherIface = 3;
constexpr uint32_t kHandoffIface = 3;
constexpr uint32_t kWriterIface = 1;
constexpr uint64_t kPlayerGrowth = 2u << 20;
constexpr uint64_t kStageReserve = 2u << 20;

struct IfaceRow {
    const char* name;
    const char* bytes;
    size_t size;
    uint64_t value;
    const char* player_file;
};

template <size_t N>
constexpr IfaceRow iface_row(const char* name, const char (&v)[N], const char* player_file)
{
    return {name, v, N, 0, player_file};
}

constexpr IfaceRow iface_row(const char* name, uint64_t v, const char* player_file)
{
    return {name, nullptr, 0, v, player_file};
}

#define FD_IFACE(n) iface_row(#n, n, "")
#define FD_IFACE_PLAYER(n, file) iface_row(#n, n, file)

constexpr IfaceRow kIfaces[] = {
    FD_IFACE(kLibVersion),
    FD_IFACE(kLibReadVersion),
    FD_IFACE(kLibMagic),
    FD_IFACE(kAlbumIdsMagic),
    FD_IFACE(kPathMagic),
    FD_IFACE(kPathEnd),
    FD_IFACE(kTreeMagic),
    FD_IFACE(kTreeVersion),
    FD_IFACE(kPlaylistsMagic),
    FD_IFACE(kEqFilesMagic),
    FD_IFACE(kEqFilesVersion),
    FD_IFACE(kPlayLogMagic),
    FD_IFACE(kPlayLogSideMagic),
    FD_IFACE(kPlayLogPhoneMagic),
    FD_IFACE(kPhoneTracksMagic),
    FD_IFACE(kListenMagic),
    FD_IFACE(kListenIdMagic),
    FD_IFACE(kCardLogSection),
    FD_IFACE(kCardLogDoneSection),
    FD_IFACE(kQueueMagic),
    FD_IFACE(kQueueMagic2),
    FD_IFACE(kQueueMagic1),
    FD_IFACE(kSeekIdxMagic),
    FD_IFACE(kSeekIdxVersion),
    FD_IFACE(kHistMagic),
    FD_IFACE(kPlaysMagic),
    FD_IFACE(kPinsMagic),
    FD_IFACE(kLyrOffMagic),
    FD_IFACE(kUnitHistMagic),
    FD_IFACE(kUnitPinsMagic),
    FD_IFACE(kMarkOrderMagic),
    FD_IFACE(kLoudMagic),
    FD_IFACE(kBooksMagic),
    FD_IFACE(kBooksVersion),
    FD_IFACE_PLAYER(kShelfMagic, "shelf.bin"),
    FD_IFACE_PLAYER(kShelfVersion, "shelf.bin"),
    FD_IFACE_PLAYER(kReadsMagic, "reads.bin"),
    FD_IFACE_PLAYER(kReadsVersion, "reads.bin"),
    FD_IFACE(kHomeMagic),
    FD_IFACE(kBackupFormat),
    FD_IFACE(kDataTableVersion),
    FD_IFACE(kArtBadMagic),
    FD_IFACE(kArtBadFormat),
    FD_IFACE(kArtThumbMagic),
    FD_IFACE(kArtThumb565Magic),
    FD_IFACE(kArtInfoMagic),
    FD_IFACE(kArtInfoMagic2),
    FD_IFACE(kArtSrcMagic),
    FD_IFACE(kArtOriginMagic),
    FD_IFACE(kArtBlockMagic),
    FD_IFACE(kArtPhoneBlockMagic),
    FD_IFACE(kArtIndexMagic),
    FD_IFACE(kArtSrcIndexMagic),
    FD_IFACE(kArtSumMagic),
    FD_IFACE(kSvcTracksMagic),
    FD_IFACE(kSvcTracksVersion),
    FD_IFACE(kSvcEventsMagic),
    FD_IFACE(kSvcEventsVersion),
    FD_IFACE(kSvcStatementMagic),
    FD_IFACE(kSvcArchiveMagic),
    FD_IFACE(kFloorMagic),
    FD_IFACE(kSealMagic),
    FD_IFACE(kScrobAuthMagic),
    FD_IFACE(kScrobStateMagic),
    FD_IFACE(kScrobOwnMagic),
    FD_IFACE(kScrobAuthSealId),
    FD_IFACE(kScrobAuthSealLabel),
    FD_IFACE(kScrobAuthDevSealId),
    FD_IFACE(kScrobAuthDevSealLabel),
    FD_IFACE(kScrobStateDevMagic),
    FD_IFACE(kWebTokensMagic),
    FD_IFACE(kWebLoginMagic),
    FD_IFACE(kSyncIdMagic),
    FD_IFACE(kSyncPeersMagic),
    FD_IFACE(kSyncCtrMagic),
    FD_IFACE(kSyncPendMagic),
    FD_IFACE(kSyncGroupMagic),
    FD_IFACE(kSyncFirstMagic),
    FD_IFACE(kSwapMagic),
    FD_IFACE(kSyncFileVersion),
    FD_IFACE(kWebSlotMagic),
    FD_IFACE(kWebInfMagic),
    FD_IFACE(kPlslotIface),
    FD_IFACE(kPlslotWords),
    FD_IFACE(kRemoveWhys),
    FD_IFACE(kHandoffQuiet),
    FD_IFACE(kHandoffBack),
    FD_IFACE(kCardfwIface),
    FD_IFACE(kDatafwIface),
    FD_IFACE(kFwsigIface),
    FD_IFACE(kFatckIface),
    FD_IFACE(kLauncherIface),
    FD_IFACE(kHandoffIface),
    FD_IFACE(kWriterIface),
    FD_IFACE(kPlayerGrowth),
    FD_IFACE(kStageReserve),
};
#undef FD_IFACE
#undef FD_IFACE_PLAYER

}
