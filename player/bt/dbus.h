#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "value.h"

struct DBusConnection;
struct DBusMessage;
struct DBusPendingCall;

namespace fd {

struct BtInput {
    enum Type { Name, Added, Removed, Changed, Reply, Agent, Lost, Remote, Profile, Console, Gone, Listed } type = Name;
    std::string path, iface, name, owner, device, uuid;
    BtProps props;
    BtReply reply;
    uint32_t id = 0, passkey = 0;
    int fd = -1;
};

class BtDbus {
public:
    explicit BtDbus(const std::string& address, bool alsa = true) : addr_(address), alsa_(alsa) {}
    ~BtDbus() { close(); }
    bool connect();
    void close();
    bool connected() const { return conn_ != nullptr; }
    int fd() const;
    void pump();
    bool take(BtInput& in);
    uint32_t call(const BtCall& c);
    void agent_reply(uint32_t token, bool ok, const std::string& pin);
    void profile_reply(uint32_t token, bool ok);
    bool handle(DBusMessage* m);
    void player_state(const BtTrack& t);
    uint32_t register_player(const std::string& adapter);

private:
    enum Kind { User, Owner, Objects };
    struct Pending {
        Kind kind = User;
        uint32_t id = 0;
        std::string name;
        BtDbus* self = nullptr;
    };
    static void done(DBusPendingCall* p, void* data);
    uint32_t send(DBusMessage* m, Kind kind, const std::string& name);
    void on_signal(DBusMessage* m);
    void on_method(DBusMessage* m);
    void on_profile(DBusMessage* m);
    void on_con(DBusMessage* m);
    void on_done(Pending* p, DBusMessage* r);
    void on_player(DBusMessage* m);
    void player_props(void* iter);
    DBusMessage* player_set(DBusMessage* m);
    uint64_t clock_us(int64_t now) const;
    bool from_owner(DBusMessage* m) const;

    std::string addr_;
    bool alsa_ = true;
    DBusConnection* conn_ = nullptr;
    std::deque<BtInput> in_;
    std::map<uint32_t, DBusMessage*> agent_, profile_;
    std::map<std::string, std::string> owners_;
    uint32_t next_ = 1;
    BtTrack track_;
    uint64_t clock_us_ = 0;
    int64_t clock_at_ = 0;
};

}
