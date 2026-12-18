#include "canvastest.h"

#include "../proto.h"

namespace fd {

SvcManifest svc_canvastest_manifest(bool dev)
{
    namespace sp = svcproto;
    SvcManifest m;
    m.id = kSvcCanvasTestId;
    m.name = "CANVASTEST";
    m.version = kSvcCanvasTestVersion;
    m.version_text = "0.0.1";
    m.major = (uint8_t)sp::major;
    m.minor = (uint8_t)sp::minor;
    m.boards = {sp::val::BOARD::v1, sp::val::BOARD::r1, sp::val::BOARD::a105, sp::val::BOARD::a30};
    m.caps = 1u << sp::val::CAP::canvas;
    m.kind = sp::val::KIND::canvas;
    m.api = kSvcApiMin;
    m.mem_kb = 2048;
    m.max_file_mb = 1;
    m.dev = dev;
    return m;
}

}
