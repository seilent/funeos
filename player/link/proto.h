#pragma once
#include <cstdint>

namespace fd::proto {

enum class Kind : uint8_t { U8, U16, U32, U64, I32, I64, Bool, Str, Bytes, Enum, Rec };

struct Const {
    const char* name;
    const char* value;
};

struct Code {
    const char* name;
    int value;
};

struct EnumValue {
    const char* kind;
    int value;
    const char* name;
};

struct Msg {
    const char* name;
    uint8_t id;
    const char* dir;
    const char* mode;
};

struct Tag {
    const char* scope;
    uint8_t num;
    const char* field;
    const char* type;
    Kind kind;
    bool list;
    uint32_t cap;
    uint16_t count;
};

inline constexpr Const kConsts[] = {
    {"uuid", "6238ed73-a581-4335-9d8a-df1ecf688118"},
    {"magic", "0x50434446"},
    {"major", "1"},
    {"minor", "83"},
    {"headerBytes", "6"},
    {"tlvHeaderBytes", "3"},
    {"maxPayload", "16384"},
    {"flagReply", "0x01"},
    {"flagError", "0x02"},
    {"flagWant", "0x04"},
    {"flagReserved", "0xf8"},
    {"helloTimeoutMs", "5000"},
    {"requestTimeoutMs", "10000"},
    {"keepaliveIdleMs", "30000"},
    {"keepaliveBusyMs", "5000"},
    {"busyCapMs", "60000"},
    {"deadIntervals", "3"},
    {"pageFillPct", "75"},
    {"stateIntervalMs", "10000"},
    {"pushGateMs", "1000"},
    {"playMaxTracks", "500"},
    {"imgMaxBytes", "262144"},
    {"imgDataReserve", "16"},
    {"imgEndReplyMs", "5000"},
    {"imgSrcMaxBytes", "4194304"},
    {"imgSrcMaxSide", "8192"},
    {"imgRefetchGapMs", "2000"},
    {"imgRefetchIdleMs", "10000"},
    {"imgRefetchTries", "3"},
    {"refuseCount", "5"},
    {"refuseWindowMs", "10000"},
    {"backoffMs", "1000,2000,4000,8000,16000,30000"},
    {"artChunk", "16320"},
    {"artMaxPx", "512"},
    {"artMinPx", "64"},
    {"lrcMaxBytes", "15360"},
    {"updChunk", "16320"},
    {"lyrLineMax", "4096"},
    {"searchMaxBytes", "256"},
    {"lyrOffsetMaxMs", "60000"},
    {"streamChunk", "16320"},
    {"streamWindowMax", "32"},
    {"streamStallMs", "60000"},
    {"phoneItemMaxBytes", "1024"},
    {"phoneListMs", "30000"},
    {"svcReplyMs", "90000"},
    {"svcPkceMs", "600000"},
    {"libDeleteMs", "90000"},
    {"bindTokenBytes", "16"},
    {"webNonceBytes", "16"},
    {"webMacBytes", "16"},
    {"webSasDigits", "6"},
    {"fileChunk", "16320"},
    {"fileMarkBytes", "4194304"},
    {"fileWindowBytes", "131072"},
    {"fileListMax", "256"},
    {"fileOpMax", "4096"},
    {"fileReserveBytes", "67108864"},
    {"webIdBytes", "8"},
    {"webPairNonceBytes", "16"},
    {"webKeyBytes", "32"},
    {"webCommitBytes", "32"},
    {"webSaltBytes", "32"},
    {"webShareBytes", "65"},
    {"webConfirmBytes", "32"},
    {"webScalarBytes", "32"},
    {"webLabelMaxBytes", "32"},
    {"webPassMinChars", "8"},
    {"webPassMaxBytes", "64"},
    {"webIterationsMin", "100000"},
    {"webIterationsMax", "10000000"},
    {"webStreamIdBytes", "16"},
    {"webStreamsMax", "2"},
    {"webPairEndMs", "10000"},
    {"webAccountMs", "300000"},
    {"webSampleMs", "5000"},
    {"playOriginsMax", "16"},
    {"pkgChunk", "16320"},
    {"lyrRecMax", "12000"},
    {"lrcDocMaxBytes", "65536"},
    {"lrcDocMaxZ", "16320"},
    {"fetchSkipS", "604800"},
    {"fetchAskMax", "32"},
    {"fetchGiveMax", "64"},
    {"bookChunk", "16320"},
    {"bookMaxBytes", "268435456"},
    {"bookNameMaxBytes", "180"},
};
inline constexpr int kConstCount = 87;

inline constexpr Code kErrs[] = {
    {"unknown", 1},
    {"badValue", 2},
    {"busy", 3},
    {"refused", 4},
    {"tooBig", 5},
    {"crc", 6},
    {"staleRev", 7},
    {"noLibrary", 8},
    {"noSpace", 9},
    {"notFound", 10},
    {"readOnly", 11},
    {"exists", 12},
    {"cancelled", 13},
    {"noCard", 14},
    {"badSignature", 15},
    {"off", 16},
    {"ownLyrics", 17},
    {"offline", 18},
    {"expired", 19},
};
inline constexpr int kErrCount = 19;

inline constexpr Code kFeatures[] = {
    {"settings", 0},
    {"eq", 1},
    {"library", 2},
    {"queue", 3},
    {"image", 4},
    {"art", 5},
    {"lyrics", 6},
    {"update", 7},
    {"clockAuto", 8},
    {"eqPresets", 9},
    {"artBlock", 10},
    {"lyricsGet", 11},
    {"artPick", 12},
    {"imgOrigin", 13},
    {"stateClock", 14},
    {"eqSlots", 15},
    {"eqGraphic", 16},
    {"eqPass", 17},
    {"outputKinds", 18},
    {"rowConfirm", 19},
    {"search", 20},
    {"lyricsOffset", 21},
    {"receiver", 22},
    {"playLog", 23},
    {"genres", 24},
    {"queueAdd", 25},
    {"phoneFiles", 26},
    {"updSig", 27},
    {"imgSource", 28},
    {"eqStages", 29},
    {"liveRows", 30},
    {"artId", 31},
    {"svcLogin", 32},
    {"receiverMode", 33},
    {"libSections", 34},
    {"svcAccount", 35},
    {"imgFocusX", 36},
    {"appPkg", 37},
    {"heartState", 38},
    {"trackArtist", 39},
    {"libNext", 40},
    {"libDelete", 41},
    {"cardLog", 42},
    {"scrobWifi", 43},
    {"quickplay", 44},
    {"playlistEdit", 45},
    {"trackInfo", 46},
    {"artistSongs", 47},
    {"books", 48},
    {"web", 49},
    {"cardFiles", 50},
    {"libPages", 51},
    {"nowState", 52},
    {"rowPages", 53},
    {"about", 54},
    {"updNotice", 55},
    {"playerPkg", 56},
    {"lyricsSyl", 57},
    {"fetchShare", 58},
    {"pkgGo", 59},
    {"srcMade", 60},
    {"playWhole", 61},
    {"lyricsExact", 62},
    {"updWant", 63},
};
inline constexpr int kFeatureCount = 64;

inline constexpr EnumValue kEnums[] = {
    {"SOURCE", 0, "local"},
    {"SOURCE", 1, "phone"},
    {"SOURCE", 2, "phoneFile"},
    {"OUTPUT", 0, "wired"},
    {"OUTPUT", 1, "btHeadset"},
    {"OUTPUT", 2, "phoneReceiver"},
    {"OUTPUT", 3, "speaker"},
    {"OUTPUT", 4, "usbDac"},
    {"REPEAT", 0, "off"},
    {"REPEAT", 1, "all"},
    {"REPEAT", 2, "one"},
    {"CARD", 0, "out"},
    {"CARD", 1, "error"},
    {"CARD", 2, "busy"},
    {"CARD", 3, "ready"},
    {"CARD", 4, "unfinished"},
    {"BYE_REASON", 0, "version"},
    {"BYE_REASON", 1, "replaced"},
    {"BYE_REASON", 2, "refused"},
    {"BYE_REASON", 3, "companionOff"},
    {"BYE_REASON", 4, "shutdown"},
    {"BYE_REASON", 5, "streaming"},
    {"BYE_REASON", 6, "bluetoothOff"},
    {"BYE_REASON", 7, "install"},
    {"BYE_REASON", 8, "features"},
    {"BYE_REASON", 9, "resting"},
    {"ROW_KIND", 0, "choice"},
    {"ROW_KIND", 1, "steps"},
    {"ROW_KIND", 2, "range"},
    {"ROW_KIND", 3, "toggle"},
    {"ROW_KIND", 4, "action"},
    {"ROW_KIND", 5, "draft"},
    {"ROW_KIND", 6, "info"},
    {"ROW_FLAG", 0, "readOnly"},
    {"ROW_FLAG", 1, "restart"},
    {"ROW_FLAG", 2, "boardOnly"},
    {"ROW_FLAG", 3, "confirm"},
    {"EQ_OUTPUT", 0, "wired"},
    {"EQ_OUTPUT", 1, "bt"},
    {"BAND_TYPE", 0, "off"},
    {"BAND_TYPE", 1, "peak"},
    {"BAND_TYPE", 2, "lowShelf"},
    {"BAND_TYPE", 3, "highShelf"},
    {"BAND_TYPE", 4, "bandPass"},
    {"BAND_TYPE", 5, "lowPass"},
    {"BAND_TYPE", 6, "highPass"},
    {"BAND_TYPE", 7, "allPass"},
    {"EQ_MODE", 0, "parametric"},
    {"EQ_MODE", 1, "graphic"},
    {"VIEW", 0, "artists"},
    {"VIEW", 1, "albums"},
    {"VIEW", 2, "songs"},
    {"VIEW", 3, "artistAlbums"},
    {"VIEW", 4, "albumTracks"},
    {"VIEW", 5, "playlists"},
    {"VIEW", 6, "folders"},
    {"VIEW", 7, "favorites"},
    {"VIEW", 8, "searchArtists"},
    {"VIEW", 9, "searchAlbums"},
    {"VIEW", 10, "searchSongs"},
    {"VIEW", 11, "genres"},
    {"VIEW", 12, "artistSongs"},
    {"VIEW", 13, "genreAlbums"},
    {"VIEW", 14, "folderTracks"},
    {"VIEW", 15, "books"},
    {"VIEW", 16, "albumsAdded"},
    {"VIEW", 17, "through"},
    {"VIEW", 18, "disliked"},
    {"TRANSPORT_CMD", 0, "toggle"},
    {"TRANSPORT_CMD", 1, "play"},
    {"TRANSPORT_CMD", 2, "pause"},
    {"TRANSPORT_CMD", 3, "next"},
    {"TRANSPORT_CMD", 4, "prev"},
    {"TRANSPORT_CMD", 5, "seek"},
    {"TRANSPORT_CMD", 6, "shuffle"},
    {"TRANSPORT_CMD", 7, "repeat"},
    {"TRANSPORT_CMD", 8, "skip"},
    {"TRANSPORT_CMD", 9, "speed"},
    {"DRAFT_KIND", 0, "usbMode"},
    {"DRAFT_KIND", 1, "btCodec"},
    {"DRAFT_KIND", 2, "sleep"},
    {"DRAFT_KIND", 3, "clock"},
    {"BT_ROLE", 0, "receiver"},
    {"BT_ROLE", 1, "headphones"},
    {"DRAFT_STATUS", 0, "done"},
    {"DRAFT_STATUS", 1, "pending"},
    {"QUEUE_CMD", 0, "page"},
    {"QUEUE_CMD", 1, "playAt"},
    {"QUEUE_CMD", 2, "remove"},
    {"QUEUE_CMD", 3, "move"},
    {"QUEUE_CMD", 4, "playNext"},
    {"QUEUE_CMD", 5, "clear"},
    {"QUEUE_CMD", 6, "add"},
    {"ACTION_CMD", 0, "rescan"},
    {"ACTION_CMD", 1, "shuffleLibrary"},
    {"ACTION_CMD", 2, "favorite"},
    {"ACTION_CMD", 3, "heart"},
    {"IMG_KIND", 0, "artist"},
    {"ABORT_CODE", 0, "crc"},
    {"ABORT_CODE", 1, "badValue"},
    {"ABORT_CODE", 2, "noSpace"},
    {"ABORT_CODE", 3, "busy"},
    {"ABORT_CODE", 4, "offsetMismatch"},
    {"ABORT_CODE", 5, "superseded"},
    {"ABORT_CODE", 6, "writeError"},
    {"ABORT_CODE", 7, "noCard"},
    {"EQ_PRESET_OP", 0, "save"},
    {"EQ_PRESET_OP", 1, "remove"},
    {"EQ_PRESET_OP", 2, "rename"},
    {"EQ_PRESET_OP", 3, "update"},
    {"EQ_PRESET_OP", 4, "resetCustom"},
    {"EQ_PRESET_OP", 5, "exportPreset"},
    {"BLOCK_CMD", 0, "blockImage"},
    {"BLOCK_CMD", 1, "wrongArtist"},
    {"LYRICS_KIND", 0, "synced"},
    {"LYRICS_KIND", 1, "plain"},
    {"IMG_ORIGIN", 0, "library"},
    {"IMG_ORIGIN", 1, "phone"},
    {"SVC_LOGIN_RESULT", 0, "done"},
    {"SVC_LOGIN_RESULT", 1, "expired"},
    {"SVC_LOGIN_RESULT", 2, "cancelled"},
    {"SVC_LOGIN_RESULT", 3, "failed"},
    {"APP_RESULT", 0, "installed"},
    {"APP_RESULT", 1, "declined"},
    {"APP_RESULT", 2, "refused"},
    {"APP_RESULT", 3, "updatePending"},
    {"SCROB_SERVICE", 1, "lastfm"},
    {"SCROB_SERVICE", 2, "listenbrainz"},
    {"QP_SECTION", 0, "pins"},
    {"QP_SECTION", 1, "history"},
    {"QP_SECTION", 2, "newAlbums"},
    {"QP_KIND", 0, "song"},
    {"QP_KIND", 1, "album"},
    {"QP_KIND", 2, "artist"},
    {"QP_KIND", 3, "service"},
    {"PL_OP", 0, "add"},
    {"PL_OP", 1, "create"},
    {"PL_OP", 2, "remove"},
    {"PL_OP", 3, "move"},
    {"PL_OP", 4, "drop"},
    {"PL_OP", 5, "rename"},
    {"STORAGE_KIND", 0, "music"},
    {"STORAGE_KIND", 1, "books"},
    {"STORAGE_KIND", 2, "playlists"},
    {"STORAGE_KIND", 3, "lyrics"},
    {"STORAGE_KIND", 4, "art"},
    {"STORAGE_KIND", 5, "parts"},
    {"STORAGE_KIND", 6, "trash"},
    {"STORAGE_KIND", 7, "other"},
    {"CARD_OP_KIND", 0, "mkdir"},
    {"CARD_OP_KIND", 1, "rename"},
    {"CARD_OP_KIND", 2, "move"},
    {"CARD_OP_KIND", 3, "trash"},
    {"CARD_OP_KIND", 4, "restore"},
    {"CARD_OP_KIND", 5, "cancel"},
    {"CARD_OP_KIND", 6, "close"},
    {"CARD_FS", 0, "vfat"},
    {"CARD_FS", 1, "exfat"},
    {"CARD_FS", 2, "other"},
    {"CARD_OP_FAIL", 0, "overCap"},
    {"CARD_OP_FAIL", 1, "locked"},
    {"CARD_OP_FAIL", 2, "busy"},
    {"CARD_OP_FAIL", 3, "notFound"},
    {"CARD_OP_FAIL", 4, "exists"},
    {"CARD_OP_FAIL", 5, "io"},
    {"CARD_OP_FAIL", 6, "badName"},
    {"CARD_OP_FAIL", 7, "nested"},
    {"CARD_OP_FAIL", 8, "intoSelf"},
    {"CARD_OP_FAIL", 9, "cueSub"},
    {"CARD_OP_FAIL", 10, "recovered"},
    {"CARD_OP_FAIL", 11, "notMade"},
    {"LYR_ROLE", 0, "translit"},
    {"LYR_ROLE", 1, "translation"},
    {"LYR_ROLE", 2, "background"},
    {"PKG_WHY", 0, "file"},
    {"PKG_WHY", 1, "changed"},
    {"PKG_WHY", 2, "fit"},
    {"PKG_WHY", 3, "bound"},
    {"PKG_WHY", 4, "battery"},
    {"PKG_WHY", 5, "busy"},
    {"PKG_WHY", 6, "card"},
    {"PKG_WHY", 7, "dev"},
    {"PKG_WHY", 8, "cut"},
    {"PKG_WHY", 9, "notSigned"},
    {"PKG_WHY", 10, "signature"},
    {"PKG_WHY", 11, "size"},
    {"PKG_WHY", 12, "firmware"},
    {"PKG_WHY", 13, "space"},
    {"PKG_WHY", 14, "trust"},
    {"PKG_WHY", 15, "older"},
    {"PKG_WHY", 16, "pin"},
    {"PKG_WHY", 17, "board"},
    {"PKG_WHY", 18, "key"},
    {"PKG_WHY", 19, "handoff"},
    {"PKG_WHY", 20, "rescue"},
    {"PKG_WHY", 21, "kept"},
    {"PKG_WHY", 22, "other"},
    {"PKG_WHY", 23, "back"},
    {"PKG_WHY", 24, "keep"},
    {"FETCH_KIND", 0, "lyrics"},
    {"FETCH_KIND", 1, "artist"},
    {"FETCH_KIND", 2, "cover"},
    {"FETCH_SRC", 0, "lrclib"},
    {"FETCH_SRC", 1, "netease"},
    {"FETCH_SRC", 2, "lrcred"},
    {"FETCH_SRC", 3, "musicbrainz"},
    {"FETCH_SRC", 4, "wikimedia"},
    {"FETCH_SRC", 5, "theaudiodb"},
    {"FETCH_SRC", 6, "discogs"},
    {"FETCH_SRC", 7, "deezer"},
    {"FETCH_SRC", 8, "hand"},
    {"PROV_BY", 0, "unknown"},
    {"PROV_BY", 1, "phone"},
    {"PROV_BY", 2, "unit"},
    {"PROV_BY", 3, "service"},
    {"PROV_BY", 4, "dev"},
    {"PROV_BY", 5, "web"},
    {"HEART", 0, "none"},
    {"HEART", 1, "favorite"},
    {"HEART", 2, "disliked"},
    {"WEB_SCROB_ROW", 0, "hidden"},
    {"WEB_SCROB_ROW", 1, "signedOut"},
    {"WEB_SCROB_ROW", 2, "signingIn"},
    {"WEB_SCROB_ROW", 3, "user"},
    {"WEB_SCROB_ROW", 4, "again"},
    {"WEB_SCROB_ROW", 5, "paused"},
    {"WEB_SCROB_ROW", 6, "phoneInUse"},
    {"WEB_SCROB_ROW", 7, "waiting"},
    {"WEB_SCROB_ROW", 8, "phoneUser"},
    {"WEB_SCROB_SIGN", 0, "none"},
    {"WEB_SCROB_SIGN", 1, "starting"},
    {"WEB_SCROB_SIGN", 2, "pending"},
    {"WEB_SCROB_SIGN", 3, "done"},
    {"WEB_SCROB_SIGN", 4, "failed"},
    {"WEB_SCROB_SIGN", 5, "offline"},
    {"WEB_SCROB_SIGN", 6, "cancelled"},
    {"BOOK_RESULT", 0, "shelved"},
    {"BOOK_RESULT", 1, "refused"},
    {"LOW_POWER", 0, "off"},
    {"LOW_POWER", 1, "linked"},
    {"LOW_POWER", 2, "resting"},
    {"FEATURE2", 0, "lowPower"},
    {"FEATURE2", 1, "syncRun"},
    {"SYNC_MODE", 0, "fill"},
    {"SYNC_MODE", 1, "same"},
    {"SYNC_MODE", 2, "match"},
    {"SYNC_WINDOW", 0, "none"},
    {"SYNC_WINDOW", 1, "ready"},
    {"SYNC_WINDOW", 2, "starting"},
    {"SYNC_WINDOW", 3, "searching"},
    {"SYNC_WINDOW", 4, "waiting"},
    {"SYNC_WINDOW", 5, "running"},
    {"SYNC_WINDOW", 6, "done"},
    {"SYNC_WINDOW", 7, "failed"},
    {"SYNC_WINDOW", 8, "noWifi"},
    {"SYNC_WINDOW", 9, "stopped"},
    {"ADDR_KIND", 0, "station"},
    {"ADDR_CMD", 0, "page"},
    {"ADDR_CMD", 1, "add"},
    {"ADDR_CMD", 2, "change"},
    {"ADDR_CMD", 3, "remove"},
    {"ADDR_CMD", 4, "play"},
};
inline constexpr int kEnumCount = 262;

inline constexpr Msg kMsgs[] = {
    {"HELLO", 0x01, "app", "req"},
    {"PING", 0x02, "both", "req"},
    {"BYE", 0x03, "dev", "push"},
    {"STATE", 0x10, "dev", "push"},
    {"SCHEMA", 0x11, "dev", "push"},
    {"SETTINGS", 0x12, "dev", "push"},
    {"EQ", 0x13, "dev", "push"},
    {"QUEUE", 0x14, "dev", "push"},
    {"LIB", 0x15, "dev", "push"},
    {"LIVE", 0x16, "dev", "push"},
    {"TRANSPORT", 0x20, "app", "req"},
    {"VOLUME", 0x21, "app", "req"},
    {"SET", 0x22, "app", "req"},
    {"DRAFT", 0x23, "app", "req"},
    {"EQ_SET", 0x24, "app", "req"},
    {"PLAY", 0x25, "app", "req"},
    {"QUEUE_OP", 0x26, "app", "req"},
    {"LIB_GET", 0x27, "app", "req"},
    {"ACTION", 0x28, "app", "req"},
    {"ART_GET", 0x29, "app", "req"},
    {"LRC_PUT", 0x2a, "app", "req"},
    {"LRC_DEL", 0x2b, "app", "req"},
    {"UPD_BEGIN", 0x2c, "app", "req"},
    {"UPD_DATA", 0x2d, "app", "push"},
    {"UPD_END", 0x2e, "app", "req"},
    {"UPD_ABORT", 0x2f, "dev", "push"},
    {"IMG_BEGIN", 0x30, "app", "req"},
    {"IMG_DATA", 0x32, "app", "push"},
    {"IMG_END", 0x33, "app", "req"},
    {"IMG_LIST", 0x34, "app", "req"},
    {"IMG_DEL", 0x35, "app", "req"},
    {"IMG_ABORT", 0x36, "dev", "push"},
    {"EQ_PRESET", 0x37, "app", "req"},
    {"ART_BLOCK", 0x38, "dev", "req"},
    {"LYR_GET", 0x39, "app", "req"},
    {"ART_PICK", 0x3a, "dev", "req"},
    {"IMG_TAG", 0x3b, "app", "req"},
    {"LYR_OFFSET", 0x3c, "app", "req"},
    {"PLAYLOG_GET", 0x3d, "app", "req"},
    {"PLAYLOG_ACK", 0x3e, "app", "req"},
    {"STREAM_READ", 0x3f, "dev", "req"},
    {"STREAM_CANCEL", 0x40, "dev", "push"},
    {"PHONE_LIST", 0x41, "app", "req"},
    {"PHONE_ART", 0x42, "dev", "req"},
    {"SVC_LOGIN", 0x43, "dev", "push"},
    {"SVC_LOGIN_END", 0x44, "dev", "push"},
    {"SVC_PKCE", 0x45, "dev", "req"},
    {"SVC_KEYS", 0x46, "app", "req"},
    {"RECEIVER_MODE", 0x47, "app", "req"},
    {"SVC_LOGIN_START", 0x48, "app", "req"},
    {"SVC_LOGOUT", 0x49, "app", "req"},
    {"SVC_STATE", 0x4a, "dev", "push"},
    {"APP_BEGIN", 0x4b, "app", "req"},
    {"APP_DATA", 0x4c, "app", "push"},
    {"APP_END", 0x4d, "app", "req"},
    {"APP_ABORT", 0x4e, "dev", "push"},
    {"APP_STATE", 0x4f, "dev", "push"},
    {"LIB_DELETE", 0x50, "app", "req"},
    {"BIND_ASK", 0x51, "app", "req"},
    {"SCROB_AUTH", 0x52, "app", "req"},
    {"QP_GET", 0x53, "app", "req"},
    {"QP_PIN", 0x54, "app", "req"},
    {"PL_EDIT", 0x55, "app", "req"},
    {"TRACK_INFO", 0x56, "app", "req"},
    {"WEB_PAIR_BEGIN", 0x57, "app", "req"},
    {"WEB_PAIR_END", 0x58, "app", "req"},
    {"WEB_AUTH", 0x59, "app", "req"},
    {"WEB_SEALED", 0x5a, "app", "push"},
    {"DEV_NAME", 0x5b, "app", "req"},
    {"STORAGE_GET", 0x5c, "app", "req"},
    {"CARD_LIST", 0x5d, "app", "req"},
    {"TRASH_LIST", 0x5e, "app", "req"},
    {"CARD_OP", 0x5f, "app", "req"},
    {"CARD_PUT", 0x60, "app", "req"},
    {"CARD_DATA", 0x61, "app", "push"},
    {"CARD_MARK", 0x62, "app", "req"},
    {"CARD_END", 0x63, "app", "req"},
    {"CARD_ACK", 0x64, "dev", "push"},
    {"WEB_ACCOUNT", 0x65, "app", "req"},
    {"WEB_LOGIN_INFO", 0x66, "app", "req"},
    {"WEB_LOGIN_BEGIN", 0x67, "app", "req"},
    {"WEB_LOGIN_END", 0x68, "app", "req"},
    {"WEB_PLAY", 0x69, "app", "req"},
    {"WEB_PLAYED", 0x6a, "app", "push"},
    {"WEB_PLAY_END", 0x6b, "both", "push"},
    {"CARD_PLAN", 0x6c, "app", "req"},
    {"LIB_INDEX", 0x6d, "app", "req"},
    {"WEB_REMOTE", 0x6e, "dev", "push"},
    {"UPD_NOTICE", 0x6f, "app", "req"},
    {"UPD_WANT", 0x70, "dev", "req"},
    {"UPD_WANT_FAIL", 0x71, "app", "push"},
    {"WEB_SCROB_GET", 0x72, "app", "req"},
    {"WEB_SCROB_LASTFM", 0x73, "app", "req"},
    {"WEB_SCROB_LB", 0x74, "app", "req"},
    {"WEB_SCROB_OUT", 0x75, "app", "req"},
    {"WEB_SCROB", 0x76, "dev", "push"},
    {"PKG_BEGIN", 0x7b, "app", "req"},
    {"PKG_DATA", 0x7c, "app", "push"},
    {"PKG_END", 0x7d, "app", "req"},
    {"PKG_ABORT", 0x7e, "dev", "push"},
    {"LRC_DOC", 0x7f, "app", "req"},
    {"FETCH_SKIP", 0x80, "app", "req"},
    {"LOGS_GET", 0x81, "app", "req"},
    {"CARD_GET", 0x82, "app", "req"},
    {"BOOK_BEGIN", 0x83, "app", "req"},
    {"BOOK_DATA", 0x84, "app", "push"},
    {"BOOK_END", 0x85, "app", "req"},
    {"BOOK_ABORT", 0x86, "dev", "push"},
    {"BOOK_STATE", 0x87, "dev", "push"},
    {"PHOTO_GET", 0x88, "app", "req"},
    {"TAG_GET", 0x89, "app", "req"},
    {"TAG_SET", 0x8a, "app", "req"},
    {"TAG_STATE", 0x8b, "dev", "push"},
    {"TAG_FIND", 0x8c, "app", "req"},
    {"TAG_SONGS", 0x8d, "app", "req"},
    {"ADDR_LIST", 0x8f, "dev", "push"},
    {"ADDR_OP", 0x90, "app", "req"},
    {"SYNC_STATE", 0x92, "both", "push"},
    {"SYNC_GROUP", 0x93, "both", "push"},
    {"SYNC_LIST", 0x94, "both", "req"},
    {"SYNC_GET", 0x95, "both", "req"},
    {"SYNC_DONE", 0x96, "both", "push"},
    {"SYNC_INFO", 0x98, "app", "req"},
    {"SYNC_CFG", 0x99, "app", "req"},
    {"SYNC_VIEW", 0x9a, "dev", "push"},
    {"SYNC_RUN", 0x9b, "app", "req"},
};
inline constexpr int kMsgCount = 126;

inline constexpr Tag kTags[] = {
    {"HELLO", 1, "magic", "u32", Kind::U32, false},
    {"HELLO", 2, "major", "u16", Kind::U16, false},
    {"HELLO", 3, "minor", "u16", Kind::U16, false},
    {"HELLO", 4, "appVersion", "str", Kind::Str, false},
    {"HELLO", 5, "features", "u64", Kind::U64, false},
    {"HELLO", 6, "features2", "u64", Kind::U64, false},
    {"HELLO.reply", 1, "magic", "u32", Kind::U32, false},
    {"HELLO.reply", 2, "major", "u16", Kind::U16, false},
    {"HELLO.reply", 3, "minor", "u16", Kind::U16, false},
    {"HELLO.reply", 4, "board", "str", Kind::Str, false},
    {"HELLO.reply", 5, "version", "str", Kind::Str, false},
    {"HELLO.reply", 6, "screenW", "u16", Kind::U16, false},
    {"HELLO.reply", 7, "screenH", "u16", Kind::U16, false},
    {"HELLO.reply", 8, "backdropW", "u16", Kind::U16, false},
    {"HELLO.reply", 9, "backdropH", "u16", Kind::U16, false},
    {"HELLO.reply", 10, "maxPayload", "u32", Kind::U32, false},
    {"HELLO.reply", 11, "idleMs", "u32", Kind::U32, false},
    {"HELLO.reply", 12, "busyMs", "u32", Kind::U32, false},
    {"HELLO.reply", 13, "features", "u64", Kind::U64, false},
    {"HELLO.reply", 14, "libRev", "u32", Kind::U32, false},
    {"HELLO.reply", 15, "settingsRev", "u32", Kind::U32, false},
    {"HELLO.reply", 16, "snapRev", "u32", Kind::U32, false},
    {"HELLO.reply", 17, "eqSlot", "EqSlot", Kind::Rec, true},
    {"HELLO.reply", 18, "bandTypes", "BAND_TYPE", Kind::Enum, true},
    {"HELLO.reply", 19, "phoneMime", "str", Kind::Str, true},
    {"HELLO.reply", 20, "phoneMaxRate", "u32", Kind::U32, false},
    {"HELLO.reply", 21, "phoneMaxBits", "u8", Kind::U8, false},
    {"HELLO.reply", 22, "service", "SvcInfo", Kind::Rec, true},
    {"HELLO.reply", 23, "bindToken", "bytes", Kind::Bytes, false},
    {"HELLO.reply", 24, "bootId", "u64", Kind::U64, false},
    {"HELLO.reply", 25, "webNonce", "bytes", Kind::Bytes, false},
    {"HELLO.reply", 26, "webId", "bytes", Kind::Bytes, false},
    {"HELLO.reply", 27, "webAccount", "bool", Kind::Bool, false},
    {"HELLO.reply", 28, "aboutLine", "AboutLine", Kind::Rec, true},
    {"HELLO.reply", 29, "imageBuild", "str", Kind::Str, false},
    {"HELLO.reply", 30, "imageVersion", "str", Kind::Str, false},
    {"HELLO.reply", 31, "pkgMinSeq", "u32", Kind::U32, false},
    {"HELLO.reply", 32, "pkgArmed", "str", Kind::Str, false},
    {"HELLO.reply", 33, "pkgGoMin", "u32", Kind::U32, false},
    {"HELLO.reply", 34, "pkgPrompt", "str", Kind::Str, false},
    {"HELLO.reply", 35, "pkgWent", "PkgWent", Kind::Rec, false},
    {"HELLO.reply", 36, "updateFile", "str", Kind::Str, false},
    {"HELLO.reply", 37, "playlistsOff", "bool", Kind::Bool, false},
    {"HELLO.reply", 38, "webUsbSetup", "bool", Kind::Bool, false},
    {"HELLO.reply", 39, "internal", "bool", Kind::Bool, false},
    {"HELLO.reply", 40, "logs", "bool", Kind::Bool, false},
    {"HELLO.reply", 41, "features2", "u64", Kind::U64, false},
    {"HELLO.reply", 42, "updateInside", "bool", Kind::Bool, false},
    {"HELLO.reply", 43, "bookMax", "u32", Kind::U32, false},
    {"HELLO.reply", 44, "imageLeft", "str", Kind::Str, false},
    {"HELLO.reply", 45, "devSync", "bool", Kind::Bool, false},
    {"HELLO.reply", 46, "noNet", "bool", Kind::Bool, false},
    {"BYE", 1, "reason", "BYE_REASON", Kind::Enum, false},
    {"BYE", 2, "major", "u16", Kind::U16, false},
    {"BYE", 3, "minor", "u16", Kind::U16, false},
    {"BYE", 4, "backMs", "u32", Kind::U32, false},
    {"BYE", 5, "taken", "bool", Kind::Bool, false},
    {"STATE", 1, "source", "SOURCE", Kind::Enum, false},
    {"STATE", 2, "output", "OUTPUT", Kind::Enum, false},
    {"STATE", 3, "track", "u64", Kind::U64, false},
    {"STATE", 4, "title", "str", Kind::Str, false},
    {"STATE", 5, "artist", "str", Kind::Str, false},
    {"STATE", 6, "artists", "str", Kind::Str, true},
    {"STATE", 7, "mbids", "str", Kind::Str, true},
    {"STATE", 8, "durationMs", "u32", Kind::U32, false},
    {"STATE", 9, "positionMs", "u32", Kind::U32, false},
    {"STATE", 10, "sampleMs", "u64", Kind::U64, false},
    {"STATE", 11, "sentMs", "u64", Kind::U64, false},
    {"STATE", 12, "playing", "bool", Kind::Bool, false},
    {"STATE", 13, "shuffle", "bool", Kind::Bool, false},
    {"STATE", 14, "repeat", "REPEAT", Kind::Enum, false},
    {"STATE", 15, "volume", "u16", Kind::U16, false},
    {"STATE", 16, "maxVolume", "u16", Kind::U16, false},
    {"STATE", 17, "battery", "u8", Kind::U8, false},
    {"STATE", 18, "queueRev", "u32", Kind::U32, false},
    {"STATE", 19, "slot", "u32", Kind::U32, false},
    {"STATE", 20, "slots", "u32", Kind::U32, false},
    {"STATE", 21, "libRev", "u32", Kind::U32, false},
    {"STATE", 22, "album", "str", Kind::Str, false},
    {"STATE", 23, "sleepLeftS", "u32", Kind::U32, false},
    {"STATE", 24, "charging", "bool", Kind::Bool, false},
    {"STATE", 25, "cardFreeMiB", "u32", Kind::U32, false},
    {"STATE", 26, "cardTotalMiB", "u32", Kind::U32, false},
    {"STATE", 27, "volumePct", "u8", Kind::U8, false},
    {"STATE", 28, "volumeStepPct", "u8", Kind::U8, false},
    {"STATE", 29, "lyrics", "bool", Kind::Bool, false},
    {"STATE", 30, "maxVolumePct", "u8", Kind::U8, false},
    {"STATE", 31, "favorite", "bool", Kind::Bool, false},
    {"STATE", 32, "snapRev", "u32", Kind::U32, false},
    {"STATE", 33, "lyricsPlain", "bool", Kind::Bool, false},
    {"STATE", 34, "lyricsCrc", "u32", Kind::U32, false},
    {"STATE", 35, "positionHeld", "bool", Kind::Bool, false},
    {"STATE", 36, "eqSlot", "str", Kind::Str, false},
    {"STATE", 37, "card", "CARD", Kind::Enum, false},
    {"STATE", 38, "lyricsOffsetMs", "i32", Kind::I32, false},
    {"STATE", 39, "receiver", "bool", Kind::Bool, false},
    {"STATE", 40, "playLogSeq", "u32", Kind::U32, false},
    {"STATE", 41, "phoneName", "str", Kind::Str, false},
    {"STATE", 42, "phoneArtCrc", "u32", Kind::U32, false},
    {"STATE", 43, "phoneTrackNo", "u32", Kind::U32, false},
    {"STATE", 44, "phoneTracks", "u32", Kind::U32, false},
    {"STATE", 45, "phoneFile", "u64", Kind::U64, false},
    {"STATE", 46, "buffering", "bool", Kind::Bool, false},
    {"STATE", 47, "aheadMs", "u32", Kind::U32, false},
    {"STATE", 48, "imgHold", "bool", Kind::Bool, false},
    {"STATE", 49, "updHold", "bool", Kind::Bool, false},
    {"STATE", 50, "eqEarSlot", "str", Kind::Str, false},
    {"STATE", 51, "service", "str", Kind::Str, false},
    {"STATE", 52, "serviceKey", "u64", Kind::U64, false},
    {"STATE", 53, "cardLogSeq", "u32", Kind::U32, false},
    {"STATE", 54, "scrobAuthRev", "u32", Kind::U32, false},
    {"STATE", 55, "scrobRefused", "u8", Kind::U8, false},
    {"STATE", 56, "qpRev", "u32", Kind::U32, false},
    {"STATE", 57, "scanFound", "u32", Kind::U32, false},
    {"STATE", 58, "book", "bool", Kind::Bool, false},
    {"STATE", 59, "speedPct", "u16", Kind::U16, false},
    {"STATE", 60, "sleepEnd", "bool", Kind::Bool, false},
    {"STATE", 61, "scanFailed", "bool", Kind::Bool, false},
    {"STATE", 62, "listKey", "str", Kind::Str, false},
    {"STATE", 63, "genre", "str", Kind::Str, false},
    {"STATE", 64, "folder", "str", Kind::Str, false},
    {"STATE", 65, "albumKey", "str", Kind::Str, false},
    {"STATE", 66, "aboutLine", "AboutLine", Kind::Rec, true},
    {"STATE", 67, "appsWord", "str", Kind::Str, false},
    {"STATE", 68, "scrobParked", "u8", Kind::U8, false},
    {"STATE", 69, "scrobWord", "str", Kind::Str, false},
    {"STATE", 71, "lyricsSyl", "u8", Kind::U8, false},
    {"STATE", 72, "lyricsCrcFull", "u32", Kind::U32, false},
    {"STATE", 73, "isrc", "str", Kind::Str, false},
    {"STATE", 74, "lyricsFrom", "FETCH_SRC", Kind::Enum, false},
    {"STATE", 75, "lyricsWant", "bool", Kind::Bool, false},
    {"STATE", 76, "artRev", "u32", Kind::U32, false},
    {"STATE", 77, "cardQueue", "bool", Kind::Bool, false},
    {"STATE", 78, "heart", "HEART", Kind::Enum, false},
    {"STATE", 79, "lowPower", "LOW_POWER", Kind::Enum, false},
    {"STATE", 80, "waitMs", "u32", Kind::U32, false},
    {"STATE", 81, "ahead", "QueueItem", Kind::Rec, true},
    {"STATE", 82, "playMs", "u32", Kind::U32, false},
    {"STATE", 84, "syncRun", "SyncRun", Kind::Rec, false},
    {"STATE", 85, "volRev", "u32", Kind::U32, false},
    {"SCHEMA", 1, "pivot", "str", Kind::Str, false},
    {"SCHEMA", 2, "offset", "u32", Kind::U32, false},
    {"SCHEMA", 3, "total", "u32", Kind::U32, false},
    {"SCHEMA", 4, "more", "bool", Kind::Bool, false},
    {"SCHEMA", 5, "row", "Row", Kind::Rec, true},
    {"SCHEMA", 6, "rev", "u32", Kind::U32, false},
    {"SCHEMA", 7, "pivotIndex", "u8", Kind::U8, false},
    {"SCHEMA", 8, "pivotCount", "u8", Kind::U8, false},
    {"SETTINGS", 1, "rev", "u32", Kind::U32, false},
    {"SETTINGS", 2, "text", "str", Kind::Str, false},
    {"EQ", 1, "output", "EQ_OUTPUT", Kind::Enum, false},
    {"EQ", 2, "key", "str", Kind::Str, false},
    {"EQ", 3, "profile", "EqName", Kind::Rec, true},
    {"EQ", 4, "ints", "Profile", Kind::Rec, false},
    {"EQ", 5, "offset", "u32", Kind::U32, false},
    {"EQ", 6, "total", "u32", Kind::U32, false},
    {"EQ", 7, "more", "bool", Kind::Bool, false},
    {"EQ", 8, "slot", "str", Kind::Str, false},
    {"EQ", 9, "mode", "EQ_MODE", Kind::Enum, false},
    {"EQ", 10, "graphicKey", "str", Kind::Str, false},
    {"EQ", 11, "graphicName", "EqName", Kind::Rec, true},
    {"EQ", 12, "gains", "Graphic", Kind::Rec, false},
    {"EQ", 13, "graphicOffset", "u32", Kind::U32, false},
    {"EQ", 14, "graphicTotal", "u32", Kind::U32, false},
    {"EQ", 15, "on", "bool", Kind::Bool, false},
    {"EQ", 16, "target", "u32", Kind::U32, false},
    {"EQ", 17, "headset", "str", Kind::Str, false},
    {"EQ", 18, "gainMin10", "i32", Kind::I32, false},
    {"EQ", 19, "gainMax10", "i32", Kind::I32, false},
    {"EQ", 20, "origin", "str", Kind::Str, false},
    {"EQ", 21, "total10", "i32", Kind::I32, false},
    {"EQ", 22, "totalOff", "str", Kind::Str, false},
    {"EQ", 23, "peak10", "i32", Kind::I32, false},
    {"EQ", 24, "act", "EQ_PRESET_OP", Kind::Enum, true},
    {"QUEUE", 1, "rev", "u32", Kind::U32, false},
    {"QUEUE", 2, "offset", "u32", Kind::U32, false},
    {"QUEUE", 3, "total", "u32", Kind::U32, false},
    {"QUEUE", 4, "more", "bool", Kind::Bool, false},
    {"QUEUE", 5, "item", "QueueItem", Kind::Rec, true},
    {"LIB", 1, "libRev", "u32", Kind::U32, false},
    {"LIB", 2, "view", "VIEW", Kind::Enum, false},
    {"LIB", 3, "parent", "str", Kind::Str, false},
    {"LIB", 4, "offset", "u32", Kind::U32, false},
    {"LIB", 5, "total", "u32", Kind::U32, false},
    {"LIB", 6, "more", "bool", Kind::Bool, false},
    {"LIB", 7, "row", "LibRow", Kind::Rec, true},
    {"LIB", 8, "snapRev", "u32", Kind::U32, false},
    {"LIB", 9, "section", "LibSection", Kind::Rec, true},
    {"LIVE", 1, "rev", "u32", Kind::U32, false},
    {"LIVE", 2, "text", "str", Kind::Str, false},
    {"TRANSPORT", 1, "cmd", "TRANSPORT_CMD", Kind::Enum, false},
    {"TRANSPORT", 2, "seekMs", "u32", Kind::U32, false},
    {"TRANSPORT", 3, "on", "bool", Kind::Bool, false},
    {"TRANSPORT", 4, "repeat", "REPEAT", Kind::Enum, false},
    {"TRANSPORT", 5, "skipMs", "i32", Kind::I32, false},
    {"TRANSPORT", 6, "speedPct", "u16", Kind::U16, false},
    {"TRANSPORT", 7, "track", "u64", Kind::U64, false},
    {"TRANSPORT", 8, "key", "u32", Kind::U32, false},
    {"TRANSPORT", 9, "cmdId", "u64", Kind::U64, false},
    {"VOLUME", 1, "set", "u16", Kind::U16, false},
    {"VOLUME", 2, "step", "i32", Kind::I32, false},
    {"VOLUME", 3, "percent", "u8", Kind::U8, false},
    {"VOLUME", 4, "cmdId", "u64", Kind::U64, false},
    {"VOLUME", 5, "volRev", "u32", Kind::U32, false},
    {"SET", 1, "text", "str", Kind::Str, false},
    {"SET", 2, "cmdId", "u64", Kind::U64, false},
    {"SET.reply", 1, "rev", "u32", Kind::U32, false},
    {"SET.reply", 2, "kept", "str", Kind::Str, true},
    {"SET.reply", 3, "refused", "str", Kind::Str, true},
    {"DRAFT", 1, "kind", "DRAFT_KIND", Kind::Enum, false},
    {"DRAFT", 2, "value", "str", Kind::Str, false},
    {"DRAFT", 3, "role", "BT_ROLE", Kind::Enum, false},
    {"DRAFT", 4, "minutes", "u32", Kind::U32, false},
    {"DRAFT", 5, "unixS", "i64", Kind::I64, false},
    {"DRAFT", 6, "zoneS", "i32", Kind::I32, false},
    {"DRAFT", 7, "automatic", "bool", Kind::Bool, false},
    {"DRAFT", 8, "sleepEnd", "bool", Kind::Bool, false},
    {"DRAFT", 9, "cmdId", "u64", Kind::U64, false},
    {"DRAFT.reply", 1, "status", "DRAFT_STATUS", Kind::Enum, false},
    {"EQ_SET", 1, "output", "EQ_OUTPUT", Kind::Enum, false},
    {"EQ_SET", 2, "key", "str", Kind::Str, false},
    {"EQ_SET", 3, "ints", "Profile", Kind::Rec, false},
    {"EQ_SET", 4, "slot", "str", Kind::Str, false},
    {"EQ_SET", 5, "mode", "EQ_MODE", Kind::Enum, false},
    {"EQ_SET", 6, "graphicKey", "str", Kind::Str, false},
    {"EQ_SET", 7, "gains", "Graphic", Kind::Rec, false},
    {"EQ_SET", 8, "on", "bool", Kind::Bool, false},
    {"EQ_SET", 9, "target", "u32", Kind::U32, false},
    {"EQ_SET", 10, "cmdId", "u64", Kind::U64, false},
    {"PLAY", 1, "view", "VIEW", Kind::Enum, false},
    {"PLAY", 2, "parent", "str", Kind::Str, false},
    {"PLAY", 3, "libRev", "u32", Kind::U32, false},
    {"PLAY", 4, "start", "u32", Kind::U32, false},
    {"PLAY", 5, "shuffle", "bool", Kind::Bool, false},
    {"PLAY", 6, "track", "u64", Kind::U64, true},
    {"PLAY", 7, "snapRev", "u32", Kind::U32, false},
    {"PLAY", 8, "phoneList", "u32", Kind::U32, false},
    {"PLAY", 9, "service", "str", Kind::Str, false},
    {"PLAY", 10, "serviceKey", "u64", Kind::U64, false},
    {"PLAY", 11, "startMs", "u32", Kind::U32, false},
    {"PLAY", 12, "paused", "bool", Kind::Bool, false},
    {"PLAY", 13, "order", "u16", Kind::U16, true},
    {"PLAY", 14, "fromPlay", "u32", Kind::U32, false},
    {"PLAY", 15, "origins", "str", Kind::Str, true},
    {"PLAY", 16, "entryOrigin", "u16", Kind::U16, true},
    {"PLAY", 17, "dropMissing", "bool", Kind::Bool, false},
    {"PLAY", 18, "whole", "bool", Kind::Bool, false},
    {"PLAY", 19, "fromStart", "bool", Kind::Bool, false},
    {"PLAY", 20, "cmdId", "u64", Kind::U64, false},
    {"QUEUE_OP", 1, "cmd", "QUEUE_CMD", Kind::Enum, false},
    {"QUEUE_OP", 2, "rev", "u32", Kind::U32, false},
    {"QUEUE_OP", 3, "offset", "u32", Kind::U32, false},
    {"QUEUE_OP", 4, "count", "u32", Kind::U32, false},
    {"QUEUE_OP", 5, "slot", "u32", Kind::U32, false},
    {"QUEUE_OP", 6, "to", "u32", Kind::U32, false},
    {"QUEUE_OP", 7, "track", "u64", Kind::U64, true},
    {"QUEUE_OP", 8, "view", "VIEW", Kind::Enum, false},
    {"QUEUE_OP", 9, "parent", "str", Kind::Str, false},
    {"QUEUE_OP", 10, "libRev", "u32", Kind::U32, false},
    {"QUEUE_OP", 11, "snapRev", "u32", Kind::U32, false},
    {"QUEUE_OP", 12, "phoneList", "u32", Kind::U32, false},
    {"QUEUE_OP", 13, "startMs", "u32", Kind::U32, false},
    {"QUEUE_OP", 14, "paused", "bool", Kind::Bool, false},
    {"QUEUE_OP", 15, "fromPlay", "u32", Kind::U32, false},
    {"QUEUE_OP", 16, "cmdId", "u64", Kind::U64, false},
    {"QUEUE_OP.reply", 1, "added", "u32", Kind::U32, false},
    {"QUEUE_OP.reply", 2, "rev", "u32", Kind::U32, false},
    {"LIB_GET", 1, "view", "VIEW", Kind::Enum, false},
    {"LIB_GET", 2, "parent", "str", Kind::Str, false},
    {"LIB_GET", 3, "offset", "u32", Kind::U32, false},
    {"LIB_GET", 4, "count", "u32", Kind::U32, false},
    {"LIB_GET", 5, "libRev", "u32", Kind::U32, false},
    {"LIB_GET", 6, "snapRev", "u32", Kind::U32, false},
    {"LIB_GET.reply", 1, "next", "u32", Kind::U32, false},
    {"ACTION", 1, "cmd", "ACTION_CMD", Kind::Enum, false},
    {"ACTION", 2, "track", "u64", Kind::U64, false},
    {"ACTION", 3, "service", "str", Kind::Str, false},
    {"ACTION", 4, "serviceKey", "u64", Kind::U64, false},
    {"ACTION", 5, "heart", "HEART", Kind::Enum, false},
    {"ACTION", 6, "cmdId", "u64", Kind::U64, false},
    {"ART_GET", 1, "track", "u64", Kind::U64, false},
    {"ART_GET", 2, "px", "u16", Kind::U16, false},
    {"ART_GET", 3, "offset", "u32", Kind::U32, false},
    {"ART_GET", 4, "have", "u32", Kind::U32, false},
    {"ART_GET", 5, "service", "str", Kind::Str, false},
    {"ART_GET", 6, "serviceKey", "u64", Kind::U64, false},
    {"ART_GET.reply", 1, "crc", "u32", Kind::U32, false},
    {"ART_GET.reply", 2, "total", "u32", Kind::U32, false},
    {"ART_GET.reply", 3, "w", "u16", Kind::U16, false},
    {"ART_GET.reply", 4, "h", "u16", Kind::U16, false},
    {"ART_GET.reply", 5, "offset", "u32", Kind::U32, false},
    {"ART_GET.reply", 6, "data", "bytes", Kind::Bytes, false},
    {"ART_GET.reply", 7, "art", "u64", Kind::U64, false},
    {"LRC_PUT", 1, "track", "u64", Kind::U64, false},
    {"LRC_PUT", 2, "libRev", "u32", Kind::U32, false},
    {"LRC_PUT", 3, "text", "bytes", Kind::Bytes, false},
    {"LRC_PUT", 4, "crc", "u32", Kind::U32, false},
    {"LRC_PUT", 5, "snapRev", "u32", Kind::U32, false},
    {"LRC_PUT", 6, "phoneFile", "u64", Kind::U64, false},
    {"LRC_PUT", 7, "src", "FETCH_SRC", Kind::Enum, false},
    {"LRC_PUT.reply", 1, "lyrics", "bool", Kind::Bool, false},
    {"LRC_PUT.reply", 2, "lyricsPlain", "bool", Kind::Bool, false},
    {"LRC_PUT.reply", 3, "lyricsSyl", "u8", Kind::U8, false},
    {"LRC_DEL", 1, "track", "u64", Kind::U64, false},
    {"LRC_DEL", 2, "phoneFile", "u64", Kind::U64, false},
    {"LRC_DEL", 3, "crc", "u32", Kind::U32, false},
    {"LRC_DEL", 4, "offsetMs", "i32", Kind::I32, false},
    {"LRC_DEL.reply", 1, "lyrics", "bool", Kind::Bool, false},
    {"LRC_DEL.reply", 2, "lyricsPlain", "bool", Kind::Bool, false},
    {"UPD_BEGIN", 1, "board", "str", Kind::Str, false},
    {"UPD_BEGIN", 2, "size", "u32", Kind::U32, false},
    {"UPD_BEGIN", 3, "md5", "str", Kind::Str, false},
    {"UPD_BEGIN", 4, "sig", "bytes", Kind::Bytes, false},
    {"UPD_BEGIN.reply", 1, "offset", "u32", Kind::U32, false},
    {"UPD_DATA", 1, "offset", "u32", Kind::U32, false},
    {"UPD_DATA", 2, "data", "bytes", Kind::Bytes, false},
    {"UPD_END", 1, "md5", "str", Kind::Str, false},
    {"UPD_ABORT", 1, "offset", "u32", Kind::U32, false},
    {"UPD_ABORT", 2, "code", "ABORT_CODE", Kind::Enum, false},
    {"IMG_BEGIN", 1, "kind", "IMG_KIND", Kind::Enum, false},
    {"IMG_BEGIN", 2, "name", "str", Kind::Str, false},
    {"IMG_BEGIN", 3, "mbid", "str", Kind::Str, false},
    {"IMG_BEGIN", 4, "total", "u32", Kind::U32, false},
    {"IMG_BEGIN", 5, "crc", "u32", Kind::U32, false},
    {"IMG_BEGIN", 6, "w", "u16", Kind::U16, false},
    {"IMG_BEGIN", 7, "h", "u16", Kind::U16, false},
    {"IMG_BEGIN", 8, "wrongArtist", "bool", Kind::Bool, false},
    {"IMG_BEGIN", 9, "source", "str", Kind::Str, false},
    {"IMG_BEGIN", 10, "credit", "str", Kind::Str, false},
    {"IMG_BEGIN", 11, "origin", "IMG_ORIGIN", Kind::Enum, false},
    {"IMG_BEGIN", 12, "focusX", "u16", Kind::U16, false},
    {"IMG_BEGIN", 13, "focusY", "u16", Kind::U16, false},
    {"IMG_BEGIN", 14, "full", "bool", Kind::Bool, false},
    {"IMG_BEGIN.reply", 1, "offset", "u32", Kind::U32, false},
    {"IMG_BEGIN.reply", 2, "crc", "u32", Kind::U32, false},
    {"IMG_DATA", 1, "offset", "u32", Kind::U32, false},
    {"IMG_DATA", 2, "data", "bytes", Kind::Bytes, false},
    {"IMG_END", 1, "crc", "u32", Kind::U32, false},
    {"IMG_LIST", 1, "offset", "u32", Kind::U32, false},
    {"IMG_LIST", 2, "count", "u32", Kind::U32, false},
    {"IMG_LIST.reply", 1, "offset", "u32", Kind::U32, false},
    {"IMG_LIST.reply", 2, "total", "u32", Kind::U32, false},
    {"IMG_LIST.reply", 3, "more", "bool", Kind::Bool, false},
    {"IMG_LIST.reply", 4, "entry", "ImgEntry", Kind::Rec, true},
    {"IMG_LIST.reply", 5, "bytes", "u64", Kind::U64, false},
    {"IMG_LIST.reply", 6, "cap", "u64", Kind::U64, false},
    {"IMG_LIST.reply", 7, "srcRoom", "u64", Kind::U64, false},
    {"IMG_DEL", 1, "name", "str", Kind::Str, false},
    {"IMG_ABORT", 1, "name", "str", Kind::Str, false},
    {"IMG_ABORT", 2, "offset", "u32", Kind::U32, false},
    {"IMG_ABORT", 3, "code", "ABORT_CODE", Kind::Enum, false},
    {"EQ_PRESET", 1, "op", "EQ_PRESET_OP", Kind::Enum, false},
    {"EQ_PRESET", 2, "output", "EQ_OUTPUT", Kind::Enum, false},
    {"EQ_PRESET", 3, "key", "str", Kind::Str, false},
    {"EQ_PRESET", 4, "name", "str", Kind::Str, false},
    {"EQ_PRESET", 5, "ints", "Profile", Kind::Rec, false},
    {"EQ_PRESET", 6, "replace", "bool", Kind::Bool, false},
    {"EQ_PRESET", 7, "slot", "str", Kind::Str, false},
    {"EQ_PRESET", 8, "mode", "EQ_MODE", Kind::Enum, false},
    {"EQ_PRESET", 9, "gains", "Graphic", Kind::Rec, false},
    {"EQ_PRESET", 10, "target", "u32", Kind::U32, false},
    {"EQ_PRESET", 11, "cmdId", "u64", Kind::U64, false},
    {"EQ_PRESET.reply", 1, "key", "str", Kind::Str, false},
    {"EQ_PRESET.reply", 2, "file", "str", Kind::Str, false},
    {"ART_BLOCK", 1, "cmd", "BLOCK_CMD", Kind::Enum, false},
    {"ART_BLOCK", 2, "name", "str", Kind::Str, false},
    {"ART_BLOCK", 3, "mbid", "str", Kind::Str, false},
    {"ART_BLOCK", 4, "crc", "u32", Kind::U32, false},
    {"LYR_GET", 1, "track", "u64", Kind::U64, false},
    {"LYR_GET", 2, "offset", "u32", Kind::U32, false},
    {"LYR_GET", 3, "have", "u32", Kind::U32, false},
    {"LYR_GET", 4, "phoneFile", "u64", Kind::U64, false},
    {"LYR_GET", 5, "haveFull", "u32", Kind::U32, false},
    {"LYR_GET", 6, "service", "str", Kind::Str, false},
    {"LYR_GET", 7, "serviceKey", "u64", Kind::U64, false},
    {"LYR_GET.reply", 1, "crc", "u32", Kind::U32, false},
    {"LYR_GET.reply", 2, "kind", "LYRICS_KIND", Kind::Enum, false},
    {"LYR_GET.reply", 3, "total", "u32", Kind::U32, false},
    {"LYR_GET.reply", 4, "offset", "u32", Kind::U32, false},
    {"LYR_GET.reply", 5, "more", "bool", Kind::Bool, false},
    {"LYR_GET.reply", 6, "line", "LyrLine", Kind::Rec, true},
    {"LYR_GET.reply", 7, "offsetMs", "i32", Kind::I32, false},
    {"LYR_GET.reply", 8, "crcFull", "u32", Kind::U32, false},
    {"LYR_GET.reply", 9, "credit", "str", Kind::Str, false},
    {"ART_PICK", 1, "name", "str", Kind::Str, false},
    {"ART_PICK", 2, "mbid", "str", Kind::Str, false},
    {"ART_PICK.reply", 1, "shown", "bool", Kind::Bool, false},
    {"IMG_TAG", 1, "name", "str", Kind::Str, false},
    {"IMG_TAG", 2, "origin", "IMG_ORIGIN", Kind::Enum, false},
    {"LYR_OFFSET", 1, "track", "u64", Kind::U64, false},
    {"LYR_OFFSET", 2, "ms", "i32", Kind::I32, false},
    {"LYR_OFFSET.reply", 1, "ms", "i32", Kind::I32, false},
    {"PLAYLOG_GET", 1, "after", "u32", Kind::U32, false},
    {"PLAYLOG_GET", 2, "count", "u32", Kind::U32, false},
    {"PLAYLOG_GET", 3, "card", "bool", Kind::Bool, false},
    {"PLAYLOG_GET.reply", 1, "log", "u64", Kind::U64, false},
    {"PLAYLOG_GET.reply", 2, "newest", "u32", Kind::U32, false},
    {"PLAYLOG_GET.reply", 3, "more", "bool", Kind::Bool, false},
    {"PLAYLOG_GET.reply", 4, "entry", "PlayEntry", Kind::Rec, true},
    {"PLAYLOG_GET.reply", 5, "first", "u32", Kind::U32, false},
    {"PLAYLOG_GET.reply", 6, "held", "u32", Kind::U32, false},
    {"PLAYLOG_GET.reply", 7, "done", "ScrobDone", Kind::Rec, true},
    {"PLAYLOG_GET.reply", 8, "doneLost", "bool", Kind::Bool, false},
    {"PLAYLOG_GET.reply", 9, "zoneS", "i32", Kind::I32, false},
    {"PLAYLOG_ACK", 1, "log", "u64", Kind::U64, false},
    {"PLAYLOG_ACK", 2, "upTo", "u32", Kind::U32, false},
    {"PLAYLOG_ACK", 3, "card", "bool", Kind::Bool, false},
    {"PLAYLOG_ACK", 4, "doneUpTo", "u32", Kind::U32, false},
    {"STREAM_READ", 1, "file", "u64", Kind::U64, false},
    {"STREAM_READ", 2, "rev", "u64", Kind::U64, false},
    {"STREAM_READ", 3, "offset", "u64", Kind::U64, false},
    {"STREAM_READ", 4, "len", "u32", Kind::U32, false},
    {"STREAM_READ", 5, "landed", "u64", Kind::U64, false},
    {"STREAM_READ.reply", 1, "offset", "u64", Kind::U64, false},
    {"STREAM_READ.reply", 2, "size", "u64", Kind::U64, false},
    {"STREAM_READ.reply", 3, "data", "bytes", Kind::Bytes, false},
    {"STREAM_CANCEL", 1, "seq", "u16", Kind::U16, true},
    {"PHONE_LIST", 1, "list", "u32", Kind::U32, false},
    {"PHONE_LIST", 2, "offset", "u32", Kind::U32, false},
    {"PHONE_LIST", 3, "total", "u32", Kind::U32, false},
    {"PHONE_LIST", 4, "item", "PhoneItem", Kind::Rec, true},
    {"PHONE_ART", 1, "art", "str", Kind::Str, false},
    {"PHONE_ART", 2, "px", "u16", Kind::U16, false},
    {"PHONE_ART", 3, "offset", "u32", Kind::U32, false},
    {"PHONE_ART", 4, "have", "u32", Kind::U32, false},
    {"PHONE_ART.reply", 1, "crc", "u32", Kind::U32, false},
    {"PHONE_ART.reply", 2, "total", "u32", Kind::U32, false},
    {"PHONE_ART.reply", 3, "w", "u16", Kind::U16, false},
    {"PHONE_ART.reply", 4, "h", "u16", Kind::U16, false},
    {"PHONE_ART.reply", 5, "offset", "u32", Kind::U32, false},
    {"PHONE_ART.reply", 6, "data", "bytes", Kind::Bytes, false},
    {"SVC_LOGIN", 1, "service", "str", Kind::Str, false},
    {"SVC_LOGIN", 2, "uri", "str", Kind::Str, false},
    {"SVC_LOGIN", 3, "host", "str", Kind::Str, false},
    {"SVC_LOGIN", 4, "userCode", "str", Kind::Str, false},
    {"SVC_LOGIN", 5, "expiresS", "u32", Kind::U32, false},
    {"SVC_LOGIN", 6, "seq", "u32", Kind::U32, false},
    {"SVC_LOGIN_END", 1, "service", "str", Kind::Str, false},
    {"SVC_LOGIN_END", 2, "seq", "u32", Kind::U32, false},
    {"SVC_LOGIN_END", 3, "result", "SVC_LOGIN_RESULT", Kind::Enum, false},
    {"SVC_LOGIN_END", 4, "reason", "str", Kind::Str, false},
    {"SVC_PKCE", 1, "service", "str", Kind::Str, false},
    {"SVC_PKCE", 2, "authorizeUrl", "str", Kind::Str, false},
    {"SVC_PKCE", 3, "host", "str", Kind::Str, false},
    {"SVC_PKCE", 4, "redirectPrefix", "str", Kind::Str, false},
    {"SVC_PKCE", 5, "seq", "u32", Kind::U32, false},
    {"SVC_PKCE.reply", 1, "redirect", "str", Kind::Str, false},
    {"SVC_KEYS", 1, "service", "str", Kind::Str, false},
    {"SVC_KEYS", 2, "key", "SvcKey", Kind::Rec, true},
    {"RECEIVER_MODE", 1, "on", "bool", Kind::Bool, false},
    {"SVC_LOGIN_START", 1, "service", "str", Kind::Str, false},
    {"SVC_LOGIN_START.reply", 1, "seq", "u32", Kind::U32, false},
    {"SVC_LOGOUT", 1, "service", "str", Kind::Str, false},
    {"SVC_LOGOUT", 2, "account", "str", Kind::Str, false},
    {"SVC_LOGOUT", 3, "downloads", "u32", Kind::U32, false},
    {"SVC_STATE", 1, "service", "SvcInfo", Kind::Rec, true},
    {"APP_BEGIN", 1, "id", "str", Kind::Str, false},
    {"APP_BEGIN", 2, "version", "u32", Kind::U32, false},
    {"APP_BEGIN", 3, "size", "u32", Kind::U32, false},
    {"APP_BEGIN", 4, "sha", "bytes", Kind::Bytes, false},
    {"APP_BEGIN.reply", 1, "offset", "u32", Kind::U32, false},
    {"APP_BEGIN.reply", 2, "stage", "u32", Kind::U32, false},
    {"APP_DATA", 1, "offset", "u32", Kind::U32, false},
    {"APP_DATA", 2, "data", "bytes", Kind::Bytes, false},
    {"APP_END", 1, "sha", "bytes", Kind::Bytes, false},
    {"APP_ABORT", 1, "offset", "u32", Kind::U32, false},
    {"APP_ABORT", 2, "code", "ABORT_CODE", Kind::Enum, false},
    {"APP_STATE", 1, "id", "str", Kind::Str, false},
    {"APP_STATE", 2, "version", "u32", Kind::U32, false},
    {"APP_STATE", 3, "state", "APP_RESULT", Kind::Enum, false},
    {"APP_STATE", 4, "text", "str", Kind::Str, false},
    {"APP_STATE", 5, "stage", "u32", Kind::U32, false},
    {"LIB_DELETE", 1, "track", "u64", Kind::U64, false},
    {"LIB_DELETE", 2, "album", "u64", Kind::U64, false},
    {"LIB_DELETE", 3, "count", "u32", Kind::U32, false},
    {"LIB_DELETE", 4, "snapRev", "u32", Kind::U32, false},
    {"LIB_DELETE", 5, "bindToken", "bytes", Kind::Bytes, false},
    {"LIB_DELETE", 6, "bootId", "u64", Kind::U64, false},
    {"LIB_DELETE", 7, "cmdId", "u64", Kind::U64, false},
    {"LIB_DELETE.reply", 1, "deleted", "u32", Kind::U32, false},
    {"LIB_DELETE.reply", 2, "failed", "u32", Kind::U32, false},
    {"BIND_ASK.reply", 1, "bindToken", "bytes", Kind::Bytes, false},
    {"SCROB_AUTH", 1, "rev", "u32", Kind::U32, false},
    {"SCROB_AUTH", 2, "enabled", "u8", Kind::U8, false},
    {"SCROB_AUTH", 3, "auth", "ScrobAuth", Kind::Rec, true},
    {"SCROB_AUTH", 4, "bindToken", "bytes", Kind::Bytes, false},
    {"QP_GET", 1, "offset", "u32", Kind::U32, false},
    {"QP_GET", 2, "count", "u32", Kind::U32, false},
    {"QP_GET", 3, "rev", "u32", Kind::U32, false},
    {"QP_GET", 4, "full", "bool", Kind::Bool, false},
    {"QP_GET.reply", 1, "rev", "u32", Kind::U32, false},
    {"QP_GET.reply", 2, "snapRev", "u32", Kind::U32, false},
    {"QP_GET.reply", 3, "offset", "u32", Kind::U32, false},
    {"QP_GET.reply", 4, "total", "u32", Kind::U32, false},
    {"QP_GET.reply", 5, "more", "bool", Kind::Bool, false},
    {"QP_GET.reply", 6, "item", "QpItem", Kind::Rec, true},
    {"QP_GET.reply", 7, "waiting", "bool", Kind::Bool, false},
    {"QP_GET.reply", 8, "counts", "u32", Kind::U32, true},
    {"QP_PIN", 1, "kind", "QP_KIND", Kind::Enum, false},
    {"QP_PIN", 2, "key", "str", Kind::Str, false},
    {"QP_PIN", 3, "on", "bool", Kind::Bool, false},
    {"QP_PIN", 4, "snapRev", "u32", Kind::U32, false},
    {"QP_PIN", 5, "cmdId", "u64", Kind::U64, false},
    {"QP_PIN.reply", 1, "rev", "u32", Kind::U32, false},
    {"PL_EDIT", 1, "op", "PL_OP", Kind::Enum, false},
    {"PL_EDIT", 2, "source", "str", Kind::Str, false},
    {"PL_EDIT", 3, "favorites", "bool", Kind::Bool, false},
    {"PL_EDIT", 4, "track", "u64", Kind::U64, true},
    {"PL_EDIT", 5, "view", "VIEW", Kind::Enum, false},
    {"PL_EDIT", 6, "parent", "str", Kind::Str, false},
    {"PL_EDIT", 7, "libRev", "u32", Kind::U32, false},
    {"PL_EDIT", 8, "snapRev", "u32", Kind::U32, false},
    {"PL_EDIT", 9, "row", "u32", Kind::U32, false},
    {"PL_EDIT", 10, "step", "i32", Kind::I32, false},
    {"PL_EDIT", 11, "bindToken", "bytes", Kind::Bytes, false},
    {"PL_EDIT", 12, "bootId", "u64", Kind::U64, false},
    {"PL_EDIT", 14, "to", "u32", Kind::U32, false},
    {"PL_EDIT", 15, "name", "str", Kind::Str, false},
    {"PL_EDIT", 16, "cmdId", "u64", Kind::U64, false},
    {"PL_EDIT.reply", 1, "added", "u32", Kind::U32, false},
    {"PL_EDIT.reply", 2, "name", "str", Kind::Str, false},
    {"PL_EDIT.reply", 3, "source", "str", Kind::Str, false},
    {"PL_EDIT.reply", 4, "row", "u32", Kind::U32, false},
    {"PL_EDIT.reply", 5, "libRev", "u32", Kind::U32, false},
    {"TRACK_INFO", 1, "track", "u64", Kind::U64, false},
    {"TRACK_INFO", 2, "snapRev", "u32", Kind::U32, false},
    {"TRACK_INFO.reply", 1, "line", "str", Kind::Str, true},
    {"TRACK_INFO.reply", 2, "pathRow", "u32", Kind::U32, false},
    {"TRACK_INFO.reply", 3, "snapRev", "u32", Kind::U32, false},
    {"TRACK_INFO.reply", 4, "genreRow", "u32", Kind::U32, false},
    {"TRACK_INFO.reply", 5, "key", "str", Kind::Str, true},
    {"WEB_PAIR_BEGIN", 1, "commit", "bytes", Kind::Bytes, false},
    {"WEB_PAIR_BEGIN.reply", 1, "key", "bytes", Kind::Bytes, false},
    {"WEB_PAIR_BEGIN.reply", 2, "nonce", "bytes", Kind::Bytes, false},
    {"WEB_PAIR_END", 1, "key", "bytes", Kind::Bytes, false},
    {"WEB_PAIR_END", 2, "nonce", "bytes", Kind::Bytes, false},
    {"WEB_PAIR_END", 3, "label", "str", Kind::Str, false},
    {"WEB_PAIR_END.reply", 1, "tokenId", "u32", Kind::U32, false},
    {"WEB_AUTH", 1, "tokenId", "u32", Kind::U32, false},
    {"WEB_AUTH", 2, "proof", "bytes", Kind::Bytes, false},
    {"WEB_AUTH.reply", 1, "name", "str", Kind::Str, false},
    {"WEB_SEALED", 1, "ctr", "u32", Kind::U32, false},
    {"WEB_SEALED", 2, "frame", "bytes", Kind::Bytes, false},
    {"WEB_SEALED", 3, "mac", "bytes", Kind::Bytes, false},
    {"DEV_NAME", 1, "name", "str", Kind::Str, false},
    {"DEV_NAME.reply", 1, "name", "str", Kind::Str, false},
    {"STORAGE_GET", 1, "internal", "bool", Kind::Bool, false},
    {"STORAGE_GET.reply", 1, "totalMiB", "u32", Kind::U32, false},
    {"STORAGE_GET.reply", 2, "freeMiB", "u32", Kind::U32, false},
    {"STORAGE_GET.reply", 3, "part", "StoragePart", Kind::Rec, true},
    {"STORAGE_GET.reply", 4, "fs", "CARD_FS", Kind::Enum, false},
    {"CARD_LIST", 1, "dir", "str", Kind::Str, false},
    {"CARD_LIST", 2, "offset", "u32", Kind::U32, false},
    {"CARD_LIST", 3, "rev", "u32", Kind::U32, false},
    {"CARD_LIST.reply", 1, "rev", "u32", Kind::U32, false},
    {"CARD_LIST.reply", 2, "total", "u32", Kind::U32, false},
    {"CARD_LIST.reply", 3, "offset", "u32", Kind::U32, false},
    {"CARD_LIST.reply", 4, "more", "bool", Kind::Bool, false},
    {"CARD_LIST.reply", 5, "entry", "CardRow", Kind::Rec, true},
    {"TRASH_LIST", 1, "offset", "u32", Kind::U32, false},
    {"TRASH_LIST", 2, "internal", "bool", Kind::Bool, false},
    {"TRASH_LIST.reply", 1, "total", "u32", Kind::U32, false},
    {"TRASH_LIST.reply", 2, "more", "bool", Kind::Bool, false},
    {"TRASH_LIST.reply", 3, "entry", "TrashRow", Kind::Rec, true},
    {"CARD_OP", 1, "op", "CARD_OP_KIND", Kind::Enum, false},
    {"CARD_OP", 2, "path", "str", Kind::Str, true},
    {"CARD_OP", 3, "to", "str", Kind::Str, false},
    {"CARD_OP", 4, "rev", "u32", Kind::U32, false},
    {"CARD_OP", 5, "trash", "u32", Kind::U32, true},
    {"CARD_OP", 6, "upload", "u32", Kind::U32, true},
    {"CARD_OP", 7, "internal", "bool", Kind::Bool, false},
    {"CARD_OP.reply", 1, "done", "u32", Kind::U32, false},
    {"CARD_OP.reply", 2, "failed", "u32", Kind::U32, false},
    {"CARD_OP.reply", 3, "failedPath", "str", Kind::Str, true},
    {"CARD_OP.reply", 4, "dropped", "u32", Kind::U32, false},
    {"CARD_OP.reply", 5, "lists", "u32", Kind::U32, false},
    {"CARD_OP.reply", 6, "failedWhy", "CARD_OP_FAIL", Kind::Enum, true},
    {"CARD_PUT", 1, "path", "str", Kind::Str, false},
    {"CARD_PUT", 2, "size", "u64", Kind::U64, false},
    {"CARD_PUT", 3, "mtime", "i64", Kind::I64, false},
    {"CARD_PUT", 4, "replace", "bool", Kind::Bool, false},
    {"CARD_PUT", 5, "restart", "bool", Kind::Bool, false},
    {"CARD_PUT.reply", 1, "id", "u32", Kind::U32, false},
    {"CARD_PUT.reply", 2, "offset", "u64", Kind::U64, false},
    {"CARD_DATA", 1, "id", "u32", Kind::U32, false},
    {"CARD_DATA", 2, "offset", "u64", Kind::U64, false},
    {"CARD_DATA", 3, "data", "bytes", Kind::Bytes, false},
    {"CARD_MARK", 1, "id", "u32", Kind::U32, false},
    {"CARD_MARK", 2, "offset", "u64", Kind::U64, false},
    {"CARD_MARK", 3, "sha256", "bytes", Kind::Bytes, false},
    {"CARD_MARK.reply", 1, "good", "u64", Kind::U64, false},
    {"CARD_END", 1, "id", "u32", Kind::U32, false},
    {"CARD_END", 2, "sha256", "bytes", Kind::Bytes, false},
    {"CARD_END.reply", 1, "path", "str", Kind::Str, false},
    {"CARD_ACK", 1, "id", "u32", Kind::U32, false},
    {"CARD_ACK", 2, "durable", "u64", Kind::U64, false},
    {"CARD_ACK", 3, "code", "ABORT_CODE", Kind::Enum, false},
    {"CARD_ACK", 4, "text", "str", Kind::Str, false},
    {"CARD_ACK", 5, "wrote", "u64", Kind::U64, false},
    {"WEB_ACCOUNT", 1, "user", "str", Kind::Str, false},
    {"WEB_ACCOUNT", 2, "salt", "bytes", Kind::Bytes, false},
    {"WEB_ACCOUNT", 3, "iterations", "u32", Kind::U32, false},
    {"WEB_ACCOUNT", 4, "verifier", "bytes", Kind::Bytes, false},
    {"WEB_ACCOUNT.reply", 1, "tokenId", "u32", Kind::U32, false},
    {"WEB_ACCOUNT.reply", 2, "name", "str", Kind::Str, false},
    {"WEB_LOGIN_INFO", 1, "user", "str", Kind::Str, false},
    {"WEB_LOGIN_INFO.reply", 1, "salt", "bytes", Kind::Bytes, false},
    {"WEB_LOGIN_INFO.reply", 2, "iterations", "u32", Kind::U32, false},
    {"WEB_LOGIN_BEGIN", 1, "user", "str", Kind::Str, false},
    {"WEB_LOGIN_BEGIN", 2, "share", "bytes", Kind::Bytes, false},
    {"WEB_LOGIN_BEGIN.reply", 1, "share", "bytes", Kind::Bytes, false},
    {"WEB_LOGIN_BEGIN.reply", 2, "confirm", "bytes", Kind::Bytes, false},
    {"WEB_LOGIN_END", 1, "confirm", "bytes", Kind::Bytes, false},
    {"WEB_LOGIN_END", 2, "remember", "bool", Kind::Bool, false},
    {"WEB_LOGIN_END", 3, "label", "str", Kind::Str, false},
    {"WEB_LOGIN_END.reply", 1, "name", "str", Kind::Str, false},
    {"WEB_LOGIN_END.reply", 2, "tokenId", "u32", Kind::U32, false},
    {"WEB_PLAY", 1, "track", "u64", Kind::U64, false},
    {"WEB_PLAY", 2, "snapRev", "u32", Kind::U32, false},
    {"WEB_PLAY", 3, "handoff", "bool", Kind::Bool, false},
    {"WEB_PLAY", 4, "unasked", "bool", Kind::Bool, false},
    {"WEB_PLAY", 5, "after", "u64", Kind::U64, false},
    {"WEB_PLAY", 6, "book", "bool", Kind::Bool, false},
    {"WEB_PLAY.reply", 1, "stream", "bytes", Kind::Bytes, false},
    {"WEB_PLAY.reply", 2, "mime", "str", Kind::Str, false},
    {"WEB_PLAY.reply", 3, "size", "u64", Kind::U64, false},
    {"WEB_PLAY.reply", 4, "playId", "u32", Kind::U32, false},
    {"WEB_PLAY.reply", 5, "durationMs", "u32", Kind::U32, false},
    {"WEB_PLAY.reply", 6, "beginMs", "u32", Kind::U32, false},
    {"WEB_PLAY.reply", 7, "endMs", "u32", Kind::U32, false},
    {"WEB_PLAY.reply", 8, "gainTrack", "i32", Kind::I32, false},
    {"WEB_PLAY.reply", 9, "gainAlbum", "i32", Kind::I32, false},
    {"WEB_PLAY.reply", 10, "handoffMs", "u32", Kind::U32, false},
    {"WEB_PLAY.reply", 11, "untagged", "bool", Kind::Bool, false},
    {"WEB_PLAY.reply", 12, "channels", "u8", Kind::U8, false},
    {"WEB_PLAY.reply", 13, "refTrack", "i32", Kind::I32, false},
    {"WEB_PLAY.reply", 14, "refAlbum", "i32", Kind::I32, false},
    {"WEB_PLAY.reply", 15, "continues", "bool", Kind::Bool, false},
    {"WEB_PLAYED", 1, "playId", "u32", Kind::U32, false},
    {"WEB_PLAYED", 2, "positionMs", "u32", Kind::U32, false},
    {"WEB_PLAYED", 3, "playing", "bool", Kind::Bool, false},
    {"WEB_PLAYED", 4, "seek", "bool", Kind::Bool, false},
    {"WEB_PLAYED", 5, "shuffle", "bool", Kind::Bool, false},
    {"WEB_PLAYED", 6, "repeat", "REPEAT", Kind::Enum, false},
    {"WEB_PLAYED", 7, "volumePct", "u8", Kind::U8, false},
    {"WEB_PLAY_END", 1, "playId", "u32", Kind::U32, false},
    {"CARD_PLAN", 1, "dir", "str", Kind::Str, false},
    {"CARD_PLAN", 2, "bytes", "u64", Kind::U64, false},
    {"CARD_PLAN", 3, "files", "u32", Kind::U32, false},
    {"CARD_PLAN", 4, "dirs", "u32", Kind::U32, false},
    {"CARD_PLAN.reply", 1, "ok", "bool", Kind::Bool, false},
    {"CARD_PLAN.reply", 2, "free", "u64", Kind::U64, false},
    {"CARD_PLAN.reply", 3, "shortfall", "u64", Kind::U64, false},
    {"CARD_PLAN.reply", 5, "dataShortfall", "u64", Kind::U64, false},
    {"LIB_INDEX", 1, "view", "VIEW", Kind::Enum, false},
    {"LIB_INDEX", 2, "parent", "str", Kind::Str, false},
    {"LIB_INDEX", 3, "key", "str", Kind::Str, false},
    {"LIB_INDEX", 4, "libRev", "u32", Kind::U32, false},
    {"LIB_INDEX", 5, "snapRev", "u32", Kind::U32, false},
    {"LIB_INDEX.reply", 1, "offset", "u32", Kind::U32, false},
    {"LIB_INDEX.reply", 2, "total", "u32", Kind::U32, false},
    {"LIB_INDEX.reply", 3, "libRev", "u32", Kind::U32, false},
    {"LIB_INDEX.reply", 4, "snapRev", "u32", Kind::U32, false},
    {"WEB_REMOTE", 1, "playId", "u32", Kind::U32, false},
    {"WEB_REMOTE", 2, "cmd", "TRANSPORT_CMD", Kind::Enum, false},
    {"WEB_REMOTE", 3, "seekMs", "u32", Kind::U32, false},
    {"WEB_REMOTE", 4, "on", "bool", Kind::Bool, false},
    {"WEB_REMOTE", 5, "repeat", "REPEAT", Kind::Enum, false},
    {"WEB_REMOTE", 6, "volumeStep", "i32", Kind::I32, false},
    {"UPD_NOTICE", 1, "sig", "bytes", Kind::Bytes, false},
    {"UPD_NOTICE", 2, "notes", "str", Kind::Str, false},
    {"UPD_NOTICE", 3, "player", "str", Kind::Str, true},
    {"UPD_NOTICE.reply", 1, "due", "bool", Kind::Bool, false},
    {"UPD_WANT", 1, "version", "str", Kind::Str, false},
    {"UPD_WANT", 2, "seq", "u32", Kind::U32, false},
    {"UPD_WANT", 3, "hash", "str", Kind::Str, false},
    {"UPD_WANT_FAIL", 1, "version", "str", Kind::Str, false},
    {"UPD_WANT_FAIL", 2, "seq", "u32", Kind::U32, false},
    {"UPD_WANT_FAIL", 3, "code", "u8", Kind::U8, false},
    {"WEB_SCROB_GET.reply", 1, "svc", "ScrobSvcRow", Kind::Rec, true},
    {"WEB_SCROB_GET.reply", 2, "pair", "bool", Kind::Bool, false},
    {"WEB_SCROB_GET.reply", 3, "online", "bool", Kind::Bool, false},
    {"WEB_SCROB_GET.reply", 4, "sign", "WEB_SCROB_SIGN", Kind::Enum, false},
    {"WEB_SCROB_GET.reply", 5, "tokenGen", "u32", Kind::U32, false},
    {"WEB_SCROB_GET.reply", 6, "leftMs", "u32", Kind::U32, false},
    {"WEB_SCROB_LASTFM", 1, "start", "bool", Kind::Bool, false},
    {"WEB_SCROB_LASTFM.reply", 1, "sign", "WEB_SCROB_SIGN", Kind::Enum, false},
    {"WEB_SCROB_LASTFM.reply", 2, "tokenGen", "u32", Kind::U32, false},
    {"WEB_SCROB_LASTFM.reply", 3, "leftMs", "u32", Kind::U32, false},
    {"WEB_SCROB_LASTFM.reply", 4, "link", "bytes", Kind::Bytes, false},
    {"WEB_SCROB_LB", 1, "token", "bytes", Kind::Bytes, false},
    {"WEB_SCROB_LB.reply", 1, "user", "str", Kind::Str, false},
    {"WEB_SCROB_OUT", 1, "service", "u8", Kind::U8, false},
    {"WEB_SCROB", 1, "svc", "ScrobSvcRow", Kind::Rec, true},
    {"WEB_SCROB", 2, "pair", "bool", Kind::Bool, false},
    {"WEB_SCROB", 3, "online", "bool", Kind::Bool, false},
    {"WEB_SCROB", 4, "sign", "WEB_SCROB_SIGN", Kind::Enum, false},
    {"WEB_SCROB", 5, "tokenGen", "u32", Kind::U32, false},
    {"WEB_SCROB", 6, "leftMs", "u32", Kind::U32, false},
    {"PKG_BEGIN", 1, "board", "str", Kind::Str, false},
    {"PKG_BEGIN", 2, "size", "u32", Kind::U32, false},
    {"PKG_BEGIN", 3, "sha", "bytes", Kind::Bytes, false},
    {"PKG_BEGIN", 4, "sig", "bytes", Kind::Bytes, false},
    {"PKG_BEGIN", 5, "go", "bool", Kind::Bool, false},
    {"PKG_BEGIN.reply", 1, "offset", "u32", Kind::U32, false},
    {"PKG_DATA", 1, "offset", "u32", Kind::U32, false},
    {"PKG_DATA", 2, "data", "bytes", Kind::Bytes, false},
    {"PKG_END", 1, "sha", "bytes", Kind::Bytes, false},
    {"PKG_END", 2, "go", "bool", Kind::Bool, false},
    {"PKG_ABORT", 1, "offset", "u32", Kind::U32, false},
    {"PKG_ABORT", 2, "code", "ABORT_CODE", Kind::Enum, false},
    {"LRC_DOC", 1, "track", "u64", Kind::U64, false},
    {"LRC_DOC", 2, "libRev", "u32", Kind::U32, false},
    {"LRC_DOC", 3, "snapRev", "u32", Kind::U32, false},
    {"LRC_DOC", 4, "rawBytes", "u32", Kind::U32, false},
    {"LRC_DOC", 5, "data", "bytes", Kind::Bytes, false},
    {"LRC_DOC", 6, "crc", "u32", Kind::U32, false},
    {"LRC_DOC", 7, "src", "FETCH_SRC", Kind::Enum, false},
    {"LRC_DOC.reply", 1, "lyrics", "bool", Kind::Bool, false},
    {"LRC_DOC.reply", 2, "lyricsPlain", "bool", Kind::Bool, false},
    {"LRC_DOC.reply", 3, "lyricsSyl", "u8", Kind::U8, false},
    {"FETCH_SKIP", 1, "libRev", "u32", Kind::U32, false},
    {"FETCH_SKIP", 2, "snapRev", "u32", Kind::U32, false},
    {"FETCH_SKIP", 3, "give", "SkipRec", Kind::Rec, true},
    {"FETCH_SKIP", 4, "track", "u64", Kind::U64, true},
    {"FETCH_SKIP", 5, "name", "str", Kind::Str, true},
    {"FETCH_SKIP", 6, "album", "str", Kind::Str, true},
    {"FETCH_SKIP.reply", 1, "taken", "u32", Kind::U32, false},
    {"FETCH_SKIP.reply", 2, "skip", "SkipRec", Kind::Rec, true},
    {"FETCH_SKIP.reply", 3, "more", "bool", Kind::Bool, false},
    {"LOGS_GET", 1, "id", "u32", Kind::U32, false},
    {"LOGS_GET", 2, "at", "u32", Kind::U32, false},
    {"LOGS_GET.reply", 1, "id", "u32", Kind::U32, false},
    {"LOGS_GET.reply", 2, "at", "u32", Kind::U32, false},
    {"LOGS_GET.reply", 3, "data", "bytes", Kind::Bytes, false},
    {"LOGS_GET.reply", 4, "last", "bool", Kind::Bool, false},
    {"CARD_GET", 1, "path", "str", Kind::Str, false},
    {"CARD_GET.reply", 1, "stream", "bytes", Kind::Bytes, false},
    {"CARD_GET.reply", 2, "size", "u64", Kind::U64, false},
    {"BOOK_BEGIN", 1, "name", "str", Kind::Str, false},
    {"BOOK_BEGIN", 2, "size", "u32", Kind::U32, false},
    {"BOOK_BEGIN", 3, "sha", "bytes", Kind::Bytes, false},
    {"BOOK_BEGIN.reply", 1, "offset", "u32", Kind::U32, false},
    {"BOOK_DATA", 1, "offset", "u32", Kind::U32, false},
    {"BOOK_DATA", 2, "data", "bytes", Kind::Bytes, false},
    {"BOOK_END", 1, "sha", "bytes", Kind::Bytes, false},
    {"BOOK_END.reply", 1, "path", "str", Kind::Str, false},
    {"BOOK_END.reply", 2, "internal", "bool", Kind::Bool, false},
    {"BOOK_ABORT", 1, "offset", "u32", Kind::U32, false},
    {"BOOK_ABORT", 2, "code", "ABORT_CODE", Kind::Enum, false},
    {"BOOK_STATE", 1, "name", "str", Kind::Str, false},
    {"BOOK_STATE", 2, "state", "BOOK_RESULT", Kind::Enum, false},
    {"BOOK_STATE", 3, "text", "str", Kind::Str, false},
    {"PHOTO_GET", 1, "artist", "str", Kind::Str, false},
    {"PHOTO_GET", 2, "have", "u32", Kind::U32, false},
    {"PHOTO_GET.reply", 1, "crc", "u32", Kind::U32, false},
    {"PHOTO_GET.reply", 2, "stream", "bytes", Kind::Bytes, false},
    {"PHOTO_GET.reply", 3, "size", "u32", Kind::U32, false},
    {"PHOTO_GET.reply", 4, "w", "u16", Kind::U16, false},
    {"PHOTO_GET.reply", 5, "h", "u16", Kind::U16, false},
    {"PHOTO_GET.reply", 6, "focusX", "u16", Kind::U16, false},
    {"PHOTO_GET.reply", 7, "focusY", "u16", Kind::U16, false},
    {"PHOTO_GET.reply", 8, "credit", "str", Kind::Str, false},
    {"TAG_GET", 1, "track", "u64", Kind::U64, false},
    {"TAG_GET", 2, "snapRev", "u32", Kind::U32, false},
    {"TAG_GET.reply", 1, "can", "bool", Kind::Bool, false},
    {"TAG_GET.reply", 2, "size", "u64", Kind::U64, false},
    {"TAG_GET.reply", 3, "mtime", "i64", Kind::I64, false},
    {"TAG_GET.reply", 4, "title", "str", Kind::Str, false},
    {"TAG_GET.reply", 5, "artist", "str", Kind::Str, false},
    {"TAG_GET.reply", 6, "album", "str", Kind::Str, false},
    {"TAG_GET.reply", 7, "albumArtist", "str", Kind::Str, false},
    {"TAG_GET.reply", 8, "genre", "str", Kind::Str, false},
    {"TAG_GET.reply", 9, "date", "str", Kind::Str, false},
    {"TAG_GET.reply", 10, "trackNo", "str", Kind::Str, false},
    {"TAG_GET.reply", 11, "trackCount", "str", Kind::Str, false},
    {"TAG_GET.reply", 12, "discNo", "str", Kind::Str, false},
    {"TAG_GET.reply", 13, "discCount", "str", Kind::Str, false},
    {"TAG_SET", 1, "track", "u64", Kind::U64, false},
    {"TAG_SET", 2, "snapRev", "u32", Kind::U32, false},
    {"TAG_SET", 3, "size", "u64", Kind::U64, false},
    {"TAG_SET", 4, "mtime", "i64", Kind::I64, false},
    {"TAG_SET", 5, "title", "str", Kind::Str, false},
    {"TAG_SET", 6, "artist", "str", Kind::Str, false},
    {"TAG_SET", 7, "album", "str", Kind::Str, false},
    {"TAG_SET", 8, "albumArtist", "str", Kind::Str, false},
    {"TAG_SET", 9, "genre", "str", Kind::Str, false},
    {"TAG_SET", 10, "date", "str", Kind::Str, false},
    {"TAG_SET", 11, "trackNo", "str", Kind::Str, false},
    {"TAG_SET", 12, "trackCount", "str", Kind::Str, false},
    {"TAG_SET", 13, "discNo", "str", Kind::Str, false},
    {"TAG_SET", 14, "discCount", "str", Kind::Str, false},
    {"TAG_SET", 15, "first", "bool", Kind::Bool, false},
    {"TAG_SET", 16, "last", "bool", Kind::Bool, false},
    {"TAG_STATE", 1, "on", "bool", Kind::Bool, false},
    {"TAG_STATE", 2, "at", "u32", Kind::U32, false},
    {"TAG_STATE", 3, "of", "u32", Kind::U32, false},
    {"TAG_STATE", 4, "saved", "u32", Kind::U32, false},
    {"TAG_STATE", 5, "playing", "u32", Kind::U32, false},
    {"TAG_STATE", 6, "battery", "u32", Kind::U32, false},
    {"TAG_STATE", 7, "changed", "u32", Kind::U32, false},
    {"TAG_STATE", 8, "full", "u32", Kind::U32, false},
    {"TAG_STATE", 9, "failed", "u32", Kind::U32, false},
    {"TAG_STATE", 10, "cut", "bool", Kind::Bool, false},
    {"TAG_STATE", 11, "noPlace", "u32", Kind::U32, false},
    {"TAG_STATE", 12, "done", "u64", Kind::U64, false},
    {"TAG_STATE", 13, "total", "u64", Kind::U64, false},
    {"TAG_FIND", 1, "album", "bool", Kind::Bool, false},
    {"TAG_FIND", 2, "title", "str", Kind::Str, false},
    {"TAG_FIND", 3, "artist", "str", Kind::Str, false},
    {"TAG_FIND", 4, "albumTitle", "str", Kind::Str, false},
    {"TAG_FIND", 5, "ms", "u32", Kind::U32, false},
    {"TAG_FIND", 6, "songs", "u32", Kind::U32, false},
    {"TAG_FIND.reply", 1, "row", "TagHit", Kind::Rec, true},
    {"TAG_SONGS", 1, "key", "str", Kind::Str, false},
    {"TAG_SONGS", 2, "offset", "u32", Kind::U32, false},
    {"TAG_SONGS.reply", 1, "total", "u32", Kind::U32, false},
    {"TAG_SONGS.reply", 2, "offset", "u32", Kind::U32, false},
    {"TAG_SONGS.reply", 3, "row", "TagSong", Kind::Rec, true},
    {"ADDR_LIST", 1, "kind", "ADDR_KIND", Kind::Enum, false},
    {"ADDR_LIST", 2, "rev", "u32", Kind::U32, false},
    {"ADDR_LIST", 3, "shown", "bool", Kind::Bool, false},
    {"ADDR_LIST", 4, "playing", "u64", Kind::U64, false},
    {"ADDR_LIST", 5, "line", "str", Kind::Str, false},
    {"ADDR_LIST", 6, "offset", "u32", Kind::U32, false},
    {"ADDR_LIST", 7, "total", "u32", Kind::U32, false},
    {"ADDR_LIST", 8, "more", "bool", Kind::Bool, false},
    {"ADDR_LIST", 9, "row", "AddrRow", Kind::Rec, true},
    {"ADDR_OP", 1, "cmd", "ADDR_CMD", Kind::Enum, false},
    {"ADDR_OP", 2, "kind", "ADDR_KIND", Kind::Enum, false},
    {"ADDR_OP", 3, "rev", "u32", Kind::U32, false},
    {"ADDR_OP", 4, "offset", "u32", Kind::U32, false},
    {"ADDR_OP", 5, "id", "u64", Kind::U64, false},
    {"ADDR_OP", 6, "name", "str", Kind::Str, false},
    {"ADDR_OP", 7, "address", "str", Kind::Str, false},
    {"ADDR_OP.reply", 1, "rev", "u32", Kind::U32, false},
    {"ADDR_OP.reply", 2, "next", "u32", Kind::U32, false},
    {"SYNC_STATE", 1, "version", "u8", Kind::U8, false},
    {"SYNC_STATE", 2, "wallMs", "i64", Kind::I64, false},
    {"SYNC_STATE", 3, "highest", "u64", Kind::U64, false},
    {"SYNC_STATE", 4, "unit", "u64", Kind::U64, false},
    {"SYNC_STATE", 5, "groupCrc", "u32", Kind::U32, false},
    {"SYNC_STATE", 6, "songs", "u32", Kind::U32, false},
    {"SYNC_STATE", 7, "run", "u32", Kind::U32, false},
    {"SYNC_STATE", 8, "kinds", "u16", Kind::U16, false},
    {"SYNC_STATE", 9, "whole", "bool", Kind::Bool, false},
    {"SYNC_STATE", 10, "full", "bool", Kind::Bool, false},
    {"SYNC_STATE", 11, "waits", "str", Kind::Str, false},
    {"SYNC_STATE", 12, "sums", "bytes", Kind::Bytes, false},
    {"SYNC_STATE", 13, "takes", "bool", Kind::Bool, false},
    {"SYNC_STATE", 14, "can", "u16", Kind::U16, false},
    {"SYNC_GROUP", 1, "record", "bytes", Kind::Bytes, false},
    {"SYNC_LIST", 1, "run", "u32", Kind::U32, false},
    {"SYNC_LIST", 2, "groups", "bytes", Kind::Bytes, false},
    {"SYNC_LIST", 3, "after", "bytes", Kind::Bytes, false},
    {"SYNC_LIST", 4, "names", "bytes", Kind::Bytes, false},
    {"SYNC_LIST.reply", 1, "run", "u32", Kind::U32, false},
    {"SYNC_LIST.reply", 2, "entries", "bytes", Kind::Bytes, false},
    {"SYNC_LIST.reply", 3, "after", "bytes", Kind::Bytes, false},
    {"SYNC_LIST.reply", 4, "absent", "bytes", Kind::Bytes, false},
    {"SYNC_GET", 1, "what", "u8", Kind::U8, false},
    {"SYNC_GET", 2, "kind", "u8", Kind::U8, false},
    {"SYNC_GET", 3, "key", "u64", Kind::U64, false},
    {"SYNC_GET", 4, "stamp", "u64", Kind::U64, false},
    {"SYNC_GET", 5, "offset", "u64", Kind::U64, false},
    {"SYNC_GET.reply", 1, "no", "u8", Kind::U8, false},
    {"SYNC_GET.reply", 2, "entry", "bytes", Kind::Bytes, false},
    {"SYNC_GET.reply", 3, "offset", "u64", Kind::U64, false},
    {"SYNC_GET.reply", 4, "size", "u64", Kind::U64, false},
    {"SYNC_GET.reply", 5, "data", "bytes", Kind::Bytes, false},
    {"SYNC_GET.reply", 6, "end", "bool", Kind::Bool, false},
    {"SYNC_GET.reply", 7, "sha", "bytes", Kind::Bytes, false},
    {"SYNC_DONE", 1, "counts", "bytes", Kind::Bytes, false},
    {"SYNC_DONE", 2, "run", "u32", Kind::U32, false},
    {"SYNC_INFO", 1, "watch", "bool", Kind::Bool, false},
    {"SYNC_INFO.reply", 1, "grouped", "bool", Kind::Bool, false},
    {"SYNC_INFO.reply", 2, "goes", "bool", Kind::Bool, false},
    {"SYNC_INFO.reply", 3, "held", "bool", Kind::Bool, false},
    {"SYNC_INFO.reply", 4, "now", "str", Kind::Str, false},
    {"SYNC_INFO.reply", 5, "mode", "SYNC_MODE", Kind::Enum, false},
    {"SYNC_INFO.reply", 6, "from", "str", Kind::Str, false},
    {"SYNC_INFO.reply", 7, "removes", "bool", Kind::Bool, false},
    {"SYNC_INFO.reply", 8, "differ", "u32", Kind::U32, false},
    {"SYNC_INFO.reply", 9, "line", "SyncLine", Kind::Rec, true},
    {"SYNC_INFO.reply", 10, "kind", "SyncKind", Kind::Rec, true},
    {"SYNC_INFO.reply", 11, "no", "str", Kind::Str, false},
    {"SYNC_INFO.reply", 12, "noRev", "u32", Kind::U32, false},
    {"SYNC_CFG", 1, "mode", "SYNC_MODE", Kind::Enum, false},
    {"SYNC_CFG", 2, "removes", "bool", Kind::Bool, false},
    {"SYNC_CFG", 3, "add", "str", Kind::Str, true},
    {"SYNC_CFG", 4, "drop", "str", Kind::Str, true},
    {"SYNC_CFG", 5, "was", "SYNC_MODE", Kind::Enum, false},
    {"SYNC_VIEW", 1, "grouped", "bool", Kind::Bool, false},
    {"SYNC_VIEW", 2, "goes", "bool", Kind::Bool, false},
    {"SYNC_VIEW", 3, "held", "bool", Kind::Bool, false},
    {"SYNC_VIEW", 4, "now", "str", Kind::Str, false},
    {"SYNC_VIEW", 5, "mode", "SYNC_MODE", Kind::Enum, false},
    {"SYNC_VIEW", 6, "from", "str", Kind::Str, false},
    {"SYNC_VIEW", 7, "removes", "bool", Kind::Bool, false},
    {"SYNC_VIEW", 8, "differ", "u32", Kind::U32, false},
    {"SYNC_VIEW", 9, "line", "SyncLine", Kind::Rec, true},
    {"SYNC_VIEW", 10, "kind", "SyncKind", Kind::Rec, true},
    {"SYNC_VIEW", 11, "no", "str", Kind::Str, false},
    {"SYNC_VIEW", 12, "noRev", "u32", Kind::U32, false},
    {"SYNC_RUN", 1, "start", "bool", Kind::Bool, false},
    {"SYNC_RUN.reply", 1, "run", "SyncRun", Kind::Rec, false},
    {"error", 1, "code", "u8", Kind::U8, false},
    {"error", 2, "text", "str", Kind::Str, false},
    {"error", 3, "refused", "str", Kind::Str, true},
    {"error", 4, "detail", "str", Kind::Str, false},
    {"error", 5, "copy", "bool", Kind::Bool, false},
    {"error", 6, "heldGo", "str", Kind::Str, false},
    {"Row", 1, "key", "str", Kind::Str, false},
    {"Row", 2, "label", "str", Kind::Str, false},
    {"Row", 3, "pivot", "str", Kind::Str, false},
    {"Row", 4, "kind", "ROW_KIND", Kind::Enum, false},
    {"Row", 5, "value", "str", Kind::Str, true},
    {"Row", 6, "min", "i32", Kind::I32, false},
    {"Row", 7, "max", "i32", Kind::I32, false},
    {"Row", 8, "step", "i32", Kind::I32, false},
    {"Row", 9, "word", "str", Kind::Str, true},
    {"Row", 10, "flag", "ROW_FLAG", Kind::Enum, true},
    {"Row", 11, "sub", "str", Kind::Str, false},
    {"Row", 12, "page", "str", Kind::Str, false},
    {"Row", 13, "draft", "DRAFT_KIND", Kind::Enum, false},
    {"Row", 14, "role", "BT_ROLE", Kind::Enum, false},
    {"EqName", 1, "key", "str", Kind::Str, false},
    {"EqName", 2, "name", "str", Kind::Str, false},
    {"EqName", 3, "preset", "bool", Kind::Bool, false},
    {"Profile", 1, "preamp10", "i32", Kind::I32, false},
    {"Profile", 2, "band", "Band", Kind::Rec, true},
    {"Profile", 3, "autoPreamp", "bool", Kind::Bool, false},
    {"Band", 1, "type", "BAND_TYPE", Kind::Enum, false},
    {"Band", 2, "grid", "i32", Kind::I32, false},
    {"Band", 3, "milliHz", "i32", Kind::I32, false},
    {"Band", 4, "gain10", "i32", Kind::I32, false},
    {"Band", 5, "q100", "i32", Kind::I32, false},
    {"QueueItem", 1, "track", "u64", Kind::U64, false},
    {"QueueItem", 2, "title", "str", Kind::Str, false},
    {"QueueItem", 3, "artists", "str", Kind::Str, true},
    {"QueueItem", 4, "mbids", "str", Kind::Str, true},
    {"QueueItem", 5, "album", "str", Kind::Str, false},
    {"QueueItem", 6, "durationMs", "u32", Kind::U32, false},
    {"QueueItem", 7, "lyrics", "bool", Kind::Bool, false},
    {"QueueItem", 8, "lyricsPlain", "bool", Kind::Bool, false},
    {"QueueItem", 9, "phoneFile", "u64", Kind::U64, false},
    {"QueueItem", 10, "service", "str", Kind::Str, false},
    {"QueueItem", 11, "serviceKey", "u64", Kind::U64, false},
    {"QueueItem", 12, "book", "bool", Kind::Bool, false},
    {"QueueItem", 13, "row", "u32", Kind::U32, false},
    {"QueueItem", 14, "origin", "str", Kind::Str, false},
    {"QueueItem", 15, "lyricsSyl", "u8", Kind::U8, false},
    {"QueueItem", 16, "isrc", "str", Kind::Str, false},
    {"QueueItem", 17, "lyricsFrom", "FETCH_SRC", Kind::Enum, false},
    {"QueueItem", 18, "lyricsWant", "bool", Kind::Bool, false},
    {"QueueItem", 19, "albumKey", "str", Kind::Str, false},
    {"QueueItem", 20, "lyricsCrc", "u32", Kind::U32, false},
    {"QueueItem", 21, "playMs", "u32", Kind::U32, false},
    {"QueueItem", 22, "heart", "HEART", Kind::Enum, false},
    {"QueueItem", 23, "key", "u32", Kind::U32, false},
    {"QueueItem", 24, "lyricsCrcFull", "u32", Kind::U32, false},
    {"LibRow", 1, "name", "str", Kind::Str, false},
    {"LibRow", 2, "count", "u32", Kind::U32, false},
    {"LibRow", 3, "first", "u64", Kind::U64, false},
    {"LibRow", 4, "key", "str", Kind::Str, false},
    {"LibRow", 5, "mbid", "str", Kind::Str, false},
    {"LibRow", 6, "artist", "str", Kind::Str, false},
    {"LibRow", 7, "art", "u64", Kind::U64, false},
    {"LibRow", 9, "noDelete", "bool", Kind::Bool, false},
    {"LibRow", 10, "album", "str", Kind::Str, false},
    {"LibRow", 11, "albumKey", "str", Kind::Str, false},
    {"LibRow", 12, "albumArtist", "str", Kind::Str, false},
    {"LibRow", 13, "writable", "bool", Kind::Bool, false},
    {"LibRow", 14, "codec", "u8", Kind::U8, false},
    {"LibRow", 15, "durationMs", "u32", Kind::U32, false},
    {"LibRow", 16, "year", "u16", Kind::U16, false},
    {"LibRow", 17, "favorite", "bool", Kind::Bool, false},
    {"LibRow", 18, "spotMs", "u32", Kind::U32, false},
    {"LibRow", 19, "trackNo", "u16", Kind::U16, false},
    {"LibRow", 20, "genre", "str", Kind::Str, false},
    {"LibRow", 21, "added", "i64", Kind::I64, false},
    {"LibRow", 22, "book", "bool", Kind::Bool, false},
    {"ImgEntry", 1, "name", "str", Kind::Str, false},
    {"ImgEntry", 2, "mbid", "str", Kind::Str, false},
    {"ImgEntry", 3, "origin", "IMG_ORIGIN", Kind::Enum, true},
    {"ImgEntry", 4, "full", "bool", Kind::Bool, false},
    {"ImgEntry", 5, "shownS", "u32", Kind::U32, false},
    {"ImgEntry", 6, "crc", "u32", Kind::U32, false},
    {"ImgEntry", 7, "srcCrc", "u32", Kind::U32, false},
    {"ImgEntry", 8, "prov", "Prov", Kind::Rec, false},
    {"ImgEntry", 9, "srcMadeS", "u32", Kind::U32, false},
    {"LyrLine", 1, "ms", "u32", Kind::U32, false},
    {"LyrLine", 2, "text", "str", Kind::Str, false},
    {"LyrLine", 3, "endMs", "i32", Kind::I32, false},
    {"LyrLine", 4, "words", "bytes", Kind::Bytes, false},
    {"LyrLine", 5, "role", "LyrRole", Kind::Rec, true},
    {"LyrRole", 1, "kind", "LYR_ROLE", Kind::Enum, false},
    {"LyrRole", 2, "text", "str", Kind::Str, false},
    {"LyrRole", 3, "words", "bytes", Kind::Bytes, false},
    {"EqSlot", 1, "key", "str", Kind::Str, false},
    {"EqSlot", 2, "label", "str", Kind::Str, false},
    {"Graphic", 1, "preamp10", "i32", Kind::I32, false},
    {"Graphic", 2, "band", "GraphicBand", Kind::Rec, true},
    {"GraphicBand", 1, "grid", "i32", Kind::I32, false},
    {"GraphicBand", 2, "gain10", "i32", Kind::I32, false},
    {"PlayEntry", 1, "seq", "u32", Kind::U32, false},
    {"PlayEntry", 2, "startLocalS", "i64", Kind::I64, false},
    {"PlayEntry", 3, "playedMs", "u32", Kind::U32, false},
    {"PlayEntry", 4, "durationMs", "u32", Kind::U32, false},
    {"PlayEntry", 5, "track", "u64", Kind::U64, false},
    {"PlayEntry", 6, "title", "str", Kind::Str, false},
    {"PlayEntry", 7, "artist", "str", Kind::Str, false},
    {"PlayEntry", 8, "artists", "str", Kind::Str, true},
    {"PlayEntry", 9, "mbids", "str", Kind::Str, true},
    {"PlayEntry", 10, "album", "str", Kind::Str, false},
    {"PlayEntry", 11, "albumArtist", "str", Kind::Str, false},
    {"PlayEntry", 12, "trackNo", "u16", Kind::U16, false},
    {"PlayEntry", 13, "zoneS", "i32", Kind::I32, false},
    {"PlayEntry", 14, "liveSeen", "bool", Kind::Bool, false},
    {"PlayEntry", 15, "phoneFile", "u64", Kind::U64, false},
    {"PlayEntry", 16, "service", "str", Kind::Str, false},
    {"PlayEntry", 17, "serviceKey", "u64", Kind::U64, false},
    {"PlayEntry", 18, "exposed", "bool", Kind::Bool, false},
    {"PlayEntry", 19, "sentTo", "u8", Kind::U8, false},
    {"PhoneItem", 1, "file", "u64", Kind::U64, false},
    {"PhoneItem", 2, "rev", "u64", Kind::U64, false},
    {"PhoneItem", 3, "size", "u64", Kind::U64, false},
    {"PhoneItem", 4, "mime", "str", Kind::Str, false},
    {"PhoneItem", 5, "durationMs", "u32", Kind::U32, false},
    {"PhoneItem", 6, "title", "str", Kind::Str, false},
    {"PhoneItem", 7, "artists", "str", Kind::Str, true},
    {"PhoneItem", 8, "album", "str", Kind::Str, false},
    {"PhoneItem", 9, "albumArtist", "str", Kind::Str, false},
    {"PhoneItem", 10, "trackNo", "u16", Kind::U16, false},
    {"PhoneItem", 11, "discNo", "u16", Kind::U16, false},
    {"PhoneItem", 12, "art", "str", Kind::Str, false},
    {"PhoneItem", 19, "rate", "u32", Kind::U32, false},
    {"PhoneItem", 20, "bits", "u8", Kind::U8, false},
    {"SvcKey", 1, "name", "str", Kind::Str, false},
    {"SvcKey", 2, "value", "str", Kind::Str, false},
    {"SvcInfo", 1, "id", "str", Kind::Str, false},
    {"SvcInfo", 2, "name", "str", Kind::Str, false},
    {"SvcInfo", 3, "secret", "str", Kind::Str, true},
    {"SvcInfo", 4, "pkce", "bool", Kind::Bool, false},
    {"SvcInfo", 5, "signedIn", "bool", Kind::Bool, false},
    {"SvcInfo", 6, "account", "str", Kind::Str, false},
    {"SvcInfo", 7, "downloads", "u32", Kind::U32, false},
    {"ScrobAuth", 1, "service", "SCROB_SERVICE", Kind::Enum, false},
    {"ScrobAuth", 2, "user", "str", Kind::Str, false},
    {"ScrobAuth", 3, "secret", "str", Kind::Str, false},
    {"ScrobAuth", 4, "apiKey", "str", Kind::Str, false},
    {"ScrobAuth", 5, "apiSecret", "str", Kind::Str, false},
    {"ScrobDone", 1, "seq", "u32", Kind::U32, false},
    {"ScrobDone", 2, "startS", "i64", Kind::I64, false},
    {"ScrobDone", 3, "artist", "str", Kind::Str, false},
    {"ScrobDone", 4, "title", "str", Kind::Str, false},
    {"ScrobDone", 5, "sentTo", "u8", Kind::U8, false},
    {"QpItem", 1, "section", "QP_SECTION", Kind::Enum, false},
    {"QpItem", 2, "kind", "QP_KIND", Kind::Enum, false},
    {"QpItem", 3, "name", "str", Kind::Str, false},
    {"QpItem", 4, "key", "str", Kind::Str, false},
    {"QpItem", 5, "first", "u64", Kind::U64, false},
    {"QpItem", 6, "count", "u32", Kind::U32, false},
    {"QpItem", 7, "artist", "str", Kind::Str, false},
    {"QpItem", 8, "service", "str", Kind::Str, false},
    {"QpItem", 9, "serviceKey", "u64", Kind::U64, false},
    {"LibSection", 1, "letter", "str", Kind::Str, false},
    {"LibSection", 2, "rows", "u32", Kind::U32, false},
    {"StoragePart", 1, "kind", "STORAGE_KIND", Kind::Enum, false},
    {"StoragePart", 2, "mib", "u32", Kind::U32, false},
    {"StoragePart", 3, "files", "u32", Kind::U32, false},
    {"CardRow", 1, "name", "str", Kind::Str, false},
    {"CardRow", 2, "dir", "bool", Kind::Bool, false},
    {"CardRow", 3, "size", "u64", Kind::U64, false},
    {"CardRow", 4, "mtime", "i64", Kind::I64, false},
    {"CardRow", 5, "track", "u64", Kind::U64, false},
    {"CardRow", 6, "locked", "bool", Kind::Bool, false},
    {"TrashRow", 1, "id", "u32", Kind::U32, false},
    {"TrashRow", 2, "path", "str", Kind::Str, false},
    {"TrashRow", 3, "dir", "bool", Kind::Bool, false},
    {"TrashRow", 4, "size", "u64", Kind::U64, false},
    {"TrashRow", 5, "files", "u32", Kind::U32, false},
    {"AboutLine", 1, "title", "str", Kind::Str, false},
    {"AboutLine", 2, "value", "str", Kind::Str, false},
    {"AboutLine", 3, "mixed", "bool", Kind::Bool, false},
    {"PkgWent", 1, "version", "str", Kind::Str, false},
    {"PkgWent", 2, "seq", "u32", Kind::U32, false},
    {"PkgWent", 3, "why", "PKG_WHY", Kind::Enum, false},
    {"Prov", 1, "by", "PROV_BY", Kind::Enum, false},
    {"Prov", 2, "id", "u64", Kind::U64, false},
    {"Prov", 3, "at", "i64", Kind::I64, false},
    {"Prov", 4, "unit", "u64", Kind::U64, false},
    {"Prov", 5, "clock", "u8", Kind::U8, false},
    {"Prov", 6, "source", "str", Kind::Str, false},
    {"Prov", 7, "credit", "str", Kind::Str, false},
    {"Prov", 8, "sha256", "bytes", Kind::Bytes, false},
    {"SkipRec", 1, "kind", "FETCH_KIND", Kind::Enum, false},
    {"SkipRec", 2, "track", "u64", Kind::U64, false},
    {"SkipRec", 3, "name", "str", Kind::Str, false},
    {"SkipRec", 4, "album", "str", Kind::Str, false},
    {"SkipRec", 5, "src", "FETCH_SRC", Kind::Enum, false},
    {"SkipRec", 6, "req", "u64", Kind::U64, false},
    {"SkipRec", 7, "ageS", "u32", Kind::U32, false},
    {"ScrobSvcRow", 1, "service", "u8", Kind::U8, false},
    {"ScrobSvcRow", 2, "row", "WEB_SCROB_ROW", Kind::Enum, false},
    {"ScrobSvcRow", 3, "user", "str", Kind::Str, false},
    {"TagHit", 1, "title", "str", Kind::Str, false},
    {"TagHit", 2, "artist", "str", Kind::Str, false},
    {"TagHit", 3, "album", "str", Kind::Str, false},
    {"TagHit", 4, "albumArtist", "str", Kind::Str, false},
    {"TagHit", 5, "date", "str", Kind::Str, false},
    {"TagHit", 6, "track", "str", Kind::Str, false},
    {"TagHit", 7, "tracks", "str", Kind::Str, false},
    {"TagHit", 8, "disc", "str", Kind::Str, false},
    {"TagHit", 9, "discs", "str", Kind::Str, false},
    {"TagHit", 10, "key", "str", Kind::Str, false},
    {"TagHit", 11, "ms", "u32", Kind::U32, false},
    {"TagHit", 12, "songs", "u32", Kind::U32, false},
    {"TagSong", 1, "disc", "u16", Kind::U16, false},
    {"TagSong", 2, "track", "u16", Kind::U16, false},
    {"TagSong", 3, "title", "str", Kind::Str, false},
    {"TagSong", 4, "artist", "str", Kind::Str, false},
    {"TagSong", 5, "ms", "u32", Kind::U32, false},
    {"SyncLine", 1, "name", "str", Kind::Str, false},
    {"SyncLine", 2, "text", "str", Kind::Str, false},
    {"SyncKind", 1, "key", "str", Kind::Str, false},
    {"SyncKind", 2, "title", "str", Kind::Str, false},
    {"SyncKind", 3, "on", "bool", Kind::Bool, false},
    {"SyncRun", 1, "state", "SYNC_WINDOW", Kind::Enum, false},
    {"SyncRun", 2, "leftS", "u32", Kind::U32, false},
    {"SyncRun", 3, "paused", "bool", Kind::Bool, false},
    {"AddrRow", 1, "id", "u64", Kind::U64, false},
    {"AddrRow", 2, "name", "str", Kind::Str, false},
    {"AddrRow", 3, "address", "str", Kind::Str, false},
    {"AddrRow", 4, "readOnly", "bool", Kind::Bool, false},
};
inline constexpr int kTagCount = 1135;

inline constexpr const char* uuid = kConsts[0].value;
inline constexpr int64_t magic = 0x50434446;
inline constexpr int64_t major = 1;
inline constexpr int64_t minor = 83;
inline constexpr int64_t headerBytes = 6;
inline constexpr int64_t tlvHeaderBytes = 3;
inline constexpr int64_t maxPayload = 16384;
inline constexpr int64_t flagReply = 0x01;
inline constexpr int64_t flagError = 0x02;
inline constexpr int64_t flagWant = 0x04;
inline constexpr int64_t flagReserved = 0xf8;
inline constexpr int64_t helloTimeoutMs = 5000;
inline constexpr int64_t requestTimeoutMs = 10000;
inline constexpr int64_t keepaliveIdleMs = 30000;
inline constexpr int64_t keepaliveBusyMs = 5000;
inline constexpr int64_t busyCapMs = 60000;
inline constexpr int64_t deadIntervals = 3;
inline constexpr int64_t pageFillPct = 75;
inline constexpr int64_t stateIntervalMs = 10000;
inline constexpr int64_t pushGateMs = 1000;
inline constexpr int64_t playMaxTracks = 500;
inline constexpr int64_t imgMaxBytes = 262144;
inline constexpr int64_t imgDataReserve = 16;
inline constexpr int64_t imgEndReplyMs = 5000;
inline constexpr int64_t imgSrcMaxBytes = 4194304;
inline constexpr int64_t imgSrcMaxSide = 8192;
inline constexpr int64_t imgRefetchGapMs = 2000;
inline constexpr int64_t imgRefetchIdleMs = 10000;
inline constexpr int64_t imgRefetchTries = 3;
inline constexpr int64_t refuseCount = 5;
inline constexpr int64_t refuseWindowMs = 10000;
inline constexpr const char* backoffMs = kConsts[31].value;
inline constexpr int64_t artChunk = 16320;
inline constexpr int64_t artMaxPx = 512;
inline constexpr int64_t artMinPx = 64;
inline constexpr int64_t lrcMaxBytes = 15360;
inline constexpr int64_t updChunk = 16320;
inline constexpr int64_t lyrLineMax = 4096;
inline constexpr int64_t searchMaxBytes = 256;
inline constexpr int64_t lyrOffsetMaxMs = 60000;
inline constexpr int64_t streamChunk = 16320;
inline constexpr int64_t streamWindowMax = 32;
inline constexpr int64_t streamStallMs = 60000;
inline constexpr int64_t phoneItemMaxBytes = 1024;
inline constexpr int64_t phoneListMs = 30000;
inline constexpr int64_t svcReplyMs = 90000;
inline constexpr int64_t svcPkceMs = 600000;
inline constexpr int64_t libDeleteMs = 90000;
inline constexpr int64_t bindTokenBytes = 16;
inline constexpr int64_t webNonceBytes = 16;
inline constexpr int64_t webMacBytes = 16;
inline constexpr int64_t webSasDigits = 6;
inline constexpr int64_t fileChunk = 16320;
inline constexpr int64_t fileMarkBytes = 4194304;
inline constexpr int64_t fileWindowBytes = 131072;
inline constexpr int64_t fileListMax = 256;
inline constexpr int64_t fileOpMax = 4096;
inline constexpr int64_t fileReserveBytes = 67108864;
inline constexpr int64_t webIdBytes = 8;
inline constexpr int64_t webPairNonceBytes = 16;
inline constexpr int64_t webKeyBytes = 32;
inline constexpr int64_t webCommitBytes = 32;
inline constexpr int64_t webSaltBytes = 32;
inline constexpr int64_t webShareBytes = 65;
inline constexpr int64_t webConfirmBytes = 32;
inline constexpr int64_t webScalarBytes = 32;
inline constexpr int64_t webLabelMaxBytes = 32;
inline constexpr int64_t webPassMinChars = 8;
inline constexpr int64_t webPassMaxBytes = 64;
inline constexpr int64_t webIterationsMin = 100000;
inline constexpr int64_t webIterationsMax = 10000000;
inline constexpr int64_t webStreamIdBytes = 16;
inline constexpr int64_t webStreamsMax = 2;
inline constexpr int64_t webPairEndMs = 10000;
inline constexpr int64_t webAccountMs = 300000;
inline constexpr int64_t webSampleMs = 5000;
inline constexpr int64_t playOriginsMax = 16;
inline constexpr int64_t pkgChunk = 16320;
inline constexpr int64_t lyrRecMax = 12000;
inline constexpr int64_t lrcDocMaxBytes = 65536;
inline constexpr int64_t lrcDocMaxZ = 16320;
inline constexpr int64_t fetchSkipS = 604800;
inline constexpr int64_t fetchAskMax = 32;
inline constexpr int64_t fetchGiveMax = 64;
inline constexpr int64_t bookChunk = 16320;
inline constexpr int64_t bookMaxBytes = 268435456;
inline constexpr int64_t bookNameMaxBytes = 180;

namespace err {
inline constexpr uint8_t unknown = 1;
inline constexpr uint8_t badValue = 2;
inline constexpr uint8_t busy = 3;
inline constexpr uint8_t refused = 4;
inline constexpr uint8_t tooBig = 5;
inline constexpr uint8_t crc = 6;
inline constexpr uint8_t staleRev = 7;
inline constexpr uint8_t noLibrary = 8;
inline constexpr uint8_t noSpace = 9;
inline constexpr uint8_t notFound = 10;
inline constexpr uint8_t readOnly = 11;
inline constexpr uint8_t exists = 12;
inline constexpr uint8_t cancelled = 13;
inline constexpr uint8_t noCard = 14;
inline constexpr uint8_t badSignature = 15;
inline constexpr uint8_t off = 16;
inline constexpr uint8_t ownLyrics = 17;
inline constexpr uint8_t offline = 18;
inline constexpr uint8_t expired = 19;
}

namespace feature {
inline constexpr int settings = 0;
inline constexpr int eq = 1;
inline constexpr int library = 2;
inline constexpr int queue = 3;
inline constexpr int image = 4;
inline constexpr int art = 5;
inline constexpr int lyrics = 6;
inline constexpr int update = 7;
inline constexpr int clockAuto = 8;
inline constexpr int eqPresets = 9;
inline constexpr int artBlock = 10;
inline constexpr int lyricsGet = 11;
inline constexpr int artPick = 12;
inline constexpr int imgOrigin = 13;
inline constexpr int stateClock = 14;
inline constexpr int eqSlots = 15;
inline constexpr int eqGraphic = 16;
inline constexpr int eqPass = 17;
inline constexpr int outputKinds = 18;
inline constexpr int rowConfirm = 19;
inline constexpr int search = 20;
inline constexpr int lyricsOffset = 21;
inline constexpr int receiver = 22;
inline constexpr int playLog = 23;
inline constexpr int genres = 24;
inline constexpr int queueAdd = 25;
inline constexpr int phoneFiles = 26;
inline constexpr int updSig = 27;
inline constexpr int imgSource = 28;
inline constexpr int eqStages = 29;
inline constexpr int liveRows = 30;
inline constexpr int artId = 31;
inline constexpr int svcLogin = 32;
inline constexpr int receiverMode = 33;
inline constexpr int libSections = 34;
inline constexpr int svcAccount = 35;
inline constexpr int imgFocusX = 36;
inline constexpr int appPkg = 37;
inline constexpr int heartState = 38;
inline constexpr int trackArtist = 39;
inline constexpr int libNext = 40;
inline constexpr int libDelete = 41;
inline constexpr int cardLog = 42;
inline constexpr int scrobWifi = 43;
inline constexpr int quickplay = 44;
inline constexpr int playlistEdit = 45;
inline constexpr int trackInfo = 46;
inline constexpr int artistSongs = 47;
inline constexpr int books = 48;
inline constexpr int web = 49;
inline constexpr int cardFiles = 50;
inline constexpr int libPages = 51;
inline constexpr int nowState = 52;
inline constexpr int rowPages = 53;
inline constexpr int about = 54;
inline constexpr int updNotice = 55;
inline constexpr int playerPkg = 56;
inline constexpr int lyricsSyl = 57;
inline constexpr int fetchShare = 58;
inline constexpr int pkgGo = 59;
inline constexpr int srcMade = 60;
inline constexpr int playWhole = 61;
inline constexpr int lyricsExact = 62;
inline constexpr int updWant = 63;
}

namespace msg {
inline constexpr uint8_t HELLO = 0x01;
inline constexpr uint8_t PING = 0x02;
inline constexpr uint8_t BYE = 0x03;
inline constexpr uint8_t STATE = 0x10;
inline constexpr uint8_t SCHEMA = 0x11;
inline constexpr uint8_t SETTINGS = 0x12;
inline constexpr uint8_t EQ = 0x13;
inline constexpr uint8_t QUEUE = 0x14;
inline constexpr uint8_t LIB = 0x15;
inline constexpr uint8_t LIVE = 0x16;
inline constexpr uint8_t TRANSPORT = 0x20;
inline constexpr uint8_t VOLUME = 0x21;
inline constexpr uint8_t SET = 0x22;
inline constexpr uint8_t DRAFT = 0x23;
inline constexpr uint8_t EQ_SET = 0x24;
inline constexpr uint8_t PLAY = 0x25;
inline constexpr uint8_t QUEUE_OP = 0x26;
inline constexpr uint8_t LIB_GET = 0x27;
inline constexpr uint8_t ACTION = 0x28;
inline constexpr uint8_t ART_GET = 0x29;
inline constexpr uint8_t LRC_PUT = 0x2a;
inline constexpr uint8_t LRC_DEL = 0x2b;
inline constexpr uint8_t UPD_BEGIN = 0x2c;
inline constexpr uint8_t UPD_DATA = 0x2d;
inline constexpr uint8_t UPD_END = 0x2e;
inline constexpr uint8_t UPD_ABORT = 0x2f;
inline constexpr uint8_t IMG_BEGIN = 0x30;
inline constexpr uint8_t IMG_DATA = 0x32;
inline constexpr uint8_t IMG_END = 0x33;
inline constexpr uint8_t IMG_LIST = 0x34;
inline constexpr uint8_t IMG_DEL = 0x35;
inline constexpr uint8_t IMG_ABORT = 0x36;
inline constexpr uint8_t EQ_PRESET = 0x37;
inline constexpr uint8_t ART_BLOCK = 0x38;
inline constexpr uint8_t LYR_GET = 0x39;
inline constexpr uint8_t ART_PICK = 0x3a;
inline constexpr uint8_t IMG_TAG = 0x3b;
inline constexpr uint8_t LYR_OFFSET = 0x3c;
inline constexpr uint8_t PLAYLOG_GET = 0x3d;
inline constexpr uint8_t PLAYLOG_ACK = 0x3e;
inline constexpr uint8_t STREAM_READ = 0x3f;
inline constexpr uint8_t STREAM_CANCEL = 0x40;
inline constexpr uint8_t PHONE_LIST = 0x41;
inline constexpr uint8_t PHONE_ART = 0x42;
inline constexpr uint8_t SVC_LOGIN = 0x43;
inline constexpr uint8_t SVC_LOGIN_END = 0x44;
inline constexpr uint8_t SVC_PKCE = 0x45;
inline constexpr uint8_t SVC_KEYS = 0x46;
inline constexpr uint8_t RECEIVER_MODE = 0x47;
inline constexpr uint8_t SVC_LOGIN_START = 0x48;
inline constexpr uint8_t SVC_LOGOUT = 0x49;
inline constexpr uint8_t SVC_STATE = 0x4a;
inline constexpr uint8_t APP_BEGIN = 0x4b;
inline constexpr uint8_t APP_DATA = 0x4c;
inline constexpr uint8_t APP_END = 0x4d;
inline constexpr uint8_t APP_ABORT = 0x4e;
inline constexpr uint8_t APP_STATE = 0x4f;
inline constexpr uint8_t LIB_DELETE = 0x50;
inline constexpr uint8_t BIND_ASK = 0x51;
inline constexpr uint8_t SCROB_AUTH = 0x52;
inline constexpr uint8_t QP_GET = 0x53;
inline constexpr uint8_t QP_PIN = 0x54;
inline constexpr uint8_t PL_EDIT = 0x55;
inline constexpr uint8_t TRACK_INFO = 0x56;
inline constexpr uint8_t WEB_PAIR_BEGIN = 0x57;
inline constexpr uint8_t WEB_PAIR_END = 0x58;
inline constexpr uint8_t WEB_AUTH = 0x59;
inline constexpr uint8_t WEB_SEALED = 0x5a;
inline constexpr uint8_t DEV_NAME = 0x5b;
inline constexpr uint8_t STORAGE_GET = 0x5c;
inline constexpr uint8_t CARD_LIST = 0x5d;
inline constexpr uint8_t TRASH_LIST = 0x5e;
inline constexpr uint8_t CARD_OP = 0x5f;
inline constexpr uint8_t CARD_PUT = 0x60;
inline constexpr uint8_t CARD_DATA = 0x61;
inline constexpr uint8_t CARD_MARK = 0x62;
inline constexpr uint8_t CARD_END = 0x63;
inline constexpr uint8_t CARD_ACK = 0x64;
inline constexpr uint8_t WEB_ACCOUNT = 0x65;
inline constexpr uint8_t WEB_LOGIN_INFO = 0x66;
inline constexpr uint8_t WEB_LOGIN_BEGIN = 0x67;
inline constexpr uint8_t WEB_LOGIN_END = 0x68;
inline constexpr uint8_t WEB_PLAY = 0x69;
inline constexpr uint8_t WEB_PLAYED = 0x6a;
inline constexpr uint8_t WEB_PLAY_END = 0x6b;
inline constexpr uint8_t CARD_PLAN = 0x6c;
inline constexpr uint8_t LIB_INDEX = 0x6d;
inline constexpr uint8_t WEB_REMOTE = 0x6e;
inline constexpr uint8_t UPD_NOTICE = 0x6f;
inline constexpr uint8_t UPD_WANT = 0x70;
inline constexpr uint8_t UPD_WANT_FAIL = 0x71;
inline constexpr uint8_t WEB_SCROB_GET = 0x72;
inline constexpr uint8_t WEB_SCROB_LASTFM = 0x73;
inline constexpr uint8_t WEB_SCROB_LB = 0x74;
inline constexpr uint8_t WEB_SCROB_OUT = 0x75;
inline constexpr uint8_t WEB_SCROB = 0x76;
inline constexpr uint8_t PKG_BEGIN = 0x7b;
inline constexpr uint8_t PKG_DATA = 0x7c;
inline constexpr uint8_t PKG_END = 0x7d;
inline constexpr uint8_t PKG_ABORT = 0x7e;
inline constexpr uint8_t LRC_DOC = 0x7f;
inline constexpr uint8_t FETCH_SKIP = 0x80;
inline constexpr uint8_t LOGS_GET = 0x81;
inline constexpr uint8_t CARD_GET = 0x82;
inline constexpr uint8_t BOOK_BEGIN = 0x83;
inline constexpr uint8_t BOOK_DATA = 0x84;
inline constexpr uint8_t BOOK_END = 0x85;
inline constexpr uint8_t BOOK_ABORT = 0x86;
inline constexpr uint8_t BOOK_STATE = 0x87;
inline constexpr uint8_t PHOTO_GET = 0x88;
inline constexpr uint8_t TAG_GET = 0x89;
inline constexpr uint8_t TAG_SET = 0x8a;
inline constexpr uint8_t TAG_STATE = 0x8b;
inline constexpr uint8_t TAG_FIND = 0x8c;
inline constexpr uint8_t TAG_SONGS = 0x8d;
inline constexpr uint8_t ADDR_LIST = 0x8f;
inline constexpr uint8_t ADDR_OP = 0x90;
inline constexpr uint8_t SYNC_STATE = 0x92;
inline constexpr uint8_t SYNC_GROUP = 0x93;
inline constexpr uint8_t SYNC_LIST = 0x94;
inline constexpr uint8_t SYNC_GET = 0x95;
inline constexpr uint8_t SYNC_DONE = 0x96;
inline constexpr uint8_t SYNC_INFO = 0x98;
inline constexpr uint8_t SYNC_CFG = 0x99;
inline constexpr uint8_t SYNC_VIEW = 0x9a;
inline constexpr uint8_t SYNC_RUN = 0x9b;
}

namespace val {
namespace SOURCE {
inline constexpr uint8_t local = 0;
inline constexpr uint8_t phone = 1;
inline constexpr uint8_t phoneFile = 2;
}
namespace OUTPUT {
inline constexpr uint8_t wired = 0;
inline constexpr uint8_t btHeadset = 1;
inline constexpr uint8_t phoneReceiver = 2;
inline constexpr uint8_t speaker = 3;
inline constexpr uint8_t usbDac = 4;
}
namespace REPEAT {
inline constexpr uint8_t off = 0;
inline constexpr uint8_t all = 1;
inline constexpr uint8_t one = 2;
}
namespace CARD {
inline constexpr uint8_t out = 0;
inline constexpr uint8_t error = 1;
inline constexpr uint8_t busy = 2;
inline constexpr uint8_t ready = 3;
inline constexpr uint8_t unfinished = 4;
}
namespace BYE_REASON {
inline constexpr uint8_t version = 0;
inline constexpr uint8_t replaced = 1;
inline constexpr uint8_t refused = 2;
inline constexpr uint8_t companionOff = 3;
inline constexpr uint8_t shutdown = 4;
inline constexpr uint8_t streaming = 5;
inline constexpr uint8_t bluetoothOff = 6;
inline constexpr uint8_t install = 7;
inline constexpr uint8_t features = 8;
inline constexpr uint8_t resting = 9;
}
namespace ROW_KIND {
inline constexpr uint8_t choice = 0;
inline constexpr uint8_t steps = 1;
inline constexpr uint8_t range = 2;
inline constexpr uint8_t toggle = 3;
inline constexpr uint8_t action = 4;
inline constexpr uint8_t draft = 5;
inline constexpr uint8_t info = 6;
}
namespace ROW_FLAG {
inline constexpr uint8_t readOnly = 0;
inline constexpr uint8_t restart = 1;
inline constexpr uint8_t boardOnly = 2;
inline constexpr uint8_t confirm = 3;
}
namespace EQ_OUTPUT {
inline constexpr uint8_t wired = 0;
inline constexpr uint8_t bt = 1;
}
namespace BAND_TYPE {
inline constexpr uint8_t off = 0;
inline constexpr uint8_t peak = 1;
inline constexpr uint8_t lowShelf = 2;
inline constexpr uint8_t highShelf = 3;
inline constexpr uint8_t bandPass = 4;
inline constexpr uint8_t lowPass = 5;
inline constexpr uint8_t highPass = 6;
inline constexpr uint8_t allPass = 7;
}
namespace EQ_MODE {
inline constexpr uint8_t parametric = 0;
inline constexpr uint8_t graphic = 1;
}
namespace VIEW {
inline constexpr uint8_t artists = 0;
inline constexpr uint8_t albums = 1;
inline constexpr uint8_t songs = 2;
inline constexpr uint8_t artistAlbums = 3;
inline constexpr uint8_t albumTracks = 4;
inline constexpr uint8_t playlists = 5;
inline constexpr uint8_t folders = 6;
inline constexpr uint8_t favorites = 7;
inline constexpr uint8_t searchArtists = 8;
inline constexpr uint8_t searchAlbums = 9;
inline constexpr uint8_t searchSongs = 10;
inline constexpr uint8_t genres = 11;
inline constexpr uint8_t artistSongs = 12;
inline constexpr uint8_t genreAlbums = 13;
inline constexpr uint8_t folderTracks = 14;
inline constexpr uint8_t books = 15;
inline constexpr uint8_t albumsAdded = 16;
inline constexpr uint8_t through = 17;
inline constexpr uint8_t disliked = 18;
}
namespace TRANSPORT_CMD {
inline constexpr uint8_t toggle = 0;
inline constexpr uint8_t play = 1;
inline constexpr uint8_t pause = 2;
inline constexpr uint8_t next = 3;
inline constexpr uint8_t prev = 4;
inline constexpr uint8_t seek = 5;
inline constexpr uint8_t shuffle = 6;
inline constexpr uint8_t repeat = 7;
inline constexpr uint8_t skip = 8;
inline constexpr uint8_t speed = 9;
}
namespace DRAFT_KIND {
inline constexpr uint8_t usbMode = 0;
inline constexpr uint8_t btCodec = 1;
inline constexpr uint8_t sleep = 2;
inline constexpr uint8_t clock = 3;
}
namespace BT_ROLE {
inline constexpr uint8_t receiver = 0;
inline constexpr uint8_t headphones = 1;
}
namespace DRAFT_STATUS {
inline constexpr uint8_t done = 0;
inline constexpr uint8_t pending = 1;
}
namespace QUEUE_CMD {
inline constexpr uint8_t page = 0;
inline constexpr uint8_t playAt = 1;
inline constexpr uint8_t remove = 2;
inline constexpr uint8_t move = 3;
inline constexpr uint8_t playNext = 4;
inline constexpr uint8_t clear = 5;
inline constexpr uint8_t add = 6;
}
namespace ACTION_CMD {
inline constexpr uint8_t rescan = 0;
inline constexpr uint8_t shuffleLibrary = 1;
inline constexpr uint8_t favorite = 2;
inline constexpr uint8_t heart = 3;
}
namespace IMG_KIND {
inline constexpr uint8_t artist = 0;
}
namespace ABORT_CODE {
inline constexpr uint8_t crc = 0;
inline constexpr uint8_t badValue = 1;
inline constexpr uint8_t noSpace = 2;
inline constexpr uint8_t busy = 3;
inline constexpr uint8_t offsetMismatch = 4;
inline constexpr uint8_t superseded = 5;
inline constexpr uint8_t writeError = 6;
inline constexpr uint8_t noCard = 7;
}
namespace EQ_PRESET_OP {
inline constexpr uint8_t save = 0;
inline constexpr uint8_t remove = 1;
inline constexpr uint8_t rename = 2;
inline constexpr uint8_t update = 3;
inline constexpr uint8_t resetCustom = 4;
inline constexpr uint8_t exportPreset = 5;
}
namespace BLOCK_CMD {
inline constexpr uint8_t blockImage = 0;
inline constexpr uint8_t wrongArtist = 1;
}
namespace LYRICS_KIND {
inline constexpr uint8_t synced = 0;
inline constexpr uint8_t plain = 1;
}
namespace IMG_ORIGIN {
inline constexpr uint8_t library = 0;
inline constexpr uint8_t phone = 1;
}
namespace SVC_LOGIN_RESULT {
inline constexpr uint8_t done = 0;
inline constexpr uint8_t expired = 1;
inline constexpr uint8_t cancelled = 2;
inline constexpr uint8_t failed = 3;
}
namespace APP_RESULT {
inline constexpr uint8_t installed = 0;
inline constexpr uint8_t declined = 1;
inline constexpr uint8_t refused = 2;
inline constexpr uint8_t updatePending = 3;
}
namespace SCROB_SERVICE {
inline constexpr uint8_t lastfm = 1;
inline constexpr uint8_t listenbrainz = 2;
}
namespace QP_SECTION {
inline constexpr uint8_t pins = 0;
inline constexpr uint8_t history = 1;
inline constexpr uint8_t newAlbums = 2;
}
namespace QP_KIND {
inline constexpr uint8_t song = 0;
inline constexpr uint8_t album = 1;
inline constexpr uint8_t artist = 2;
inline constexpr uint8_t service = 3;
}
namespace PL_OP {
inline constexpr uint8_t add = 0;
inline constexpr uint8_t create = 1;
inline constexpr uint8_t remove = 2;
inline constexpr uint8_t move = 3;
inline constexpr uint8_t drop = 4;
inline constexpr uint8_t rename = 5;
}
namespace STORAGE_KIND {
inline constexpr uint8_t music = 0;
inline constexpr uint8_t books = 1;
inline constexpr uint8_t playlists = 2;
inline constexpr uint8_t lyrics = 3;
inline constexpr uint8_t art = 4;
inline constexpr uint8_t parts = 5;
inline constexpr uint8_t trash = 6;
inline constexpr uint8_t other = 7;
}
namespace CARD_OP_KIND {
inline constexpr uint8_t mkdir = 0;
inline constexpr uint8_t rename = 1;
inline constexpr uint8_t move = 2;
inline constexpr uint8_t trash = 3;
inline constexpr uint8_t restore = 4;
inline constexpr uint8_t cancel = 5;
inline constexpr uint8_t close = 6;
}
namespace CARD_FS {
inline constexpr uint8_t vfat = 0;
inline constexpr uint8_t exfat = 1;
inline constexpr uint8_t other = 2;
}
namespace CARD_OP_FAIL {
inline constexpr uint8_t overCap = 0;
inline constexpr uint8_t locked = 1;
inline constexpr uint8_t busy = 2;
inline constexpr uint8_t notFound = 3;
inline constexpr uint8_t exists = 4;
inline constexpr uint8_t io = 5;
inline constexpr uint8_t badName = 6;
inline constexpr uint8_t nested = 7;
inline constexpr uint8_t intoSelf = 8;
inline constexpr uint8_t cueSub = 9;
inline constexpr uint8_t recovered = 10;
inline constexpr uint8_t notMade = 11;
}
namespace LYR_ROLE {
inline constexpr uint8_t translit = 0;
inline constexpr uint8_t translation = 1;
inline constexpr uint8_t background = 2;
}
namespace PKG_WHY {
inline constexpr uint8_t file = 0;
inline constexpr uint8_t changed = 1;
inline constexpr uint8_t fit = 2;
inline constexpr uint8_t bound = 3;
inline constexpr uint8_t battery = 4;
inline constexpr uint8_t busy = 5;
inline constexpr uint8_t card = 6;
inline constexpr uint8_t dev = 7;
inline constexpr uint8_t cut = 8;
inline constexpr uint8_t notSigned = 9;
inline constexpr uint8_t signature = 10;
inline constexpr uint8_t size = 11;
inline constexpr uint8_t firmware = 12;
inline constexpr uint8_t space = 13;
inline constexpr uint8_t trust = 14;
inline constexpr uint8_t older = 15;
inline constexpr uint8_t pin = 16;
inline constexpr uint8_t board = 17;
inline constexpr uint8_t key = 18;
inline constexpr uint8_t handoff = 19;
inline constexpr uint8_t rescue = 20;
inline constexpr uint8_t kept = 21;
inline constexpr uint8_t other = 22;
inline constexpr uint8_t back = 23;
inline constexpr uint8_t keep = 24;
}
namespace FETCH_KIND {
inline constexpr uint8_t lyrics = 0;
inline constexpr uint8_t artist = 1;
inline constexpr uint8_t cover = 2;
}
namespace FETCH_SRC {
inline constexpr uint8_t lrclib = 0;
inline constexpr uint8_t netease = 1;
inline constexpr uint8_t lrcred = 2;
inline constexpr uint8_t musicbrainz = 3;
inline constexpr uint8_t wikimedia = 4;
inline constexpr uint8_t theaudiodb = 5;
inline constexpr uint8_t discogs = 6;
inline constexpr uint8_t deezer = 7;
inline constexpr uint8_t hand = 8;
}
namespace PROV_BY {
inline constexpr uint8_t unknown = 0;
inline constexpr uint8_t phone = 1;
inline constexpr uint8_t unit = 2;
inline constexpr uint8_t service = 3;
inline constexpr uint8_t dev = 4;
inline constexpr uint8_t web = 5;
}
namespace HEART {
inline constexpr uint8_t none = 0;
inline constexpr uint8_t favorite = 1;
inline constexpr uint8_t disliked = 2;
}
namespace WEB_SCROB_ROW {
inline constexpr uint8_t hidden = 0;
inline constexpr uint8_t signedOut = 1;
inline constexpr uint8_t signingIn = 2;
inline constexpr uint8_t user = 3;
inline constexpr uint8_t again = 4;
inline constexpr uint8_t paused = 5;
inline constexpr uint8_t phoneInUse = 6;
inline constexpr uint8_t waiting = 7;
inline constexpr uint8_t phoneUser = 8;
}
namespace WEB_SCROB_SIGN {
inline constexpr uint8_t none = 0;
inline constexpr uint8_t starting = 1;
inline constexpr uint8_t pending = 2;
inline constexpr uint8_t done = 3;
inline constexpr uint8_t failed = 4;
inline constexpr uint8_t offline = 5;
inline constexpr uint8_t cancelled = 6;
}
namespace BOOK_RESULT {
inline constexpr uint8_t shelved = 0;
inline constexpr uint8_t refused = 1;
}
namespace LOW_POWER {
inline constexpr uint8_t off = 0;
inline constexpr uint8_t linked = 1;
inline constexpr uint8_t resting = 2;
}
namespace FEATURE2 {
inline constexpr uint8_t lowPower = 0;
inline constexpr uint8_t syncRun = 1;
}
namespace SYNC_MODE {
inline constexpr uint8_t fill = 0;
inline constexpr uint8_t same = 1;
inline constexpr uint8_t match = 2;
}
namespace SYNC_WINDOW {
inline constexpr uint8_t none = 0;
inline constexpr uint8_t ready = 1;
inline constexpr uint8_t starting = 2;
inline constexpr uint8_t searching = 3;
inline constexpr uint8_t waiting = 4;
inline constexpr uint8_t running = 5;
inline constexpr uint8_t done = 6;
inline constexpr uint8_t failed = 7;
inline constexpr uint8_t noWifi = 8;
inline constexpr uint8_t stopped = 9;
}
namespace ADDR_KIND {
inline constexpr uint8_t station = 0;
}
namespace ADDR_CMD {
inline constexpr uint8_t page = 0;
inline constexpr uint8_t add = 1;
inline constexpr uint8_t change = 2;
inline constexpr uint8_t remove = 3;
inline constexpr uint8_t play = 4;
}
}

namespace tag {
namespace HELLO {
inline constexpr uint8_t magic = 1;
inline constexpr uint8_t major = 2;
inline constexpr uint8_t minor = 3;
inline constexpr uint8_t appVersion = 4;
inline constexpr uint8_t features = 5;
inline constexpr uint8_t features2 = 6;
}
namespace HELLO_reply {
inline constexpr uint8_t magic = 1;
inline constexpr uint8_t major = 2;
inline constexpr uint8_t minor = 3;
inline constexpr uint8_t board = 4;
inline constexpr uint8_t version = 5;
inline constexpr uint8_t screenW = 6;
inline constexpr uint8_t screenH = 7;
inline constexpr uint8_t backdropW = 8;
inline constexpr uint8_t backdropH = 9;
inline constexpr uint8_t maxPayload = 10;
inline constexpr uint8_t idleMs = 11;
inline constexpr uint8_t busyMs = 12;
inline constexpr uint8_t features = 13;
inline constexpr uint8_t libRev = 14;
inline constexpr uint8_t settingsRev = 15;
inline constexpr uint8_t snapRev = 16;
inline constexpr uint8_t eqSlot = 17;
inline constexpr uint8_t bandTypes = 18;
inline constexpr uint8_t phoneMime = 19;
inline constexpr uint8_t phoneMaxRate = 20;
inline constexpr uint8_t phoneMaxBits = 21;
inline constexpr uint8_t service = 22;
inline constexpr uint8_t bindToken = 23;
inline constexpr uint8_t bootId = 24;
inline constexpr uint8_t webNonce = 25;
inline constexpr uint8_t webId = 26;
inline constexpr uint8_t webAccount = 27;
inline constexpr uint8_t aboutLine = 28;
inline constexpr uint8_t imageBuild = 29;
inline constexpr uint8_t imageVersion = 30;
inline constexpr uint8_t pkgMinSeq = 31;
inline constexpr uint8_t pkgArmed = 32;
inline constexpr uint8_t pkgGoMin = 33;
inline constexpr uint8_t pkgPrompt = 34;
inline constexpr uint8_t pkgWent = 35;
inline constexpr uint8_t updateFile = 36;
inline constexpr uint8_t playlistsOff = 37;
inline constexpr uint8_t webUsbSetup = 38;
inline constexpr uint8_t internal = 39;
inline constexpr uint8_t logs = 40;
inline constexpr uint8_t features2 = 41;
inline constexpr uint8_t updateInside = 42;
inline constexpr uint8_t bookMax = 43;
inline constexpr uint8_t imageLeft = 44;
inline constexpr uint8_t devSync = 45;
inline constexpr uint8_t noNet = 46;
}
namespace BYE {
inline constexpr uint8_t reason = 1;
inline constexpr uint8_t major = 2;
inline constexpr uint8_t minor = 3;
inline constexpr uint8_t backMs = 4;
inline constexpr uint8_t taken = 5;
}
namespace STATE {
inline constexpr uint8_t source = 1;
inline constexpr uint8_t output = 2;
inline constexpr uint8_t track = 3;
inline constexpr uint8_t title = 4;
inline constexpr uint8_t artist = 5;
inline constexpr uint8_t artists = 6;
inline constexpr uint8_t mbids = 7;
inline constexpr uint8_t durationMs = 8;
inline constexpr uint8_t positionMs = 9;
inline constexpr uint8_t sampleMs = 10;
inline constexpr uint8_t sentMs = 11;
inline constexpr uint8_t playing = 12;
inline constexpr uint8_t shuffle = 13;
inline constexpr uint8_t repeat = 14;
inline constexpr uint8_t volume = 15;
inline constexpr uint8_t maxVolume = 16;
inline constexpr uint8_t battery = 17;
inline constexpr uint8_t queueRev = 18;
inline constexpr uint8_t slot = 19;
inline constexpr uint8_t slots = 20;
inline constexpr uint8_t libRev = 21;
inline constexpr uint8_t album = 22;
inline constexpr uint8_t sleepLeftS = 23;
inline constexpr uint8_t charging = 24;
inline constexpr uint8_t cardFreeMiB = 25;
inline constexpr uint8_t cardTotalMiB = 26;
inline constexpr uint8_t volumePct = 27;
inline constexpr uint8_t volumeStepPct = 28;
inline constexpr uint8_t lyrics = 29;
inline constexpr uint8_t maxVolumePct = 30;
inline constexpr uint8_t favorite = 31;
inline constexpr uint8_t snapRev = 32;
inline constexpr uint8_t lyricsPlain = 33;
inline constexpr uint8_t lyricsCrc = 34;
inline constexpr uint8_t positionHeld = 35;
inline constexpr uint8_t eqSlot = 36;
inline constexpr uint8_t card = 37;
inline constexpr uint8_t lyricsOffsetMs = 38;
inline constexpr uint8_t receiver = 39;
inline constexpr uint8_t playLogSeq = 40;
inline constexpr uint8_t phoneName = 41;
inline constexpr uint8_t phoneArtCrc = 42;
inline constexpr uint8_t phoneTrackNo = 43;
inline constexpr uint8_t phoneTracks = 44;
inline constexpr uint8_t phoneFile = 45;
inline constexpr uint8_t buffering = 46;
inline constexpr uint8_t aheadMs = 47;
inline constexpr uint8_t imgHold = 48;
inline constexpr uint8_t updHold = 49;
inline constexpr uint8_t eqEarSlot = 50;
inline constexpr uint8_t service = 51;
inline constexpr uint8_t serviceKey = 52;
inline constexpr uint8_t cardLogSeq = 53;
inline constexpr uint8_t scrobAuthRev = 54;
inline constexpr uint8_t scrobRefused = 55;
inline constexpr uint8_t qpRev = 56;
inline constexpr uint8_t scanFound = 57;
inline constexpr uint8_t book = 58;
inline constexpr uint8_t speedPct = 59;
inline constexpr uint8_t sleepEnd = 60;
inline constexpr uint8_t scanFailed = 61;
inline constexpr uint8_t listKey = 62;
inline constexpr uint8_t genre = 63;
inline constexpr uint8_t folder = 64;
inline constexpr uint8_t albumKey = 65;
inline constexpr uint8_t aboutLine = 66;
inline constexpr uint8_t appsWord = 67;
inline constexpr uint8_t scrobParked = 68;
inline constexpr uint8_t scrobWord = 69;
inline constexpr uint8_t lyricsSyl = 71;
inline constexpr uint8_t lyricsCrcFull = 72;
inline constexpr uint8_t isrc = 73;
inline constexpr uint8_t lyricsFrom = 74;
inline constexpr uint8_t lyricsWant = 75;
inline constexpr uint8_t artRev = 76;
inline constexpr uint8_t cardQueue = 77;
inline constexpr uint8_t heart = 78;
inline constexpr uint8_t lowPower = 79;
inline constexpr uint8_t waitMs = 80;
inline constexpr uint8_t ahead = 81;
inline constexpr uint8_t playMs = 82;
inline constexpr uint8_t syncRun = 84;
inline constexpr uint8_t volRev = 85;
}
namespace SCHEMA {
inline constexpr uint8_t pivot = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t total = 3;
inline constexpr uint8_t more = 4;
inline constexpr uint8_t row = 5;
inline constexpr uint8_t rev = 6;
inline constexpr uint8_t pivotIndex = 7;
inline constexpr uint8_t pivotCount = 8;
}
namespace SETTINGS {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t text = 2;
}
namespace EQ {
inline constexpr uint8_t output = 1;
inline constexpr uint8_t key = 2;
inline constexpr uint8_t profile = 3;
inline constexpr uint8_t ints = 4;
inline constexpr uint8_t offset = 5;
inline constexpr uint8_t total = 6;
inline constexpr uint8_t more = 7;
inline constexpr uint8_t slot = 8;
inline constexpr uint8_t mode = 9;
inline constexpr uint8_t graphicKey = 10;
inline constexpr uint8_t graphicName = 11;
inline constexpr uint8_t gains = 12;
inline constexpr uint8_t graphicOffset = 13;
inline constexpr uint8_t graphicTotal = 14;
inline constexpr uint8_t on = 15;
inline constexpr uint8_t target = 16;
inline constexpr uint8_t headset = 17;
inline constexpr uint8_t gainMin10 = 18;
inline constexpr uint8_t gainMax10 = 19;
inline constexpr uint8_t origin = 20;
inline constexpr uint8_t total10 = 21;
inline constexpr uint8_t totalOff = 22;
inline constexpr uint8_t peak10 = 23;
inline constexpr uint8_t act = 24;
}
namespace QUEUE {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t total = 3;
inline constexpr uint8_t more = 4;
inline constexpr uint8_t item = 5;
}
namespace LIB {
inline constexpr uint8_t libRev = 1;
inline constexpr uint8_t view = 2;
inline constexpr uint8_t parent = 3;
inline constexpr uint8_t offset = 4;
inline constexpr uint8_t total = 5;
inline constexpr uint8_t more = 6;
inline constexpr uint8_t row = 7;
inline constexpr uint8_t snapRev = 8;
inline constexpr uint8_t section = 9;
}
namespace LIVE {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t text = 2;
}
namespace TRANSPORT {
inline constexpr uint8_t cmd = 1;
inline constexpr uint8_t seekMs = 2;
inline constexpr uint8_t on = 3;
inline constexpr uint8_t repeat = 4;
inline constexpr uint8_t skipMs = 5;
inline constexpr uint8_t speedPct = 6;
inline constexpr uint8_t track = 7;
inline constexpr uint8_t key = 8;
inline constexpr uint8_t cmdId = 9;
}
namespace VOLUME {
inline constexpr uint8_t set = 1;
inline constexpr uint8_t step = 2;
inline constexpr uint8_t percent = 3;
inline constexpr uint8_t cmdId = 4;
inline constexpr uint8_t volRev = 5;
}
namespace SET {
inline constexpr uint8_t text = 1;
inline constexpr uint8_t cmdId = 2;
}
namespace SET_reply {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t kept = 2;
inline constexpr uint8_t refused = 3;
}
namespace DRAFT {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t value = 2;
inline constexpr uint8_t role = 3;
inline constexpr uint8_t minutes = 4;
inline constexpr uint8_t unixS = 5;
inline constexpr uint8_t zoneS = 6;
inline constexpr uint8_t automatic = 7;
inline constexpr uint8_t sleepEnd = 8;
inline constexpr uint8_t cmdId = 9;
}
namespace DRAFT_reply {
inline constexpr uint8_t status = 1;
}
namespace EQ_SET {
inline constexpr uint8_t output = 1;
inline constexpr uint8_t key = 2;
inline constexpr uint8_t ints = 3;
inline constexpr uint8_t slot = 4;
inline constexpr uint8_t mode = 5;
inline constexpr uint8_t graphicKey = 6;
inline constexpr uint8_t gains = 7;
inline constexpr uint8_t on = 8;
inline constexpr uint8_t target = 9;
inline constexpr uint8_t cmdId = 10;
}
namespace PLAY {
inline constexpr uint8_t view = 1;
inline constexpr uint8_t parent = 2;
inline constexpr uint8_t libRev = 3;
inline constexpr uint8_t start = 4;
inline constexpr uint8_t shuffle = 5;
inline constexpr uint8_t track = 6;
inline constexpr uint8_t snapRev = 7;
inline constexpr uint8_t phoneList = 8;
inline constexpr uint8_t service = 9;
inline constexpr uint8_t serviceKey = 10;
inline constexpr uint8_t startMs = 11;
inline constexpr uint8_t paused = 12;
inline constexpr uint8_t order = 13;
inline constexpr uint8_t fromPlay = 14;
inline constexpr uint8_t origins = 15;
inline constexpr uint8_t entryOrigin = 16;
inline constexpr uint8_t dropMissing = 17;
inline constexpr uint8_t whole = 18;
inline constexpr uint8_t fromStart = 19;
inline constexpr uint8_t cmdId = 20;
}
namespace QUEUE_OP {
inline constexpr uint8_t cmd = 1;
inline constexpr uint8_t rev = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t count = 4;
inline constexpr uint8_t slot = 5;
inline constexpr uint8_t to = 6;
inline constexpr uint8_t track = 7;
inline constexpr uint8_t view = 8;
inline constexpr uint8_t parent = 9;
inline constexpr uint8_t libRev = 10;
inline constexpr uint8_t snapRev = 11;
inline constexpr uint8_t phoneList = 12;
inline constexpr uint8_t startMs = 13;
inline constexpr uint8_t paused = 14;
inline constexpr uint8_t fromPlay = 15;
inline constexpr uint8_t cmdId = 16;
}
namespace QUEUE_OP_reply {
inline constexpr uint8_t added = 1;
inline constexpr uint8_t rev = 2;
}
namespace LIB_GET {
inline constexpr uint8_t view = 1;
inline constexpr uint8_t parent = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t count = 4;
inline constexpr uint8_t libRev = 5;
inline constexpr uint8_t snapRev = 6;
}
namespace LIB_GET_reply {
inline constexpr uint8_t next = 1;
}
namespace ACTION {
inline constexpr uint8_t cmd = 1;
inline constexpr uint8_t track = 2;
inline constexpr uint8_t service = 3;
inline constexpr uint8_t serviceKey = 4;
inline constexpr uint8_t heart = 5;
inline constexpr uint8_t cmdId = 6;
}
namespace ART_GET {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t px = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t have = 4;
inline constexpr uint8_t service = 5;
inline constexpr uint8_t serviceKey = 6;
}
namespace ART_GET_reply {
inline constexpr uint8_t crc = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t w = 3;
inline constexpr uint8_t h = 4;
inline constexpr uint8_t offset = 5;
inline constexpr uint8_t data = 6;
inline constexpr uint8_t art = 7;
}
namespace LRC_PUT {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t libRev = 2;
inline constexpr uint8_t text = 3;
inline constexpr uint8_t crc = 4;
inline constexpr uint8_t snapRev = 5;
inline constexpr uint8_t phoneFile = 6;
inline constexpr uint8_t src = 7;
}
namespace LRC_PUT_reply {
inline constexpr uint8_t lyrics = 1;
inline constexpr uint8_t lyricsPlain = 2;
inline constexpr uint8_t lyricsSyl = 3;
}
namespace LRC_DEL {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t phoneFile = 2;
inline constexpr uint8_t crc = 3;
inline constexpr uint8_t offsetMs = 4;
}
namespace LRC_DEL_reply {
inline constexpr uint8_t lyrics = 1;
inline constexpr uint8_t lyricsPlain = 2;
}
namespace UPD_BEGIN {
inline constexpr uint8_t board = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t md5 = 3;
inline constexpr uint8_t sig = 4;
}
namespace UPD_BEGIN_reply {
inline constexpr uint8_t offset = 1;
}
namespace UPD_DATA {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t data = 2;
}
namespace UPD_END {
inline constexpr uint8_t md5 = 1;
}
namespace UPD_ABORT {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t code = 2;
}
namespace IMG_BEGIN {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t mbid = 3;
inline constexpr uint8_t total = 4;
inline constexpr uint8_t crc = 5;
inline constexpr uint8_t w = 6;
inline constexpr uint8_t h = 7;
inline constexpr uint8_t wrongArtist = 8;
inline constexpr uint8_t source = 9;
inline constexpr uint8_t credit = 10;
inline constexpr uint8_t origin = 11;
inline constexpr uint8_t focusX = 12;
inline constexpr uint8_t focusY = 13;
inline constexpr uint8_t full = 14;
}
namespace IMG_BEGIN_reply {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t crc = 2;
}
namespace IMG_DATA {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t data = 2;
}
namespace IMG_END {
inline constexpr uint8_t crc = 1;
}
namespace IMG_LIST {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t count = 2;
}
namespace IMG_LIST_reply {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t more = 3;
inline constexpr uint8_t entry = 4;
inline constexpr uint8_t bytes = 5;
inline constexpr uint8_t cap = 6;
inline constexpr uint8_t srcRoom = 7;
}
namespace IMG_DEL {
inline constexpr uint8_t name = 1;
}
namespace IMG_ABORT {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t code = 3;
}
namespace EQ_PRESET {
inline constexpr uint8_t op = 1;
inline constexpr uint8_t output = 2;
inline constexpr uint8_t key = 3;
inline constexpr uint8_t name = 4;
inline constexpr uint8_t ints = 5;
inline constexpr uint8_t replace = 6;
inline constexpr uint8_t slot = 7;
inline constexpr uint8_t mode = 8;
inline constexpr uint8_t gains = 9;
inline constexpr uint8_t target = 10;
inline constexpr uint8_t cmdId = 11;
}
namespace EQ_PRESET_reply {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t file = 2;
}
namespace ART_BLOCK {
inline constexpr uint8_t cmd = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t mbid = 3;
inline constexpr uint8_t crc = 4;
}
namespace LYR_GET {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t have = 3;
inline constexpr uint8_t phoneFile = 4;
inline constexpr uint8_t haveFull = 5;
inline constexpr uint8_t service = 6;
inline constexpr uint8_t serviceKey = 7;
}
namespace LYR_GET_reply {
inline constexpr uint8_t crc = 1;
inline constexpr uint8_t kind = 2;
inline constexpr uint8_t total = 3;
inline constexpr uint8_t offset = 4;
inline constexpr uint8_t more = 5;
inline constexpr uint8_t line = 6;
inline constexpr uint8_t offsetMs = 7;
inline constexpr uint8_t crcFull = 8;
inline constexpr uint8_t credit = 9;
}
namespace ART_PICK {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t mbid = 2;
}
namespace ART_PICK_reply {
inline constexpr uint8_t shown = 1;
}
namespace IMG_TAG {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t origin = 2;
}
namespace LYR_OFFSET {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t ms = 2;
}
namespace LYR_OFFSET_reply {
inline constexpr uint8_t ms = 1;
}
namespace PLAYLOG_GET {
inline constexpr uint8_t after = 1;
inline constexpr uint8_t count = 2;
inline constexpr uint8_t card = 3;
}
namespace PLAYLOG_GET_reply {
inline constexpr uint8_t log = 1;
inline constexpr uint8_t newest = 2;
inline constexpr uint8_t more = 3;
inline constexpr uint8_t entry = 4;
inline constexpr uint8_t first = 5;
inline constexpr uint8_t held = 6;
inline constexpr uint8_t done = 7;
inline constexpr uint8_t doneLost = 8;
inline constexpr uint8_t zoneS = 9;
}
namespace PLAYLOG_ACK {
inline constexpr uint8_t log = 1;
inline constexpr uint8_t upTo = 2;
inline constexpr uint8_t card = 3;
inline constexpr uint8_t doneUpTo = 4;
}
namespace STREAM_READ {
inline constexpr uint8_t file = 1;
inline constexpr uint8_t rev = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t len = 4;
inline constexpr uint8_t landed = 5;
}
namespace STREAM_READ_reply {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t data = 3;
}
namespace STREAM_CANCEL {
inline constexpr uint8_t seq = 1;
}
namespace PHONE_LIST {
inline constexpr uint8_t list = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t total = 3;
inline constexpr uint8_t item = 4;
}
namespace PHONE_ART {
inline constexpr uint8_t art = 1;
inline constexpr uint8_t px = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t have = 4;
}
namespace PHONE_ART_reply {
inline constexpr uint8_t crc = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t w = 3;
inline constexpr uint8_t h = 4;
inline constexpr uint8_t offset = 5;
inline constexpr uint8_t data = 6;
}
namespace SVC_LOGIN {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t uri = 2;
inline constexpr uint8_t host = 3;
inline constexpr uint8_t userCode = 4;
inline constexpr uint8_t expiresS = 5;
inline constexpr uint8_t seq = 6;
}
namespace SVC_LOGIN_END {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t seq = 2;
inline constexpr uint8_t result = 3;
inline constexpr uint8_t reason = 4;
}
namespace SVC_PKCE {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t authorizeUrl = 2;
inline constexpr uint8_t host = 3;
inline constexpr uint8_t redirectPrefix = 4;
inline constexpr uint8_t seq = 5;
}
namespace SVC_PKCE_reply {
inline constexpr uint8_t redirect = 1;
}
namespace SVC_KEYS {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t key = 2;
}
namespace RECEIVER_MODE {
inline constexpr uint8_t on = 1;
}
namespace SVC_LOGIN_START {
inline constexpr uint8_t service = 1;
}
namespace SVC_LOGIN_START_reply {
inline constexpr uint8_t seq = 1;
}
namespace SVC_LOGOUT {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t account = 2;
inline constexpr uint8_t downloads = 3;
}
namespace SVC_STATE {
inline constexpr uint8_t service = 1;
}
namespace APP_BEGIN {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t version = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t sha = 4;
}
namespace APP_BEGIN_reply {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t stage = 2;
}
namespace APP_DATA {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t data = 2;
}
namespace APP_END {
inline constexpr uint8_t sha = 1;
}
namespace APP_ABORT {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t code = 2;
}
namespace APP_STATE {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t version = 2;
inline constexpr uint8_t state = 3;
inline constexpr uint8_t text = 4;
inline constexpr uint8_t stage = 5;
}
namespace LIB_DELETE {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t album = 2;
inline constexpr uint8_t count = 3;
inline constexpr uint8_t snapRev = 4;
inline constexpr uint8_t bindToken = 5;
inline constexpr uint8_t bootId = 6;
inline constexpr uint8_t cmdId = 7;
}
namespace LIB_DELETE_reply {
inline constexpr uint8_t deleted = 1;
inline constexpr uint8_t failed = 2;
}
namespace BIND_ASK_reply {
inline constexpr uint8_t bindToken = 1;
}
namespace SCROB_AUTH {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t enabled = 2;
inline constexpr uint8_t auth = 3;
inline constexpr uint8_t bindToken = 4;
}
namespace QP_GET {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t count = 2;
inline constexpr uint8_t rev = 3;
inline constexpr uint8_t full = 4;
}
namespace QP_GET_reply {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t snapRev = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t total = 4;
inline constexpr uint8_t more = 5;
inline constexpr uint8_t item = 6;
inline constexpr uint8_t waiting = 7;
inline constexpr uint8_t counts = 8;
}
namespace QP_PIN {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t key = 2;
inline constexpr uint8_t on = 3;
inline constexpr uint8_t snapRev = 4;
inline constexpr uint8_t cmdId = 5;
}
namespace QP_PIN_reply {
inline constexpr uint8_t rev = 1;
}
namespace PL_EDIT {
inline constexpr uint8_t op = 1;
inline constexpr uint8_t source = 2;
inline constexpr uint8_t favorites = 3;
inline constexpr uint8_t track = 4;
inline constexpr uint8_t view = 5;
inline constexpr uint8_t parent = 6;
inline constexpr uint8_t libRev = 7;
inline constexpr uint8_t snapRev = 8;
inline constexpr uint8_t row = 9;
inline constexpr uint8_t step = 10;
inline constexpr uint8_t bindToken = 11;
inline constexpr uint8_t bootId = 12;
inline constexpr uint8_t to = 14;
inline constexpr uint8_t name = 15;
inline constexpr uint8_t cmdId = 16;
}
namespace PL_EDIT_reply {
inline constexpr uint8_t added = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t source = 3;
inline constexpr uint8_t row = 4;
inline constexpr uint8_t libRev = 5;
}
namespace TRACK_INFO {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t snapRev = 2;
}
namespace TRACK_INFO_reply {
inline constexpr uint8_t line = 1;
inline constexpr uint8_t pathRow = 2;
inline constexpr uint8_t snapRev = 3;
inline constexpr uint8_t genreRow = 4;
inline constexpr uint8_t key = 5;
}
namespace WEB_PAIR_BEGIN {
inline constexpr uint8_t commit = 1;
}
namespace WEB_PAIR_BEGIN_reply {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t nonce = 2;
}
namespace WEB_PAIR_END {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t nonce = 2;
inline constexpr uint8_t label = 3;
}
namespace WEB_PAIR_END_reply {
inline constexpr uint8_t tokenId = 1;
}
namespace WEB_AUTH {
inline constexpr uint8_t tokenId = 1;
inline constexpr uint8_t proof = 2;
}
namespace WEB_AUTH_reply {
inline constexpr uint8_t name = 1;
}
namespace WEB_SEALED {
inline constexpr uint8_t ctr = 1;
inline constexpr uint8_t frame = 2;
inline constexpr uint8_t mac = 3;
}
namespace DEV_NAME {
inline constexpr uint8_t name = 1;
}
namespace DEV_NAME_reply {
inline constexpr uint8_t name = 1;
}
namespace STORAGE_GET {
inline constexpr uint8_t internal = 1;
}
namespace STORAGE_GET_reply {
inline constexpr uint8_t totalMiB = 1;
inline constexpr uint8_t freeMiB = 2;
inline constexpr uint8_t part = 3;
inline constexpr uint8_t fs = 4;
}
namespace CARD_LIST {
inline constexpr uint8_t dir = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t rev = 3;
}
namespace CARD_LIST_reply {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t more = 4;
inline constexpr uint8_t entry = 5;
}
namespace TRASH_LIST {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t internal = 2;
}
namespace TRASH_LIST_reply {
inline constexpr uint8_t total = 1;
inline constexpr uint8_t more = 2;
inline constexpr uint8_t entry = 3;
}
namespace CARD_OP {
inline constexpr uint8_t op = 1;
inline constexpr uint8_t path = 2;
inline constexpr uint8_t to = 3;
inline constexpr uint8_t rev = 4;
inline constexpr uint8_t trash = 5;
inline constexpr uint8_t upload = 6;
inline constexpr uint8_t internal = 7;
}
namespace CARD_OP_reply {
inline constexpr uint8_t done = 1;
inline constexpr uint8_t failed = 2;
inline constexpr uint8_t failedPath = 3;
inline constexpr uint8_t dropped = 4;
inline constexpr uint8_t lists = 5;
inline constexpr uint8_t failedWhy = 6;
}
namespace CARD_PUT {
inline constexpr uint8_t path = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t mtime = 3;
inline constexpr uint8_t replace = 4;
inline constexpr uint8_t restart = 5;
}
namespace CARD_PUT_reply {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t offset = 2;
}
namespace CARD_DATA {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t data = 3;
}
namespace CARD_MARK {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t sha256 = 3;
}
namespace CARD_MARK_reply {
inline constexpr uint8_t good = 1;
}
namespace CARD_END {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t sha256 = 2;
}
namespace CARD_END_reply {
inline constexpr uint8_t path = 1;
}
namespace CARD_ACK {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t durable = 2;
inline constexpr uint8_t code = 3;
inline constexpr uint8_t text = 4;
inline constexpr uint8_t wrote = 5;
}
namespace WEB_ACCOUNT {
inline constexpr uint8_t user = 1;
inline constexpr uint8_t salt = 2;
inline constexpr uint8_t iterations = 3;
inline constexpr uint8_t verifier = 4;
}
namespace WEB_ACCOUNT_reply {
inline constexpr uint8_t tokenId = 1;
inline constexpr uint8_t name = 2;
}
namespace WEB_LOGIN_INFO {
inline constexpr uint8_t user = 1;
}
namespace WEB_LOGIN_INFO_reply {
inline constexpr uint8_t salt = 1;
inline constexpr uint8_t iterations = 2;
}
namespace WEB_LOGIN_BEGIN {
inline constexpr uint8_t user = 1;
inline constexpr uint8_t share = 2;
}
namespace WEB_LOGIN_BEGIN_reply {
inline constexpr uint8_t share = 1;
inline constexpr uint8_t confirm = 2;
}
namespace WEB_LOGIN_END {
inline constexpr uint8_t confirm = 1;
inline constexpr uint8_t remember = 2;
inline constexpr uint8_t label = 3;
}
namespace WEB_LOGIN_END_reply {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t tokenId = 2;
}
namespace WEB_PLAY {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t snapRev = 2;
inline constexpr uint8_t handoff = 3;
inline constexpr uint8_t unasked = 4;
inline constexpr uint8_t after = 5;
inline constexpr uint8_t book = 6;
}
namespace WEB_PLAY_reply {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t mime = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t playId = 4;
inline constexpr uint8_t durationMs = 5;
inline constexpr uint8_t beginMs = 6;
inline constexpr uint8_t endMs = 7;
inline constexpr uint8_t gainTrack = 8;
inline constexpr uint8_t gainAlbum = 9;
inline constexpr uint8_t handoffMs = 10;
inline constexpr uint8_t untagged = 11;
inline constexpr uint8_t channels = 12;
inline constexpr uint8_t refTrack = 13;
inline constexpr uint8_t refAlbum = 14;
inline constexpr uint8_t continues = 15;
}
namespace WEB_PLAYED {
inline constexpr uint8_t playId = 1;
inline constexpr uint8_t positionMs = 2;
inline constexpr uint8_t playing = 3;
inline constexpr uint8_t seek = 4;
inline constexpr uint8_t shuffle = 5;
inline constexpr uint8_t repeat = 6;
inline constexpr uint8_t volumePct = 7;
}
namespace WEB_PLAY_END {
inline constexpr uint8_t playId = 1;
}
namespace CARD_PLAN {
inline constexpr uint8_t dir = 1;
inline constexpr uint8_t bytes = 2;
inline constexpr uint8_t files = 3;
inline constexpr uint8_t dirs = 4;
}
namespace CARD_PLAN_reply {
inline constexpr uint8_t ok = 1;
inline constexpr uint8_t free = 2;
inline constexpr uint8_t shortfall = 3;
inline constexpr uint8_t dataShortfall = 5;
}
namespace LIB_INDEX {
inline constexpr uint8_t view = 1;
inline constexpr uint8_t parent = 2;
inline constexpr uint8_t key = 3;
inline constexpr uint8_t libRev = 4;
inline constexpr uint8_t snapRev = 5;
}
namespace LIB_INDEX_reply {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t libRev = 3;
inline constexpr uint8_t snapRev = 4;
}
namespace WEB_REMOTE {
inline constexpr uint8_t playId = 1;
inline constexpr uint8_t cmd = 2;
inline constexpr uint8_t seekMs = 3;
inline constexpr uint8_t on = 4;
inline constexpr uint8_t repeat = 5;
inline constexpr uint8_t volumeStep = 6;
}
namespace UPD_NOTICE {
inline constexpr uint8_t sig = 1;
inline constexpr uint8_t notes = 2;
inline constexpr uint8_t player = 3;
}
namespace UPD_NOTICE_reply {
inline constexpr uint8_t due = 1;
}
namespace UPD_WANT {
inline constexpr uint8_t version = 1;
inline constexpr uint8_t seq = 2;
inline constexpr uint8_t hash = 3;
}
namespace UPD_WANT_FAIL {
inline constexpr uint8_t version = 1;
inline constexpr uint8_t seq = 2;
inline constexpr uint8_t code = 3;
}
namespace WEB_SCROB_GET_reply {
inline constexpr uint8_t svc = 1;
inline constexpr uint8_t pair = 2;
inline constexpr uint8_t online = 3;
inline constexpr uint8_t sign = 4;
inline constexpr uint8_t tokenGen = 5;
inline constexpr uint8_t leftMs = 6;
}
namespace WEB_SCROB_LASTFM {
inline constexpr uint8_t start = 1;
}
namespace WEB_SCROB_LASTFM_reply {
inline constexpr uint8_t sign = 1;
inline constexpr uint8_t tokenGen = 2;
inline constexpr uint8_t leftMs = 3;
inline constexpr uint8_t link = 4;
}
namespace WEB_SCROB_LB {
inline constexpr uint8_t token = 1;
}
namespace WEB_SCROB_LB_reply {
inline constexpr uint8_t user = 1;
}
namespace WEB_SCROB_OUT {
inline constexpr uint8_t service = 1;
}
namespace WEB_SCROB {
inline constexpr uint8_t svc = 1;
inline constexpr uint8_t pair = 2;
inline constexpr uint8_t online = 3;
inline constexpr uint8_t sign = 4;
inline constexpr uint8_t tokenGen = 5;
inline constexpr uint8_t leftMs = 6;
}
namespace PKG_BEGIN {
inline constexpr uint8_t board = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t sha = 3;
inline constexpr uint8_t sig = 4;
inline constexpr uint8_t go = 5;
}
namespace PKG_BEGIN_reply {
inline constexpr uint8_t offset = 1;
}
namespace PKG_DATA {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t data = 2;
}
namespace PKG_END {
inline constexpr uint8_t sha = 1;
inline constexpr uint8_t go = 2;
}
namespace PKG_ABORT {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t code = 2;
}
namespace LRC_DOC {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t libRev = 2;
inline constexpr uint8_t snapRev = 3;
inline constexpr uint8_t rawBytes = 4;
inline constexpr uint8_t data = 5;
inline constexpr uint8_t crc = 6;
inline constexpr uint8_t src = 7;
}
namespace LRC_DOC_reply {
inline constexpr uint8_t lyrics = 1;
inline constexpr uint8_t lyricsPlain = 2;
inline constexpr uint8_t lyricsSyl = 3;
}
namespace FETCH_SKIP {
inline constexpr uint8_t libRev = 1;
inline constexpr uint8_t snapRev = 2;
inline constexpr uint8_t give = 3;
inline constexpr uint8_t track = 4;
inline constexpr uint8_t name = 5;
inline constexpr uint8_t album = 6;
}
namespace FETCH_SKIP_reply {
inline constexpr uint8_t taken = 1;
inline constexpr uint8_t skip = 2;
inline constexpr uint8_t more = 3;
}
namespace LOGS_GET {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t at = 2;
}
namespace LOGS_GET_reply {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t at = 2;
inline constexpr uint8_t data = 3;
inline constexpr uint8_t last = 4;
}
namespace CARD_GET {
inline constexpr uint8_t path = 1;
}
namespace CARD_GET_reply {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t size = 2;
}
namespace BOOK_BEGIN {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t sha = 3;
}
namespace BOOK_BEGIN_reply {
inline constexpr uint8_t offset = 1;
}
namespace BOOK_DATA {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t data = 2;
}
namespace BOOK_END {
inline constexpr uint8_t sha = 1;
}
namespace BOOK_END_reply {
inline constexpr uint8_t path = 1;
inline constexpr uint8_t internal = 2;
}
namespace BOOK_ABORT {
inline constexpr uint8_t offset = 1;
inline constexpr uint8_t code = 2;
}
namespace BOOK_STATE {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t state = 2;
inline constexpr uint8_t text = 3;
}
namespace PHOTO_GET {
inline constexpr uint8_t artist = 1;
inline constexpr uint8_t have = 2;
}
namespace PHOTO_GET_reply {
inline constexpr uint8_t crc = 1;
inline constexpr uint8_t stream = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t w = 4;
inline constexpr uint8_t h = 5;
inline constexpr uint8_t focusX = 6;
inline constexpr uint8_t focusY = 7;
inline constexpr uint8_t credit = 8;
}
namespace TAG_GET {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t snapRev = 2;
}
namespace TAG_GET_reply {
inline constexpr uint8_t can = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t mtime = 3;
inline constexpr uint8_t title = 4;
inline constexpr uint8_t artist = 5;
inline constexpr uint8_t album = 6;
inline constexpr uint8_t albumArtist = 7;
inline constexpr uint8_t genre = 8;
inline constexpr uint8_t date = 9;
inline constexpr uint8_t trackNo = 10;
inline constexpr uint8_t trackCount = 11;
inline constexpr uint8_t discNo = 12;
inline constexpr uint8_t discCount = 13;
}
namespace TAG_SET {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t snapRev = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t mtime = 4;
inline constexpr uint8_t title = 5;
inline constexpr uint8_t artist = 6;
inline constexpr uint8_t album = 7;
inline constexpr uint8_t albumArtist = 8;
inline constexpr uint8_t genre = 9;
inline constexpr uint8_t date = 10;
inline constexpr uint8_t trackNo = 11;
inline constexpr uint8_t trackCount = 12;
inline constexpr uint8_t discNo = 13;
inline constexpr uint8_t discCount = 14;
inline constexpr uint8_t first = 15;
inline constexpr uint8_t last = 16;
}
namespace TAG_STATE {
inline constexpr uint8_t on = 1;
inline constexpr uint8_t at = 2;
inline constexpr uint8_t of = 3;
inline constexpr uint8_t saved = 4;
inline constexpr uint8_t playing = 5;
inline constexpr uint8_t battery = 6;
inline constexpr uint8_t changed = 7;
inline constexpr uint8_t full = 8;
inline constexpr uint8_t failed = 9;
inline constexpr uint8_t cut = 10;
inline constexpr uint8_t noPlace = 11;
inline constexpr uint8_t done = 12;
inline constexpr uint8_t total = 13;
}
namespace TAG_FIND {
inline constexpr uint8_t album = 1;
inline constexpr uint8_t title = 2;
inline constexpr uint8_t artist = 3;
inline constexpr uint8_t albumTitle = 4;
inline constexpr uint8_t ms = 5;
inline constexpr uint8_t songs = 6;
}
namespace TAG_FIND_reply {
inline constexpr uint8_t row = 1;
}
namespace TAG_SONGS {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t offset = 2;
}
namespace TAG_SONGS_reply {
inline constexpr uint8_t total = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t row = 3;
}
namespace ADDR_LIST {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t rev = 2;
inline constexpr uint8_t shown = 3;
inline constexpr uint8_t playing = 4;
inline constexpr uint8_t line = 5;
inline constexpr uint8_t offset = 6;
inline constexpr uint8_t total = 7;
inline constexpr uint8_t more = 8;
inline constexpr uint8_t row = 9;
}
namespace ADDR_OP {
inline constexpr uint8_t cmd = 1;
inline constexpr uint8_t kind = 2;
inline constexpr uint8_t rev = 3;
inline constexpr uint8_t offset = 4;
inline constexpr uint8_t id = 5;
inline constexpr uint8_t name = 6;
inline constexpr uint8_t address = 7;
}
namespace ADDR_OP_reply {
inline constexpr uint8_t rev = 1;
inline constexpr uint8_t next = 2;
}
namespace SYNC_STATE {
inline constexpr uint8_t version = 1;
inline constexpr uint8_t wallMs = 2;
inline constexpr uint8_t highest = 3;
inline constexpr uint8_t unit = 4;
inline constexpr uint8_t groupCrc = 5;
inline constexpr uint8_t songs = 6;
inline constexpr uint8_t run = 7;
inline constexpr uint8_t kinds = 8;
inline constexpr uint8_t whole = 9;
inline constexpr uint8_t full = 10;
inline constexpr uint8_t waits = 11;
inline constexpr uint8_t sums = 12;
inline constexpr uint8_t takes = 13;
inline constexpr uint8_t can = 14;
}
namespace SYNC_GROUP {
inline constexpr uint8_t record = 1;
}
namespace SYNC_LIST {
inline constexpr uint8_t run = 1;
inline constexpr uint8_t groups = 2;
inline constexpr uint8_t after = 3;
inline constexpr uint8_t names = 4;
}
namespace SYNC_LIST_reply {
inline constexpr uint8_t run = 1;
inline constexpr uint8_t entries = 2;
inline constexpr uint8_t after = 3;
inline constexpr uint8_t absent = 4;
}
namespace SYNC_GET {
inline constexpr uint8_t what = 1;
inline constexpr uint8_t kind = 2;
inline constexpr uint8_t key = 3;
inline constexpr uint8_t stamp = 4;
inline constexpr uint8_t offset = 5;
}
namespace SYNC_GET_reply {
inline constexpr uint8_t no = 1;
inline constexpr uint8_t entry = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t size = 4;
inline constexpr uint8_t data = 5;
inline constexpr uint8_t end = 6;
inline constexpr uint8_t sha = 7;
}
namespace SYNC_DONE {
inline constexpr uint8_t counts = 1;
inline constexpr uint8_t run = 2;
}
namespace SYNC_INFO {
inline constexpr uint8_t watch = 1;
}
namespace SYNC_INFO_reply {
inline constexpr uint8_t grouped = 1;
inline constexpr uint8_t goes = 2;
inline constexpr uint8_t held = 3;
inline constexpr uint8_t now = 4;
inline constexpr uint8_t mode = 5;
inline constexpr uint8_t from = 6;
inline constexpr uint8_t removes = 7;
inline constexpr uint8_t differ = 8;
inline constexpr uint8_t line = 9;
inline constexpr uint8_t kind = 10;
inline constexpr uint8_t no = 11;
inline constexpr uint8_t noRev = 12;
}
namespace SYNC_CFG {
inline constexpr uint8_t mode = 1;
inline constexpr uint8_t removes = 2;
inline constexpr uint8_t add = 3;
inline constexpr uint8_t drop = 4;
inline constexpr uint8_t was = 5;
}
namespace SYNC_VIEW {
inline constexpr uint8_t grouped = 1;
inline constexpr uint8_t goes = 2;
inline constexpr uint8_t held = 3;
inline constexpr uint8_t now = 4;
inline constexpr uint8_t mode = 5;
inline constexpr uint8_t from = 6;
inline constexpr uint8_t removes = 7;
inline constexpr uint8_t differ = 8;
inline constexpr uint8_t line = 9;
inline constexpr uint8_t kind = 10;
inline constexpr uint8_t no = 11;
inline constexpr uint8_t noRev = 12;
}
namespace SYNC_RUN {
inline constexpr uint8_t start = 1;
}
namespace SYNC_RUN_reply {
inline constexpr uint8_t run = 1;
}
namespace error {
inline constexpr uint8_t code = 1;
inline constexpr uint8_t text = 2;
inline constexpr uint8_t refused = 3;
inline constexpr uint8_t detail = 4;
inline constexpr uint8_t copy = 5;
inline constexpr uint8_t heldGo = 6;
}
namespace Row {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t label = 2;
inline constexpr uint8_t pivot = 3;
inline constexpr uint8_t kind = 4;
inline constexpr uint8_t value = 5;
inline constexpr uint8_t min = 6;
inline constexpr uint8_t max = 7;
inline constexpr uint8_t step = 8;
inline constexpr uint8_t word = 9;
inline constexpr uint8_t flag = 10;
inline constexpr uint8_t sub = 11;
inline constexpr uint8_t page = 12;
inline constexpr uint8_t draft = 13;
inline constexpr uint8_t role = 14;
}
namespace EqName {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t preset = 3;
}
namespace Profile {
inline constexpr uint8_t preamp10 = 1;
inline constexpr uint8_t band = 2;
inline constexpr uint8_t autoPreamp = 3;
}
namespace Band {
inline constexpr uint8_t type = 1;
inline constexpr uint8_t grid = 2;
inline constexpr uint8_t milliHz = 3;
inline constexpr uint8_t gain10 = 4;
inline constexpr uint8_t q100 = 5;
}
namespace QueueItem {
inline constexpr uint8_t track = 1;
inline constexpr uint8_t title = 2;
inline constexpr uint8_t artists = 3;
inline constexpr uint8_t mbids = 4;
inline constexpr uint8_t album = 5;
inline constexpr uint8_t durationMs = 6;
inline constexpr uint8_t lyrics = 7;
inline constexpr uint8_t lyricsPlain = 8;
inline constexpr uint8_t phoneFile = 9;
inline constexpr uint8_t service = 10;
inline constexpr uint8_t serviceKey = 11;
inline constexpr uint8_t book = 12;
inline constexpr uint8_t row = 13;
inline constexpr uint8_t origin = 14;
inline constexpr uint8_t lyricsSyl = 15;
inline constexpr uint8_t isrc = 16;
inline constexpr uint8_t lyricsFrom = 17;
inline constexpr uint8_t lyricsWant = 18;
inline constexpr uint8_t albumKey = 19;
inline constexpr uint8_t lyricsCrc = 20;
inline constexpr uint8_t playMs = 21;
inline constexpr uint8_t heart = 22;
inline constexpr uint8_t key = 23;
inline constexpr uint8_t lyricsCrcFull = 24;
}
namespace LibRow {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t count = 2;
inline constexpr uint8_t first = 3;
inline constexpr uint8_t key = 4;
inline constexpr uint8_t mbid = 5;
inline constexpr uint8_t artist = 6;
inline constexpr uint8_t art = 7;
inline constexpr uint8_t noDelete = 9;
inline constexpr uint8_t album = 10;
inline constexpr uint8_t albumKey = 11;
inline constexpr uint8_t albumArtist = 12;
inline constexpr uint8_t writable = 13;
inline constexpr uint8_t codec = 14;
inline constexpr uint8_t durationMs = 15;
inline constexpr uint8_t year = 16;
inline constexpr uint8_t favorite = 17;
inline constexpr uint8_t spotMs = 18;
inline constexpr uint8_t trackNo = 19;
inline constexpr uint8_t genre = 20;
inline constexpr uint8_t added = 21;
inline constexpr uint8_t book = 22;
}
namespace ImgEntry {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t mbid = 2;
inline constexpr uint8_t origin = 3;
inline constexpr uint8_t full = 4;
inline constexpr uint8_t shownS = 5;
inline constexpr uint8_t crc = 6;
inline constexpr uint8_t srcCrc = 7;
inline constexpr uint8_t prov = 8;
inline constexpr uint8_t srcMadeS = 9;
}
namespace LyrLine {
inline constexpr uint8_t ms = 1;
inline constexpr uint8_t text = 2;
inline constexpr uint8_t endMs = 3;
inline constexpr uint8_t words = 4;
inline constexpr uint8_t role = 5;
}
namespace LyrRole {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t text = 2;
inline constexpr uint8_t words = 3;
}
namespace EqSlot {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t label = 2;
}
namespace Graphic {
inline constexpr uint8_t preamp10 = 1;
inline constexpr uint8_t band = 2;
}
namespace GraphicBand {
inline constexpr uint8_t grid = 1;
inline constexpr uint8_t gain10 = 2;
}
namespace PlayEntry {
inline constexpr uint8_t seq = 1;
inline constexpr uint8_t startLocalS = 2;
inline constexpr uint8_t playedMs = 3;
inline constexpr uint8_t durationMs = 4;
inline constexpr uint8_t track = 5;
inline constexpr uint8_t title = 6;
inline constexpr uint8_t artist = 7;
inline constexpr uint8_t artists = 8;
inline constexpr uint8_t mbids = 9;
inline constexpr uint8_t album = 10;
inline constexpr uint8_t albumArtist = 11;
inline constexpr uint8_t trackNo = 12;
inline constexpr uint8_t zoneS = 13;
inline constexpr uint8_t liveSeen = 14;
inline constexpr uint8_t phoneFile = 15;
inline constexpr uint8_t service = 16;
inline constexpr uint8_t serviceKey = 17;
inline constexpr uint8_t exposed = 18;
inline constexpr uint8_t sentTo = 19;
}
namespace PhoneItem {
inline constexpr uint8_t file = 1;
inline constexpr uint8_t rev = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t mime = 4;
inline constexpr uint8_t durationMs = 5;
inline constexpr uint8_t title = 6;
inline constexpr uint8_t artists = 7;
inline constexpr uint8_t album = 8;
inline constexpr uint8_t albumArtist = 9;
inline constexpr uint8_t trackNo = 10;
inline constexpr uint8_t discNo = 11;
inline constexpr uint8_t art = 12;
inline constexpr uint8_t rate = 19;
inline constexpr uint8_t bits = 20;
}
namespace SvcKey {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t value = 2;
}
namespace SvcInfo {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t secret = 3;
inline constexpr uint8_t pkce = 4;
inline constexpr uint8_t signedIn = 5;
inline constexpr uint8_t account = 6;
inline constexpr uint8_t downloads = 7;
}
namespace ScrobAuth {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t user = 2;
inline constexpr uint8_t secret = 3;
inline constexpr uint8_t apiKey = 4;
inline constexpr uint8_t apiSecret = 5;
}
namespace ScrobDone {
inline constexpr uint8_t seq = 1;
inline constexpr uint8_t startS = 2;
inline constexpr uint8_t artist = 3;
inline constexpr uint8_t title = 4;
inline constexpr uint8_t sentTo = 5;
}
namespace QpItem {
inline constexpr uint8_t section = 1;
inline constexpr uint8_t kind = 2;
inline constexpr uint8_t name = 3;
inline constexpr uint8_t key = 4;
inline constexpr uint8_t first = 5;
inline constexpr uint8_t count = 6;
inline constexpr uint8_t artist = 7;
inline constexpr uint8_t service = 8;
inline constexpr uint8_t serviceKey = 9;
}
namespace LibSection {
inline constexpr uint8_t letter = 1;
inline constexpr uint8_t rows = 2;
}
namespace StoragePart {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t mib = 2;
inline constexpr uint8_t files = 3;
}
namespace CardRow {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t dir = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t mtime = 4;
inline constexpr uint8_t track = 5;
inline constexpr uint8_t locked = 6;
}
namespace TrashRow {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t path = 2;
inline constexpr uint8_t dir = 3;
inline constexpr uint8_t size = 4;
inline constexpr uint8_t files = 5;
}
namespace AboutLine {
inline constexpr uint8_t title = 1;
inline constexpr uint8_t value = 2;
inline constexpr uint8_t mixed = 3;
}
namespace PkgWent {
inline constexpr uint8_t version = 1;
inline constexpr uint8_t seq = 2;
inline constexpr uint8_t why = 3;
}
namespace Prov {
inline constexpr uint8_t by = 1;
inline constexpr uint8_t id = 2;
inline constexpr uint8_t at = 3;
inline constexpr uint8_t unit = 4;
inline constexpr uint8_t clock = 5;
inline constexpr uint8_t source = 6;
inline constexpr uint8_t credit = 7;
inline constexpr uint8_t sha256 = 8;
}
namespace SkipRec {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t track = 2;
inline constexpr uint8_t name = 3;
inline constexpr uint8_t album = 4;
inline constexpr uint8_t src = 5;
inline constexpr uint8_t req = 6;
inline constexpr uint8_t ageS = 7;
}
namespace ScrobSvcRow {
inline constexpr uint8_t service = 1;
inline constexpr uint8_t row = 2;
inline constexpr uint8_t user = 3;
}
namespace TagHit {
inline constexpr uint8_t title = 1;
inline constexpr uint8_t artist = 2;
inline constexpr uint8_t album = 3;
inline constexpr uint8_t albumArtist = 4;
inline constexpr uint8_t date = 5;
inline constexpr uint8_t track = 6;
inline constexpr uint8_t tracks = 7;
inline constexpr uint8_t disc = 8;
inline constexpr uint8_t discs = 9;
inline constexpr uint8_t key = 10;
inline constexpr uint8_t ms = 11;
inline constexpr uint8_t songs = 12;
}
namespace TagSong {
inline constexpr uint8_t disc = 1;
inline constexpr uint8_t track = 2;
inline constexpr uint8_t title = 3;
inline constexpr uint8_t artist = 4;
inline constexpr uint8_t ms = 5;
}
namespace SyncLine {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t text = 2;
}
namespace SyncKind {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t title = 2;
inline constexpr uint8_t on = 3;
}
namespace SyncRun {
inline constexpr uint8_t state = 1;
inline constexpr uint8_t leftS = 2;
inline constexpr uint8_t paused = 3;
}
namespace AddrRow {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t address = 3;
inline constexpr uint8_t readOnly = 4;
}
}

}
