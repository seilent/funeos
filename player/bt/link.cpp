#include "link.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <sys/socket.h>
#include <unistd.h>

#include "../core/input.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../ui/btstate.h"
#include "../ui/player.h"
#include "bt.h"

namespace fd {

namespace {

const char* loop_status(fa::Repeat r)
{
    return r == fa::Repeat::All ? "Playlist" : r == fa::Repeat::One ? "Track" : "None";
}

std::string bt_artist(const TrackView& v)
{
    if (!v.artist.empty())
        return v.artist;
    std::string a;
    for (const std::string& s : v.artists)
        a += (a.empty() ? "" : ", ") + s;
    return a;
}

fa::PipeCodec pipe_codec_of(const std::string& name)
{
    if (name == "SBC")
        return fa::PipeCodec::Sbc;
    if (name == "AAC")
        return fa::PipeCodec::Aac;
    if (name == "aptX")
        return fa::PipeCodec::Aptx;
    if (name == "aptX-HD")
        return fa::PipeCodec::AptxHd;
    return fa::PipeCodec::Ldac;
}

}

fa::PcmFormat BtLink::pcm_format(uint32_t code, uint32_t rate, uint32_t channels)
{
    return fa::PcmFormat{rate, uint8_t(channels), uint8_t((code >> 8) & 0x3f), uint8_t(code & 0xff), 0};
}

bool BtLink::pipe_format(uint32_t code, fa::PipeFormat& out)
{
    if (code == 0x8210)
        out = fa::PipeFormat::S16;
    else if (code == 0x8418)
        out = fa::PipeFormat::S24_4;
    else if (code == 0x8420)
        out = fa::PipeFormat::S32_4;
    else
        return false;
    return true;
}

int32_t BtLink::gain_q29(int n)
{
    int steps = fa::kMaxVolume - std::clamp(n, 0, fa::kMaxVolume);
    return int32_t(std::lround(std::pow(10.0, steps / -40.0) * (1 << 29)));
}

bool BtLink::headset_absolute() const
{
    std::string path = src_path_.empty() ? reattach_path_ : src_path_;
    for (auto& c : m_.pcms)
        if (c.path == path)
            for (auto& d : m_.devices)
                if (d.path == c.device)
                    return d.absolute;
    for (auto& d : m_.devices)
        if (d.connected && m_.role == BtRole::Headphones)
            return d.absolute;
    return false;
}

int32_t BtLink::gain(int64_t now) const
{
    int n = player_ ? player_->volume() : 0;
    if (route_wait_ >= 0 || volume_percent(n) <= 0)
        return 0;
    if (!headset_absolute())
        return gain_q29(n);
    std::string path = src_path_.empty() ? reattach_path_ : src_path_;
    bool ready = false;
    for (auto& c : m_.pcms)
        ready = ready || (c.path == path && c.volume_ready);
    if (abs_pending_ || (abs_hold_until_ >= 0 && now < abs_hold_until_))
        return gain_q29(std::min(n, fa::kMaxVolume - kBtAbsHoldSteps));
    return ready ? (1 << 29) : gain_q29(n);
}

void BtLink::full_range()
{
    if (player_)
        player_->set_full_range(sending() || reattach_until_ >= 0, reattach_until_ >= 0);
}

void BtLink::hold_output(int64_t now, const char* why)
{
    log_event("funeos: bluetooth hold at %lld ms, %s, N %d\n", (long long)now, why, player_ ? player_->volume() : -1);
    reattach_path_ = src_path_;
    src_path_.clear();
    route_wait_ = -1;
    drop_kept();
    hold_at_ = now;
    reattach_until_ = now + (m_.switching && !m_.role_switch ? kBtSwitchHoldMs : kBtReattachMs);
    held_ = true;
    if (engine_)
        engine_->hold_output(true, fa::Hold::Link);
    if (pipe_)
        pipe_->detach();
}

void BtLink::route(bool alt, int64_t now, const char* why)
{
    if (!route_ || !engine_ || (alt && !(pipe_ && pipe_->ready())))
        return;
    int was = player_ ? player_->volume() : -1;
    int bt = alt && player_ ? bt_level() : -1;
    if (!alt && player_) {
        int raise = std::max(0, full_scale_n(player_->full_scale()) - full_scale_n(jack_fs_));
        int jack = jack_n_ < 0 ? fa::kSafeVolume : std::max(0, jack_n_ - raise);
        player_->set_volume(std::min({player_->volume(), player_->volume_cap(), jack}), now, true);
    }
    log_event("funeos: bluetooth route %s at %lld ms, %s, N %d to %d, jack %d, cap %d, %s\n", alt ? "headset" : "jack",
              (long long)now, why, was, player_ ? player_->volume() : -1, jack_n_, player_ ? player_->volume_cap() : -1,
              player_ && player_->playing() ? "playing" : "paused");
    route_->use_alt(alt);
    if (!alt && player_)
        player_->line_pause();
    if (!player_ || !player_->set_dop(!alt))
        engine_->reroute();
    if (bt >= 0) {
        player_->set_volume(bt, now);
        back_n_ = -1;
    }
}

void BtLink::attach_route(int64_t now, const char* why)
{
    route_wait_ = -1;
    if (kept_.pcm >= 0) {
        pipe_->attach(kept_);
        kept_ = fa::PipeTarget{};
    }
    if (why)
        route(true, now, why);
    if (held_) {
        held_ = false;
        engine_->hold_output(false, fa::Hold::Link);
        if ((player_ && player_->playing()) || engine_->live_owner())
            output_back();
    }
}

void BtLink::output_back()
{
    if (player_)
        player_->output_back();
    else
        engine_->resume();
}

void BtLink::drop_kept()
{
    if (kept_.pcm >= 0)
        ::close(kept_.pcm);
    if (kept_.ctl >= 0)
        ::close(kept_.ctl);
    kept_ = fa::PipeTarget{};
}

void BtLink::drop_wait()
{
    route_wait_ = -1;
    drop_kept();
    if (held_) {
        held_ = false;
        if (engine_)
            engine_->hold_output(false, fa::Hold::Link);
        if (engine_ && ((player_ && player_->playing()) || engine_->live_owner()))
            output_back();
        else if (player_)
            player_->pause();
    }
}

std::string BtLink::pcm_address(const std::string& path) const
{
    for (const BtPcm& c : m_.pcms)
        if (c.path == path)
            for (const BtDevice& d : m_.devices)
                if (d.path == c.device)
                    return d.address;
    return "";
}

void BtLink::route_back(int64_t now, const char* why, bool quiet)
{
    reattach_path_.clear();
    reattach_until_ = -1;
    if (src_path_.empty())
        return;
    if (player_)
        back_n_ = bt_level();
    src_path_.clear();
    bool live = engine_ && engine_->live_owner() && !(player_ && player_->playing());
    if (player_ && !quiet)
        player_->pause();
    full_range();
    route(false, now, why);
    held_ = false;
    if (engine_) {
        engine_->hold_output(false, fa::Hold::Link);
        if (live)
            engine_->resume();
    }
    if (pipe_)
        pipe_->detach();
    if (!quiet)
        printf("funeos: bluetooth sink lost, output back to headphones\n");
}

void BtLink::end_live(bool pause_phone, const char* why, int64_t now, bool reopen, bool loud)
{
    if (live_path_.empty())
        return;
    if (loud)
        printf("funeos: bluetooth receive end at %lld ms, %s\n", (long long)now, why);
    else
        log_event("funeos: bluetooth receive end at %lld ms, %s\n", (long long)now, why);
    BtCommand c;
    if (pause_phone) {
        c.type = BtCommand::Player;
        c.value = "Pause";
        bt_->post(c);
        paused_at_ = now;
    }
    c.type = BtCommand::Release;
    c.path = live_path_;
    c.reopen = reopen;
    bt_->post(c);
    if (live_ctl_ >= 0)
        ::close(live_ctl_);
    live_ctl_ = -1;
    live_path_.clear();
    sent_delay_ = UINT32_MAX;
    gap_at_ = -1;
    jack_park_ = -1;
}

void BtLink::shut_live(int64_t now)
{
    bool shut = engine_->live_shut(live_token_);
    if (shut == live_shut_ || live_ctl_ < 0)
        return;
    live_shut_ = shut;
    char buf[64];
    while (::recv(live_ctl_, buf, sizeof buf, MSG_DONTWAIT) > 0) {
    }
    const char* c = shut ? "Pause" : "Resume";
    if (::send(live_ctl_, c, strlen(c), MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
        printf("funeos: bluetooth receive %s at %lld ms not sent: %s\n", c, (long long)now, strerror(errno));
    else
        log_event("funeos: bluetooth receive %s at %lld ms\n",
                  shut ? "held, the track cannot be mixed" : "on again", (long long)now);
}

bool BtLink::pcm_running(const std::string& path) const
{
    for (auto& c : m_.pcms)
        if (c.path == path)
            return c.running;
    return false;
}

bool BtLink::src_pcm(const std::string& path) const
{
    for (auto& c : m_.pcms)
        if (c.path == path)
            return c.transport == "A2DP-source";
    return false;
}

int BtLink::reopens_in(const std::string& path, int64_t now)
{
    int n = 0;
    for (size_t i = 0; i < reopens_.size();)
        if (now - reopens_[i].second >= kBtReopenWindowMs)
            reopens_.erase(reopens_.begin() + long(i));
        else
            n += reopens_[i++].first == path;
    return n;
}

std::string BtLink::phone_of(const std::string& path) const
{
    for (auto& c : m_.pcms)
        if (c.path == path && !c.device.empty())
            return c.device;
    return path;
}

std::string BtLink::status_of(const std::string& phone) const
{
    std::string addressed;
    for (auto& d : m_.devices)
        if (d.path == phone)
            addressed = d.player;
    for (auto& pl : m_.players)
        if (pl.device == phone && pl.path == addressed)
            return pl.status;
    return "";
}

void BtLink::engine_ended(int64_t now, const char* trigger)
{
    std::string phone = phone_of(live_path_);
    std::string addressed;
    for (auto& d : m_.devices)
        if (d.path == phone)
            addressed = d.player;
    bool playing = false;
    for (auto& p : m_.players)
        playing = playing || (p.device == phone && p.path == addressed && p.status == "playing");
    bool taken = (player_ && player_->live_taken(live_token_)) || engine_->live_owner() != 0;
    bool running = pcm_running(live_path_);
    if (!m_.live || taken || !(running || playing)) {
        std::string path = live_path_;
        end_live(true, "engine ended the stream (eof or another source)", now);
        if (own_first_ && m_.live && taken && running) {
            refused_ = path;
            own_kept_ = true;
        }
        return;
    }
    char why[128];
    int n = reopens_in(phone, now);
    if (n >= kBtReopens) {
        snprintf(why, sizeof why, "engine ended the stream, reopen limit, %s, pcm running %d, phone playing %d",
                 trigger, running, playing);
        end_live(true, why, now, false, true);
        return;
    }
    reopens_.emplace_back(phone, now);
    reopen_path_ = live_path_;
    retries_ = 0;
    retry_at_ = -1;
    snprintf(why, sizeof why, "engine ended the stream, reopen, %s, pcm running %d, phone playing %d", trigger, running,
             playing);
    end_live(false, why, now, true, true);
}

void BtLink::stream_stopped(int64_t now, bool played)
{
    stopped_path_.clear();
    int n = played ? 0 : reopens_in(src_path_, now);
    BtCommand c;
    c.type = BtCommand::Release;
    c.path = src_path_;
    c.reopen = n < kBtReopens;
    c.spent = !c.reopen;
    printf("funeos: bluetooth headset stream stopped at %lld ms, %s, %s\n", (long long)now, bt_masked(c.path).c_str(),
           c.reopen ? "reopen" : "reopen limit");
    hold_output(now, "headset stream stopped");
    if (c.reopen) {
        if (!played)
            reopens_.emplace_back(c.path, now);
        reopen_path_ = c.path;
        retries_ = 0;
        retry_at_ = -1;
    }
    bt_->post(c);
}

void BtLink::on_model(const BtModel& m, int64_t now)
{
    if (m.role != m_.role) {
        clamped_.clear();
        bt_n_ = -1;
    }
    m_ = m;
    if (reattach_until_ >= 0 && m_.switching && !m_.role_switch)
        reattach_until_ = std::max(reattach_until_, hold_at_ + kBtSwitchHoldMs);
    std::set<std::string> conn;
    for (auto& d : m_.devices)
        if (d.connected)
            conn.insert(d.path);
    bool fresh = false;
    for (auto& p : conn)
        fresh = fresh || !connected_.count(p);
    connected_ = conn;
    for (PhoneNote* n : {&lost_, &hold_}) {
        if (n->phone.empty())
            continue;
        std::string s = status_of(n->phone);
        if (s != n->status) {
            n->played = n->played || s == "playing";
            n->status = s;
            if (n->played && (s == "paused" || s == "stopped"))
                n->phone.clear();
        }
        if (!conn.count(n->phone))
            n->phone.clear();
    }
    if (!clamped_.empty() && !conn.count(clamped_)) {
        bool pcm = false;
        for (auto& c : m_.pcms)
            pcm = pcm || c.path == clamped_;
        if (!pcm) {
            clamped_.clear();
            bt_n_ = -1;
        }
    }
    pair_check(now);
    if (player_ && fresh) {
        last_volume_ = player_->volume();
        send_volume();
    }
    bool abs = headset_absolute();
    if (abs != last_absolute_) {
        last_absolute_ = abs;
        last_volume_ = last_sent_ = -1;
        abs_hold_until_ = -1;
        abs_pending_ = abs;
        abs_frames_ = pipe_ ? pipe_->frames() : 0;
    }
    for (auto& c : m_.pcms)
        if (c.path == src_path_ && c.delay != pcm_delay_ && pipe_) {
            pcm_delay_ = c.delay;
            pipe_->set_delay(c.delay);
        }
    for (auto& c : m_.pcms)
        if (c.path == src_path_ && engine_ && pipe_codec_of(c.codec) != engine_->pipe_codec()) {
            engine_->set_pipe_codec(pipe_codec_of(c.codec));
            log_event("funeos: bluetooth codec %s at %lld ms\n", c.codec.empty() ? "unknown" : c.codec.c_str(),
                      (long long)now);
        }
    for (auto it = said_.begin(); it != said_.end();)
        it = conn.count(it->first) ? std::next(it) : said_.erase(it);
    for (const std::string& p : conn) {
        std::string s = status_of(p);
        auto& said = said_[p];
        if (said.first != s)
            said = {s, now};
    }
    refused_check(now);
}

bool BtLink::own_keeps(const std::string& phone) const
{
    if (!own_first_ || !player_ || !player_->will_play() || player_->mix_scope())
        return false;
    auto it = said_.find(phone);
    return it == said_.end() || it->second.first != "playing" || it->second.second < own_at_;
}

void BtLink::refused_check(int64_t now)
{
    if (!hold_.phone.empty() || refused_.empty())
        return;
    std::string phone = phone_of(refused_);
    if (!connected_.count(phone) || !pcm_running(refused_)) {
        refused_.clear();
    } else if (own_kept_ ? !own_keeps(phone) : status_of(phone) == "playing") {
        if (live_path_.empty()) {
            log_event("funeos: bluetooth receive replay at %lld ms, %s\n", (long long)now, bt_masked(refused_).c_str());
            BtCommand c;
            c.type = BtCommand::Ready;
            c.path = refused_;
            bt_->post(c);
        }
        refused_.clear();
    }
}

void BtLink::on_event(BtEvent& e, int64_t now)
{
    BtCommand c;
    switch (e.type) {
    case BtEvent::Ready:
        if (!engine_)
            break;
        if (e.sink && !hold_.phone.empty() && phone_of(e.path) == hold_.phone) {
            log_event("funeos: bluetooth receive refused at %lld ms, %s, output held\n", (long long)now,
                      bt_masked(e.path).c_str());
            refused_ = e.path;
            own_kept_ = false;
            break;
        }
        if (e.sink && own_keeps(phone_of(e.path))) {
            log_event("funeos: bluetooth receive waits at %lld ms, %s, own music plays\n", (long long)now,
                      bt_masked(e.path).c_str());
            refused_ = e.path;
            own_kept_ = true;
            break;
        }
        if (e.path == refused_)
            refused_.clear();
        if (e.sink && player_ && !player_->mix_scope())
            player_->yield_to_live();
        if (!e.sink && wired_) {
            skipped_path_ = e.path;
            break;
        }
        if (player_) {
            first_audio(e.path, now);
            last_volume_ = player_->volume();
            send_volume();
        }
        c.type = BtCommand::Open;
        c.path = e.path;
        bt_->post(c);
        break;
    case BtEvent::Opened:
        if (e.sink && engine_) {
            if (!live_path_.empty() && live_path_ != e.path)
                end_live(false, "another phone opened", now);
            if (live_ctl_ >= 0)
                ::close(live_ctl_);
            live_ctl_ = e.ctl_fd;
            live_path_ = e.path;
            live_rate_ = e.rate;
            live_format_ = e.format;
            live_seen_ = live_shut_ = false;
            gap_at_ = now + kBtGapWindowMs;
            gaps_ = gap_ms_ = gap_max_ = 0;
            if (e.path == reopen_path_) {
                reopen_path_.clear();
                retry_at_ = -1;
            }
            update_audio(now);
            fa::LiveParams lp = kReceiverLive;
            if (live_rate_)
                send_delay(fa::live_plan(live_rate_, fa::live_at(lp, live_rate_, lp.period), fa::live_sink_frames(lp)));
            if (player_)
                player_->line_live();
            live_lane_ = player_ && player_->mix_scope();
            live_token_ = engine_->live(e.pcm_fd, pcm_format(e.format, e.rate, e.channels), lp, live_lane_);
            last_volume_ = last_sent_ = -1;
            log_event("funeos: bluetooth receive %s, format 0x%04x, %u Hz at %lld ms\n", bt_masked(e.path).c_str(),
                      e.format, e.rate, (long long)now);
            break;
        }
        if (!e.sink && e.path == reopen_path_) {
            reopen_path_.clear();
            retry_at_ = -1;
        }
        if (!e.sink && wired_) {
            c.type = BtCommand::Release;
            c.path = e.path;
            bt_->post(c);
            skipped_path_ = e.path;
            ::close(e.pcm_fd);
            ::close(e.ctl_fd);
            break;
        }
        if (!e.sink && engine_ && route_ && pipe_ && pipe_->ready()) {
            fa::PipeFormat f;
            if (pipe_format(e.format, f)) {
                bool again = e.path == reattach_path_ && route_->alt();
                stale_loss_ = !held_ && !src_path_.empty() && pipe_->lost();
                std::string old = src_path_.empty() ? reattach_path_ : src_path_;
                bool swap = !old.empty() && old != e.path;
                if (swap) {
                    log_event("funeos: bluetooth send %s released at %lld ms, %s opened\n", bt_masked(old).c_str(),
                              (long long)now, bt_masked(e.path).c_str());
                    c.type = BtCommand::Release;
                    c.path = old;
                    bt_->post(c);
                }
                src_path_ = e.path;
                src_device_ = phone_of(e.path);
                reattach_path_.clear();
                reattach_until_ = -1;
                full_range();
                pair_check(now);
                update_audio(now);
                pipe_->set_gain(again ? gain(now) : 0);
                pipe_->set_delay(pcm_delay_ = 0);
                std::string codec;
                for (auto& p : m_.pcms)
                    if (p.path == e.path)
                        codec = p.codec;
                engine_->set_pipe_codec(pipe_codec_of(codec));
                fa::PipeTarget t{e.pcm_fd, e.ctl_fd, e.rate, f};
                if (player_)
                    player_->set_eq_link(e.rate);
                bool wait = !again && player_ && !player_->eq_ready_for(int(fa::EqOut::Pipe), pcm_address(e.path));
                drop_kept();
                if (wait && route_->alt() && !held_) {
                    held_ = true;
                    engine_->hold_output(true, fa::Hold::Link);
                    if (swap)
                        pipe_->detach();
                    kept_ = t;
                } else {
                    pipe_->attach(t);
                }
                if (wait)
                    route_wait_ = now;
                else if (!again)
                    attach_route(now, "headset attached");
                else
                    attach_route(now, nullptr);
                pipe_->set_gain(gain(now));
                last_volume_ = last_sent_ = -1;
                log_event("funeos: bluetooth send %s, %s format 0x%04x, %u Hz%s\n", bt_masked(e.path).c_str(),
                          codec.empty() ? "unknown codec" : codec.c_str(), e.format, e.rate,
                          again ? ", reattached" : "");
                break;
            }
        }
        ::close(e.pcm_fd);
        ::close(e.ctl_fd);
        break;
    case BtEvent::OpenFailed:
        if (e.path == reopen_path_ && e.value == "org.freedesktop.DBus.Error.LimitsExceeded" &&
            retries_ < int(std::size(kBtBusyRetryMs))) {
            retry_at_ = now + kBtBusyRetryMs[retries_++];
            log_event("funeos: bluetooth open busy at %lld ms, %s, retry at %lld ms\n", (long long)now,
                      bt_masked(e.path).c_str(), (long long)retry_at_);
            break;
        }
        printf("funeos: bluetooth open failed at %lld ms, %s: %s\n", (long long)now, bt_masked(e.path).c_str(),
               e.value.c_str());
        if (e.path == reopen_path_) {
            reopen_path_.clear();
            retry_at_ = -1;
            if (!src_pcm(e.path)) {
                c.type = BtCommand::Player;
                c.value = "Pause";
                bt_->post(c);
                paused_at_ = now;
                c = BtCommand();
            }
            c.type = BtCommand::Release;
            c.path = e.path;
            bt_->post(c);
        }
        break;
    case BtEvent::Removed:
        if (e.path == pair_ && !e.keyless)
            pair_.clear();
        if (e.path == src_device_ && !e.keyless)
            src_device_.clear();
        break;
    case BtEvent::Closed:
        if (e.path == live_path_) {
            if (engine_)
                engine_->live_end(live_token_);
            end_live(false, e.value.empty() ? "closed" : e.value.c_str(), now);
        } else if (!m_.up && !m_.switching && (e.path == src_path_ || e.path == reattach_path_)) {
            src_path_ = e.path;
            route_back(now, e.value.empty() ? "pcm closed" : e.value.c_str());
        } else if (e.path == src_path_ && e.value == "pcm stopped") {
            if ((player_ && player_->playing()) || (engine_ && engine_->live_owner())) {
                stream_stopped(now, false);
            } else {
                stopped_path_ = e.path;
                log_event("funeos: bluetooth headset stream stopped at %lld ms, %s, paused, reopen at play\n",
                          (long long)now, bt_masked(e.path).c_str());
            }
        } else if (e.path == src_path_) {
            hold_output(now, e.value.empty() ? "pcm closed" : e.value.c_str());
        }
        break;
    case BtEvent::Volume:
        if (!e.sink && !pair_.empty() && phone_of(e.path) != pair_) {
            if (player_)
                player_->keep_headset(e.volume, bt_address(phone_of(e.path)));
            last_sent_ = -1;
            e.waits = true;
            break;
        }
        if (!e.sink && player_ && route_ && !route_->alt() && (bt_audio() || back_n_ >= 0)) {
            back_n_ = last_sent_ = e.volume;
            if (!clamped_.empty())
                bt_n_ = back_n_;
            last_num_ = peer_number();
            if (!bt_audio())
                player_->set_headset_volume(e.volume, bt_address(pair_));
            break;
        }
        if (!bt_audio() && !(e.sink && player_ && (two_levels() || !player_->playing()) &&
                             e.volume < (board::kVolumeCurve ? level_number() : level())))
            break;
        if (player_) {
            if (e.sink && two_levels())
                player_->set_phone_number(e.volume, now);
            else if (e.sink && board::kVolumeCurve)
                player_->set_number(e.volume, now);
            else if (!player_->volume_fixed())
                player_->set_volume(e.volume, now);
            last_volume_ = player_->volume();
            last_sent_ = level();
            last_num_ = level_number();
            if (!clamped_.empty())
                bt_n_ = last_sent_;
        }
        break;
    case BtEvent::Remote:
        if (!player_)
            break;
        if (blocked_) {
            log_event("funeos: bluetooth remote %s dropped, usb dac\n", e.value.c_str());
            break;
        }
        if ((e.value == "Play" || e.value == "PlayPause") && phone_active() &&
            !(player_->mix_scope() && player_->playing()))
            break;
        if (e.value == "Play")
            player_->resume();
        else if (e.value == "Pause" || e.value == "Stop")
            player_->pause();
        else if (e.value == "PlayPause")
            player_->toggle();
        else if (e.value == "Next")
            player_->next();
        else if (e.value == "Previous")
            player_->prev();
        else if (e.value == "LoopStatus Track" || e.value == "LoopStatus Playlist" || e.value == "LoopStatus None")
            player_->set_repeat(e.value == "LoopStatus Track"      ? fa::Repeat::One
                                : e.value == "LoopStatus Playlist" ? fa::Repeat::All
                                                                   : fa::Repeat::Off);
        else if (e.value == "Shuffle true" || e.value == "Shuffle false")
            player_->set_shuffle(e.value == "Shuffle true");
        break;
    default:
        break;
    }
}

bool BtLink::bt_audio() const { return receiving() || sending() || reattach_until_ >= 0; }

std::string BtLink::clamp_key(const std::string& path) const
{
    for (auto& c : m_.pcms)
        if (c.path == path && !c.device.empty())
            return c.device;
    return path;
}

void BtLink::first_audio(const std::string& path, int64_t now)
{
    if (!player_)
        return;
    std::string key = clamp_key(path);
    if (key == clamped_ || path == clamped_) {
        if (bt_n_ < 0)
            return;
        if (level() > bt_n_) {
            if (two_levels())
                player_->set_phone_volume(bt_n_, now);
            else
                player_->set_volume(bt_n_, now);
        }
    }
    clamped_ = key;
    bt_n_ = bt_level();
}

bool BtLink::two_levels() const { return player_ && player_->mix_scope() && m_.role == BtRole::Receiver; }

int BtLink::level() const { return two_levels() ? player_->phone_level() : player_->volume(); }

int BtLink::level_number() const { return two_levels() ? player_->phone_number() : player_->shown_percent(); }

int BtLink::bt_level() const
{
    if (m_.role != BtRole::Headphones || (route_ && route_->alt()))
        return level();
    return back_n_ >= 0 ? back_n_ : player_->headset_start(bt_address(pair_));
}

std::string BtLink::pair() const
{
    if (m_.role != BtRole::Headphones)
        return "";
    if (!src_path_.empty() || !reattach_path_.empty())
        return src_device_;
    for (auto& c : m_.pcms)
        if (c.transport == "A2DP-source" && !c.stray && !c.device.empty())
            return c.device;
    return "";
}

void BtLink::pair_check(int64_t now)
{
    std::string p = pair();
    if (!player_ || player_->hosted_volume() || p == pair_ || bt_address(p).empty())
        return;
    pair_ = p;
    last_sent_ = -1;
    int n = player_->headset_start(bt_address(p));
    log_event("funeos: bluetooth headphones %s start at N %d\n", bt_masked(bt_address(p)).c_str(), n);
    clamped_.clear();
    bt_n_ = -1;
    if (route_ && route_->alt())
        player_->set_volume(n, now);
    else
        back_n_ = n;
}

int BtLink::peer_volume() const
{
    int v = bt_level();
    return bt_audio() || bt_n_ < 0 || clamped_.empty() ? v : std::min(v, bt_n_);
}

int BtLink::peer_number() const
{
    int v = peer_volume();
    return v == level() ? level_number() : scale_p(v, player_->volume_cap());
}

void BtLink::send_volume()
{
    last_sent_ = peer_volume();
    last_num_ = peer_number();
    BtCommand c;
    c.type = BtCommand::Volume;
    c.path = m_.role == BtRole::Headphones ? pair_ : "";
    c.n = last_sent_;
    c.num = last_num_;
    c.cap = sent_cap_ = player_->volume_cap();
    bt_->post(c);
}

void BtLink::send_delay(uint32_t frames)
{
    sent_delay_ = uint32_t(uint64_t(frames) * 10000 / live_rate_);
    BtCommand c;
    c.type = BtCommand::ClientDelay;
    c.path = live_path_;
    c.n = int(sent_delay_);
    bt_->post(c);
}

void BtLink::update_audio(int64_t now)
{
    if (!player_)
        return;
    bool bt = bt_audio();
    if (bt && !bt_prev_)
        first_audio(!live_path_.empty() ? live_path_ : !src_path_.empty() ? src_path_ : reattach_path_, now);
    bt_prev_ = bt;
}

int64_t BtLink::next_at(int64_t now) const
{
    int64_t at = -1;
    auto take = [&](int64_t t) {
        if (t >= 0 && (at < 0 || t < at))
            at = t;
    };
    take(reattach_until_);
    take(abs_hold_until_);
    take(retry_at_);
    if (jack_park_ >= 0)
        take(jack_park_ + kBtJackParkMs);
    if (route_wait_ >= 0 && player_->eq_ready_for(int(fa::EqOut::Pipe), pcm_address(src_path_)))
        take(now);
    if (abs_pending_ && !src_path_.empty() && pipe_)
        take(now + kBtAbsPollMs);
    if (log_info_on())
        take(gap_at_);
    if (player_ && !live_path_.empty() &&
        (player_->live_delay(live_token_) != UINT32_MAX || player_->live_ended(live_token_)))
        take(now);
    if (player_ && sending() && player_->playing())
        take(check_at_);
    if (player_ && sending() && unresolved())
        take(recheck_at_);
    return at;
}

void BtLink::poll(int64_t now)
{
    if constexpr (board::kHybrid)
        if (engine_ && !live_path_.empty())
            shut_live(now);
    bool own = player_ && player_->will_play();
    if (own && !own_was_)
        own_at_ = now;
    own_was_ = own;
    if (own_kept_)
        refused_check(now);
    if (player_ && !player_->usb_out() && route_ && !route_->alt() && src_path_.empty() && reattach_until_ < 0) {
        jack_n_ = player_->volume();
        jack_fs_ = player_->full_scale();
    }
    if (uint32_t s = pipe_ ? pipe_->xruns() : 0; s != stalls_seen_) {
        if (s > stalls_seen_ && !src_path_.empty() && (stall_said_ < 0 || now - stall_said_ >= kBtStallSayMs)) {
            printf("funeos: bluetooth pipe stalled at %lld ms, bluealsad took no frames, %u pushes timed out, "
                   "pcm running %d\n",
                   (long long)now, s - stalls_logged_, pcm_running(src_path_));
            stall_said_ = stall_at_ = now;
            stall_frames_ = pipe_->frames();
            stall_count_ = s;
            stalls_logged_ = s;
        }
        stalls_seen_ = s;
    }
    if (stall_at_ >= 0 && pipe_->frames() != stall_frames_) {
        log_event("funeos: bluetooth pipe moves again at %lld ms, %lld ms after the stall line, %u more timed out\n",
                  (long long)now, (long long)(now - stall_at_), stalls_seen_ - stall_count_);
        stall_at_ = -1;
    } else if (stall_at_ >= 0 &&
               (src_path_.empty() || !((player_ && player_->playing()) || (engine_ && engine_->live_owner())))) {
        stall_at_ = -1;
    }
    if (uint32_t w = engine_ ? engine_->loss_word() : 0; w != pipe_word_) {
        pipe_word_ = w;
        if ((w & 0xff) == fa::LostPipe && !src_path_.empty() && pipe_) {
            if (!stale_loss_) {
                int n = reopens_in(src_path_, now);
                BtCommand c;
                c.type = BtCommand::Release;
                c.path = src_path_;
                c.reopen = n < kBtReopens;
                c.spent = !c.reopen;
                printf("funeos: bluetooth pipe lost at %lld ms, %s, %s\n", (long long)now, bt_masked(c.path).c_str(),
                       c.reopen ? "reopen" : "reopen limit");
                hold_output(now, "pipe lost");
                if (c.reopen)
                    reopens_.emplace_back(c.path, now);
                bt_->post(c);
            } else if ((player_ && player_->playing()) || engine_->live_owner())
                output_back();
            stale_loss_ = false;
        } else if ((engine_->live_mixed(live_token_)
                        ? (w & 0xff) != fa::LostPipe && (w & 0xff) != fa::LostWait
                        : (w & 0xff) == fa::LostStuck || (w & 0xff) == fa::LostOpen || (w & 0xff) == fa::LostAhead ||
                              (!board::kPcmNeedsJack && (w & 0xff) == fa::LostJackOut)) &&
                   !live_path_.empty() && engine_->loss_token() == live_token_) {
            const char* why = (w & 0xff) == fa::LostStuck  ? "output stuck"
                              : (w & 0xff) == fa::LostOpen ? "output open failed"
                              : (w & 0xff) == fa::LostAhead ? "output ran ahead"
                                                            : fa::lost_why_name(w & 0xff);
            std::string phone = phone_of(live_path_);
            bool spent = phone == lost_.phone;
            lost_ = PhoneNote{phone, status_of(phone), false};
            end_live(true, why, now, false, true);
            if (spent) {
                hold_ = lost_;
                printf("funeos: bluetooth receive held at %lld ms, %s again, the phone's transports refused until it "
                       "plays and pauses, or reconnects\n",
                       (long long)now, why);
            }
        } else if (board::kPcmNeedsJack && ((w & 0xff) == fa::LostJackOut || (w & 0xff) == fa::LostJackUnknown) &&
                   !live_path_.empty() && engine_->loss_token() == live_token_) {
            jack_park_ = now;
            jack_word_ = w;
            printf("funeos: bluetooth receive parked at %lld ms, %s, waits %lld ms for the jack\n", (long long)now,
                   fa::lost_why_name(w & 0xff), (long long)kBtJackParkMs);
        }
    }
    if (!live_path_.empty() && player_ && player_->lane_ended(live_token_))
        end_live(true, "output lane ended", now, false, true);
    if (!live_path_.empty() && !live_lane_ && player_ && player_->mix_scope() &&
        engine_->live_owner() == live_token_) {
        reopen_path_ = live_path_;
        retries_ = 0;
        retry_at_ = -1;
        engine_->live_end(live_token_);
        end_live(false, "mix phone audio on, reopen", now, true);
    }
    if (board::kHybrid && own && own_first_ && live_lane_ && !live_path_.empty() && !player_->mix_scope()) {
        refused_ = live_path_;
        own_kept_ = true;
        engine_->live_end(live_token_);
        end_live(true, "own music plays, not mixed", now);
    }
    if (jack_park_ >= 0 &&
        (live_path_.empty() || engine_->loss_word() != jack_word_ || engine_->live_owner() != live_token_))
        jack_park_ = -1;
    bool usb = player_ && player_->usb_out();
    if (jack_park_ >= 0 && (usb || engine_->jack_in()) && !(player_ && player_->live_taken(live_token_))) {
        jack_park_ = -1;
        log_event("funeos: bluetooth receive resumed at %lld ms, %s in\n", (long long)now, usb ? "usb dac" : "jack");
        engine_->resume();
    } else if (jack_park_ >= 0 && now - jack_park_ >= kBtJackParkMs) {
        end_live(true, "output parked with no jack", now, false, true);
    }
    if (route_wait_ >= 0 && src_path_.empty())
        drop_wait();
    if (route_wait_ >= 0 && player_->eq_ready_for(int(fa::EqOut::Pipe), pcm_address(src_path_))) {
        char why[64];
        snprintf(why, sizeof why, "headset attached, eq wait %lld ms", (long long)(now - route_wait_));
        attach_route(now, why);
    }
    if (reattach_until_ >= 0 && now >= reattach_until_) {
        src_path_ = reattach_path_;
        route_back(now, "hold window ended");
    }
    if (abs_pending_ && !src_path_.empty() && pipe_ && pipe_->frames() != abs_frames_) {
        abs_pending_ = false;
        abs_hold_until_ = now + kBtAbsHoldMs;
    }
    if (abs_hold_until_ >= 0 && now >= abs_hold_until_)
        abs_hold_until_ = -1;
    full_range();
    if (!src_path_.empty() && pipe_ && pipe_->gain() != gain(now))
        pipe_->set_gain(gain(now));
    if (!live_path_.empty() && player_) {
        uint32_t f = player_->live_delay(live_token_);
        player_->clear_live_delay();
        if (f != UINT32_MAX && engine_ && live_rate_ && uint32_t(uint64_t(f) * 10000 / live_rate_) != sent_delay_)
            send_delay(f);
    }
    auto codec = [&]() {
        for (auto& c : m_.pcms)
            if (c.path == live_path_ && !c.codec.empty())
                return c.codec.c_str();
        return "unknown codec";
    };
    fa::LiveGap g;
    while (engine_ && engine_->take_live_gap(g)) {
        uint32_t ms = uint32_t(uint64_t(g.frames) * 1000 / g.rate);
        if (live_path_.empty() || g.token != live_token_) {
            log_info("funeos: live gap %u ms, ring avg %u ms, pipe %u ms, %u Hz\n", ms,
                     uint32_t(uint64_t(g.fill) * 1000 / g.rate), uint32_t(uint64_t(g.pipe) * 1000 / g.rate), g.rate);
            continue;
        }
        gaps_++;
        gap_ms_ += ms;
        gap_max_ = std::max(gap_max_, ms);
        log_info("funeos: bluetooth receive gap %u ms at %lld ms, ring avg %u ms, pipe %u ms, %s format 0x%04x, "
                 "%u Hz\n",
                 ms, (long long)now, uint32_t(uint64_t(g.fill) * 1000 / g.rate),
                 uint32_t(uint64_t(g.pipe) * 1000 / g.rate), codec(), live_format_, g.rate);
    }
    if (gap_at_ >= 0 && now >= gap_at_) {
        if (gaps_)
            log_event("funeos: bluetooth receive gaps %u in %lld s, %u ms total, max %u ms, %s format 0x%04x, %u Hz\n",
                      gaps_, (long long)(kBtGapWindowMs / 1000), gap_ms_, gap_max_, codec(), live_format_, live_rate_);
        gaps_ = gap_ms_ = gap_max_ = 0;
        gap_at_ = now + kBtGapWindowMs;
    }
    if (!live_path_.empty() && engine_) {
        uint32_t owner = engine_->live_owner();
        bool ended = player_ && player_->live_ended(live_token_);
        if (owner == live_token_)
            live_seen_ = true;
        else if (live_seen_ || owner || ended)
            engine_ended(now, ended ? "ended" : owner ? "owner" : "dropped");
    }
    if (!stopped_path_.empty() && (stopped_path_ != src_path_ || pcm_running(stopped_path_)))
        stopped_path_.clear();
    if (!stopped_path_.empty() && ((player_ && player_->playing()) || (engine_ && engine_->live_owner())))
        stream_stopped(now, player_ && player_->playing());
    if (retry_at_ >= 0 && now >= retry_at_) {
        retry_at_ = -1;
        if ((m_.live && pcm_running(reopen_path_)) || src_pcm(reopen_path_)) {
            BtCommand c;
            c.type = BtCommand::Open;
            c.path = reopen_path_;
            bt_->post(c);
        } else {
            reopen_path_.clear();
        }
    }
    update_audio(now);
    if (!player_)
        return;
    track_state(now);
    if (route_ && route_->alt()) {
        bool known = false;
        for (auto& d : m_.devices)
            known = known || (d.path == pair_ && d.paired);
        player_->set_headset_volume(player_->volume(), known ? bt_address(pair_) : "");
    }
    if (connected_.empty()) {
        if ((m_.up && peer_volume() != last_sent_) || player_->volume_cap() != sent_cap_ ||
            (board::kVolumeCurve && peer_number() != last_num_))
            send_volume();
        return;
    }
    int v = player_->volume();
    if (bt_audio() && !clamped_.empty())
        bt_n_ = bt_level();
    if (v != last_volume_) {
        last_volume_ = v;
        if (!src_path_.empty() && pipe_)
            pipe_->set_gain(gain(now));
    }
    if (peer_volume() != last_sent_ || peer_number() != last_num_ || player_->volume_cap() != sent_cap_)
        send_volume();
}

bool BtLink::unresolved() const
{
    return remote_track(last_track_) && (sent_.title.empty() || !sent_.length_us) &&
           (last_look_ || player_->playing() || !player_->station());
}

void BtLink::track_state(int64_t now)
{
    bool playing = player_->playing(), held = player_->position_held();
    uint32_t track = player_->track(), starts = player_->starts();
    int64_t pos = std::max<int64_t>(0, player_->position_ms());
    bool moved = track != last_track_, due = now >= check_at_;
    if (moved) {
        last_track_ = track;
        play_++;
        absorb_ = starts == last_starts_;
        last_starts_ = starts;
        recheck_at_ = now + kBtRecheckMs;
    } else if (starts != last_starts_) {
        last_starts_ = starts;
        moved = !absorb_;
        play_ += moved;
        absorb_ = false;
    }
    bool edge = playing != pos_playing_ || held != pos_held_;
    if (!playing && pos_playing_ && player_->station()) {
        last_look_ = true;
        recheck_at_ = now + kBtRecheckMs;
    }
    if (!moved && (due || edge) && pos_at_ >= 0 &&
        std::abs(pos - (pos_ms_ + (pos_playing_ && !pos_held_ ? now - pos_at_ : 0))) > kBtPosSlackMs)
        seek_++;
    if (moved || due || edge || held) {
        pos_ms_ = pos;
        pos_at_ = now;
        pos_playing_ = playing;
        pos_held_ = held;
        check_at_ = now + kBtSeekCheckMs;
    }
    const char* loop = loop_status(player_->repeat());
    bool shuffle = player_->shuffle(), filled = !player_->queue().empty();
    bool can = filled || player_->build_track() != kNone, can_next = sent_.can_next;
    if (moved || due || shuffle != sent_.shuffle || sent_.loop != loop)
        can_next = player_->next_track() != kNone || player_->station_steps();
    const TrackView* v = remote_track(track) ? player_->remote().get(track) : nullptr;
    bool text = moved;
    if (!moved && unresolved() && now >= recheck_at_) {
        recheck_at_ = now + kBtRecheckMs;
        last_look_ = false;
        text = v && (v->title != sent_.title || bt_artist(*v) != sent_.artist || v->album != sent_.album ||
                     uint64_t(v->dur_ms) * 1000 != sent_.length_us || v->track_no != sent_.track_no);
    }
    text = text || (!cover_.empty() && cover_ != sent_.img);
    const char* status = playing ? "Playing" : "Paused";
    if (!text && play_ == sent_.play && seek_ == sent_.seek && sent_.status == status && held == sent_.held &&
        sent_.loop == loop && shuffle == sent_.shuffle && can == sent_.can_play && filled == sent_.can_prev &&
        can_next == sent_.can_next)
        return;
    if (text) {
        sent_.title.clear();
        sent_.artist.clear();
        sent_.album.clear();
        sent_.genre.clear();
        sent_.length_us = 0;
        sent_.track_no = 0;
        std::shared_ptr<const Snapshot> lib = player_->library();
        if (v) {
            sent_.title = v->title;
            sent_.artist = bt_artist(*v);
            sent_.album = v->album;
            sent_.length_us = uint64_t(v->dur_ms) * 1000;
            sent_.track_no = v->track_no;
        } else if (lib && track < lib->tracks()) {
            const LibTrack& t = lib->track(track);
            sent_.title = lib->str(t.title);
            sent_.artist = lib->str(t.artist);
            if (t.album < lib->albums())
                sent_.album = lib->str(lib->album(t.album).title);
            if (t.genre)
                sent_.genre = lib->str(t.genre);
            sent_.length_us = uint64_t(t.dur_ms) * 1000;
            sent_.track_no = t.track_no;
        }
        sent_.img = cover_;
    }
    sent_.status = status;
    sent_.loop = loop;
    sent_.position_us = uint64_t(pos) * 1000;
    sent_.play = play_;
    sent_.seek = seek_;
    sent_.held = held;
    sent_.shuffle = shuffle;
    sent_.can_play = sent_.can_pause = can;
    sent_.can_prev = filled;
    sent_.can_next = can_next;
    BtCommand c;
    c.type = BtCommand::Track;
    c.track = sent_;
    bt_->post(c);
}

int BtLink::tick()
{
    if (!live_path_.empty() && engine_ && live_rate_) {
        uint32_t f = engine_->live_delay(live_token_);
        int64_t d = int64_t(uint64_t(f) * 10000 / live_rate_);
        if (f != UINT32_MAX && (sent_delay_ == UINT32_MAX || std::abs(d - int64_t(sent_delay_)) >= kBtDelayStep))
            send_delay(f);
    }
    bool headset = false;
    if (m_.role == BtRole::Headphones)
        for (auto& d : m_.devices)
            headset = headset || d.connected;
    if (!headset || avrcp_fd_ >= 0 || !in_)
        return -1;
    avrcp_fd_ = in_->open_avrcp();
    return avrcp_fd_;
}

void BtLink::set_wired(bool wired, int64_t now)
{
    if (wired == wired_)
        return;
    wired_ = wired;
    BtCommand c;
    if (wired && reattach_until_ >= 0) {
        skipped_path_ = reattach_path_;
        src_path_ = reattach_path_;
        route_back(now, "wired in the hold", true);
        if (engine_ && player_ && player_->playing() && player_->loss_clear())
            output_back();
        log_event("funeos: bluetooth hold ended, output headphones\n");
        return;
    }
    if (wired && !src_path_.empty()) {
        c.type = BtCommand::Release;
        c.path = src_path_;
        bt_->post(c);
        skipped_path_ = src_path_;
        if (player_)
            back_n_ = bt_level();
        src_path_.clear();
        full_range();
        route(false, now, "wired while sending");
        if (route_wait_ >= 0)
            drop_wait();
        if (pipe_)
            pipe_->detach();
        log_event("funeos: bluetooth send off, output headphones\n");
        return;
    }
    if (wired || skipped_path_.empty())
        return;
    for (auto& p : m_.pcms)
        if (p.path == skipped_path_) {
            if (player_) {
                first_audio(skipped_path_, now);
                last_volume_ = player_->volume();
                send_volume();
            }
            c.type = BtCommand::Open;
            c.path = skipped_path_;
            bt_->post(c);
        }
    skipped_path_.clear();
}

bool BtLink::phone_active() const
{
    for (auto& c : m_.pcms)
        if (c.transport == "A2DP-sink" && c.running && !c.stray)
            return true;
    return false;
}

void BtLink::dropped(int fd)
{
    if (fd == avrcp_fd_)
        avrcp_fd_ = -1;
}

}
