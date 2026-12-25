#pragma once
#include <atomic>
#include <string>

namespace fd {

class Arena;
enum class CoverCode;

constexpr int kBootLogoQuality = 90;
constexpr long kOwnLogoBytes = 692224;
enum BootWord { kBootFune, kBootPicture, kBootOriginal };

struct BootLogoState {
    bool valid = false, present = false;
};

struct BootLogoMade {
    CoverCode code{};
    std::string why;
    bool written = false;
};

struct BootLogoFix {
    int word = kBootFune;
    bool clear = false, toast = false;
};

BootLogoMade bootlogo_convert(int fd, const std::string& dir, int w, int h, Arena& arena,
                              const std::atomic<bool>* stop);
bool bootlogo_keep(const std::string& dir);
void bootlogo_drop(const std::string& dir);
void bootlogo_clear(const std::string& dir);
BootLogoState bootlogo_state(const std::string& dir);
BootLogoFix bootlogo_reconcile(int word, const BootLogoState& st);
const char* bootlogo_reason(CoverCode c);

}
