#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../board/board.h"

using namespace fd;

namespace {

const char* name(board::Gadget v)
{
    switch (v) {
    case board::Gadget::AndroidUsb:
        return "AndroidUsb";
    case board::Gadget::Configfs:
        return "Configfs";
    }
    return nullptr;
}

const char* name(board::UpdateKind v)
{
    switch (v) {
    case board::UpdateKind::Ap80Iso:
        return "Ap80Iso";
    case board::UpdateKind::V1Ota:
        return "V1Ota";
    case board::UpdateKind::A105Ab:
        return "A105Ab";
    case board::UpdateKind::None:
        return "None";
    }
    return nullptr;
}

const char* name(board::JackKind v)
{
    switch (v) {
    case board::JackKind::None:
        return "None";
    case board::JackKind::Switch:
        return "Switch";
    case board::JackKind::Extcon:
        return "Extcon";
    }
    return nullptr;
}

const char* name(board::LedKind v)
{
    switch (v) {
    case board::LedKind::Pattern:
        return "Pattern";
    case board::LedKind::Pwm2:
        return "Pwm2";
    }
    return nullptr;
}

[[noreturn]] void fail(const char* key, const char* why)
{
    fprintf(stderr, "funeos-facts: %s %s\n", key, why);
    exit(1);
}

void text(const char* key, const char* v)
{
    if (!v)
        fail(key, "has a value with no name");
    if (strchr(v, '\n'))
        fail(key, "holds a newline");
    printf("%s=%s\n", key, v);
}

void num(const char* key, long long v)
{
    printf("%s=%lld\n", key, v);
}

void flag(const char* key, bool v)
{
    printf("%s=%d\n", key, v ? 1 : 0);
}

template <size_t N> void list(const char* key, const char* const (&v)[N])
{
    std::string s;
    for (size_t i = 0; i < N; i++) {
        if (strchr(v[i], ','))
            fail(key, "holds a comma");
        if (i)
            s += ',';
        s += v[i];
    }
    text(key, s.c_str());
}

}

int main(int argc, char**)
{
    if (argc != 1) {
        fprintf(stderr, "usage: funeos-facts\n");
        return 2;
    }
    text("kName", board::kName);
    num("kScreenW", board::kScreenW);
    num("kScreenH", board::kScreenH);
    text("kMount", board::kMount);
    num("kMtpId", board::kMtpId);
    text("kVfatData", board::kVfatData);
    text("kCardGroup", board::kCardGroup);
    num("kPcmRateMin", board::kPcmRateMin);
    text("kBacklight", board::kBacklight);
    text("kGadget", name(board::kGadget));
    text("kGadgetPath", board::kGadgetPath);
    text("kCardHost", board::kCardHost);
    text("kUpdateKind", name(board::kUpdateKind));
    text("kUpdateFile", board::kUpdateFile);
    list("kRecoveryNames", board::kRecoveryNames);
    flag("kLateStage", board::kLateStage);
    flag("kCpuBoost", board::kCpuBoost);
    flag("kUiRt", board::kUiRt);
    text("kJackKind", name(board::kJackKind));
    num("kMem.prefetch", static_cast<long long>(board::kMem.prefetch));
    flag("kHosted", board::kHosted);
    flag("kHasWifi", board::kHasWifi);
    text("kLedKind", name(board::kLedKind));
    flag("kAdbToggle", board::kAdbToggle);
    text("kAdbScript", board::kAdbScript);
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}
