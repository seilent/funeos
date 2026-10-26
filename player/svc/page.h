#pragma once
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace fd {

constexpr uint32_t kSvcWindow = 200;
constexpr uint32_t kSvcPageTotalMax = 100000;
constexpr uint32_t kSvcLoginMaxS = 3600;

inline std::string svc_track_path(const std::string& id, uint64_t key)
{
    char b[24];
    snprintf(b, sizeof b, "%016" PRIx64, key);
    return id + ":" + b;
}

enum class SvcRowKind : uint8_t { Node, Track, Album, Artist, Playlist, Mix, Header, Info };

struct SvcRow {
    SvcRowKind kind = SvcRowKind::Node;
    uint64_t key = 0;
    std::string title, subtitle, art, node;
    uint32_t flags = 0;
    bool operator==(const SvcRow& o) const
    {
        return kind == o.kind && key == o.key && title == o.title && subtitle == o.subtitle && art == o.art &&
               node == o.node && flags == o.flags;
    }
};

enum class SvcPageErr : uint8_t { None, NoNetwork, Refused, NoCard };

struct SvcPageReply {
    std::string id;
    uint32_t ask = 0, offset = 0, total = 0;
    SvcPageErr err = SvcPageErr::None;
    std::vector<SvcRow> rows;
};

enum class SvcLoginStatus : uint8_t { None, Starting, Pending, Done, Failed, SignedOut, Cancelled };

struct SvcLogin {
    SvcLoginStatus status = SvcLoginStatus::None;
    std::string uri, code, reason;
    int64_t expires_at = 0;
    bool operator==(const SvcLogin& o) const
    {
        return status == o.status && uri == o.uri && code == o.code && reason == o.reason && expires_at == o.expires_at;
    }
    bool operator!=(const SvcLogin& o) const { return !(*this == o); }
};

}
