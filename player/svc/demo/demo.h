#pragma once
#include <cstdint>

#include "../manifest.h"

namespace fd {

constexpr const char* kSvcDemoId = "svcdemo";
constexpr uint32_t kSvcDemoVersion = 1;
constexpr uint32_t kSvcDemoStoreFormat = 1;
constexpr char kSvcDemoDlKey[] = "\x5d\x10\xa7\x3c\x00\x42\xe9\x18";
constexpr const char* kSvcDemoDlHex = "5d10a73c0042e918";
constexpr char kSvcDemoDlKey2[] = "\xc4\x07\x93\x2e\x6b\x01\xd8\x55";
constexpr const char* kSvcDemoDlHex2 = "c407932e6b01d855";

SvcManifest svc_demo_manifest(bool dev);

}
