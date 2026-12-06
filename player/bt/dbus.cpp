#include "dbus.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <dbus/dbus.h>
#include <iterator>
#include <unistd.h>

#include "../con/proto.h"
#include "bt.h"

namespace fd {

int64_t bt_now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

namespace {

const char* const kAgentPath = "/funeos/agent";
const char* const kPlayerPath = "/funeos/player";
const char* const kMpris = "org.mpris.MediaPlayer2.Player";
const char* const kOm = "org.freedesktop.DBus.ObjectManager";
const char* const kProps = "org.freedesktop.DBus.Properties";
const int kTimeoutMs = 30000;

const char* const kMatches[] = {
    "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged'",
    "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.ObjectManager'",
    "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
    "type='signal',sender='org.bluez',interface='org.bluez.Device1',member='Disconnected'",
    "type='signal',sender='org.bluealsa',interface='org.freedesktop.DBus.ObjectManager'",
    "type='signal',sender='org.bluealsa',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
};

void value(DBusMessageIter* it, BtValue& out, BtProps* flat, const std::string& key);

DBusHandlerResult filter(DBusConnection* c, DBusMessage* m, void* data)
{
    (void)c;
    return static_cast<BtDbus*>(data)->handle(m) ? DBUS_HANDLER_RESULT_HANDLED : DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

void dict(DBusMessageIter* arr, BtProps& out, const std::string& prefix)
{
    DBusMessageIter e;
    dbus_message_iter_recurse(arr, &e);
    while (dbus_message_iter_get_arg_type(&e) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter kv;
        dbus_message_iter_recurse(&e, &kv);
        const char* k = nullptr;
        if (dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&kv, &k);
            dbus_message_iter_next(&kv);
            BtValue v;
            std::string name = prefix + k;
            value(&kv, v, &out, name);
            if (v.type != BtValue::None)
                out[name] = v;
        }
        dbus_message_iter_next(&e);
    }
}

void value(DBusMessageIter* it, BtValue& out, BtProps* flat, const std::string& key)
{
    int t = dbus_message_iter_get_arg_type(it);
    if (t == DBUS_TYPE_VARIANT) {
        DBusMessageIter v;
        dbus_message_iter_recurse(it, &v);
        value(&v, out, flat, key);
        return;
    }
    if (t == DBUS_TYPE_BOOLEAN) {
        dbus_bool_t b = FALSE;
        dbus_message_iter_get_basic(it, &b);
        out = BtValue::of((bool)b);
        return;
    }
    if (dbus_type_is_basic(t) && t != DBUS_TYPE_STRING && t != DBUS_TYPE_OBJECT_PATH && t != DBUS_TYPE_SIGNATURE &&
        t != DBUS_TYPE_UNIX_FD && t != DBUS_TYPE_DOUBLE) {
        DBusBasicValue b;
        memset(&b, 0, sizeof b);
        dbus_message_iter_get_basic(it, &b);
        int64_t v = 0;
        switch (t) {
        case DBUS_TYPE_BYTE:
            v = b.byt;
            break;
        case DBUS_TYPE_INT16:
            v = b.i16;
            break;
        case DBUS_TYPE_UINT16:
            v = b.u16;
            break;
        case DBUS_TYPE_INT32:
            v = b.i32;
            break;
        case DBUS_TYPE_UINT32:
            v = b.u32;
            break;
        default:
            v = (int64_t)b.u64;
            break;
        }
        out = BtValue::of(v);
        return;
    }
    if (t == DBUS_TYPE_STRING || t == DBUS_TYPE_OBJECT_PATH) {
        const char* s = nullptr;
        dbus_message_iter_get_basic(it, &s);
        out = BtValue::of(std::string(s ? s : ""));
        return;
    }
    if (t != DBUS_TYPE_ARRAY)
        return;
    int e = dbus_message_iter_get_element_type(it);
    DBusMessageIter a;
    dbus_message_iter_recurse(it, &a);
    if (e == DBUS_TYPE_BYTE) {
        std::vector<uint8_t> v;
        while (dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_BYTE) {
            uint8_t b = 0;
            dbus_message_iter_get_basic(&a, &b);
            v.push_back(b);
            dbus_message_iter_next(&a);
        }
        out = BtValue::of(v);
    } else if (e == DBUS_TYPE_STRING || e == DBUS_TYPE_OBJECT_PATH) {
        std::vector<std::string> v;
        while (dbus_message_iter_get_arg_type(&a) == e) {
            const char* s = nullptr;
            dbus_message_iter_get_basic(&a, &s);
            v.push_back(s ? s : "");
            dbus_message_iter_next(&a);
        }
        out = BtValue::of(v);
    } else if (e == DBUS_TYPE_DICT_ENTRY && flat) {
        dict(it, *flat, key + ".");
    }
}

void append(DBusMessageIter* it, const BtArg& a)
{
    const char* s = a.s.c_str();
    dbus_bool_t b = a.b;
    DBusMessageIter v, arr;
    switch (a.type) {
    case BtArg::Str:
        dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &s);
        break;
    case BtArg::Path:
        dbus_message_iter_append_basic(it, DBUS_TYPE_OBJECT_PATH, &s);
        break;
    case BtArg::VarBool:
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "b", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &b);
        dbus_message_iter_close_container(it, &v);
        break;
    case BtArg::VarStr:
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &s);
        dbus_message_iter_close_container(it, &v);
        break;
    case BtArg::VarI16: {
        dbus_int16_t n = dbus_int16_t(a.i);
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "n", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_INT16, &n);
        dbus_message_iter_close_container(it, &v);
        break;
    }
    case BtArg::VarU16: {
        dbus_uint16_t n = dbus_uint16_t(a.i);
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "q", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_UINT16, &n);
        dbus_message_iter_close_container(it, &v);
        break;
    }
    case BtArg::EmptyDict:
        dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &arr);
        dbus_message_iter_close_container(it, &arr);
        break;
    case BtArg::StrList:
        dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "s", &arr);
        for (const std::string& e : a.list) {
            const char* c = e.c_str();
            dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &c);
        }
        dbus_message_iter_close_container(it, &arr);
        break;
    case BtArg::Dict:
        dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &arr);
        for (size_t k = 0; k < a.list.size() && k < a.vals.size(); k++) {
            DBusMessageIter e;
            const char* key = a.list[k].c_str();
            dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr, &e);
            dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &key);
            append(&e, a.vals[k]);
            dbus_message_iter_close_container(&arr, &e);
        }
        dbus_message_iter_close_container(it, &arr);
        break;
    case BtArg::VarBytes: {
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "ay", &v);
        dbus_message_iter_open_container(&v, DBUS_TYPE_ARRAY, "y", &arr);
        const uint8_t* p = a.bytes.data();
        dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &p, (int)a.bytes.size());
        dbus_message_iter_close_container(&v, &arr);
        dbus_message_iter_close_container(it, &v);
        break;
    }
    }
}

}

bool BtDbus::connect()
{
    close();
    DBusError err;
    dbus_error_init(&err);
    conn_ = dbus_connection_open_private(addr_.c_str(), &err);
    if (!conn_) {
        dbus_error_free(&err);
        return false;
    }
    dbus_connection_set_exit_on_disconnect(conn_, FALSE);
    if (!dbus_bus_register(conn_, &err)) {
        dbus_error_free(&err);
        close();
        return false;
    }
    dbus_connection_add_filter(conn_, filter, this, nullptr);
    for (const char* rule : kMatches)
        dbus_bus_add_match(conn_, rule, nullptr);
    for (const char* name : {"org.bluez", "org.bluealsa"}) {
        if (!alsa_ && strcmp(name, "org.bluealsa") == 0)
            continue;
        DBusMessage* m = dbus_message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                      "org.freedesktop.DBus", "GetNameOwner");
        dbus_message_append_args(m, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
        send(m, Owner, name);
    }
    send(dbus_message_new_method_call("org.bluez", "/", kOm, "GetManagedObjects"), Objects, "org.bluez");
    if (alsa_)
        send(dbus_message_new_method_call("org.bluealsa", "/org/bluealsa", kOm, "GetManagedObjects"), Objects,
             "org.bluealsa");
    dbus_connection_flush(conn_);
    return true;
}

void BtDbus::close()
{
    for (auto& in : in_) {
        for (int f : in.reply.fds)
            ::close(f);
        if (in.fd >= 0)
            ::close(in.fd);
    }
    in_.clear();
    owners_.clear();
    for (auto* m : {&agent_, &profile_}) {
        for (auto& a : *m)
            dbus_message_unref(a.second);
        m->clear();
    }
    if (!conn_)
        return;
    dbus_connection_remove_filter(conn_, filter, this);
    dbus_connection_close(conn_);
    dbus_connection_unref(conn_);
    conn_ = nullptr;
}

int BtDbus::fd() const
{
    int f = -1;
    if (conn_ && !dbus_connection_get_unix_fd(conn_, &f))
        f = -1;
    return f;
}

void BtDbus::pump()
{
    if (!conn_)
        return;
    dbus_connection_read_write(conn_, 0);
    while (conn_ && dbus_connection_dispatch(conn_) == DBUS_DISPATCH_DATA_REMAINS) {
    }
    if (conn_)
        dbus_connection_flush(conn_);
}

bool BtDbus::take(BtInput& in)
{
    if (in_.empty())
        return false;
    in = std::move(in_.front());
    in_.pop_front();
    return true;
}

uint32_t BtDbus::send(DBusMessage* m, Kind kind, const std::string& name)
{
    uint32_t id = next_++;
    DBusPendingCall* pc = nullptr;
    if (!conn_ || !m || !dbus_connection_send_with_reply(conn_, m, &pc, kTimeoutMs) || !pc) {
        if (m)
            dbus_message_unref(m);
        BtInput in;
        in.type = BtInput::Reply;
        in.id = id;
        in.reply.error = "not connected";
        if (kind == User)
            in_.push_back(in);
        return id;
    }
    dbus_message_unref(m);
    Pending* p = new Pending;
    p->kind = kind;
    p->id = id;
    p->name = name;
    p->self = this;
    dbus_pending_call_set_notify(pc, done, p, [](void* d) { delete static_cast<Pending*>(d); });
    dbus_pending_call_unref(pc);
    return id;
}

uint32_t BtDbus::call(const BtCall& c)
{
    DBusMessage* m = dbus_message_new_method_call(c.dest.c_str(), c.path.c_str(), c.iface.c_str(), c.method.c_str());
    if (m) {
        DBusMessageIter it;
        dbus_message_iter_init_append(m, &it);
        for (auto& a : c.args)
            append(&it, a);
    }
    return send(m, User, "");
}

void BtDbus::done(DBusPendingCall* pc, void* data)
{
    Pending* p = static_cast<Pending*>(data);
    DBusMessage* r = dbus_pending_call_steal_reply(pc);
    p->self->on_done(p, r);
    if (r)
        dbus_message_unref(r);
}

void BtDbus::on_done(Pending* p, DBusMessage* r)
{
    bool ok = r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN;
    if (p->kind == Owner) {
        BtInput in;
        in.type = BtInput::Name;
        in.name = p->name;
        const char* o = nullptr;
        if (ok && dbus_message_get_args(r, nullptr, DBUS_TYPE_STRING, &o, DBUS_TYPE_INVALID) && o)
            in.owner = o;
        owners_[in.name] = in.owner;
        in_.push_back(in);
        return;
    }
    if (p->kind == Objects) {
        if (!ok || !dbus_message_has_signature(r, "a{oa{sa{sv}}}"))
            return;
        DBusMessageIter it, obj;
        dbus_message_iter_init(r, &it);
        if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY)
            return;
        dbus_message_iter_recurse(&it, &obj);
        std::vector<BtInput> first, later;
        while (dbus_message_iter_get_arg_type(&obj) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter e, ifs;
            dbus_message_iter_recurse(&obj, &e);
            const char* path = nullptr;
            dbus_message_iter_get_basic(&e, &path);
            dbus_message_iter_next(&e);
            dbus_message_iter_recurse(&e, &ifs);
            while (dbus_message_iter_get_arg_type(&ifs) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter ie;
                dbus_message_iter_recurse(&ifs, &ie);
                const char* iface = nullptr;
                dbus_message_iter_get_basic(&ie, &iface);
                dbus_message_iter_next(&ie);
                BtInput in;
                in.type = BtInput::Added;
                in.path = path;
                in.iface = iface;
                dict(&ie, in.props, "");
                std::string f = iface;
                (f == "org.bluez.Adapter1" || f == "org.bluez.MediaPlayer1" || f == "org.bluealsa.PCM1" ||
                         f == "org.bluez.MediaControl1" || f == "org.bluez.MediaEndpoint1"
                     ? later
                     : first)
                    .push_back(in);
                dbus_message_iter_next(&ifs);
            }
            dbus_message_iter_next(&obj);
        }
        for (auto& in : first)
            in_.push_back(in);
        for (auto& in : later)
            in_.push_back(in);
        if (p->name == "org.bluez") {
            BtInput in;
            in.type = BtInput::Listed;
            in_.push_back(in);
        }
        return;
    }
    BtInput in;
    in.type = BtInput::Reply;
    in.id = p->id;
    in.reply.ok = ok;
    if (r && !ok) {
        const char* e = dbus_message_get_error_name(r);
        in.reply.error = e ? e : "error";
        DBusMessageIter it;
        const char* msg = nullptr;
        if (dbus_message_iter_init(r, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&it, &msg);
            in.reply.message = msg ? msg : "";
        }
    } else if (!r) {
        in.reply.error = "no reply";
    }
    if (ok) {
        DBusMessageIter it;
        if (dbus_message_iter_init(r, &it)) {
            while (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UNIX_FD) {
                int f = -1;
                dbus_message_iter_get_basic(&it, &f);
                in.reply.fds.push_back(f);
                dbus_message_iter_next(&it);
            }
            if (in.reply.fds.empty())
                value(&it, in.reply.value, nullptr, "");
        }
    }
    in_.push_back(in);
}

bool BtDbus::handle(DBusMessage* m)
{
    int t = dbus_message_get_type(m);
    if (t == DBUS_MESSAGE_TYPE_SIGNAL) {
        on_signal(m);
        return false;
    }
    if (t == DBUS_MESSAGE_TYPE_METHOD_CALL && dbus_message_has_path(m, kPlayerPath)) {
        on_player(m);
        return true;
    }
    if (t == DBUS_MESSAGE_TYPE_METHOD_CALL && dbus_message_has_path(m, kAgentPath)) {
        on_method(m);
        return true;
    }
    if (t == DBUS_MESSAGE_TYPE_METHOD_CALL && dbus_message_has_path(m, kBtProfilePath)) {
        on_profile(m);
        return true;
    }
    if (t == DBUS_MESSAGE_TYPE_METHOD_CALL && dbus_message_has_path(m, con::kProfilePath)) {
        on_con(m);
        return true;
    }
    return false;
}

bool BtDbus::from_owner(DBusMessage* m) const
{
    const char* s = dbus_message_get_sender(m);
    const char* p = dbus_message_get_path(m);
    if (!s || !p)
        return false;
    bool alsa = strcmp(p, "/org/bluealsa") == 0 || strncmp(p, "/org/bluealsa/", 14) == 0;
    auto o = owners_.find(alsa ? "org.bluealsa" : "org.bluez");
    return o != owners_.end() && !o->second.empty() && o->second == s;
}

void BtDbus::on_signal(DBusMessage* m)
{
    if (dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) {
        if (dbus_message_get_sender(m))
            return;
        BtInput in;
        in.type = BtInput::Lost;
        in_.push_back(in);
        return;
    }
    if (dbus_message_is_signal(m, "org.bluez.Device1", "Disconnected")) {
        if (!from_owner(m))
            return;
        const char *n = nullptr, *msg = nullptr;
        if (!dbus_message_has_signature(m, "ss") ||
            !dbus_message_get_args(m, nullptr, DBUS_TYPE_STRING, &n, DBUS_TYPE_STRING, &msg, DBUS_TYPE_INVALID))
            return;
        BtInput in;
        in.type = BtInput::Gone;
        in.path = dbus_message_get_path(m);
        in.name = n;
        in_.push_back(in);
        return;
    }
    if (dbus_message_is_signal(m, "org.freedesktop.DBus", "NameOwnerChanged")) {
        const char* from = dbus_message_get_sender(m);
        if (!from || strcmp(from, DBUS_SERVICE_DBUS) != 0)
            return;
        const char *n = nullptr, *o = nullptr, *w = nullptr;
        if (!dbus_message_get_args(m, nullptr, DBUS_TYPE_STRING, &n, DBUS_TYPE_STRING, &o, DBUS_TYPE_STRING, &w,
                                   DBUS_TYPE_INVALID))
            return;
        if (strcmp(n, "org.bluez") != 0 && strcmp(n, "org.bluealsa") != 0)
            return;
        BtInput in;
        in.type = BtInput::Name;
        in.name = n;
        in.owner = w;
        owners_[in.name] = in.owner;
        in_.push_back(in);
        return;
    }
    if (!from_owner(m))
        return;
    DBusMessageIter it;
    if (!dbus_message_iter_init(m, &it))
        return;
    if (dbus_message_is_signal(m, kProps, "PropertiesChanged")) {
        if (!dbus_message_has_signature(m, "sa{sv}as"))
            return;
        const char* iface = nullptr;
        if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
            return;
        dbus_message_iter_get_basic(&it, &iface);
        dbus_message_iter_next(&it);
        BtInput in;
        in.type = BtInput::Changed;
        in.path = dbus_message_get_path(m);
        in.iface = iface;
        dict(&it, in.props, "");
        in_.push_back(in);
        return;
    }
    const char* path = nullptr;
    if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_OBJECT_PATH)
        return;
    dbus_message_iter_get_basic(&it, &path);
    dbus_message_iter_next(&it);
    DBusMessageIter a;
    if (dbus_message_is_signal(m, kOm, "InterfacesAdded")) {
        if (!dbus_message_has_signature(m, "oa{sa{sv}}"))
            return;
        dbus_message_iter_recurse(&it, &a);
        while (dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter e;
            dbus_message_iter_recurse(&a, &e);
            const char* iface = nullptr;
            dbus_message_iter_get_basic(&e, &iface);
            dbus_message_iter_next(&e);
            BtInput in;
            in.type = BtInput::Added;
            in.path = path;
            in.iface = iface;
            dict(&e, in.props, "");
            in_.push_back(in);
            dbus_message_iter_next(&a);
        }
    } else if (dbus_message_is_signal(m, kOm, "InterfacesRemoved")) {
        if (!dbus_message_has_signature(m, "oas"))
            return;
        dbus_message_iter_recurse(&it, &a);
        while (dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_STRING) {
            const char* iface = nullptr;
            dbus_message_iter_get_basic(&a, &iface);
            BtInput in;
            in.type = BtInput::Removed;
            in.path = path;
            in.iface = iface;
            in_.push_back(in);
            dbus_message_iter_next(&a);
        }
    }
}

void BtDbus::on_method(DBusMessage* m)
{
    BtInput in;
    in.type = BtInput::Agent;
    in.name = dbus_message_get_member(m);
    in.id = next_++;
    DBusMessageIter it;
    if (dbus_message_iter_init(m, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
        const char* d = nullptr;
        dbus_message_iter_get_basic(&it, &d);
        in.device = d;
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            const char* u = nullptr;
            dbus_message_iter_get_basic(&it, &u);
            in.uuid = u;
        } else if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32) {
            dbus_uint32_t k = 0;
            dbus_message_iter_get_basic(&it, &k);
            in.passkey = k;
        }
    }
    dbus_message_ref(m);
    agent_[in.id] = m;
    in_.push_back(in);
}

void BtDbus::on_profile(DBusMessage* m)
{
    BtInput in;
    in.type = BtInput::Profile;
    in.name = dbus_message_get_member(m) ? dbus_message_get_member(m) : "";
    DBusMessageIter it;
    if (dbus_message_iter_init(m, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
        const char* d = nullptr;
        dbus_message_iter_get_basic(&it, &d);
        in.device = d ? d : "";
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UNIX_FD)
            dbus_message_iter_get_basic(&it, &in.fd);
    }
    bool held = in.name == "NewConnection" && in.fd >= 0 && !in.device.empty();
    bool known = held || in.name == "RequestDisconnection" || in.name == "Release";
    if (!held) {
        DBusMessage* r = known ? dbus_message_new_method_return(m)
                               : dbus_message_new_error(m, "org.bluez.Error.Rejected", "rejected");
        if (conn_ && r && !dbus_message_get_no_reply(m))
            dbus_connection_send(conn_, r, nullptr);
        if (r)
            dbus_message_unref(r);
        if (in.fd >= 0)
            ::close(in.fd);
        if (!known)
            return;
        in.fd = -1;
        in_.push_back(in);
        return;
    }
    in.id = next_++;
    dbus_message_ref(m);
    profile_[in.id] = m;
    in_.push_back(in);
}

void BtDbus::on_con(DBusMessage* m)
{
    BtInput in;
    in.type = BtInput::Console;
    in.name = dbus_message_get_member(m) ? dbus_message_get_member(m) : "";
    DBusMessageIter it;
    if (dbus_message_iter_init(m, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
        const char* d = nullptr;
        dbus_message_iter_get_basic(&it, &d);
        in.device = d ? d : "";
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UNIX_FD)
            dbus_message_iter_get_basic(&it, &in.fd);
    }
    bool held = in.name == "NewConnection" && in.fd >= 0 && !in.device.empty();
    if (!held) {
        bool known = in.name == "RequestDisconnection" || in.name == "Release";
        DBusMessage* r = known ? dbus_message_new_method_return(m)
                               : dbus_message_new_error(m, "org.bluez.Error.Rejected", "rejected");
        if (conn_ && r && !dbus_message_get_no_reply(m))
            dbus_connection_send(conn_, r, nullptr);
        if (r)
            dbus_message_unref(r);
        if (in.fd >= 0)
            ::close(in.fd);
        return;
    }
    in.id = next_++;
    dbus_message_ref(m);
    profile_[in.id] = m;
    in_.push_back(in);
}

void BtDbus::profile_reply(uint32_t token, bool ok)
{
    auto it = profile_.find(token);
    if (it == profile_.end())
        return;
    DBusMessage* m = it->second;
    profile_.erase(it);
    DBusMessage* r = ok ? dbus_message_new_method_return(m)
                        : dbus_message_new_error(m, "org.bluez.Error.Rejected", "rejected");
    if (conn_ && r && !dbus_message_get_no_reply(m))
        dbus_connection_send(conn_, r, nullptr);
    if (r)
        dbus_message_unref(r);
    dbus_message_unref(m);
}

void BtDbus::agent_reply(uint32_t token, bool ok, const std::string& pin)
{
    auto it = agent_.find(token);
    if (it == agent_.end())
        return;
    DBusMessage* m = it->second;
    agent_.erase(it);
    DBusMessage* r = nullptr;
    if (!ok) {
        r = dbus_message_new_error(m, "org.bluez.Error.Rejected", "rejected");
    } else {
        r = dbus_message_new_method_return(m);
        if (dbus_message_is_method_call(m, "org.bluez.Agent1", "RequestPinCode")) {
            const char* p = pin.c_str();
            dbus_message_append_args(r, DBUS_TYPE_STRING, &p, DBUS_TYPE_INVALID);
        }
    }
    if (conn_ && r && !dbus_message_get_no_reply(m))
        dbus_connection_send(conn_, r, nullptr);
    if (r)
        dbus_message_unref(r);
    dbus_message_unref(m);
}

namespace {

void entry_str(DBusMessageIter* d, const char* key, const char* sig, const void* val)
{
    DBusMessageIter e, v;
    dbus_message_iter_open_container(d, DBUS_TYPE_DICT_ENTRY, nullptr, &e);
    dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&e, DBUS_TYPE_VARIANT, sig, &v);
    dbus_message_iter_append_basic(&v, sig[0], val);
    dbus_message_iter_close_container(&e, &v);
    dbus_message_iter_close_container(d, &e);
}

void entry_strs(DBusMessageIter* d, const char* key, const std::string& val)
{
    DBusMessageIter e, v, a;
    const char* s = val.c_str();
    dbus_message_iter_open_container(d, DBUS_TYPE_DICT_ENTRY, nullptr, &e);
    dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&e, DBUS_TYPE_VARIANT, "as", &v);
    dbus_message_iter_open_container(&v, DBUS_TYPE_ARRAY, "s", &a);
    dbus_message_iter_append_basic(&a, DBUS_TYPE_STRING, &s);
    dbus_message_iter_close_container(&v, &a);
    dbus_message_iter_close_container(&e, &v);
    dbus_message_iter_close_container(d, &e);
}

void metadata(DBusMessageIter* v, const BtTrack& t)
{
    DBusMessageIter m;
    dbus_message_iter_open_container(v, DBUS_TYPE_ARRAY, "{sv}", &m);
    std::string path = "/funeos/track/" + std::to_string(t.play);
    const char* id = path.c_str();
    entry_str(&m, "mpris:trackid", "o", &id);
    const char* title = t.title.c_str();
    entry_str(&m, "xesam:title", "s", &title);
    entry_strs(&m, "xesam:artist", t.artist);
    const char* album = t.album.c_str();
    entry_str(&m, "xesam:album", "s", &album);
    if (!t.genre.empty())
        entry_strs(&m, "xesam:genre", t.genre);
    if (t.track_no) {
        dbus_int32_t n = dbus_int32_t(t.track_no);
        entry_str(&m, "xesam:trackNumber", "i", &n);
    }
    dbus_int64_t len = dbus_int64_t(t.length_us);
    entry_str(&m, "mpris:length", "x", &len);
    if (!t.img.empty()) {
        const char* img = t.img.c_str();
        entry_str(&m, "funeos:imgHandle", "s", &img);
    }
    dbus_message_iter_close_container(v, &m);
}

const char* const kPlayerKeys[] = {"PlaybackStatus", "Metadata", "Position",      "LoopStatus",    "Shuffle",
                                   "CanPlay",        "CanPause", "CanGoNext",     "CanGoPrevious", "CanControl"};

int player_flag(const std::string& k, const BtTrack& t)
{
    return k == "Shuffle"         ? t.shuffle
           : k == "CanPlay"       ? t.can_play
           : k == "CanPause"      ? t.can_pause
           : k == "CanGoNext"     ? t.can_next
           : k == "CanGoPrevious" ? t.can_prev
           : k == "CanControl"    ? 1
                                  : -1;
}

bool player_value(DBusMessageIter* it, const std::string& k, const BtTrack& t, uint64_t pos)
{
    DBusMessageIter v;
    if (k == "Metadata") {
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "a{sv}", &v);
        metadata(&v, t);
    } else if (k == "Position") {
        dbus_int64_t p = dbus_int64_t(pos);
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "x", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_INT64, &p);
    } else if (k == "PlaybackStatus" || k == "LoopStatus") {
        const char* s = (k == "LoopStatus" ? t.loop : t.status).c_str();
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_STRING, &s);
    } else if (player_flag(k, t) >= 0) {
        dbus_bool_t b = player_flag(k, t) ? TRUE : FALSE;
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "b", &v);
        dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &b);
    } else {
        return false;
    }
    dbus_message_iter_close_container(it, &v);
    return true;
}

void player_entry(DBusMessageIter* d, const char* k, const BtTrack& t, uint64_t pos)
{
    DBusMessageIter e;
    dbus_message_iter_open_container(d, DBUS_TYPE_DICT_ENTRY, nullptr, &e);
    dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &k);
    player_value(&e, k, t, pos);
    dbus_message_iter_close_container(d, &e);
}

}

uint64_t BtDbus::clock_us(int64_t now) const
{
    return track_.status == "Playing" ? clock_us_ + uint64_t(std::max<int64_t>(0, now - clock_at_)) * 1000 : clock_us_;
}

void BtDbus::player_props(void* iter)
{
    uint64_t pos = clock_us(bt_now_ms());
    for (const char* k : kPlayerKeys)
        player_entry(static_cast<DBusMessageIter*>(iter), k, track_, pos);
}

DBusMessage* BtDbus::player_set(DBusMessage* m)
{
    DBusMessageIter it, v;
    const char *iface = nullptr, *name = nullptr;
    if (!dbus_message_iter_init(m, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
        return dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "bad arguments");
    dbus_message_iter_get_basic(&it, &iface);
    if (!dbus_message_iter_next(&it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
        return dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "bad arguments");
    dbus_message_iter_get_basic(&it, &name);
    if (!dbus_message_iter_next(&it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_VARIANT ||
        strcmp(iface, kMpris))
        return dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "bad arguments");
    dbus_message_iter_recurse(&it, &v);
    std::string value;
    if (!strcmp(name, "LoopStatus") && dbus_message_iter_get_arg_type(&v) == DBUS_TYPE_STRING) {
        const char* s = nullptr;
        dbus_message_iter_get_basic(&v, &s);
        if (strcmp(s, "None") && strcmp(s, "Track") && strcmp(s, "Playlist"))
            return dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "bad LoopStatus");
        value = std::string("LoopStatus ") + s;
    } else if (!strcmp(name, "Shuffle") && dbus_message_iter_get_arg_type(&v) == DBUS_TYPE_BOOLEAN) {
        dbus_bool_t b = FALSE;
        dbus_message_iter_get_basic(&v, &b);
        value = b ? "Shuffle true" : "Shuffle false";
    } else if (!strcmp(name, "LoopStatus") || !strcmp(name, "Shuffle")) {
        return dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "bad type");
    } else {
        return dbus_message_new_error(m, DBUS_ERROR_PROPERTY_READ_ONLY, "read only");
    }
    BtInput in;
    in.type = BtInput::Remote;
    in.name = value;
    in_.push_back(in);
    return dbus_message_new_method_return(m);
}

void BtDbus::on_player(DBusMessage* m)
{
    DBusMessage* r = nullptr;
    const char* member = dbus_message_get_member(m);
    if (dbus_message_is_method_call(m, kProps, "GetAll")) {
        r = dbus_message_new_method_return(m);
        DBusMessageIter it, d;
        dbus_message_iter_init_append(r, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &d);
        player_props(&d);
        dbus_message_iter_close_container(&it, &d);
    } else if (dbus_message_is_method_call(m, kProps, "Get")) {
        const char *iface = nullptr, *name = nullptr;
        bool ok = dbus_message_get_args(m, nullptr, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &name,
                                        DBUS_TYPE_INVALID) &&
                  !strcmp(iface, kMpris);
        r = dbus_message_new_method_return(m);
        DBusMessageIter it;
        dbus_message_iter_init_append(r, &it);
        if (!ok || !player_value(&it, name, track_, clock_us(bt_now_ms()))) {
            dbus_message_unref(r);
            r = dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_PROPERTY, "unknown property");
        }
    } else if (dbus_message_is_method_call(m, kProps, "Set")) {
        r = player_set(m);
    } else if (dbus_message_has_interface(m, kMpris)) {
        r = dbus_message_new_method_return(m);
        BtInput in;
        in.type = BtInput::Remote;
        in.name = member ? member : "";
        in_.push_back(in);
    }
    if (!r)
        r = dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_METHOD, "unknown");
    if (conn_ && !dbus_message_get_no_reply(m))
        dbus_connection_send(conn_, r, nullptr);
    dbus_message_unref(r);
}

void BtDbus::player_state(const BtTrack& t)
{
    int64_t now = bt_now_ms();
    uint64_t was = clock_us(now), slack = uint64_t(kBtPosSlackMs) * 1000;
    bool fresh = t.play != track_.play || t.title != track_.title || t.artist != track_.artist ||
                 t.album != track_.album || t.genre != track_.genre || t.track_no != track_.track_no ||
                 t.length_us != track_.length_us || t.img != track_.img;
    bool status = t.status != track_.status, playing = t.status == "Playing";
    bool resumed = playing && (status || (track_.held && !t.held));
    uint64_t drift = t.position_us > was ? t.position_us - was : was - t.position_us;
    bool seeked = !fresh && t.length_us && (t.seek != track_.seek || (resumed && drift > slack));
    const char* keys[std::size(kPlayerKeys)];
    size_t n = 0;
    if (status)
        keys[n++] = "PlaybackStatus";
    clock_us_ = was;
    clock_at_ = now;
    if (fresh) {
        keys[n++] = "Metadata";
        clock_us_ = 0;
        if (t.length_us && t.position_us > slack) {
            keys[n++] = "Position";
            clock_us_ = t.position_us;
        }
    }
    if (t.loop != track_.loop)
        keys[n++] = "LoopStatus";
    for (const char* k : kPlayerKeys)
        if (player_flag(k, t) >= 0 && player_flag(k, t) != player_flag(k, track_))
            keys[n++] = k;
    if (seeked)
        clock_us_ = t.position_us;
    track_ = t;
    if (!conn_)
        return;
    if (n) {
        DBusMessage* m = dbus_message_new_signal(kPlayerPath, kProps, "PropertiesChanged");
        DBusMessageIter it, d, a;
        dbus_message_iter_init_append(m, &it);
        const char* iface = kMpris;
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &d);
        for (size_t i = 0; i < n; i++)
            player_entry(&d, keys[i], t, t.position_us);
        dbus_message_iter_close_container(&it, &d);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &a);
        dbus_message_iter_close_container(&it, &a);
        dbus_connection_send(conn_, m, nullptr);
        dbus_message_unref(m);
    }
    if (seeked) {
        DBusMessage* m = dbus_message_new_signal(kPlayerPath, kMpris, "Seeked");
        dbus_int64_t p = dbus_int64_t(t.position_us);
        dbus_message_append_args(m, DBUS_TYPE_INT64, &p, DBUS_TYPE_INVALID);
        dbus_connection_send(conn_, m, nullptr);
        dbus_message_unref(m);
    }
}

uint32_t BtDbus::register_player(const std::string& adapter)
{
    DBusMessage* m = dbus_message_new_method_call("org.bluez", adapter.c_str(), "org.bluez.Media1", "RegisterPlayer");
    if (!m)
        return 0;
    DBusMessageIter it, d;
    dbus_message_iter_init_append(m, &it);
    const char* path = kPlayerPath;
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &d);
    player_props(&d);
    dbus_message_iter_close_container(&it, &d);
    return send(m, User, "");
}

}
