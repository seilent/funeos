#pragma once
#include <cstdint>

#include "../manifest.h"

namespace fd {

constexpr const char* kSvcDemoId = "svcdemo";
constexpr uint32_t kSvcDemoVersion = 1;
constexpr uint32_t kSvcDemoStoreFormat = 1;

SvcManifest svc_demo_manifest(bool dev);

}
