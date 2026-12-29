#include "bt.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <system_error>
#include <time.h>
#include <unistd.h>

#include "../con/proto.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "spawn.h"

namespace fd {

ConCfg make_con_cfg(const BtOptions& o)
{
    ConCfg c;
    c.root = o.con_root;
    c.build = con_build_tag() != nullptr;
    c.seq = o.con_seq;
    c.uid = 0;
    return c;
}

namespace {

const int64_t kScanWindowMs = 60000;
const int64_t kSniffDrainMs = 3000;
const int64_t kStopEndMs = 10000;
const int kSniffSends = 4;
const uint8_t kModeSniff = 2;

void kick(int fd)
{
    uint64_t one = 1;
    ssize_t r = write(fd, &one, sizeof one);
    (void)r;
}

void drain(int fd)
{
    uint64_t v;
    ssize_t r = read(fd, &v, sizeof v);
    (void)r;
}

}

Bt::Bt(const BtOptions& o)
    : o_(o), dbus_(o.address, !o.settings.hosted), core_(*this, o.settings), con_(make_con_cfg(o))
{
}

bool Bt::start()
{
    efd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ >= 0)
        wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd_ < 0 || wake_ < 0) {
        fprintf(stderr, "funeos: bluetooth unavailable, eventfd: %s\n", strerror(errno));
        down_ = true;
        return false;
    }
    kick(wake_);
    try {
        th_ = std::thread([this] { loop(); });
    } catch (const std::system_error& e) {
        fprintf(stderr, "funeos: bluetooth unavailable, thread: %s\n", e.what());
        down_ = true;
        return false;
    }
    pthread_setname_np(th_.native_handle(), "fd-bt");
    return true;
}

void Bt::stop()
{
    down_ = true;
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    if (wake_ >= 0)
        kick(wake_);
    if (th_.joinable())
        th_.join();
    scan_close("stop", bt_now_ms());
    hci_close();
    links_close();
    if (o_.settings.hosted) {
        core_.host_background();
        dbus_.pump();
    }
    con_.stop();
    BtEvent e;
    while (take(e))
        if (e.type == BtEvent::Companion && e.pcm_fd >= 0)
            ::close(e.pcm_fd);
    dbus_.close();
    mgmt_.close();
    for (int* f : {&efd_, &wake_})
        if (*f >= 0) {
            ::close(*f);
            *f = -1;
        }
}

void Bt::post(const BtCommand& c)
{
    if (down_)
        return;
    {
        std::lock_guard<std::mutex> l(mu_);
        cmds_.push_back(c);
    }
    if (c.type == BtCommand::Resume)
        at_work_ = true;
    kick(wake_);
}

bool Bt::at_work()
{
    std::lock_guard<std::mutex> l(mu_);
    return at_work_ || fresh_;
}

bool Bt::take(BtModel& m, bool* pos_only)
{
    drain(efd_);
    std::lock_guard<std::mutex> l(mu_);
    if (!fresh_)
        return false;
    m = model_;
    if (pos_only)
        *pos_only = pos_only_;
    fresh_ = false;
    return true;
}

bool Bt::take(BtEvent& e)
{
    std::lock_guard<std::mutex> l(mu_);
    if (out_.empty())
        return false;
    e = out_.front();
    out_.pop_front();
    return true;
}

bool Bt::marked() { return o_.settings.hosted || access(o_.marker.c_str(), F_OK) == 0; }

void Bt::close()
{
    if (o_.settings.hosted)
        dbus_.pump();
    dbus_.close();
}

bool Bt::queued(BtCommand::Type t, int& n)
{
    std::lock_guard<std::mutex> l(mu_);
    for (auto it = cmds_.rbegin(); it != cmds_.rend(); ++it)
        if (it->type == t) {
            n = it->n;
            return true;
        }
    return false;
}

bool Bt::queued_scope(int& n) { return !o_.companion_only && queued(BtCommand::Scope, n); }

bool Bt::queued_radio(int& n) { return queued(BtCommand::Radio, n); }

void Bt::fast_connectable(bool on)
{
    if (!o_.mgmt)
        return;
    if (!mgmt_.open())
        return;
    mgmt_.want(on, bt_now_ms());
    if (!mgmt_.waiting() && !keys_)
        mgmt_.close();
}

bool Bt::key_watch(bool on)
{
    if (on && keys_)
        return mgmt_.open();
    keys_ = on && o_.mgmt;
    reopened_ = false;
    if (keys_)
        return mgmt_.open();
    if (!mgmt_.waiting())
        mgmt_.close();
    return true;
}

void Bt::mgmt_in(int64_t now)
{
    std::vector<BtMgmtKey> keys;
    mgmt_.read(now, keys);
    if (!mgmt_.waiting() && !keys_)
        mgmt_.close();
    for (const auto& k : keys) {
        if (k.failed)
            core_.on_auth_failed(k.address);
        else if (k.down)
            core_.on_link_down(k.address);
        else
            core_.on_key(k.address, k.stored, k.type, now);
    }
}

int Bt::run(const std::vector<std::string>& args, std::string* out)
{
    if (o_.settings.hosted) {
        if (out)
            out->clear();
        return 0;
    }
    if (down_)
        return -1;
    std::vector<std::string> argv = {o_.shell, o_.tool};
    argv.insert(argv.end(), args.begin(), args.end());
    std::string got;
    bool cut = false;
    int rc = spawn_for(argv, kSpawnNoBound, &down_, got, cut, nullptr, args[0] == "stop" ? kStopEndMs : 0);
    if (out)
        *out = got;
    if (cut)
        printf("funeos: bluetooth helper %s %s ended at the player's quit\n", o_.tool.c_str(), args[0].c_str());
    else if (rc != 0 && args.size() == 1)
        printf("funeos: bluetooth helper %s %s failed, exit %d\n", o_.tool.c_str(), args[0].c_str(), rc);
    return rc;
}

void Bt::deliver(int64_t now)
{
    mgmt_in(now);
    BtInput in;
    while (dbus_.take(in)) {
        switch (in.type) {
        case BtInput::Name:
            core_.on_name(in.name, in.owner, now);
            break;
        case BtInput::Added:
            core_.on_added(in.path, in.iface, in.props, now);
            break;
        case BtInput::Removed:
            core_.on_removed(in.path, in.iface, now);
            break;
        case BtInput::Changed:
            core_.on_changed(in.path, in.iface, in.props, now);
            break;
        case BtInput::Reply:
            core_.on_reply(in.id, in.reply, now);
            break;
        case BtInput::Agent:
            core_.on_agent(in.id, in.name, in.device, in.uuid, in.passkey, now);
            break;
        case BtInput::Remote:
            core_.on_remote(in.name);
            break;
        case BtInput::Profile:
            core_.on_profile(in.id, in.name, in.device, in.fd, now);
            break;
        case BtInput::Console:
            con_profile_input(in.id, in.name, in.device, in.fd, now);
            break;
        case BtInput::Gone:
            core_.on_gone(in.path, in.name, now);
            break;
        case BtInput::Listed:
            core_.on_listed();
            break;
        case BtInput::Lost:
            core_.on_bus_lost(now);
            return;
        }
    }
}

void Bt::con_profile_input(uint32_t token, const std::string& method, const std::string& device, int fd, int64_t now)
{
    if (method != "NewConnection") {
        if (fd >= 0)
            ::close(fd);
        dbus_.profile_reply(token, true);
        return;
    }
    std::string addr, why;
    BtCore::ConClass c = core_.console_class(device, addr, why, now);
    if (c == BtCore::ConClass::Ok) {
        dbus_.profile_reply(token, true);
        con_.accept(fd, addr, now);
        if (!con_.live())
            core_.clear_connecting(now);
    } else {
        con_.denied(addr, why.c_str(), now);
        dbus_.profile_reply(token, false);
        if (fd >= 0)
            ::close(fd);
    }
}

void Bt::command(const BtCommand& c, int64_t now)
{
    if (c.type == BtCommand::Role || c.type == BtCommand::PhoneSelect)
        core_.role_ask();
    if (o_.companion_only && c.type != BtCommand::Companion && c.type != BtCommand::CompanionPair &&
        c.type != BtCommand::PairConfirm && c.type != BtCommand::Page && c.type != BtCommand::Suspend &&
        c.type != BtCommand::Resume && c.type != BtCommand::Radio)
        return;
    core_.user_act(c.type == BtCommand::Connect || c.type == BtCommand::Disconnect || c.type == BtCommand::Forget ||
                   c.type == BtCommand::Pair);
    switch (c.type) {
    case BtCommand::Role:
        core_.set_role(c.role, c.path, now);
        break;
    case BtCommand::Connect:
        core_.connect(c.path, now, c.turn);
        break;
    case BtCommand::Disconnect:
        core_.disconnect(c.path);
        break;
    case BtCommand::Forget:
        core_.forget(c.path);
        break;
    case BtCommand::Pairing:
        core_.open_pairing(now);
        break;
    case BtCommand::Search:
        core_.search(now);
        break;
    case BtCommand::Pair:
        core_.pair(c.path, now, c.n == 1);
        break;
    case BtCommand::CloseWindow:
        core_.close_window();
        break;
    case BtCommand::Volume:
        core_.set_volume(c.n, now, c.cap, c.num, c.path);
        break;
    case BtCommand::Codec:
        core_.set_codec(c.role, c.codec, now);
        break;
    case BtCommand::Page:
        core_.page_action(now);
        break;
    case BtCommand::Background:
        core_.host_background();
        break;
    case BtCommand::Player:
        core_.player(c.value, c.path);
        break;
    case BtCommand::PlayerSet:
        core_.player_set(c.path, c.value, c.target);
        break;
    case BtCommand::Open:
        core_.open_pcm(c.path);
        break;
    case BtCommand::Release:
        core_.release_pcm(c.path, c.reopen, c.spent);
        break;
    case BtCommand::Ready:
        core_.ready_pcm(c.path);
        break;
    case BtCommand::ClientDelay:
        core_.client_delay(c.path, uint32_t(std::max(0, c.n)));
        break;
    case BtCommand::Track:
        core_.track(c.track);
        break;
    case BtCommand::Scope:
        core_.scope(c.n);
        break;
    case BtCommand::Want:
        core_.want(now);
        break;
    case BtCommand::Output:
        core_.set_output(c.n != 0, now);
        break;
    case BtCommand::Radio:
        core_.set_radio(c.n != 0);
        break;
    case BtCommand::WifiScan:
        if (c.n)
            scan_open(now);
        else
            scan_close(c.value.empty() ? "wifi" : c.value.c_str(), now);
        break;
    case BtCommand::PhoneSelect:
        core_.phone_select(c.path, now, c.turn);
        break;
    case BtCommand::PhoneWake:
        core_.phone_wake(now);
        break;
    case BtCommand::Companion:
        core_.set_companion(c.n != 0, c.path, now);
        break;
    case BtCommand::CompanionPair:
        core_.companion_pairing(c.n != 0, now);
        break;
    case BtCommand::PairMenu:
        core_.menu_pairing(c.n != 0, c.n == 2, now);
        break;
    case BtCommand::PairConfirm:
        if (c.value == "0" && !c.path.empty())
            core_.show_cancel(c.path);
        else
            core_.pair_confirm((uint32_t)std::strtoul(c.value.c_str(), nullptr, 10), c.n == 1, now,
                               c.n != BtCommand::kPanelNo);
        break;
    case BtCommand::Way:
        core_.turn(c.path, c.n == 1);
        break;
    case BtCommand::TurnNo:
        core_.turn_no(c.path, now);
        break;
    case BtCommand::PairPin:
        core_.pair_pin((uint32_t)std::strtoul(c.value.c_str(), nullptr, 10), c.pin, now);
        break;
    case BtCommand::Suspend: {
        bool ok = core_.suspend(now, c.n != 0);
        if (core_.suspending())
            break;
        BtEvent e;
        e.type = BtEvent::Suspended;
        e.volume = ok ? 1 : 0;
        std::lock_guard<std::mutex> l(mu_);
        out_.push_back(e);
        break;
    }
    case BtCommand::Resume: {
        core_.resume(now);
        BtEvent e;
        e.type = BtEvent::Resumed;
        std::lock_guard<std::mutex> l(mu_);
        out_.push_back(e);
        break;
    }
    }
    core_.user_act(false);
}

void Bt::hci_close()
{
    if (hci_ >= 0)
        ::close(hci_);
    hci_ = -1;
    sniff_.clear();
}

void Bt::scan_open(int64_t now)
{
    if (o_.settings.hosted || scan_)
        return;
    scan_ = true;
    scan_until_ = now + kScanWindowMs;
    for (auto& l : sniff_)
        l.sends = 0;
    log_info("funeos: bluetooth scan window open\n");
    scan_tick(now);
}

void Bt::scan_close(const char* why, int64_t now)
{
    if (!scan_)
        return;
    scan_ = false;
    if (sniff_.empty()) {
        log_info("funeos: bluetooth scan window closed (%s), no link\n", why);
        hci_close();
        return;
    }
    int exits = 0;
    for (auto& l : sniff_) {
        l.pend = l.sniff && bt_hci_sniff(hci_, l.handle, false);
        if (l.pend)
            exits++;
        else if (l.sniff)
            printf("funeos: bluetooth exit sniff on handle %u not sent: %s\n", l.handle, strerror(errno));
    }
    printf("funeos: bluetooth scan window closed (%s), %zu links, %d exit sniff sent\n", why, sniff_.size(), exits);
    drain_until_ = now + kSniffDrainMs;
    if (!exits)
        hci_close();
}

void Bt::scan_tick(int64_t now)
{
    if (!scan_) {
        if (hci_ >= 0 && now >= drain_until_)
            hci_close();
        return;
    }
    if (now >= scan_until_) {
        scan_close("cap", now);
        return;
    }
    const std::vector<BtDevice>& devs = core_.model().devices;
    sniff_.erase(std::remove_if(sniff_.begin(), sniff_.end(),
                                [&devs](const SniffLink& l) {
                                    return std::none_of(devs.begin(), devs.end(), [&l](const BtDevice& d) {
                                        return d.connected && d.address == l.address;
                                    });
                                }),
                 sniff_.end());
    if (core_.transport_active())
        return;
    for (const BtDevice& d : devs) {
        if (!d.connected)
            continue;
        auto it =
            std::find_if(sniff_.begin(), sniff_.end(), [&d](const SniffLink& l) { return l.address == d.address; });
        if (it == sniff_.end()) {
            SniffLink l;
            l.address = d.address;
            if (!bt_acl_handle(d.address, l.handle))
                continue;
            sniff_.push_back(l);
            it = sniff_.end() - 1;
        }
        if (it->sniff || it->pend || it->sends >= kSniffSends)
            continue;
        if (hci_ < 0) {
            hci_ = bt_hci_open();
            if (hci_ < 0) {
                printf("funeos: bluetooth scan window closed, hci socket: %s\n", strerror(errno));
                scan_ = false;
                sniff_.clear();
                return;
            }
        }
        it->sends++;
        it->pend = bt_hci_sniff(hci_, it->handle, true);
        if (it->pend)
            log_info("funeos: bluetooth sniff mode sent on handle %u, send %d\n", it->handle, it->sends);
        else
            printf("funeos: bluetooth sniff mode on handle %u not sent: %s\n", it->handle, strerror(errno));
    }
}

void Bt::scan_in()
{
    BtHciEvent e;
    int r;
    while ((r = bt_hci_read(hci_, e)) >= 0) {
        if (!r)
            continue;
        if (e.type != BtHciEvent::ModeChange) {
            if (e.status) {
                printf("funeos: bluetooth %s refused, status 0x%02x\n",
                       e.type == BtHciEvent::SniffStatus ? "sniff mode" : "exit sniff", e.status);
                for (auto& l : sniff_)
                    l.pend = false;
            }
            continue;
        }
        auto it = std::find_if(sniff_.begin(), sniff_.end(), [&e](const SniffLink& l) { return l.handle == e.handle; });
        if (it == sniff_.end())
            continue;
        printf("funeos: bluetooth mode change on handle %u: status 0x%02x, mode %u, interval %u\n", e.handle, e.status,
               e.mode, e.interval);
        it->pend = false;
        if (!e.status)
            it->sniff = e.mode == kModeSniff;
    }
    if (!scan_ && std::none_of(sniff_.begin(), sniff_.end(), [](const SniffLink& l) { return l.pend; }))
        hci_close();
}

void Bt::links_tick()
{
    if (o_.settings.hosted || core_.model().adapter.empty()) {
        links_close();
        return;
    }
    if (!core_.model().powered)
        links_.clear();
    if (links_fd_ >= 0)
        return;
    links_fd_ = bt_hci_links();
    if (links_fd_ < 0) {
        int e = errno;
        if (links_error_ != e)
            printf("funeos: bluetooth link socket failed: %s\n", strerror(e));
        links_error_ = e;
        return;
    }
    links_error_ = 0;
    for (const BtDevice& d : core_.model().devices) {
        Link l;
        l.address = d.address;
        if (d.connected && bt_acl_handle(d.address, l.handle))
            links_.push_back(l);
    }
}

void Bt::links_in(int64_t now)
{
    BtHciEvent e;
    int r;
    while ((r = bt_hci_read(links_fd_, e)) >= 0) {
        if (!r || e.status)
            continue;
        auto it = std::find_if(links_.begin(), links_.end(), [&e](const Link& l) { return l.handle == e.handle; });
        Link l;
        if (it != links_.end()) {
            l = *it;
            links_.erase(it);
        }
        if (e.type == BtHciEvent::LinkUp) {
            links_.erase(std::remove_if(links_.begin(), links_.end(),
                                        [&e](const Link& o) { return o.address == e.address; }),
                         links_.end());
            l.address = e.address;
            l.handle = e.handle;
            l.at = now;
            links_.push_back(l);
        } else if (e.type != BtHciEvent::LinkEnd) {
            continue;
        } else if (l.address.empty()) {
            log_event("funeos: bluetooth link on handle %u ended, reason 0x%02x\n", e.handle, e.reason);
        } else if (l.at < 0) {
            log_event("funeos: bluetooth link to %s ended, reason 0x%02x\n", bt_masked(l.address).c_str(), e.reason);
        } else {
            log_event("funeos: bluetooth link to %s ended after %lld ms, reason 0x%02x\n",
                      bt_masked(l.address).c_str(), (long long)(now - l.at), e.reason);
        }
    }
    if (errno != EAGAIN && errno != EINTR)
        links_close();
}

void Bt::links_close()
{
    if (links_fd_ >= 0)
        ::close(links_fd_);
    links_fd_ = -1;
    links_.clear();
}

void Bt::publish()
{
    core_.hold_model();
    if (o_.news && core_.dirty())
        o_.news(core_.model());
    bool any = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        BtEvent e;
        while (core_.take(e)) {
            out_.push_back(e);
            any = true;
        }
        if (core_.dirty() || core_.pos_dirty()) {
            bool pos = !core_.dirty();
            model_ = core_.model();
            pos_only_ = fresh_ ? pos_only_ && pos : pos;
            fresh_ = true;
            core_.clean();
            any = true;
        }
        if (!out_.empty())
            any = true;
    }
    int64_t since = 0;
    if (core_.take_ready(since))
        log_event("funeos: bluetooth ready after %lld ms\n", (long long)(bt_now_ms() - since));
    playing_ = core_.playing();
    transport_ = core_.transport_active();
    int n = 0;
    at_work_ = core_.at_work() || queued(BtCommand::Resume, n);
    int64_t cnow = bt_now_ms();
    con_working_ = con_.working(cnow, core_.console_connecting());
    con_busy_ = con_.holds_idle(cnow);
    if (any)
        kick(efd_);
}

void Bt::loop()
{
    con_.start(bt_now_ms());
    core_.set_con_env(o_.con_root, o_.con_uid, nullptr);
    core_.set_arm(con_.arm(), bt_now_ms());
    core_.start(o_.safe, bt_now_ms());
    if (const char* tag = con_build_tag())
        log_info("funeos: %s\n", tag);
    publish();
    for (;;) {
        pollfd p[6] = {{wake_, POLLIN, 0}, {dbus_.fd(), POLLIN, 0}, {mgmt_.fd(), POLLIN, 0},
                       {con_.status_fd(), POLLIN, 0}, {hci_, POLLIN, 0}, {links_fd_, POLLIN, 0}};
        int64_t now = bt_now_ms(), at = core_.next_at(), cat = con_.next_at();
        if (cat >= 0 && (at < 0 || cat < at))
            at = cat;
        int64_t sat = scan_ ? scan_until_ : drain_until_;
        if ((scan_ || hci_ >= 0) && (at < 0 || sat < at))
            at = sat;
        int timeout = at < 0 ? -1 : (int)std::max<int64_t>(0, std::min<int64_t>(at - now, 60000));
        poll(p, 6, timeout);
        drain(wake_);
        if (p[5].revents & POLLIN)
            links_in(bt_now_ms());
        if (p[5].revents & (POLLERR | POLLHUP | POLLNVAL))
            links_close();
        if (p[4].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            printf("funeos: bluetooth hci socket lost, scan window closed\n");
            scan_ = false;
            hci_close();
        } else if (p[4].revents & POLLIN) {
            scan_in();
        }
        if (p[2].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            mgmt_.close();
            if (keys_ && !reopened_ && core_.key_idle()) {
                reopened_ = true;
                printf("funeos: bluetooth mgmt socket lost during the key watch, reopening\n");
                if (!mgmt_.open())
                    core_.key_lost(bt_now_ms());
            } else if (keys_) {
                core_.key_lost(bt_now_ms());
            }
        } else if (p[2].revents & POLLIN) {
            mgmt_in(bt_now_ms());
        }
        if (con_.status_fd() >= 0 && (p[3].revents & (POLLIN | POLLHUP | POLLERR)))
            con_.on_status(bt_now_ms());
        std::deque<BtCommand> cmds;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (quit_)
                return;
            cmds.swap(cmds_);
        }
        now = bt_now_ms();
        dbus_.pump();
        deliver(now);
        for (auto& c : cmds) {
            command(c, bt_now_ms());
            con::wipe(&c.pin[0], c.pin.size());
            c.pin.clear();
        }
        con_.tick(bt_now_ms());
        core_.set_arm(con_.arm(), bt_now_ms());
        core_.set_con_live(con_.live(), bt_now_ms());
        if (con_.started())
            core_.clear_connecting(bt_now_ms());
        core_.converge(bt_now_ms());
        core_.tick(bt_now_ms());
        dbus_.pump();
        deliver(bt_now_ms());
        scan_tick(bt_now_ms());
        links_tick();
        publish();
        if (core_.stop_due()) {
            int64_t t0 = bt_now_ms();
            if (core_.finish_exit())
                log_event("funeos: bluetooth stopped in %lld ms\n", (long long)(bt_now_ms() - t0));
            core_.converge(bt_now_ms());
            publish();
        }
    }
}

}
