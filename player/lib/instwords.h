#pragma once
#include <cstdint>
#include <string>

namespace fd::instwords {

constexpr const char* kRefill = "funeos-abrefill: ";
constexpr const char *kAbData = "a/b data", *kBadMagic = "bad magic", *kBadCrc = "bad crc",
                     *kBadVersion = "unsupported version";
constexpr const char *kBcb = "bcb ", *kResult = "result ", *kNone = "none";
constexpr const char *kSlot = "slot ", *kOwn = "own", *kTries = " tries ";
constexpr const char *kRecord = "record v", *kRecordV1 = "record v1 ", *kTarget = "target", *kSha = "sha256";
constexpr const char *kUpdate = "update", *kReflash = "reflash", *kInstall = "install";
constexpr const char *kArmed = "armed", *kWriting = "writing";

constexpr const char *kReady = "ready", *kArm = "arm", *kGo = "go", *kDrop = "drop", *kRefused = " refused: ";
constexpr const char *kOlder = "older", *kBusy = "another install is starting",
                     *kEnding = "the player is ending for its install", *kNotBack = "not taken back";
constexpr const char* const kFinal[] = {"tee entry ", "model: ", "layout: ", "heads: "};

constexpr const char *kStockCopy = "stockcopy ", *kCopyOk = "ok", *kCopied = "copied", *kCopyRefused = "refused ",
                     *kCopyMounted = "refused mounted";

constexpr const char *kAvb = "avb ", *kAvbForm = "avb form relock ", *kAvbNoAnchor = "avb anchor none",
                     *kAvbModel = "avb model ", *kAvbVbmeta = "avb vbmeta ", *kAvbKernel = "avb kernel ",
                     *kAvbZero = "avb zero ", *kAvbVendor = "avb vendor ", *kAvbOk = "ok";

constexpr const char *kInstallFile = "funeos.install", *kHold = "hold", *kFinishing = "finishing", *kExit = "exit";
constexpr const char* kPickRun = "run ";

inline std::string ab_error(const char* why) { return std::string(kRefill) + kAbData + ": " + why; }
inline std::string refused(const char* form) { return std::string(form) + kRefused; }
inline std::string refill_refused() { return kRefill + refused(kArm); }
inline std::string armed(const std::string& version, uint32_t seq)
{
    return std::string(kArmed) + " " + version + " " + std::to_string(seq);
}

inline std::string avb_model(const std::string& id, const std::string& slot)
{
    return kAvbModel + id + " slot " + slot;
}

inline bool own_slot(const std::string& line)
{
    return line.rfind(kSlot, 0) == 0 && line.find(std::string(" ") + kOwn + " ") != std::string::npos;
}

inline bool final_refusal(const std::string& why)
{
    for (const char* p : kFinal)
        if (why.rfind(p, 0) == 0)
            return true;
    return false;
}

}
