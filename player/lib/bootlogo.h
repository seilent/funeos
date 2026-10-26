#pragma once
#include <atomic>
#include <string>

namespace fd {

class Arena;
enum class CoverCode;

constexpr int kBootLogoQuality = 90;
constexpr const char* kBootLogoStock = "/etc/funeos/logo-stock.jpeg";
enum BootWord { kBootFune, kBootStock, kBootPicture };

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
bool bootlogo_stock(const std::string& dir, const std::string& src = kBootLogoStock);
void bootlogo_clear(const std::string& dir);
BootLogoState bootlogo_state(const std::string& dir);
BootLogoFix bootlogo_reconcile(int word, const BootLogoState& st);
const char* bootlogo_reason(CoverCode c);

}
