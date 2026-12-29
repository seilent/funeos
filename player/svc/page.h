#pragma once
#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "../lib/util.h"

namespace fd {

constexpr uint32_t kSvcWindow = 200;
constexpr uint32_t kSvcPageTotalMax = 100000;
constexpr uint32_t kSvcLoginMaxS = 3600;
constexpr uint32_t kSvcPhoneLoginS = 600;

inline std::string svc_track_path(const std::string& id, uint64_t key)
{
    char b[24];
    snprintf(b, sizeof b, "%016" PRIx64, key);
    return id + ":" + b;
}

inline uint64_t svc_history_id(std::string_view path) { return std::max<uint64_t>(1, hash64(path)); }

inline std::string svc_page_file(const std::string& node)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : node) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out + ".page";
}

inline bool svc_path_key(const std::string& id, const std::string& path, uint64_t& key)
{
    size_t n = id.size();
    if (!n || path.size() != n + 17 || path.compare(0, n, id) != 0 || path[n] != ':')
        return false;
    key = strtoull(path.c_str() + n + 1, nullptr, 16);
    return true;
}

enum class SvcRowKind : uint8_t { Node, Track, Album, Artist, Playlist, Mix, Header, Info };

struct SvcRow {
    SvcRowKind kind = SvcRowKind::Node;
    uint64_t key = 0;
    std::string title, subtitle, art, node, artist, artist_art;
    uint32_t flags = 0, length_ms = 0;
    uint16_t number = 0;
    bool operator==(const SvcRow& o) const
    {
        return kind == o.kind && key == o.key && title == o.title && subtitle == o.subtitle && art == o.art &&
               node == o.node && flags == o.flags && number == o.number && length_ms == o.length_ms &&
               artist == o.artist && artist_art == o.artist_art;
    }
};

enum class SvcArtPrio : uint8_t { Now, Queue, Artist, Tile };
enum class SvcArtState : uint8_t { Ready, Wanted, Missed };

struct SvcArtFile {
    std::string path;
    int64_t size = 0, mtime = 0;
    int px = 0;
};

enum class SvcPageErr : uint8_t { None, NoNetwork, Refused, NoCard };

struct SvcPageReply {
    std::string id;
    uint32_t ask = 0, offset = 0, total = 0;
    SvcPageErr err = SvcPageErr::None;
    std::vector<SvcRow> rows;
};

enum class SvcFavErr : uint8_t { None, NoNetwork, NoCard, Refused, Timeout, Replaced, SignedOut };

struct SvcFavReply {
    std::string id;
    uint32_t ask = 0;
    bool get = false;
    SvcFavErr err = SvcFavErr::None;
    std::vector<uint64_t> on, off;
    std::vector<std::string> changed;
};

enum class SvcActErr : uint8_t { None, SignedOut, NoCard, NoSpace, Full, Refused };

struct SvcActReply {
    std::string id;
    uint32_t ask = 0;
    uint8_t verb = 0;
    SvcActErr err = SvcActErr::None;
    std::vector<std::string> changed;
};

struct SvcRefresh {
    std::string id;
    std::vector<std::string> nodes;
};

enum class SvcLogout : uint8_t { Queued, Off, NoCard, Stopped, Refused, Clearing, Dropped, Busy, Failed };

enum class SvcNoteKind : uint8_t { Logout, Keys, PhoneLogin };

enum class SvcKeysImport : uint8_t { Saved, Bad, Failed };

struct SvcNote {
    std::string id;
    SvcLogout why = SvcLogout::Dropped;
    bool swap = false, phone = false;
    SvcNoteKind kind = SvcNoteKind::Logout;
    SvcKeysImport keys = SvcKeysImport::Saved;
    int n = 0;
};

enum class SvcLoginStatus : uint8_t { None, Starting, Pending, Done, Failed, SignedOut, Cancelled };

struct SvcLogin {
    SvcLoginStatus status = SvcLoginStatus::None;
    std::string uri, code, reason, authorize;
    int64_t expires_at = 0;
    bool phone = false;
    uint32_t seq = 0;
    bool operator==(const SvcLogin& o) const
    {
        return status == o.status && uri == o.uri && code == o.code && reason == o.reason && expires_at == o.expires_at &&
               authorize == o.authorize && phone == o.phone && seq == o.seq;
    }
    bool operator!=(const SvcLogin& o) const { return !(*this == o); }
};

}
