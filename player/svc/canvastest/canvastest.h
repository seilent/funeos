#pragma once
#include <cstdint>

#include "../manifest.h"
#include "wire.h"

namespace fd {

constexpr const char* kSvcCanvasTestId = "canvastest";
constexpr uint32_t kSvcCanvasTestVersion = CT_VERSION;

SvcManifest svc_canvastest_manifest(bool dev);

}
