#include "core.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <random>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include "../board/board.h"
#include "../con/proto.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../link/proto.h"
#include "../ui/player.h"

namespace fd {

const char* const kBtSinkUuid = "0000110b-0000-1000-8000-00805f9b34fb";
const char* const kBtSourceUuid = "0000110a-0000-1000-8000-00805f9b34fb";

bool bt_source(const BtDevice& d) { return std::find(d.uuids.begin(), d.uuids.end(), kBtSourceUuid) != d.uuids.end(); }

bool bt_sink(const BtDevice& d) { return std::find(d.uuids.begin(), d.uuids.end(), kBtSinkUuid) != d.uuids.end(); }

bool bt_sink_only(const BtDevice& d) { return bt_sink(d) && !bt_source(d); }

bool bt_role_peer(BtRole r, const BtDevice& d) { return r == BtRole::Receiver ? !bt_sink_only(d) : bt_sink(d); }

BtWay bt_kind(const BtDevice& d)
{
    bool source = bt_source(d), sink = bt_sink(d);
    if (source != sink)
        return sink ? BtWay::To : BtWay::From;
    uint32_t major = (d.cls >> 8) & 0x1f, minor = (d.cls >> 2) & 0x3f;
    if (major == 0x02)
        return BtWay::From;
    bool speaker = minor == 0x01 || minor == 0x02 || minor == 0x05 || minor == 0x06 || minor == 0x08 || minor == 0x0a;
    return major == 0x04 && speaker ? BtWay::To : BtWay::None;
}

bool bt_both(const BtDevice& d) { return bt_source(d) && bt_sink(d) && bt_kind(d) == BtWay::None; }

bool bt_pin_guessed(const BtDevice& d)
{
    uint32_t minor = (d.cls >> 2) & 0x3f;
    return ((d.cls >> 8) & 0x1f) == 0x04 &&
           (minor == 0x01 || minor == 0x02 || minor == 0x06 || minor == 0x07 || minor == 0x0a);
}

namespace {

const char* const kBluez = "org.bluez";
const char* const kBluealsa = "org.bluealsa";
const char* const kProps = "org.freedesktop.DBus.Properties";
const char* const kAgent = "/funeos/agent";
const uint32_t kAskTokens = 0x80000000u;
const int64_t kBackoff[] = {1000, 2000, 4000};
const int64_t kRunGaps[] = {1000, 2000, 4000, 8000};
const int64_t kRunB = 30000, kRunBJitter = 5000, kRunBEnd = 300000;
const int64_t kRunC = 120000, kRunCJitter = 20000, kRunEnd = 900000;
const int kRunBoot = 5, kRunBusy = 3, kRunBond = 3;
const int64_t kRunYield = 20000;
const int kKeyAuthP192 = 5, kKeyAuthP256 = 8;
const char* const kAvrcpTarget = "0000110c-0000-1000-8000-00805f9b34fb";
const char* const kAvrcpController = "0000110e-0000-1000-8000-00805f9b34fb";
const int64_t kTrustRetry[] = {1000, 2000, 4000};
const char* const kPnp = "00001200-0000-1000-8000-00805f9b34fb";
const char* const kNotPaired = "could not pair";
const char* const kUnpaired = "no longer paired";

const std::vector<const char*> kRunUuids = {kBtSinkUuid, kBtSourceUuid};
const std::vector<std::string> kReceiverAllow = {"0000110b", "0000110c", "0000110d", "0000110e"};
const std::vector<std::string> kHeadphonesAllow = {"0000110a", "0000110c", "0000110d", "0000110e"};

const char* const kBase = "-0000-1000-8000-00805f9b34fb";
const char* const kPageList[] = {"0000110a", "0000110b", "0000110c", "0000110d", "0000110e"};
const char* const kHeadphonesList[] = {"0000110a", "0000110b", "0000110c", "0000110d", "0000110e"};

struct UserAct {
    bool& on;
    bool was;
    UserAct(bool& f, bool set) : on(f), was(f)
    {
        if (set)
            on = true;
    }
    ~UserAct() { on = was; }
};

std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

bool volume_channels(const BtPcm& c) { return c.channels == 1 || c.channels == 2; }

bool same_set(const std::vector<std::string>& a, const std::vector<std::string>& b)
{
    std::set<std::string> x, y;
    for (auto& v : a)
        x.insert(lower(v));
    for (auto& v : b)
        y.insert(lower(v));
    return x == y;
}

bool flag(const BtProps& p, const char* k, bool& out)
{
    auto it = p.find(k);
    if (it == p.end() || it->second.type != BtValue::Bool)
        return false;
    out = it->second.b;
    return true;
}

bool num(const BtProps& p, const char* k, uint32_t& out)
{
    auto it = p.find(k);
    if (it == p.end() || it->second.type != BtValue::Int)
        return false;
    out = (uint32_t)it->second.i;
    return true;
}

bool str(const BtProps& p, const char* k, std::string& out)
{
    auto it = p.find(k);
    if (it == p.end() || it->second.type != BtValue::Str)
        return false;
    out = it->second.s;
    return true;
}

bool strs(const BtProps& p, const char* k, std::vector<std::string>& out)
{
    auto it = p.find(k);
    if (it == p.end() || it->second.type != BtValue::List)
        return false;
    out = it->second.list;
    return true;
}

bool under(const std::string& path, const std::string& dev)
{
    return !dev.empty() && path.compare(0, dev.size(), dev) == 0 && path.size() > dev.size() && path[dev.size()] == '/';
}

}

BtCore::BtCore(BtPort& port, const BtSettings& s, std::function<int64_t(int64_t)> jitter)
    : port_(port), jitter_(std::move(jitter))
{
    hosted_ = s.hosted;
    if (!jitter_)
        jitter_ = [](int64_t max) {
            static std::minstd_rand r(unsigned(time(nullptr)) ^ unsigned(getpid()));
            return max > 0 ? int64_t(r() % uint64_t(max + 1)) : 0;
        };
    fast_ok_ = s.fast;
    m_.role = s.role;
    m_.receiver_codec = s.receiver_codec;
    m_.headphones_codec = s.headphones_codec;
    m_.last_phone = s.last_phone;
    m_.last_headset = s.last_headset;
    m_.last_headset_adapter = s.last_headset_adapter;
    m_.last_phone_name = s.last_phone_name;
    m_.volume = s.volume;
    levels_own_ = s.levels;
    new_level_ = s.new_level;
    m_.volume_cap = std::clamp(s.volume_cap, 1, 255);
    m_.number = std::clamp(s.number, 0, 100);
    m_.live = s.live;
    m_.output_bt = s.output_bt;
    m_.radio = s.radio;
    headsets_ = !s.last_headset.empty();
    saved_ = headsets_ || !s.last_phone.empty();
    m_.companion = s.companion;
    m_.companion_phone = s.companion_phone;
    ldac_sink_ = s.ldac_sink;
    report_ready_ = s.report_ready;
    rx_a2dp_ = s.rx_a2dp;
    m_.phones_a2dp = s.phones_a2dp;
    entry_ = s.live && s.role == BtRole::Receiver;
}

bool BtCore::candidate(const BtDevice& d) const
{
    if (!m_.companion || removing_.count(d.path))
        return false;
    if (m_.window == BtWindow::Companion && d.connected && (d.path == early_ || !bt_sink_only(d)))
        return true;
    if (!held_bind_.empty() && d.path == held_bind_)
        return true;
    if (!m_.companion_phone.empty())
        return d.path == m_.companion_phone;
    return d.paired && !bt_sink(d);
}

bool BtCore::phone(const BtDevice& d) const { return bt_source(d); }

bool BtCore::role_peer(const BtDevice& d) const
{
    if (none_role() || removing_.count(d.path))
        return false;
    if (m_.role == BtRole::Receiver)
        return d.path == m_.last_phone;
    return d.path == allowed_headset_ || audio_up(d.path);
}

std::string BtCore::headset_on() const
{
    if (m_.role == BtRole::Headphones)
        for (const BtDevice& d : m_.devices)
            if (d.connected && role_peer(d) && !disconnecting(d.path))
                return d.path;
    return "";
}

std::string BtCore::next_headset()
{
    std::string h = headset_on();
    if (h.empty() && m_.role == BtRole::Headphones)
        h = next_headset_.empty() ? again_.path : next_headset_;
    next_headset_.clear();
    return h;
}

void BtCore::ask_again(int64_t now)
{
    const std::string path = again_.path;
    const BtDevice* d = dev(path);
    if (hosted_ || now >= again_.end || !d || !d->paired || removing_.count(path) || m_.role != BtRole::Headphones ||
        !m_.output_bt || none_role() || gated() || suspending() || exiting_ || path != allowed_headset_ ||
        m_.window == BtWindow::Source || audio_up(path)) {
        again_ = Again();
        return;
    }
    if (connect_pending(path) || (run_.active && run_.target == path && run_.at >= 0)) {
        again_.at = now + kBtAgainGoneMs;
        return;
    }
    log_event("funeos: bluetooth %s has no audio after the restart at %lld ms, connecting again\n",
              bt_masked(d->address.empty() ? path.c_str() : d->address.c_str()).c_str(), (long long)now);
    if (m_.connect_failed == path)
        m_.connect_failed.clear();
    if (uint32_t id = call(kBluez, path, "org.bluez.Device1", "Connect"))
        connects_[id] = path;
    set_connecting();
    again_.at = --again_.left > 0 ? now + kBtAgainMs : again_.end;
}

std::vector<std::string> BtCore::allow_list() const
{
    std::vector<std::string> l;
    if (m_.companion || (m_.role == BtRole::Receiver && m_.live) || (m_.role == BtRole::Headphones && !m_.output_bt))
        l.push_back(proto::uuid);
    if (m_.role == BtRole::Receiver) {
        if (m_.live)
            for (const char* u : kPageList)
                l.push_back(std::string(u) + kBase);
    } else if (m_.output_bt) {
        for (const char* u : kHeadphonesList)
            l.push_back(std::string(u) + kBase);
    }
    if (con_profile_)
        l.push_back(con::kUuid);
    if (l.empty())
        l.push_back(proto::uuid);
    return l;
}

bool BtCore::paired_headset() const
{
    if (!ready_ && !sw_.active)
        return headsets_;
    for (const BtDevice& d : m_.devices)
        if (d.paired && has(d.uuids, kBtSinkUuid) && !removing_.count(d.path))
            return true;
    return headset_gone_;
}

void BtCore::set_output(bool on, int64_t now)
{
    if (hosted_ || on == m_.output_bt)
        return;
    m_.output_bt = on;
    dirty_ = true;
    log_event("funeos: bluetooth output %s\n", on ? "bluetooth" : "headphones");
    if (!on && m_.role == BtRole::Headphones) {
        run_clear();
        search_resume_.clear();
        kept_ = Kept::None;
        kept_path_.clear();
    }
    converge(now);
}

void BtCore::set_radio(bool on)
{
    if (on == m_.radio)
        return;
    m_.radio = on;
    dirty_ = true;
    log_event("funeos: bluetooth radio %s\n", on ? "on" : "off");
}

bool BtCore::source_busy() const
{
    return m_.role == BtRole::Headphones && !exiting_ && !m_.stopped && ((!ready_ && !sw_.active) || pol_.phase != 0);
}

bool BtCore::kept_held() const
{
    return kept_ == Kept::Connect && m_.role == BtRole::Receiver &&
           (m_.window == BtWindow::Companion || m_.pending == BtWindow::Companion);
}

bool BtCore::keep(Kept k, const std::string& path)
{
    if (!source_busy())
        return false;
    if (k == Kept::Connect)
        redo_target_.clear();
    kept_ = k;
    kept_path_ = path;
    dirty_ = true;
    log_event("funeos: bluetooth %s kept until the stack is ready\n",
              k == Kept::Connect ? "connect" : k == Kept::Search ? "search" : "pair");
    return true;
}

void BtCore::run_kept(int64_t now)
{
    Kept k = kept_;
    std::string path = kept_path_;
    kept_ = Kept::None;
    kept_path_.clear();
    UserAct act(user_, hosted_ && k != Kept::Search);
    if (k == Kept::Connect)
        connect(path, now);
    else if (k == Kept::Search)
        search(now);
    else if (k == Kept::Pair)
        pair(path, now, kept_menu_);
}

bool BtCore::list_targeted() const
{
    return applied_ && applied_list_ == allow_list() &&
           (none_ == none_role() || menu_hold() || bals_window_ || bals_restore_) && m_.profile == m_.companion;
}

bool BtCore::trust_want(const BtDevice& d) const
{
    if (!trust_phones() || bt_sink_only(d) || unanswered(d.path))
        return false;
    return d.bonded && (d.path == m_.last_phone || (d.window_paired && d.path == m_.bonding));
}

bool BtCore::trust_targeted() const
{
    if (applied_trust_ != trust_target())
        return false;
    for (const BtDevice& d : m_.devices)
        if (d.paired && (!removing_.count(d.path) || remove_tries_.count(d.path)) && !trust_.given.count(d.path) &&
            d.trusted != trust_goal(d))
            return false;
    return true;
}

bool BtCore::trust_ready() const
{
    return !hosted_ && enabled() && !m_.stopped && !exiting_ && ready_ && !sw_.active && pol_.phase == 0 &&
           list_targeted();
}

void BtCore::trust_sync(int64_t now)
{
    std::set<std::string> pending;
    for (auto& c : trust_.calls)
        pending.insert(c.second.first);
    for (auto it = trust_.due.begin(); it != trust_.due.end();) {
        const BtDevice* d = dev(it->first);
        if (!d || !d->paired || d->trusted == trust_goal(*d) || trust_.given.count(it->first))
            it = trust_.due.erase(it);
        else
            ++it;
    }
    bool waiting = false;
    for (BtDevice& d : m_.devices) {
        bool want = trust_goal(d);
        if (!d.paired || (removing_.count(d.path) && !remove_tries_.count(d.path)) || trust_.given.count(d.path) ||
            d.trusted == want)
            continue;
        auto due = trust_.due.find(d.path);
        if (pending.count(d.path) || (due != trust_.due.end() && now < due->second)) {
            waiting = true;
            continue;
        }
        if (uint32_t id = set(kBluez, d.path, "org.bluez.Device1", "Trusted", BtArg::var(want))) {
            trust_.calls[id] = {d.path, want};
            trust_.due.erase(d.path);
            m_.trust_writes++;
            dirty_ = true;
        }
    }
    if (!waiting && trust_.calls.empty())
        applied_trust_ = trust_target();
}

void BtCore::trust_reply(uint32_t id, const BtReply& r, int64_t now)
{
    auto it = trust_.calls.find(id);
    std::pair<std::string, bool> w = it->second;
    trust_.calls.erase(it);
    BtDevice* d = dev(w.first);
    if (r.ok) {
        trust_.fails.erase(w.first);
        trust_.due.erase(w.first);
        if (d) {
            d->trusted = w.second;
            dirty_ = true;
        }
    } else {
        int n = ++trust_.fails[w.first];
        bool give = n > (int)std::size(kTrustRetry);
        printf("funeos: bluetooth trust %s failed %s, left as is%s\n",
               bt_masked(d && !d->address.empty() ? d->address.c_str() : w.first.c_str()).c_str(), r.error.c_str(),
               give ? ", given up" : "");
        if (give) {
            trust_.given.insert(w.first);
            trust_.due.erase(w.first);
        } else {
            trust_.due[w.first] = now + kTrustRetry[n - 1];
        }
    }
    if (repair_.call && id == repair_.call) {
        const char* why = nullptr;
        if (!r.ok)
            why = "trust not written";
        else if (repair_.app ? m_.window != BtWindow::Companion : !takes_phones())
            why = "window closed";
        else if (removing_.count(repair_.dev))
            why = "being removed";
        else if (repair_.app && !d)
            why = "no such device";
        else if (repair_.app && held_)
            why = "an ask waits for the answer";
        else if (repair_.app && dialing(repair_.dev))
            why = "a connect of ours runs";
        else if (repair_.app && !pend_set(repair_.dev, true))
            why = "pairing not saved";
        if (why) {
            repair_end(false, why);
        } else if (repair_.app) {
            Repair a = repair_;
            repair_ = Repair();
            early_ask(*d, a.token, a.passkey, a.own);
        } else {
            port_.agent_reply(repair_.token, true, "");
            repair_.token = repair_.call = 0;
            log_event("funeos: bluetooth pairing request from %s accepted, asked after the key\n",
                      bt_masked(d && !d->address.empty() ? d->address.c_str() : w.first.c_str()).c_str());
        }
    }
    if (trust_ready())
        trust_sync(now);
}

void BtCore::trust_drop(const std::string& path)
{
    trust_.due.erase(path);
    trust_.fails.erase(path);
}

int64_t BtCore::trust_due() const
{
    int64_t t = -1;
    for (auto& d : trust_.due)
        if (t < 0 || d.second < t)
            t = d.second;
    return t;
}

void BtCore::policy(bool boot, int64_t now)
{
    if (hosted_) {
        pol_ = Policy();
        applied_ = true;
        applied_list_ = allow_list();
        if (boot)
            role_setup(now);
        else
            after_retarget(now);
        return;
    }
    pol_ = Policy();
    if (repair_.call)
        repair_end(false, "trust write dropped");
    trust_.calls.clear();
    trust_.due.clear();
    pol_.boot = boot;
    pol_.want = allow_list();
    pol_.trust = trust_target();
    pol_.deadline = now + kBtAdapterMs;
    if (!admin_) {
        pol_.phase = 1;
        log_event("funeos: bluetooth waiting for AdminPolicySet1\n");
        return;
    }
    send_policy(now);
}

void BtCore::send_policy(int64_t now)
{
    if (pol_.boot && m_.powered) {
        pol_.phase = 2;
        pol_.deadline = now + kBtAdapterMs;
        pol_.off = set(kBluez, m_.adapter, "org.bluez.Adapter1", "Powered", BtArg::var(false));
        return;
    }
    send_list(now);
}

void BtCore::send_list(int64_t now)
{
    if (pol_.want.empty()) {
        printf("funeos: bluetooth allow list empty, refused\n");
        pol_ = Policy();
        fail(BtRow::Policy, now);
        return;
    }
    pol_.phase = 2;
    pol_.deadline = now + kBtAdapterMs;
    pol_.set = call(kBluez, m_.adapter, "org.bluez.AdminPolicySet1", "SetServiceAllowList", {BtArg::strs(pol_.want)});
}

void BtCore::policy_reply(uint32_t id, const BtReply& r, int64_t now)
{
    if (id == pol_.off) {
        pol_.off = 0;
        if (!r.ok) {
            printf("funeos: bluetooth Powered false refused: %s\n", r.error.c_str());
            pol_ = Policy();
            fail(BtRow::Policy, now);
            return;
        }
        m_.powered = false;
        send_list(now);
        return;
    }
    if (id == pol_.set) {
        pol_.set = 0;
        if (!r.ok) {
            printf("funeos: bluetooth allow list refused: %s\n", r.error.c_str());
            pol_ = Policy();
            fail(BtRow::Policy, now);
            return;
        }
        pol_.phase = 3;
        pol_.get = call(kBluez, m_.adapter, kProps, "Get",
                        {BtArg::str("org.bluez.AdminPolicyStatus1"), BtArg::str("ServiceAllowList")});
        return;
    }
    if (id == pol_.get) {
        pol_.get = 0;
        if (!r.ok || r.value.type != BtValue::List || !same_set(r.value.list, pol_.want)) {
            printf("funeos: bluetooth allow list readback differs\n");
            pol_ = Policy();
            fail(BtRow::Policy, now);
            return;
        }
        m_.allow = r.value.list;
        dirty_ = true;
        for (auto& d : m_.devices) {
            bool want = trust_want(d);
            if (d.paired && !removing_.count(d.path) && d.trusted != want) {
                if (uint32_t cid = set(kBluez, d.path, "org.bluez.Device1", "Trusted", BtArg::var(want))) {
                    pol_.trusts[cid] = {d.path, want};
                    m_.trust_writes++;
                } else {
                    printf("funeos: bluetooth Trusted write failed: not sent\n");
                    pol_ = Policy();
                    fail(BtRow::Policy, now);
                    return;
                }
            }
        }
        log_event("funeos: bluetooth allow list %zu uuids, %zu trust writes\n", m_.allow.size(), pol_.trusts.size());
        if (pol_.trusts.empty())
            policy_done(now);
        else
            pol_.phase = 4;
        return;
    }
    auto tr = pol_.trusts.find(id);
    std::pair<std::string, bool> w = tr->second;
    pol_.trusts.erase(tr);
    if (!r.ok) {
        printf("funeos: bluetooth Trusted write failed: %s\n", r.error.c_str());
        pol_ = Policy();
        fail(BtRow::Policy, now);
        return;
    }
    if (BtDevice* d = dev(w.first))
        d->trusted = w.second;
    if (pol_.trusts.empty())
        policy_done(now);
}

void BtCore::policy_done(int64_t now)
{
    bool boot = pol_.boot;
    applied_ = true;
    applied_list_ = pol_.want;
    applied_trust_ = pol_.trust;
    trust_.fails.clear();
    trust_.given.clear();
    pol_ = Policy();
    if (!boot) {
        after_retarget(now);
        return;
    }
    pairable_sync();
    profile(m_.companion);
    power_call_ = set(kBluez, m_.adapter, "org.bluez.Adapter1", "Powered", BtArg::var(true));
    if (!player_up_) {
        port_.register_player(m_.adapter);
        player_up_ = true;
    }
    role_setup(now);
}

void BtCore::profile(bool on)
{
    if (on == m_.profile)
        return;
    m_.profile = on;
    dirty_ = true;
    if (on) {
        profile_call_ = call(kBluez, "/org/bluez", "org.bluez.ProfileManager1", "RegisterProfile",
                             {BtArg::path(kBtProfilePath), BtArg::str(proto::uuid),
                              BtArg::dict({"Name", "Role", "Channel", "RequireAuthentication", "RequireAuthorization",
                                           "AutoConnect"},
                                          {BtArg::var_str("funeos companion"), BtArg::var_str("server"),
                                           BtArg::var_u16(0), BtArg::var(true), BtArg::var(false), BtArg::var(false)})});
        return;
    }
    profile_call_ = 0;
    call(kBluez, "/org/bluez", "org.bluez.ProfileManager1", "UnregisterProfile", {BtArg::path(kBtProfilePath)});
}

void BtCore::retarget(int64_t now)
{
    close_companion("");
    if (none_role() && !none_ && !menu_hold()) {
        log_event(m_.role == BtRole::Receiver ? "funeos: bluetooth page exit, companion kept\n"
                                              : "funeos: bluetooth headset output off\n");
        if (m_.window != BtWindow::None)
            close_window();
        end_bonding();
        m_.pending = BtWindow::None;
        m_.pair_target.clear();
        for (auto& d : m_.devices)
            if (d.window_paired && !mine(d)) {
                d.window_paired = d.source_paired = false;
                if (d.path != m_.last_phone)
                    remove_device(d.path, "scope exit before its services");
            }
        run_clear();
        watch_ = Watch();
        handoff_ = Handoff();
        fast(false, now);
        close_sinks("scope exit");
        for (auto& d : m_.devices)
            if (d.connected && !candidate(d) && held_as(d.path) == BtHold::None) {
                src_unbook(d.path);
                call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
            }
    }
    profile(m_.companion);
    if (!applied_ || applied_list_ != allow_list()) {
        policy(false, now);
        return;
    }
    if (!trust_targeted())
        trust_sync(now);
    after_retarget(now);
}

void BtCore::link_cut(int64_t now)
{
    cut_due_ = false;
    if (!m_.link || m_.role != BtRole::Receiver)
        return;
    log_event("funeos: bluetooth page exit, linked phone kept\n");
    if (m_.window != BtWindow::None && m_.window != BtWindow::Companion)
        close_window();
    end_bonding();
    if (m_.pending != BtWindow::Companion)
        m_.pending = BtWindow::None;
    m_.pair_target.clear();
    for (auto& d : m_.devices)
        if (d.window_paired && !mine(d)) {
            d.window_paired = d.source_paired = false;
            if (d.path != m_.last_phone)
                remove_device(d.path, "scope exit before its services");
        }
    if (run_.active && run_.target != m_.last_phone)
        run_clear();
    handoff_ = Handoff();
    for (auto& d : m_.devices)
        if (d.connected && d.path != m_.last_phone && !candidate(d) && held_as(d.path) == BtHold::None) {
            src_unbook(d.path);
            call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
        }
    dirty_ = true;
}

void BtCore::after_retarget(int64_t now)
{
    if (none_role() && !none_ && !bals_window_ && !menu_hold()) {
        go_none(now);
        return;
    }
    if (!none_role() && none_)
        begin_switch(m_.role, "", m_.role == BtRole::Headphones, now);
}

void BtCore::go_none(int64_t now)
{
    if (port_.run({"role", "none"}, nullptr) != 0) {
        if (!port_.stopping())
            printf("funeos: bluetooth role none failed\n");
        fail(BtRow::Bluealsad, now);
        return;
    }
    daemon_pct_ = -1;
    none_ = true;
    rx_run_ = false;
    bals_window_ = bals_restore_ = false;
    ready_ = true;
    next_headset_.clear();
    again_ = Again();
    m_.up = true;
    m_.switching = m_.role_switch = false;
    fails_ = 0;
    dirty_ = true;
    log_event("funeos: bluetooth role none, companion only\n");
    ready();
    stack_ready(now);
    if (m_.pending == BtWindow::Companion) {
        m_.pending = BtWindow::None;
        companion_open(now);
    }
}

void BtCore::companion_pairing(bool open, int64_t now)
{
    dirty_ = dirty_ || m_.code_late;
    m_.code_late = false;
    if (!open) {
        close_companion("", true, true);
        return;
    }
    if (!m_.companion) {
        log_event("funeos: bluetooth companion window dropped, PHONE APP off\n");
        return;
    }
    if (m_.window == BtWindow::Receiver || m_.window == BtWindow::Source || m_.pending == BtWindow::Receiver ||
        m_.pending == BtWindow::Source || both()) {
        printf("funeos: bluetooth companion window refused, another window open\n");
        return;
    }
    if (m_.window == BtWindow::Companion) {
        early_no_.clear();
        return;
    }
    if (!ready_ || sw_.active || exiting_) {
        m_.pending = BtWindow::Companion;
        dirty_ = true;
        return;
    }
    companion_open(now);
}

void BtCore::companion_open(int64_t now)
{
    if (bals_restore_) {
        bals_restore_ = false;
        bals_window_ = true;
    }
    if (has_all(m_.uuids, kRunUuids) || bals_window_) {
        open_companion(now);
        return;
    }
    log_event("funeos: bluetooth companion window, sink record first\n");
    m_.pending = BtWindow::Companion;
    begin_switch(m_.role, next_headset(), false, now, true);
}

void BtCore::open_companion(int64_t now)
{
    m_.window = BtWindow::Companion;
    m_.window_end = now + kBtWindowMs;
    early_no_.clear();
    m_.pair_target.clear();
    bonded_at_open_.clear();
    for (auto& d : m_.devices) {
        int err = 0;
        if (d.paired && code_key(d.path, err) == BondKey::Code)
            bonded_at_open_.insert(d.path);
    }
    approved_.clear();
    m_.approved.clear();
    approved_at_ = -1;
    if (!key_sync()) {
        printf("funeos: bluetooth companion window refused, no key watch\n");
        window_refused(BtWindow::Companion);
        close_companion("");
        key_sync();
        return;
    }
    agent_sync();
    pairable_sync();
    adapter_set("Discoverable", true);
    log_event("funeos: bluetooth companion window open\n");
    dirty_ = true;
}

void BtCore::close_companion(const std::string& keep, bool live, bool quiet)
{
    bool open = m_.window == BtWindow::Companion;
    if (m_.pending == BtWindow::Companion) {
        m_.pending = BtWindow::None;
        dirty_ = true;
    }
    if (bals_window_) {
        bals_window_ = false;
        bals_restore_ = live;
    }
    if (repair_.app) {
        repair_.app = !quiet;
        repair_end(false, "companion window closed");
    }
    if (!live || exiting_)
        early_flush("stack down");
    std::string asked = early_;
    bool say = !asked.empty() && (!quiet || approved_ == asked), lost = false;
    if (!live || (!both() && (held_dev_ != m_.bonding || held_dev_ == early_ || exiting_)))
        lost = refuse_held("companion window closed");
    if (!early_.empty())
        lost = early_drop(true, "companion window closed");
    if (say || lost)
        early_say(asked, lost ? kUnpaired : kNotPaired);
    approved_.clear();
    m_.approved.clear();
    approved_at_ = -1;
    bonded_at_open_.clear();
    if (!open)
        return;
    m_.window = BtWindow::None;
    dirty_ = true;
    log_event("funeos: bluetooth companion window closed\n");
    if (!live)
        return;
    agent_sync();
    adapter_set("Discoverable", false);
    pairable_sync();
    for (auto& d : m_.devices)
        if (d.connected && !candidate(d) && !role_peer(d) && d.path != keep && d.path != m_.bonding &&
            held_as(d.path) == BtHold::None) {
            src_unbook(d.path);
            call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
        }
}

void BtCore::menu_pairing(bool open, bool search, int64_t now)
{
    menu_search_ = open && search;
    if (m_.searched) {
        m_.searched = false;
        dirty_ = true;
    }
    m_.pair_timed_out.clear();
    dirty_ = true;
    if (!open) {
        m_.pin_needed.clear();
        if (both())
            menu_close();
        return;
    }
    if (hosted_ || (m_.role == BtRole::Receiver && !m_.live)) {
        printf("funeos: bluetooth pairing menu refused, %s\n", hosted_ ? "hosted" : "receiver out of scope");
        window_refused(BtWindow::Both);
        return;
    }
    if (m_.window == BtWindow::Both) {
        m_.window_end = now + kBtWindowMs;
        search_start(true, now);
        return;
    }
    close_companion("");
    if (m_.window != BtWindow::None || (sw_.active && sw_.window != BtWindow::None))
        close_window();
    if (held_ && held_stored_)
        refuse_held("pairing menu opened");
    if (kept_ == Kept::Search || kept_ == Kept::Pair) {
        kept_ = Kept::None;
        kept_path_.clear();
    }
    m_.pending = BtWindow::Both;
    dirty_ = true;
}

void BtCore::menu_open(int64_t now)
{
    if (m_.role == BtRole::Receiver && none_role()) {
        m_.pending = BtWindow::None;
        window_refused(BtWindow::Both);
        return;
    }
    if (none_ || rx_run_ != (m_.role == BtRole::Receiver)) {
        log_event("funeos: bluetooth pairing menu, both records first\n");
        begin_switch(m_.role, "", false, now);
        return;
    }
    m_.pending = BtWindow::None;
    m_.window = BtWindow::Both;
    m_.window_end = now + kBtWindowMs;
    m_.pair_failed.clear();
    m_.connect_failed.clear();
    if (!pair_held())
        m_.pair_target.clear();
    left_.clear();
    dirty_ = true;
    if (!key_sync()) {
        printf("funeos: bluetooth pairing menu refused, no key watch\n");
        window_refused(BtWindow::Both);
        menu_close();
        key_sync();
        return;
    }
    agent_sync();
    pairable_sync();
    adapter_set("Discoverable", true);
    log_event("funeos: bluetooth pairing menu open\n");
    search_start(menu_search_, now);
}

void BtCore::menu_close()
{
    if (m_.pending == BtWindow::Both) {
        m_.pending = BtWindow::None;
        dirty_ = true;
    }
    if (m_.window != BtWindow::Both)
        return;
    refuse_held("pairing menu closed");
    repair_end(false, "window closed");
    end_shown();
    sw_.pair.clear();
    if (kept_ == Kept::Pair) {
        kept_ = Kept::None;
        kept_path_.clear();
    }
    for (BtDevice& d : m_.devices)
        if (d.window_paired && !d.source_paired && d.path != m_.bonding && !removing_.count(d.path))
            menu_drop(d, "pairing menu closed");
    m_.window = BtWindow::None;
    search_ = false;
    search_sync(ticked_);
    search_resume(ticked_);
    adapter_set("Discoverable", false);
    if (!pair_held())
        m_.pair_target.clear();
    agent_sync();
    pairable_sync();
    std::set<std::string> left;
    left.swap(left_);
    if (!none_role())
        for (const std::string& p : left) {
            const BtDevice* d = dev(p);
            if (d && d->connected && p != m_.bonding && !candidate(*d) && !role_peer(*d) &&
                held_as(p) == BtHold::None)
                disconnect(p);
        }
    log_event("funeos: bluetooth pairing menu closed\n");
    dirty_ = true;
}

void BtCore::menu_reset()
{
    search_ = disc_ = m_.searching = false;
    search_end_ = menu_tail_ = -1;
    menu_devs_.clear();
    left_.clear();
}

void BtCore::menu_drop(BtDevice& d, const char* why)
{
    std::string path = d.path;
    d.window_paired = d.source_paired = false;
    remove_device(path, why);
    clear_device(path);
}

bool BtCore::menu_late(const BtDevice& d) const
{
    auto it = menu_devs_.find(d.path);
    return it != menu_devs_.end() && d.window_paired && d.paired && !d.resolved && !d.uuids.empty() &&
           d.paired_at >= 0 && (it->second || bt_source(d) || bt_sink(d)) && !no_list(d) && !removing_.count(d.path) &&
           !gated();
}

bool BtCore::mine(const BtDevice& d) const { return d.source_paired || (hosted_ && own(d.path)); }

bool BtCore::no_list(const BtDevice& d) const
{
    return d.uuids.empty() || (mine(d) && !d.resolved && !bt_source(d) && !bt_sink(d));
}

int64_t BtCore::list_due(const BtDevice& d) const
{
    if (!d.window_paired || !d.paired || d.paired_at < 0 || !no_list(d) || removing_.count(d.path) ||
        (mine(d) && gated()))
        return -1;
    return d.list_by > d.paired_at ? d.list_by : d.paired_at + (d.connected || !mine(d) ? kBtResolveMs : kBtGoneMs);
}

void BtCore::guess_sink(BtDevice& d)
{
    int i = known_at(d.path);
    bool to = i >= 0 && (known_[i].kind == BtWay::To || known_[i].way == BtWay::To);
    if (!d.paired || !d.bonded || d.window_paired || !d.uuids.empty() || (!to && ((d.cls >> 8) & 0x1f) != 0x04) ||
        app_phone(d) || unanswered(d.path) || removing_.count(d.path))
        return;
    d.uuids.push_back(kBtSinkUuid);
    d.guess = true;
}

void BtCore::list_none(BtDevice& d, int64_t now)
{
    bool menu = menu_devs_.erase(d.path) != 0;
    if (menu)
        menu_tail_ = now + kBtGoneMs;
    log_event("funeos: bluetooth %s kept as headphones at %lld ms, no services listed yet, link %s\n",
              bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(), (long long)now,
              d.connected ? "up" : "down");
    d.uuids.push_back(kBtSinkUuid);
    d.guess = true;
    d.window_paired = false;
    left_.erase(d.path);
    way_next_.erase(d.path);
    if (m_.pair_target == d.path)
        m_.pair_target.clear();
    known_top(d);
    if (m_.window == BtWindow::Source)
        close_window();
    if (act_at_ > d.paired_at && act_dev_ != d.path) {
        d.source_paired = false;
        dirty_ = true;
        return;
    }
    headset_bond(d, menu);
}

void BtCore::list_again(BtDevice& d, int64_t now)
{
    if (d.window_paired && mine(d))
        d.list_by = now + kBtGoneMs;
    if (!d.guess || d.list_asked || hosted_ || !d.paired || cut_.count(d.path) || removing_.count(d.path) ||
        d.path != allowed_headset_ || m_.role != BtRole::Headphones || !m_.output_bt || none_role() || !ready_ ||
        sw_.active || gated() || suspending() || run_.active)
        return;
    d.list_asked = true;
    if (searching())
        resume_later(d.path, Kind::Once);
    else
        run_start(Kind::Once, d.path, now + kBtGoneMs, now);
}

bool BtCore::tapped(const std::string& path) const
{
    auto it = menu_devs_.find(path);
    return it != menu_devs_.end() && it->second;
}

bool BtCore::pair_hangs() const
{
    return !hosted_ && m_.window != BtWindow::Source && !pairs_.empty() && pair_by_ >= 0 && !source_held();
}

int64_t BtCore::join_end(const BtDevice& d) const
{
    if (held_ && held_dev_ == d.path && held_win_ == BtWindow::Both)
        return held_by_ < 0 ? ticked_ + board::kBtAskMs : held_by_;
    if (removing_.count(d.path) || tapped(d.path) || (held_ && held_dev_ == d.path))
        return -1;
    if (d.window_paired && d.paired_at >= 0)
        return d.paired_at + kBtJoinMs;
    return d.connected && !d.paired && d.connected_at >= 0 ? d.connected_at + kBtJoinMs : -1;
}

void BtCore::search_start(bool again, int64_t now)
{
    search_asked_ = again;
    search_ = again || !playing();
    search_end_ = -1;
    if (search_ && run_.active) {
        if (run_.kind == Kind::Phone && run_.origin != Origin::Loss)
            entry_ = entry_ || run_.origin == Origin::Entry;
        else
            resume_later(run_.target, run_.kind);
        run_clear();
    }
    search_sync(now);
}

void BtCore::search_sync(int64_t now)
{
    bool on = m_.window == BtWindow::Both && search_;
    for (const BtDevice& d : m_.devices)
        on = on && now >= join_end(d);
    if (on && !disc_ && pairs_.empty() && !m_.adapter.empty()) {
        call(kBluez, m_.adapter, "org.bluez.Adapter1", "StartDiscovery");
        disc_ = true;
        search_end_ = -1;
    }
    if (on && disc_ && !playing())
        search_end_ = -1;
    else if (on && disc_ && search_end_ < 0)
        search_end_ = search_asked_ ? now + kBtSearchMs : now;
    if (on && disc_ && search_end_ >= 0 && now >= search_end_) {
        log_event("funeos: bluetooth search done, music plays over bluetooth\n");
        search_ = on = false;
        m_.searched = search_asked_;
        dirty_ = true;
    }
    if (!on && disc_) {
        if (!m_.adapter.empty())
            call(kBluez, m_.adapter, "org.bluez.Adapter1", "StopDiscovery");
        disc_ = false;
        search_end_ = -1;
    }
    bool searching = m_.window == BtWindow::Both && search_;
    if (m_.searching != searching) {
        m_.searching = searching;
        dirty_ = true;
    }
    if (!search_ && m_.window == BtWindow::Both)
        search_resume(now);
}

void BtCore::resume_later(const std::string& path, Kind k)
{
    search_resume_ = path;
    search_kind_ = k;
}

void BtCore::search_resume(int64_t now)
{
    if (search_resume_.empty() || searching() || (sw_.active && sw_.window == BtWindow::Source))
        return;
    std::string path = search_resume_;
    search_resume_.clear();
    if (m_.role == BtRole::Headphones)
        run_start(search_kind_ == Kind::Phone ? Kind::Once : search_kind_, path, now, now);
    else if (m_.live && !m_.link && path == m_.last_phone && path != phone_held_)
        run_start(Kind::Phone, path, now, now);
}

bool BtCore::refuse_held(const char* why)
{
    if (!held_)
        return false;
    bool lost = false;
    if (held_bond_) {
        if (ask_auth_)
            port_.agent_reply(ask_auth_, false, "");
        if (held_stored_) {
            log_info("funeos: bluetooth pairing from %s not answered, asked again later\n",
                     bt_masked(held_dev_).c_str());
        } else if (held_dev_ == early_) {
            lost = early_drop(true, why);
        } else {
            BtDevice* d = dev(held_dev_);
            if (d && m_.window == BtWindow::Both) {
                menu_drop(*d, why);
            } else {
                if (d)
                    d->window_paired = false;
                remove_device(held_dev_, why);
            }
        }
    } else {
        port_.agent_reply(held_, false, "");
    }
    held_end();
    return lost;
}

void BtCore::held_end(const char* value)
{
    BtEvent e;
    e.type = BtEvent::ConfirmEnd;
    e.path = held_dev_;
    e.token = held_;
    e.value = value;
    e.ask = held_ask_;
    ev_.push_back(e);
    held_reset();
}

void BtCore::held_reset()
{
    held_ = 0;
    held_dev_.clear();
    held_win_ = BtWindow::None;
    held_ask_ = BtAsk::Code;
    held_by_ = -1;
    held_bond_ = held_stored_ = held_again_ = false;
    ask_auth_ = 0;
    ask_uuid_.clear();
}

bool BtCore::source_held() const { return (held_ && held_win_ == BtWindow::Source) || !shown_.empty(); }

bool BtCore::pair_held() const { return !m_.pair_target.empty() && pairing(m_.pair_target); }

void BtCore::source_end(int64_t now)
{
    if (pair_by_ >= 0)
        pair_by_ = std::max(pair_by_, now + kBtResolveMs);
    if (m_.window == BtWindow::Source && !source_held() && !pair_held())
        m_.window_end = std::max(m_.window_end, now + kBtResolveMs);
}

void BtCore::held_tick(int64_t now)
{
    if (!held_ || (!held_radio() && !held_bond_))
        return;
    if (held_by_ < 0) {
        held_by_ = now + (held_bond_ ? kBtAgentMs : board::kBtAskMs);
    } else if (now >= held_by_ && !held_bond_) {
        ask_late(now);
    } else if (now >= held_by_) {
        std::string path = held_dev_, app = path == early_ ? path : std::string();
        bool menu = app.empty() && m_.window == BtWindow::Both && !held_stored_, again = held_again_;
        printf("funeos: bluetooth pairing timed out before the answer\n");
        bool lost = refuse_held("not answered in time");
        if (menu)
            pair_say(path, again ? kUnpaired : "timed out");
        if (!app.empty()) {
            if (lost)
                early_say(app, kUnpaired);
            m_.code_late = true;
            close_companion("");
        }
        if (m_.window == BtWindow::Both)
            m_.window_end = std::max(m_.window_end, now + kBtWindowMs);
    }
}

bool BtCore::held_radio() const { return held_win_ == BtWindow::Source || held_win_ == BtWindow::Both; }

void BtCore::ask_late(int64_t now)
{
    std::string path = held_dev_;
    bool pin = held_ask_ == BtAsk::Pin;
    const BtDevice* d = dev(path);
    printf("funeos: bluetooth %s question for %s timed out after %d s\n", pin ? "pin" : "code",
           bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str(), board::kBtAskMs / 1000);
    port_.agent_reply(held_, false, "");
    held_end("timed out");
    m_.pair_timed_out = path;
    if (pin)
        m_.pin_needed.insert(path);
    pair_say(path, "timed out");
    source_end(now);
    if (m_.window == BtWindow::Both)
        m_.window_end = std::max(m_.window_end, now + kBtWindowMs);
}

void BtCore::pair_say(const std::string& path, const char* say)
{
    BtEvent e;
    e.type = BtEvent::PairFailed;
    e.path = path;
    e.value = say;
    e.window = m_.window == BtWindow::Source ? BtWindow::Source : BtWindow::Both;
    ev_.push_back(e);
    dirty_ = true;
}

void BtCore::end_shown()
{
    if (shown_.empty())
        return;
    BtEvent e;
    e.type = BtEvent::ConfirmEnd;
    e.path = shown_;
    e.ask = BtAsk::Show;
    ev_.push_back(e);
    shown_.clear();
    dirty_ = true;
}

void BtCore::source_ended(const std::string& path, int64_t now)
{
    if (held_ && held_win_ == BtWindow::Source && held_dev_ == path)
        refuse_held("search ended");
    if (shown_ == path)
        end_shown();
    source_end(now);
}

void BtCore::drop_held()
{
    refuse_held("pairing window closed");
    approved_.clear();
    m_.approved.clear();
    approved_at_ = -1;
}

int64_t BtCore::window_due() const
{
    if (m_.window == BtWindow::None)
        return -1;
    if (m_.window == BtWindow::Source)
        return source_held() ? -1 : pair_held() ? std::max(m_.window_end, pair_by_) : m_.window_end;
    if (held_ || (m_.window == BtWindow::Both && (pair_held() || !shown_.empty())))
        return -1;
    if (!repair_.dev.empty())
        return m_.window_end + kBtResolveMs;
    if (approved_at_ >= 0)
        return std::max(m_.window_end, approved_at_ + kBtResolveMs);
    return m_.window_end;
}

bool BtCore::kept(const std::string& path) const
{
    return bonded_at_open_.count(path) || path == m_.companion_phone || path == held_bind_ || path == m_.last_phone ||
           path == m_.last_headset;
}

void BtCore::remove_device(const std::string& path, const char* why)
{
    const BtDevice* f = dev(path);
    printf("funeos: bluetooth forget %s (%s)\n",
           bt_masked(f && !f->address.empty() ? f->address.c_str() : path.c_str()).c_str(), why);
    if (f && !m_.adapter.empty()) {
        if (uint32_t id = call(kBluez, m_.adapter, "org.bluez.Adapter1", "RemoveDevice", {BtArg::path(path)}))
            removes_[id] = path;
    }
    removing_.insert(path);
    menu_devs_.erase(path);
    keyless_.erase(path);
    key_once_.erase(path);
    cut_.erase(path);
    trust_drop(path);
    dirty_ = true;
}

void BtCore::key_missing(const std::string& path, bool user)
{
    const BtDevice* d = dev(path);
    if (hosted_ || !d || !d->paired || removing_.count(path) || refused("forget"))
        return;
    bool listed = false;
    bool auth = port_.link_auth(d->address, listed);
    bool asked = user;
    const char* count = user ? "counted twice, forgetting" : "not counted (automatic)";
    if (user && cut_.count(path)) {
        count = "not counted (our disconnect)";
        user = false;
    } else if (user && auth) {
        count = "not counted (authenticated link)";
        user = false;
    } else if (user && key_once_.insert(path).second) {
        count = "counted once, bond kept";
        user = false;
    }
    printf("funeos: bluetooth key missing %s, acl %s, auth %s, %s\n",
           bt_masked(d->address.empty() ? path.c_str() : d->address.c_str()).c_str(), listed ? "up" : "down",
           auth ? "on" : "off", count);
    BtEvent e;
    e.type = BtEvent::KeyMissing;
    e.path = path;
    e.value = d->alias.empty() ? d->address : d->alias;
    e.user = user;
    ev_.push_back(e);
    if (!user) {
        if (asked)
            m_.connect_failed = path;
        else
            m_.connect_fails++;
        dirty_ = true;
        return;
    }
    forget(path, "key missing");
    if (removing_.count(path))
        keyless_.insert(path);
}

bool BtCore::companion_bond(BtDevice& d, int64_t now)
{
    if (d.path != approved_) {
        if (d.path != early_ && (!kept(d.path) || unanswered(d.path)))
            remove_device(d.path, "window not approved");
        return false;
    }
    if (!pend_set(d.path, false) || !ask_set(d.path, false)) {
        early_fail("pairing record not cleared", "pairing not saved");
        return false;
    }
    early_reset();
    removing_.erase(d.path);
    d.window_paired = false;
    for (BtPcm& c : m_.pcms)
        if (c.device == d.path)
            pcm_ready(c);
    remove_owed_.erase(con::path_addr(d.path));
    if (d.path == m_.companion_phone) {
        close_companion(d.path);
        bind_events(d.path, d.path);
        return false;
    }
    if (d.resolved && bt_sink_only(d)) {
        if (held_bind_ == d.path)
            drop_hold();
        if (sink_check_ == d.path) {
            sink_check_.clear();
            sink_prev_.clear();
        }
        close_companion(d.path);
        headset_bond(d);
        return true;
    }
    if (held_bind_ != d.path)
        end_hold();
    std::string previous = approved_prev_;
    sink_check_.clear();
    sink_prev_.clear();
    if (d.resolved) {
        drop_hold();
        m_.companion_phone = d.path;
        close_companion(previous);
        log_event("funeos: bluetooth companion bound by a bond\n");
        bind_events(d.path, previous);
        return false;
    }
    held_bind_ = d.path;
    hold_until_ = now + kBtResolveMs;
    sink_check_ = d.path;
    sink_prev_ = previous;
    close_companion(previous);
    log_event("funeos: bluetooth companion bound by a bond, held until its services resolve\n");
    dirty_ = true;
    return false;
}

void BtCore::bind_events(const std::string& path, const std::string& previous)
{
    post(BtEvent::Paired, path);
    BtEvent e;
    e.type = BtEvent::Rebind;
    e.path = path;
    e.value = previous;
    ev_.push_back(e);
}

void BtCore::end_hold()
{
    if (held_bind_.empty())
        return;
    std::string path = held_bind_;
    held_bind_.clear();
    hold_until_ = -1;
    m_.companion_phone = path;
    dirty_ = true;
    bind_events(path, sink_prev_);
}

void BtCore::drop_hold()
{
    held_bind_.clear();
    hold_until_ = -1;
}

void BtCore::bond_gone(const std::string& path, bool record)
{
    if (record) {
        pend_set(path, false);
        ask_set(path, false);
        ask_quiet_.erase(path);
        remove_owed_.erase(con::path_addr(path));
        known_drop(path);
    }
    code_hinted_.erase(path);
    if (path == held_bind_)
        drop_hold();
    if (path == sink_check_) {
        sink_check_.clear();
        sink_prev_.clear();
    }
}

void BtCore::pair_confirm(uint32_t token, bool yes, int64_t now, bool hand)
{
    if (!held_ || token != held_) {
        printf("funeos: bluetooth confirm answer %s after the request ended\n", yes ? "yes" : "no");
        return;
    }
    if (held_radio()) {
        bool ok = yes && held_ask_ == BtAsk::Code;
        port_.agent_reply(token, ok, "");
        log_event("funeos: bluetooth %s %s %s\n", held_win_ == BtWindow::Both ? "device" : "search",
                  held_ask_ == BtAsk::Pin ? "pin" : "confirm", ok ? "accepted" : "rejected");
        if (held_win_ == BtWindow::Both)
            m_.window_end = now + kBtWindowMs;
        held_reset();
        source_end(now);
        dirty_ = true;
        return;
    }
    if (held_bond_ && held_stored_ && !yes && !hand) {
        refuse_held("refused on the panel");
        return;
    }
    if (held_bond_ && held_dev_ == early_) {
        early_answer(yes, now, hand);
        return;
    }
    if (held_bond_) {
        if (m_.window == BtWindow::Both)
            m_.window_end = now + kBtWindowMs;
        bond_answer(yes, now);
        return;
    }
    port_.agent_reply(token, yes, "");
    bool receiver = m_.window == BtWindow::Receiver || (!m_.bonding.empty() && held_dev_ == m_.bonding);
    bool refused = !yes && !m_.bonding.empty() && held_dev_ == m_.bonding;
    if (yes && receiver) {
        remove_owed_.erase(con::path_addr(held_dev_));
        m_.bonding = held_dev_;
        key_owed_ = true;
        const BtDevice* b = dev(held_dev_);
        bond_link_ = b && b->connected ? b->connected_at : -1;
        m_.pair_confirms++;
        bonding_end_ = std::max(m_.window == BtWindow::Receiver ? m_.window_end : bonding_end_, now + kBtResolveMs);
        if (m_.window == BtWindow::Receiver) {
            adapter_set("Discoverable", false);
            m_.window = BtWindow::None;
            m_.pair_target.clear();
        }
        BtDevice* d = dev(held_dev_);
        if (d && d->paired && !d->window_paired && has(d->uuids, kBtSourceUuid)) {
            pick_bond(*d, now);
            post(BtEvent::Paired, held_dev_);
        } else if (d && d->paired && !d->window_paired && m_.role == BtRole::Receiver &&
                   has(d->uuids, kBtSinkUuid)) {
            headset_bond(*d);
        } else if (d && d->paired && !d->window_paired) {
            post(BtEvent::PairFailed, held_dev_);
        }
    }
    log_event("funeos: bluetooth pairing confirm %s\n", yes ? "accepted" : "rejected");
    held_reset();
    if (refused)
        end_bonding();
    dirty_ = true;
}

void BtCore::pair_pin(uint32_t token, const std::string& pin, int64_t now)
{
    if (!held_ || token != held_ || held_ask_ != BtAsk::Pin) {
        printf("funeos: bluetooth pin answer after the request ended\n");
        return;
    }
    bool ok = !pin.empty() && pin.size() <= 16 &&
              std::all_of(pin.begin(), pin.end(), [](char c) { return c >= '0' && c <= '9'; });
    std::string path = held_dev_;
    bool came = held_win_ == BtWindow::Both, saved = !ok || !came || ask_set(path, false);
    if (ok && saved)
        port_.agent_reply(token, true, pin);
    else
        port_.agent_reply(token, false, std::string());
    const BtDevice* d = dev(held_dev_);
    const char* at = d && !d->address.empty() ? d->address.c_str() : held_dev_.c_str();
    if (ok && saved)
        log_event("funeos: bluetooth pin answered for %s\n", bt_masked(at).c_str());
    else
        printf("funeos: bluetooth pin for %s refused, %s\n", bt_masked(at).c_str(),
               ok ? "ask list not written" : "not 1 to 16 digits");
    held_reset();
    dirty_ = true;
    if (!came) {
        tap_.typed = tap_.typed || (ok && tap_.path == path);
        source_end(now);
    } else if (ok && saved) {
        pin_bond(path, now);
    } else {
        m_.window_end = now + kBtWindowMs;
        m_.pair_failed = path;
        pair_say(path, ok ? "pairing not saved" : kNotPaired);
    }
}

void BtCore::pin_request(uint32_t token, const std::string& device)
{
    const BtDevice* d = dev(device);
    std::string at = bt_masked(d && !d->address.empty() ? d->address.c_str() : device.c_str());
    const char* why = nullptr;
    if (held_ || repair_.token)
        why = "an ask waits for the answer";
    else if (!pairs_.empty())
        why = "a pairing of ours runs";
    else if (!d)
        why = "no such device";
    else if (ends_.count(device))
        why = "its last request still ends";
    else if (removing_.count(device) || pend(device))
        why = "being removed";
    if (why) {
        port_.agent_reply(token, false, "");
        printf("funeos: bluetooth pin request from %s refused, %s\n", at.c_str(), why);
        m_.pair_failed = device;
        pair_say(device, kNotPaired);
        return;
    }
    if (m_.pair_timed_out == device)
        m_.pair_timed_out.clear();
    if (m_.pair_failed == device)
        m_.pair_failed.clear();
    held_ = token;
    held_dev_ = device;
    held_win_ = BtWindow::Both;
    held_ask_ = BtAsk::Pin;
    held_by_ = -1;
    BtEvent e;
    e.type = BtEvent::Confirm;
    e.path = device;
    e.value = d->alias.empty() ? d->address : d->alias;
    e.token = token;
    e.ask = BtAsk::Pin;
    e.window = BtWindow::Both;
    ev_.push_back(e);
    log_event("funeos: bluetooth device pin request from %s\n", at.c_str());
    dirty_ = true;
}

void BtCore::pin_bond(const std::string& path, int64_t now)
{
    const BtDevice* d = dev(path);
    remove_owed_.erase(con::path_addr(path));
    m_.bonding = path;
    key_owed_ = true;
    bond_link_ = d && d->connected ? d->connected_at : -1;
    m_.pair_confirms++;
    bonding_end_ = now + 2 * kBtResolveMs;
    menu_devs_[path] = false;
    search_resume_.clear();
    menu_close();
    pin_typed_ = path;
    pin_key_ = -1;
}

void BtCore::bond_fail(bool wrong)
{
    std::string path = m_.bonding;
    if (path != pin_typed_) {
        post(BtEvent::PairFailed, path);
        end_bonding();
        return;
    }
    const BtDevice* d = dev(path);
    printf("funeos: bluetooth pairing of %s failed after its pin, %s\n",
           bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str(),
           wrong ? "no key" : "not paired in time");
    menu_devs_.erase(path);
    m_.pair_failed = path;
    if (wrong)
        m_.pin_needed.insert(path);
    end_bonding();
    pair_say(path, wrong ? "pin needed" : kNotPaired);
}

void BtCore::show_cancel(const std::string& path)
{
    if (shown_.empty() || path != shown_)
        return;
    log_event("funeos: bluetooth shown code cancelled\n");
    call(kBluez, shown_, "org.bluez.Device1", "CancelPairing");
}

void BtCore::end_bonding()
{
    if (m_.bonding.empty())
        return;
    if (held_ && held_dev_ == m_.bonding && m_.window != BtWindow::Receiver)
        refuse_held("pairing ended");
    m_.bonding.clear();
    pin_typed_.clear();
    bonding_end_ = bond_link_ = -1;
    key_owed_ = false;
    pairable_sync();
    dirty_ = true;
}

const char* BtCore::agent_cap() const
{
    bool con = cpair_.open && !con_window_open();
    return m_.window == BtWindow::Companion || con || tap_.code ? "DisplayYesNo" : "NoInputNoOutput";
}

void BtCore::agent_sync()
{
    const char* cap = agent_cap();
    if (hosted_ || !bluez_ || agent_cap_ == cap)
        return;
    if (!agent_cap_.empty())
        call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent", {BtArg::path(kAgent)});
    agent_cap_ = cap;
    agent_call_ = call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                       {BtArg::path(kAgent), BtArg::str(cap)});
    call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", {BtArg::path(kAgent)});
    log_event("funeos: bluetooth agent %s\n", cap);
}

bool BtCore::key_sync()
{
    bool up = !hosted_ && !m_.adapter.empty();
    bool on = up && m_.adapter == "/org/bluez/hci0";
    if (!on && !keys_)
        return !up;
    if (!on)
        repair_end(false, "key watch off");
    else if (m_.window == BtWindow::None && m_.bonding.empty() && !cpair_.open)
        repair_end(false, "pairing states ended");
    keys_ = on;
    return port_.key_watch(on) && on == up;
}

bool BtCore::asks(const BtDevice& d) const
{
    return d.window_paired && takes_phones() && d.path != m_.bonding && !removing_.count(d.path) &&
           !(m_.window == BtWindow::Both && d.source_paired);
}

bool BtCore::ask_unresolved(const BtDevice& d) const
{
    return d.paired && !d.resolved && !no_list(d) && d.paired_at >= 0 && asks(d) &&
           !(held_bond_ && held_dev_ == d.path) && !gated();
}

void BtCore::ask_bond(BtDevice& d, bool replaces)
{
    if (held_ && held_dev_ == d.path)
        return;
    if (held_ && m_.window == BtWindow::Both) {
        menu_drop(d, "another pairing waits for the answer");
        return;
    }
    if (held_) {
        d.window_paired = false;
        remove_device(d.path, "another pairing waits for the answer");
        return;
    }
    if (!pend_set(d.path, true)) {
        d.window_paired = false;
        remove_device(d.path, "pairing record not written");
        BtEvent e;
        e.type = BtEvent::PairFailed;
        e.path = d.path;
        e.value = "pairing not saved";
        ev_.push_back(e);
        return;
    }
    ask_raise(d, replaces, false);
}

void BtCore::ask_stored(BtDevice& d, int64_t now)
{
    auto q = ask_quiet_.find(d.path);
    if (held_ || !d.paired || !asked(d.path) || bt_sink_only(d) || (q != ask_quiet_.end() && now < q->second) ||
        pend(d.path) || removing_.count(d.path) || m_.window == BtWindow::Receiver || both() ||
        m_.pending == BtWindow::Receiver || !trust_phones() || gated())
        return;
    ask_quiet_[d.path] = now + 2 * kBtAgentMs;
    ask_raise(d, true, true);
}

void BtCore::ask_raise(BtDevice& d, bool replaces, bool stored, uint32_t passkey)
{
    bool app = d.path == early_;
    held_ = kAskTokens | ++ask_seq_;
    held_dev_ = d.path;
    held_bond_ = true;
    held_stored_ = stored;
    held_again_ = replaces;
    BtEvent e;
    e.type = BtEvent::Confirm;
    e.path = d.path;
    e.value = d.alias.empty() ? d.address : d.alias;
    e.token = held_;
    e.passkey = passkey;
    e.code = app;
    e.window = app                             ? BtWindow::Companion
               : m_.window == BtWindow::Both ? BtWindow::Both
                                             : BtWindow::Receiver;
    e.replaces = replaces;
    ev_.push_back(e);
    log_event("funeos: bluetooth pairing from %s waits for the answer\n",
              bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str());
    dirty_ = true;
}

void BtCore::bond_answer(bool yes, int64_t now)
{
    std::string path = held_dev_, uuid = ask_uuid_;
    uint32_t auth = ask_auth_;
    bool stored = held_stored_, again = held_again_;
    held_reset();
    ask_quiet_.erase(path);
    BtDevice* d = dev(path);
    log_event("funeos: bluetooth pairing from %s %s\n",
              bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str(),
              yes ? "accepted" : "refused");
    if (!yes) {
        if (auth)
            port_.agent_reply(auth, false, "");
        if (d && m_.window == BtWindow::Both)
            menu_drop(*d, "refused on the panel");
        else
            remove_device(path, "refused on the panel");
        if (again && m_.window == BtWindow::Both)
            pair_say(path, kUnpaired);
        return;
    }
    if (!pend_set(path, false) || !ask_set(path, false)) {
        if (auth)
            port_.agent_reply(auth, false, "");
        remove_device(path, "pairing record not cleared");
        BtEvent e;
        e.type = BtEvent::PairFailed;
        e.path = path;
        e.value = "pairing not saved";
        ev_.push_back(e);
        return;
    }
    if (stored) {
        dirty_ = true;
        for (BtPcm& c : m_.pcms)
            if (c.device == path)
                pcm_ready(c);
        if (auth)
            port_.agent_reply(auth, authorize(path, uuid), "");
        return;
    }
    remove_owed_.erase(con::path_addr(path));
    m_.bonding = path;
    key_owed_ = false;
    bond_link_ = d && d->connected ? d->connected_at : -1;
    m_.pair_confirms++;
    bool menu = m_.window == BtWindow::Both;
    bonding_end_ = std::max(m_.window_end, now + kBtResolveMs);
    if (menu) {
        menu_devs_[path] = false;
        if (d)
            d->paired_at = now;
        search_resume_.clear();
        menu_close();
    } else {
        adapter_set("Discoverable", false);
        m_.window = BtWindow::None;
        m_.pair_target.clear();
    }
    dirty_ = true;
    if (d && d->bonded && !d->trusted && (!menu || (trust_phones() && !bt_sink_only(*d)))) {
        if (uint32_t id = set(kBluez, path, "org.bluez.Device1", "Trusted", BtArg::var(true))) {
            trust_.calls[id] = {path, true};
            m_.trust_writes++;
        }
    }
    if (d && d->resolved)
        check_device(*d, now);
    for (BtPcm& c : m_.pcms)
        if (c.device == path)
            pcm_ready(c);
    if (auth)
        port_.agent_reply(auth, authorize(path, uuid), "");
}

void BtCore::early_request(uint32_t token, const std::string& device, uint32_t passkey)
{
    BtDevice* d = dev(device);
    const char* why = nullptr;
    const char* say = kNotPaired;
    bool no = early_no_.count(con::path_addr(device)) != 0;
    bool own = !pend(device);
    if (no)
        why = "answered no in this window";
    else if (held_ || !early_.empty() || !repair_.dev.empty())
        why = "an ask waits for the answer";
    else if (!d)
        why = "no such device";
    else if (d->paired && bt_sink_only(*d))
        why = "headphones paired here";
    else if (removing_.count(device))
        why = "being removed";
    else if (ends_.count(device))
        why = "its last request still ends";
    else if (dialing(device))
        why = "a connect of ours runs";
    else if (!pend_set(device, true))
        why = say = "pairing not saved";
    if (!why && (d->paired || d->trusted)) {
        if (uint32_t id = set(kBluez, device, "org.bluez.Device1", "Trusted", BtArg::var(false))) {
            repair_.dev = device;
            repair_.own = own;
            repair_.app = true;
            repair_.token = token;
            repair_.passkey = passkey;
            repair_.call = id;
            trust_.calls[id] = {device, false};
            m_.trust_writes++;
            return;
        }
        why = "trust not written";
        if (own)
            pend_set(device, false);
    }
    if (!why) {
        early_ask(*d, token, passkey, own);
        return;
    }
    port_.agent_reply(token, false, "");
    printf("funeos: bluetooth companion request from %s refused, %s\n",
           bt_masked(d && !d->address.empty() ? d->address.c_str() : device.c_str()).c_str(), why);
    if (!held_ && !no)
        early_say(device, say);
}

void BtCore::early_ask(BtDevice& d, uint32_t token, uint32_t passkey, bool own)
{
    early_ = d.path;
    early_own_ = own;
    early_was_ = d.paired;
    early_key_ = false;
    port_.agent_reply(token, true, "");
    log_event("funeos: bluetooth companion confirm %06u from %s\n", passkey,
              bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str());
    ask_raise(d, false, false, passkey);
}

void BtCore::early_answer(bool yes, int64_t now, bool hand)
{
    std::string path = held_dev_, uuid = ask_uuid_;
    uint32_t auth = ask_auth_;
    held_reset();
    dirty_ = true;
    log_event("funeos: bluetooth companion confirm %s\n", yes ? "accepted" : "rejected");
    if (!yes) {
        if (auth)
            port_.agent_reply(auth, false, "");
        if (hand)
            early_no_.insert(con::path_addr(path));
        if (held_bind_ == path)
            drop_hold();
        if (early_drop(true, "refused on the panel"))
            early_say(path, kUnpaired);
        return;
    }
    approved_ = m_.approved = path;
    approved_prev_ = m_.companion_phone;
    approved_at_ = now;
    adapter_set("Discoverable", false);
    BtDevice* d = dev(path);
    if (d && d->paired && early_key_)
        companion_bond(*d, now);
    if (auth)
        port_.agent_reply(auth, authorize(path, uuid), "");
}

void BtCore::early_reset()
{
    early_.clear();
    early_own_ = early_was_ = early_key_ = false;
}

bool BtCore::early_drop(bool forget, const char* why, bool down)
{
    std::string path = early_;
    bool own = early_own_, was = early_was_, keep = own && was && !early_key_;
    early_reset();
    if (approved_ == path) {
        approved_.clear();
        m_.approved.clear();
        approved_at_ = -1;
    }
    dirty_ = true;
    if (keep) {
        ends_[path] = Ending{-1, down};
        if (!down)
            disconnect(path);
        return false;
    }
    if (!forget) {
        if (own)
            pend_set(path, false);
        return false;
    }
    if (BtDevice* d = dev(path))
        key_forget(*d, why);
    return was;
}

void BtCore::early_end(const std::string& device, bool forget, const char* why)
{
    std::string path = device;
    auto entry = ends_.find(path);
    bool page = entry != ends_.end() && entry->second.page;
    ends_.erase(path);
    bool shut = !forget && !pend_set(path, false);
    log_event("funeos: bluetooth %s from %s ended, old pairing %s\n", page ? "re-pair" : "companion pairing",
              bt_masked(path).c_str(),
              forget ? "removed" : shut ? "still recorded" : "kept");
    if (!forget) {
        for (BtPcm& c : m_.pcms)
            if (c.device == path)
                pcm_ready(c);
        return;
    }
    if (BtDevice* d = dev(path))
        key_forget(*d, why);
    if (page)
        pair_say(path, kUnpaired);
    else
        early_say(path, kUnpaired);
}

void BtCore::early_down(const std::string& path)
{
    auto e = ends_.find(path);
    if (e != ends_.end() && !e->second.down)
        e->second = Ending{-1, true};
}

void BtCore::early_flush(const char* why)
{
    early_key_ = !early_.empty();
    while (!ends_.empty())
        early_end(ends_.begin()->first, true, why);
}

void BtCore::early_tick(int64_t now)
{
    std::vector<std::string> late;
    for (auto& e : ends_) {
        if (e.second.by < 0)
            e.second.by = now + (e.second.down ? kBtDownMs : kBtDropMs);
        else if (now >= e.second.by)
            late.push_back(e.first);
    }
    for (const std::string& path : late) {
        if (ends_[path].down) {
            early_end(path, false, "");
            continue;
        }
        const BtDevice* d = dev(path);
        bool listed = false;
        port_.link_auth(con::path_addr(path), listed);
        if (listed || (d && d->connected))
            early_end(path, true, "link still up");
        else
            ends_[path] = Ending{now + kBtDownMs, true};
    }
}

std::string BtCore::early_ending(const std::string& address) const
{
    for (const auto& e : ends_)
        if (con::path_addr(e.first) == address)
            return e.first;
    return "";
}

void BtCore::early_fail(const char* why, const char* say, bool forget, bool down)
{
    std::string path = early_;
    bool yes = approved_ == path;
    const BtDevice* d = dev(path);
    printf("funeos: bluetooth companion pairing from %s failed, %s\n",
           bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str(), why);
    if (held_ && held_dev_ == path) {
        if (ask_auth_)
            port_.agent_reply(ask_auth_, false, "");
        held_end();
    }
    if (early_drop(forget || early_key_, why, down))
        say = kUnpaired;
    if (yes && m_.window == BtWindow::Companion)
        adapter_set("Discoverable", true);
    if (say)
        early_say(path, say);
}

void BtCore::early_say(const std::string& path, const char* say)
{
    BtEvent e;
    e.type = BtEvent::PairFailed;
    e.path = path;
    e.value = say;
    e.window = BtWindow::Companion;
    ev_.push_back(e);
    dirty_ = true;
}

bool BtCore::early_shut(const std::string& path) const
{
    auto names = [&](const std::string& p) {
        size_t at = p.rfind("/dev_");
        return at != std::string::npos && path.find(p.c_str() + at) != std::string::npos;
    };
    for (const auto& e : ends_)
        if (names(e.first))
            return true;
    return names(early_) || (repair_.app && names(repair_.dev));
}

bool BtCore::dialing(const std::string& path) const
{
    for (const auto& d : dials_)
        if (d.second == path)
            return true;
    return false;
}

bool BtCore::early_waits(const std::string& address) const
{
    return !early_.empty() && !early_key_ && con::path_addr(early_) == address;
}

bool BtCore::authorize(const std::string& device, const std::string& uuid)
{
    const auto& allow = m_.role == BtRole::Receiver ? kReceiverAllow : kHeadphonesAllow;
    const BtDevice* d = dev(device);
    bool saved = m_.output_bt && (device == allowed_headset_ || (device == m_.last_headset &&
                                                                   (allowed_headset_.empty() || !saved_up())));
    bool other = (!m_.last_phone.empty() && device != m_.last_phone && audio_up(m_.last_phone)) ||
                 (!handoff_.old.empty() && device == handoff_.old);
    bool gone = removing_.count(device) != 0 || unanswered(device) || unkept_.count(device);
    bool bonded = d && d->bonded, linked = !m_.link || device == m_.last_phone;
    bool who = !gone && (m_.role == BtRole::Receiver
                             ? !none_role() && linked && !other && bonded && !bt_sink_only(*d) && !wrong_role(*d)
                             : !device.empty() && (bonded || hosted_) &&
                                   (saved || device == m_.pair_target ||
                                    (m_.output_bt && has(d->uuids, kBtSinkUuid) && !candidate(*d) && !saved_up())) &&
                                   (hosted_ || !d || !wrong_role(*d)));
    bool silent = !who && d && this->saved(*d) && !none_role() && (m_.role == BtRole::Headphones || bt_sink(*d));
    bool ok = silent && (uuid.compare(0, 8, "0000110a") == 0 || uuid.compare(0, 8, "0000110b") == 0 ||
                         uuid.compare(0, 8, "0000110d") == 0);
    for (auto& a : allow)
        if (who && uuid.compare(0, 8, a) == 0)
            ok = true;
    if (!ok) {
        const char* why = "not a phone";
        if (silent)
            why = "linked with no audio";
        else if (who)
            why = "not on the allow list";
        else if (gone)
            why = "forgotten";
        else if (m_.role != BtRole::Receiver)
            why = "not the headset";
        else if (none_role())
            why = "receiver off";
        else if (!linked)
            why = "linked phone only";
        else if (!handoff_.old.empty() && device == handoff_.old)
            why = "handed off";
        else if (other)
            why = "another phone has audio";
        else if (!bonded)
            why = "not paired here";
        printf("funeos: bluetooth service %.8s from %s refused, %s\n", uuid.c_str(),
               bt_masked(d && !d->address.empty() ? d->address.c_str() : device.c_str()).c_str(), why);
    }
    return ok;
}

bool BtCore::pend(const std::string& path) const
{
    std::string a = con::path_addr(path);
    return !a.empty() && std::find(pend_.begin(), pend_.end(), a) != pend_.end();
}

bool BtCore::pend_set(const std::string& path, bool on) { return pend_addr(con::path_addr(path), on); }

bool BtCore::pend_addr(const std::string& a, bool on)
{
    if (a.empty())
        return false;
    if ((std::find(pend_.begin(), pend_.end(), a) != pend_.end()) == on)
        return true;
    std::vector<std::string> next = pend_;
    if (on)
        next.push_back(a);
    else
        next.erase(std::remove(next.begin(), next.end(), a), next.end());
    if (!con::write_list(con_paths().data() + "/bt/pairing.pending", con_uid_, next)) {
        printf("funeos: bluetooth pairing record write failed\n");
        return false;
    }
    pend_ = next;
    dirty_ = true;
    return true;
}

void BtCore::pend_sweep()
{
    if ((pend_.empty() && remove_owed_.empty()) || m_.adapter.empty())
        return;
    for (const BtDevice& d : m_.devices) {
        if (early_shut(d.path))
            continue;
        if (d.paired && !removing_.count(d.path) && pend(d.path))
            remove_device(d.path, "pairing not answered before a restart");
        else if (d.paired && !removing_.count(d.path) && remove_owed_.count(d.address))
            remove_device(d.path, "removal owed from before");
    }
}

bool BtCore::asked(const std::string& path) const
{
    std::string a = con::path_addr(path);
    return !a.empty() && std::find(ask_.begin(), ask_.end(), a) != ask_.end();
}

bool BtCore::unanswered(const std::string& path) const
{
    if (pend(path))
        return true;
    if (!asked(path))
        return false;
    for (const BtDevice& d : m_.devices)
        if (d.path == path)
            return !bt_sink_only(d);
    return true;
}

bool BtCore::by_hand(const std::string& path) const
{
    return hosted_ || (act_dev_ == path && act_at_ > turned_at_);
}

bool BtCore::app_phone(const BtDevice& d) const
{
    return (!m_.companion_phone.empty() && d.path == m_.companion_phone) ||
           (!held_bind_.empty() && d.path == held_bind_);
}

bool BtCore::plays_else(const std::string& path) const
{
    for (const BtPcm& c : m_.pcms)
        if (c.running && !stray(c) && c.device != path)
            return true;
    return false;
}

bool BtCore::pin_refused(BtDevice& d)
{
    if (hosted_ || d.path != pin_typed_)
        return false;
    if (pin_key_ >= 0 && pin_key_ < 3)
        return false;
    std::string path = d.path;
    printf("funeos: bluetooth pairing of %s removed, its key is not the pin's (type %d)\n", bt_masked(path).c_str(),
           pin_key_);
    d.window_paired = d.source_paired = false;
    end_bonding();
    key_forget(d, "not the pin's key");
    m_.pair_failed = path;
    pair_say(path, kNotPaired);
    return true;
}

int BtCore::known_at(const std::string& path) const
{
    std::string a = con::path_addr(path);
    for (size_t i = 0; i < known_.size(); i++)
        if (!a.empty() && known_[i].address == a)
            return (int)i;
    return -1;
}

void BtCore::known_save()
{
    auto word = [](BtWay w) { return w == BtWay::To ? "to" : w == BtWay::From ? "from" : "-"; };
    std::vector<std::string> lines = {"1"};
    for (const Known& k : known_)
        lines.push_back(k.address + " " + (k.both ? "both" : word(k.kind)) + " " + word(k.way));
    dirty_ = true;
    known_owed_ = !con::write_list(con_paths().data() + "/bt/devices", con_uid_, lines);
    if (known_owed_)
        printf("funeos: bluetooth device list write failed\n");
}

void BtCore::known_load()
{
    known_.clear();
    std::string f = con_paths().data() + "/bt/devices";
    int fd = con::open_trusted(f, con_uid_, true);
    known_file_ = fd >= 0;
    if (fd < 0)
        return;
    std::string text;
    char buf[1024];
    ssize_t n = 0;
    while (text.size() < 65536 && ((n = ::read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)))
        if (n > 0)
            text.append(buf, size_t(n));
    ::close(fd);
    if (n != 0) {
        printf("funeos: bluetooth %s dropped, %s\n", f.c_str(), n < 0 ? "read error" : "too long");
        known_file_ = false;
        return;
    }
    std::istringstream in(text);
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        std::istringstream w(line);
        std::string a, kind, way, rest, whole;
        w >> a >> kind >> way >> rest;
        if (first && a == "1" && kind.empty()) {
            first = false;
            continue;
        }
        bool ok = !first && con::addr(a, whole) && !way.empty() && rest.empty() &&
                  (kind == "to" || kind == "from" || kind == "both" || kind == "-") &&
                  (way == "to" || way == "from" || way == "-");
        if (!ok) {
            printf("funeos: bluetooth %s dropped, not a device list\n", f.c_str());
            known_.clear();
            known_file_ = false;
            return;
        }
        auto as = [](const std::string& s) {
            return s == "to" ? BtWay::To : s == "from" ? BtWay::From : BtWay::None;
        };
        known_.push_back(Known{whole, as(kind), as(way), kind == "both"});
    }
    if (first)
        known_file_ = false;
}

void BtCore::known_fill()
{
    if (hosted_)
        return;
    std::vector<Known> was = known_;
    bool any = false;
    for (const BtDevice& d : m_.devices)
        any = any || d.paired;
    if (!any)
        return;
    known_.erase(std::remove_if(known_.begin(), known_.end(),
                                [&](const Known& k) {
                                    return std::none_of(m_.devices.begin(), m_.devices.end(), [&](const BtDevice& d) {
                                        return d.paired && con::path_addr(d.path) == k.address;
                                    });
                                }),
                 known_.end());
    for (const BtDevice& d : m_.devices)
        if (d.paired && known_at(d.path) < 0)
            known_.push_back(Known{con::path_addr(d.path), bt_kind(d), BtWay::None, bt_both(d)});
    if (!known_file_)
        for (const std::string& p : {m_.role == BtRole::Receiver ? m_.last_headset : m_.last_phone,
                                     m_.role == BtRole::Receiver ? m_.last_phone : m_.last_headset}) {
            int i = known_at(p);
            if (i > 0)
                std::rotate(known_.begin(), known_.begin() + i, known_.begin() + i + 1);
        }
    if (!known_file_ || known_.size() != was.size())
        known_save();
    known_file_ = true;
}

void BtCore::known_top(const BtDevice& d)
{
    if (hosted_ || con::path_addr(d.path).empty())
        return;
    Known k{con::path_addr(d.path), bt_kind(d), BtWay::None, bt_both(d)};
    int i = known_at(d.path);
    if (i >= 0) {
        k.way = known_[i].way;
        if (i == 0 && known_[0].kind == k.kind && known_[0].both == k.both) {
            if (known_owed_)
                known_save();
            return;
        }
        known_.erase(known_.begin() + i);
    }
    known_.insert(known_.begin(), k);
    known_save();
}

void BtCore::known_drop(const std::string& path)
{
    int i = known_at(path);
    if (i < 0)
        return;
    known_.erase(known_.begin() + i);
    known_save();
}

void BtCore::way_set(const std::string& path, bool out)
{
    std::string a = con::path_addr(path);
    if (hosted_ || a.empty())
        return;
    BtWay way = out ? BtWay::To : BtWay::From;
    int i = known_at(path);
    if (i >= 0 && known_[i].way == way)
        return;
    if (i < 0)
        known_.insert(known_.begin(), Known{a, BtWay::None, way, true});
    else
        known_[i].way = way;
    known_save();
}

bool BtCore::any_saved() const
{
    if (!ready_ && !sw_.active)
        return saved_;
    for (const BtDevice& d : m_.devices)
        if (d.paired && !removing_.count(d.path))
            return true;
    return headset_gone_ || bonds_gone_;
}

void BtCore::saved_sync()
{
    if (!ready_ && !sw_.active)
        return;
    saved_ = any_saved();
    headsets_ = paired_headset();
    if ((ready_ || exiting_) && listed_ && !hosted_ && !saved_ && (!known_file_ || !known_.empty())) {
        known_.clear();
        known_save();
        known_file_ = true;
    }
}

bool BtCore::way_known(const BtDevice& d) const
{
    int i = known_at(d.path);
    return i >= 0 && known_[i].way != BtWay::None;
}

bool BtCore::saved(const BtDevice& d) const
{
    return !hosted_ && d.paired && d.bonded && (bt_source(d) || bt_sink(d)) && !removing_.count(d.path) &&
           !unanswered(d.path) && !unkept_.count(d.path);
}

BtHold BtCore::held_as(const std::string& path) const
{
    for (const auto& h : holds_)
        if (h.first == path)
            return h.second;
    return BtHold::None;
}

void BtCore::unhold(const std::string& path)
{
    holds_.erase(std::remove_if(holds_.begin(), holds_.end(), [&](const auto& h) { return h.first == path; }),
                 holds_.end());
}

void BtCore::hold(const std::string& device, BtHold why)
{
    std::string path = device;
    if (held_as(path) != why && (why != BtHold::Busy || path != no_dev_))
        log_event("funeos: bluetooth %s linked with no audio, %s\n", bt_masked(path).c_str(),
                  why == BtHold::Jack ? "headphones in the jack" : why == BtHold::Busy ? "another one plays" : "later");
    unhold(path);
    holds_.emplace_back(path, why);
    if (holds_.size() > 8)
        holds_.erase(holds_.begin());
    hold_mute(path);
    dirty_ = true;
}

void BtCore::hold_mute(const std::string& path)
{
    const BtDevice* d = dev(path);
    if (d && d->connected && d->avrcp && held_as(path) != BtHold::None)
        drops_[call(kBluez, path, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kAvrcpTarget)})] = path;
}

bool BtCore::sends(const std::string& path) const
{
    for (const BtPcm& c : m_.pcms)
        if (c.running && c.device == path && c.transport == "A2DP-sink")
            return true;
    return false;
}

bool BtCore::calling(const std::string& but) const
{
    return run_.active && run_.target != but &&
           (run_.kind == Kind::Boot || (run_.kind == Kind::Loss && ticked_ - run_.lost_at < kBtCallMs));
}

std::string BtCore::heard() const
{
    for (const BtPcm& c : m_.pcms)
        if (c.running && !stray(c) && c.transport == "A2DP-sink" && held_as(c.device) == BtHold::None)
            return c.device;
    return "";
}

bool BtCore::others_up(const std::string& but) const
{
    for (const BtPcm& c : m_.pcms) {
        if (!but.empty() && c.device == but)
            continue;
        const BtDevice* d = nullptr;
        for (const BtDevice& o : m_.devices)
            if (o.path == c.device)
                d = &o;
        if (d && d->connected && !stray(c) && held_as(c.device) == BtHold::None &&
            c.transport == (m_.role == BtRole::Headphones ? "A2DP-source" : "A2DP-sink"))
            return true;
    }
    return false;
}

bool BtCore::link_busy() const
{
    const std::string& p = m_.role == BtRole::Receiver ? m_.last_phone : m_.last_headset;
    if (others_up())
        return true;
    for (const BtDevice& d : m_.devices)
        if (d.path == p && d.connected && !none_role() && !app_phone(d) && held_as(p) == BtHold::None)
            return true;
    return false;
}

bool BtCore::wrong_role(const BtDevice& d) const
{
    if (!bt_source(d) || !bt_sink(d) || (bt_both(d) && !way_known(d)))
        return false;
    return plays_to(d) != (m_.role == BtRole::Headphones);
}

bool BtCore::may_turn(const BtDevice& d, int64_t now) const
{
    return saved(d) && !gated() && !suspending() && ready_ && !sw_.active && pol_.phase == 0 &&
           m_.window == BtWindow::None && m_.pending == BtWindow::None && m_.bonding.empty() && menu_devs_.empty() && now >= turn_from(d);
}

int64_t BtCore::turn_from(const BtDevice& d) const
{
    int64_t t = turned_at_ >= 0 ? turned_at_ + kBtResolveMs : 0;
    if (turns_.size() == kBtTurns)
        t = std::max(t, turns_.front() + kBtTurnsMs);
    return act_at_ >= 0 && act_dev_ != d.path ? std::max(t, act_at_ + kBtResolveMs) : t;
}

void BtCore::arrive(const BtDevice& d, bool to, int64_t now)
{
    if (!none_role() && to == (m_.role == BtRole::Headphones) &&
        d.path == (m_.role == BtRole::Receiver ? m_.last_phone : allowed_headset_)) {
        unhold(d.path);
        dirty_ = true;
        return;
    }
    if (turned_dev_ == d.path && turned_at_ >= 0 && now - turned_at_ < kBtResolveMs) {
        hold(d.path, BtHold::Soon);
        return;
    }
    bool hears = to && !m_.output_bt && bt_both(d) && none_role();
    if (hears && may_turn(d, now))
        turn_with(d, true, now, false);
    else if (hears)
        hold(d.path, BtHold::Soon);
    else if (to && !m_.output_bt)
        hold(d.path, BtHold::Jack);
    else if (plays_else(d.path) || (!to && others_up(d.path)) ||
             ((!to || !d.connected) && !sends(d.path) && calling(d.path)))
        hold(d.path, BtHold::Busy);
    else if (!may_turn(d, now))
        hold(d.path, BtHold::Soon);
    else
        turn_with(d, !to, now);
}

void BtCore::turn_no(const std::string& path, int64_t now)
{
    if (turned_dev_ == path && !turns_.empty() && turns_.back() == turned_at_)
        turns_.pop_back();
    if (turned_dev_ == path)
        turned_at_ = turned_was_;
    if (hears_dev_ == path)
        hears_dev_.clear();
    const BtDevice* d = dev(path);
    if (path != no_dev_)
        log_event("funeos: bluetooth role turn for %s not taken by the player, asked again\n", bt_masked(path).c_str());
    if (d && d->connected && saved(*d))
        hold(path, BtHold::Busy);
    no_dev_ = path;
    later_at_ = now + kBtResolveMs;
}

void BtCore::later_tick(int64_t now)
{
    bool busy = link_busy();
    if (busy)
        later_at_ = -1;
    for (size_t i = holds_.size(); i-- > 0;) {
        std::string path = holds_[i].first;
        BtHold why = holds_[i].second;
        const BtDevice* d = dev(path);
        if (!d || !d->paired || (!d->connected && why != BtHold::Busy)) {
            unhold(path);
            dirty_ = true;
            continue;
        }
        if ((why == BtHold::Busy && busy) || (why == BtHold::Jack && !m_.output_bt))
            continue;
        if (why == BtHold::Busy && later_at_ < 0)
            later_at_ = now + kBtLaterMs;
        if (why == BtHold::Busy && now < later_at_)
            continue;
        if (!may_turn(*d, now)) {
            if (why == BtHold::Busy)
                later_at_ = now + kBtLaterMs;
            continue;
        }
        arrive(*d, plays_to(*d), now);
        if (held_as(path) == BtHold::Busy)
            later_at_ = now + kBtLaterMs;
        return;
    }
}

void BtCore::sleep_tick(int64_t now)
{
    std::string runs = heard();
    if (!runs.empty())
        ran_dev_ = runs;
    if (!runs.empty() || ran_)
        ran_at_ = now;
    ran_ = !runs.empty();
    if (playing())
        turns_.clear();
    if (tie_at_ < 0 || now < tie_at_)
        return;
    std::string path = tie_dev_;
    tie_at_ = -1;
    tie_dev_.clear();
    const BtDevice* d = dev(path);
    for (const BtPcm& c : m_.pcms)
        if (d && d->connected && c.device == path && stray(c)) {
            bool here = c.transport == "A2DP-sink";
            if (way_known(*d))
                way_set(path, !here);
            arrive(*d, !here, now);
            return;
        }
}

bool BtCore::sleep_held() const
{
    std::string runs = heard();
    for (const BtDevice& d : m_.devices) {
        if (!d.connected || held_as(d.path) != BtHold::None)
            continue;
        if (m_.role == BtRole::Headphones) {
            if (has(d.uuids, kBtSinkUuid) && !none_role())
                return true;
            continue;
        }
        if (!has(d.uuids, kBtSourceUuid))
            continue;
        if (d.path == runs ||
            (d.path == ran_dev_ && (ran_ || (ran_at_ >= 0 && ticked_ - ran_at_ < kBtAwakeMs))))
            return true;
    }
    return false;
}

void BtCore::call_last(int64_t now)
{
    if (!call_due_ || !ready_ || !listed_ || sw_.active || pol_.phase != 0 || m_.window != BtWindow::None ||
        m_.pending != BtWindow::None)
        return;
    call_due_ = false;
    if (known_.empty())
        return;
    const BtDevice* d = nullptr;
    for (const BtDevice& o : m_.devices)
        if (con::path_addr(o.path) == known_[0].address)
            d = &o;
    if (!d || d->connected || run_.active || !may_turn(*d, now) || (bt_both(*d) && !way_known(*d)))
        return;
    bool to = plays_to(*d);
    if (to ? m_.role == BtRole::Headphones || !m_.output_bt : m_.role == BtRole::Receiver && m_.live)
        return;
    turn_with(*d, !to, now);
}

bool BtCore::keeps(const BtDevice& d, int64_t now) const
{
    return act_dev_ == d.path && act_at_ >= 0 && now - act_at_ < kBtResolveMs;
}

void BtCore::turn_with(const BtDevice& d, bool plays_here, int64_t now, bool keep)
{
    turns_.push_back(now);
    while (turns_.size() > kBtTurns)
        turns_.pop_front();
    if (turns_.size() == kBtTurns && now - turns_.front() < kBtTurnsMs)
        log_event("funeos: bluetooth role turned %zu times in %lld s with no audio, the next one waits\n",
                  turns_.size(), (long long)((now - turns_.front()) / 1000));
    turned_was_ = turned_at_;
    turned_at_ = now;
    turned_dev_ = d.path;
    hears_dev_ = keep ? std::string() : d.path;
    unhold(d.path);
    if (keep && bt_both(d) && way_known(d))
        way_set(d.path, !plays_here);
    wait_dev_.clear();
    BtEvent e;
    e.type = BtEvent::Turn;
    e.path = d.path;
    e.value = d.alias.empty() ? d.address : d.alias;
    e.sink = plays_here;
    ev_.push_back(e);
    if (d.path != no_dev_)
        log_event("funeos: bluetooth %s needs the other role, %s\n",
                  bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(),
                  plays_here ? "it plays to us" : "we play to it");
    dirty_ = true;
}

bool BtCore::plays_to(const BtDevice& d) const
{
    if (!bt_both(d))
        return bt_kind(d) == BtWay::To;
    int i = known_at(d.path);
    if (i >= 0 && known_[i].way != BtWay::None)
        return known_[i].way == BtWay::To;
    return d.path == m_.last_headset && d.path != m_.last_phone;
}

void BtCore::turn(const std::string& path, bool out)
{
    const BtDevice* d = dev(path);
    if (!hosted_ && d && !d->paired) {
        way_next_[path] = out;
        return;
    }
    if (hosted_ || !d || !bt_both(*d)) {
        log_event("funeos: bluetooth direction dropped, %s\n", d ? "one way only" : "no such device");
        return;
    }
    way_set(path, out);
    log_event("funeos: bluetooth %s kept as %s\n",
              bt_masked(d->address.empty() ? path.c_str() : d->address.c_str()).c_str(),
              out ? "played to" : "played from");
}

bool BtCore::ask_set(const std::string& path, bool on)
{
    std::string a = con::path_addr(path);
    if (a.empty())
        return false;
    if ((std::find(ask_.begin(), ask_.end(), a) != ask_.end()) == on)
        return true;
    std::vector<std::string> next = ask_;
    if (on)
        next.push_back(a);
    else
        next.erase(std::remove(next.begin(), next.end(), a), next.end());
    if (!con::write_list(con_paths().data() + "/bt/pairing.ask", con_uid_, next)) {
        printf("funeos: bluetooth pairing ask list write failed\n");
        return false;
    }
    ask_ = next;
    return true;
}

void BtCore::ask_join(const BtDevice& d)
{
    if (!d.paired || kept(d.path) || pend(d.path) || asked(d.path))
        return;
    if (!ask_set(d.path, true)) {
        std::string a = con::path_addr(d.path);
        if (a.empty())
            return;
        ask_.push_back(a);
        ask_lost_ = true;
    }
    log_info("funeos: bluetooth %s asks again, pairing record unread\n",
             bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str());
}

void BtCore::repair_end(bool dropped, const char* why)
{
    if (repair_.dev.empty())
        return;
    std::string path = repair_.dev;
    bool app = repair_.app;
    bool held = repair_.token != 0, clear = repair_.own && (held || dropped);
    if (held)
        port_.agent_reply(repair_.token, false, "");
    repair_ = Repair();
    const BtDevice* d = dev(path);
    std::string at = bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str());
    if (held)
        printf("funeos: bluetooth pairing request from %s refused, %s\n", at.c_str(), why);
    else
        printf("funeos: bluetooth re-pair from %s ended with no stored key seen, %s, record %s\n", at.c_str(), why,
               clear ? "kept for the end of its link" : "kept");
    if (clear && !held && dev(path))
        ends_[path] = Ending{-1, true, true};
    else if (clear)
        pend_set(path, false);
    if (app)
        early_say(path, kNotPaired);
}

BtCore::BondKey BtCore::code_key(const std::string& path, int& err) const
{
    std::string a = con::path_addr(path), ad;
    err = 0;
    if (a.empty() || !con::addr(m_.address, ad))
        return BondKey::Unread;
    int type = -1;
    err = con::key_type(con_paths().data() + "/bt/lib/bluetooth/" + ad + "/" + a + "/info", con_uid_, type);
    if (err == ENOENT)
        return BondKey::None;
    if (err)
        return BondKey::Unread;
    return type == kKeyAuthP192 || type == kKeyAuthP256 ? BondKey::Code : BondKey::None;
}

std::string BtCore::key_why(BondKey key, int err) const
{
    if (key != BondKey::Unread)
        return "paired with no code";
    return std::string("key not read, ") + (err ? strerror(err) : "no adapter address");
}

void BtCore::set_companion(bool on, const std::string& phone_path, int64_t now)
{
    (void)now;
    if (hosted_)
        return;
    if (!on) {
        drop_hold();
        close_companion("");
    }
    std::string p = on ? phone_path : m_.companion_phone;
    if (on && m_.companion && !p.empty() && !m_.companion_phone.empty() && p != m_.companion_phone) {
        printf("funeos: bluetooth companion bind of a second phone ignored\n");
        return;
    }
    if (on == m_.companion && p == m_.companion_phone)
        return;
    if (on != m_.companion)
        printf("funeos: bluetooth companion %s\n", on ? "on" : "off");
    m_.companion = on;
    m_.companion_phone = p;
    dirty_ = true;
}

void BtCore::on_profile(uint32_t token, const std::string& method, const std::string& device, int fd, int64_t now)
{
    if (method != "NewConnection") {
        BtEvent e;
        e.type = BtEvent::CompanionEnd;
        e.path = device;
        e.value = method;
        ev_.push_back(e);
        return;
    }
    while (!conns_.empty() && now - conns_.front() >= proto::refuseWindowMs)
        conns_.pop_front();
    const BtDevice* d = dev(device);
    bool rate = conns_.size() < (size_t)proto::refuseCount;
    conns_.push_back(now);
    int kerr = 0;
    BondKey key = d ? code_key(device, kerr) : BondKey::None;
    bool no = m_.window == BtWindow::Companion && device != m_.companion_phone &&
              early_no_.count(con::path_addr(device));
    bool code = !no && key == BondKey::Code && !unanswered(device) && !unkept_.count(device) &&
                !(d->window_paired && device != m_.bonding);
    bool ok = m_.companion && m_.profile && !gated() && d && d->paired && rate && code;
    bool window = ok && m_.window == BtWindow::Companion;
    bool known = window && (bonded_at_open_.count(device) || device == approved_);
    bool gone = removing_.count(device) != 0;
    if (ok && !gone && !held_bind_.empty() && device == held_bind_)
        end_hold();
    bool rebind = known && !gone && device != m_.companion_phone && !bt_sink_only(*d);
    if (rebind) {
        std::string previous = m_.companion_phone;
        m_.companion_phone = device;
        close_companion(previous);
        log_event("funeos: bluetooth companion bound by a connect\n");
    }
    port_.profile_reply(token, ok);
    if (!ok) {
        std::string why = !rate ? ", rate" : no ? ", answered no" : d && !code ? ", " + key_why(key, kerr) : "";
        printf("funeos: companion connection from %s refused%s\n",
               bt_masked(d && !d->address.empty() ? d->address.c_str() : device.c_str()).c_str(), why.c_str());
        if (fd >= 0)
            ::close(fd);
        bool nokey = d && d->paired && key == BondKey::None && !early_shut(device) && !no;
        if (nokey && m_.window == BtWindow::Companion)
            remove_device(device, "paired with no code, pair again with the code");
        else if (nokey && code_hinted_.insert(device).second)
            post(BtEvent::CodeNeeded, device);
        return;
    }
    BtEvent e;
    e.type = BtEvent::Companion;
    e.path = device;
    e.pcm_fd = fd;
    bool refused = !m_.companion_phone.empty() ? device != m_.companion_phone : bt_sink_only(*d) || !d->bonded;
    if ((window && !known) || gone)
        refused = true;
    e.value = rebind ? "rebind" : refused ? "refused" : "";
    ev_.push_back(e);
}

bool BtCore::has(const std::vector<std::string>& u, const char* id) const
{
    return std::find(u.begin(), u.end(), id) != u.end();
}

bool BtCore::has_all(const std::vector<std::string>& u, const std::vector<const char*>& ids) const
{
    for (const char* id : ids)
        if (!has(u, id))
            return false;
    return true;
}

BtDevice* BtCore::dev(const std::string& path)
{
    for (auto& d : m_.devices)
        if (d.path == path)
            return &d;
    return nullptr;
}

BtPcm* BtCore::pcm(const std::string& path)
{
    for (auto& c : m_.pcms)
        if (c.path == path)
            return &c;
    return nullptr;
}

BtPlayer* BtCore::player_at(const std::string& path)
{
    for (auto& p : m_.players)
        if (p.path == path)
            return &p;
    return nullptr;
}

BtPlayer* BtCore::addressed(const std::string& device)
{
    BtDevice* d = dev(device);
    return d ? player_at(d->player) : nullptr;
}

void BtCore::readdress(BtDevice& d, const BtProps& p, int64_t now)
{
    std::string was = d.player;
    if (!str(p, "Player", d.player) || d.player == was)
        return;
    if (const BtPlayer* pl = player_at(d.player)) {
        watch_status(*pl, "", now);
        if (pl->status == "playing" && poll_at_ < 0)
            poll_at_ = now + kBtPositionMs;
    }
}

bool BtCore::any_connected() const
{
    for (auto& d : m_.devices)
        if (d.connected)
            return true;
    return false;
}

void BtCore::post(BtEvent::Type t, const std::string& path, int volume)
{
    BtEvent e;
    e.type = t;
    e.path = path;
    e.volume = volume;
    ev_.push_back(e);
}

bool BtCore::take(BtEvent& e)
{
    if (ev_.empty())
        return false;
    e = ev_.front();
    ev_.pop_front();
    return true;
}

uint32_t BtCore::call(const std::string& dest, const std::string& path, const std::string& iface,
                      const std::string& method, std::vector<BtArg> args)
{
    if (hosted_ && !hosted_call(dest, path, iface, method)) {
        log_info("funeos: bluetooth hosted: %s %s not sent\n", iface.c_str(), method.c_str());
        return 0;
    }
    bool dev1 = iface == "org.bluez.Device1";
    bool dial = dev1 && (method == "Connect" || method == "ConnectProfile" || method == "Pair");
    const BtDevice* keyed = dev1 && method == "CancelPairing" ? dev(path) : nullptr;
    if (keyed && keyed->bonded) {
        log_event("funeos: bluetooth pairing of %s has its key, not cancelled\n",
                  bt_masked(keyed->address.empty() ? path.c_str() : keyed->address.c_str()).c_str());
        return 0;
    }
    if (dest == kBluez && early_shut(path) && (dial || (!dev1 && !(iface == kProps && dev(path))))) {
        if (method != "Get")
            log_info("funeos: bluetooth %s not sent, the pairing waits for the answer\n", method.c_str());
        return 0;
    }
    if (dev1 && (method == "Connect" || method == "ConnectProfile")) {
        cut_.erase(path);
        for (BtPcm& p : m_.pcms)
            if (p.device == path)
                p.cut = false;
    }
    BtCall c;
    c.dest = dest;
    c.path = path;
    c.iface = iface;
    c.method = method;
    c.args = std::move(args);
    uint32_t id = port_.call(c);
    if (id && dial) {
        dials_[id] = path;
        if (path == wait_dev_)
            wait_dev_.clear();
    }
    if (id && dev1 && method == "Disconnect") {
        cut_.insert(path);
        for (BtPcm& p : m_.pcms)
            if (p.device == path)
                p.cut = true;
    }
    return id;
}

bool BtCore::hosted_call(const std::string& dest, const std::string& path, const std::string& iface,
                         const std::string& method) const
{
    if (dest == kBluealsa)
        return false;
    if (dest != kBluez)
        return true;
    if (iface == kProps)
        return method == "Get" || method == "GetAll" || (method == "Set" && trust_own_);
    if (iface == "org.freedesktop.DBus.ObjectManager")
        return method == "GetManagedObjects";
    if (iface == "org.bluez.Adapter1")
        return method == "StartDiscovery" || method == "StopDiscovery" || method == "SetDiscoveryFilter" ||
               (method == "RemoveDevice" && user_);
    if (iface == "org.bluez.Device1" && method == "CancelPairing")
        return pairing(path);
    if (iface == "org.bluez.Device1")
        return (method == "Pair" || method == "Connect" || method == "Disconnect") && user_;
    if (iface == "org.bluez.AgentManager1")
        return method == "RegisterAgent" || method == "UnregisterAgent";
    return false;
}

bool BtCore::pairing(const std::string& path) const
{
    for (const auto& p : pairs_)
        if (p.second == path)
            return true;
    return false;
}

bool BtCore::own(const std::string& path) const
{
    return pairing(path) || std::find(own_pairs_.begin(), own_pairs_.end(), path) != own_pairs_.end();
}

bool BtCore::in_flow(const std::string& path) const
{
    return hosted_ || path == m_.bonding || path == approved_ || path == m_.pair_target ||
           (m_.role == BtRole::Headphones && path == allowed_headset_ && m_.window != BtWindow::Both) || own(path) ||
           tapped(path) || con_is(path);
}

void BtCore::host_background()
{
    if (!hosted_)
        return;
    for (const auto& p : pairs_)
        call(kBluez, p.second, "org.bluez.Device1", "CancelPairing");
    if (agent_on_)
        call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent", {BtArg::path(kAgent)});
    agent_on_ = false;
    if (m_.window == BtWindow::Source)
        close_window();
}

uint32_t BtCore::set(const std::string& dest, const std::string& path, const std::string& iface,
                     const std::string& name, const BtArg& v)
{
    return call(dest, path, kProps, "Set", {BtArg::str(iface), BtArg::str(name), v});
}

void BtCore::adapter_set(const char* name, bool v)
{
    if (!m_.adapter.empty())
        set(kBluez, m_.adapter, "org.bluez.Adapter1", name, BtArg::var(v));
}

void BtCore::pairable_sync()
{
    bool want = m_.window != BtWindow::None || !m_.bonding.empty() || cpair_.open ||
                (!pairs_.empty() && !menu_devs_.empty());
    if (hosted_ || m_.adapter.empty() || m_.pairable == want || pairable_call_)
        return;
    pairable_call_ = set(kBluez, m_.adapter, "org.bluez.Adapter1", "Pairable", BtArg::var(want));
}

std::vector<std::string> BtCore::role_args(BtRole r) const
{
    std::vector<std::string> a = {"role"};
    if (r == BtRole::Receiver) {
        a.insert(a.end(), {"sink", "-p", "a2dp-source", "-c", "aptx", "-c", "aptx-hd"});
        if (ldac_sink_)
            a.insert(a.end(), {"-c", "ldac"});
    } else {
        a.insert(a.end(),
                 {"source", "-p", "a2dp-sink", "-c", "aptx", "-c", "aptx-hd", "-c", "ldac", "--a2dp-force-audio-cd",
                  "--ldac-abr"});
    }
    int low = new_level_;
    for (auto& own : levels_own_)
        low = std::min(low, own.second);
    int v = r != BtRole::Receiver ? to_v(low)
            : board::kVolumeCurve ? num_to_v(m_.number)
                                  : to_v(m_.volume, m_.volume_cap);
    a.push_back("--io-rt-priority=9");
    a.push_back("--initial-volume=" + std::to_string(initial_pct(v)));
    return a;
}

bool BtCore::query_matches(const std::string& out) const
{
    auto words = [](const std::string& s, bool drop_volume) {
        std::vector<std::string> w;
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\n'))
                i++;
            size_t j = i;
            while (j < s.size() && s[j] != ' ' && s[j] != '\n')
                j++;
            if (j > i) {
                std::string t = s.substr(i, j - i);
                if (!drop_volume || t.compare(0, 17, "--initial-volume=") != 0)
                    w.push_back(t);
            }
            i = j;
        }
        return w;
    };
    std::vector<std::string> want = role_args(m_.role);
    want.erase(want.begin());
    std::string joined;
    for (auto& s : want)
        joined += s + " ";
    return words(out, true) == words(joined, true);
}

void BtCore::start(bool safe, int64_t now)
{
    m_.safe = safe;
    dirty_ = true;
    if (safe) {
        port_.run({"stop"}, nullptr);
        return;
    }
    if (!enabled()) {
        m_.stopped = true;
        if (port_.run({"stop"}, nullptr) == 0)
            log_event("funeos: bluetooth stopped at start, %s\n", m_.radio ? "receiver out of scope" : "radio off");
        return;
    }
    bool was_up = port_.marked();
    if (!was_up && port_.run({"init"}, nullptr) != 0) {
        fail(BtRow::Init, now);
        return;
    }
    if (!port_.connect()) {
        fail(BtRow::Bus, now);
        return;
    }
    connected_ = true;
    call_due_ = !hosted_;
    if (was_up && !hosted_)
        adapter_deadline_ = now + kBtAdapterMs;
}

void BtCore::drop_stack(bool lost, const char* end)
{
    bool waits = exiting_ && m_.pending == BtWindow::Both;
    if (both() && !exiting_)
        window_refused(BtWindow::Both);
    redo_target_.clear();
    agent_on_ = false;
    agent_call_ = 0;
    own_pairs_.clear();
    saved_sync();
    headset_gone_ = bonds_gone_ = false;
    close_companion("", false);
    repair_end(false, "stack down");
    port_.close();
    if (listed_)
        pend_bad_ = false;
    connected_ = bluez_ = ready_ = adapter_seen_ = listed_ = false;
    companion_gone_.clear();
    companion_gone_at_ = -1;
    bluealsa_owner_.clear();
    sw_ = Switch();
    writes_.clear();
    run_clear();
    search_resume_.clear();
    fast_ = false;
    fast_until_ = -1;
    connects_.clear();
    dials_.clear();
    holds_.clear();
    hears_dev_.clear();
    no_dev_.clear();
    ran_dev_.clear();
    later_at_ = act_at_ = tie_at_ = ran_at_ = -1;
    ran_ = false;
    turns_.clear();
    wait_dev_.clear();
    way_next_.clear();
    turned_at_ = turned_was_ = -1;
    disconnects_.clear();
    cut_.clear();
    relink_.clear();
    next_headset_.clear();
    again_ = Again();
    m_.dropping.clear();
    m_.connect_target.clear();
    m_.connect_failed.clear();
    pairs_.clear();
    tap_ = Tap();
    m_.pair_timed_out.clear();
    m_.pin_needed.clear();
    end_shown();
    polls_.clear();
    opens_.clear();
    selects_.clear();
    transports_.clear();
    levels_.clear();
    trust_ = Trust();
    watch_ = Watch();
    handoff_ = Handoff();
    drops_.clear();
    strays_.clear();
    if (const BtDevice* h = held_bind_.empty() ? nullptr : dev(held_bind_))
        log_event("funeos: bluetooth held bond %s dropped with the stack\n",
                  bt_masked(h->address.empty() ? h->path.c_str() : h->address.c_str()).c_str());
    drop_hold();
    sink_check_.clear();
    sink_prev_.clear();
    player_up_ = false;
    adapter_deadline_ = poll_at_ = -1;
    pol_ = Policy();
    admin_ = applied_ = none_ = bals_window_ = bals_restore_ = rx_run_ = false;
    applied_trust_.clear();
    applied_list_.clear();
    profile_call_ = power_call_ = pairable_call_ = 0;
    pairable_retry_ = -1;
    pairable_again_ = false;
    if (m_.profile) {
        m_.profile = false;
        BtEvent e;
        e.type = BtEvent::CompanionEnd;
        e.value = end;
        ev_.push_back(e);
    }
    m_.allow.clear();
    bool had = m_.up || !m_.pcms.empty();
    m_.up = m_.switching = m_.role_switch = false;
    m_.adapter.clear();
    m_.powered = m_.discoverable = m_.pairable = m_.discovering = false;
    m_.uuids.clear();
    m_.window = BtWindow::None;
    m_.pending = waits ? BtWindow::Both : BtWindow::None;
    menu_reset();
    m_.bonding.clear();
    pin_typed_.clear();
    bonding_end_ = bond_link_ = -1;
    m_.pair_target.clear();
    m_.pair_failed.clear();
    m_.devices.clear();
    removing_.clear();
    unkept_.clear();
    keyed_.clear();
    removes_.clear();
    remove_tries_.clear();
    remove_at_ = -1;
    close_pcms("A2DP-source", end);
    m_.pcms.clear();
    m_.players.clear();
    if (had && lost)
        post(BtEvent::Lost, "");
    dirty_ = true;
}

void BtCore::fail(BtRow row, int64_t now)
{
    if (m_.safe || m_.off || gated())
        return;
    while (!restarts_.empty() && now - restarts_.front() >= 60000)
        restarts_.pop_front();
    static constexpr const char* kRows[] = {"bluealsad", "bluetoothd", "bus", "hci", "init", "policy"};
    printf("funeos: bluetooth stack lost at %lld ms, %s, %zu restarts in a minute\n", (long long)now, kRows[int(row)],
           restarts_.size());
    bool light = row == BtRow::Bluealsad && connected_, call = false;
    if (starting_) {
        starting_ = false;
        if (!light && !m_.up && m_.pcms.empty())
            post(BtEvent::Lost, "");
    }
    if (light) {
        saved_ = any_saved();
        bals_window_ = bals_restore_ = false;
        headsets_ = paired_headset();
        ready_ = m_.up = false;
        rx_clear();
        close_pcms("A2DP-source", kBtStackLost);
        m_.pcms.clear();
        writes_.clear();
        run_clear();
        search_resume_.clear();
        post(BtEvent::Lost, "");
        dirty_ = true;
    } else {
        std::string t = !sw_.active ? redo_target_ : sw_.role == BtRole::Headphones ? sw_.target : std::string();
        call = m_.role == BtRole::Receiver && !handoff_.target.empty();
        drop_stack(true, kBtStackLost);
        redo_target_ = t;
    }
    if (restarts_.size() >= 3) {
        m_.off = true;
        redo_at_ = -1;
        drop_stack(true, kBtStackLost);
        return;
    }
    entry_ = entry_ || call;
    row_ = light ? BtRow::Bluealsad : row;
    redo_at_ = now + kBackoff[std::min(fails_, 2)];
    fails_++;
}

void BtCore::switch_fail(int64_t now)
{
    redo_target_ = sw_.role == BtRole::Headphones ? sw_.target : std::string();
    if (!sw_.pair.empty() && m_.window == BtWindow::Both)
        m_.pair_target.clear();
    saved_ = any_saved();
    headsets_ = paired_headset();
    sw_ = Switch();
    m_.switching = m_.role_switch = false;
    if (m_.pending == BtWindow::Both)
        window_refused(BtWindow::Both);
    m_.pending = BtWindow::None;
    fail(BtRow::Bluealsad, now);
}

void BtCore::redo(int64_t now)
{
    redo_at_ = -1;
    std::string t = redo_target_;
    redo_target_.clear();
    if (suspended_ || gated())
        return;
    restarts_.push_back(now);
    if (row_ == BtRow::Bluealsad) {
        const BtDevice* d = t.empty() ? nullptr : dev(t);
        if (none_role() && !menu_hold())
            go_none(now);
        else if (d && d->paired && !removing_.count(t))
            begin_switch(m_.role, t, false, now);
        else
            begin_switch(m_.role, "", true, now);
        return;
    }
    redo_target_ = t;
    port_.run({"stop"}, nullptr);
    if (port_.run({"init"}, nullptr) != 0) {
        fail(BtRow::Init, now);
        return;
    }
    if (!wanted(now))
        return;
    if (!port_.connect()) {
        fail(BtRow::Bus, now);
        return;
    }
    connected_ = true;
}

void BtCore::page_action(int64_t now)
{
    if (!m_.off || m_.safe || !enabled() || exiting_)
        return;
    m_.stopped = false;
    m_.off = false;
    restarts_.clear();
    fails_ = 0;
    row_ = BtRow::Init;
    dirty_ = true;
    redo(now);
}

bool BtCore::refused(const char* what, BtRole want) const
{
    if (m_.role != BtRole::Receiver || (!sink_gated() && !starting_))
        return false;
    if (want == BtRole::Headphones && ready_ && !starting_ && !exiting_ && !m_.safe)
        return false;
    log_event("funeos: bluetooth %s dropped, receiver not up\n", what);
    return true;
}

void BtCore::scope(int n)
{
    bool live = n != 0, link = n == 2, page = n == 3, waited = page_;
    if (live == m_.live && link == m_.link && page == page_)
        return;
    bool was = m_.live;
    page_ = page;
    entry_ = entry_ && !page;
    cut_due_ = was && link && !m_.link;
    m_.live = live;
    m_.link = link;
    dirty_ = true;
    if (live != was || (waited && n == 1)) {
        if (live)
            phone_held_.clear();
        entry_ = n == 1 && m_.role == BtRole::Receiver;
    }
    log_event("funeos: bluetooth scope %d\n", n);
}

bool BtCore::wanted(int64_t now)
{
    int n = 0;
    if (port_.queued_scope(n))
        scope(n);
    if (port_.queued_radio(n))
        set_radio(n != 0);
    if (!gated())
        return true;
    begin_exit(now);
    return false;
}

void BtCore::converge(int64_t now)
{
    key_sync();
    if (m_.safe || exiting_)
        return;
    if (enabled() && m_.stopped) {
        if (m_.off) {
            m_.off = false;
            restarts_.clear();
            fails_ = 0;
            row_ = BtRow::Init;
        }
        start_stack(now);
    }
    else if (!enabled() && !m_.stopped)
        begin_exit(now);
    else if (enabled() && !m_.stopped && ready_ && !sw_.active && pol_.phase == 0 && applied_ && con_list_only_diff())
        policy(false, now);
    else if (enabled() && !m_.stopped && ready_ && !sw_.active && pol_.phase == 0 && !list_targeted())
        retarget(now);
    else if (enabled() && !m_.stopped && ready_ && !sw_.active && pol_.phase == 0 && cut_due_ && !menu_hold())
        link_cut(now);
    else if (trust_ready() && !trust_targeted())
        trust_sync(now);
    if (kept_ != Kept::None && !source_busy() && !kept_held())
        run_kept(now);
}

void BtCore::start_stack(int64_t now)
{
    m_.stopped = false;
    starting_ = true;
    start_at_ = now;
    dirty_ = true;
    call_due_ = !hosted_;
    log_event("funeos: bluetooth start\n");
    if (port_.run({"init"}, nullptr) != 0) {
        fail(BtRow::Init, now);
        return;
    }
    if (!wanted(now))
        return;
    if (!port_.connect()) {
        fail(BtRow::Bus, now);
        return;
    }
    connected_ = true;
}

void BtCore::begin_exit(int64_t now)
{
    if (exiting_ || m_.stopped)
        return;
    exiting_ = true;
    starting_ = false;
    exit_at_ = now;
    kept_ = Kept::None;
    kept_path_.clear();
    log_event("funeos: bluetooth exit\n");
    if (both())
        menu_close();
    close_companion("");
    m_.up = m_.switching = m_.role_switch = false;
    if (held_win_ == BtWindow::Source)
        refuse_held("bluetooth exit");
    repair_end(false, "bluetooth exit");
    end_shown();
    m_.pair_timed_out.clear();
    m_.pin_needed.clear();
    m_.window = m_.pending = BtWindow::None;
    menu_reset();
    m_.bonding.clear();
    pin_typed_.clear();
    bonding_end_ = bond_link_ = -1;
    m_.pair_target.clear();
    pairable_sync();
    for (auto& d : m_.devices)
        if (d.window_paired && !d.source_paired) {
            d.window_paired = false;
            if (!hosted_ && d.path != m_.last_phone)
                remove_device(d.path, "stack exit before its services");
        }
    saved_sync();
    sw_ = Switch();
    run_clear();
    watch_ = Watch();
    handoff_ = Handoff();
    search_resume_.clear();
    fast(false, now);
    redo_at_ = adapter_deadline_ = -1;
    dirty_ = true;
    close_sinks("scope exit");
    profile(false);
    pol_ = Policy();
    bool any = false;
    for (auto& d : m_.devices)
        if (!hosted_ && d.connected && !candidate(d)) {
            src_unbook(d.path);
            call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
            any = true;
        }
    if (any)
        disconnect_until_ = now + kBtDisconnectMs;
    else
        teardown();
}

void BtCore::close_sinks(const char* why)
{
    rx_clear();
    close_pcms("A2DP-sink", why);
}

void BtCore::close_pcms(const char* transport, const char* why)
{
    for (auto& c : m_.pcms)
        if (c.opened && c.transport == transport) {
            c.opened = false;
            BtEvent e;
            e.type = BtEvent::Closed;
            e.path = c.path;
            e.value = why;
            e.sink = c.transport == "A2DP-sink";
            ev_.push_back(e);
        }
}

void BtCore::teardown()
{
    disconnect_until_ = -1;
    close_sinks("stack stop");
    drop_stack(false);
    m_.stopped = true;
    stop_due_ = true;
}

bool BtCore::finish_exit()
{
    if (!stop_due_)
        return false;
    stop_due_ = false;
    bool done = port_.run({"stop"}, nullptr) == 0;
    exiting_ = false;
    int n = 0;
    if (port_.queued_scope(n))
        scope(n);
    return done;
}

void BtCore::on_bus_lost(int64_t now)
{
    if (connected_)
        fail(BtRow::Bus, now);
}

void BtCore::on_listed()
{
    listed_ = true;
    known_fill();
    if (!pend_bad_ || ask_lost_)
        return;
    std::string dir = con_paths().data() + "/bt/";
    if (!con::write_list(dir + "pairing.ask", con_uid_, ask_) ||
        !con::write_list(dir + "pairing.pending", con_uid_, pend_))
        printf("funeos: bluetooth pairing record write failed\n");
}

void BtCore::on_name(const std::string& name, const std::string& owner, int64_t now)
{
    if (name == kBluez) {
        if (owner.empty()) {
            if (bluez_) {
                bluez_ = false;
                fail(BtRow::Bluetoothd, now);
            }
            return;
        }
        if (bluez_)
            return;
        bluez_ = true;
        con_profile_block_ = false;
        agent_cap_.clear();
        agent_sync();
        if (!adapter_seen_)
            adapter_deadline_ = now + kBtAdapterMs;
        return;
    }
    if (name != kBluealsa)
        return;
    std::string was = bluealsa_owner_;
    bluealsa_owner_ = owner;
    if (sw_.active) {
        if (!owner.empty() && sw_.phase == 2) {
            sw_.phase = 3;
            switch_uuids(now);
        }
        return;
    }
    if (owner.empty() && !was.empty() && ready_ && !none_)
        fail(BtRow::Bluealsad, now);
}

void BtCore::on_added(const std::string& path, const std::string& iface, const BtProps& p, int64_t now)
{
    dirty_ = true;
    if (iface == "org.bluez.Adapter1") {
        if (!m_.adapter.empty() && m_.adapter != path)
            return;
        m_.adapter = path;
        str(p, "Address", m_.address);
        str(p, "Alias", m_.alias);
        flag(p, "Powered", m_.powered);
        flag(p, "Discoverable", m_.discoverable);
        flag(p, "Pairable", m_.pairable);
        flag(p, "Discovering", m_.discovering);
        strs(p, "UUIDs", m_.uuids);
        adapter_deadline_ = -1;
        pairable_sync();
        if (!adapter_seen_) {
            adapter_seen_ = true;
            pend_sweep();
            con_profile(con_ready());
            bring_up(now);
        }
        return;
    }
    if (iface == "org.bluez.AdminPolicySet1") {
        if (!m_.adapter.empty() && m_.adapter != path)
            return;
        admin_ = true;
        if (pol_.phase == 1 && !m_.adapter.empty())
            send_policy(now);
        return;
    }
    if (iface == "org.bluez.Device1") {
        if (con_is(path)) {
            apply_console(path, p, now, !con_dev(path));
            return;
        }
        std::string ca;
        if (con_addr(path, ca) && !con_listed(ca) &&
            std::find(con_arm_.allow.begin(), con_arm_.allow.end(), ca) != con_arm_.allow.end()) {
            bool paired = false;
            flag(p, "Paired", paired);
            if (paired) {
                con_remove(path, "bond to allow address with no entry");
                return;
            }
        }
        BtDevice* d = dev(path);
        bool fresh = !d;
        if (fresh) {
            m_.devices.push_back(BtDevice());
            d = &m_.devices.back();
            d->path = path;
        }
        apply_device(*d, p, now, fresh);
        return;
    }
    if (iface == "org.bluez.MediaTransport1") {
        std::string device;
        str(p, "Device", device);
        transports_[path] = device;
        if (!device.empty() && device == watch_.dev && watch_.transport.empty() && now <= watch_.until) {
            watch_.transport = path;
            watch_.a2dp_at = now;
            const BtPlayer* pl = addressed(device);
            if (pl && pl->status == "playing" && watch_.playing_at < 0)
                watch_.playing_at = now;
        }
        transport_state(path, p, now);
        level_heard(device, p);
        if (BtDevice* d = dev(device))
            set_absolute(*d, p.count("Volume") != 0, now);
        return;
    }
    if (iface == "org.bluez.MediaControl1") {
        BtDevice* d = dev(path);
        bool c = false;
        if (d && flag(p, "Connected", c) && c && !d->avrcp) {
            d->avrcp = true;
            d->avrcp_at = now;
            level_again(d->path, now, true);
            hold_mute(d->path);
        }
        if (d)
            readdress(*d, p, now);
        return;
    }
    if (iface == "org.bluez.MediaPlayer1") {
        BtPlayer* pl = player_at(path);
        if (!pl) {
            m_.players.push_back(BtPlayer());
            pl = &m_.players.back();
            pl->path = path;
            for (auto& d : m_.devices)
                if (under(path, d.path))
                    pl->device = d.path;
        }
        apply_player(*pl, p, now);
        return;
    }
    if (iface == "org.bluez.MediaEndpoint1") {
        std::string uuid, device;
        uint32_t codec = 0;
        auto caps = p.find("Capabilities");
        BtDevice* d = str(p, "Device", device) ? dev(device) : nullptr;
        if (!d || !str(p, "UUID", uuid) || !num(p, "Codec", codec))
            return;
        uuid = lower(uuid);
        if (uuid != kBtSourceUuid && uuid != kBtSinkUuid)
            return;
        BtSep s;
        s.path = path;
        s.sink = uuid == kBtSinkUuid;
        s.codec = sep_codec((int)codec, caps != p.end() && caps->second.type == BtValue::Bytes
                                            ? caps->second.bytes
                                            : std::vector<uint8_t>());
        d->seps.erase(std::remove_if(d->seps.begin(), d->seps.end(), [&](const BtSep& o) { return o.path == path; }),
                      d->seps.end());
        d->seps.push_back(s);
        if (s.sink != (m_.role == BtRole::Receiver))
            d->rx.sep_at = now;
        return;
    }
    if (iface == "org.bluealsa.PCM1") {
        BtPcm* c = pcm(path);
        bool fresh = !c;
        if (fresh) {
            m_.pcms.push_back(BtPcm());
            c = &m_.pcms.back();
            c->path = path;
            c->appeared_at = now;
            c->seq = ++pcm_seq_;
        }
        apply_pcm(*c, p, now);
        if (stray(*c)) {
            const BtDevice* d = dev(c->device);
            if (fresh && (ready_ || sw_.active) && !(d && (d->window_paired || d->path == m_.bonding))) {
                bool here = c->transport == "A2DP-sink";
                if (!d || !saved(*d) ||
                    (audio_up(c->device) && (!bt_both(*d) || keeps(*d, now) || playing()))) {
                    refuse_stray(*c);
                } else if (!bt_both(*d)) {
                    if (held_as(d->path) == BtHold::None || sends(d->path))
                        arrive(*d, plays_to(*d), now);
                } else if (keeps(*d, now)) {
                    if (m_.address > d->address) {
                        tie_dev_ = d->path;
                        tie_at_ = now + kBtTieMs;
                    }
                } else {
                    if (way_known(*d))
                        way_set(d->path, !here);
                    if (turned_dev_ == d->path)
                        turned_at_ = -1;
                    arrive(*d, !here, now);
                }
            }
            return;
        }
        if (fresh) {
            if (const BtDevice* w = dev(c->device))
                if (!hosted_ && w->paired && bt_both(*w) && way_known(*w)) {
                    if (hears_dev_ != w->path)
                        way_set(w->path, c->transport == "A2DP-source");
                    if (wait_dev_ == w->path)
                        wait_dev_.clear();
                }
            uint32_t soft = set(kBluealsa, path, "org.bluealsa.PCM1", "SoftVolume", BtArg::var(false));
            if (c->transport == "A2DP-source")
                writes_[path].id = soft;
            auto it = p.find("Volume");
            BtDevice* o = c->transport == "A2DP-sink" ? dev(c->device) : nullptr;
            if (o && o->rx.readd) {
                o->rx.readd = false;
                Write& w = writes_[path];
                w.pending = pcm_level(*c);
                w.retry = false;
                write_volume(now);
            } else if (it != p.end() && it->second.type == BtValue::Bytes && !initial_echo(*c, it->second.bytes, now)) {
                peer_volume(*c, it->second.bytes, now);
            }
            sink_up(*c);
            c = pcm(path);
            if (!c)
                return;
            if (c->device == (m_.role == BtRole::Receiver ? m_.last_phone : allowed_headset_)) {
                unhold(c->device);
                dirty_ = true;
                if (m_.role == BtRole::Headphones && !hosted_) {
                    m_.last_headset = c->device;
                    m_.last_headset_adapter = m_.address;
                }
                if (no_dev_ == c->device)
                    no_dev_.clear();
                if (hears_dev_ == c->device)
                    hears_dev_.clear();
                if (const BtDevice* w = dev(c->device))
                    if (saved(*w))
                        known_top(*w);
            }
            if (c->running && c->transport == "A2DP-sink")
                watch_start(c->device, now);
        }
        pcm_ready(*c);
        if (audio_up(""))
            fast(false, now);
        run_check();
    }
}

void BtCore::on_removed(const std::string& path, const std::string& iface, int64_t now)
{
    dirty_ = true;
    if (iface == "org.bluez.Adapter1" && path == m_.adapter) {
        companion_gone_.clear();
        companion_gone_at_ = -1;
        if (bluez_)
            fail(BtRow::Hci, now);
        return;
    }
    if (iface == "org.bluez.AdminPolicySet1") {
        if (path == m_.adapter)
            admin_ = false;
        return;
    }
    if (iface == "org.bluez.Device1") {
        key_once_.erase(path);
        cut_.erase(path);
        if (con_dev(path)) {
            removing_.erase(path);
            con_connect_clear(now, "removed");
            cons_.erase(std::remove_if(cons_.begin(), cons_.end(),
                                       [&](const BtConDevice& d) { return d.path == path; }),
                        cons_.end());
            return;
        }
        bool ours = removing_.count(path) > 0;
        if (ours) {
            post(BtEvent::Removed, path);
            if (keyless_.erase(path))
                ev_.back().keyless = true;
            else
                levels_own_.erase(path);
        }
        removing_.erase(path);
        unkept_.erase(path);
        remove_tries_.erase(path);
        menu_devs_.erase(path);
        left_.erase(path);
        if (m_.pair_target == path && !pairing(path))
            m_.pair_target.clear();
        const BtDevice* gone = dev(path);
        bool record = !(gone && gone->bonded);
        if (path == repair_.dev) {
            repair_.own = repair_.own && record;
            repair_end(false, "device removed");
        }
        if (path == early_) {
            early_own_ = early_own_ && record;
            early_key_ = false;
            const char* say = early_was_ ? kUnpaired : kNotPaired;
            early_was_ = false;
            early_fail("device removed", say);
        }
        if (ends_.erase(path))
            early_say(path, kUnpaired);
        bond_gone(path, record);
        trust_drop(path);
        if (!ours && m_.companion_phone == path) {
            companion_gone_ = path;
            companion_gone_at_ = now + kBtGoneMs;
        }
        if (const BtDevice* d = ours ? nullptr : dev(path))
            if (d->paired && d->bonded) {
                bonds_gone_ = true;
                headset_gone_ = headset_gone_ || has(d->uuids, kBtSinkUuid);
            }
        own_pairs_.erase(std::remove(own_pairs_.begin(), own_pairs_.end(), path), own_pairs_.end());
        m_.devices.erase(std::remove_if(m_.devices.begin(), m_.devices.end(),
                                        [&](const BtDevice& d) { return d.path == path; }),
                         m_.devices.end());
        return;
    }
    if (iface == "org.bluez.MediaTransport1") {
        auto it = transports_.find(path);
        if (it != transports_.end()) {
            if (BtDevice* d = dev(it->second))
                set_absolute(*d, false, now);
            levels_.erase(it->second);
            transports_.erase(it);
        }
        states_.erase(path);
        return;
    }
    if (iface == "org.bluez.MediaPlayer1") {
        m_.players.erase(std::remove_if(m_.players.begin(), m_.players.end(),
                                        [&](const BtPlayer& p) { return p.path == path; }),
                         m_.players.end());
        return;
    }
    if (iface == "org.bluez.MediaEndpoint1") {
        for (auto& d : m_.devices)
            d.seps.erase(std::remove_if(d.seps.begin(), d.seps.end(), [&](const BtSep& s) { return s.path == path; }),
                         d.seps.end());
        return;
    }
    if (iface == "org.bluealsa.PCM1") {
        bool was = false;
        for (auto& c : m_.pcms) {
            if (c.path != path)
                continue;
            was = c.transport == "A2DP-sink";
            if (BtDevice* d = was ? dev(c.device) : nullptr)
                if (d->rx.selecting)
                    d->rx.removed = true;
            BtEvent e;
            e.type = BtEvent::Closed;
            e.path = path;
            e.value = "pcm removed";
            e.sink = was;
            ev_.push_back(e);
        }
        m_.pcms.erase(std::remove_if(m_.pcms.begin(), m_.pcms.end(), [&](const BtPcm& c) { return c.path == path; }),
                      m_.pcms.end());
        writes_.erase(path);
        if (was)
            sink_again();
    }
}

void BtCore::sink_again()
{
    if (m_.role != BtRole::Receiver || sink_gated() || audio_up(m_.last_phone) || rx_selecting(""))
        return;
    for (BtPcm& c : m_.pcms)
        if (c.transport == "A2DP-sink" && c.device != m_.last_phone && c.device != handoff_.old && audio_up(c.device)) {
            sink_up(c);
            pcm_ready(c);
            return;
        }
}

void BtCore::on_changed(const std::string& path, const std::string& iface, const BtProps& p, int64_t now)
{
    dirty_ = true;
    if (iface == "org.bluez.Adapter1" && path == m_.adapter) {
        bool was_disc = m_.discoverable, was_on = m_.powered;
        str(p, "Alias", m_.alias);
        flag(p, "Powered", m_.powered);
        if (m_.powered && !was_on)
            for (const BtDevice& d : m_.devices)
                if (remove_owed_.count(d.address) && removing_.count(d.path) && !pend(d.path))
                    remove_device(d.path, "removal owed, tried again at power on");
        if (m_.powered && !was_on && !held_)
            pend_sweep();
        flag(p, "Discoverable", m_.discoverable);
        flag(p, "Pairable", m_.pairable);
        flag(p, "Discovering", m_.discovering);
        if (strs(p, "UUIDs", m_.uuids))
            switch_uuids(now);
        if (m_.window == BtWindow::Receiver && was_disc && !m_.discoverable && repair_.dev.empty())
            close_window();
        else if (m_.window == BtWindow::Both && was_disc && !m_.discoverable)
            adapter_set("Discoverable", true);
        else if (m_.window == BtWindow::None && !was_disc && m_.discoverable && !cpair_.open && !hosted_)
            adapter_set("Discoverable", false);
        pairable_sync();
        return;
    }
    if (iface == "org.bluez.Device1") {
        if (con_dev(path)) {
            apply_console(path, p, now, false);
            return;
        }
        if (BtDevice* d = dev(path))
            apply_device(*d, p, now);
        return;
    }
    if (iface == "org.bluez.MediaControl1") {
        BtDevice* d = dev(path);
        bool c = false;
        if (d)
            readdress(*d, p, now);
        if (d && flag(p, "Connected", c)) {
            bool fresh = c && !d->avrcp;
            d->avrcp = c;
            if (fresh)
                d->avrcp_at = now;
            if (c) {
                level_again(d->path, now, fresh);
                hold_mute(d->path);
            } else {
                d->player.clear();
                level_unpicked(d->path);
            }
        }
        return;
    }
    if (iface == "org.bluez.MediaPlayer1") {
        if (BtPlayer* pl = player_at(path))
            apply_player(*pl, p, now);
        return;
    }
    if (iface == "org.bluealsa.PCM1") {
        BtPcm* c = pcm(path);
        if (!c)
            return;
        bool was = c->running;
        apply_pcm(*c, p, now);
        if (was != c->running && c->transport == "A2DP-sink") {
            log_event("funeos: bluetooth sink pcm %s at %lld ms\n", c->running ? "running" : "stopped", (long long)now);
            if (BtDevice* d = dev(c->device))
                d->rx.idle_at = c->running ? -1 : now;
            if (c->running)
                watch_start(c->device, now);
            else
                watch_stop(c->device, now);
            const BtDevice* w = c->running && stray(*c) ? dev(c->device) : nullptr;
            if (w && saved(*w) && held_as(w->path) == BtHold::Busy &&
                (bt_both(*w) ? !keeps(*w, now) : !plays_to(*w))) {
                if (bt_both(*w) && way_known(*w))
                    way_set(w->path, false);
                arrive(*w, false, now);
            }
            c = pcm(path);
            if (!c)
                return;
        }
        auto it = p.find("Volume");
        if (it != p.end() && it->second.type == BtValue::Bytes)
            peer_volume(*c, it->second.bytes, now);
        if (was && !c->running && c->transport == "A2DP-sink") {
            if (c->opened) {
                c->opened = false;
                BtEvent e;
                e.type = BtEvent::Closed;
                e.path = c->path;
                e.value = "pcm stopped";
                e.sink = true;
                ev_.push_back(e);
            }
        }
        if (c->transport == "A2DP-source" && was != c->running)
            c->stop_at = was && c->opened ? now + kBtSettleMs : -1;
        if (BtPcm* again = pcm(path))
            pcm_ready(*again);
        sink_again();
        if (audio_up(""))
            fast(false, now);
        run_check();
        return;
    }
    if (iface == "org.bluez.MediaTransport1") {
        transport_state(path, p, now);
        auto t = transports_.find(path);
        if (t != transports_.end() && p.count("Volume"))
            if (BtDevice* d = dev(t->second)) {
                level_heard(d->path, p);
                set_absolute(*d, true, now);
                for (auto& c : m_.pcms)
                    if (c.device == d->path && c.transport == "A2DP-source" && !c.volume_ready && level_proven(c))
                        c.volume_ready = dirty_ = true;
            }
    }
}

void BtCore::on_reply(uint32_t id, const BtReply& r, int64_t now)
{
    dials_.erase(id);
    if (id && id == agent_call_) {
        agent_call_ = 0;
        if (!r.ok) {
            printf("funeos: bluetooth agent refused, %s %s\n", r.error.c_str(), bt_masked(r.message).c_str());
            agent_on_ = false;
            agent_cap_.clear();
        }
        return;
    }
    if (id && (id == pol_.off || id == pol_.set || id == pol_.get || pol_.trusts.count(id))) {
        policy_reply(id, r, now);
        return;
    }
    if (id && trust_.calls.count(id)) {
        trust_reply(id, r, now);
        return;
    }
    if (id && id == handoff_.call) {
        handoff_.call = 0;
        if (handoff_.stage == 1 && audio_up(handoff_.old))
            handoff_step(now);
        return;
    }
    auto sr = strays_.find(id);
    if (sr != strays_.end()) {
        if (!r.ok && r.error != "org.bluez.Error.NotConnected") {
            const BtDevice* d = dev(sr->second);
            printf("funeos: bluetooth stream refusal %s failed, %s %s\n",
                   bt_masked(d && !d->address.empty() ? d->address.c_str() : sr->second.c_str()).c_str(),
                   r.error.c_str(), bt_masked(r.message).c_str());
        }
        strays_.erase(sr);
        return;
    }
    auto drop = drops_.find(id);
    if (drop != drops_.end()) {
        if (const BtDevice* d = dev(drop->second))
            if (d->connected && d->avrcp)
                call(kBluez, d->path, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kAvrcpController)});
        drops_.erase(drop);
        return;
    }
    auto rm = removes_.find(id);
    if (rm != removes_.end()) {
        if (!r.ok && con_dev(rm->second)) {
            printf("funeos: bluetooth remove %s failed: %s\n", bt_masked(rm->second).c_str(), r.error.c_str());
            removing_.erase(rm->second);
        } else if (!r.ok && r.error != "org.bluez.Error.DoesNotExist" && dev(rm->second)) {
            bool rec = pend(rm->second) || pend_set(rm->second, true);
            printf("funeos: bluetooth remove %s failed: %s, refused %s\n", bt_masked(rm->second).c_str(),
                   r.error.c_str(), rec ? "until the next start" : "for this session");
            if (rec) {
                if (rm->second == repair_.dev) {
                    repair_.own = false;
                    repair_end(false, "removal failed");
                }
                removing_.erase(rm->second);
                remove_tries_.erase(rm->second);
            } else if (++remove_tries_[rm->second] >= kBtRemoveTries) {
                remove_owed_.insert(con::path_addr(rm->second));
            } else if (remove_at_ < 0) {
                remove_at_ = now + kBtPairableRetryMs;
            }
        } else {
            remove_tries_.erase(rm->second);
            if (r.ok || r.error == "org.bluez.Error.DoesNotExist")
                bond_gone(rm->second);
        }
        removes_.erase(rm);
        return;
    }
    if (id && id == pairable_call_) {
        pairable_call_ = 0;
        if (!r.ok && r.error == "org.bluez.Error.Busy")
            log_event("funeos: bluetooth Pairable write busy\n");
        else if (!r.ok)
            printf("funeos: bluetooth Pairable write refused: %s\n", r.error.c_str());
        if (!r.ok && !pairable_again_)
            pairable_retry_ = now + kBtPairableRetryMs;
        pairable_again_ = false;
        return;
    }
    if (id && id == power_call_) {
        power_call_ = 0;
        if (!r.ok) {
            printf("funeos: bluetooth Powered true refused: %s\n", r.error.c_str());
            fail(BtRow::Policy, now);
        }
        return;
    }
    if (id && id == profile_call_) {
        profile_call_ = 0;
        if (!r.ok) {
            printf("funeos: bluetooth RegisterProfile failed: %s\n", r.error.c_str());
            fail(BtRow::Policy, now);
        }
        return;
    }
    if (id && id == con_profile_call_) {
        con_profile_call_ = 0;
        if (r.ok) {
            con_probe_at_ = now;
        } else {
            printf("funeos: console RegisterProfile failed: %s\n", r.error.c_str());
            con_profile_ = false;
            con_profile_block_ = true;
        }
        return;
    }
    if (sw_.active && id == sw_.get && sw_.phase == 1) {
        sw_.get = 0;
        if (r.ok && r.value.type == BtValue::List && !has_all(r.value.list, kRunUuids))
            sw_.phase = 2;
        return;
    }
    for (auto& w : writes_)
        if (w.second.id == id) {
            w.second.id = 0;
            BtPcm* c = pcm(w.first);
            if (w.second.arm && r.ok && c && c->transport != "A2DP-source") {
                c->volume_ready = true;
                dirty_ = true;
            } else if (r.ok && c && c->transport == "A2DP-source" && w.second.sent >= 0 && w.second.pending < 0) {
                w.second.ready_at = now + kBtVolumeSettleMs;
            }
            w.second.arm = false;
            bool again = !r.ok && !w.second.retried && w.second.pending < 0 && w.second.sent >= 0;
            if (!r.ok && r.error != w.second.failed)
                printf("funeos: bluetooth volume write %d to %s failed, %s%s\n", w.second.sent,
                       bt_masked(w.first).c_str(), r.error.c_str(), again ? ", sent again" : "");
            w.second.failed = r.ok ? std::string() : r.error;
            if (again) {
                w.second.pending = w.second.sent;
                w.second.retry = true;
            }
            write_volume(now);
            return;
        }
    for (auto& d : m_.devices)
        if (id && (id == d.rx.call || id == d.rx.recover)) {
            rx_reply(d, id, r, now);
            return;
        }
    if (id && run_.active && id == run_.call) {
        run_reply(r, now);
        set_connecting();
        return;
    }
    auto dc = disconnects_.find(id);
    if (dc != disconnects_.end()) {
        std::string path = dc->second;
        disconnects_.erase(dc);
        for (auto& u : disconnects_)
            if (u.second == path)
                return;
        if (m_.dropping.erase(path))
            dirty_ = true;
        if (path != relink_)
            return;
        relink_.clear();
        if (path != allowed_headset_ || m_.role != BtRole::Headphones || !ready_ || sw_.active || sink_gated() ||
            suspending())
            return;
        const BtDevice* d = dev(path);
        if (!r.ok && d && d->connected)
            for (BtPcm& c : m_.pcms)
                if (c.transport == "A2DP-source" && c.device == path)
                    pcm_ready(c);
        if (connect_pending(path))
            return;
        UserAct act(user_, hosted_);
        if (m_.connect_failed == path)
            m_.connect_failed.clear();
        if (uint32_t cid = call(kBluez, path, "org.bluez.Device1", "Connect"))
            connects_[cid] = path;
        set_connecting();
        return;
    }
    auto cn = connects_.find(id);
    if (cn != connects_.end()) {
        bool busy = r.error == "org.bluez.Error.InProgress" || r.error == "org.bluez.Error.AlreadyConnected" ||
                    r.message == "br-connection-busy" || r.message == "br-connection-already-connected";
        if (!r.ok && !busy && !(hosted_ && !dev(cn->second))) {
            const BtDevice* d = dev(cn->second);
            printf("funeos: bluetooth connect %s failed, %s %s\n",
                   bt_masked(d && !d->address.empty() ? d->address.c_str() : cn->second.c_str()).c_str(),
                   r.error.c_str(), bt_masked(r.message).c_str());
            if (by_hand(cn->second))
                m_.connect_failed = cn->second;
            m_.connect_fails++;
            dirty_ = true;
        }
        std::string path = cn->second;
        bool key = !r.ok && r.message == "br-connection-key-missing";
        connects_.erase(cn);
        if (r.ok) {
            key_once_.erase(path);
            if (BtDevice* o = dev(path))
                o->own_connect = o->connected;
        }
        if (key)
            key_missing(path, by_hand(path));
        set_connecting();
        const BtDevice* d = dev(path);
        if (busy && d && has(d->uuids, kBtSinkUuid))
            audio_soon(*d, now);
    }
    auto pr = pairs_.find(id);
    if (pr != pairs_.end()) {
        std::string path = pr->second;
        pairs_.erase(pr);
        Tap tap = tap_.id == id ? tap_ : Tap();
        if (tap_.id == id)
            tap_ = Tap();
        if (hosted_ && agent_on_ && pairs_.empty()) {
            call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent", {BtArg::path(kAgent)});
            agent_on_ = false;
        }
        if (hosted_ && m_.pair_target == path) {
            m_.pair_target.clear();
            dirty_ = true;
        }
        if (hosted_ && r.ok) {
            if (!own(path))
                own_pairs_.push_back(path);
            trust_own_ = true;
            set(kBluez, path, "org.bluez.Device1", "Trusted", BtArg::var(true));
            trust_own_ = false;
        }
        const BtDevice* got = dev(path);
        log_event("funeos: bluetooth pair %s ended at %lld ms, %s, %s, link %s, %zu services listed\n",
                  bt_masked(got && !got->address.empty() ? got->address.c_str() : path.c_str()).c_str(), (long long)now,
                  r.ok ? "ok" : r.error.c_str(), got && got->bonded ? "key stored" : "no key",
                  got && got->connected ? "up" : "down", got ? got->uuids.size() : 0);
        if (!r.ok && !(got && got->paired))
            menu_devs_.erase(path);
        source_ended(path, now);
        if (!r.ok && pair_again(tap, r.error, now))
            return;
        agent_sync();
        pairable_sync();
        if (!hosted_ && !r.ok && got && got->paired && got->bonded && !removing_.count(path)) {
            log_event("funeos: bluetooth pair %s: %s, paired from the other side\n",
                      bt_masked(got->address.empty() ? path.c_str() : got->address.c_str()).c_str(), r.error.c_str());
            return;
        }
        bool state = r.error == "org.bluez.Error.InProgress" || r.error == "org.bluez.Error.AlreadyExists" ||
                     r.error == "org.bluez.Error.AlreadyConnected" || !dev(path);
        if (hosted_ && !r.ok && state) {
            log_event("funeos: bluetooth pair %s: %s\n", bt_masked(path).c_str(), r.error.c_str());
            return;
        }
        if (!r.ok && m_.pair_timed_out == path) {
            if (m_.pair_target == path)
                m_.pair_target.clear();
            dirty_ = true;
            return;
        }
        if (!r.ok) {
            const BtDevice* f = dev(path);
            printf("funeos: bluetooth pair %s failed, %s%s\n",
                   bt_masked(f && !f->address.empty() ? f->address.c_str() : path.c_str()).c_str(), r.error.c_str(),
                   tap.typed ? ", pin typed" : tap.pin ? ", pin asked" : tap.code ? ", code tried" : "");
            if ((tap.zero || tap.typed) && dev(path) &&
                (m_.window == BtWindow::Source || m_.window == BtWindow::Both)) {
                m_.pin_needed.insert(path);
                m_.window_end = std::max(m_.window_end, now + kBtWindowMs);
                const BtDevice* d = dev(path);
                log_event("funeos: bluetooth pair %s needs a pin\n",
                          bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str());
            }
            if (m_.pair_target == path)
                m_.pair_target.clear();
            m_.pair_failed = path;
            BtEvent e;
            e.type = BtEvent::PairFailed;
            e.path = path;
            if (tap.pin && m_.pin_needed.count(path))
                e.value = "pin needed";
            else if (r.error == "org.bluez.Error.AuthenticationRejected" ||
                     r.error == "org.bluez.Error.AuthenticationCanceled")
                e.value = "refused";
            else if (r.error == "org.bluez.Error.AuthenticationTimeout" ||
                     r.error == "org.bluez.Error.ConnectionAttemptFailed")
                e.value = "did not answer";
            ev_.push_back(e);
            dirty_ = true;
        }
        return;
    }
    auto sel = selects_.find(id);
    if (sel != selects_.end()) {
        SrcSel s = sel->second;
        selects_.erase(sel);
        BtDevice* d = dev(s.device);
        if (r.ok && d && !s.codec.empty())
            src_mem(*d).fails.erase(s.codec);
        if (!r.ok && !s.codec.empty()) {
            const char* addr = d && !d->address.empty() ? d->address.c_str() : s.device.c_str();
            printf("funeos: bluetooth codec %s refused by %s: %s%s%s\n", s.codec.c_str(), bt_masked(addr).c_str(),
                   r.error.c_str(), r.message.empty() ? "" : ", ", bt_masked(r.message).c_str());
            bool quiet = r.error == "org.freedesktop.DBus.Error.NoReply" ||
                         r.error == "org.freedesktop.DBus.Error.UnknownMethod";
            SrcMem* mem = d ? &src_mem(*d) : nullptr;
            if (mem && (!quiet || ++mem->fails[s.codec] >= 2) && mem->refused.insert(s.codec).second) {
                printf("funeos: bluetooth codec %s %s refused\n", bt_masked(addr).c_str(), s.codec.c_str());
                if (!s.any) {
                    BtEvent e;
                    e.type = BtEvent::CodecRefused;
                    e.path = s.device;
                    e.value = lower(s.codec);
                    ev_.push_back(e);
                }
            }
        }
        if (BtPcm* c = pcm(s.path)) {
            if (!r.ok && s.any && m_.headphones_codec == BtCodec::Aptx && s.codec == "aptX-HD" && d &&
                src_mem(*d).refused.count(s.codec))
                c->selected = false;
            pcm_ready(*c);
        }
        return;
    }
    auto op = opens_.find(id);
    if (op != opens_.end()) {
        BtPcm* c = pcm(op->second.first);
        BtEvent e;
        e.path = op->second.first;
        bool stale = c && c->seq != op->second.second;
        opens_.erase(op);
        if (stale) {
            for (int f : r.fds)
                ::close(f);
            log_event("funeos: bluetooth open reply for a removed pcm %s dropped\n", bt_masked(e.path).c_str());
            return;
        }
        bool shut = c && c->transport == "A2DP-sink" && sink_gated();
        if (shut)
            c->released = true;
        if (r.ok && r.fds.size() >= 2 && c && !shut && c->supported) {
            e.type = BtEvent::Opened;
            e.pcm_fd = r.fds[0];
            e.ctl_fd = r.fds[1];
            e.format = c->format;
            e.rate = c->rate;
            e.channels = c->channels;
            e.sink = c->transport == "A2DP-sink";
            c->opened = true;
            c->ready_format = c->format;
            c->ready_rate = c->rate;
        } else {
            for (int f : r.fds)
                ::close(f);
            e.type = BtEvent::OpenFailed;
            e.value = r.ok && c && !shut && !c->supported ? "pcm unsupported" : r.error;
        }
        ev_.push_back(e);
        if (e.type == BtEvent::OpenFailed && c && c->transport == "A2DP-source")
            post(BtEvent::AudioFailed, c->device);
        dirty_ = true;
        return;
    }
    for (int f : r.fds)
        ::close(f);
    auto it = polls_.find(id);
    if (it == polls_.end())
        return;
    BtPlayer* pl = player_at(it->second);
    polls_.erase(it);
    if (pl && r.ok && r.value.type == BtValue::Int) {
        pl->position = (uint32_t)r.value.i;
        pl->position_at = now;
        pos_dirty_ = true;
    }
}

void BtCore::bring_up(int64_t now)
{
    if (!wanted(now))
        return;
    policy(true, now);
}

void BtCore::role_setup(int64_t now)
{
    if (hosted_) {
        if (!wanted(now))
            return;
        none_ = false;
        ready_ = true;
        m_.up = true;
        m_.switching = m_.role_switch = false;
        fails_ = 0;
        dirty_ = true;
        ready();
        return;
    }
    std::string t = redo_target_;
    redo_target_.clear();
    if (none_role()) {
        if (wanted(now))
            go_none(now);
        return;
    }
    std::string out;
    bool same = port_.run({"role", "--query"}, &out) == 0 && query_matches(out) &&
                has_all(m_.uuids, kRunUuids);
    if (!wanted(now))
        return;
    if (same) {
        rx_run_ = m_.role == BtRole::Receiver;
        daemon_pct_ = initial_arg(out);
        ready_ = true;
        m_.up = true;
        fails_ = 0;
        dirty_ = true;
        ready();
        stack_ready(now);
        run_boot(now);
        return;
    }
    const BtDevice* d = t.empty() ? nullptr : dev(t);
    bool call = m_.role == BtRole::Headphones && d && d->paired && !removing_.count(t);
    begin_switch(m_.role, call ? t : "", !call, now);
}

void BtCore::ready()
{
    if (!starting_)
        return;
    starting_ = false;
    ready_due_ = true;
}

bool BtCore::take_ready(int64_t& since)
{
    if (!ready_due_)
        return false;
    ready_due_ = false;
    since = start_at_;
    return true;
}

void BtCore::begin_switch(BtRole r, const std::string& target, bool boot, int64_t now, bool bals)
{
    const BtDevice* on = target.empty() ? nullptr : dev(target);
    bool again = r == BtRole::Headphones && m_.role == r && on && (on->connected || target == again_.path);
    again_ = Again();
    if (again)
        src_mem(*on).sent = 0;
    sw_ = Switch();
    sw_.active = true;
    sw_.role = r;
    sw_.target = target;
    sw_.again = again;
    sw_.boot = boot;
    const BtDevice* sel = dev(m_.last_phone);
    sw_.reconnect = !boot && r == BtRole::Receiver && m_.role == BtRole::Receiver && m_.live && !m_.link && sel &&
                    sel->connected;
    sw_.bals = bals;
    sw_.phase = 1;
    rx_clear();
    bals_window_ = bals_restore_ = false;
    none_ = false;
    ready_ = false;
    m_.up = false;
    m_.switching = true;
    m_.role_switch = false;
    m_.uuids.clear();
    dirty_ = true;
    if (!m_.adapter.empty())
        sw_.get = call(kBluez, m_.adapter, kProps, "Get", {BtArg::str("org.bluez.Adapter1"), BtArg::str("UUIDs")});
    std::vector<std::string> args = role_args(bals && none_role() ? BtRole::Receiver : r);
    rx_run_ = args[1] == "sink";
    int rc = port_.run(args, nullptr);
    daemon_pct_ = rc == 0 ? initial_arg(args.back()) : -1;
    if (!wanted(now))
        return;
    if (rc != 0) {
        switch_fail(now);
        return;
    }
    sw_.deadline = now + kBtSwitchMs;
}

void BtCore::switch_uuids(int64_t now)
{
    if (!sw_.active)
        return;
    bool in = has_all(m_.uuids, kRunUuids);
    if (sw_.phase == 1 && !in)
        sw_.phase = 2;
    else if (sw_.phase == 3 && in) {
        sw_.phase = 4;
        sw_.settle_at = now + kBtSettleMs;
    }
}

void BtCore::switch_done(int64_t now)
{
    if (!wanted(now))
        return;
    Switch s = sw_;
    sw_ = Switch();
    ready_ = true;
    m_.up = true;
    m_.switching = m_.role_switch = false;
    fails_ = 0;
    dirty_ = true;
    bool comp = m_.pending == BtWindow::Companion;
    if (m_.pending != BtWindow::Both)
        m_.pending = BtWindow::None;
    if (s.reconnect) {
        entry_ = true;
        phone_held_.clear();
    }
    if (s.bals) {
        bals_window_ = comp;
        bals_restore_ = !comp;
    }
    next_headset_ = s.role == BtRole::Headphones ? s.target : std::string();
    if (s.again)
        again_.path = s.target;
    ready();
    stack_ready(now);
    if (comp)
        companion_open(now);
    if (s.window == BtWindow::Receiver)
        open_pairing(now);
    else if (s.window == BtWindow::Source)
        search(now);
    if (!s.pair.empty())
        pair(s.pair, now, m_.window == BtWindow::Both);
    if (s.boot) {
        run_boot(now);
        return;
    }
    if (!ready_ || sw_.active || bals_restore_)
        return;
    next_headset_.clear();
    again_ = Again();
    BtDevice* d = dev(s.target);
    if (d && d->paired && !removing_.count(d->path) && !none_role() && s.role == BtRole::Headphones) {
        allowed_headset_ = s.target;
        if (uint32_t id = call(kBluez, s.target, "org.bluez.Device1", "Connect"))
            connects_[id] = s.target;
        set_connecting();
        if (s.again) {
            again_.path = s.target;
            again_.left = kBtAgainAsks;
            again_.at = now + kBtAgainMs;
            again_.end = now + kBtAgainEndMs;
        }
        if (d->connected) {
            d->checked = false;
            check_device(*d, now);
        }
    }
}

void BtCore::run_boot(int64_t now)
{
    Kind kind = std::exchange(rested_, false) ? Kind::Once : Kind::Boot;
    run_clear();
    if (m_.role != BtRole::Headphones || !m_.output_bt)
        return;
    const BtDevice* d = dev(m_.last_headset);
    if (d && d->paired && m_.last_headset_adapter != m_.address) {
        m_.last_headset_adapter = m_.address;
        dirty_ = true;
    }
    if (listed_ && ready_ && !headset_gone_ && !m_.last_headset.empty() && !m_.address.empty() &&
        m_.last_headset_adapter == m_.address && (!d || (!d->paired && !d->bonded && !d->connected)) &&
        m_.window == BtWindow::None && m_.pending == BtWindow::None && m_.bonding.empty() && pairs_.empty() &&
        kept_ == Kept::None) {
        log_event("funeos: bluetooth saved headset %s has no bond for this adapter, cleared\n",
                  bt_masked(d && !d->address.empty() ? d->address.c_str() : m_.last_headset.c_str()).c_str());
        m_.last_headset.clear();
        m_.last_headset_adapter.clear();
        dirty_ = true;
    }
    allowed_headset_ = m_.last_headset;
    if (!d || !d->paired)
        return;
    if (d->connected) {
        audio_soon(*d, now);
        return;
    }
    if (call_due_ && !known_.empty() &&
        (known_[0].way == BtWay::From || (known_[0].way == BtWay::None && known_[0].kind == BtWay::From)))
        return;
    if (searching())
        resume_later(d->path, kind);
    else
        run_start(kind, d->path, now, now);
}

void BtCore::run_start(Kind k, const std::string& target, int64_t at, int64_t now)
{
    if (hosted_)
        return;
    user_connect_.clear();
    uint32_t call = run_.active && run_.target == target ? run_.call : 0;
    run_ = Run();
    run_.active = true;
    run_.kind = k;
    run_.target = target;
    run_.lost_at = now;
    run_.call = call;
    run_.at = call ? -1 : at;
    if (m_.connect_failed == target)
        m_.connect_failed.clear();
    set_connecting();
}

bool BtCore::at_work() const
{
    if (suspended_ || m_.safe)
        return false;
    if (exiting_)
        return true;
    if (!enabled() || m_.off || m_.stopped)
        return false;
    if (!m_.up || m_.switching || m_.window != BtWindow::None || m_.pending != BtWindow::None)
        return true;
    return !m_.bonding.empty() || !m_.pair_target.empty() || !connects_.empty() ||
           (run_.active && (run_.phase == 'A' || run_.call || run_.audio_by >= 0));
}

void BtCore::run_clear()
{
    run_ = Run();
    set_connecting();
}

void BtCore::run_fail()
{
    if (run_.user || (run_.kind == Kind::Phone && run_.origin == Origin::Tap)) {
        m_.connect_failed = run_.target;
        m_.connect_fails++;
        dirty_ = true;
    }
    run_clear();
}

void BtCore::set_connecting()
{
    std::string t;
    if (run_.active && (run_.call || run_.audio_by >= 0) &&
        (run_.user || (run_.kind != Kind::Loss && !(run_.kind == Kind::Phone && run_.origin == Origin::Loss))))
        t = run_.target;
    else if (!connects_.empty())
        t = connects_.rbegin()->second;
    if (t == m_.connect_target)
        return;
    m_.connect_target = t;
    dirty_ = true;
}

void BtCore::on_gone(const std::string& path, const std::string& reason, int64_t now)
{
    const BtDevice* d = dev(path);
    log_event("funeos: bluetooth %s disconnected, %s\n",
              bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str(), reason.c_str());
    if (BtDevice* g = dev(path))
        rx_lost(*g, now);
    if (sw_.target == path && reason != "org.bluez.Reason.Local")
        sw_.again = false;
    if (again_.path == path) {
        if (reason != "org.bluez.Reason.Local")
            again_ = Again();
        else if (again_.left > 0)
            again_.at = now + kBtAgainGoneMs;
    }
    if (reason != "org.bluez.Reason.Timeout" && reason != "org.bluez.Reason.Unknown")
        return;
    if (!d || !d->paired || !ready_ || sw_.active || gated())
        return;
    if (run_.active && run_.target == path && run_.kind == Kind::Phone && (run_.audio_by >= 0 || run_.a2dp)) {
        bool tried = run_.tried, user = run_.user || run_.origin == Origin::Tap;
        run_start(Kind::Phone, path, now + kRunGaps[0], now);
        run_.call = 0;
        run_.at = now + kRunGaps[0];
        run_.tried = tried;
        run_.user = user;
        set_connecting();
        fast(true, now);
        return;
    }
    if (run_.active && run_.target == path && (run_.kind == Kind::Loss || run_.kind == Kind::Phone))
        return;
    if (m_.role == BtRole::Headphones) {
        if (!m_.output_bt || path != allowed_headset_ || path != m_.last_headset)
            return;
        if (searching()) {
            resume_later(path, Kind::Loss);
            return;
        }
        run_start(Kind::Loss, path, now + kRunGaps[0], now);
    } else {
        if (!m_.live || m_.link || none_role() || path != m_.last_phone || path == phone_held_)
            return;
        if (searching()) {
            resume_later(path, Kind::Phone);
            return;
        }
        run_start(Kind::Phone, path, now + kRunGaps[0], now);
    }
    fast(true, now);
}

void BtCore::want(int64_t now)
{
    if (hosted_)
        return;
    const std::string& h = m_.last_headset;
    if (m_.role != BtRole::Headphones || !m_.output_bt || !ready_ || sw_.active || gated() || suspending() ||
        m_.window == BtWindow::Source || h.empty())
        return;
    if ((!allowed_headset_.empty() && allowed_headset_ != h) || !dev(h) || !dev(h)->paired || audio_up(h) ||
        (run_.active && run_.call))
        return;
    if (searching()) {
        if (search_resume_.empty())
            resume_later(h, Kind::Once);
        return;
    }
    for (auto& c : connects_)
        if (c.second == h)
            return;
    if (want_at_ >= 0 && now - want_at_ < kBtWantGapMs)
        return;
    want_at_ = now;
    allowed_headset_ = h;
    if (m_.dropping.erase(h))
        dirty_ = true;
    user_connect_.clear();
    if (run_.active && run_.target == h) {
        run_.event = true;
        run_.held_at = run_.at;
        run_.at = run_.audio_by = -1;
    } else {
        run_start(Kind::Once, h, -1, now);
    }
    run_send();
}

void BtCore::audio_soon(const BtDevice& d, int64_t now)
{
    if (hosted_)
        return;
    if (m_.role != BtRole::Headphones || !m_.output_bt || none_role() || !ready_ || sw_.active || gated() ||
        suspending() || !d.connected || audio_up(d.path) || disconnecting(d.path))
        return;
    if (d.by_call && run_.active && run_.target == d.path)
        return;
    if (run_.active && run_.target == d.path && (run_.call || run_.audio_by >= 0))
        return;
    for (auto& c : connects_)
        if (c.second == d.path)
            return;
    if (searching()) {
        resume_later(d.path, Kind::Once);
        return;
    }
    int64_t at = now + kBtHeadsetAudioMs;
    bool waiting = run_.active && run_.target == d.path;
    if (waiting && run_.at >= 0 && run_.at <= now)
        return;
    if (waiting && run_.at >= 0 && run_.at < at)
        at = run_.at;
    log_event("funeos: bluetooth %s connected with no audio at %lld ms, connecting audio in %lld ms\n",
              bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(), (long long)now,
              (long long)(at - now));
    if (waiting) {
        run_.at = at;
        return;
    }
    run_start(Kind::Once, d.path, at, now);
}

void BtCore::allow_headset(const std::string& path)
{
    allowed_headset_ = path;
    if (m_.dropping.erase(path))
        dirty_ = true;
    for (BtPcm& c : m_.pcms)
        if (c.transport == "A2DP-source" && c.device == path) {
            c.spent = false;
            if (path != relink_)
                pcm_ready(c);
        }
}

bool BtCore::saved_up() const
{
    const std::string& h = allowed_headset_.empty() ? m_.last_headset : allowed_headset_;
    if (h.empty())
        return false;
    if (sw_.active && sw_.target == h)
        return true;
    for (const BtDevice& d : m_.devices)
        if (d.path == h && d.connected && !removing_.count(h))
            return true;
    for (auto& c : connects_)
        if (c.second == h)
            return true;
    return h == relink_ || (run_.active && run_.user && run_.target == h);
}

void BtCore::run_fire(int64_t now)
{
    run_.at = -1;
    if (!dev(run_.target) || !dev(run_.target)->paired) {
        run_clear();
        return;
    }
    if (audio_up(run_.target)) {
        run_done();
        fast(false, now);
        return;
    }
    for (auto it = connects_.begin(); it != connects_.end(); ++it)
        if (it->second == run_.target) {
            run_.call = it->first;
            run_.acl = false;
            run_.user = true;
            connects_.erase(it);
            set_connecting();
            return;
        }
    const BtDevice* d = dev(run_.target);
    if (run_.kind == Kind::Phone && run_.origin != Origin::Loss && audio_up("")) {
        run_clear();
        return;
    }
    if (run_.kind == Kind::Phone && run_.origin != Origin::Loss && !run_.a2dp && d->connected && !candidate(*d)) {
        run_.event = false;
        run_.audio_by = now + kBtAudioWaitMs;
        set_connecting();
        return;
    }
    run_send();
}

bool BtCore::learned(const std::string& path) const
{
    return std::find(m_.phones_a2dp.begin(), m_.phones_a2dp.end(), path) != m_.phones_a2dp.end();
}

bool BtCore::phone_run(Origin o, int64_t now, bool a2dp)
{
    const std::string& p = m_.last_phone;
    if (m_.role != BtRole::Receiver || !m_.live || m_.link || none_role() || !ready_ || sw_.active || gated() ||
        suspended_ || suspending() || p.empty() || !dev(p) || !dev(p)->paired || audio_up(p) || audio_up("") ||
        (run_.active && run_.target == p))
        return false;
    if (o != Origin::Tap && o != Origin::Recover && p == phone_held_)
        return false;
    if (const BtDevice* d = dev(p))
        if (d->rx.selecting)
            return false;
    run_start(Kind::Phone, p, now, now);
    run_.origin = o;
    set_connecting();
    if ((rx_a2dp_ || a2dp) && !learned(p))
        run_.a2dp = run_.tried = true;
    run_fire(now);
    return true;
}

void BtCore::run_entry(int64_t now)
{
    if (!entry_ || !ready_ || sw_.active || pol_.phase != 0 || !list_targeted() || m_.window != BtWindow::None ||
        m_.pending != BtWindow::None || kept_ != Kept::None || exiting_ ||
        (!m_.bonding.empty() && m_.bonding != m_.last_phone))
        return;
    entry_ = false;
    phone_run(Origin::Entry, now);
}

bool BtCore::turn_late(const std::string& path, bool turn, int64_t now)
{
    if (turn && !plays_else(path) && act_at_ > turned_at_ && act_dev_ == path)
        return true;
    if (turn && (plays_else(path) || act_at_ > turned_at_)) {
        log_event("funeos: bluetooth role turn for %s dropped, %s\n", bt_masked(path).c_str(),
                  plays_else(path) ? "another one plays" : "another one was tapped");
        hold(path, plays_else(path) ? BtHold::Busy : BtHold::Soon);
        return true;
    }
    if (!turn) {
        act_dev_ = path;
        act_at_ = now;
        turns_.clear();
        hears_dev_.clear();
    }
    no_dev_.clear();
    unhold(path);
    return false;
}

void BtCore::phone_select(const std::string& path, int64_t now, bool turn)
{
    if (refused("phone select")) {
        if (turn)
            log_event("funeos: bluetooth role turn lost, the receiver scope is not raised\n");
        return;
    }
    if (turn_late(path.empty() ? m_.last_phone : path, turn, now))
        return;
    if (!turn) {
        ran_dev_ = path.empty() ? m_.last_phone : path;
        ran_at_ = now;
    }
    const BtDevice* d = dev(path.empty() ? m_.last_phone : path);
    if (!d || bt_sink_only(*d) || (handoff_.gone && d->path == handoff_.target))
        return;
    if (m_.role != BtRole::Receiver) {
        std::string target = d->path;
        bool gone = d->connected && !candidate(*d);
        select_phone(*d);
        phone_held_.clear();
        set_role(BtRole::Receiver, "", now);
        if (m_.role != BtRole::Receiver)
            return;
        entry_ = false;
        handoff_ = Handoff();
        handoff_.target = target;
        handoff_.gone = gone;
        return;
    }
    std::string old = m_.last_phone;
    select_phone(*d);
    phone_held_.clear();
    const std::string& p = m_.last_phone;
    rx_abandon(p, now);
    if (!old.empty() && old != p && audio_up(old)) {
        const BtDevice* o = dev(old);
        handoff_ = Handoff();
        handoff_.old = old;
        handoff_.target = p;
        handoff_.stage = 1;
        handoff_.until = now + kBtHandoffMs;
        log_event("funeos: bluetooth phone handoff from %s\n",
                  bt_masked(o && !o->address.empty() ? o->address.c_str() : old.c_str()).c_str());
        if (o && candidate(*o))
            handoff_.call = call(kBluez, old, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kBtSourceUuid)});
        else
            call(kBluez, old, "org.bluez.Device1", "Disconnect");
        return;
    }
    if (run_.active && run_.kind == Kind::Phone && run_.target == p) {
        if (run_.call || run_.a2dp || run_.audio_by >= 0)
            return;
        run_.event = true;
        run_.held_at = run_.at;
        run_fire(now);
        return;
    }
    bool avrcp = d->connected && d->avrcp;
    if (avrcp && learned(p) && !audio_up(p)) {
        post(BtEvent::PhoneWaits, p);
        return;
    }
    phone_run(Origin::Tap, now, avrcp);
}

void BtCore::handoff_step(int64_t now)
{
    handoff_.until = now + kBtHandoffMs;
    if (handoff_.stage == 1) {
        handoff_.stage = 2;
        handoff_.call = call(kBluez, handoff_.old, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kBtSourceUuid)});
        return;
    }
    handoff_.stage = 3;
    call(kBluez, handoff_.old, "org.bluez.Device1", "Disconnect");
}

void BtCore::handoff_tick(int64_t now)
{
    if (handoff_.target.empty() || !ready_ || sw_.active)
        return;
    if (m_.role != BtRole::Receiver) {
        handoff_ = Handoff();
        return;
    }
    if (!handoff_.old.empty() && audio_up(handoff_.old)) {
        if (now < handoff_.until)
            return;
        const BtDevice* o = dev(handoff_.old);
        if ((handoff_.stage == 1 && o && candidate(*o)) || handoff_.stage == 2) {
            handoff_step(now);
            return;
        }
        if (handoff_.stage == 1) {
            handoff_.stage = 3;
            handoff_.until = now + kBtHandoffMs;
            call(kBluez, handoff_.old, "org.bluez.Device1", "Disconnect");
            return;
        }
        printf("funeos: bluetooth phone handoff from %s timed out, it still streams\n",
               bt_masked(o && !o->address.empty() ? o->address.c_str() : handoff_.old.c_str()).c_str());
        std::string t = handoff_.target;
        handoff_ = Handoff();
        if (o)
            select_phone(*o);
        BtEvent e;
        e.type = BtEvent::PickAgain;
        e.path = t;
        e.value = o ? (o->alias.empty() ? o->address : o->alias) : "";
        ev_.push_back(e);
        return;
    }
    if (handoff_.gone) {
        const BtDevice* g = dev(handoff_.target);
        if (handoff_.until < 0)
            handoff_.until = now + kBtHandoffMs;
        if (g && g->connected && now < handoff_.until)
            return;
        handoff_.gone = false;
    }
    if (pol_.phase != 0 || !list_targeted())
        return;
    std::string t = handoff_.target;
    handoff_ = Handoff();
    const BtDevice* d = dev(t);
    if (d && t == m_.last_phone)
        phone_run(Origin::Tap, now, d->connected && d->avrcp);
}

void BtCore::phone_wake(int64_t now)
{
    if (wake_at_ >= 0 && now - wake_at_ < kBtWantGapMs)
        return;
    if (phone_run(Origin::Wake, now))
        wake_at_ = now;
}

void BtCore::run_send()
{
    if (!hears_dev_.empty() && run_.target == hears_dev_ && run_.kind == Kind::Phone && run_.a2dp) {
        std::string path = run_.target;
        run_clear();
        hold(path, BtHold::Jack);
        return;
    }
    if (early_shut(run_.target) || (run_.kind == Kind::Phone && m_.window == BtWindow::Companion)) {
        run_.at = ticked_ + kRunGaps[0];
        set_connecting();
        return;
    }
    run_.acl = false;
    if (run_.kind == Kind::Phone)
        run_.call = call(kBluez, run_.target, "org.bluez.Device1", "ConnectProfile",
                         {BtArg::str(run_.a2dp ? kBtSourceUuid : kAvrcpTarget)});
    else
        run_.call = call(kBluez, run_.target, "org.bluez.Device1", "Connect");
    set_connecting();
}

void BtCore::run_reply(const BtReply& r, int64_t now)
{
    run_.call = 0;
    if (r.ok) {
        key_once_.erase(run_.target);
        if (BtDevice* o = run_.kind != Kind::Phone ? dev(run_.target) : nullptr)
            o->own_connect = o->connected;
    }
    bool event = run_.event;
    run_.event = false;
    bool user = run_.user || (run_.kind == Kind::Phone && run_.origin == Origin::Tap);
    const std::string& e = r.error;
    const std::string& msg = r.message;
    bool busy = e == "org.bluez.Error.InProgress" || e == "org.bluez.Error.AlreadyConnected" ||
                msg == "br-connection-busy" || msg == "br-connection-already-connected";
    if (run_.a2dp)
        arm(run_.target, busy && !r.ok, now);
    if (run_.a2dp && r.ok)
        if (BtDevice* t = dev(run_.target))
            rx_start(*t, now);
    if (audio_up(run_.target)) {
        run_done();
        fast(false, now);
        return;
    }
    if (run_.user && !r.ok && !busy) {
        run_.user = false;
        m_.connect_failed = run_.target;
        m_.connect_fails++;
        dirty_ = true;
        set_connecting();
    }
    const BtDevice* d = dev(run_.target);
    const char* addr = d && !d->address.empty() ? d->address.c_str() : run_.target.c_str();
    if (r.ok || (run_.a2dp && busy)) {
        unknown_acl_ = 0;
        run_.busy = 0;
        run_.audio_by = now + kBtAudioWaitMs;
        return;
    }
    if (run_.a2dp && msg != "br-connection-key-missing") {
        printf("funeos: bluetooth reconnect %s a2dp %s %s\n", bt_masked(addr).c_str(), e.c_str(),
               bt_masked(msg).c_str());
        run_.a2dp = false;
        if (msg == "br-connection-page-timeout" || msg == "br-connection-timeout" || msg == "br-connection-unknown")
            run_gap(now, false);
        else
            run_quiet(now, e == "org.bluez.Error.Failed" && msg == "br-connection-create-socket");
        return;
    }
    printf("funeos: bluetooth reconnect %s %c%d %s %s\n", bt_masked(addr).c_str(), run_.phase, run_.step + 1, e.c_str(),
           bt_masked(msg).c_str());
    bool stop = e == "org.bluez.Error.ProfileUnavailable" || e == "org.bluez.Error.NotReady" ||
                msg == "br-connection-key-missing" || msg == "br-connection-adapter-not-powered";
    bool slow = msg == "br-connection-refused" || msg == "br-connection-aborted-by-remote";
    bool unknown = msg == "br-connection-unknown";
    bool refusal = e == "org.bluez.Error.ProfileUnavailable" || msg == "br-connection-refused";
    if (refusal && run_.kind == Kind::Phone && (run_.origin == Origin::Entry || run_.origin == Origin::Tap)) {
        if (learned(run_.target) || run_.tried) {
            run_fail();
            return;
        }
        run_.a2dp = run_.tried = run_.once = true;
        run_send();
        return;
    }
    if (stop) {
        std::string target = run_.target;
        run_fail();
        if (msg == "br-connection-key-missing")
            key_missing(target, user && by_hand(target));
        return;
    }
    if (unknown) {
        if (run_.acl && ++unknown_acl_ == kRunBond)
            printf("funeos: bluetooth reconnect %s likely lost bond\n", bt_masked(addr).c_str());
    } else {
        unknown_acl_ = 0;
    }
    if (busy && run_.busy < kRunBusy) {
        run_.busy++;
        run_.at = now + kBtBusyMs;
        return;
    }
    run_.busy = 0;
    if (event && run_.kind != Kind::Once) {
        run_.at = std::max(run_.held_at, now + kRunGaps[0]);
        return;
    }
    run_gap(now, slow);
}

void BtCore::run_gap(int64_t now, bool slow)
{
    run_.step++;
    run_.audio_by = -1;
    if (slow && run_.kind != Kind::Boot)
        run_.phase = 'C';
    bool once = run_.kind == Kind::Phone && (run_.origin == Origin::Tap || run_.origin == Origin::Wake ||
                                             run_.origin == Origin::Recover || run_.once);
    if (run_.kind == Kind::Once || once || (run_.kind == Kind::Boot && run_.step >= kRunBoot)) {
        run_fail();
        return;
    }
    int64_t gap;
    if (run_.phase == 'A' && run_.kind == Kind::Boot)
        gap = kRunGaps[run_.step - 1];
    else if (run_.phase == 'A' && run_.step < 4)
        gap = kRunGaps[run_.step];
    else if (run_.phase != 'C' && now - run_.lost_at < kRunBEnd) {
        run_.phase = 'B';
        gap = kRunB + jitter_(kRunBJitter);
    } else {
        run_.phase = 'C';
        gap = kRunC + jitter_(kRunCJitter);
    }
    run_.at = now + gap;
    int64_t end = run_.kind == Kind::Phone ? kRunBEnd : kRunEnd;
    if (run_.kind != Kind::Boot && run_.at - run_.lost_at > end)
        run_fail();
    set_connecting();
}

void BtCore::run_quiet(int64_t now, bool clash)
{
    run_.audio_by = -1;
    if (run_.kind != Kind::Phone) {
        run_gap(now, true);
        return;
    }
    const BtDevice* d = dev(run_.target);
    std::string addr = d && !d->address.empty() ? d->address : run_.target;
    if (clash && d && d->connected && run_.yield_at < 0) {
        run_.yield_at = now;
        run_.tried = false;
        run_.audio_by = now + kRunYield;
        log_event("funeos: bluetooth reconnect %s a2dp failed with the link up, waiting %lld ms for the phone\n",
                  bt_masked(addr).c_str(), (long long)kRunYield);
        set_connecting();
        return;
    }
    if (!hears_dev_.empty() && run_.target == hears_dev_) {
        std::string path = run_.target;
        run_clear();
        hold(path, BtHold::Jack);
        return;
    }
    bool off = run_.yield_at >= 0 && (!d || !d->connected);
    if (!off && !run_.a2dp && !run_.tried && d && !audio_up("") && !learned(run_.target)) {
        log_event("funeos: bluetooth reconnect %s no a2dp from the phone in %lld ms, connecting a2dp\n",
                  bt_masked(addr).c_str(), (long long)kBtAudioWaitMs);
        run_.a2dp = run_.tried = true;
        run_send();
        return;
    }
    printf("funeos: bluetooth reconnect %s no a2dp in %lld ms\n", bt_masked(addr).c_str(),
           (long long)(run_.yield_at >= 0 ? now - run_.yield_at : kBtAudioWaitMs));
    if (!d || !candidate(*d)) {
        src_unbook(run_.target);
        call(kBluez, run_.target, "org.bluez.Device1", "Disconnect");
    }
    phone_held_ = run_.target;
    run_fail();
}

void BtCore::run_done()
{
    const BtDevice* d = dev(run_.target);
    const char* addr = d && !d->address.empty() ? d->address.c_str() : run_.target.c_str();
    log_event("funeos: bluetooth reconnect %s done at %c%d\n", bt_masked(addr).c_str(), run_.phase, run_.step + 1);
    unknown_acl_ = 0;
    key_once_.erase(run_.target);
    run_clear();
}

void BtCore::run_check()
{
    if (run_.active && !run_.call && audio_up(run_.target))
        run_done();
}

void BtCore::sink_up(const BtPcm& c)
{
    if (c.transport != "A2DP-sink" || m_.role != BtRole::Receiver || sink_gated())
        return;
    const BtDevice* d = dev(c.device);
    if (!d)
        return;
    if (c.device != m_.last_phone) {
        bool old = (!handoff_.old.empty() && c.device == handoff_.old) || rx_selecting(c.device) ||
                   (d->rx.drop_by >= 0 && c.appeared_at <= d->rx.drop_by);
        for (const BtPcm& o : m_.pcms)
            if (old || (o.transport == "A2DP-sink" && o.device != c.device && audio_up(o.device))) {
                printf("funeos: bluetooth phone %s audio refused, another phone streams\n",
                       bt_masked(d->address.empty() ? d->path.c_str() : d->address.c_str()).c_str());
                call(kBluez, c.device, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kBtSourceUuid)});
                return;
            }
        select_phone(*d);
    }
    for (const BtDevice& o : m_.devices)
        if (o.path != c.device && o.connected && o.avrcp && !bt_sink_only(o))
            drops_[call(kBluez, o.path, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kAvrcpTarget)})] = o.path;
}

void BtCore::refuse_stray(const BtPcm& c)
{
    const BtDevice* d = dev(c.device);
    bool sink = c.transport == "A2DP-sink";
    if (!d || (sink && audio_up(c.device)))
        return;
    printf("funeos: bluetooth %s refused %s\n",
           sink ? "phone stream in the headphones role" : "source stream on the receiver page",
           bt_masked(d->address.empty() ? d->path.c_str() : d->address.c_str()).c_str());
    strays_[call(kBluez, d->path, "org.bluez.Device1", "DisconnectProfile",
                 {BtArg::str(sink ? kBtSourceUuid : kBtSinkUuid)})] = d->path;
}

bool BtCore::blocked(const BtPcm& c) const
{
    if (unanswered(c.device) || unkept_.count(c.device))
        return true;
    if (removing_.count(c.device))
        return true;
    if (c.transport == "A2DP-source")
        return m_.role == BtRole::Headphones && !allowed_headset_.empty() && c.device != allowed_headset_ &&
               saved_up();
    if (c.transport != "A2DP-sink" || m_.role != BtRole::Receiver)
        return false;
    if (!m_.last_phone.empty())
        return c.device != m_.last_phone;
    for (const BtPcm& o : m_.pcms)
        if (o.transport == "A2DP-sink" && o.opened && o.device != c.device)
            return true;
    return false;
}

void BtCore::arm(const std::string& path, bool busy, int64_t now)
{
    watch_ = Watch();
    watch_.dev = path;
    watch_.busy = busy;
    watch_.until = now + kBtAudioWaitMs;
    for (auto& t : transports_)
        if (t.second == path) {
            watch_.transport = t.first;
            watch_.a2dp_at = now;
            auto st = states_.find(t.first);
            if (st != states_.end() && st->second != "idle")
                watch_.started = now;
        }
    const BtPlayer* pl = addressed(path);
    if (pl && pl->status == "playing")
        watch_.playing_at = now;
}

void BtCore::watch_start(const std::string& path, int64_t now)
{
    if (path != watch_.dev || watch_.transport.empty() || watch_.started >= 0)
        return;
    watch_.started = now;
    watch_.suspended = -1;
}

void BtCore::watch_stop(const std::string& path, int64_t now)
{
    if (path != watch_.dev || watch_.transport.empty() || watch_.started < 0)
        return;
    int64_t ran = now - watch_.started;
    if (ran >= kBtRxSuspendMs) {
        log_event("funeos: bluetooth phone stream held %lld ms, watch off\n", (long long)ran);
        watch_ = Watch();
        return;
    }
    watch_.started = -1;
    watch_.ran = ran;
    const BtPlayer* pl = addressed(path);
    if (pl && pl->status == "playing") {
        phone_waits(now);
        return;
    }
    watch_.suspended = now;
}

void BtCore::watch_status(const BtPlayer& pl, const std::string& was, int64_t now)
{
    if (pl.device.empty() || pl.device != watch_.dev || pl.status == was || addressed(pl.device) != &pl)
        return;
    if (pl.status != "playing") {
        watch_.playing_at = -1;
        return;
    }
    watch_.playing_at = now;
    if (watch_.suspended >= 0 && now - watch_.suspended <= kBtRxStatusMs)
        phone_waits(now);
}

int64_t BtCore::stall_at() const
{
    if (watch_.transport.empty() || watch_.started >= 0 || watch_.playing_at < 0)
        return -1;
    auto st = states_.find(watch_.transport);
    if (st != states_.end() && st->second != "idle")
        return -1;
    for (const BtPcm& c : m_.pcms)
        if (c.device == watch_.dev && c.transport == "A2DP-sink" && c.running)
            return -1;
    return std::max(watch_.a2dp_at, watch_.playing_at) + kBtRxStallMs;
}

void BtCore::phone_waits(int64_t now)
{
    int64_t stall = stall_at();
    std::string p = watch_.dev;
    bool busy = watch_.busy;
    int64_t ran = stall >= 0 && now >= stall ? now - std::max(watch_.a2dp_at, watch_.playing_at) : watch_.ran;
    watch_ = Watch();
    const BtDevice* d = dev(p);
    printf("funeos: bluetooth phone %s suspended a device opened stream after %lld ms, waiting for the phone\n",
           bt_masked(d && !d->address.empty() ? d->address.c_str() : p.c_str()).c_str(), (long long)ran);
    if (d && candidate(*d))
        call(kBluez, p, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kBtSourceUuid)});
    else if (d)
        call(kBluez, p, "org.bluez.Device1", "Disconnect");
    phone_held_ = p;
    if (!busy && !learned(p)) {
        m_.phones_a2dp.push_back(p);
        dirty_ = true;
    }
    if (run_.active && run_.target == p)
        run_clear();
    post(BtEvent::PhoneWaits, p);
}

bool BtCore::audio_up(const std::string& path) const
{
    const char* t = m_.role == BtRole::Headphones ? "A2DP-source" : "A2DP-sink";
    for (auto& c : m_.pcms) {
        if (c.transport != t || stray(c) || (!path.empty() && c.device != path))
            continue;
        for (auto& d : m_.devices)
            if (d.path == c.device && d.connected)
                return true;
    }
    return false;
}

void BtCore::fast(bool on, int64_t now)
{
    if (on) {
        if (!fast_ok_)
            return;
        fast_until_ = now + kBtFastMs;
        if (fast_)
            return;
    } else {
        fast_until_ = -1;
        if (!fast_)
            return;
    }
    fast_ = on;
    port_.fast_connectable(on);
}

void BtCore::stack_ready(int64_t now)
{
    fast_ = false;
    fast_until_ = -1;
    port_.fast_connectable(false);
    if (!none_role() && !audio_up(""))
        fast(true, now);
}

void BtCore::set_role(BtRole r, const std::string& target, int64_t now)
{
    redo_target_.clear();
    if (hosted_)
        return;
    if ((!ready_ && !sw_.active) || refused("role", r))
        return;
    m_.connect_failed.clear();
    rx_clear();
    next_headset_.clear();
    again_ = Again();
    close_companion(target);
    for (auto& d : m_.devices)
        if (d.connected && !candidate(d) && d.path != target && held_as(d.path) == BtHold::None) {
            src_unbook(d.path);
            call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
        }
    left_.erase(target);
    if (m_.window != BtWindow::None)
        close_window();
    if (target.empty() || target != m_.bonding)
        end_bonding();
    if (r != BtRole::Headphones) {
        kept_ = Kept::None;
        kept_path_.clear();
    }
    m_.role = r;
    run_clear();
    watch_ = Watch();
    entry_ = r == BtRole::Receiver && m_.live;
    search_resume_.clear();
    if (r == BtRole::Headphones && !target.empty())
        allowed_headset_ = target;
    begin_switch(r, target, false, now);
    m_.role_switch = m_.switching;
    sw_.reconnect = false;
}

void BtCore::connect(const std::string& path, int64_t now, bool turn)
{
    if (handoff_.gone && path == handoff_.target) {
        log_event("funeos: bluetooth connect dropped, handoff hold\n");
        return;
    }
    if (early_shut(path)) {
        log_event("funeos: bluetooth connect dropped, its pairing still ends\n");
        m_.connect_failed = path;
        dirty_ = true;
        return;
    }
    bool silent = turn || held_as(path) != BtHold::None;
    if (turn_late(path, turn, now))
        return;
    BtDevice* d = dev(path);
    user_connect_ = path;
    if ((!d || has(d->uuids, kBtSinkUuid)) && keep(Kept::Connect, path))
        return;
    if (!d || refused("connect", has(d->uuids, kBtSinkUuid) ? BtRole::Headphones : BtRole::Receiver))
        return;
    if (m_.dropping.erase(path))
        dirty_ = true;
    bool headset = has(d->uuids, kBtSinkUuid);
    BtRole want = headset ? BtRole::Headphones : BtRole::Receiver;
    if (!headset && m_.role == BtRole::Receiver)
        return;
    if (sw_.active && headset && want == sw_.role) {
        sw_.again = sw_.again && sw_.target == path;
        sw_.target = path;
        sw_.boot = false;
        allowed_headset_ = path;
        return;
    }
    if (headset && want != m_.role && (m_.window == BtWindow::Companion || m_.pending == BtWindow::Companion)) {
        kept_ = Kept::Connect;
        kept_path_ = path;
        dirty_ = true;
        log_event("funeos: bluetooth connect kept until the phone app window closes\n");
        return;
    }
    if (want != m_.role || !ready_) {
        set_role(want, headset ? path : "", now);
        return;
    }
    if (run_.active && run_.target != path)
        run_clear();
    if (search_resume_ != path)
        search_resume_.clear();
    if (run_.active && run_.call)
        return;
    bool up = d->connected && audio_up(d->path) && !silent;
    if (up && !headset)
        return;
    std::set<std::string> drop;
    for (auto& o : m_.devices)
        if (!hosted_ && o.connected && o.path != path && has(o.uuids, kBtSinkUuid) &&
            held_as(o.path) == BtHold::None)
            drop.insert(o.path);
    for (auto it = connects_.begin(); it != connects_.end();)
        if (!hosted_ && it->second != path) {
            if (dev(it->second))
                drop.insert(it->second);
            it = connects_.erase(it);
        } else {
            ++it;
        }
    for (auto& o : drop) {
        src_unbook(o);
        if (uint32_t id = call(kBluez, o, "org.bluez.Device1", "Disconnect")) {
            disconnects_[id] = o;
            m_.dropping.insert(o);
            dirty_ = true;
        }
    }
    relink_.clear();
    for (auto& u : disconnects_)
        if (u.second == path)
            relink_ = path;
    allow_headset(path);
    if (!up && relink_.empty()) {
        if (m_.connect_failed == path)
            m_.connect_failed.clear();
        if (uint32_t id = call(kBluez, path, "org.bluez.Device1", "Connect"))
            connects_[id] = path;
    }
    set_connecting();
}

bool BtCore::disconnecting(const std::string& path) const
{
    for (auto& u : disconnects_)
        if (u.second == path)
            return true;
    return false;
}

void BtCore::disconnect(const std::string& path)
{
    if (redo_target_ == path)
        redo_target_.clear();
    if (handoff_.target == path || (!ready_ && path == m_.last_phone)) {
        handoff_ = Handoff();
        entry_ = false;
    }
    if (BtDevice* d = dev(path)) {
        d->rx = BtRx();
        src_unbook(path);
        if (relink_ == path)
            relink_.clear();
        if (again_.path == path)
            again_ = Again();
        if (sw_.target == path)
            sw_.target.clear();
        if (search_resume_ == path)
            search_resume_.clear();
        if (next_headset_ == path)
            next_headset_.clear();
        if (kept_ == Kept::Connect && kept_path_ == path) {
            kept_ = Kept::None;
            kept_path_.clear();
        }
        d->checked = true;
        if (run_.active && run_.target == path)
            run_clear();
        if (uint32_t id = call(kBluez, path, "org.bluez.Device1", "Disconnect"))
            disconnects_[id] = path;
    }
}

void BtCore::forget(const std::string& path, const char* why)
{
    if (refused("forget"))
        return;
    const BtDevice* f = dev(path);
    printf("funeos: bluetooth forget %s (%s)\n",
           bt_masked(f && !f->address.empty() ? f->address.c_str() : path.c_str()).c_str(), why);
    if (f && !m_.adapter.empty()) {
        if (uint32_t id = call(kBluez, m_.adapter, "org.bluez.Adapter1", "RemoveDevice", {BtArg::path(path)}))
            removes_[id] = path;
        removing_.insert(path);
        menu_devs_.erase(path);
        keyless_.erase(path);
    }
    clear_device(path);
}

void BtCore::clear_device(const std::string& path)
{
    if (BtDevice* d = dev(path)) {
        d->rx = BtRx();
        rx_mem_.erase(d->address.empty() ? d->path : d->address);
        src_mem_.erase(d->address.empty() ? d->path : d->address);
    }
    src_unbook(path);
    trust_drop(path);
    if (handoff_.target == path)
        handoff_ = Handoff();
    if (redo_target_ == path)
        redo_target_.clear();
    if (sw_.target == path)
        sw_.target.clear();
    auto learned_at = std::find(m_.phones_a2dp.begin(), m_.phones_a2dp.end(), path);
    if (learned_at != m_.phones_a2dp.end())
        m_.phones_a2dp.erase(learned_at);
    if (watch_.dev == path)
        watch_ = Watch();
    if (m_.last_phone == path) {
        m_.last_phone.clear();
        m_.last_phone_name.clear();
        m_.phone_forgets++;
    }
    if (m_.last_headset == path) {
        m_.last_headset.clear();
        m_.last_headset_adapter.clear();
    }
    if (allowed_headset_ == path)
        allowed_headset_.clear();
    if (next_headset_ == path)
        next_headset_.clear();
    if (again_.path == path)
        again_ = Again();
    m_.pin_needed.erase(path);
    m_.dropping.erase(path);
    key_once_.erase(path);
    cut_.erase(path);
    if (run_.target == path)
        run_clear();
    if (search_resume_ == path)
        search_resume_.clear();
    if (m_.companion_phone == path)
        m_.companion_phone.clear();
    if (held_bind_ == path)
        drop_hold();
    bonded_at_open_.erase(path);
    if (approved_prev_ == path)
        approved_prev_.clear();
    if (sink_prev_ == path)
        sink_prev_.clear();
    dirty_ = true;
}

void BtCore::open_pairing(int64_t now)
{
    if (hosted_ || refused("pairing"))
        return;
    if (both())
        menu_close();
    close_companion("");
    if (run_.active && run_.kind == Kind::Phone && run_.origin != Origin::Loss) {
        entry_ = entry_ || run_.origin == Origin::Entry;
        run_clear();
    }
    if (m_.role != BtRole::Receiver)
        set_role(BtRole::Receiver, "", now);
    if (held_ && held_stored_)
        refuse_held("pairing window opened");
    if (sw_.active) {
        sw_.window = m_.pending = BtWindow::Receiver;
        dirty_ = true;
        return;
    }
    m_.window = BtWindow::Receiver;
    m_.window_end = now + kBtWindowMs;
    m_.pair_target.clear();
    if (!key_sync()) {
        printf("funeos: bluetooth pairing window refused, no key watch\n");
        window_refused(BtWindow::Receiver);
        m_.window = BtWindow::None;
        key_sync();
        dirty_ = true;
        return;
    }
    agent_sync();
    pairable_sync();
    adapter_set("Discoverable", true);
    dirty_ = true;
}

void BtCore::search(int64_t now)
{
    if (refused("search") || keep(Kept::Search, ""))
        return;
    if (both())
        menu_close();
    close_companion("");
    if (m_.role != BtRole::Headphones)
        set_role(BtRole::Headphones, "", now);
    if (run_.active) {
        search_resume_ = run_.target;
        run_clear();
    }
    if (sw_.active) {
        sw_.window = m_.pending = BtWindow::Source;
        dirty_ = true;
        return;
    }
    m_.window = BtWindow::Source;
    m_.window_end = now + kBtWindowMs;
    m_.pair_failed.clear();
    m_.connect_failed.clear();
    if (!key_sync()) {
        printf("funeos: bluetooth search window refused, no key watch\n");
        window_refused(BtWindow::Source);
        close_window();
        key_sync();
        return;
    }
    agent_sync();
    pairable_sync();
    if (!m_.adapter.empty())
        call(kBluez, m_.adapter, "org.bluez.Adapter1", "StartDiscovery");
    dirty_ = true;
}

void BtCore::pair(const std::string& path, int64_t now, bool menu)
{
    if (menu && m_.window != BtWindow::Both) {
        log_event("funeos: bluetooth pair dropped, the pairing menu's window is not open\n");
        m_.pair_failed = path;
        post(BtEvent::PairFailed, path);
        dirty_ = true;
        return;
    }
    kept_menu_ = menu;
    if (refused("pair") || keep(Kept::Pair, path))
        return;
    if (m_.window == BtWindow::Both) {
        const BtDevice* t = dev(path);
        if (!t || t->paired || held_ || !pairs_.empty()) {
            log_event("funeos: bluetooth pair dropped, %s\n",
                      !t          ? "no such device"
                      : t->paired ? "already paired"
                      : held_     ? "a question is open"
                                  : "another one runs");
            if (!t)
                post(BtEvent::PairFailed, path);
            return;
        }
        for (BtDevice& d : m_.devices)
            if (d.window_paired && !d.source_paired && d.path != m_.bonding && !removing_.count(d.path))
                menu_drop(d, "another pairing started");
        m_.window_end = now + kBtWindowMs;
    } else if (m_.window != BtWindow::Source) {
        search(now);
    }
    if (m_.window != BtWindow::Source && m_.window != BtWindow::Both && !sw_.active)
        return;
    if (!dev(path)) {
        log_event("funeos: bluetooth pair dropped, no such device\n");
        post(BtEvent::PairFailed, path);
        return;
    }
    m_.pair_target = path;
    m_.pair_failed.clear();
    m_.pair_timed_out.clear();
    m_.connect_failed.clear();
    dirty_ = true;
    if (sw_.active) {
        sw_.pair = path;
        sw_.boot = false;
        return;
    }
    if (hosted_ && !agent_on_) {
        agent_call_ = call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                           {BtArg::path(kAgent), BtArg::str(agent_cap())});
        agent_on_ = true;
    }
    pair_send(path, false, now);
}

void BtCore::pair_send(const std::string& path, bool code, int64_t now)
{
    tap_ = Tap();
    tap_.path = path;
    tap_.code = code;
    agent_sync();
    tap_.id = call(kBluez, path, "org.bluez.Device1", "Pair");
    if (tap_.id) {
        pairs_[tap_.id] = path;
        pair_by_ = now + kBtPairMs;
        if (m_.window == BtWindow::Both)
            menu_devs_[path] = true;
    } else {
        tap_ = Tap();
        agent_sync();
    }
    dirty_ = true;
}

bool BtCore::pair_again(const Tap& tap, const std::string& error, int64_t now)
{
    if (hosted_ || tap.path.empty() || tap.code || tap.pin || held_ || !pairs_.empty() ||
        m_.pair_target != tap.path || m_.pair_timed_out == tap.path ||
        (m_.window != BtWindow::Source && m_.window != BtWindow::Both) ||
        (error != "org.bluez.Error.AuthenticationFailed" && error != "org.bluez.Error.AuthenticationRejected"))
        return false;
    const BtDevice* d = dev(tap.path);
    if (!d || d->paired || removing_.count(tap.path))
        return false;
    log_event("funeos: bluetooth pair %s failed, %s, tried once more with a code\n",
              bt_masked(d->address.empty() ? tap.path.c_str() : d->address.c_str()).c_str(), error.c_str());
    pair_send(tap.path, true, now);
    return true;
}

void BtCore::close_window()
{
    if (m_.window == BtWindow::Companion || m_.pending == BtWindow::Companion) {
        close_companion("");
        return;
    }
    if (both()) {
        menu_close();
        return;
    }
    if (!search_resume_.empty() && (m_.window == BtWindow::Source || (sw_.active && sw_.window == BtWindow::Source))) {
        run_start(Kind::Once, search_resume_, 0, 0);
        search_resume_.clear();
    }
    if (sw_.active && sw_.window != BtWindow::None) {
        sw_.window = m_.pending = BtWindow::None;
        sw_.pair.clear();
        m_.pair_target.clear();
        dirty_ = true;
    }
    if (m_.window == BtWindow::None)
        return;
    if (m_.window == BtWindow::Receiver) {
        drop_held();
        repair_end(false, "window closed");
    }
    if (m_.window == BtWindow::Source) {
        if (held_win_ == BtWindow::Source)
            refuse_held("search window closed");
        end_shown();
        m_.pin_needed.clear();
        m_.pair_timed_out.clear();
    }
    if (m_.window == BtWindow::Source && !m_.adapter.empty())
        call(kBluez, m_.adapter, "org.bluez.Adapter1", "StopDiscovery");
    else
        adapter_set("Discoverable", false);
    m_.window = BtWindow::None;
    m_.pair_target.clear();
    agent_sync();
    pairable_sync();
    dirty_ = true;
}

void BtCore::on_agent(uint32_t token, const std::string& method, const std::string& device, const std::string& uuid,
                      uint32_t passkey, int64_t now)
{
    if (method == "Release" || method == "Cancel") {
        port_.agent_reply(token, true, "");
        if (method == "Cancel" && repair_.token) {
            repair_end(false, "cancelled");
        } else if (method == "Cancel" && !early_.empty() && !early_key_ && !ask_auth_ &&
                   (!held_ || held_dev_ == early_)) {
            early_fail("cancelled", kNotPaired, true);
        } else if (method == "Cancel" && held_bond_) {
            ask_auth_ = 0;
            ask_uuid_.clear();
        } else if (method == "Cancel" && held_) {
            const BtDevice* d = dev(held_dev_);
            printf("funeos: bluetooth confirm from %s cancelled before the answer\n",
                   bt_masked(d && !d->address.empty() ? d->address.c_str() : held_dev_.c_str()).c_str());
            BtEvent e;
            e.type = BtEvent::ConfirmEnd;
            e.path = held_dev_;
            e.token = held_;
            e.value = "cancelled";
            e.ask = held_ask_;
            bool came = held_win_ == BtWindow::Both;
            port_.agent_reply(held_, false, "");
            held_reset();
            ev_.push_back(e);
            dirty_ = true;
            if (came) {
                m_.pair_failed = e.path;
                pair_say(e.path, kNotPaired);
            }
        }
        if (method == "Cancel" && cpair_.open)
            con_pair_close("bluetoothd cancel", 0);
        return;
    }
    if (!device.empty() && con_is(device)) {
        con_agent(token, method, device, passkey);
        return;
    }
    if (method == "AuthorizeService") {
        BtDevice* d = dev(device);
        if (d && asks(*d))
            ask_bond(*d);
        else if (d)
            ask_stored(*d, now);
        if (held_bond_ && device == held_dev_) {
            ask_auth_ = token;
            ask_uuid_ = uuid;
            return;
        }
        port_.agent_reply(token, authorize(device, uuid), "");
        return;
    }
    bool menu = m_.window == BtWindow::Both;
    bool ours = (menu && device == m_.pair_target) || (pairing(device) && (menu || tapped(device)));
    bool receiver = !ours && (takes_phones() || (!m_.bonding.empty() && device == m_.bonding)) &&
                    (method == "RequestConfirmation" || method == "RequestAuthorization");
    const BtDevice* asker = dev(device);
    bool again = !m_.bonding.empty() && device == m_.bonding && asker && asker->paired;
    bool moved = device == m_.bonding && !again && !(asker && asker->connected && asker->connected_at == bond_link_);
    if (receiver && (menu || (method == "RequestAuthorization" && (m_.window != BtWindow::Companion || again)))) {
        const char* at = asker && !asker->address.empty() ? asker->address.c_str() : device.c_str();
        bool repair = asker && asker->paired && asker->bonded && device != m_.bonding;
        bool own = repair && (repair_.dev == device ? repair_.own : !pend(device));
        const char* why = nullptr;
        if (held_ || repair_.token)
            why = "an ask waits for the answer";
        else if (menu && !pairs_.empty())
            why = "a pairing of ours runs";
        else if (removing_.count(device))
            why = "being removed";
        else if (ends_.count(device))
            why = "its last request still ends";
        else if (again)
            why = "already paired";
        else if (moved)
            why = "link changed";
        else if (repair && !repair_.dev.empty() && repair_.dev != device)
            why = "another re-pair waits for its key";
        else if (device != m_.bonding && !pend_set(device, true))
            why = "record not written";
        uint32_t call = 0;
        if (!why && repair) {
            call = set(kBluez, device, "org.bluez.Device1", "Trusted", BtArg::var(false));
            if (!call) {
                why = "trust not written";
                if (own)
                    pend_set(device, false);
            }
        }
        if (call) {
            repair_.dev = device;
            repair_.own = own;
            repair_.token = token;
            repair_.call = call;
            trust_.calls[call] = {device, false};
            m_.trust_writes++;
            return;
        }
        if (!why && device == m_.bonding)
            key_owed_ = true;
        port_.agent_reply(token, !why, "");
        if (why)
            printf("funeos: bluetooth pairing request from %s refused, %s\n", bt_masked(at).c_str(), why);
        else
            log_event("funeos: bluetooth pairing request from %s accepted, %s\n", bt_masked(at).c_str(),
                      device == m_.bonding ? "confirmed on the panel" : "asked after the bond");
        if (moved && !held_ && !repair_.token && !removing_.count(device)) {
            post(BtEvent::PairFailed, m_.bonding);
            end_bonding();
        }
        return;
    }
    if (m_.window == BtWindow::Companion && !receiver) {
        if (method == "RequestConfirmation") {
            early_request(token, device, passkey);
        } else {
            port_.agent_reply(token, false, "");
            printf("funeos: bluetooth agent %s from %s refused, only a code pairs here\n", method.c_str(),
                   bt_masked(asker && !asker->address.empty() ? asker->address.c_str() : device.c_str()).c_str());
        }
        return;
    }
    if (receiver) {
        if (held_) {
            port_.agent_reply(token, false, "");
            printf("funeos: bluetooth pairing request from %s refused, an ask waits for the answer\n",
                   bt_masked(asker && !asker->address.empty() ? asker->address.c_str() : device.c_str()).c_str());
            return;
        }
        const BtDevice* d = dev(device);
        if (again || moved) {
            port_.agent_reply(token, false, "");
            printf("funeos: bluetooth pairing request from %s refused, %s\n",
                   bt_masked(d && !d->address.empty() ? d->address.c_str() : device.c_str()).c_str(),
                   again ? "already paired" : "link changed");
            if (moved) {
                post(BtEvent::PairFailed, m_.bonding);
                end_bonding();
            }
            return;
        }
        held_ = token;
        held_dev_ = device;
        BtEvent e;
        e.type = BtEvent::Confirm;
        e.path = device;
        e.value = d ? (d->alias.empty() ? d->address : d->alias) : "";
        e.token = token;
        e.passkey = passkey;
        e.code = method == "RequestConfirmation";
        e.window = BtWindow::Receiver;
        ev_.push_back(e);
        log_event("funeos: bluetooth pairing confirm %06u from %s\n", passkey,
                  bt_masked(d && !d->address.empty() ? d->address.c_str() : device.c_str()).c_str());
        dirty_ = true;
        return;
    }
    if (menu && !ours && method == "RequestPinCode") {
        pin_request(token, device);
        return;
    }
    bool target = (m_.window == BtWindow::Source && device == m_.pair_target) || ours;
    const BtDevice* d = dev(device);
    const char* at = d && !d->address.empty() ? d->address.c_str() : device.c_str();
    if (target && method == "RequestPinCode" && !(d && bt_pin_guessed(*d)) && !m_.pin_needed.count(device)) {
        port_.agent_reply(token, true, "0000");
        log_event("funeos: bluetooth search pin request from %s, 0000 sent\n", bt_masked(at).c_str());
        if (tap_.path == device)
            tap_.pin = tap_.zero = true;
        return;
    }
    if (target && (method == "RequestPinCode" || method == "RequestConfirmation")) {
        bool pin = method == "RequestPinCode";
        if (tap_.path == device)
            tap_.pin = tap_.pin || pin;
        if (held_) {
            port_.agent_reply(token, false, "");
            printf("funeos: bluetooth search %s from %s refused, an ask waits for the answer\n",
                   pin ? "pin request" : "confirm", bt_masked(at).c_str());
            return;
        }
        held_ = token;
        held_dev_ = device;
        held_win_ = BtWindow::Source;
        held_ask_ = pin ? BtAsk::Pin : BtAsk::Code;
        held_by_ = -1;
        BtEvent e;
        e.type = BtEvent::Confirm;
        e.path = device;
        e.value = d ? (d->alias.empty() ? d->address : d->alias) : "";
        e.token = token;
        e.passkey = passkey;
        e.code = !pin;
        e.ask = held_ask_;
        e.window = BtWindow::Source;
        ev_.push_back(e);
        if (pin)
            log_event("funeos: bluetooth search pin request from %s\n", bt_masked(at).c_str());
        else
            log_event("funeos: bluetooth search confirm %06u from %s\n", passkey, bt_masked(at).c_str());
        dirty_ = true;
        return;
    }
    if (method == "RequestAuthorization") {
        port_.agent_reply(token, target, "");
        if (!target)
            printf("funeos: bluetooth agent %s from %s refused\n", method.c_str(), bt_masked(at).c_str());
        return;
    }
    if (method == "DisplayPasskey" && target) {
        port_.agent_reply(token, true, "");
        if (!shown_.empty())
            return;
        shown_ = device;
        BtEvent e;
        e.type = BtEvent::Confirm;
        e.path = device;
        e.value = d ? (d->alias.empty() ? d->address : d->alias) : "";
        e.passkey = passkey;
        e.ask = BtAsk::Show;
        e.window = BtWindow::Source;
        ev_.push_back(e);
        log_event("funeos: bluetooth search code shown for %s\n", bt_masked(at).c_str());
        dirty_ = true;
        return;
    }
    printf("funeos: bluetooth agent %s from %s refused\n", method.c_str(), bt_masked(at).c_str());
    port_.agent_reply(token, false, "");
}

void BtCore::on_key(const std::string& address, bool stored, int type, int64_t now)
{
    const BtDevice* r = repair_.dev.empty() ? nullptr : dev(repair_.dev);
    if (r && r->address == address && !repair_.token && stored)
        repair_ = Repair();
    if (!early_.empty() && con::path_addr(early_) == address) {
        BtDevice* d = dev(early_);
        if (stored) {
            early_key_ = true;
            if (d && d->paired && early_ == approved_)
                companion_bond(*d, now);
            return;
        }
        if (early_key_ || !d) {
            early_fail("key not stored", kNotPaired);
            return;
        }
        early_own_ = early_own_ && early_was_;
        early_fail("key not stored", nullptr);
        key_unkept(*d);
        return;
    }
    std::string ending = early_ending(address);
    if (!ending.empty() && stored && ends_[ending].page && takes_phones()) {
        ends_.erase(ending);
        ending.clear();
    }
    if (!ending.empty()) {
        BtDevice* e = dev(ending);
        if (stored)
            early_end(ending, true, "new key after the end");
        else if (e && e->connected)
            key_unkept(*e);
        return;
    }
    bool bondable = m_.window != BtWindow::None || !m_.bonding.empty() || cpair_.open || !menu_devs_.empty();
    if (cpair_.open)
        for (const BtConDevice& c : cons_)
            if (c.address == address && c.paired && c.path != cpair_.held_dev && !removing_.count(c.path)) {
                con_remove(c.path, "new key in console pair mode");
                return;
            }
    bool listed = false;
    for (BtDevice& d : m_.devices) {
        if (d.address != address || removing_.count(d.path))
            continue;
        listed = true;
        if (!bondable) {
            log_event("funeos: bluetooth key for listed %s outside the pairing states, %s\n", bt_masked(address).c_str(),
                      stored ? "stored" : "not stored");
            if (!stored)
                key_unkept(d);
            return;
        }
        bool bonding = d.path == m_.bonding;
        if (bonding && key_owed_) {
            key_owed_ = false;
            if (d.path == pin_typed_)
                pin_key_ = type;
            if (!stored && d.path == pin_typed_) {
                menu_devs_.erase(d.path);
                end_bonding();
                key_unkept(d);
                return;
            }
            if (stored && d.paired && d.path == pin_typed_) {
                d.window_paired = true;
                d.source_paired = false;
                d.paired_at = now;
                if (d.resolved)
                    check_device(d, now);
            }
            return;
        }
        if (!d.paired && bonding) {
            log_event("funeos: bluetooth new key for unpaired %s while bonding\n", bt_masked(address).c_str());
            end_bonding();
            if (!stored)
                key_unkept(d);
            else if (!pend_set(d.path, true))
                remove_device(d.path, "pairing record not written");
            return;
        }
        if (!d.paired)
            continue;
        if (tapped(d.path))
            return;
        if (m_.window == BtWindow::Both && !pairs_.empty()) {
            if (stored)
                key_forget(d, "new key while a pairing of ours runs");
            else
                key_unkept(d);
            return;
        }
        if (m_.window == BtWindow::Source) {
            bool target = d.path == m_.pair_target || pairing(d.path);
            if (!target && stored)
                key_forget(d, "new key in the search window");
            else if (!target)
                key_unkept(d);
            return;
        }
        if (m_.window == BtWindow::Companion) {
            if (stored)
                key_forget(d, "window not approved");
            else
                key_unkept(d);
            return;
        }
        if (m_.window == BtWindow::None && !bonding) {
            if (stored)
                key_forget(d, cpair_.open ? "new key in console pair mode" : "new key while bonding");
            else
                key_unkept(d);
            return;
        }
        if (d.window_paired && !bonding)
            continue;
        log_event("funeos: bluetooth new key for paired %s %s\n", bt_masked(address).c_str(),
                  bonding ? "while bonding" : "in the pairing window");
        if (!stored) {
            key_unkept(d);
            return;
        }
        if (d.trusted) {
            if (uint32_t id = set(kBluez, d.path, "org.bluez.Device1", "Trusted", BtArg::var(false))) {
                trust_.calls[id] = {d.path, false};
                m_.trust_writes++;
            }
        }
        if (bonding) {
            end_bonding();
        } else {
            d.window_paired = true;
            d.source_paired = false;
            d.paired_at = now;
        }
        ask_bond(d, true);
        return;
    }
    if (listed || !stored || !listed_ || m_.adapter.empty())
        return;
    std::string obj = address;
    std::replace(obj.begin(), obj.end(), ':', '_');
    if (in_flow(m_.adapter + "/dev_" + obj))
        return;
    keyed_.insert(address);
    if (pend_addr(address, true))
        log_event("funeos: bluetooth key for unlisted %s recorded\n", bt_masked(address).c_str());
}

void BtCore::on_auth_failed(const std::string& address)
{
    if (early_waits(address)) {
        early_fail("failed before its key", kNotPaired);
        return;
    }
    const BtDevice* d = dev(m_.bonding);
    if (key_owed_ && d && d->address == address) {
        key_owed_ = false;
        log_event("funeos: bluetooth pairing of %s failed before its key\n", bt_masked(address).c_str());
        if (d->path == pin_typed_)
            bond_fail(true);
        return;
    }
    if (m_.window != BtWindow::Both)
        return;
    for (const BtDevice& o : m_.devices)
        if (o.address == address && !o.paired && o.path != m_.bonding && o.path != m_.pair_target &&
            o.path != m_.pair_failed && o.path != held_dev_ && !pairing(o.path) && !removing_.count(o.path)) {
            printf("funeos: bluetooth pairing started by %s failed\n", bt_masked(address).c_str());
            m_.pair_failed = o.path;
            pair_say(o.path, kNotPaired);
            return;
        }
}

void BtCore::on_link_down(const std::string& address)
{
    const BtDevice* r = repair_.dev.empty() ? nullptr : dev(repair_.dev);
    if (r && r->address == address)
        repair_end(true, "link dropped");
    std::string ending = early_ending(address);
    if (!ending.empty()) {
        early_down(ending);
        return;
    }
    if (early_waits(address)) {
        early_fail("link dropped", kNotPaired, false, true);
        return;
    }
    const BtDevice* d = dev(m_.bonding);
    if (bond_link_ < 0 || !d || d->address != address)
        return;
    bond_link_ = -1;
    log_event("funeos: bluetooth link of bonding %s down\n", bt_masked(address).c_str());
    if (d->paired && !(key_owed_ && d->path == pin_typed_))
        return;
    bond_fail(key_owed_);
}

void BtCore::key_unkept(BtDevice& d)
{
    printf("funeos: bluetooth key for %s not stored, link refused\n", bt_masked(d.address).c_str());
    unkept_.insert(d.path);
    disconnect(d.path);
    BtEvent e;
    e.type = BtEvent::PairFailed;
    e.path = d.path;
    e.value = "pairing blocked";
    e.window = m_.window == BtWindow::None ? BtWindow::Receiver : m_.window;
    ev_.push_back(e);
    dirty_ = true;
}

void BtCore::key_forget(BtDevice& d, const char* why)
{
    std::string path = d.path;
    pend_set(path, true);
    remove_device(path, why);
    clear_device(path);
}

void BtCore::window_refused(BtWindow w)
{
    BtEvent e;
    e.type = BtEvent::PairFailed;
    e.value = "pairing unavailable";
    e.window = w;
    ev_.push_back(e);
    dirty_ = true;
}

bool BtCore::key_idle() const
{
    return m_.window == BtWindow::None && m_.bonding.empty() && !cpair_.open && repair_.dev.empty() && ends_.empty();
}

void BtCore::key_lost(int64_t now)
{
    if (!keys_)
        return;
    if (!repair_.token)
        repair_.own = false;
    early_flush("key watch lost");
    printf("funeos: bluetooth key watch lost, pairing ended\n");
    if (m_.window != BtWindow::None)
        window_refused(m_.window);
    close_window();
    if (cpair_.open)
        con_pair_close("key watch lost", now);
    end_bonding();
    key_sync();
}

void BtCore::apply_device(BtDevice& d, const BtProps& p, int64_t now, bool fresh)
{
    bool was_conn = d.connected, was_paired = d.paired, was_res = d.resolved, was_bonded = d.bonded;
    bool ask_check = false;
    str(p, "Address", d.address);
    str(p, "Alias", d.alias);
    str(p, "Modalias", d.modalias);
    num(p, "Class", d.cls);
    flag(p, "Paired", d.paired);
    flag(p, "Bonded", d.bonded);
    flag(p, "Trusted", d.trusted);
    flag(p, "Connected", d.connected);
    flag(p, "ServicesResolved", d.resolved);
    bool new_uuids = p.count("UUIDs") != 0;
    std::vector<std::string> was_uuids;
    if (new_uuids)
        was_uuids = d.uuids;
    strs(p, "UUIDs", d.uuids);
    bool guessed = d.guess && new_uuids && !d.uuids.empty();
    if (new_uuids)
        d.guess = false;
    if (!d.paired) {
        d.list_by = -1;
        d.list_asked = false;
    }
    if (fresh && pend_bad_)
        ask_join(d);
    bool keyed = fresh && keyed_.erase(d.address) != 0;
    if (d.bonded && (keyed || (!was_bonded && !fresh)) && !in_flow(d.path) && !pend_set(d.path, true)) {
        remove_device(d.path, "pairing record not written");
        BtEvent e;
        e.type = BtEvent::PairFailed;
        e.path = d.path;
        e.value = "pairing not saved";
        ev_.push_back(e);
    }
    if (d.connected && !was_conn) {
        d.connected_at = now;
        auto mem = src_mem_.find(d.address.empty() ? d.path : d.address);
        if (mem != src_mem_.end())
            mem->second.sent = 0;
        if (m_.connect_failed == d.path)
            m_.connect_failed.clear();
        d.checked = false;
        d.by_run = run_.active && run_.target == d.path && user_connect_ != d.path;
        d.by_call = run_.active && run_.call && run_.target == d.path;
        if (user_connect_ == d.path)
            user_connect_.clear();
        if (run_.active && run_.call && d.path == run_.target)
            run_.acl = true;
        if (saved(d) && !app_phone(d) && !others_up())
            known_top(d);
        if (!gated() && none_role() && !menu_hold() && !app_phone(d) && saved(d)) {
            arrive(d, plays_to(d), now);
        } else if (!hosted_ && (gated() || (none_role() && !menu_hold())) && !candidate(d)) {
            src_unbook(d.path);
            if (uint32_t id = call(kBluez, d.path, "org.bluez.Device1", "Disconnect"))
                disconnects_[id] = d.path;
        }
        ask_stored(d, now);
    }
    if (!d.connected) {
        if (was_conn) {
            rx_lost(d, now);
            unkept_.erase(d.path);
            if (d.path == repair_.dev)
                repair_end(true, "link dropped");
        }
        d.connected_at = -1;
        d.by_run = d.by_call = d.own_connect = false;
        d.avrcp = false;
        d.checked = false;
        if (watch_.dev == d.path)
            watch_ = Watch();
        if (was_conn)
            sink_again();
        if (was_conn)
            list_again(d, now);
        if (was_conn && d.path == early_ && (!d.paired || !early_key_))
            early_fail("link dropped", kNotPaired, false, true);
        if (was_conn)
            early_down(d.path);
        if (was_conn && wait_dev_ == d.path)
            wait_dev_.clear();
        if (was_conn && no_dev_ == d.path)
            no_dev_.clear();
        if (was_conn && d.path == m_.bonding && !d.paired)
            bond_fail(key_owed_);
        if (!d.paired && !d.bonded && pend(d.path) && d.path != early_ && !removing_.count(d.path) &&
            !(held_bond_ && held_dev_ == d.path))
            pend_set(d.path, false);
    }
    if (!fresh && d.paired != was_paired)
        key_once_.erase(d.path);
    if (d.paired && !was_paired) {
        if (!fresh)
            log_event("funeos: bluetooth paired %s at %lld ms, link %s, %zu services listed\n",
                      bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(), (long long)now,
                      d.connected ? "up" : "down", d.uuids.size());
        m_.pin_needed.erase(d.path);
        source_ended(d.path, now);
    }
    if (!d.paired && was_paired && hosted_)
        own_pairs_.erase(std::remove(own_pairs_.begin(), own_pairs_.end(), d.path), own_pairs_.end());
    if (d.paired && !was_paired && hosted_) {
        d.paired_at = now;
        d.window_paired = own(d.path);
        d.source_paired = false;
    } else if (d.paired && !was_paired) {
        d.paired_at = now;
        bool source = (m_.window == BtWindow::Source && d.path == m_.pair_target) || pairing(d.path) || tapped(d.path);
        bool menu = m_.window == BtWindow::Both && !source;
        bool receiver = menu || (m_.window == BtWindow::Receiver && (keyed || !(fresh && kept(d.path))));
        if (menu && !pairs_.empty() && d.path != m_.bonding) {
            menu_drop(d, "paired while a pairing of ours runs");
        } else if (keyed && !receiver && pend(d.path)) {
            remove_device(d.path, "paired with no ask");
        } else if (fresh && (pend(d.path) || remove_owed_.count(d.address)) && !keyed) {
            pend_sweep();
        } else if (pin_refused(d)) {
            return;
        } else if (m_.window == BtWindow::Companion && d.path != m_.bonding) {
            bool early = d.path == early_;
            early_key_ = early_key_ || early;
            if ((early || !bonded_at_open_.count(d.path)) && companion_bond(d, now))
                return;
        } else if (receiver || source || d.path == m_.bonding) {
            d.window_paired = true;
            d.source_paired = source;
            if (source) {
                pend_set(d.path, false);
                remove_owed_.erase(con::path_addr(d.path));
            }
            if (d.path == m_.bonding)
                bonding_end_ = std::max(bonding_end_, now + kBtResolveMs);
            if (!d.trusted && d.path == m_.bonding) {
                if (uint32_t id = set(kBluez, d.path, "org.bluez.Device1", "Trusted", BtArg::var(true))) {
                    trust_.calls[id] = {d.path, true};
                    m_.trust_writes++;
                }
            }
            ask_check = (asks(d) || (source && menu_devs_.count(d.path))) && was_res && d.resolved;
        } else if (!fresh && (!kept(d.path) || pend(d.path)) && d.path != m_.pair_target &&
                   (m_.role != BtRole::Headphones || d.path != allowed_headset_)) {
            remove_device(d.path, "paired outside a window");
        }
    }
    guess_sink(d);
    if (guessed && !hosted_ && d.paired && d.resolved && !bt_source(d) && !bt_sink(d) && !removing_.count(d.path)) {
        post(BtEvent::PairFailed, d.path);
        menu_drop(d, "listed no audio");
        return;
    }
    if (!sink_check_.empty() && d.path == sink_check_ && d.resolved) {
        sink_check_.clear();
        if (bt_sink_only(d)) {
            if (d.path == held_bind_) {
                drop_hold();
            } else if (d.path == m_.companion_phone) {
                m_.companion_phone = sink_prev_;
                const BtDevice* pd = dev(sink_prev_);
                const char* to = pd && !pd->address.empty() ? pd->address.c_str() : sink_prev_.c_str();
                printf("funeos: bluetooth companion phone restored to %s\n",
                       sink_prev_.empty() ? "none" : bt_masked(to).c_str());
            }
            sink_prev_.clear();
            headset_bond(d);
            return;
        }
        if (d.path == held_bind_)
            end_hold();
        sink_prev_.clear();
    }
    if (new_uuids && was_conn && d.connected &&
        (has(was_uuids, peer_uuid(m_.role)) != has(d.uuids, peer_uuid(m_.role)) ||
         has(was_uuids, role_uuid(m_.role)) != has(d.uuids, role_uuid(m_.role))))
        d.checked = false;
    if ((d.resolved && !was_res) || ask_check)
        check_device(d, now);
    else if (d.connected && !was_conn && !d.window_paired && m_.role == BtRole::Headphones && !sink_gated() &&
             !removing_.count(d.path) && has(d.uuids, kBtSinkUuid))
        check_device(d, now);
}

void BtCore::check_device(BtDevice& d, int64_t now)
{
    if (!d.paired || gated())
        return;
    if (removing_.count(d.path)) {
        d.checked = true;
        return;
    }
    const char* want = peer_uuid(m_.role);
    if (d.window_paired && (pin_refused(d) || no_list(d)))
        return;
    if (d.window_paired) {
        UserAct act(user_, hosted_ && own(d.path));
        bool menu = m_.window == BtWindow::Both || menu_devs_.count(d.path);
        bool sink = has(d.uuids, kBtSinkUuid), both_ways = menu && !hosted_ && bt_both(d);
        auto next = way_next_.find(d.path);
        if (both_ways && next != way_next_.end())
            way_set(d.path, next->second);
        bool to = both_ways ? d.source_paired && (!way_known(d) || plays_to(d)) : bt_kind(d) == BtWay::To;
        bool source = has(d.uuids, kBtSourceUuid) && !to;
        bool fits = menu ? source || sink : has(d.uuids, want);
        if (!d.resolved && !d.uuids.empty() && !(ask_unresolved(d) && now - d.paired_at >= kBtResolveMs) &&
            !(menu_late(d) && now - d.paired_at >= 2 * kBtResolveMs))
            return;
        bool bonding = d.path == m_.bonding;
        bool head = menu ? sink && !source
                         : !fits && m_.role == BtRole::Receiver && sink &&
                               (bonding || m_.window == BtWindow::Receiver || d.source_paired);
        if (asks(d) && (fits || head)) {
            ask_bond(d);
            return;
        }
        if (held_bond_ && held_dev_ == d.path) {
            bool asked = asks(d);
            refuse_held(asked ? "no audio source listed" : "left the pairing window");
            if (asked)
                post(BtEvent::PairFailed, d.path);
            return;
        }
        bool asks_way = both_ways && d.source_paired && !way_known(d), waits = both_ways && !d.source_paired;
        way_next_.erase(d.path);
        if (fits || head)
            known_top(d);
        d.window_paired = false;
        if (menu) {
            if (fits)
                menu_tail_ = now + kBtGoneMs;
            else if (d.source_paired)
                m_.pair_failed = d.path;
            menu_devs_.erase(d.path);
            left_.erase(d.path);
            if (m_.pair_target == d.path)
                m_.pair_target.clear();
            d.source_paired = false;
        }
        if (bonding)
            end_bonding();
        if (asks_way || waits) {
            if (waits) {
                way_set(d.path, false);
                wait_dev_ = d.path;
            }
            if (both())
                menu_close();
            BtEvent e;
            e.type = asks_way ? BtEvent::AskWay : BtEvent::Paired;
            e.path = d.path;
            e.value = d.alias.empty() ? d.address : d.alias;
            e.window = BtWindow::Both;
            e.waits = waits;
            ev_.push_back(e);
            dirty_ = true;
            return;
        }
        if (head) {
            headset_bond(d, menu);
            return;
        }
        for (const BtPcm& c : m_.pcms)
            if (c.device == d.path && stray(c)) {
                refuse_stray(c);
                break;
            }
        if (!fits) {
            post(BtEvent::PairFailed, d.path);
            if (d.path != m_.last_phone)
                forget(d.path, "window no source");
            return;
        }
        if (menu) {
            search_resume_.clear();
            if (both())
                menu_close();
            post(BtEvent::Paired, d.path);
            ev_.back().window = BtWindow::Both;
            ev_.back().waits = disconnecting(d.path);
            return;
        }
        BtWindow w = bonding ? BtWindow::Receiver : d.source_paired ? BtWindow::Source : m_.window;
        d.source_paired = false;
        if (w == BtWindow::Source) {
            m_.last_headset = d.path;
            m_.last_headset_adapter = m_.address;
            allowed_headset_ = d.path;
            search_resume_.clear();
            dirty_ = true;
        }
        if (!bonding || m_.window == BtWindow::Receiver)
            close_window();
        if (w == BtWindow::Receiver)
            pick_bond(d, now);
        post(BtEvent::Paired, d.path);
        if (w == BtWindow::Source && !none_role() && !disconnecting(d.path))
            connect(d.path, now);
        return;
    }
    if (hosted_ || !d.connected || d.checked || d.path == wait_dev_)
        return;
    d.checked = true;
    bool fits = has(d.uuids, want) && !none_role() && !wrong_role(d);
    if (m_.role == BtRole::Headphones && fits &&
        (candidate(d) || (!allowed_headset_.empty() && d.path != allowed_headset_ && saved_up())))
        fits = false;
    if (!fits) {
        if (app_phone(d))
            return;
        if (saved(d)) {
            arrive(d, plays_to(d), now);
            return;
        }
        if (candidate(d))
            return;
        if (m_.window == BtWindow::Both && (none_role() || !has(d.uuids, want))) {
            left_.insert(d.path);
            return;
        }
        disconnect(d.path);
        return;
    }
    if (m_.role == BtRole::Headphones) {
        m_.last_headset = d.path;
        m_.last_headset_adapter = m_.address;
        allow_headset(d.path);
        if (run_.active && run_.target != d.path)
            run_clear();
        if (search_resume_ != d.path)
            search_resume_.clear();
        audio_soon(d, now);
    }
    dirty_ = true;
}

void BtCore::headset_bond(BtDevice& d, bool menu)
{
    act_dev_ = d.path;
    act_at_ = ticked_;
    d.source_paired = false;
    m_.last_headset = d.path;
    m_.last_headset_adapter = m_.address;
    allowed_headset_ = d.path;
    headsets_ = true;
    dirty_ = true;
    if (menu)
        search_resume_.clear();
    if (m_.window == BtWindow::Receiver || (menu && both()))
        close_window();
    BtEvent e;
    e.type = BtEvent::Paired;
    e.path = d.path;
    e.headset = true;
    e.window = menu ? BtWindow::Both : BtWindow::None;
    e.waits = disconnecting(d.path);
    ev_.push_back(e);
    log_event("funeos: bluetooth headphones %s bonded in the pairing window\n",
              bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str());
}

void BtCore::pick_bond(const BtDevice& d, int64_t now)
{
    rx_abandon(d.path, now);
    if (!audio_up("") || audio_up(d.path))
        select_phone(d);
    else if (!bt_sink_only(d))
        phone_select(d.path, now);
}

void BtCore::select_phone(const BtDevice& d)
{
    bool change = d.path != m_.last_phone;
    set_last_phone(d);
    dirty_ = true;
    if (!change)
        return;
    const char* addr = d.address.empty() ? d.path.c_str() : d.address.c_str();
    log_event("funeos: bluetooth phone %s selected\n", bt_masked(addr).c_str());
    trust_.fails.clear();
    trust_.given.clear();
    trust_.due.clear();
    if (run_.active && run_.kind == Kind::Phone && run_.target != d.path)
        run_clear();
}

void BtCore::set_last_phone(const BtDevice& d)
{
    m_.last_phone = d.path;
    std::string name;
    for (char ch : d.alias.empty() ? d.address : d.alias)
        if ((unsigned char)ch >= 0x20 && ch != 0x7f)
            name += ch;
    if (!name.empty())
        m_.last_phone_name = name;
}

void BtCore::transport_state(const std::string& path, const BtProps& p, int64_t now)
{
    std::string s;
    if (!str(p, "State", s) || states_[path] == s)
        return;
    states_[path] = s;
    log_event("funeos: bluetooth transport %s %s at %lld ms\n", path.substr(path.rfind('/') + 1).c_str(), s.c_str(),
            (long long)now);
    auto t = transports_.find(path);
    if (BtDevice* d = s == "idle" && t != transports_.end() ? dev(t->second) : nullptr)
        if (d->rx.started || m_.role == BtRole::Headphones)
            d->rx.idle_at = now;
    if (watch_.transport != path)
        return;
    if (s == "idle")
        watch_stop(watch_.dev, now);
    else
        watch_start(watch_.dev, now);
}

void BtCore::apply_player(BtPlayer& pl, const BtProps& p, int64_t now)
{
    std::string was = pl.status;
    for (auto& kv : p)
        if (kv.first.compare(0, 6, "Track.") == 0) {
            pl.img.clear();
            pl.title.clear();
            pl.artist.clear();
            pl.album.clear();
            pl.track = pl.tracks = pl.duration = 0;
            str(p, "Track.ImgHandle", pl.img);
            break;
        }
    num(p, "ObexPort", pl.obex_port);
    str(p, "Name", pl.name);
    str(p, "Track.Title", pl.title);
    str(p, "Track.Artist", pl.artist);
    str(p, "Track.Album", pl.album);
    num(p, "Track.TrackNumber", pl.track);
    num(p, "Track.NumberOfTracks", pl.tracks);
    num(p, "Track.Duration", pl.duration);
    if (str(p, "Status", pl.status) && pl.status != was)
        log_event("funeos: bluetooth player %s at %lld ms\n", pl.status.c_str(), (long long)now);
    str(p, "Shuffle", pl.shuffle);
    str(p, "Repeat", pl.repeat);
    if (num(p, "Position", pl.position))
        pl.position_at = now;
    if (pl.status == "playing" && poll_at_ < 0)
        poll_at_ = now + kBtPositionMs;
    watch_status(pl, was, now);
}

void BtCore::apply_pcm(BtPcm& c, const BtProps& p, int64_t now)
{
    (void)now;
    str(p, "Device", c.device);
    str(p, "Transport", c.transport);
    str(p, "Codec", c.codec);
    flag(p, "Running", c.running);
    num(p, "Delay", c.delay);
    c.stray = stray(c);
    if (!c.running)
        c.released = false;
    uint32_t f = c.format, ch = c.channels;
    bool before = c.supported;
    num(p, "Format", c.format);
    num(p, "Rate", c.rate);
    num(p, "Channels", c.channels);
    c.supported =
        (c.format == 0x8210 || c.format == 0x8418 || c.format == 0x8420) && (c.channels == 1 || c.channels == 2);
    if (!c.supported && c.format != 0 && (before || c.format != f || c.channels != ch)) {
        const BtDevice* d = dev(c.device);
        printf("funeos: bluetooth %s pcm format 0x%04x, %u channels unsupported, %s\n", c.transport.c_str(), c.format,
               c.channels,
               bt_masked(d && !d->address.empty() ? d->address.c_str() : c.device.empty() ? "?" : c.device.c_str())
                   .c_str());
        post(BtEvent::Unsupported, c.path);
    }
}

int64_t BtCore::window_end(const BtPcm& c) const
{
    int64_t end = c.appeared_at + kBtConnectWindowMs + kBtAvctpWaitMs;
    for (auto& d : m_.devices)
        if (d.path == c.device && d.avrcp && (d.avrcp_at <= end || c.transport == "A2DP-source"))
            end = std::max(d.avrcp_at, c.appeared_at) + kBtConnectWindowMs;
    return end;
}

bool BtCore::answers(const BtPcm& c, int64_t at) const
{
    for (auto& d : m_.devices)
        if (d.path == c.device)
            return d.avrcp && at >= d.avrcp_at;
    return false;
}

int BtCore::to_n(int v, int cap)
{
    v = std::clamp(v, 0, 127);
    cap = std::clamp(cap, 1, 255);
    if constexpr (board::kVolumeCurve) {
        int top = std::max(1, volume_percent(cap));
        return v ? std::min(cap, percent_volume(std::clamp((v * top + 63) / 127, 1, top))) : 0;
    }
    return (v * cap + 63) / 127;
}

int BtCore::to_v(int n, int cap)
{
    n = std::clamp(n, 0, 255);
    cap = std::clamp(cap, 1, 255);
    if constexpr (board::kVolumeCurve) {
        int top = std::max(1, volume_percent(cap));
        int s = volume_percent(n);
        return s ? std::clamp((s * 127 + top / 2) / top, 1, 127) : 0;
    }
    return std::min(127, (n * 127 + cap / 2) / cap);
}

int BtCore::to_num(int v)
{
    v = std::clamp(v, 0, 127);
    return v ? std::max(1, (v * 100 + 63) / 127) : 0;
}

int BtCore::num_to_v(int num) { return (std::clamp(num, 0, 100) * 127 + 50) / 100; }

int BtCore::bluealsa_v(int pct)
{
    int level = (int)(std::min(std::max(10 * std::log2(1.0 * pct / 100), -96.0), 96.0) * 100);
    return std::clamp((int)(std::pow(2, level / 100.0 / 10) * 127), 0, 127);
}

int BtCore::initial_pct(int v)
{
    int pct = 100;
    while (pct > 0 && bluealsa_v(pct) > v)
        pct--;
    return pct;
}

int BtCore::initial_arg(const std::string& s)
{
    size_t at = s.find("--initial-volume=");
    return at == std::string::npos ? -1 : std::atoi(s.c_str() + at + 17);
}

bool BtCore::initial_echo(const BtPcm& c, const std::vector<uint8_t>& v, int64_t now)
{
    bool source = c.transport == "A2DP-source";
    if (v.empty() || (!source && (daemon_pct_ < 0 || c.transport != "A2DP-sink")))
        return false;
    int want = source ? 0 : bluealsa_v(daemon_pct_);
    for (uint8_t b : v) {
        if (source)
            want = std::max(want, (b & 0x80) ? 0 : (int)(b & 0x7f));
        else if (b != want)
            return false;
    }
    if (source && daemon_pct_ < 0 && pcm_v(c, pcm_level(c)) - want > kBtSettleV)
        return false;
    Write& w = writes_[c.path];
    w.last = v;
    w.written = want;
    w.settle = true;
    w.picked = w.met = false;
    w.held = w.stored = -1;
    w.holds = 0;
    if (want == pcm_v(c, pcm_level(c)) || (c.transport == "A2DP-sink" && sink_gated())) {
        w.at = now;
        return true;
    }
    w.pending = pcm_level(c);
    w.retry = false;
    write_volume(now);
    return true;
}

int BtCore::pcm_level(const BtPcm& c) const
{
    if (c.transport == "A2DP-source") {
        auto own = levels_own_.find(c.device);
        return own != levels_own_.end() ? own->second : new_level_;
    }
    return board::kVolumeCurve ? m_.number : m_.volume;
}

int BtCore::pcm_v(const BtPcm& c, int n) const
{
    if (c.transport == "A2DP-source")
        return to_v(n);
    return board::kVolumeCurve ? num_to_v(n) : to_v(n, m_.volume_cap);
}

void BtCore::set_absolute(BtDevice& d, bool on, int64_t now)
{
    bool fresh = on && !d.absolute;
    d.absolute = on;
    if (!fresh)
        return;
    for (auto& c : m_.pcms)
        if (c.device == d.path && !stray(c)) {
            Write& w = writes_[c.path];
            level_unsure(c, w);
            w.arm = false;
            w.pending = pcm_level(c);
            w.retry = false;
        }
    write_volume(now);
}

std::vector<uint8_t> BtCore::volume_bytes(const BtPcm& c, int n) const
{
    return std::vector<uint8_t>(c.channels, (uint8_t)pcm_v(c, std::clamp(n, 0, 255)));
}

void BtCore::peer_volume(BtPcm& c, const std::vector<uint8_t>& v, int64_t now)
{
    if (v.empty() || stray(c) || unanswered(c.device) || unkept_.count(c.device) ||
        (sink_gated() && c.transport == "A2DP-sink"))
        return;
    if (removing_.count(c.device))
        return;
    Write& w = writes_[c.path];
    auto level = [](const std::vector<uint8_t>& bytes) {
        int peak = 0;
        for (uint8_t b : bytes)
            peak = std::max(peak, (b & 0x80) ? 0 : (int)(b & 0x7f));
        return peak;
    };
    int peak = level(v);
    bool inside = now - w.at < kBtVolumeSettleMs;
    bool near = w.settle && inside && std::abs(peak - level(w.last)) <= kBtSettleV;
    bool echo = w.armed && inside && w.written >= 0 && std::abs(peak - w.written) <= kBtSettleV;
    if (echo && !c.volume_ready && c.transport == "A2DP-source") {
        log_event("funeos: bluetooth volume report matches the write%s\n", report_ready_ ? ", ready" : "");
        if (report_ready_) {
            c.volume_ready = true;
            dirty_ = true;
        }
    }
    if (echo || !inside)
        w.armed = false;
    if (v == w.last)
        return;
    bool source = c.transport == "A2DP-source";
    if (!source) {
        auto owed = w.owed.end();
        for (auto o = w.owed.begin(); o != w.owed.end(); ++o)
            if (now - o->first < kBtEchoMs && std::abs(peak - o->second) <= kBtSettleV &&
                (owed == w.owed.end() || std::abs(peak - o->second) < std::abs(peak - owed->second)))
                owed = o;
        if (owed != w.owed.end()) {
            bool latest = owed->first == w.at;
            w.owed.erase(owed);
            if (!near) {
                if (latest)
                    w.settle = false;
                return;
            }
        } else if (!near) {
            w.owed.clear();
        }
    }
    int n = source ? to_n(peak) : board::kVolumeCurve ? to_num(peak) : to_n(peak, m_.volume_cap);
    bool settled = near;
    w.settle = false;
    int own = pcm_v(c, pcm_level(c));
    if (source && peak == own) {
        w.last = v;
        return;
    }
    if (source && peak < own && !near && !c.volume_ready && !(w.below && peak == own - 1) &&
        (!w.kept || (peak == w.lower && w.pending >= 0)) && (!answers(c, now) || now < window_end(c))) {
        w.kept = true;
        w.lower = peak;
        log_event("funeos: bluetooth headphones start at their own level %d of 127, not taken, %d written again\n", peak,
                  own);
        w.pending = pcm_level(c);
        w.retry = false;
        write_volume(now);
        return;
    }
    if (source && peak < own && (now - w.probe_at < kBtVolumeSettleMs || (w.below && peak == own - 1))) {
        if (!(w.below && peak == own - 1))
            w.lower = peak;
        if (!w.again) {
            w.again = true;
            w.pending = pcm_level(c);
            w.retry = false;
            write_volume(now);
        }
        return;
    }
    if (source && !settled && n > pcm_level(c) &&
        (!answers(c, now) || now < window_end(c) || (now - w.at < kBtEchoMs && peak - own > kBtPickupV))) {
        if (peak - own > 2 * kBtPickupV)
            level_unsure(c, w);
        if (w.louder < kBtLouderWrites) {
            if (!w.louder++)
                printf("funeos: bluetooth headphones report level %d of 127, not taken, %d written again\n", peak, own);
            w.pending = pcm_level(c);
            w.retry = false;
            write_volume(now);
        }
        return;
    }
    w.last = v;
    bool fresh = !source && w.stored < 0;
    if (fresh)
        w.stored = peak;
    int ours = pcm_v(c, pcm_level(c));
    if (settled) {
        w.met = w.met || (std::abs(peak - ours) <= kBtTakenV && answers(c, w.at));
        return;
    }
    bool hold = false;
    if (!source && !w.picked) {
        if (peak == ours)
            return;
        bool up = peak > ours, far = std::abs(peak - ours) > kBtPickupV, early = now < window_end(c);
        bool step = far && w.met && w.held > ours && w.held - ours <= kBtPickupV && peak > w.held &&
                    peak - w.held <= kBtPickupV;
        hold = w.back > 0 || (far && !step) || (up && !w.met && (early || fresh || peak == w.stored));
        bool same = w.held >= 0 && std::abs(peak - w.held) <= (up ? 0 : kBtTakenV);
        if (same && now - w.at < kBtVolumeSettleMs && (up || w.pending >= 0 || w.id != 0)) {
            if (!up)
                w.last = volume_bytes(c, pcm_level(c));
            return;
        }
        if (w.back > 0 && answers(c, now))
            w.back = answers(c, now - kBtVolumeSettleMs) ? 0 : w.back - 1;
        w.holds = hold && same ? w.holds + 1 : 0;
        hold = hold && (up || w.holds < kBtHeldWrites);
        w.held = hold ? peak : -1;
        w.met = w.met || !early;
        w.picked = !hold && w.met;
        if (hold && w.holds >= kBtHeldWrites)
            return;
    }
    if (hold) {
        w.pending = pcm_level(c);
        w.retry = false;
        write_volume(now);
        return;
    }
    if (n == pcm_level(c))
        return;
    (source || !board::kVolumeCurve ? m_.volume : m_.number) = n;
    if (source)
        levels_own_[c.device] = n;
    if (!source && board::kVolumeCurve)
        m_.volume = scale_n(n, m_.volume_cap);
    dirty_ = true;
    post(BtEvent::Volume, c.path, n);
    ev_.back().sink = !source;
    if (source && !c.volume_ready) {
        level_unsure(c, w);
        w.pending = pcm_level(c);
        w.retry = false;
        write_volume(now);
    }
}

void BtCore::level_again(const std::string& device, int64_t now, bool fresh)
{
    for (auto& c : m_.pcms)
        if (c.device == device && c.transport == "A2DP-source" && !stray(c) && (fresh || !c.volume_ready)) {
            Write& w = writes_[c.path];
            level_unsure(c, w);
            w.louder = 0;
            if (fresh)
                w.kept = false;
            w.pending = pcm_level(c);
            w.retry = false;
        }
    write_volume(now);
}

void BtCore::level_unpicked(const std::string& device)
{
    for (const auto& c : m_.pcms) {
        auto w = writes_.find(c.path);
        if (c.device != device || c.transport != "A2DP-sink" || w == writes_.end())
            continue;
        w->second.picked = w->second.met = false;
        w->second.stored = w->second.held = -1;
        w->second.holds = 0;
        w->second.back = kBtReturnHolds;
    }
}

void BtCore::level_unsure(BtPcm& c, Write& w)
{
    c.volume_ready = w.probed = false;
    w.ready_at = -1;
    dirty_ = true;
}

void BtCore::level_heard(const std::string& device, const BtProps& p)
{
    uint32_t v = 0;
    if (num(p, "Volume", v))
        levels_[device] = (int)std::min(v, 127u);
    else
        levels_.erase(device);
    for (auto& c : m_.pcms)
        if (c.device == device && c.transport == "A2DP-source" && levels_.count(device) &&
            levels_[device] == pcm_v(c, pcm_level(c)))
            writes_[c.path].below = false;
}

bool BtCore::level_stands(const BtPcm& c) const
{
    auto w = writes_.find(c.path);
    auto l = levels_.find(c.device);
    return w != writes_.end() && l != levels_.end() && w->second.sent >= 0 && answers(c, w->second.at) &&
           std::abs(l->second - pcm_v(c, pcm_level(c))) <= 2 * kBtPickupV;
}

bool BtCore::level_proven(const BtPcm& c) const
{
    auto l = levels_.find(c.device);
    return level_stands(c) && (l->second < kBtFullV || pcm_v(c, pcm_level(c)) >= kBtFullV - 1);
}

void BtCore::set_volume(int n, int64_t now, int cap, int num, const std::string& headset)
{
    bool moved = n != m_.volume || num != m_.number;
    m_.volume = std::clamp(n, 0, 255);
    m_.volume_cap = std::clamp(cap, 1, 255);
    m_.number = std::clamp(num, 0, 100);
    dirty_ = true;
    bool turned = moved;
    if (!headset.empty()) {
        auto own = levels_own_.find(headset);
        turned = m_.volume != (own != levels_own_.end() ? own->second : new_level_);
        levels_own_[headset] = m_.volume;
    }
    for (auto& c : m_.pcms) {
        if (stray(c) || (!headset.empty() && c.device != headset && levels_own_.count(c.device)))
            continue;
        writes_[c.path].pending = pcm_level(c);
        writes_[c.path].retry = false;
        writes_[c.path].knob = true;
        writes_[c.path].louder = 0;
        if (turned)
            writes_[c.path].lower = -1;
        if (moved) {
            writes_[c.path].held = -1;
            writes_[c.path].holds = 0;
        }
    }
    write_volume(now);
}

void BtCore::write_volume(int64_t now)
{
    std::string low;
    for (auto& c : m_.pcms) {
        auto it = writes_.find(c.path);
        if (it == writes_.end())
            continue;
        Write& w = it->second;
        bool sink = c.transport == "A2DP-sink";
        w.gap = sink ? kBtSinkGapMs : kBtVolumeGapMs;
        if (w.ready_at >= 0 && now >= w.ready_at) {
            w.ready_at = -1;
            auto l = levels_.find(c.device);
            if (answers(c, w.at) && w.pending < 0 && w.lower >= 0 && w.lower < pcm_v(c, pcm_level(c)) &&
                l != levels_.end() && l->second == w.lower && !level_stands(c)) {
                low = c.path;
            } else if (answers(c, w.at) && (c.volume_ready ? !level_stands(c) : level_proven(c))) {
                c.volume_ready = !c.volume_ready;
                dirty_ = true;
            }
        }
        if (w.pending < 0 || w.id != 0 || now - w.at < w.gap || !volume_channels(c) || early_shut(c.device))
            continue;
        if (w.retry)
            w.pending = pcm_level(c);
        bool knob = w.knob;
        w.knob = false;
        bool turn = sink && knob && w.knob_sent && now - w.at < kBtEchoMs;
        w.knob_sent = knob;
        if (!turn)
            w.owed.clear();
        else if (w.settle && w.written >= 0 && (w.owed.empty() || w.owed.back().first != w.at))
            w.owed.emplace_back(w.at, w.written);
        w.ready_at = -1;
        if (!sink && !answers(c, now))
            level_unsure(c, w);
        w.last = volume_bytes(c, w.pending);
        w.sent = w.pending;
        w.retried = w.retry;
        w.retry = false;
        if (!sink && !c.volume_ready && !w.probed && answers(c, now) && w.last[0] > 0) {
            w.probed = true;
            w.again = false;
            w.below = true;
            w.probe_at = now;
            for (uint8_t& b : w.last)
                b--;
        } else {
            w.pending = -1;
        }
        w.at = now;
        w.settle = true;
        w.picked = false;
        w.arm = w.armed = !c.volume_ready;
        w.written = w.last.empty() ? -1 : (w.last[0] & 0x80) ? 0 : (int)(w.last[0] & 0x7f);
        if (turn)
            w.owed.emplace_back(now, w.written);
        w.id = set(kBluealsa, c.path, "org.bluealsa.PCM1", "Volume", BtArg::var(w.last));
    }
    if (BtPcm* c = low.empty() ? nullptr : pcm(low)) {
        int peak = std::exchange(writes_[low].lower, -1);
        peer_volume(*c, std::vector<uint8_t>(c->channels, (uint8_t)peak), now);
    }
}

void BtCore::set_codec(BtRole r, BtCodec c, int64_t now)
{
    (void)now;
    if (r == BtRole::Receiver) {
        m_.receiver_codec = c;
    } else {
        m_.headphones_codec = c;
        src_mem_.clear();
        for (BtPcm& p : m_.pcms)
            if (p.transport == "A2DP-source" && !stray(p)) {
                p.selected = false;
                pcm_ready(p);
            }
    }
    dirty_ = true;
}

bool BtCore::player_target(const BtPlayer& pl, const std::string& path)
{
    BtDevice* d = dev(pl.device);
    if (!d || !d->connected || pl.path != d->player)
        return false;
    if (!path.empty())
        return d->path == path;
    return m_.role != BtRole::Receiver || m_.last_phone.empty() || d->path == m_.last_phone;
}

void BtCore::player(const std::string& method, const std::string& path)
{
    if (sink_gated())
        return;
    for (auto& pl : m_.players)
        if (player_target(pl, path))
            call(kBluez, pl.path, "org.bluez.MediaPlayer1", method);
}

void BtCore::player_set(const std::string& prop, const std::string& value, const std::string& path)
{
    if (sink_gated())
        return;
    for (auto& pl : m_.players)
        if (player_target(pl, path))
            set(kBluez, pl.path, "org.bluez.MediaPlayer1", prop, BtArg::var_str(value));
}

const char* BtCore::codec_name(BtCodec c)
{
    switch (c) {
    case BtCodec::Ldac:
        return "LDAC";
    case BtCodec::Aptx:
        return "aptX";
    case BtCodec::Aac:
        return "AAC";
    case BtCodec::Sbc:
        return "SBC";
    default:
        return "";
    }
}

std::vector<std::string> BtCore::receiver_tiers(BtCodec c, bool apple, bool ldac)
{
    std::vector<std::string> base;
    if (ldac)
        base.push_back("LDAC");
    base.insert(base.end(), {"aptX-HD", "aptX"});
    if (apple)
        base.insert(base.end(), {"AAC", "SBC"});
    else
        base.insert(base.end(), {"SBC", "AAC"});
    std::vector<std::string> first;
    if (c == BtCodec::Aptx)
        first = {"aptX-HD", "aptX"};
    else if (c != BtCodec::Auto)
        first = {codec_name(c)};
    std::vector<std::string> out;
    for (auto& f : first)
        if (std::find(base.begin(), base.end(), f) != base.end())
            out.push_back(f);
    for (auto& t : base)
        if (std::find(out.begin(), out.end(), t) == out.end())
            out.push_back(t);
    return out;
}

bool BtCore::apple_source(const BtDevice& d)
{
    std::string m = lower(d.modalias);
    if (m.compare(0, 15, "bluetooth:v004c") == 0 || m.compare(0, 9, "usb:v05ac") == 0)
        return true;
    for (const BtSep& s : d.seps)
        if (!s.sink && s.codec == "Apple")
            return true;
    return false;
}

std::string BtCore::sep_codec(int codec, const std::vector<uint8_t>& caps)
{
    if (codec == 0x00)
        return "SBC";
    if (codec == 0x02)
        return "AAC";
    if (codec != 0xff || caps.size() < 6)
        return "";
    uint32_t vendor = caps[0] | caps[1] << 8 | caps[2] << 16 | (uint32_t)caps[3] << 24;
    uint32_t id = caps[4] | caps[5] << 8;
    if (vendor == 0x004f && id == 0x0001)
        return "aptX";
    if (vendor == 0x00d7 && id == 0x0024)
        return "aptX-HD";
    if (vendor == 0x012d && id == 0x00aa)
        return "LDAC";
    if (vendor == 0x004c && id == 0x8001)
        return "Apple";
    return "";
}

const BtPcm* BtCore::sink_of(const std::string& dev) const
{
    for (auto& c : m_.pcms)
        if (c.transport == "A2DP-sink" && c.device == dev)
            return &c;
    return nullptr;
}

BtCore::RxMem& BtCore::rx_mem(const BtDevice& d) { return rx_mem_[d.address.empty() ? d.path : d.address]; }

BtCore::SrcMem& BtCore::src_mem(const BtDevice& d) { return src_mem_[d.address.empty() ? d.path : d.address]; }

bool BtCore::rx_idle(const BtDevice& d) const
{
    for (auto& t : transports_)
        if (t.second == d.path) {
            auto st = states_.find(t.first);
            if (st != states_.end() && st->second != "idle")
                return false;
        }
    return true;
}

int64_t BtCore::settle_at(const BtDevice& d, const BtPcm& c) const
{
    if (c.running || !rx_idle(d))
        return -1;
    int64_t at = std::max(d.rx.sep_at, d.rx.idle_at);
    return at < 0 ? 0 : at + kBtSettleMs;
}

bool BtCore::rx_selecting(const std::string& except) const
{
    for (auto& d : m_.devices)
        if (d.path != except && d.rx.selecting)
            return true;
    return false;
}

void BtCore::rx_start(BtDevice& d, int64_t now)
{
    if (m_.role != BtRole::Receiver || d.rx.selecting || !phone(d))
        return;
    d.rx.started = true;
    d.rx.by = now + kBtAudioWaitMs;
}

int64_t BtCore::rx_due(const BtDevice& d) const
{
    if (early_shut(d.path))
        return -1;
    int64_t t = -1;
    auto min = [&](int64_t v) {
        if (v >= 0 && (t < 0 || v < t))
            t = v;
    };
    min(d.rx.check_at);
    if (d.rx.recover)
        min(d.rx.recover_by);
    if (d.rx.started && !d.rx.selecting) {
        const BtPcm* c = sink_of(d.path);
        if (!c)
            min(d.rx.by);
        else
            min(settle_at(d, *c));
    }
    min(src_due(d));
    return t;
}

void BtCore::rx_tick(BtDevice& d, int64_t now)
{
    if (d.rx.check_at >= 0 && now >= d.rx.check_at) {
        d.rx.check_at = -1;
        rx_check(d, now);
        return;
    }
    if (d.rx.recover && d.rx.recover_by >= 0 && now >= d.rx.recover_by) {
        d.rx.recover = 0;
        d.rx.recover_by = -1;
        if (!sink_of(d.path))
            rx_strand(d, now);
        return;
    }
    if (d.rx.started && !d.rx.selecting)
        rx_decide(d, now);
    int64_t at = src_due(d);
    if (at >= 0 && now >= at)
        src_select(d, now);
}

void BtCore::rx_decide(BtDevice& d, int64_t now)
{
    const BtPcm* c = sink_of(d.path);
    if (!c) {
        if (now >= d.rx.by)
            d.rx.started = false;
        return;
    }
    if (settle_at(d, *c) < 0)
        return;
    d.rx.started = false;
    bool retry = d.rx.retrying;
    d.rx.retrying = false;
    if (m_.role != BtRole::Receiver || sink_gated() || !d.connected || d.path != m_.last_phone ||
        d.path == phone_held_)
        return;
    RxMem& mem = rx_mem(d);
    bool apple = apple_source(d);
    std::vector<std::string> tiers = receiver_tiers(m_.receiver_codec, apple, ldac_sink_);
    size_t cur = (size_t)(std::find(tiers.begin(), tiers.end(), c->codec) - tiers.begin()), pick = tiers.size();
    for (size_t i = 0; i < tiers.size() && pick == tiers.size(); i++)
        for (const BtSep& s : d.seps)
            if (!s.sink && s.codec == tiers[i] && !mem.refused.count(tiers[i]) && (retry || tiers[i] != d.rx.failed))
                pick = i;
    if (pick >= cur)
        return;
    const char* addr = d.address.empty() ? d.path.c_str() : d.address.c_str();
    while (!mem.sent.empty() && now - mem.sent.front() >= 60000)
        mem.sent.pop_front();
    if (mem.sent.size() >= 2) {
        log_event("funeos: bluetooth codec %s %s capped\n", bt_masked(addr).c_str(), tiers[pick].c_str());
        return;
    }
    mem.sent.push_back(now);
    d.rx.selecting = d.rx.readd = true;
    d.rx.removed = d.rx.ok = false;
    d.rx.from = c->codec;
    d.rx.to = tiers[pick];
    d.rx.sent_at = now;
    if (watch_.dev == d.path)
        watch_ = Watch();
    log_event("funeos: bluetooth codec %s %s to %s (tier %zu, %s)\n", bt_masked(addr).c_str(), d.rx.from.c_str(),
              d.rx.to.c_str(), pick + 1, apple ? "apple" : "other");
    d.rx.call = call(kBluealsa, c->path, "org.bluealsa.PCM1", "SelectCodec",
                     {BtArg::str(d.rx.to), BtArg::empty_dict()});
}

void BtCore::rx_reply(BtDevice& d, uint32_t id, const BtReply& r, int64_t now)
{
    if (id == d.rx.recover) {
        d.rx.recover = 0;
        d.rx.recover_by = -1;
        if (r.ok)
            rx_start(d, now);
        else
            rx_strand(d, now);
        return;
    }
    d.rx.call = 0;
    d.rx.selecting = false;
    bool late = now - d.rx.sent_at > kBtAudioWaitMs;
    d.rx.ok = r.ok && !late;
    if (!d.rx.ok) {
        bool quiet = late || r.error == "org.freedesktop.DBus.Error.NoReply";
        bool again = r.message == "No BlueZ SEP support" || r.message == "SEP codec not available";
        if (quiet)
            printf("funeos: bluetooth codec %s %s no reply\n",
                   bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(), d.rx.to.c_str());
        d.rx.retrying = again && !quiet;
        rx_fail(d, !r.ok && !quiet && !again && d.rx.removed);
    }
    d.rx.check_at = now + kBtSettleMs;
    if (const BtPcm* c = sink_of(d.path))
        if (BtPcm* p = pcm(c->path))
            pcm_ready(*p);
}

void BtCore::rx_fail(BtDevice& d, bool record)
{
    RxMem& mem = rx_mem(d);
    d.rx.failed = d.rx.to;
    if (!record && ++mem.fails[d.rx.to] < 2)
        return;
    if (mem.refused.insert(d.rx.to).second)
        printf("funeos: bluetooth codec %s %s refused\n",
               bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(), d.rx.to.c_str());
}

void BtCore::rx_check(BtDevice& d, int64_t now)
{
    if (const BtPcm* c = sink_of(d.path)) {
        d.rx.readd = false;
        if (d.rx.retrying && !d.rx.retried) {
            d.rx.retried = d.rx.started = true;
            d.rx.by = now + kBtAudioWaitMs;
            d.rx.sep_at = now;
        } else {
            d.rx.retrying = false;
        }
        if (BtPcm* p = pcm(c->path))
            pcm_ready(*p);
        return;
    }
    d.rx.retrying = false;
    if (d.rx.ok)
        rx_fail(d, false);
    d.rx.recover = call(kBluez, d.path, "org.bluez.Device1", "ConnectProfile", {BtArg::str(kBtSourceUuid)});
    d.rx.recover_by = now + kBtAudioWaitMs;
}

void BtCore::rx_lost(BtDevice& d, int64_t now)
{
    bool strand = d.rx.selecting || d.rx.recover || (d.rx.check_at >= 0 && (!d.rx.ok || !sink_of(d.path)));
    bool recover = run_.active && run_.origin == Origin::Recover && run_.target == d.path;
    std::string failed = strand || recover ? d.rx.failed : "";
    d.rx = BtRx();
    d.rx.failed = failed;
    if (strand)
        rx_strand(d, now);
}

void BtCore::rx_strand(const BtDevice& d, int64_t now)
{
    if (d.path == m_.last_phone)
        phone_run(Origin::Recover, now, true);
}

void BtCore::rx_abandon(const std::string& keep, int64_t now)
{
    for (auto& d : m_.devices) {
        if (d.path == keep || (!d.rx.started && !d.rx.selecting && d.rx.check_at < 0 && !d.rx.recover))
            continue;
        bool late = d.rx.selecting || d.rx.check_at >= 0 || d.rx.recover;
        d.rx = BtRx();
        if (late)
            d.rx.drop_by = now + kBtAudioWaitMs;
    }
}

void BtCore::rx_clear()
{
    for (auto& d : m_.devices)
        d.rx = BtRx();
}

bool BtCore::connect_pending(const std::string& path) const
{
    for (auto& c : connects_)
        if (c.second == path)
            return true;
    return run_.active && run_.call && run_.target == path;
}

std::string BtCore::src_pick(const BtPcm& c) const
{
    bool any = m_.headphones_codec == BtCodec::Auto;
    bool aptx = m_.headphones_codec == BtCodec::Aptx;
    std::string want = codec_name(m_.headphones_codec);
    if (!any && (want.empty() || lower(c.codec).rfind(lower(want), 0) == 0) && !(aptx && c.codec == want))
        return "";
    for (const BtDevice& d : m_.devices) {
        if (d.path != c.device)
            continue;
        auto it = src_mem_.find(d.address.empty() ? d.path : d.address);
        const SrcMem* mem = it != src_mem_.end() ? &it->second : nullptr;
        if (mem && mem->sent >= kBtSourceSelects)
            return "";
        if (any)
            return src_best(d, c, mem);
        bool listed = false, offered = false, hd = false;
        for (const BtSep& s : d.seps)
            if (s.sink) {
                listed = true;
                offered = offered || s.codec == want;
                hd = hd || s.codec == "aptX-HD";
            }
        if (aptx && hd && !(mem && mem->refused.count("aptX-HD")))
            return "aptX-HD";
        if (c.codec == want)
            return "";
        return (offered || !listed) && !(mem && mem->refused.count(want)) ? want : "";
    }
    return "";
}

std::string BtCore::src_best(const BtDevice& d, const BtPcm& c, const SrcMem* mem)
{
    static const char* const tiers[] = {"LDAC", "aptX-HD", "aptX"};
    for (const char* t : tiers) {
        if (c.codec == t)
            return "";
        if (mem && mem->refused.count(t))
            continue;
        for (const BtSep& s : d.seps)
            if (s.sink && s.codec == t)
                return t;
    }
    return "";
}

bool BtCore::src_selecting(const std::string& device) const
{
    for (auto& s : selects_)
        if (s.second.device == device)
            return true;
    return false;
}

void BtCore::src_unbook(const std::string& device)
{
    for (auto& s : selects_)
        if (s.second.device == device)
            s.second.codec.clear();
}

int64_t BtCore::src_due(const BtDevice& d) const
{
    if (m_.role != BtRole::Headphones || sink_gated() || connect_pending(d.path) || src_selecting(d.path))
        return -1;
    bool transport = false;
    for (auto& t : transports_)
        transport = transport || t.second == d.path;
    for (const BtPcm& c : m_.pcms)
        if (c.transport == "A2DP-source" && c.device == d.path && !c.selected && !stray(c)) {
            int64_t at = transport ? settle_at(d, c) : -1;
            return at > 0 && m_.headphones_codec == BtCodec::Auto && !d.own_connect ? at + kBtSettleMs : at;
        }
    return -1;
}

void BtCore::src_select(BtDevice& d, int64_t now)
{
    for (BtPcm& c : m_.pcms) {
        if (c.transport != "A2DP-source" || c.device != d.path || c.selected || stray(c))
            continue;
        c.selected = true;
        std::string want = src_pick(c);
        if (want.empty()) {
            pcm_ready(c);
            return;
        }
        log_event("funeos: bluetooth codec %s %s to %s at %lld ms\n",
                  bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(),
                  c.codec.empty() ? "?" : c.codec.c_str(), want.c_str(), (long long)now);
        if (uint32_t id = call(kBluealsa, c.path, "org.bluealsa.PCM1", "SelectCodec",
                               {BtArg::str(want), BtArg::empty_dict()})) {
            src_mem(d).sent++;
            selects_[id] = {c.path, d.path, want,
                            m_.headphones_codec == BtCodec::Auto || want != codec_name(m_.headphones_codec)};
        } else {
            pcm_ready(c);
        }
        return;
    }
}

void BtCore::pcm_ready(BtPcm& c)
{
    if (stray(c))
        return;
    bool sink = c.transport == "A2DP-sink";
    if (!sink && c.transport != "A2DP-source")
        return;
    if (sink != (m_.role == BtRole::Receiver))
        return;
    if (const BtDevice* d = sink ? dev(c.device) : nullptr)
        if (d->rx.selecting || d->rx.readd)
            return;
    if (!sink && !c.selected && src_pick(c).empty())
        c.selected = true;
    if (c.opened && (c.format != c.ready_format || c.rate != c.ready_rate)) {
        c.opened = false;
        BtEvent e;
        e.type = BtEvent::Closed;
        e.path = c.path;
        e.value = "format change";
        e.sink = sink;
        ev_.push_back(e);
    }
    if (c.opened || c.released || c.spent || !c.supported || !c.rate || (sink && !c.running) ||
        (sink && sink_gated()) || blocked(c))
        return;
    for (auto& o : opens_)
        if (o.second.first == c.path && o.second.second == c.seq)
            return;
    if (!sink && (!c.selected || src_selecting(c.device)))
        return;
    key_once_.erase(c.device);
    if (sink && c.device == phone_held_)
        phone_held_.clear();
    BtEvent e;
    e.type = BtEvent::Ready;
    e.path = c.path;
    e.format = c.format;
    e.rate = c.rate;
    e.channels = c.channels;
    e.sink = sink;
    for (auto& r : ev_)
        if (r.type == BtEvent::Ready && r.path == c.path)
            return;
    ev_.push_back(e);
}

void BtCore::open_pcm(const std::string& path)
{
    BtPcm* c = pcm(path);
    if (!c || c->opened || c->spent || !c->supported || (c->transport == "A2DP-sink" && sink_gated()) ||
        blocked(*c) || (c->transport == "A2DP-source" && (!c->selected || src_selecting(c->device))))
        return;
    for (auto& o : opens_)
        if (o.second.first == path && o.second.second == c->seq)
            return;
    if (c->transport == "A2DP-source" && !port_.reserve_pipe()) {
        BtEvent e;
        e.type = BtEvent::OpenFailed;
        e.path = path;
        e.value = "pipe lock";
        ev_.push_back(e);
        post(BtEvent::AudioFailed, c->device);
        dirty_ = true;
        return;
    }
    if (uint32_t id = call(kBluealsa, path, "org.bluealsa.PCM1", "Open"))
        opens_[id] = {path, c->seq};
}

void BtCore::release_pcm(const std::string& path, bool reopen, bool spent)
{
    if (BtPcm* c = pcm(path)) {
        c->opened = false;
        c->released = c->running && !reopen;
        c->spent = c->spent || spent;
        if (reopen)
            pcm_ready(*c);
        dirty_ = true;
    }
}

void BtCore::ready_pcm(const std::string& path)
{
    if (BtPcm* c = pcm(path)) {
        c->released = c->released && c->transport != "A2DP-sink";
        pcm_ready(*c);
    }
}

void BtCore::client_delay(const std::string& path, uint32_t tenth_ms)
{
    if (pcm(path))
        set(kBluealsa, path, "org.bluealsa.PCM1", "ClientDelay", BtArg::var_i16(int16_t(std::min(tenth_ms, 32767u))));
}

void BtCore::track(const BtTrack& t)
{
    track_ = t;
    if (hosted_)
        return;
    port_.player_state(t);
}

void BtCore::on_remote(const std::string& method)
{
    if (sink_gated())
        return;
    if (m_.role == BtRole::Receiver &&
        (method == "Play" || method == "PlayPause" || method == "Next" || method == "Previous")) {
        log_event("funeos: bluetooth remote %s dropped, receiver\n", method.c_str());
        return;
    }
    BtEvent e;
    e.type = BtEvent::Remote;
    e.value = method;
    ev_.push_back(e);
}

bool BtCore::transport_active() const
{
    for (auto& c : m_.pcms)
        if (c.transport == "A2DP-sink" && c.running && !stray(c))
            return true;
    return false;
}

bool BtCore::playing() const
{
    for (auto& c : m_.pcms)
        if (c.running && !stray(c))
            return true;
    return false;
}

bool BtCore::blocks_suspend() const
{
    if (m_.role == BtRole::Receiver && !hosted_ && sleep_held())
        return true;
    for (auto& d : m_.devices)
        if (d.rx.selecting || (d.connected && ((m_.role == BtRole::Headphones && has(d.uuids, kBtSinkUuid)) ||
                                               (hosted_ && has(d.uuids, kBtSourceUuid)))))
            return true;
    return false;
}

bool BtCore::suspend(int64_t now, bool rest)
{
    if (m_.stopped || exiting_ || suspending())
        return true;
    rested_ = rest;
    if (blocks_suspend() && m_.role != BtRole::Headphones)
        return false;
    if (blocks_suspend()) {
        run_clear();
        again_ = Again();
        search_resume_.clear();
        for (auto& d : m_.devices)
            if (d.connected && has(d.uuids, kBtSinkUuid)) {
                src_unbook(d.path);
                call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
            }
        suspend_until_ = now + kBtDisconnectMs;
        log_event("funeos: bluetooth suspend, headset disconnect\n");
        return true;
    }
    finish_suspend();
    return true;
}

void BtCore::finish_suspend()
{
    suspend_until_ = -1;
    drop_stack();
    if (port_.run({"stop"}, nullptr) == 0)
        log_event("funeos: bluetooth suspend, stack down\n");
    suspended_ = true;
    redo_at_ = -1;
    fails_ = 0;
}

void BtCore::resume(int64_t now)
{
    if (suspending()) {
        suspend_until_ = -1;
        log_event("funeos: bluetooth suspend cancelled\n");
        run_boot(now);
        return;
    }
    if (!suspended_)
        return;
    suspended_ = false;
    if (m_.safe || m_.off || !enabled() || m_.stopped || exiting_)
        return;
    if (port_.run({"init"}, nullptr) != 0) {
        fail(BtRow::Init, now);
        return;
    }
    if (!port_.connect()) {
        fail(BtRow::Bus, now);
        return;
    }
    connected_ = true;
    entry_ = m_.role == BtRole::Receiver && m_.live && !m_.link && !page_;
    call_due_ = true;
    log_event("funeos: bluetooth resume, stack up\n");
}

void BtCore::tick(int64_t now)
{
    ticked_ = now;
    if (suspended_)
        return;
    held_tick(now);
    early_tick(now);
    sleep_tick(now);
    later_tick(now);
    call_last(now);
    for (BtPcm& c : m_.pcms) {
        if (c.stop_at < 0 || now < c.stop_at)
            continue;
        c.stop_at = -1;
        const BtDevice* d = dev(c.device);
        if (!c.opened || c.running || c.cut || !m_.up || m_.switching || src_selecting(c.device) || !d ||
            !d->connected)
            continue;
        BtEvent e;
        e.type = BtEvent::Closed;
        e.path = c.path;
        e.value = "pcm stopped";
        ev_.push_back(e);
        dirty_ = true;
    }
    if (pairable_retry_ >= 0 && now >= pairable_retry_) {
        pairable_retry_ = -1;
        pairable_again_ = true;
        pairable_sync();
        pairable_again_ = pairable_call_ != 0;
    }
    if (remove_at_ >= 0 && now >= remove_at_) {
        remove_at_ = -1;
        for (const auto& t : remove_tries_)
            if (t.second < kBtRemoveTries && dev(t.first) && removing_.count(t.first) && !pend(t.first))
                remove_device(t.first, "removal failed, tried again");
    }
    if (companion_gone_at_ >= 0 && now >= companion_gone_at_) {
        if (m_.companion_phone == companion_gone_ && !dev(companion_gone_) && !m_.adapter.empty()) {
            m_.companion_phone.clear();
            dirty_ = true;
        }
        companion_gone_.clear();
        companion_gone_at_ = -1;
    }
    if (suspending()) {
        if (blocks_suspend() && now < suspend_until_)
            return;
        if (blocks_suspend())
            printf("funeos: bluetooth suspend disconnect timed out\n");
        finish_suspend();
        post(BtEvent::Suspended, "", 1);
        return;
    }
    if (disconnect_until_ >= 0 && (now >= disconnect_until_ || !any_connected())) {
        if (any_connected())
            printf("funeos: bluetooth disconnect wait timed out after %lld ms\n", (long long)(now - exit_at_));
        else
            log_event("funeos: bluetooth disconnect wait done after %lld ms\n", (long long)(now - exit_at_));
        teardown();
        return;
    }
    if (redo_at_ >= 0 && now >= redo_at_) {
        redo(now);
        return;
    }
    if (adapter_deadline_ >= 0 && now >= adapter_deadline_) {
        adapter_deadline_ = -1;
        fail(BtRow::Hci, now);
        return;
    }
    if (pol_.phase != 0 && pol_.deadline >= 0 && now >= pol_.deadline) {
        printf("funeos: bluetooth allow list timed out in phase %d\n", pol_.phase);
        pol_ = Policy();
        fail(BtRow::Policy, now);
        return;
    }
    if (sw_.active) {
        if (sw_.phase == 4 && now >= sw_.settle_at)
            switch_done(now);
        else if (sw_.deadline && now >= sw_.deadline) {
            switch_fail(now);
            return;
        }
    }
    if (menu_tail_ >= 0 && now >= menu_tail_) {
        menu_tail_ = -1;
        converge(now);
    }
    if (menu_dead()) {
        m_.pending = BtWindow::None;
        window_refused(BtWindow::Both);
    } else if (menu_waits()) {
        menu_open(now);
    }
    if (pair_hangs() && now >= pair_by_) {
        for (const auto& p : pairs_) {
            const BtDevice* d = dev(p.second);
            if (d && d->bonded)
                continue;
            printf("funeos: bluetooth pair %s still running after %lld ms, cancelled\n",
                   bt_masked(d && !d->address.empty() ? d->address.c_str() : p.second.c_str()).c_str(),
                   (long long)kBtPairMs);
            call(kBluez, p.second, "org.bluez.Device1", "CancelPairing");
        }
        pair_by_ = now + kBtResolveMs;
    }
    int64_t end = window_due();
    if (end >= 0 && now >= end) {
        if (m_.window == BtWindow::Companion) {
            close_companion("");
        } else {
            const BtDevice* d = dev(m_.pair_target);
            if (m_.window == BtWindow::Source && pair_held() && !(d && d->bonded)) {
                printf("funeos: bluetooth pair %s still running at the search end, cancelled\n",
                       bt_masked(d && !d->address.empty() ? d->address.c_str() : m_.pair_target.c_str()).c_str());
                call(kBluez, m_.pair_target, "org.bluez.Device1", "CancelPairing");
            }
            bool menu = m_.window == BtWindow::Both;
            close_window();
            m_.searched = menu;
        }
    }
    if (hold_until_ >= 0 && now >= hold_until_)
        end_hold();
    if (bonding_end_ >= 0 && now >= bonding_end_ && (!held_ || held_dev_ != m_.bonding)) {
        const BtDevice* d = dev(m_.bonding);
        if (!d || !d->window_paired || !d->uuids.empty()) {
            menu_devs_.erase(m_.bonding);
            if (!d || !d->paired || (key_owed_ && d->path == pin_typed_))
                bond_fail(false);
            else
                end_bonding();
        }
    }
    if (fast_ && fast_until_ >= 0 && now >= fast_until_)
        fast(false, now);
    if (trust_ready() && !trust_targeted())
        trust_sync(now);
    for (size_t i = 0; i < m_.devices.size(); i++) {
        int64_t at = rx_due(m_.devices[i]);
        if (at >= 0 && now >= at)
            rx_tick(m_.devices[i], now);
    }
    int64_t stall = stall_at();
    if (stall >= 0 && now >= stall)
        phone_waits(now);
    run_entry(now);
    handoff_tick(now);
    if (bals_restore_ && ready_ && !sw_.active && pol_.phase == 0 && !exiting_) {
        bals_restore_ = false;
        if (none_role() && !none_)
            go_none(now);
        else if (!none_role() && m_.role == BtRole::Headphones)
            begin_switch(BtRole::Headphones, next_headset(), false, now);
    }
    if (again_.at >= 0 && ready_ && !sw_.active && now >= again_.at)
        ask_again(now);
    if (run_.active && ready_ && !sw_.active) {
        if (run_.audio_by >= 0 && now >= run_.audio_by)
            run_quiet(now);
        else if (!run_.call && run_.at >= 0 && now >= run_.at)
            run_fire(now);
    }
    for (auto& d : m_.devices) {
        int64_t list = list_due(d);
        if (list >= 0 && now >= list && mine(d)) {
            list_none(d, now);
            continue;
        }
        if (list >= 0 && now >= list && !d.list_asked &&
            call(kBluez, d.path, "org.bluez.Device1", "ConnectProfile", {BtArg::str(kPnp)})) {
            d.list_asked = true;
            d.list_by = now + 2 * kBtResolveMs;
            if (d.path == m_.bonding)
                bonding_end_ = std::max(bonding_end_, d.list_by);
            log_event("funeos: bluetooth %s listed no services at %lld ms, link %s, asked again\n",
                      bt_masked(d.address.empty() ? d.path.c_str() : d.address.c_str()).c_str(), (long long)now,
                      d.connected ? "up" : "down");
            continue;
        }
        if (list >= 0 && now >= list && d.path == m_.bonding && bt_kind(d) == BtWay::To &&
            !(held_bond_ && held_dev_ == d.path)) {
            end_bonding();
            list_none(d, now);
            continue;
        }
        if (list >= 0 && now >= list) {
            d.window_paired = d.source_paired = false;
            post(BtEvent::PairFailed, d.path);
            if (d.path == m_.bonding)
                end_bonding();
            if (held_bond_ && held_dev_ == d.path) {
                refuse_held("no services listed in time");
                continue;
            }
            if (d.path != m_.last_phone) {
                UserAct act(user_, hosted_ && own(d.path));
                forget(d.path, "window no uuids");
                continue;
            }
        }
        if ((ask_unresolved(d) && now - d.paired_at >= kBtResolveMs) ||
            (menu_late(d) && now - d.paired_at >= 2 * kBtResolveMs)) {
            check_device(d, now);
            continue;
        }
        if (d.connected && d.paired && !d.resolved && !d.checked && d.path != wait_dev_ && !d.window_paired &&
            !d.uuids.empty() &&
            d.connected_at >= 0 && now - d.connected_at >= kBtResolveMs)
            check_device(d, now);
    }
    search_sync(now);
    write_volume(now);
    if (poll_at_ >= 0 && now >= poll_at_) {
        poll_at_ = -1;
        for (auto& pl : m_.players)
            if (pl.status == "playing" && addressed(pl.device) == &pl) {
                polls_[call(kBluez, pl.path, kProps, "Get",
                            {BtArg::str("org.bluez.MediaPlayer1"), BtArg::str("Position")})] = pl.path;
                poll_at_ = now + kBtPositionMs;
            }
    }
    con_probe_check(now);
    if (con_connecting_.load() && con_conn_at_ >= 0 && now - con_conn_at_ >= kBtResolveMs)
        con_connect_clear(now, "connect timeout");
    if (!con_connecting_.load() && con_clear_at_ >= 0 && now - con_clear_at_ >= kBtSwitchMs && !con_live_) {
        for (auto& d : cons_)
            if (d.connected)
                call(kBluez, d.path, "org.bluez.Device1", "Disconnect");
        con_clear_at_ = -1;
    }
    if (con_ready() || cpair_.open) {
        if (cpair_.poll_at < 0)
            cpair_.poll_at = now;
        if (now >= cpair_.poll_at)
            con_pair_poll(now);
    } else if (cpair_.poll_at >= 0) {
        cpair_.poll_at = -1;
    }
}

int64_t BtCore::next_at() const
{
    if (suspended_)
        return -1;
    int64_t t = -1;
    auto min = [&](int64_t v) {
        if (v >= 0 && (t < 0 || v < t))
            t = v;
    };
    if (disconnect_until_ >= 0)
        min(any_connected() ? disconnect_until_ : 0);
    if (suspending())
        min(blocks_suspend() ? suspend_until_ : 0);
    min(redo_at_);
    min(adapter_deadline_);
    min(companion_gone_at_);
    min(pairable_retry_);
    min(remove_at_);
    if (pol_.phase != 0)
        min(pol_.deadline);
    if (sw_.active)
        min(sw_.phase == 4 ? sw_.settle_at : sw_.deadline);
    min(window_due());
    if (menu_waits() || menu_dead())
        min(0);
    min(menu_tail_);
    if (pair_hangs())
        min(pair_by_);
    if (disc_) {
        min(search_end_);
    } else if (m_.window == BtWindow::Both && search_ && pairs_.empty()) {
        int64_t join = -1;
        for (const BtDevice& d : m_.devices)
            join = std::max(join, join_end(d));
        min(join);
    }
    if (held_ && (held_radio() || held_bond_))
        min(held_by_ < 0 ? 0 : held_by_);
    for (const auto& e : ends_)
        min(std::max<int64_t>(0, e.second.by));
    if (call_due_ && ready_ && listed_ && !sw_.active && pol_.phase == 0 && m_.window == BtWindow::None &&
        m_.pending == BtWindow::None)
        min(0);
    min(tie_at_);
    if (m_.role == BtRole::Receiver && ran_at_ >= 0 && ticked_ - ran_at_ < kBtAwakeMs)
        min(ran_at_ + kBtAwakeMs);
    for (const auto& h : holds_) {
        if (h.second == BtHold::Busy && !link_busy())
            min(std::max<int64_t>(0, later_at_));
        else if (h.second == BtHold::Soon || (h.second == BtHold::Jack && m_.output_bt))
            for (const BtDevice& d : m_.devices)
                if (d.path == h.first && turn_from(d) > ticked_)
                    min(turn_from(d));
    }
    min(hold_until_);
    if (!held_ || held_dev_ != m_.bonding)
        min(bonding_end_);
    if (trust_ready() && !trust_targeted())
        min(trust_due());
    if (bals_restore_ && ready_ && !sw_.active && pol_.phase == 0 && !exiting_ && !suspending())
        min(0);
    if (!handoff_.target.empty() && ready_ && !sw_.active) {
        if (!handoff_.old.empty() && audio_up(handoff_.old)) {
            min(handoff_.until);
        } else if (handoff_.gone) {
            bool held = false;
            for (const BtDevice& d : m_.devices)
                held = held || (d.path == handoff_.target && d.connected);
            min(held && handoff_.until >= 0 ? handoff_.until : 0);
        } else if (pol_.phase == 0 && list_targeted()) {
            min(0);
        }
    }
    min(stall_at());
    if (fast_)
        min(fast_until_);
    if (ready_ && !sw_.active)
        min(again_.at);
    if (run_.active && ready_ && !sw_.active) {
        min(run_.audio_by);
        if (!run_.call)
            min(run_.at);
    }
    for (auto& d : m_.devices) {
        min(rx_due(d));
        min(list_due(d));
        if (ask_unresolved(d))
            min(d.paired_at + kBtResolveMs);
        if (menu_late(d))
            min(d.paired_at + 2 * kBtResolveMs);
        if (d.connected && d.paired && !d.resolved && !d.checked && d.path != wait_dev_ && !d.window_paired &&
            !d.uuids.empty() &&
            d.connected_at >= 0)
            min(d.connected_at + kBtResolveMs);
    }
    for (auto& c : m_.pcms) {
        min(c.stop_at);
        auto it = writes_.find(c.path);
        if (it != writes_.end() && it->second.pending >= 0 && it->second.id == 0 && volume_channels(c) &&
            !early_shut(c.device))
            min(it->second.at + it->second.gap);
        if (it != writes_.end() && !suspending())
            min(it->second.ready_at);
    }
    min(poll_at_);
    if (con_probe_at_ >= 0)
        min(con_probe_at_);
    if (con_connecting_.load() && con_conn_at_ >= 0)
        min(con_conn_at_ + kBtResolveMs);
    if (!con_connecting_.load() && con_clear_at_ >= 0)
        min(con_clear_at_ + kBtSwitchMs);
    if (cpair_.open || con_ready())
        min(cpair_.poll_at);
    return t;
}

void BtCore::hold_model()
{
    bool awake = sleep_held();
    dirty_ = dirty_ || awake != m_.holds_sleep;
    m_.holds_sleep = awake;
    std::map<std::string, int> ranks;
    auto place = [&](const BtDevice& d) {
        if (d.paired && !removing_.count(d.path))
            ranks.emplace(d.path, (int)ranks.size());
    };
    for (const Known& k : known_)
        for (const BtDevice& d : m_.devices)
            if (con::path_addr(d.path) == k.address)
                place(d);
    for (const BtDevice& d : m_.devices)
        place(d);
    for (BtDevice& d : m_.devices) {
        bool shut = removing_.count(d.path) || unanswered(d.path) || unkept_.count(d.path);
        bool both = bt_both(d), out = plays_to(d), ask = both && !way_known(d) && !way_next_.count(d.path);
        BtWay runs = BtWay::None;
        BtHold held = held_as(d.path);
        for (const BtPcm& c : m_.pcms)
            if (d.connected && c.device == d.path && !stray(c) && held == BtHold::None)
                runs = c.transport == "A2DP-source" ? BtWay::To : BtWay::From;
        dirty_ = dirty_ || shut != d.shut || both != d.both || out != d.out || runs != d.runs;
        auto at = ranks.find(d.path);
        int rank = at == ranks.end() ? -1 : at->second;
        dirty_ = dirty_ || ask != d.ask || held != d.held || rank != d.rank;
        d.rank = rank;
        d.held = held;
        d.ask = ask;
        d.runs = runs;
        d.shut = shut;
        d.both = both;
        d.out = out;
    }
    std::string h = handoff_.gone ? handoff_.target : std::string();
    bool was = !m_.handoff_hold.empty();
    if (h != m_.handoff_hold) {
        m_.handoff_hold = h;
        dirty_ = true;
    }
    if (!h.empty() && m_.connect_target != h) {
        m_.connect_target = h;
        dirty_ = true;
    } else if (h.empty() && was) {
        set_connecting();
    }
}

con::Paths BtCore::con_paths() const
{
    con::Paths p;
    p.root = con_root_;
    p.uid = con_uid_;
    return p;
}

int64_t BtCore::con_realtime() const
{
    if (con_clock_)
        return con_clock_(CLOCK_REALTIME);
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

BtConDevice* BtCore::con_dev(const std::string& path)
{
    for (auto& d : cons_)
        if (d.path == path)
            return &d;
    return nullptr;
}

bool BtCore::con_addr(const std::string& path, std::string& addr) const
{
    addr = con::path_addr(path);
    return !addr.empty();
}

bool BtCore::con_listed(const std::string& addr) const
{
    return std::find(con_bonds_.begin(), con_bonds_.end(), addr) != con_bonds_.end();
}

bool BtCore::con_is(const std::string& path) const
{
    std::string a = con::path_addr(path);
    if (a.empty())
        return false;
    if (con_listed(a))
        return true;
    return cpair_.open && std::find(con_arm_.allow.begin(), con_arm_.allow.end(), a) != con_arm_.allow.end();
}

void BtCore::con_read_bonds()
{
    con::Paths p = con_paths();
    std::vector<std::string> out;
    bool ok = false;
    if (con::read_list(p.bonds(), con_uid_, true, out, ok)) {
        con_bonds_ = out;
        con_bonds_ok_ = ok;
        return;
    }
    struct stat st;
    if (lstat(p.bonds().c_str(), &st) != 0) {
        con_bonds_.clear();
        con_bonds_ok_ = true;
    } else {
        con_bonds_ok_ = false;
    }
}

bool BtCore::con_ready() const
{
    return con_arm_.armed() && con_bonds_ok_ && !m_.safe && !exiting_ && !m_.adapter.empty();
}

void BtCore::set_con_env(const std::string& root, uid_t uid, std::function<int64_t(clockid_t)> clock)
{
    con_root_ = root;
    con_uid_ = uid;
    con_clock_ = std::move(clock);
    con_read_bonds();
    auto list = [&](const char* name, std::vector<std::string>& out) {
        std::string f = con_paths().data() + "/bt/" + name;
        std::vector<std::string> v;
        bool ok = false;
        struct stat st;
        out.clear();
        if (con::read_list(f, con_uid_, true, v, ok) && ok) {
            out = v;
        } else if (lstat(f.c_str(), &st) == 0) {
            printf("funeos: bluetooth %s dropped, not a trusted address list\n", f.c_str());
            pend_bad_ = true;
        }
    };
    list("pairing.pending", pend_);
    list("pairing.ask", ask_);
    known_load();
    saved_ = saved_ || !known_file_ || !known_.empty();
}

void BtCore::set_con_live(bool live, int64_t now)
{
    (void)now;
    con_live_ = live;
}

void BtCore::clear_connecting(int64_t now) { con_connect_clear(now, "helper started"); }

void BtCore::con_connect_clear(int64_t now, const char* why)
{
    if (!con_connecting_.load())
        return;
    con_connecting_.store(false);
    con_clear_at_ = now;
    (void)why;
    dirty_ = true;
}

void BtCore::set_arm(const con::Arm& a, int64_t now)
{
    bool changed = a != con_arm_;
    con_arm_ = a;
    if (changed) {
        con_profile_block_ = false;
        con_read_bonds();
        con_resort(now);
    }
    con_profile(con_ready());
}

void BtCore::con_profile(bool on)
{
    if (on && con_profile_block_)
        return;
    if (on == con_profile_)
        return;
    con_profile_ = on;
    dirty_ = true;
    if (on) {
        con_profile_call_ = call(kBluez, "/org/bluez", "org.bluez.ProfileManager1", "RegisterProfile",
                                 {BtArg::path(con::kProfilePath), BtArg::str(con::kUuid),
                                  BtArg::dict({"Name", "Role", "Channel", "RequireAuthentication",
                                               "RequireAuthorization", "AutoConnect"},
                                              {BtArg::var_str("funeos console"), BtArg::var_str("server"),
                                               BtArg::var_u16((uint16_t)con::kChannel), BtArg::var(true),
                                               BtArg::var(false), BtArg::var(false)})});
        con_probe_at_ = -1;
        log_info("funeos: console profile registered on channel %d\n", con::kChannel);
        return;
    }
    con_profile_call_ = 0;
    con_probe_at_ = -1;
    if (cpair_.open)
        con_pair_close("profile off", 0);
    call(kBluez, "/org/bluez", "org.bluez.ProfileManager1", "UnregisterProfile", {BtArg::path(con::kProfilePath)});
    log_info("funeos: console profile unregistered\n");
}

bool BtCore::con_list_only_diff() const
{
    std::set<std::string> a(applied_list_.begin(), applied_list_.end());
    std::vector<std::string> b = allow_list();
    std::set<std::string> bs(b.begin(), b.end());
    int extra = 0;
    for (const std::string& u : bs)
        if (!a.count(u)) {
            if (u != con::kUuid)
                return false;
            extra++;
        }
    for (const std::string& u : a)
        if (!bs.count(u)) {
            if (u != con::kUuid)
                return false;
            extra++;
        }
    return extra == 1;
}

void BtCore::con_probe_check(int64_t now)
{
    if (con_probe_at_ < 0 || now < con_probe_at_)
        return;
    con_probe_at_ = -1;
    int r = port_.con_probe(m_.address, con::kChannel);
    if (r == EADDRINUSE) {
        log_info("funeos: console channel %d owned by bluetoothd\n", con::kChannel);
        return;
    }
    if (r == EINVAL) {
        printf("funeos: console channel %d probe: adapter address malformed\n", con::kChannel);
        return;
    }
    printf("funeos: console channel %d not held by bluetoothd (%s), unregistering\n", con::kChannel,
           r ? strerror(r) : "free");
    con_profile(false);
    con_profile_block_ = true;
}

void BtCore::con_resort(int64_t now)
{
    for (size_t i = 0; i < m_.devices.size();) {
        if (con_is(m_.devices[i].path) && !con_dev(m_.devices[i].path)) {
            BtConDevice c;
            c.path = m_.devices[i].path;
            c.address = m_.devices[i].address.empty() ? con::path_addr(c.path) : m_.devices[i].address;
            c.paired = m_.devices[i].paired;
            c.bonded = m_.devices[i].bonded;
            c.connected = m_.devices[i].connected;
            cons_.push_back(c);
            log_info("funeos: console device %s adopted\n",
                     bt_masked(c.address.empty() ? c.path.c_str() : c.address.c_str()).c_str());
            m_.devices.erase(m_.devices.begin() + i);
        } else {
            i++;
        }
    }
    for (size_t i = 0; i < cons_.size();) {
        if (!con_is(cons_[i].path)) {
            if (!dev(cons_[i].path)) {
                BtDevice d;
                d.path = cons_[i].path;
                d.address = cons_[i].address;
                d.paired = cons_[i].paired;
                d.bonded = cons_[i].bonded;
                d.connected = cons_[i].connected;
                m_.devices.push_back(d);
            }
            cons_.erase(cons_.begin() + i);
        } else {
            i++;
        }
    }
    (void)now;
}

void BtCore::con_remove(const std::string& path, const char* why)
{
    const BtConDevice* d = con_dev(path);
    printf("funeos: console forget %s (%s)\n",
           bt_masked(d && !d->address.empty() ? d->address.c_str() : path.c_str()).c_str(), why);
    if (!m_.adapter.empty())
        removes_[call(kBluez, m_.adapter, "org.bluez.Adapter1", "RemoveDevice", {BtArg::path(path)})] = path;
    removing_.insert(path);
    dirty_ = true;
}

void BtCore::apply_console(const std::string& path, const BtProps& p, int64_t now, bool fresh)
{
    BtConDevice* d = con_dev(path);
    if (!d) {
        cons_.push_back(BtConDevice());
        d = &cons_.back();
        d->path = path;
        d->address = con::path_addr(path);
    }
    bool was_conn = d->connected, was_paired = d->paired;
    std::string a;
    str(p, "Address", a);
    if (!a.empty())
        d->address = a;
    flag(p, "Paired", d->paired);
    flag(p, "Bonded", d->bonded);
    flag(p, "Connected", d->connected);
    if (d->connected && !was_conn) {
        con_connecting_.store(true);
        con_conn_at_ = now;
        con_clear_at_ = -1;
        dirty_ = true;
    }
    if (!d->connected && was_conn)
        con_connect_clear(now, "disconnected");
    if (d->paired && !was_paired && !con_listed(d->address))
        con_remove(path, "console pairing with no confirm");
    (void)fresh;
}

bool BtCore::con_window_open() const
{
    return m_.window != BtWindow::None || m_.pending != BtWindow::None;
}

BtCore::ConClass BtCore::console_class(const std::string& device, std::string& addr, std::string& why, int64_t now)
{
    ConClass cls = ConClass::None;
    why = "not a console device";
    if (con_addr(device, addr) && con_dev(device)) {
        BtConDevice* d = con_dev(device);
        bool listed = con_listed(addr);
        bool bonded = listed && d->bonded && !removing_.count(device);
        int err = 0;
        BondKey key = bonded ? code_key(device, err) : BondKey::None;
        cls = key == BondKey::Code ? ConClass::Ok : ConClass::Reject;
        why = !listed ? "not listed" : !bonded ? "not bonded" : key != BondKey::Code ? key_why(key, err) : "";
    }
    if (cls != ConClass::Ok)
        con_connect_clear(now, "refused");
    return cls;
}

bool BtCore::con_bond_add(const std::string& addr, int64_t now)
{
    (void)now;
    bool added = !con_listed(addr);
    if (added)
        con_bonds_.push_back(addr);
    if (con::write_list(con_paths().bonds(), con_uid_, con_bonds_)) {
        con_bonds_ok_ = true;
        log_info("funeos: console bond %s written\n", bt_masked(addr).c_str());
        return true;
    }
    if (added)
        con_bonds_.pop_back();
    printf("funeos: console bond list write failed\n");
    return false;
}

void BtCore::con_pair_open(int64_t now)
{
    cpair_.open = true;
    cpair_.poll_at = now + 500;
    if (!key_sync()) {
        printf("funeos: console pair mode refused, no key watch\n");
        con_pair_close("no key watch", now);
        key_sync();
        return;
    }
    agent_sync();
    pairable_sync();
    adapter_set("Discoverable", true);
    con_resort(now);
    log_info("funeos: console pair mode open\n");
    dirty_ = true;
}

void BtCore::con_pair_close(const char* why, int64_t now)
{
    bool was = cpair_.open;
    if (cpair_.held)
        port_.agent_reply(cpair_.held, false, "");
    cpair_ = ConPair();
    if (!was)
        return;
    agent_sync();
    unlink(con_paths().pair().c_str());
    adapter_set("Discoverable", false);
    pairable_sync();
    log_info("funeos: console pair mode closed (%s)\n", why);
    con_resort(now);
    dirty_ = true;
}

void BtCore::con_pair_poll(int64_t now)
{
    cpair_.poll_at = now + 500;
    if (!con_ready() || con_window_open()) {
        if (cpair_.open)
            con_pair_close(con_window_open() ? "user window" : "disarmed", now);
        return;
    }
    int64_t rt = con_realtime();
    if (cpair_.open) {
        if (rt >= cpair_.end_rt) {
            con_pair_close("window end", now);
            return;
        }
        if (cpair_.held && rt - cpair_.hold_rt >= kBtResolveMs * 3) {
            con_pair_close("confirm timeout", now);
            return;
        }
    }
    con::Paths pth = con_paths();
    int fd = ::open(pth.pair().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (cpair_.open)
            con_pair_close("file gone", now);
        return;
    }
    struct stat st;
    std::string s;
    char b[64];
    bool okread = fstat(fd, &st) == 0 && con::trusted(st, con_uid_, false);
    if (okread)
        for (ssize_t n; (n = read(fd, b, sizeof b)) != 0;) {
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                okread = false;
                break;
            }
            s.append(b, (size_t)n);
            if (s.size() > 32) {
                okread = false;
                break;
            }
        }
    ::close(fd);
    if (!okread) {
        if (cpair_.open)
            con_pair_close("file untrusted", now);
        return;
    }
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    int64_t ctime_rt = (int64_t)st.st_ctim.tv_sec * 1000 + st.st_ctim.tv_nsec / 1000000;
    if (s.empty()) {
        if (!cpair_.open) {
            cpair_.end_rt = ctime_rt + kBtWindowMs;
            con_pair_open(now);
        }
        return;
    }
    if (!cpair_.open) {
        unlink(pth.pair().c_str());
        return;
    }
    if (!cpair_.held || ctime_rt <= cpair_.hold_rt)
        return;
    bool six = s.size() == 6;
    for (char c : s)
        six = six && c >= '0' && c <= '9';
    uint32_t got = 0;
    if (six)
        got = (uint32_t)strtoul(s.c_str(), nullptr, 10);
    bool yes = six && got == cpair_.passkey;
    uint32_t tok = cpair_.held;
    std::string addr;
    con_addr(cpair_.held_dev, addr);
    bool ok = yes && con_bond_add(addr, now);
    port_.agent_reply(tok, ok, "");
    cpair_.held = 0;
    log_info("funeos: console pairing confirm %s for %s\n", ok ? "accepted" : "rejected", bt_masked(addr).c_str());
    con_pair_close(ok ? "paired" : "rejected", now);
}

bool BtCore::con_agent(uint32_t token, const std::string& method, const std::string& device, uint32_t passkey)
{
    std::string addr;
    con_addr(device, addr);
    if (method == "RequestConfirmation" && cpair_.open && con_ready() && !con_window_open() &&
        std::find(con_arm_.allow.begin(), con_arm_.allow.end(), addr) != con_arm_.allow.end() && !cpair_.held) {
        cpair_.held = token;
        cpair_.held_dev = device;
        cpair_.passkey = passkey;
        cpair_.hold_rt = con_realtime();
        cpair_.poll_at = 0;
        log_info("funeos: console pairing confirm held from %s\n", bt_masked(addr).c_str());
        dirty_ = true;
        return true;
    }
    port_.agent_reply(token, false, "");
    printf("funeos: console agent %s from %s refused\n", method.c_str(),
           bt_masked(addr.empty() ? device.c_str() : addr.c_str()).c_str());
    return true;
}

}
