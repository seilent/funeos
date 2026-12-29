#pragma once
#include <cstdint>

#include "../link/proto.h"

namespace fd::svcproto {

using proto::Code;
using proto::Const;
using proto::EnumValue;
using proto::Kind;
using proto::Msg;
using proto::Tag;

inline constexpr Const kConsts[] = {
    {"uuid", "acea834d-5b8f-48c8-bacf-193072b2d711"},
    {"magic", "0x56534446"},
    {"major", "1"},
    {"minor", "18"},
    {"headerBytes", "6"},
    {"tlvHeaderBytes", "3"},
    {"maxPayload", "61434"},
    {"controlMax", "16384"},
    {"dataMax", "61440"},
    {"dataBytes", "61406"},
    {"dataMarkBytes", "18"},
    {"flagReply", "0x01"},
    {"flagError", "0x02"},
    {"flagWant", "0x04"},
    {"flagReserved", "0xf8"},
    {"helloTimeoutMs", "5000"},
    {"requestTimeoutMs", "10000"},
    {"pageTimeoutMs", "90000"},
    {"pingMs", "5000"},
    {"pongTimeoutMs", "15000"},
    {"quitMs", "2000"},
    {"queueBytes", "65536"},
    {"readPackets", "8"},
    {"readBytes", "65536"},
    {"noticeGapMs", "5000"},
    {"netHoldPerSec", "4"},
    {"statusPerSec", "1"},
    {"refreshPerSec", "1"},
    {"loginStatePerSec", "1"},
    {"capStrikes", "3"},
    {"capWindowMs", "10000"},
    {"faultStop", "2"},
    {"pageMax", "200"},
    {"artChunk", "57344"},
    {"artMaxBytes", "3937428"},
    {"lyricsMaxBytes", "15360"},
    {"storeChunk", "15360"},
    {"storeFiles", "32"},
    {"secretMaxBytes", "4096"},
    {"manifestMax", "16384"},
    {"unknownMax", "8"},
    {"maxTrackS", "86400"},
    {"maxTrackGain", "5100"},
    {"memKbMax", "8192"},
    {"storeKbMax", "1024"},
    {"maxFileMbMax", "4095"},
    {"cardFloorMbMin", "512"},
    {"connsMax", "4"},
    {"changedMax", "4"},
    {"changedWindowMs", "60000"},
    {"rowLocal", "0x1"},
    {"rowDownloaded", "0x2"},
    {"rowDownloading", "0x4"},
    {"rowDownloadFailed", "0x8"},
    {"rowDownloadBelow", "0x10"},
    {"framePerSec", "60"},
};
inline constexpr int kConstCount = 56;

inline constexpr Code kErrs[] = {
    {"unknown", 1},
    {"badValue", 2},
    {"busy", 3},
    {"refused", 4},
    {"tooBig", 5},
    {"notFound", 6},
    {"exists", 7},
    {"noSpace", 8},
    {"noCard", 9},
    {"held", 10},
    {"cancelled", 11},
    {"noNetwork", 12},
    {"signedOut", 13},
    {"full", 14},
};
inline constexpr int kErrCount = 14;

inline constexpr Code kFeatures[] = {
    {"resume", 0},
    {"bulk", 1},
    {"changed", 2},
    {"storeClear", 3},
    {"heldKeys", 4},
    {"loginRedirect", 5},
    {"role", 6},
    {"marks", 7},
    {"favoriteKeys", 8},
    {"updateWait", 9},
};
inline constexpr int kFeatureCount = 10;

inline constexpr EnumValue kEnums[] = {
    {"BOARD", 0, "ap80"},
    {"BOARD", 1, "v1"},
    {"BOARD", 2, "r1"},
    {"BOARD", 3, "a105"},
    {"BOARD", 4, "a30"},
    {"CAP", 0, "loginDeviceCode"},
    {"CAP", 1, "loginPkce"},
    {"CAP", 2, "secrets"},
    {"CAP", 3, "catalog"},
    {"CAP", 4, "search"},
    {"CAP", 5, "stream"},
    {"CAP", 6, "streamTimed"},
    {"CAP", 7, "download"},
    {"CAP", 8, "lyrics"},
    {"CAP", 9, "art"},
    {"CAP", 10, "favorites"},
    {"CAP", 11, "playEvents"},
    {"CAP", 12, "canvas"},
    {"QUIT_REASON", 0, "idle"},
    {"QUIT_REASON", 1, "hold"},
    {"QUIT_REASON", 2, "memory"},
    {"QUIT_REASON", 3, "update"},
    {"QUIT_REASON", 4, "user"},
    {"QUIT_REASON", 5, "shutdown"},
    {"QUIT_REASON", 6, "fault"},
    {"QUIT_REASON", 7, "lowMemory"},
    {"CLOCK_SOURCE", 0, "floor"},
    {"CLOCK_SOURCE", 1, "bootstrap"},
    {"CLOCK_SOURCE", 2, "wall"},
    {"CLOCK_SOURCE", 3, "sntp"},
    {"CLOCK_SOURCE", 4, "anchor"},
    {"HOLD_REASON", 0, "stream"},
    {"HOLD_REASON", 1, "download"},
    {"HOLD_REASON", 2, "api"},
    {"HOLD_REASON", 3, "login"},
    {"HOLD_REASON", 4, "art"},
    {"HOLD_REASON", 5, "report"},
    {"HOLD_REASON", 6, "dlmove"},
    {"LOGIN_KIND", 0, "deviceCode"},
    {"LOGIN_KIND", 1, "pkce"},
    {"LOGIN_STATUS", 0, "pending"},
    {"LOGIN_STATUS", 1, "done"},
    {"LOGIN_STATUS", 2, "failed"},
    {"LOGIN_STATUS", 3, "signedOut"},
    {"LOGIN_STATUS", 4, "cancelled"},
    {"ROW_KIND", 0, "node"},
    {"ROW_KIND", 1, "track"},
    {"ROW_KIND", 2, "album"},
    {"ROW_KIND", 3, "artist"},
    {"ROW_KIND", 4, "playlist"},
    {"ROW_KIND", 5, "mix"},
    {"ROW_KIND", 6, "header"},
    {"ROW_KIND", 7, "info"},
    {"VERB", 0, "play"},
    {"VERB", 1, "queue"},
    {"VERB", 2, "favorite"},
    {"VERB", 3, "unfavorite"},
    {"VERB", 4, "download"},
    {"VERB", 5, "remove"},
    {"END_STATUS", 0, "ok"},
    {"END_STATUS", 1, "failed"},
    {"END_STATUS", 2, "changed"},
    {"STREAM_ROLE", 0, "next"},
    {"STREAM_ROLE", 1, "heard"},
    {"FORMAT", 0, "flac"},
    {"FORMAT", 1, "mp4"},
    {"FORMAT", 2, "wav"},
    {"FORMAT", 3, "aiff"},
    {"FORMAT", 4, "caf"},
    {"FORMAT", 5, "mp3"},
    {"FORMAT", 6, "vorbis"},
    {"FORMAT", 7, "opus"},
    {"FORMAT", 8, "adts"},
    {"FILE_MODE", 0, "read"},
    {"FILE_MODE", 1, "create"},
    {"FILE_MODE", 2, "rdwr"},
    {"FILE_MODE", 3, "truncPart"},
    {"PLAY_ACTION", 0, "stop"},
    {"PLAY_ACTION", 1, "start"},
    {"PLAY_RESULT", 0, "done"},
    {"PLAY_RESULT", 1, "kept"},
    {"PLAY_RESULT", 2, "refused"},
    {"PLAY_RESULT", 3, "parked"},
    {"PLAY_RESULT", 4, "offline"},
    {"KIND", 0, "pages"},
    {"KIND", 1, "canvas"},
    {"KEY", 0, "knobSelect"},
    {"KEY", 1, "knobTurn"},
    {"PIXEL", 0, "rgb565"},
    {"PIXEL", 1, "xrgb8888"},
    {"INPUT_KIND", 0, "down"},
    {"INPUT_KIND", 1, "move"},
    {"INPUT_KIND", 2, "up"},
    {"INPUT_KIND", 3, "keyDown"},
    {"INPUT_KIND", 4, "keyUp"},
    {"INPUT_KIND", 5, "turn"},
};
inline constexpr int kEnumCount = 96;

inline constexpr Msg kMsgs[] = {
    {"HELLO", 0x01, "helper", "req"},
    {"PING", 0x02, "both", "req"},
    {"QUIT", 0x03, "funeos", "push"},
    {"SET_LINK", 0x10, "funeos", "push"},
    {"SET_CLOCK", 0x11, "funeos", "push"},
    {"SET_CARD", 0x12, "funeos", "push"},
    {"SET_PREFS", 0x13, "funeos", "push"},
    {"SET_BULK", 0x14, "funeos", "push"},
    {"SET_SECRET", 0x15, "funeos", "req"},
    {"SET_UPDATE", 0x16, "funeos", "push"},
    {"NET_HOLD", 0x18, "helper", "push"},
    {"LOGIN_START", 0x20, "funeos", "push"},
    {"LOGIN_CANCEL", 0x21, "funeos", "push"},
    {"LOGOUT", 0x22, "funeos", "push"},
    {"LOGIN_STATE", 0x23, "helper", "push"},
    {"LOGIN_REDIRECT", 0x24, "funeos", "push"},
    {"PAGE_GET", 0x28, "funeos", "req"},
    {"PAGE", 0x29, "helper", "push"},
    {"SEARCH", 0x2a, "funeos", "req"},
    {"ACTION", 0x2b, "funeos", "req"},
    {"FAVORITE_GET", 0x2c, "funeos", "req"},
    {"TRACK_INFO", 0x30, "funeos", "req"},
    {"TRACKS", 0x31, "helper", "push"},
    {"OPEN", 0x38, "funeos", "push"},
    {"OPENED", 0x39, "helper", "push"},
    {"DATA", 0x3a, "helper", "push"},
    {"CREDIT", 0x3b, "funeos", "push"},
    {"SEEK", 0x3c, "funeos", "push"},
    {"SEEKED", 0x3d, "helper", "push"},
    {"END", 0x3e, "helper", "push"},
    {"CLOSE", 0x3f, "funeos", "push"},
    {"LYRICS_GET", 0x40, "funeos", "req"},
    {"LYRICS", 0x41, "helper", "push"},
    {"ART_GET", 0x48, "funeos", "req"},
    {"ART_DATA", 0x49, "helper", "push"},
    {"PLAY_EVENT", 0x50, "funeos", "push"},
    {"EVENT_ACK", 0x51, "helper", "push"},
    {"FILE_OPEN", 0x58, "helper", "req"},
    {"FILE_RENAME", 0x59, "helper", "req"},
    {"FILE_UNLINK", 0x5a, "helper", "req"},
    {"FILE_MKDIR", 0x5b, "helper", "req"},
    {"FILE_SYNC", 0x5c, "helper", "req"},
    {"FILE_LIST", 0x5d, "helper", "req"},
    {"FILE_STAT", 0x5e, "helper", "req"},
    {"STORE_PUT", 0x60, "helper", "req"},
    {"STORE_GET", 0x61, "helper", "req"},
    {"STORE_DEL", 0x62, "helper", "req"},
    {"STORE_CLEAR", 0x63, "helper", "req"},
    {"NOTICE", 0x68, "helper", "push"},
    {"STATUS", 0x69, "helper", "push"},
    {"REFRESH", 0x6a, "helper", "push"},
    {"ROLE", 0x70, "funeos", "push"},
    {"BUFFER", 0x78, "funeos", "push"},
    {"FRAME", 0x79, "helper", "push"},
    {"DONE", 0x7a, "funeos", "push"},
    {"INPUT", 0x7b, "funeos", "push"},
    {"CANCEL", 0x7c, "funeos", "push"},
    {"PAUSE", 0x7d, "funeos", "push"},
    {"RESUME", 0x7e, "funeos", "push"},
};
inline constexpr int kMsgCount = 59;

inline constexpr Tag kTags[] = {
    {"HELLO", 1, "magic", "u32", Kind::U32, false},
    {"HELLO", 2, "major", "u8", Kind::U8, false},
    {"HELLO", 3, "minor", "u8", Kind::U8, false},
    {"HELLO", 4, "features", "u64", Kind::U64, false},
    {"HELLO", 5, "id", "str", Kind::Str, false, 12u, 0},
    {"HELLO", 6, "version", "u32", Kind::U32, false},
    {"HELLO.reply", 1, "magic", "u32", Kind::U32, false},
    {"HELLO.reply", 2, "major", "u8", Kind::U8, false},
    {"HELLO.reply", 3, "minor", "u8", Kind::U8, false},
    {"HELLO.reply", 4, "features", "u64", Kind::U64, false},
    {"HELLO.reply", 5, "image", "str", Kind::Str, false, 64u, 0},
    {"HELLO.reply", 6, "imageSeq", "u32", Kind::U32, false},
    {"HELLO.reply", 7, "board", "BOARD", Kind::Enum, false},
    {"HELLO.reply", 8, "format", "FORMAT", Kind::Enum, true, 0, 16},
    {"HELLO.reply", 9, "lastFault", "bool", Kind::Bool, false},
    {"QUIT", 1, "reason", "QUIT_REASON", Kind::Enum, false},
    {"SET_LINK", 1, "up", "bool", Kind::Bool, false},
    {"SET_LINK", 2, "generation", "u32", Kind::U32, false},
    {"SET_CLOCK", 1, "unixMs", "i64", Kind::I64, false},
    {"SET_CLOCK", 2, "source", "CLOCK_SOURCE", Kind::Enum, false},
    {"SET_CLOCK", 3, "anchorUnixS", "i64", Kind::I64, false},
    {"SET_CARD", 1, "key", "u64", Kind::U64, false},
    {"SET_CARD", 2, "mounted", "bool", Kind::Bool, false},
    {"SET_CARD", 3, "hold", "bool", Kind::Bool, false},
    {"SET_PREFS", 1, "pref", "Pref", Kind::Rec, true, 0, 8},
    {"SET_PREFS", 2, "debug", "bool", Kind::Bool, false},
    {"Pref", 1, "key", "str", Kind::Str, false, 16u, 0},
    {"Pref", 2, "value", "str", Kind::Str, false, 16u, 0},
    {"SET_BULK", 1, "paused", "bool", Kind::Bool, false},
    {"SET_SECRET", 1, "name", "str", Kind::Str, false, 32u, 0},
    {"SET_SECRET", 2, "value", "bytes", Kind::Bytes, false, 4096u, 0},
    {"SET_UPDATE", 1, "due", "bool", Kind::Bool, false},
    {"NET_HOLD", 1, "hold", "bool", Kind::Bool, false},
    {"NET_HOLD", 2, "reason", "HOLD_REASON", Kind::Enum, false},
    {"NET_HOLD", 3, "reasons", "u32", Kind::U32, false},
    {"NET_HOLD", 4, "dateUnixS", "i64", Kind::I64, false},
    {"LOGIN_START", 1, "kind", "LOGIN_KIND", Kind::Enum, false},
    {"LOGIN_STATE", 1, "status", "LOGIN_STATUS", Kind::Enum, false},
    {"LOGIN_STATE", 2, "kind", "LOGIN_KIND", Kind::Enum, false},
    {"LOGIN_STATE", 3, "uri", "str", Kind::Str, false, 152u, 0},
    {"LOGIN_STATE", 4, "userCode", "str", Kind::Str, false, 16u, 0},
    {"LOGIN_STATE", 5, "expiresS", "u32", Kind::U32, false, 3600u, 0},
    {"LOGIN_STATE", 6, "authorizeUrl", "str", Kind::Str, false, 2048u, 0},
    {"LOGIN_STATE", 7, "reason", "str", Kind::Str, false, 32u, 0},
    {"LOGIN_REDIRECT", 1, "url", "str", Kind::Str, false, 2048u, 0},
    {"PAGE_GET", 1, "node", "str", Kind::Str, false, 128u, 0},
    {"PAGE_GET", 2, "offset", "u32", Kind::U32, false},
    {"PAGE_GET", 3, "count", "u16", Kind::U16, false, 200u, 0},
    {"PAGE", 1, "node", "str", Kind::Str, false, 128u, 0},
    {"PAGE", 2, "offset", "u32", Kind::U32, false},
    {"PAGE", 3, "total", "u32", Kind::U32, false},
    {"PAGE", 4, "row", "Row", Kind::Rec, true, 0, 200},
    {"Row", 1, "kind", "ROW_KIND", Kind::Enum, false},
    {"Row", 2, "key", "u64", Kind::U64, false},
    {"Row", 3, "title", "str", Kind::Str, false, 128u, 0},
    {"Row", 4, "subtitle", "str", Kind::Str, false, 128u, 0},
    {"Row", 5, "art", "str", Kind::Str, false, 64u, 0},
    {"Row", 6, "flags", "u32", Kind::U32, false},
    {"Row", 7, "node", "str", Kind::Str, false, 128u, 0},
    {"Row", 8, "artistArt", "str", Kind::Str, false, 64u, 0},
    {"Row", 9, "artist", "str", Kind::Str, false, 128u, 0},
    {"Row", 10, "number", "u16", Kind::U16, false},
    {"Row", 11, "lengthMs", "u32", Kind::U32, false},
    {"SEARCH", 1, "query", "str", Kind::Str, false, 256u, 0},
    {"SEARCH", 2, "offset", "u32", Kind::U32, false},
    {"SEARCH", 3, "count", "u16", Kind::U16, false, 200u, 0},
    {"ACTION", 1, "node", "str", Kind::Str, false, 128u, 0},
    {"ACTION", 2, "key", "u64", Kind::U64, false},
    {"ACTION", 3, "verb", "VERB", Kind::Enum, false},
    {"ACTION.reply", 1, "changed", "str", Kind::Str, true, 128u, 8},
    {"FAVORITE_GET", 1, "key", "u64", Kind::U64, true, 0, 200},
    {"FAVORITE_GET.reply", 1, "on", "u64", Kind::U64, true, 0, 200},
    {"FAVORITE_GET.reply", 2, "off", "u64", Kind::U64, true, 0, 200},
    {"TRACK_INFO", 1, "key", "u64", Kind::U64, true, 0, 200},
    {"TRACKS", 1, "track", "TrackView", Kind::Rec, true, 0, 200},
    {"TrackView", 1, "key", "u64", Kind::U64, false},
    {"TrackView", 2, "title", "str", Kind::Str, false, 128u, 0},
    {"TrackView", 3, "artist", "str", Kind::Str, false, 128u, 0},
    {"TrackView", 4, "album", "str", Kind::Str, false, 128u, 0},
    {"TrackView", 5, "albumArtist", "str", Kind::Str, false, 128u, 0},
    {"TrackView", 6, "lengthMs", "u32", Kind::U32, false},
    {"TrackView", 7, "trackNo", "u16", Kind::U16, false},
    {"TrackView", 8, "discNo", "u16", Kind::U16, false},
    {"TrackView", 9, "art", "str", Kind::Str, false, 64u, 0},
    {"TrackView", 10, "rate", "u32", Kind::U32, false},
    {"TrackView", 11, "bits", "u8", Kind::U8, false, 32u, 0},
    {"TrackView", 12, "format", "FORMAT", Kind::Enum, false},
    {"TrackView", 14, "trackGain", "i32", Kind::I32, false},
    {"TrackView", 15, "trackPeak", "u32", Kind::U32, false},
    {"TrackView", 16, "artistArt", "str", Kind::Str, false, 64u, 0},
    {"TrackView", 17, "albumGain", "i32", Kind::I32, false},
    {"TrackView", 18, "albumPeak", "u32", Kind::U32, false},
    {"OPEN", 1, "stream", "u32", Kind::U32, false},
    {"OPEN", 2, "path", "str", Kind::Str, false, 128u, 0},
    {"OPEN", 3, "atMs", "u32", Kind::U32, false},
    {"OPEN", 4, "resume", "u64", Kind::U64, false},
    {"OPEN", 5, "identity", "bytes", Kind::Bytes, false, 32u, 0},
    {"OPEN", 6, "role", "STREAM_ROLE", Kind::Enum, false},
    {"OPEN", 7, "resumeSegment", "u32", Kind::U32, false},
    {"OPEN", 8, "resumeSegmentAt", "u64", Kind::U64, false},
    {"OPEN", 9, "report", "bytes", Kind::Bytes, false, 64u, 0},
    {"OPENED", 1, "stream", "u32", Kind::U32, false},
    {"OPENED", 2, "gen", "u32", Kind::U32, false},
    {"OPENED", 3, "size", "u64", Kind::U64, false},
    {"OPENED", 4, "timed", "bool", Kind::Bool, false},
    {"OPENED", 5, "lengthSamples", "u64", Kind::U64, false},
    {"OPENED", 6, "rate", "u32", Kind::U32, false},
    {"OPENED", 7, "format", "FORMAT", Kind::Enum, false},
    {"OPENED", 8, "identity", "bytes", Kind::Bytes, false, 32u, 0},
    {"OPENED", 9, "delay", "u32", Kind::U32, false},
    {"OPENED", 10, "report", "bytes", Kind::Bytes, false, 64u, 0},
    {"DATA", 1, "stream", "u32", Kind::U32, false},
    {"DATA", 2, "gen", "u32", Kind::U32, false},
    {"DATA", 3, "offset", "u64", Kind::U64, false},
    {"DATA", 4, "bytes", "bytes", Kind::Bytes, false, 61406u, 0},
    {"DATA", 5, "segment", "u32", Kind::U32, false},
    {"DATA", 6, "segmentAt", "u64", Kind::U64, false},
    {"CREDIT", 1, "stream", "u32", Kind::U32, false},
    {"CREDIT", 2, "gen", "u32", Kind::U32, false},
    {"CREDIT", 3, "limit", "u64", Kind::U64, false},
    {"SEEK", 1, "stream", "u32", Kind::U32, false},
    {"SEEK", 2, "ms", "u32", Kind::U32, false},
    {"SEEK", 3, "gen", "u32", Kind::U32, false},
    {"SEEKED", 1, "stream", "u32", Kind::U32, false},
    {"SEEKED", 2, "gen", "u32", Kind::U32, false},
    {"SEEKED", 3, "startSample", "u64", Kind::U64, false},
    {"END", 1, "stream", "u32", Kind::U32, false},
    {"END", 2, "gen", "u32", Kind::U32, false},
    {"END", 3, "status", "END_STATUS", Kind::Enum, false},
    {"END", 4, "reason", "str", Kind::Str, false, 32u, 0},
    {"CLOSE", 1, "stream", "u32", Kind::U32, false},
    {"ROLE", 1, "stream", "u32", Kind::U32, false},
    {"ROLE", 2, "role", "STREAM_ROLE", Kind::Enum, false},
    {"LYRICS_GET", 1, "key", "u64", Kind::U64, false},
    {"LYRICS", 1, "key", "u64", Kind::U64, false},
    {"LYRICS", 4, "text", "bytes", Kind::Bytes, false, 15360u, 0},
    {"LYRICS", 5, "none", "bool", Kind::Bool, false},
    {"ART_GET", 1, "art", "str", Kind::Str, false, 64u, 0},
    {"ART_GET", 2, "px", "u16", Kind::U16, false, 1024u, 0},
    {"ART_GET", 3, "offset", "u32", Kind::U32, false, 3937428u, 0},
    {"ART_GET", 4, "gen", "u32", Kind::U32, false},
    {"ART_DATA", 1, "art", "str", Kind::Str, false, 64u, 0},
    {"ART_DATA", 2, "total", "u32", Kind::U32, false, 3937428u, 0},
    {"ART_DATA", 3, "offset", "u32", Kind::U32, false, 3937428u, 0},
    {"ART_DATA", 4, "data", "bytes", Kind::Bytes, false, 57344u, 0},
    {"ART_DATA", 5, "last", "bool", Kind::Bool, false},
    {"ART_DATA", 6, "gen", "u32", Kind::U32, false},
    {"PLAY_EVENT", 1, "key", "u64", Kind::U64, false},
    {"PLAY_EVENT", 7, "startUnixMs", "i64", Kind::I64, false},
    {"PLAY_EVENT", 8, "startMs", "u32", Kind::U32, false},
    {"PLAY_EVENT", 9, "endUnixMs", "i64", Kind::I64, false},
    {"PLAY_EVENT", 10, "endMs", "u32", Kind::U32, false},
    {"PLAY_EVENT", 11, "action", "PlayAction", Kind::Rec, true, 0, 64},
    {"PLAY_EVENT", 12, "context", "str", Kind::Str, false, 128u, 0},
    {"PLAY_EVENT", 13, "report", "bytes", Kind::Bytes, false, 64u, 0},
    {"PLAY_EVENT", 14, "play", "bytes", Kind::Bytes, false, 16u, 0},
    {"PlayAction", 1, "unixMs", "i64", Kind::I64, false},
    {"PlayAction", 2, "ms", "u32", Kind::U32, false},
    {"PlayAction", 3, "kind", "PLAY_ACTION", Kind::Enum, false},
    {"EVENT_ACK", 2, "answer", "PlayAnswer", Kind::Rec, true, 0, 16},
    {"EVENT_ACK", 3, "retryMs", "u32", Kind::U32, false},
    {"PlayAnswer", 1, "play", "bytes", Kind::Bytes, false, 16u, 0},
    {"PlayAnswer", 2, "result", "PLAY_RESULT", Kind::Enum, false},
    {"FILE_OPEN", 1, "path", "str", Kind::Str, false, 128u, 0},
    {"FILE_OPEN", 2, "mode", "FILE_MODE", Kind::Enum, false},
    {"FILE_OPEN", 3, "reserve", "u64", Kind::U64, false},
    {"FILE_OPEN.reply", 1, "size", "u64", Kind::U64, false},
    {"FILE_RENAME", 1, "from", "str", Kind::Str, false, 128u, 0},
    {"FILE_RENAME", 2, "to", "str", Kind::Str, false, 128u, 0},
    {"FILE_UNLINK", 1, "path", "str", Kind::Str, false, 128u, 0},
    {"FILE_UNLINK", 2, "tree", "bool", Kind::Bool, false},
    {"FILE_UNLINK.reply", 1, "more", "bool", Kind::Bool, false},
    {"FILE_MKDIR", 1, "path", "str", Kind::Str, false, 128u, 0},
    {"FILE_SYNC", 1, "path", "str", Kind::Str, false, 128u, 0},
    {"FILE_LIST", 1, "path", "str", Kind::Str, false, 128u, 0},
    {"FILE_LIST", 2, "offset", "u32", Kind::U32, false},
    {"FILE_LIST.reply", 1, "entry", "Entry", Kind::Rec, true, 0, 200},
    {"FILE_LIST.reply", 2, "more", "bool", Kind::Bool, false},
    {"Entry", 1, "name", "str", Kind::Str, false, 64u, 0},
    {"Entry", 2, "size", "u64", Kind::U64, false},
    {"Entry", 3, "dir", "bool", Kind::Bool, false},
    {"FILE_STAT", 1, "path", "str", Kind::Str, false, 128u, 0},
    {"FILE_STAT.reply", 1, "size", "u64", Kind::U64, false},
    {"FILE_STAT.reply", 2, "dir", "bool", Kind::Bool, false},
    {"FILE_STAT.reply", 3, "mtimeS", "i64", Kind::I64, false},
    {"STORE_PUT", 1, "name", "str", Kind::Str, false, 32u, 0},
    {"STORE_PUT", 2, "offset", "u32", Kind::U32, false},
    {"STORE_PUT", 3, "data", "bytes", Kind::Bytes, false, 15360u, 0},
    {"STORE_PUT", 4, "last", "bool", Kind::Bool, false},
    {"STORE_GET", 1, "name", "str", Kind::Str, false, 32u, 0},
    {"STORE_GET", 2, "offset", "u32", Kind::U32, false},
    {"STORE_GET.reply", 1, "data", "bytes", Kind::Bytes, false, 15360u, 0},
    {"STORE_GET.reply", 2, "total", "u32", Kind::U32, false},
    {"STORE_GET.reply", 3, "last", "bool", Kind::Bool, false},
    {"STORE_DEL", 1, "name", "str", Kind::Str, false, 32u, 0},
    {"NOTICE", 1, "title", "str", Kind::Str, false, 32u, 0},
    {"NOTICE", 2, "text", "str", Kind::Str, false, 64u, 0},
    {"STATUS", 1, "signedIn", "bool", Kind::Bool, false},
    {"STATUS", 2, "account", "str", Kind::Str, false, 64u, 0},
    {"STATUS", 3, "locked", "bool", Kind::Bool, false},
    {"STATUS", 4, "downloads", "u32", Kind::U32, false},
    {"STATUS", 5, "queued", "u32", Kind::U32, false},
    {"STATUS", 6, "secret", "str", Kind::Str, true, 32u, 8},
    {"STATUS", 7, "dlKey", "bytes", Kind::Bytes, false, 8u, 0},
    {"STATUS", 8, "removing", "bool", Kind::Bool, false},
    {"STATUS", 9, "job", "bool", Kind::Bool, false},
    {"REFRESH", 1, "node", "str", Kind::Str, true, 128u, 8},
    {"BUFFER", 1, "index", "u8", Kind::U8, false, 1u, 0},
    {"BUFFER", 2, "width", "u16", Kind::U16, false},
    {"BUFFER", 3, "height", "u16", Kind::U16, false},
    {"BUFFER", 4, "stride", "u32", Kind::U32, false},
    {"BUFFER", 5, "format", "PIXEL", Kind::Enum, false},
    {"FRAME", 1, "index", "u8", Kind::U8, false, 1u, 0},
    {"FRAME", 2, "x0", "u16", Kind::U16, false},
    {"FRAME", 3, "y0", "u16", Kind::U16, false},
    {"FRAME", 4, "x1", "u16", Kind::U16, false},
    {"FRAME", 5, "y1", "u16", Kind::U16, false},
    {"DONE", 1, "index", "u8", Kind::U8, false, 1u, 0},
    {"INPUT", 1, "kind", "INPUT_KIND", Kind::Enum, false},
    {"INPUT", 2, "x", "u16", Kind::U16, false},
    {"INPUT", 3, "y", "u16", Kind::U16, false},
    {"INPUT", 4, "pointer", "u8", Kind::U8, false},
    {"INPUT", 5, "ms", "u32", Kind::U32, false},
    {"INPUT", 6, "key", "KEY", Kind::Enum, false},
    {"INPUT", 7, "steps", "i32", Kind::I32, false},
    {"Manifest", 1, "id", "str", Kind::Str, false, 12u, 0},
    {"Manifest", 2, "name", "str", Kind::Str, false, 24u, 0},
    {"Manifest", 3, "version", "u32", Kind::U32, false},
    {"Manifest", 4, "versionText", "str", Kind::Str, false, 24u, 0},
    {"Manifest", 5, "major", "u8", Kind::U8, false},
    {"Manifest", 6, "minor", "u8", Kind::U8, false},
    {"Manifest", 7, "minImage", "u32", Kind::U32, false},
    {"Manifest", 8, "maxImage", "u32", Kind::U32, false},
    {"Manifest", 9, "board", "BOARD", Kind::Enum, true, 0, 4},
    {"Manifest", 10, "mbedtls", "str", Kind::Str, false, 16u, 0},
    {"Manifest", 11, "needsCard", "bool", Kind::Bool, false},
    {"Manifest", 12, "caps", "u32", Kind::U32, false},
    {"Manifest", 13, "loginHost", "str", Kind::Str, true, 64u, 4},
    {"Manifest", 14, "redirectPrefix", "str", Kind::Str, false, 128u, 0},
    {"Manifest", 15, "pivot", "Pivot", Kind::Rec, true, 0, 8},
    {"Manifest", 16, "setting", "Setting", Kind::Rec, true, 0, 8},
    {"Manifest", 17, "secret", "str", Kind::Str, true, 32u, 8},
    {"Manifest", 18, "memKb", "u32", Kind::U32, false},
    {"Manifest", 19, "storeKb", "u32", Kind::U32, false},
    {"Manifest", 20, "maxFileMb", "u32", Kind::U32, false},
    {"Manifest", 21, "cardFloorMb", "u32", Kind::U32, false},
    {"Manifest", 22, "conns", "u8", Kind::U8, false},
    {"Manifest", 23, "storeFormat", "u32", Kind::U32, false},
    {"Manifest", 24, "dev", "bool", Kind::Bool, false},
    {"Manifest", 25, "kind", "KIND", Kind::Enum, false},
    {"Manifest", 26, "icon", "Icon", Kind::Rec, true, 0, 4},
    {"Manifest", 27, "api", "u16", Kind::U16, false},
    {"Manifest", 28, "key", "KEY", Kind::Enum, true, 0, 4},
    {"Manifest", 29, "screenHold", "bool", Kind::Bool, false},
    {"Manifest", 30, "home", "bool", Kind::Bool, false},
    {"Pivot", 1, "node", "str", Kind::Str, false, 128u, 0},
    {"Pivot", 2, "label", "str", Kind::Str, false, 24u, 0},
    {"Pivot", 3, "local", "bool", Kind::Bool, false},
    {"Icon", 1, "board", "BOARD", Kind::Enum, false},
    {"Icon", 2, "px", "u16", Kind::U16, false, 512u, 0},
    {"Icon", 3, "bytes", "u32", Kind::U32, false, 65536u, 0},
    {"Icon", 4, "sha", "bytes", Kind::Bytes, false, 32u, 0},
    {"Setting", 1, "key", "str", Kind::Str, false, 16u, 0},
    {"Setting", 2, "label", "str", Kind::Str, false, 24u, 0},
    {"Setting", 3, "choice", "str", Kind::Str, true, 16u, 8},
    {"Setting", 4, "initial", "u8", Kind::U8, false, 7u, 0},
    {"error", 1, "code", "u8", Kind::U8, false},
    {"error", 2, "text", "str", Kind::Str, false, 64u, 0},
};
inline constexpr int kTagCount = 268;

inline constexpr const char* uuid = kConsts[0].value;
inline constexpr int64_t magic = 0x56534446;
inline constexpr int64_t major = 1;
inline constexpr int64_t minor = 18;
inline constexpr int64_t headerBytes = 6;
inline constexpr int64_t tlvHeaderBytes = 3;
inline constexpr int64_t maxPayload = 61434;
inline constexpr int64_t controlMax = 16384;
inline constexpr int64_t dataMax = 61440;
inline constexpr int64_t dataBytes = 61406;
inline constexpr int64_t dataMarkBytes = 18;
inline constexpr int64_t flagReply = 0x01;
inline constexpr int64_t flagError = 0x02;
inline constexpr int64_t flagWant = 0x04;
inline constexpr int64_t flagReserved = 0xf8;
inline constexpr int64_t helloTimeoutMs = 5000;
inline constexpr int64_t requestTimeoutMs = 10000;
inline constexpr int64_t pageTimeoutMs = 90000;
inline constexpr int64_t pingMs = 5000;
inline constexpr int64_t pongTimeoutMs = 15000;
inline constexpr int64_t quitMs = 2000;
inline constexpr int64_t queueBytes = 65536;
inline constexpr int64_t readPackets = 8;
inline constexpr int64_t readBytes = 65536;
inline constexpr int64_t noticeGapMs = 5000;
inline constexpr int64_t netHoldPerSec = 4;
inline constexpr int64_t statusPerSec = 1;
inline constexpr int64_t refreshPerSec = 1;
inline constexpr int64_t loginStatePerSec = 1;
inline constexpr int64_t capStrikes = 3;
inline constexpr int64_t capWindowMs = 10000;
inline constexpr int64_t faultStop = 2;
inline constexpr int64_t pageMax = 200;
inline constexpr int64_t artChunk = 57344;
inline constexpr int64_t artMaxBytes = 3937428;
inline constexpr int64_t lyricsMaxBytes = 15360;
inline constexpr int64_t storeChunk = 15360;
inline constexpr int64_t storeFiles = 32;
inline constexpr int64_t secretMaxBytes = 4096;
inline constexpr int64_t manifestMax = 16384;
inline constexpr int64_t unknownMax = 8;
inline constexpr int64_t maxTrackS = 86400;
inline constexpr int64_t maxTrackGain = 5100;
inline constexpr int64_t memKbMax = 8192;
inline constexpr int64_t storeKbMax = 1024;
inline constexpr int64_t maxFileMbMax = 4095;
inline constexpr int64_t cardFloorMbMin = 512;
inline constexpr int64_t connsMax = 4;
inline constexpr int64_t changedMax = 4;
inline constexpr int64_t changedWindowMs = 60000;
inline constexpr int64_t rowLocal = 0x1;
inline constexpr int64_t rowDownloaded = 0x2;
inline constexpr int64_t rowDownloading = 0x4;
inline constexpr int64_t rowDownloadFailed = 0x8;
inline constexpr int64_t rowDownloadBelow = 0x10;
inline constexpr int64_t framePerSec = 60;

namespace err {
inline constexpr uint8_t unknown = 1;
inline constexpr uint8_t badValue = 2;
inline constexpr uint8_t busy = 3;
inline constexpr uint8_t refused = 4;
inline constexpr uint8_t tooBig = 5;
inline constexpr uint8_t notFound = 6;
inline constexpr uint8_t exists = 7;
inline constexpr uint8_t noSpace = 8;
inline constexpr uint8_t noCard = 9;
inline constexpr uint8_t held = 10;
inline constexpr uint8_t cancelled = 11;
inline constexpr uint8_t noNetwork = 12;
inline constexpr uint8_t signedOut = 13;
inline constexpr uint8_t full = 14;
}

namespace feature {
inline constexpr int resume = 0;
inline constexpr int bulk = 1;
inline constexpr int changed = 2;
inline constexpr int storeClear = 3;
inline constexpr int heldKeys = 4;
inline constexpr int loginRedirect = 5;
inline constexpr int role = 6;
inline constexpr int marks = 7;
inline constexpr int favoriteKeys = 8;
inline constexpr int updateWait = 9;
}

namespace msg {
inline constexpr uint8_t HELLO = 0x01;
inline constexpr uint8_t PING = 0x02;
inline constexpr uint8_t QUIT = 0x03;
inline constexpr uint8_t SET_LINK = 0x10;
inline constexpr uint8_t SET_CLOCK = 0x11;
inline constexpr uint8_t SET_CARD = 0x12;
inline constexpr uint8_t SET_PREFS = 0x13;
inline constexpr uint8_t SET_BULK = 0x14;
inline constexpr uint8_t SET_SECRET = 0x15;
inline constexpr uint8_t SET_UPDATE = 0x16;
inline constexpr uint8_t NET_HOLD = 0x18;
inline constexpr uint8_t LOGIN_START = 0x20;
inline constexpr uint8_t LOGIN_CANCEL = 0x21;
inline constexpr uint8_t LOGOUT = 0x22;
inline constexpr uint8_t LOGIN_STATE = 0x23;
inline constexpr uint8_t LOGIN_REDIRECT = 0x24;
inline constexpr uint8_t PAGE_GET = 0x28;
inline constexpr uint8_t PAGE = 0x29;
inline constexpr uint8_t SEARCH = 0x2a;
inline constexpr uint8_t ACTION = 0x2b;
inline constexpr uint8_t FAVORITE_GET = 0x2c;
inline constexpr uint8_t TRACK_INFO = 0x30;
inline constexpr uint8_t TRACKS = 0x31;
inline constexpr uint8_t OPEN = 0x38;
inline constexpr uint8_t OPENED = 0x39;
inline constexpr uint8_t DATA = 0x3a;
inline constexpr uint8_t CREDIT = 0x3b;
inline constexpr uint8_t SEEK = 0x3c;
inline constexpr uint8_t SEEKED = 0x3d;
inline constexpr uint8_t END = 0x3e;
inline constexpr uint8_t CLOSE = 0x3f;
inline constexpr uint8_t LYRICS_GET = 0x40;
inline constexpr uint8_t LYRICS = 0x41;
inline constexpr uint8_t ART_GET = 0x48;
inline constexpr uint8_t ART_DATA = 0x49;
inline constexpr uint8_t PLAY_EVENT = 0x50;
inline constexpr uint8_t EVENT_ACK = 0x51;
inline constexpr uint8_t FILE_OPEN = 0x58;
inline constexpr uint8_t FILE_RENAME = 0x59;
inline constexpr uint8_t FILE_UNLINK = 0x5a;
inline constexpr uint8_t FILE_MKDIR = 0x5b;
inline constexpr uint8_t FILE_SYNC = 0x5c;
inline constexpr uint8_t FILE_LIST = 0x5d;
inline constexpr uint8_t FILE_STAT = 0x5e;
inline constexpr uint8_t STORE_PUT = 0x60;
inline constexpr uint8_t STORE_GET = 0x61;
inline constexpr uint8_t STORE_DEL = 0x62;
inline constexpr uint8_t STORE_CLEAR = 0x63;
inline constexpr uint8_t NOTICE = 0x68;
inline constexpr uint8_t STATUS = 0x69;
inline constexpr uint8_t REFRESH = 0x6a;
inline constexpr uint8_t ROLE = 0x70;
inline constexpr uint8_t BUFFER = 0x78;
inline constexpr uint8_t FRAME = 0x79;
inline constexpr uint8_t DONE = 0x7a;
inline constexpr uint8_t INPUT = 0x7b;
inline constexpr uint8_t CANCEL = 0x7c;
inline constexpr uint8_t PAUSE = 0x7d;
inline constexpr uint8_t RESUME = 0x7e;
}

namespace val {
namespace BOARD {
inline constexpr uint8_t ap80 = 0;
inline constexpr uint8_t v1 = 1;
inline constexpr uint8_t r1 = 2;
inline constexpr uint8_t a105 = 3;
inline constexpr uint8_t a30 = 4;
}
namespace CAP {
inline constexpr uint8_t loginDeviceCode = 0;
inline constexpr uint8_t loginPkce = 1;
inline constexpr uint8_t secrets = 2;
inline constexpr uint8_t catalog = 3;
inline constexpr uint8_t search = 4;
inline constexpr uint8_t stream = 5;
inline constexpr uint8_t streamTimed = 6;
inline constexpr uint8_t download = 7;
inline constexpr uint8_t lyrics = 8;
inline constexpr uint8_t art = 9;
inline constexpr uint8_t favorites = 10;
inline constexpr uint8_t playEvents = 11;
inline constexpr uint8_t canvas = 12;
}
namespace QUIT_REASON {
inline constexpr uint8_t idle = 0;
inline constexpr uint8_t hold = 1;
inline constexpr uint8_t memory = 2;
inline constexpr uint8_t update = 3;
inline constexpr uint8_t user = 4;
inline constexpr uint8_t shutdown = 5;
inline constexpr uint8_t fault = 6;
inline constexpr uint8_t lowMemory = 7;
}
namespace CLOCK_SOURCE {
inline constexpr uint8_t floor = 0;
inline constexpr uint8_t bootstrap = 1;
inline constexpr uint8_t wall = 2;
inline constexpr uint8_t sntp = 3;
inline constexpr uint8_t anchor = 4;
}
namespace HOLD_REASON {
inline constexpr uint8_t stream = 0;
inline constexpr uint8_t download = 1;
inline constexpr uint8_t api = 2;
inline constexpr uint8_t login = 3;
inline constexpr uint8_t art = 4;
inline constexpr uint8_t report = 5;
inline constexpr uint8_t dlmove = 6;
}
namespace LOGIN_KIND {
inline constexpr uint8_t deviceCode = 0;
inline constexpr uint8_t pkce = 1;
}
namespace LOGIN_STATUS {
inline constexpr uint8_t pending = 0;
inline constexpr uint8_t done = 1;
inline constexpr uint8_t failed = 2;
inline constexpr uint8_t signedOut = 3;
inline constexpr uint8_t cancelled = 4;
}
namespace ROW_KIND {
inline constexpr uint8_t node = 0;
inline constexpr uint8_t track = 1;
inline constexpr uint8_t album = 2;
inline constexpr uint8_t artist = 3;
inline constexpr uint8_t playlist = 4;
inline constexpr uint8_t mix = 5;
inline constexpr uint8_t header = 6;
inline constexpr uint8_t info = 7;
}
namespace VERB {
inline constexpr uint8_t play = 0;
inline constexpr uint8_t queue = 1;
inline constexpr uint8_t favorite = 2;
inline constexpr uint8_t unfavorite = 3;
inline constexpr uint8_t download = 4;
inline constexpr uint8_t remove = 5;
}
namespace END_STATUS {
inline constexpr uint8_t ok = 0;
inline constexpr uint8_t failed = 1;
inline constexpr uint8_t changed = 2;
}
namespace STREAM_ROLE {
inline constexpr uint8_t next = 0;
inline constexpr uint8_t heard = 1;
}
namespace FORMAT {
inline constexpr uint8_t flac = 0;
inline constexpr uint8_t mp4 = 1;
inline constexpr uint8_t wav = 2;
inline constexpr uint8_t aiff = 3;
inline constexpr uint8_t caf = 4;
inline constexpr uint8_t mp3 = 5;
inline constexpr uint8_t vorbis = 6;
inline constexpr uint8_t opus = 7;
inline constexpr uint8_t adts = 8;
}
namespace FILE_MODE {
inline constexpr uint8_t read = 0;
inline constexpr uint8_t create = 1;
inline constexpr uint8_t rdwr = 2;
inline constexpr uint8_t truncPart = 3;
}
namespace PLAY_ACTION {
inline constexpr uint8_t stop = 0;
inline constexpr uint8_t start = 1;
}
namespace PLAY_RESULT {
inline constexpr uint8_t done = 0;
inline constexpr uint8_t kept = 1;
inline constexpr uint8_t refused = 2;
inline constexpr uint8_t parked = 3;
inline constexpr uint8_t offline = 4;
}
namespace KIND {
inline constexpr uint8_t pages = 0;
inline constexpr uint8_t canvas = 1;
}
namespace KEY {
inline constexpr uint8_t knobSelect = 0;
inline constexpr uint8_t knobTurn = 1;
}
namespace PIXEL {
inline constexpr uint8_t rgb565 = 0;
inline constexpr uint8_t xrgb8888 = 1;
}
namespace INPUT_KIND {
inline constexpr uint8_t down = 0;
inline constexpr uint8_t move = 1;
inline constexpr uint8_t up = 2;
inline constexpr uint8_t keyDown = 3;
inline constexpr uint8_t keyUp = 4;
inline constexpr uint8_t turn = 5;
}
}

namespace tag {
namespace HELLO {
inline constexpr uint8_t magic = 1;
inline constexpr uint8_t major = 2;
inline constexpr uint8_t minor = 3;
inline constexpr uint8_t features = 4;
inline constexpr uint8_t id = 5;
inline constexpr uint8_t version = 6;
}
namespace HELLO_reply {
inline constexpr uint8_t magic = 1;
inline constexpr uint8_t major = 2;
inline constexpr uint8_t minor = 3;
inline constexpr uint8_t features = 4;
inline constexpr uint8_t image = 5;
inline constexpr uint8_t imageSeq = 6;
inline constexpr uint8_t board = 7;
inline constexpr uint8_t format = 8;
inline constexpr uint8_t lastFault = 9;
}
namespace QUIT {
inline constexpr uint8_t reason = 1;
}
namespace SET_LINK {
inline constexpr uint8_t up = 1;
inline constexpr uint8_t generation = 2;
}
namespace SET_CLOCK {
inline constexpr uint8_t unixMs = 1;
inline constexpr uint8_t source = 2;
inline constexpr uint8_t anchorUnixS = 3;
}
namespace SET_CARD {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t mounted = 2;
inline constexpr uint8_t hold = 3;
}
namespace SET_PREFS {
inline constexpr uint8_t pref = 1;
inline constexpr uint8_t debug = 2;
}
namespace Pref {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t value = 2;
}
namespace SET_BULK {
inline constexpr uint8_t paused = 1;
}
namespace SET_SECRET {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t value = 2;
}
namespace SET_UPDATE {
inline constexpr uint8_t due = 1;
}
namespace NET_HOLD {
inline constexpr uint8_t hold = 1;
inline constexpr uint8_t reason = 2;
inline constexpr uint8_t reasons = 3;
inline constexpr uint8_t dateUnixS = 4;
}
namespace LOGIN_START {
inline constexpr uint8_t kind = 1;
}
namespace LOGIN_STATE {
inline constexpr uint8_t status = 1;
inline constexpr uint8_t kind = 2;
inline constexpr uint8_t uri = 3;
inline constexpr uint8_t userCode = 4;
inline constexpr uint8_t expiresS = 5;
inline constexpr uint8_t authorizeUrl = 6;
inline constexpr uint8_t reason = 7;
}
namespace LOGIN_REDIRECT {
inline constexpr uint8_t url = 1;
}
namespace PAGE_GET {
inline constexpr uint8_t node = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t count = 3;
}
namespace PAGE {
inline constexpr uint8_t node = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t total = 3;
inline constexpr uint8_t row = 4;
}
namespace Row {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t key = 2;
inline constexpr uint8_t title = 3;
inline constexpr uint8_t subtitle = 4;
inline constexpr uint8_t art = 5;
inline constexpr uint8_t flags = 6;
inline constexpr uint8_t node = 7;
inline constexpr uint8_t artistArt = 8;
inline constexpr uint8_t artist = 9;
inline constexpr uint8_t number = 10;
inline constexpr uint8_t lengthMs = 11;
}
namespace SEARCH {
inline constexpr uint8_t query = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t count = 3;
}
namespace ACTION {
inline constexpr uint8_t node = 1;
inline constexpr uint8_t key = 2;
inline constexpr uint8_t verb = 3;
}
namespace ACTION_reply {
inline constexpr uint8_t changed = 1;
}
namespace FAVORITE_GET {
inline constexpr uint8_t key = 1;
}
namespace FAVORITE_GET_reply {
inline constexpr uint8_t on = 1;
inline constexpr uint8_t off = 2;
}
namespace TRACK_INFO {
inline constexpr uint8_t key = 1;
}
namespace TRACKS {
inline constexpr uint8_t track = 1;
}
namespace TrackView {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t title = 2;
inline constexpr uint8_t artist = 3;
inline constexpr uint8_t album = 4;
inline constexpr uint8_t albumArtist = 5;
inline constexpr uint8_t lengthMs = 6;
inline constexpr uint8_t trackNo = 7;
inline constexpr uint8_t discNo = 8;
inline constexpr uint8_t art = 9;
inline constexpr uint8_t rate = 10;
inline constexpr uint8_t bits = 11;
inline constexpr uint8_t format = 12;
inline constexpr uint8_t trackGain = 14;
inline constexpr uint8_t trackPeak = 15;
inline constexpr uint8_t artistArt = 16;
inline constexpr uint8_t albumGain = 17;
inline constexpr uint8_t albumPeak = 18;
}
namespace OPEN {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t path = 2;
inline constexpr uint8_t atMs = 3;
inline constexpr uint8_t resume = 4;
inline constexpr uint8_t identity = 5;
inline constexpr uint8_t role = 6;
inline constexpr uint8_t resumeSegment = 7;
inline constexpr uint8_t resumeSegmentAt = 8;
inline constexpr uint8_t report = 9;
}
namespace OPENED {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t gen = 2;
inline constexpr uint8_t size = 3;
inline constexpr uint8_t timed = 4;
inline constexpr uint8_t lengthSamples = 5;
inline constexpr uint8_t rate = 6;
inline constexpr uint8_t format = 7;
inline constexpr uint8_t identity = 8;
inline constexpr uint8_t delay = 9;
inline constexpr uint8_t report = 10;
}
namespace DATA {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t gen = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t bytes = 4;
inline constexpr uint8_t segment = 5;
inline constexpr uint8_t segmentAt = 6;
}
namespace CREDIT {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t gen = 2;
inline constexpr uint8_t limit = 3;
}
namespace SEEK {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t ms = 2;
inline constexpr uint8_t gen = 3;
}
namespace SEEKED {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t gen = 2;
inline constexpr uint8_t startSample = 3;
}
namespace END {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t gen = 2;
inline constexpr uint8_t status = 3;
inline constexpr uint8_t reason = 4;
}
namespace CLOSE {
inline constexpr uint8_t stream = 1;
}
namespace ROLE {
inline constexpr uint8_t stream = 1;
inline constexpr uint8_t role = 2;
}
namespace LYRICS_GET {
inline constexpr uint8_t key = 1;
}
namespace LYRICS {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t text = 4;
inline constexpr uint8_t none = 5;
}
namespace ART_GET {
inline constexpr uint8_t art = 1;
inline constexpr uint8_t px = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t gen = 4;
}
namespace ART_DATA {
inline constexpr uint8_t art = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t offset = 3;
inline constexpr uint8_t data = 4;
inline constexpr uint8_t last = 5;
inline constexpr uint8_t gen = 6;
}
namespace PLAY_EVENT {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t startUnixMs = 7;
inline constexpr uint8_t startMs = 8;
inline constexpr uint8_t endUnixMs = 9;
inline constexpr uint8_t endMs = 10;
inline constexpr uint8_t action = 11;
inline constexpr uint8_t context = 12;
inline constexpr uint8_t report = 13;
inline constexpr uint8_t play = 14;
}
namespace PlayAction {
inline constexpr uint8_t unixMs = 1;
inline constexpr uint8_t ms = 2;
inline constexpr uint8_t kind = 3;
}
namespace EVENT_ACK {
inline constexpr uint8_t answer = 2;
inline constexpr uint8_t retryMs = 3;
}
namespace PlayAnswer {
inline constexpr uint8_t play = 1;
inline constexpr uint8_t result = 2;
}
namespace FILE_OPEN {
inline constexpr uint8_t path = 1;
inline constexpr uint8_t mode = 2;
inline constexpr uint8_t reserve = 3;
}
namespace FILE_OPEN_reply {
inline constexpr uint8_t size = 1;
}
namespace FILE_RENAME {
inline constexpr uint8_t from = 1;
inline constexpr uint8_t to = 2;
}
namespace FILE_UNLINK {
inline constexpr uint8_t path = 1;
inline constexpr uint8_t tree = 2;
}
namespace FILE_UNLINK_reply {
inline constexpr uint8_t more = 1;
}
namespace FILE_MKDIR {
inline constexpr uint8_t path = 1;
}
namespace FILE_SYNC {
inline constexpr uint8_t path = 1;
}
namespace FILE_LIST {
inline constexpr uint8_t path = 1;
inline constexpr uint8_t offset = 2;
}
namespace FILE_LIST_reply {
inline constexpr uint8_t entry = 1;
inline constexpr uint8_t more = 2;
}
namespace Entry {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t size = 2;
inline constexpr uint8_t dir = 3;
}
namespace FILE_STAT {
inline constexpr uint8_t path = 1;
}
namespace FILE_STAT_reply {
inline constexpr uint8_t size = 1;
inline constexpr uint8_t dir = 2;
inline constexpr uint8_t mtimeS = 3;
}
namespace STORE_PUT {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t offset = 2;
inline constexpr uint8_t data = 3;
inline constexpr uint8_t last = 4;
}
namespace STORE_GET {
inline constexpr uint8_t name = 1;
inline constexpr uint8_t offset = 2;
}
namespace STORE_GET_reply {
inline constexpr uint8_t data = 1;
inline constexpr uint8_t total = 2;
inline constexpr uint8_t last = 3;
}
namespace STORE_DEL {
inline constexpr uint8_t name = 1;
}
namespace NOTICE {
inline constexpr uint8_t title = 1;
inline constexpr uint8_t text = 2;
}
namespace STATUS {
inline constexpr uint8_t signedIn = 1;
inline constexpr uint8_t account = 2;
inline constexpr uint8_t locked = 3;
inline constexpr uint8_t downloads = 4;
inline constexpr uint8_t queued = 5;
inline constexpr uint8_t secret = 6;
inline constexpr uint8_t dlKey = 7;
inline constexpr uint8_t removing = 8;
inline constexpr uint8_t job = 9;
}
namespace REFRESH {
inline constexpr uint8_t node = 1;
}
namespace BUFFER {
inline constexpr uint8_t index = 1;
inline constexpr uint8_t width = 2;
inline constexpr uint8_t height = 3;
inline constexpr uint8_t stride = 4;
inline constexpr uint8_t format = 5;
}
namespace FRAME {
inline constexpr uint8_t index = 1;
inline constexpr uint8_t x0 = 2;
inline constexpr uint8_t y0 = 3;
inline constexpr uint8_t x1 = 4;
inline constexpr uint8_t y1 = 5;
}
namespace DONE {
inline constexpr uint8_t index = 1;
}
namespace INPUT {
inline constexpr uint8_t kind = 1;
inline constexpr uint8_t x = 2;
inline constexpr uint8_t y = 3;
inline constexpr uint8_t pointer = 4;
inline constexpr uint8_t ms = 5;
inline constexpr uint8_t key = 6;
inline constexpr uint8_t steps = 7;
}
namespace Manifest {
inline constexpr uint8_t id = 1;
inline constexpr uint8_t name = 2;
inline constexpr uint8_t version = 3;
inline constexpr uint8_t versionText = 4;
inline constexpr uint8_t major = 5;
inline constexpr uint8_t minor = 6;
inline constexpr uint8_t minImage = 7;
inline constexpr uint8_t maxImage = 8;
inline constexpr uint8_t board = 9;
inline constexpr uint8_t mbedtls = 10;
inline constexpr uint8_t needsCard = 11;
inline constexpr uint8_t caps = 12;
inline constexpr uint8_t loginHost = 13;
inline constexpr uint8_t redirectPrefix = 14;
inline constexpr uint8_t pivot = 15;
inline constexpr uint8_t setting = 16;
inline constexpr uint8_t secret = 17;
inline constexpr uint8_t memKb = 18;
inline constexpr uint8_t storeKb = 19;
inline constexpr uint8_t maxFileMb = 20;
inline constexpr uint8_t cardFloorMb = 21;
inline constexpr uint8_t conns = 22;
inline constexpr uint8_t storeFormat = 23;
inline constexpr uint8_t dev = 24;
inline constexpr uint8_t kind = 25;
inline constexpr uint8_t icon = 26;
inline constexpr uint8_t api = 27;
inline constexpr uint8_t key = 28;
inline constexpr uint8_t screenHold = 29;
inline constexpr uint8_t home = 30;
}
namespace Pivot {
inline constexpr uint8_t node = 1;
inline constexpr uint8_t label = 2;
inline constexpr uint8_t local = 3;
}
namespace Icon {
inline constexpr uint8_t board = 1;
inline constexpr uint8_t px = 2;
inline constexpr uint8_t bytes = 3;
inline constexpr uint8_t sha = 4;
}
namespace Setting {
inline constexpr uint8_t key = 1;
inline constexpr uint8_t label = 2;
inline constexpr uint8_t choice = 3;
inline constexpr uint8_t initial = 4;
}
namespace error {
inline constexpr uint8_t code = 1;
inline constexpr uint8_t text = 2;
}
}

}
