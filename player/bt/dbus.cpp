#include "dbus.h"

#include <cstring>
#include <dbus/dbus.h>
#include <unistd.h>

namespace fd {

namespace {

const char* const kAgentPath = "/funeos/agent";
const char* const kOm = "org.freedesktop.DBus.ObjectManager";
const char* const kProps = "org.freedesktop.DBus.Properties";
const int kTimeoutMs = 30000;

const char* const kMatches[] = {
    "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged'",
    "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.ObjectManager'",
    "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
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
        DBusMessage* m = dbus_message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                      "org.freedesktop.DBus", "GetNameOwner");
        dbus_message_append_args(m, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
        send(m, Owner, name);
    }
    send(dbus_message_new_method_call("org.bluez", "/", kOm, "GetManagedObjects"), Objects, "org.bluez");
    send(dbus_message_new_method_call("org.bluealsa", "/org/bluealsa", kOm, "GetManagedObjects"), Objects,
         "org.bluealsa");
    dbus_connection_flush(conn_);
    return true;
}

void BtDbus::close()
{
    for (auto& in : in_)
        for (int f : in.reply.fds)
            ::close(f);
    in_.clear();
    for (auto& a : agent_)
        dbus_message_unref(a.second);
    agent_.clear();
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
                         f == "org.bluez.MediaControl1"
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
        return;
    }
    BtInput in;
    in.type = BtInput::Reply;
    in.id = p->id;
    in.reply.ok = ok;
    if (r && !ok) {
        const char* e = dbus_message_get_error_name(r);
        in.reply.error = e ? e : "error";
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
    if (t == DBUS_MESSAGE_TYPE_METHOD_CALL && dbus_message_has_path(m, kAgentPath)) {
        on_method(m);
        return true;
    }
    return false;
}

void BtDbus::on_signal(DBusMessage* m)
{
    if (dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) {
        BtInput in;
        in.type = BtInput::Lost;
        in_.push_back(in);
        return;
    }
    if (dbus_message_is_signal(m, "org.freedesktop.DBus", "NameOwnerChanged")) {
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
        in_.push_back(in);
        return;
    }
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
        }
    }
    dbus_message_ref(m);
    agent_[in.id] = m;
    in_.push_back(in);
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

}
