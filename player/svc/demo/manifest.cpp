#include "demo.h"

#include "../proto.h"

namespace fd {

SvcManifest svc_demo_manifest(bool dev)
{
    namespace sp = svcproto;
    SvcManifest m;
    m.id = kSvcDemoId;
    m.name = "SVCDEMO";
    m.version = kSvcDemoVersion;
    m.version_text = "0.0.1";
    m.major = (uint8_t)sp::major;
    m.minor = (uint8_t)sp::minor;
    m.boards = {sp::val::BOARD::v1, sp::val::BOARD::a105, sp::val::BOARD::a30};
    m.caps = 1u << sp::val::CAP::stream | 1u << sp::val::CAP::streamTimed | 1u << sp::val::CAP::favorites |
             1u << sp::val::CAP::playEvents | 1u << sp::val::CAP::lyrics | 1u << sp::val::CAP::download;
    m.pivots = {{"favorites", "favorites"}, {"albums", "albums"}, {"downloads", "downloads", true}};
    m.mem_kb = 8192;
    m.store_kb = 64;
    m.max_file_mb = 64;
    m.card_floor_mb = 512;
    m.conns = 1;
    m.store_format = kSvcDemoStoreFormat;
    m.dev = dev;
    return m;
}

}
