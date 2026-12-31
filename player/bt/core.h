#pragma once
#include <atomic>
#include <cstdint>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../con/trust.h"
#include "value.h"

namespace fd {

enum class BtRole { Receiver, Headphones };
enum class BtCodec { Auto, Ldac, Aptx, Aac, Sbc };
enum class BtWindow { None, Receiver, Source, Companion, Both };
enum class BtWay { None, To, From };
enum class BtHold { None, Soon, Busy, Jack };
enum class BtAsk { Code, Pin, Show };
enum class BtRow { Bluealsad, Bluetoothd, Bus, Hci, Init, Policy };

constexpr int64_t kBtWindowMs = 120000;
constexpr int64_t kBtSettleMs = 300;
constexpr size_t kBtSourceSelects = 2;
constexpr int64_t kBtSwitchMs = 5000;
constexpr int64_t kBtResolveMs = 10000;
constexpr int64_t kBtAdapterMs = 10000;
constexpr int64_t kBtGoneMs = 2000;
constexpr int64_t kBtPairableRetryMs = 1000;
constexpr int kBtRemoveTries = 3;
constexpr int64_t kBtConnectWindowMs = 3000;
constexpr int64_t kBtAvctpWaitMs = 3000;
constexpr int64_t kBtVolumeGapMs = 100;
constexpr int64_t kBtVolumeSettleMs = 1000;
constexpr int64_t kBtSinkGapMs = 300;
constexpr int64_t kBtEchoMs = 1500;
constexpr int kBtSettleV = 8;
constexpr int kBtPickupV = 13;
constexpr int kBtTakenV = 4;
constexpr int kBtHeldWrites = 2;
constexpr int kBtReturnHolds = 3;
constexpr int kBtLouderWrites = 3;
constexpr int kBtFullV = 127;
constexpr int64_t kBtPositionMs = 1000;
constexpr int64_t kBtDisconnectMs = 2500;
constexpr int64_t kBtArtGateMs = 1000;
constexpr int64_t kBtStallMs = 2000;
constexpr int64_t kBtStallPlayMs = 500;
constexpr int64_t kBtStallGapMs = 10000;
constexpr int64_t kBtAudioWaitMs = 10000;
constexpr int64_t kBtHeadsetAudioMs = 2000;
constexpr int64_t kBtBusyMs = 2000;
constexpr int64_t kBtAgainMs = 1500;
constexpr int64_t kBtAgainGoneMs = 300;
constexpr int64_t kBtAgainEndMs = 6000;
constexpr int kBtAgainAsks = 2;
constexpr int64_t kBtWantGapMs = 60000;
constexpr int64_t kBtFastMs = 120000;
constexpr int64_t kBtRxSuspendMs = 500;
constexpr int64_t kBtRxStallMs = 3000;
constexpr int64_t kBtRxStatusMs = 1000;
constexpr int64_t kBtHandoffMs = 3000;
constexpr int64_t kBtAgentMs = 55000;
constexpr int64_t kBtPairMs = 90000;
constexpr int64_t kBtSearchMs = 10500;
constexpr int64_t kBtJoinMs = 30000;
constexpr int64_t kBtDropMs = 25000;
constexpr int64_t kBtDownMs = 2000;
constexpr int64_t kBtLaterMs = 5000;
constexpr int64_t kBtTieMs = 3000;
constexpr int64_t kBtCallMs = 60000;
constexpr int64_t kBtAwakeMs = 600000;
constexpr size_t kBtTurns = 3;
constexpr int64_t kBtTurnsMs = 300000;

extern const char* const kBtSinkUuid;
extern const char* const kBtSourceUuid;

struct BtSep {
    std::string path, codec;
    bool sink = false;
};

struct BtRx {
    bool started = false, selecting = false, readd = false, removed = false, ok = false;
    bool retrying = false, retried = false;
    uint32_t call = 0, recover = 0;
    std::string from, to, failed;
    int64_t by = -1, sep_at = -1, idle_at = -1, sent_at = -1, check_at = -1, recover_by = -1, drop_by = -1;
};

struct BtDevice {
    std::string path, address, alias, modalias, player;
    uint32_t cls = 0;
    bool paired = false, bonded = false, trusted = false, connected = false, resolved = false, avrcp = false;
    std::vector<std::string> uuids;
    int64_t connected_at = -1, paired_at = -1, avrcp_at = -1, list_by = -1;
    bool window_paired = false, source_paired = false, checked = false;
    bool list_asked = false, guess = false;
    bool absolute = false, by_run = false, by_call = false, own_connect = false, shut = false;
    bool both = false, out = false;
    BtWay runs = BtWay::None;
    bool ask = false;
    BtHold held = BtHold::None;
    int rank = -1;
    std::vector<BtSep> seps;
    BtRx rx;
};

bool bt_source(const BtDevice& d);
bool bt_sink(const BtDevice& d);
bool bt_sink_only(const BtDevice& d);
bool bt_role_peer(BtRole r, const BtDevice& d);
bool bt_pin_guessed(const BtDevice& d);
BtWay bt_kind(const BtDevice& d);
bool bt_both(const BtDevice& d);

struct BtConDevice {
    std::string path, address;
    bool paired = false, bonded = false, connected = false;
};

struct BtPcm {
    std::string path, device, transport, codec;
    bool running = false;
    uint32_t format = 0, rate = 0, channels = 0;
    bool supported = false;
    int64_t appeared_at = 0, stop_at = -1;
    uint32_t seq = 0;
    bool selected = false, opened = false, released = false, spent = false, stray = false, cut = false;
    uint32_t ready_format = 0, ready_rate = 0, delay = 0;
    bool volume_ready = false;
};

struct BtPlayer {
    std::string path, device, name, title, artist, album, status, shuffle, repeat, img;
    uint32_t track = 0, tracks = 0, duration = 0, position = 0, obex_port = 0;
    int64_t position_at = 0;
};

struct BtModel {
    bool safe = false, up = false, off = false, switching = false, role_switch = false;
    bool live = false, link = false, stopped = false, output_bt = true, radio = true;
    BtRole role = BtRole::Receiver;
    BtCodec receiver_codec = BtCodec::Auto, headphones_codec = BtCodec::Auto;
    std::string adapter, address, alias;
    bool powered = false, discoverable = false, pairable = false, discovering = false;
    bool searching = false, searched = false, code_late = false, holds_sleep = false;
    std::vector<std::string> uuids;
    BtWindow window = BtWindow::None, pending = BtWindow::None;
    int64_t window_end = 0;
    std::string pair_target, pair_failed, pair_timed_out, bonding, approved, connect_target, connect_failed;
    std::string handoff_hold;
    std::vector<BtDevice> devices;
    std::vector<BtPcm> pcms;
    std::vector<BtPlayer> players;
    int volume = 0, volume_cap = 255, number = 0;
    std::string last_phone, last_headset, last_phone_name, last_headset_adapter;
    uint32_t phone_forgets = 0;
    bool companion = false, profile = false;
    std::string companion_phone;
    std::vector<std::string> allow;
    uint32_t trust_writes = 0, pair_confirms = 0, role_asks = 0, connect_fails = 0;
    std::vector<std::string> phones_a2dp;
    std::set<std::string> pin_needed, dropping;
};

struct BtEvent {
    enum Type {
        Volume, Paired, Unsupported, Lost, Suspended, Resumed, Ready, Opened, OpenFailed, Closed, Remote,
        Companion, CompanionEnd, Confirm, ConfirmEnd, Rebind, PhoneWaits, PickAgain, Removed, PairFailed, KeyMissing,
        CodeNeeded, CodecRefused, AudioFailed, Turn, AskWay
    };
    Type type = Volume;
    int volume = 0;
    std::string path, value;
    uint32_t token = 0, passkey = 0;
    int pcm_fd = -1, ctl_fd = -1;
    uint32_t format = 0, rate = 0, channels = 0;
    bool sink = false, code = false, headset = false, user = false, keyless = false, replaces = false;
    bool waits = false;
    BtWindow window = BtWindow::None;
    BtAsk ask = BtAsk::Code;
};

struct BtSettings {
    BtRole role = BtRole::Receiver;
    BtCodec receiver_codec = BtCodec::Auto, headphones_codec = BtCodec::Auto;
    std::string last_phone, last_headset, last_phone_name, last_headset_adapter;
    int volume = 0, volume_cap = 255, number = 0, new_level = 0;
    bool live = false, companion = false, ldac_sink = false, fast = true, output_bt = true, report_ready = false;
    bool rx_a2dp = false, hosted = false, radio = true;
    std::string companion_phone;
    std::vector<std::string> phones_a2dp;
    std::map<std::string, int> levels;
};

inline BtSettings hosted_settings(BtSettings s)
{
    s.hosted = true;
    s.role = BtRole::Headphones;
    s.output_bt = false;
    s.companion = false;
    s.companion_phone.clear();
    s.last_headset.clear();
    s.last_headset_adapter.clear();
    s.last_phone.clear();
    s.last_phone_name.clear();
    return s;
}

class BtPort {
public:
    virtual ~BtPort() {}
    virtual bool marked() = 0;
    virtual int run(const std::vector<std::string>& args, std::string* out) = 0;
    virtual bool stopping() = 0;
    virtual bool connect() = 0;
    virtual void close() = 0;
    virtual uint32_t call(const BtCall& c) = 0;
    virtual void agent_reply(uint32_t token, bool ok, const std::string& pin) = 0;
    virtual void profile_reply(uint32_t token, bool ok) = 0;
    virtual void player_state(const BtTrack& t) = 0;
    virtual uint32_t register_player(const std::string& adapter) = 0;
    virtual bool queued_scope(int& n) = 0;
    virtual bool queued_radio(int& n) = 0;
    virtual void fast_connectable(bool on) = 0;
    virtual bool key_watch(bool on) = 0;
    virtual int con_probe(const std::string& addr, int channel) = 0;
    virtual bool reserve_pipe() = 0;
    virtual bool link_auth(const std::string& address, bool& listed) = 0;
};

class BtCore {
public:
    BtCore(BtPort& port, const BtSettings& s, std::function<int64_t(int64_t)> jitter = nullptr);

    void start(bool safe, int64_t now);
    void on_bus_lost(int64_t now);
    void on_listed();
    void on_name(const std::string& name, const std::string& owner, int64_t now);
    void on_added(const std::string& path, const std::string& iface, const BtProps& p, int64_t now);
    void on_removed(const std::string& path, const std::string& iface, int64_t now);
    void on_changed(const std::string& path, const std::string& iface, const BtProps& p, int64_t now);
    void on_reply(uint32_t id, const BtReply& r, int64_t now);
    void on_gone(const std::string& path, const std::string& reason, int64_t now);
    void on_agent(uint32_t token, const std::string& method, const std::string& device, const std::string& uuid,
                  uint32_t passkey, int64_t now);
    void on_key(const std::string& address, bool stored, int type, int64_t now);
    void on_auth_failed(const std::string& address);
    void on_link_down(const std::string& address);
    bool key_idle() const;
    void key_lost(int64_t now);
    void on_profile(uint32_t token, const std::string& method, const std::string& device, int fd, int64_t now);
    void set_companion(bool on, const std::string& phone, int64_t now);
    void companion_pairing(bool open, int64_t now);
    void menu_pairing(bool open, bool search, int64_t now);
    void pair_confirm(uint32_t token, bool yes, int64_t now, bool hand = true);
    void pair_pin(uint32_t token, const std::string& pin, int64_t now);
    void turn(const std::string& path, bool out);
    void turn_no(const std::string& path, int64_t now);
    void show_cancel(const std::string& path);
    void tick(int64_t now);
    int64_t next_at() const;
    void hold_model();
    void host_background();
    void user_act(bool on) { user_ = on; }
    void role_ask()
    {
        m_.role_asks++;
        dirty_ = true;
    }

    enum class ConClass { None, Reject, Ok };
    void set_con_env(const std::string& root, uid_t uid, std::function<int64_t(clockid_t)> clock = nullptr);
    void set_arm(const con::Arm& a, int64_t now);
    void set_con_live(bool live, int64_t now);
    void clear_connecting(int64_t now);
    bool console_connecting() const { return con_connecting_.load(); }
    ConClass console_class(const std::string& device, std::string& addr, std::string& why, int64_t now);
    const std::vector<BtConDevice>& consoles() const { return cons_; }
    bool con_profile_on() const { return con_profile_; }
    bool con_pairing() const { return cpair_.open; }
    const std::vector<std::string>& con_bonds() const { return con_bonds_; }
    bool con_listed(const std::string& addr) const;

    void set_role(BtRole r, const std::string& target, int64_t now);
    void connect(const std::string& dev, int64_t now, bool turn = false);
    void disconnect(const std::string& dev);
    void forget(const std::string& dev, const char* why = "sheet");
    void open_pairing(int64_t now);
    void search(int64_t now);
    void pair(const std::string& dev, int64_t now, bool menu = false);
    void close_window();
    void set_volume(int n, int64_t now, int cap, int num, const std::string& headset);
    void set_codec(BtRole r, BtCodec c, int64_t now);
    void page_action(int64_t now);
    void player(const std::string& method, const std::string& path = "");
    void player_set(const std::string& prop, const std::string& value, const std::string& path = "");
    void open_pcm(const std::string& path);
    void release_pcm(const std::string& path, bool reopen = false, bool spent = false);
    void ready_pcm(const std::string& path);
    void client_delay(const std::string& path, uint32_t tenth_ms);
    void track(const BtTrack& t);
    void on_remote(const std::string& method);
    bool suspend(int64_t now, bool rest);
    void resume(int64_t now);
    void scope(int n);
    void want(int64_t now);
    void set_output(bool on, int64_t now);
    void set_radio(bool on);
    void phone_select(const std::string& path, int64_t now, bool turn = false);
    void phone_wake(int64_t now);
    void converge(int64_t now);
    bool stop_due() const { return stop_due_; }
    bool finish_exit();
    bool take_ready(int64_t& since);
    bool enabled() const
    {
        if (hosted_)
            return !m_.safe && m_.radio && m_.live;
        bool source = m_.role == BtRole::Headphones && m_.output_bt && paired_headset();
        return !m_.safe && m_.radio && (source || m_.live || m_.companion || con_arm_.armed() || any_saved());
    }
    bool paired_headset() const;
    bool any_saved() const;
    void saved_sync();
    bool candidate(const BtDevice& d) const;
    bool role_peer(const BtDevice& d) const;
    std::string headset_on() const;
    std::string next_headset();
    void ask_again(int64_t now);
    std::vector<std::string> allow_list() const;

    const BtModel& model() const { return m_; }
    bool at_work() const;
    bool dirty() const { return dirty_; }
    bool pos_dirty() const { return pos_dirty_; }
    void clean() { dirty_ = pos_dirty_ = false; }
    bool take(BtEvent& e);
    bool blocks_suspend() const;
    bool suspended() const { return suspended_; }
    bool suspending() const { return suspend_until_ >= 0; }
    bool playing() const;
    bool transport_active() const;
    std::vector<std::string> role_args(BtRole r) const;
    bool bals_window() const { return bals_window_; }
    static int to_n(int v, int cap = 255);
    static int to_v(int n, int cap = 255);
    static int to_num(int v);
    static int num_to_v(int num);
    static int bluealsa_v(int pct);
    static int initial_pct(int v);
    static int initial_arg(const std::string& s);
    static std::vector<std::string> receiver_tiers(BtCodec c, bool apple, bool ldac);
    static bool apple_source(const BtDevice& d);
    static std::string sep_codec(int codec, const std::vector<uint8_t>& caps);

private:
    struct Switch {
        bool active = false;
        int phase = 0;
        BtRole role = BtRole::Receiver;
        std::string target;
        bool boot = false, reconnect = false, bals = false, again = false;
        BtWindow window = BtWindow::None;
        std::string pair;
        int64_t deadline = 0, settle_at = 0;
        uint32_t get = 0;
    };
    struct Again {
        std::string path;
        int left = 0;
        int64_t at = -1, end = -1;
    };
    struct Policy {
        int phase = 0;
        bool boot = false;
        std::string trust;
        uint32_t off = 0, set = 0, get = 0;
        std::map<uint32_t, std::pair<std::string, bool>> trusts;
        std::vector<std::string> want;
        int64_t deadline = -1;
    };
    struct Trust {
        std::map<uint32_t, std::pair<std::string, bool>> calls;
        std::map<std::string, int> fails;
        std::map<std::string, int64_t> due;
        std::set<std::string> given;
    };
    struct Ending {
        int64_t by = -1;
        bool down = false, page = false;
    };
    struct Repair {
        std::string dev;
        uint32_t token = 0, call = 0, passkey = 0;
        bool own = false, app = false;
    };
    struct Tap {
        std::string path;
        uint32_t id = 0;
        bool code = false, pin = false, zero = false, typed = false;
    };
    struct Watch {
        std::string dev, transport;
        bool busy = false;
        int64_t until = -1, a2dp_at = -1, started = -1, suspended = -1, playing_at = -1, ran = 0;
    };
    struct Handoff {
        std::string old, target;
        bool gone = false;
        int stage = 0;
        uint32_t call = 0;
        int64_t until = -1;
    };
    enum class Kind { Loss, Boot, Phone, Once };
    enum class Origin { Loss, Entry, Tap, Wake, Recover };
    enum class Kept { None, Connect, Search, Pair };
    struct Run {
        bool active = false, acl = false, event = false, a2dp = false, tried = false, once = false, user = false;
        Kind kind = Kind::Loss;
        Origin origin = Origin::Loss;
        std::string target;
        char phase = 'A';
        int step = 0, busy = 0;
        uint32_t call = 0;
        int64_t lost_at = 0, at = -1, audio_by = -1, held_at = -1, yield_at = -1;
    };
    struct RxMem {
        std::set<std::string> refused;
        std::map<std::string, int> fails;
        std::deque<int64_t> sent;
    };
    struct SrcMem {
        std::set<std::string> refused;
        std::map<std::string, int> fails;
        size_t sent = 0;
    };
    struct SrcSel {
        std::string path, device, codec;
        bool any = false;
    };
    struct Write {
        uint32_t id = 0;
        int64_t at = -1000000, gap = kBtVolumeGapMs, ready_at = -1, probe_at = -1000000;
        int pending = -1, sent = -1, written = -1, held = -1, stored = -1, holds = 0, louder = 0,
            lower = -1, back = 0;
        bool settle = false, arm = false, armed = false, retry = false, retried = false, picked = false,
             met = false;
        bool knob = false, knob_sent = false, probed = false, again = false, below = false,
             kept = false;
        std::vector<uint8_t> last;
        std::vector<std::pair<int64_t, int>> owed;
        std::string failed;
    };

    BtDevice* dev(const std::string& path);
    bool player_target(const BtPlayer& pl, const std::string& path);
    void set_absolute(BtDevice& d, bool on, int64_t now);
    BtPcm* pcm(const std::string& path);
    BtPlayer* player_at(const std::string& path);
    BtPlayer* addressed(const std::string& device);
    void readdress(BtDevice& d, const BtProps& p, int64_t now);
    const char* role_uuid(BtRole r) const { return r == BtRole::Receiver ? kBtSinkUuid : kBtSourceUuid; }
    const char* peer_uuid(BtRole r) const { return r == BtRole::Receiver ? kBtSourceUuid : kBtSinkUuid; }
    bool has(const std::vector<std::string>& u, const char* id) const;
    bool has_all(const std::vector<std::string>& u, const std::vector<const char*>& ids) const;
    bool any_connected() const;
    void post(BtEvent::Type t, const std::string& path, int volume = 0);
    uint32_t call(const std::string& dest, const std::string& path, const std::string& iface, const std::string& method,
                  std::vector<BtArg> args = {});
    uint32_t set(const std::string& dest, const std::string& path, const std::string& iface, const std::string& name,
                 const BtArg& v);
    void adapter_set(const char* name, bool v);
    void pairable_sync();
    void bring_up(int64_t now);
    void role_setup(int64_t now);
    bool query_matches(const std::string& out) const;
    void begin_switch(BtRole r, const std::string& target, bool boot, int64_t now, bool bals = false);
    void companion_open(int64_t now);
    void switch_uuids(int64_t now);
    void switch_done(int64_t now);
    void run_boot(int64_t now);
    void audio_soon(const BtDevice& d, int64_t now);
    void headset_bond(BtDevice& d, bool menu = false);
    bool saved_up() const;
    void allow_headset(const std::string& path);
    void run_start(Kind k, const std::string& target, int64_t at, int64_t now);
    void run_clear();
    void run_fail();
    void set_connecting();
    void run_fire(int64_t now);
    void run_send();
    void run_reply(const BtReply& r, int64_t now);
    void run_gap(int64_t now, bool slow);
    void run_quiet(int64_t now, bool clash = false);
    void run_done();
    void run_check();
    bool phone_run(Origin o, int64_t now, bool a2dp = false);
    void run_entry(int64_t now);
    bool learned(const std::string& path) const;
    void pick_bond(const BtDevice& d, int64_t now);
    void select_phone(const BtDevice& d);
    void sink_up(const BtPcm& c);
    bool blocked(const BtPcm& c) const;
    bool stray(const BtPcm& c) const
    {
        return !hosted_ && c.transport == (rx_run_ ? "A2DP-source" : "A2DP-sink");
    }
    void refuse_stray(const BtPcm& c);
    void arm(const std::string& path, bool busy, int64_t now);
    void watch_start(const std::string& dev, int64_t now);
    void watch_stop(const std::string& dev, int64_t now);
    void watch_status(const BtPlayer& pl, const std::string& was, int64_t now);
    int64_t stall_at() const;
    void phone_waits(int64_t now);
    void handoff_step(int64_t now);
    void handoff_tick(int64_t now);
    bool audio_up(const std::string& path) const;
    void fast(bool on, int64_t now);
    void stack_ready(int64_t now);
    void fail(BtRow row, int64_t now);
    void switch_fail(int64_t now);
    void redo(int64_t now);
    void drop_stack(bool lost = true, const char* end = kBtStackDown);
    void open_companion(int64_t now);
    void close_companion(const std::string& keep, bool live = true, bool quiet = false);
    int64_t window_due() const;
    bool both() const { return m_.window == BtWindow::Both || m_.pending == BtWindow::Both; }
    bool menu_hold() const { return both() || !menu_devs_.empty() || menu_tail_ >= 0; }
    bool menu_dead() const
    {
        return m_.pending == BtWindow::Both && !exiting_ && !suspending() && (m_.safe || m_.off || !enabled());
    }
    bool menu_waits() const
    {
        return m_.pending == BtWindow::Both && ready_ && !sw_.active && pol_.phase == 0 && !exiting_ && !suspending();
    }
    bool menu_late(const BtDevice& d) const;
    bool mine(const BtDevice& d) const;
    bool no_list(const BtDevice& d) const;
    int64_t list_due(const BtDevice& d) const;
    void guess_sink(BtDevice& d);
    void list_none(BtDevice& d, int64_t now);
    void list_again(BtDevice& d, int64_t now);
    bool tapped(const std::string& path) const;
    bool takes_phones() const { return m_.window == BtWindow::Receiver || m_.window == BtWindow::Both; }
    bool searching() const { return m_.window == BtWindow::Source || (m_.window == BtWindow::Both && search_); }
    bool pair_hangs() const;
    void menu_open(int64_t now);
    void menu_close();
    void menu_reset();
    void menu_drop(BtDevice& d, const char* why);
    int64_t join_end(const BtDevice& d) const;
    void search_start(bool again, int64_t now);
    void search_sync(int64_t now);
    void search_resume(int64_t now);
    void resume_later(const std::string& path, Kind k);
    void end_bonding();
    const char* agent_cap() const;
    void agent_sync();
    bool key_sync();
    bool asks(const BtDevice& d) const;
    bool ask_unresolved(const BtDevice& d) const;
    void ask_bond(BtDevice& d, bool replaces = false);
    void ask_raise(BtDevice& d, bool replaces, bool stored, uint32_t passkey = 0);
    void ask_stored(BtDevice& d, int64_t now);
    void bond_answer(bool yes, int64_t now);
    void early_request(uint32_t token, const std::string& device, uint32_t passkey);
    void early_ask(BtDevice& d, uint32_t token, uint32_t passkey, bool own);
    void early_answer(bool yes, int64_t now, bool hand);
    void early_reset();
    bool early_drop(bool forget, const char* why, bool down = false);
    void early_down(const std::string& path);
    void early_end(const std::string& device, bool forget, const char* why);
    void early_flush(const char* why);
    void early_tick(int64_t now);
    std::string early_ending(const std::string& address) const;
    void early_fail(const char* why, const char* say, bool forget = false, bool down = false);
    void early_say(const std::string& path, const char* say);
    bool early_waits(const std::string& address) const;
    bool early_shut(const std::string& path) const;
    bool dialing(const std::string& path) const;
    bool authorize(const std::string& device, const std::string& uuid);
    void key_unkept(BtDevice& d);
    void key_forget(BtDevice& d, const char* why);
    void clear_device(const std::string& path);
    void window_refused(BtWindow w);
    bool pend(const std::string& path) const;
    bool pend_set(const std::string& path, bool on);
    bool pend_addr(const std::string& a, bool on);
    void pend_sweep();
    bool asked(const std::string& path) const;
    bool ask_set(const std::string& path, bool on);
    void ask_join(const BtDevice& d);
    bool unanswered(const std::string& path) const;
    void repair_end(bool dropped, const char* why);
    enum class BondKey { Code, None, Unread };
    BondKey code_key(const std::string& path, int& err) const;
    std::string key_why(BondKey key, int err) const;
    bool refuse_held(const char* why);
    void drop_held();
    void held_end(const char* value = "");
    bool held_radio() const;
    void ask_late(int64_t now);
    void pair_say(const std::string& path, const char* say);
    void pin_request(uint32_t token, const std::string& device);
    void pin_bond(const std::string& path, int64_t now);
    void bond_fail(bool wrong);
    void pair_send(const std::string& path, bool code, int64_t now);
    bool pair_again(const Tap& tap, const std::string& error, int64_t now);
    int known_at(const std::string& path) const;
    void known_save();
    void known_load();
    void known_fill();
    void known_top(const BtDevice& d);
    void known_drop(const std::string& path);
    void way_set(const std::string& path, bool out);
    bool plays_to(const BtDevice& d) const;
    bool keeps(const BtDevice& d, int64_t now) const;
    bool saved(const BtDevice& d) const;
    BtHold held_as(const std::string& path) const;
    void hold(const std::string& device, BtHold why);
    void unhold(const std::string& path);
    void hold_mute(const std::string& path);
    bool others_up(const std::string& but = "") const;
    bool sends(const std::string& path) const;
    bool calling(const std::string& but) const;
    std::string heard() const;
    bool by_hand(const std::string& path) const;
    bool link_busy() const;
    int64_t turn_from(const BtDevice& d) const;
    void arrive(const BtDevice& d, bool to, int64_t now);
    void call_last(int64_t now);
    bool way_known(const BtDevice& d) const;
    bool wrong_role(const BtDevice& d) const;
    bool may_turn(const BtDevice& d, int64_t now) const;
    void later_tick(int64_t now);
    void turn_with(const BtDevice& d, bool plays_here, int64_t now, bool keep = true);
    bool turn_late(const std::string& path, bool turn, int64_t now);
    bool app_phone(const BtDevice& d) const;
    bool plays_else(const std::string& path) const;
    bool pin_refused(BtDevice& d);
    void sleep_tick(int64_t now);
    bool sleep_held() const;
    void held_reset();
    bool source_held() const;
    bool pair_held() const;
    void held_tick(int64_t now);
    void source_end(int64_t now);
    void end_shown();
    void source_ended(const std::string& path, int64_t now);
    bool kept(const std::string& path) const;
    void remove_device(const std::string& path, const char* why);
    void key_missing(const std::string& path, bool user);
    bool companion_bond(BtDevice& d, int64_t now);
    void bind_events(const std::string& path, const std::string& previous);
    void end_hold();
    void drop_hold();
    void bond_gone(const std::string& path, bool record = true);
    bool gated() const { return !enabled() || exiting_; }
    bool none_role() const
    {
        if (hosted_)
            return false;
        return (m_.role == BtRole::Receiver && !m_.live) || (m_.role == BtRole::Headphones && !m_.output_bt);
    }
    bool source_busy() const;
    bool kept_held() const;
    bool keep(Kept k, const std::string& path);
    void run_kept(int64_t now);
    bool sink_gated() const { return gated() || none_role(); }
    bool trust_phones() const { return m_.role == BtRole::Receiver && m_.live; }
    bool phone(const BtDevice& d) const;
    void policy(bool boot, int64_t now);
    void send_policy(int64_t now);
    void send_list(int64_t now);
    void policy_reply(uint32_t id, const BtReply& r, int64_t now);
    void policy_done(int64_t now);
    bool trust_want(const BtDevice& d) const;
    bool trust_goal(const BtDevice& d) const { return remove_tries_.count(d.path) ? false : trust_want(d); }
    std::string trust_target() const { return trust_phones() ? m_.last_phone : std::string(); }
    bool list_targeted() const;
    bool trust_targeted() const;
    bool trust_ready() const;
    void trust_sync(int64_t now);
    void trust_reply(uint32_t id, const BtReply& r, int64_t now);
    int64_t trust_due() const;
    void trust_drop(const std::string& path);
    void sink_again();
    void retarget(int64_t now);
    void link_cut(int64_t now);
    void after_retarget(int64_t now);
    void go_none(int64_t now);
    void profile(bool on);
    bool refused(const char* what, BtRole want = BtRole::Receiver) const;
    bool wanted(int64_t now);
    void start_stack(int64_t now);
    void begin_exit(int64_t now);
    void close_sinks(const char* why);
    void close_pcms(const char* transport, const char* why);
    void transport_state(const std::string& path, const BtProps& p, int64_t now);
    void teardown();
    void ready();
    void set_last_phone(const BtDevice& d);
    void apply_device(BtDevice& d, const BtProps& p, int64_t now, bool fresh = false);
    void apply_pcm(BtPcm& c, const BtProps& p, int64_t now);
    void apply_player(BtPlayer& pl, const BtProps& p, int64_t now);
    void check_device(BtDevice& d, int64_t now);
    bool disconnecting(const std::string& path) const;
    void peer_volume(BtPcm& c, const std::vector<uint8_t>& v, int64_t now);
    void write_volume(int64_t now);
    void level_again(const std::string& device, int64_t now, bool fresh);
    void level_unpicked(const std::string& device);
    void level_unsure(BtPcm& c, Write& w);
    void level_heard(const std::string& device, const BtProps& p);
    bool level_stands(const BtPcm& c) const;
    bool level_proven(const BtPcm& c) const;
    std::vector<uint8_t> volume_bytes(const BtPcm& c, int n) const;
    int pcm_level(const BtPcm& c) const;
    bool initial_echo(const BtPcm& c, const std::vector<uint8_t>& v, int64_t now);
    int pcm_v(const BtPcm& c, int n) const;
    int64_t window_end(const BtPcm& c) const;
    bool answers(const BtPcm& c, int64_t at) const;
    void finish_suspend();
    const BtPcm* sink_of(const std::string& dev) const;
    RxMem& rx_mem(const BtDevice& d);
    SrcMem& src_mem(const BtDevice& d);
    bool rx_idle(const BtDevice& d) const;
    int64_t settle_at(const BtDevice& d, const BtPcm& c) const;
    bool rx_selecting(const std::string& except) const;
    void rx_start(BtDevice& d, int64_t now);
    int64_t rx_due(const BtDevice& d) const;
    void rx_tick(BtDevice& d, int64_t now);
    void rx_decide(BtDevice& d, int64_t now);
    void rx_reply(BtDevice& d, uint32_t id, const BtReply& r, int64_t now);
    void rx_fail(BtDevice& d, bool record);
    void rx_check(BtDevice& d, int64_t now);
    void rx_lost(BtDevice& d, int64_t now);
    void rx_strand(const BtDevice& d, int64_t now);
    void rx_abandon(const std::string& keep, int64_t now);
    void rx_clear();
    bool connect_pending(const std::string& path) const;
    std::string src_pick(const BtPcm& c) const;
    static std::string src_best(const BtDevice& d, const BtPcm& c, const SrcMem* mem);
    bool src_selecting(const std::string& device) const;
    void src_unbook(const std::string& device);
    int64_t src_due(const BtDevice& d) const;
    void src_select(BtDevice& d, int64_t now);
    void pcm_ready(BtPcm& c);
    static const char* codec_name(BtCodec c);

    con::Paths con_paths() const;
    int64_t con_realtime() const;
    BtConDevice* con_dev(const std::string& path);
    bool con_addr(const std::string& path, std::string& addr) const;
    bool con_is(const std::string& path) const;
    void con_read_bonds();
    bool con_ready() const;
    void con_resort(int64_t now);
    void con_remove(const std::string& path, const char* why);
    void apply_console(const std::string& path, const BtProps& p, int64_t now, bool fresh);
    void con_profile(bool on);
    bool con_list_only_diff() const;
    void con_probe_check(int64_t now);
    bool con_window_open() const;
    void con_pair_poll(int64_t now);
    void con_pair_open(int64_t now);
    void con_pair_close(const char* why, int64_t now);
    bool con_agent(uint32_t token, const std::string& method, const std::string& device, uint32_t passkey);
    bool con_bond_add(const std::string& addr, int64_t now);
    void con_connect_clear(int64_t now, const char* why);

    BtPort& port_;
    BtModel m_;
    bool dirty_ = true, pos_dirty_ = false, connected_ = false, bluez_ = false, ready_ = false, adapter_seen_ = false;
    std::string bluealsa_owner_;
    Switch sw_;
    Policy pol_;
    bool admin_ = false, applied_ = false, none_ = false, bals_window_ = false, bals_restore_ = false, rx_run_ = false;
    std::string applied_trust_;
    Trust trust_;
    Repair repair_;
    Watch watch_;
    Handoff handoff_;
    std::map<uint32_t, std::string> drops_, strays_;
    std::vector<std::string> applied_list_;
    uint32_t profile_call_ = 0, power_call_ = 0, pairable_call_ = 0;
    int64_t pairable_retry_ = -1;
    bool pairable_again_ = false;
    std::deque<int64_t> conns_;
    std::map<std::string, Write> writes_;
    std::map<std::string, RxMem> rx_mem_;
    std::map<std::string, SrcMem> src_mem_;
    std::deque<BtEvent> ev_;
    std::deque<int64_t> restarts_;
    BtRow row_ = BtRow::Init;
    int fails_ = 0, daemon_pct_ = -1;
    bool suspended_ = false, rested_ = false, ldac_sink_ = false, report_ready_ = false;
    int64_t redo_at_ = -1, adapter_deadline_ = -1, poll_at_ = -1, companion_gone_at_ = -1;
    Run run_;
    Again again_;
    int unknown_acl_ = 0;
    int64_t want_at_ = -1, fast_until_ = -1, wake_at_ = -1;
    bool entry_ = false, page_ = false, rx_a2dp_ = false, cut_due_ = false;
    bool fast_ = false, fast_ok_ = true;
    std::string allowed_headset_, search_resume_, phone_held_, redo_target_, relink_, next_headset_;
    std::function<int64_t(int64_t)> jitter_;
    std::map<uint32_t, std::string> connects_, disconnects_, polls_, pairs_;
    std::map<uint32_t, std::pair<std::string, uint32_t>> opens_;
    std::map<uint32_t, SrcSel> selects_;
    uint32_t pcm_seq_ = 0;
    bool hosted_ = false, trust_own_ = false, agent_on_ = false, user_ = false;
    uint32_t agent_call_ = 0;
    std::string agent_cap_;
    std::vector<std::string> pend_, ask_;
    std::map<std::string, int64_t> ask_quiet_;
    bool pend_bad_ = false, ask_lost_ = false;
    std::set<std::string> code_hinted_;
    std::vector<std::string> own_pairs_;
    bool hosted_call(const std::string& dest, const std::string& path, const std::string& iface,
                     const std::string& method) const;
    bool own(const std::string& path) const;
    bool in_flow(const std::string& path) const;
    bool pairing(const std::string& path) const;
    std::string user_connect_;
    std::map<std::string, std::string> transports_, states_;
    std::map<std::string, int> levels_, levels_own_;
    int new_level_ = 0;
    BtTrack track_;
    bool player_up_ = false;
    bool starting_ = false, exiting_ = false, stop_due_ = false, ready_due_ = false;
    uint32_t held_ = 0, ask_auth_ = 0, ask_seq_ = 0;
    bool held_bond_ = false, held_stored_ = false, held_again_ = false, keys_ = false, key_owed_ = false;
    std::string ask_uuid_;
    BtWindow held_win_ = BtWindow::None;
    BtAsk held_ask_ = BtAsk::Code;
    bool search_ = false, search_asked_ = false, menu_search_ = false, disc_ = false;
    int64_t search_end_ = -1, ticked_ = 0, menu_tail_ = -1;
    Kind search_kind_ = Kind::Once;
    std::map<std::string, bool> menu_devs_;
    std::set<std::string> left_;
    int64_t held_by_ = -1, pair_by_ = -1;
    std::string shown_;
    Tap tap_;
    std::string pin_typed_;
    int pin_key_ = -1;
    struct Known {
        std::string address;
        BtWay kind = BtWay::None, way = BtWay::None;
        bool both = false;
    };
    std::vector<Known> known_;
    bool known_file_ = false, known_owed_ = false, call_due_ = false, ran_ = false;
    std::string tie_dev_, hears_dev_, ran_dev_, no_dev_;
    int64_t tie_at_ = -1, ran_at_ = -1;
    std::deque<int64_t> turns_;
    std::vector<std::pair<std::string, BtHold>> holds_;
    std::string act_dev_, turned_dev_;
    int64_t act_at_ = -1;
    std::string held_dev_, approved_, sink_check_, sink_prev_, held_bind_, approved_prev_, companion_gone_;
    std::string early_;
    bool early_own_ = false, early_was_ = false, early_key_ = false;
    std::set<std::string> early_no_;
    std::map<std::string, Ending> ends_;
    std::map<uint32_t, std::string> dials_;
    std::string wait_dev_;
    int64_t later_at_ = -1;
    std::map<std::string, bool> way_next_;
    int64_t turned_at_ = -1, turned_was_ = -1;
    int64_t approved_at_ = -1, bonding_end_ = -1, hold_until_ = -1, remove_at_ = -1, bond_link_ = -1;
    std::set<std::string> bonded_at_open_, removing_, keyless_, key_once_, cut_, unkept_, keyed_, remove_owed_;
    std::map<uint32_t, std::string> removes_;
    std::map<std::string, int> remove_tries_;
    int64_t start_at_ = 0, exit_at_ = 0, disconnect_until_ = -1, suspend_until_ = -1;
    bool saved_ = false, headsets_ = false, headset_gone_ = false, bonds_gone_ = false, listed_ = false;
    Kept kept_ = Kept::None;
    std::string kept_path_;
    bool kept_menu_ = false;

    std::vector<BtConDevice> cons_;
    con::Arm con_arm_;
    std::string con_root_;
    uid_t con_uid_ = 0;
    std::function<int64_t(clockid_t)> con_clock_;
    std::vector<std::string> con_bonds_;
    bool con_bonds_ok_ = true, con_profile_ = false, con_live_ = false, con_profile_block_ = false;
    uint32_t con_profile_call_ = 0;
    int64_t con_probe_at_ = -1;
    std::atomic<bool> con_connecting_{false};
    int64_t con_conn_at_ = -1, con_clear_at_ = -1;
    struct ConPair {
        bool open = false;
        uint32_t held = 0, passkey = 0;
        std::string held_dev;
        int64_t end_rt = -1, poll_at = -1, hold_rt = -1;
    };
    ConPair cpair_;
};

}
