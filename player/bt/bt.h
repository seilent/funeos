#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "conctl.h"
#include "core.h"
#include "dbus.h"
#include "l2cap.h"
#include "mgmt.h"

namespace fd {

struct BtCommand {
    enum Type {
        Role, Connect, Disconnect, Forget, Pairing, Search, Pair, CloseWindow, Volume, Codec, Page, Player, PlayerSet,
        Suspend, Resume, Open, Release, Ready, ClientDelay, Track, Scope, Companion, CompanionPair, PairConfirm, Want,
        Output, PhoneSelect, PhoneWake, Background, PairPin, Radio, WifiScan, PairMenu, Way, TurnNo
    } type = Page;
    static constexpr int kPanelNo = 2;
    BtRole role = BtRole::Receiver;
    BtCodec codec = BtCodec::Auto;
    std::string path, value, pin, target;
    int n = 0, cap = 0, num = 0;
    bool reopen = false, spent = false, turn = false;
    BtTrack track;
};

struct BtOptions {
    std::string address = "unix:path=/var/run/dbus/system_bus_socket";
    std::string tool = "/usr/libexec/funeos-bt/funeos-bt";
    std::string shell = "/bin/sh";
    std::string marker = "/tmp/funeos/funeos-bt.ok";
    bool safe = false, companion_only = false, mgmt = true;
    BtSettings settings;
    std::string con_root;
    uid_t con_uid = 0;
    uint32_t con_seq = 0;
    std::function<bool()> reserve_pipe;
    std::function<void(const BtModel&)> news;
};

ConCfg make_con_cfg(const BtOptions& o);

class BtSend {
public:
    virtual ~BtSend() {}
    virtual void post(const BtCommand& c) = 0;
};

class Bt : public BtSend, private BtPort {
public:
    explicit Bt(const BtOptions& o);
    ~Bt() { stop(); }
    bool start();
    void stop();
    bool up() const { return th_.joinable(); }
    bool down() const { return down_.load(); }
    int event_fd() const { return efd_; }
    void post(const BtCommand& c) override;
    bool take(BtModel& m, bool* pos_only = nullptr);
    bool take(BtEvent& e);
    bool playing() const { return playing_.load(); }
    bool transport_active() const { return transport_.load(); }
    bool at_work();
    bool con_working() const { return con_working_.load(); }
    bool con_busy() const { return con_busy_.load(); }

private:
    bool marked() override;
    int run(const std::vector<std::string>& args, std::string* out) override;
    bool stopping() override { return down_; }
    bool connect() override { return dbus_.connect(); }
    void close() override;
    uint32_t call(const BtCall& c) override { return dbus_.call(c); }
    void agent_reply(uint32_t token, bool ok, const std::string& pin) override { dbus_.agent_reply(token, ok, pin); }
    void profile_reply(uint32_t token, bool ok) override { dbus_.profile_reply(token, ok); }
    void player_state(const BtTrack& t) override { dbus_.player_state(t); }
    uint32_t register_player(const std::string& adapter) override { return dbus_.register_player(adapter); }
    bool queued_scope(int& n) override;
    bool queued_radio(int& n) override;
    bool queued(BtCommand::Type t, int& n);
    void fast_connectable(bool on) override;
    bool key_watch(bool on) override;
    void mgmt_in(int64_t now);
    int con_probe(const std::string& addr, int channel) override { return con_probe_bind(addr, channel); }
    bool reserve_pipe() override { return !o_.reserve_pipe || o_.reserve_pipe(); }
    bool link_auth(const std::string& address, bool& listed) override { return bt_acl_auth(address, listed); }
    struct SniffLink {
        std::string address;
        uint16_t handle = 0;
        int sends = 0;
        bool pend = false, sniff = false;
    };

    struct Link {
        std::string address;
        uint16_t handle = 0;
        int64_t at = -1;
    };

    void loop();
    void deliver(int64_t now);
    void command(const BtCommand& c, int64_t now);
    void scan_open(int64_t now);
    void scan_close(const char* why, int64_t now);
    void scan_tick(int64_t now);
    void scan_in();
    void hci_close();
    void links_tick();
    void links_in(int64_t now);
    void links_close();
    void con_profile_input(uint32_t token, const std::string& method, const std::string& device, int fd, int64_t now);
    void publish();

    BtOptions o_;
    BtDbus dbus_;
    BtMgmt mgmt_;
    BtCore core_;
    ConCtl con_;
    std::thread th_;
    std::mutex mu_;
    std::deque<BtCommand> cmds_;
    std::deque<BtEvent> out_;
    BtModel model_;
    bool fresh_ = false, pos_only_ = false, quit_ = false, keys_ = false, reopened_ = false;
    int efd_ = -1, wake_ = -1, hci_ = -1, links_fd_ = -1, links_error_ = 0;
    bool scan_ = false;
    int64_t scan_until_ = 0, drain_until_ = 0;
    std::vector<SniffLink> sniff_;
    std::vector<Link> links_;
    std::atomic<bool> playing_{false}, transport_{false}, down_{false}, at_work_{true};
    std::atomic<bool> con_working_{false}, con_busy_{false};
};

int64_t bt_now_ms();

}
