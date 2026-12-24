#include "uaclink.h"

#include <cstdio>
#include <unistd.h>

#include "../audio/src/engine.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../ui/player.h"

namespace fd {

namespace {

constexpr int kPrebufferMs = 100, kBandMs = 30;

}

void UacLink::clamp(int64_t now)
{
    if (player_ && player_->volume() > kUsbFirstVolume)
        player_->set_volume(kUsbFirstVolume, now);
}

void UacLink::tick(bool audio, bool configured, int64_t now)
{
    if (audio && !was_audio_) {
        clamp(now);
        clamp_ = true;
    }
    if (configured && !was_conf_)
        clamp_ = true;
    was_audio_ = audio;
    was_conf_ = configured;
    relay_.set_host(configured);
    if (audio && eng_ && !relay_.running()) {
        relay_.set_ring([e = eng_] { return e->live_queued(); }, kPrebufferMs + kBandMs);
        if (relay_.start())
            log_event("funeos: usb audio relay on\n");
    } else if (!audio && relay_.running()) {
        relay_.stop();
        if (live_)
            eng_->live_end(token_);
        live_ = false;
        log_event("funeos: usb audio relay off\n");
    }
    if (!live_)
        return;
    uint32_t why = eng_->loss_word() & 0xff;
    if ((why == fa::LostStuck || why == fa::LostOpen) && eng_->loss_token() == token_ && eng_->live_owner() == token_) {
        eng_->live_end(token_);
        live_ = false;
        printf("funeos: usb audio live end, %s\n", why == fa::LostStuck ? "output stuck" : "output open failed");
    }
}

void UacLink::on_event(int64_t now)
{
    UacEvent u;
    while (relay_.take(u)) {
        if (u.type == UacEvent::End) {
            live_ = false;
            continue;
        }
        uint32_t owner = eng_ ? eng_->live_owner() : 0;
        bool other = owner && owner != token_;
        if (!relay_.running() || !eng_ || other) {
            if (other)
                log_event("funeos: usb audio stream deferred, another live stream plays\n");
            ::close(u.fd);
            continue;
        }
        if (clamp_) {
            clamp(now);
            clamp_ = false;
        }
        if (player_) {
            player_->yield_to_live();
            player_->line_live();
        }
        token_ = eng_->live(u.fd, fa::PcmFormat{u.rate, 2, 4, 32, 0}, fa::LiveParams{kPrebufferMs, kBandMs, true, 60});
        live_ = true;
        rate_ = u.rate;
        log_event("funeos: usb audio live %u Hz\n", u.rate);
    }
}

}
