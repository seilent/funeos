#pragma once
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include "../board/board.h"

namespace fd {

struct PanelGains {
    int red = 1000, green = 1000, blue = 1000;
    bool operator==(const PanelGains& o) const { return red == o.red && green == o.green && blue == o.blue; }
    bool operator!=(const PanelGains& o) const { return !(*this == o); }
};

constexpr PanelGains kPanelGainsIdentity{1000, 1000, 1000};

std::string panel_gamma_write(const char* dev, const PanelGains& gains);
bool panel_gains(const std::string& s, PanelGains& gains);

class PanelGamma {
public:
    ~PanelGamma();
    bool open(const char* dev, const std::string& mark);
    void set(const PanelGains& gains);
    void user(const PanelGains& gains);
    void dev(const std::string& path);
    void stop();

private:
    struct Shared {
        std::string dev, mark;
        std::mutex mu;
        std::condition_variable cv;
        PanelGains want{}, written{};
        bool pending = false, known = false, quit = false, busy = false, marked = false;
    };
    static void run(std::shared_ptr<Shared> s);
    void apply();

    std::shared_ptr<Shared> s_;
    std::thread th_;
    PanelGains dev_, user_;
    bool dev_on_ = false, touched_ = false;
};

struct NoPanelGamma {
    bool open(const char*, const std::string&) { return false; }
    void set(const PanelGains&) {}
    void user(const PanelGains&) {}
    void dev(const std::string&) {}
    void stop() {}
};

constexpr bool kPanelGammaOn = *board::kPanelGamma != '\0';
using Gamma = std::conditional_t<kPanelGammaOn, PanelGamma, NoPanelGamma>;

}
