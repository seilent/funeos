#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../link/frame.h"

namespace fd {

struct SvcPivot {
    std::string node, label;
    bool local = false;
};

struct SvcSetting {
    std::string key, label;
    std::vector<std::string> choices;
    uint8_t initial = 0;
};

struct SvcIcon {
    uint8_t board = 0;
    uint16_t px = 0;
    uint32_t bytes = 0;
    std::string sha;
};

constexpr uint16_t kSvcApiMin = 1;
constexpr uint16_t kSvcApiMax = 1;
constexpr uint8_t kSvcMinorMin = 14;
constexpr const char* kSvcMbedtlsMin = "3.6.7";

struct SvcManifest {
    std::string id, name, version_text, mbedtls, redirect_prefix;
    uint32_t version = 0, min_image = 0, max_image = 0, caps = 0;
    uint8_t major = 0, minor = 0;
    std::vector<uint8_t> boards;
    bool needs_card = false;
    std::vector<std::string> login_hosts, secrets;
    std::vector<SvcPivot> pivots;
    std::vector<SvcSetting> settings;
    uint32_t mem_kb = 0, store_kb = 0, max_file_mb = 0, card_floor_mb = 0, store_format = 0;
    uint8_t conns = 0;
    bool dev = false;
    uint8_t kind = 0;
    std::vector<SvcIcon> icons;
    uint16_t api = 0;
    std::vector<uint8_t> keys;
    bool screen_hold = false, home = false;

    std::string prefix() const { return id + ":"; }
    bool can(int cap) const { return cap >= 0 && cap < 32 && ((caps >> cap) & 1); }
};

enum class SvcManifestError : uint8_t {
    None,
    Size,
    Codec,
    Caps,
    Missing,
    Id,
    Version,
    Board,
    Host,
    Redirect,
    Pivot,
    Setting,
    Secret,
    ProtoOld,
    ProtoNew,
    BandLow,
    BandHigh,
    Capability,
    Kind,
    Icon,
    Key,
    Api,
    Tls,
    Memory,
    Limit,
};

const char* svc_manifest_error_name(SvcManifestError e);
bool svc_id_ok(std::string_view id);
bool svc_setting_key_ok(std::string_view key);
SvcManifestError svc_manifest_parse(const uint8_t* p, size_t n, SvcManifest& out);
bool svc_canvas_barred(uint8_t board);
SvcManifestError svc_manifest_fits(const SvcManifest& m, uint8_t board, uint32_t image_seq, bool dev_image);
const char* svc_fit_word(const SvcManifest& m, SvcManifestError e);
LinkWriter svc_manifest_write(const SvcManifest& m);
bool svc_login_url_ok(const SvcManifest& m, const std::string& url);
bool svc_redirect_ok(const SvcManifest& m, const std::string& url);

}
