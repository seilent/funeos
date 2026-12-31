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
constexpr int kUsbFirstVolume = board::kVolumeCurve ? percent_volume(1) : 60;

}

void UacLink::clamp(int64_t now)
{
    if (player_ && player_->volume() > kUsbFirstVolume)
        player_->set_volume(kUsbFirstVolume, now);
}

void UacLink::tick(bool audio, bool configured, int64_t now)
{
    if (board::kDacBridge) {
        if (audio && !was_audio_)
            clamp(now);
        was_audio_ = audio;
        return;
    }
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
    } else if (!audio) {
        stop();
    }
    if (!live_)
        return;
    uint32_t w = eng_->loss_word(), why = w & 0xff;
    bool ours = eng_->loss_token() == token_ && eng_->live_owner() == token_;
    if (board::kPcmNeedsJack && ours && w != jack_word_ && (why == fa::LostJackOut || why == fa::LostJackUnknown)) {
        jack_word_ = w;
        parked_ = true;
        if (player_)
            player_->say_jack_out();
        log_event("funeos: usb audio waits for the jack, %s\n", fa::lost_why_name(why));
    }
    parked_ = parked_ && ours && w == jack_word_;
    if (parked_ && !configured) {
        parked_ = live_ = false;
        eng_->live_end(token_);
        log_event("funeos: usb audio ends, no jack and no computer\n");
        return;
    }
    if (parked_ && (eng_->jack_in() || !eng_->next_dac()) && !(player_ && player_->live_taken(token_))) {
        parked_ = false;
        log_event("funeos: usb audio goes on, %s\n", eng_->next_dac() ? "jack in" : "bluetooth output");
        eng_->resume();
    }
    if ((why == fa::LostStuck || why == fa::LostOpen) && ours) {
        eng_->live_end(token_);
        live_ = false;
        printf("funeos: usb audio live end, %s\n", why == fa::LostStuck ? "output stuck" : "output open failed");
    }
}

void UacLink::stop()
{
    if (!relay_.running())
        return;
    relay_.stop();
    if (live_)
        eng_->live_end(token_);
    live_ = false;
    log_event("funeos: usb audio relay off\n");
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
