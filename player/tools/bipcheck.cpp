#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dbus/dbus.h>
#include <iterator>
#include <map>
#include <memory>
#include <poll.h>
#include <set>
#include <string>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "../bt/bip.h"
#include "../bt/dbus.h"
#include "../bt/l2cap.h"

using namespace fd;

namespace {

const char* const kPlayer = "org.bluez.MediaPlayer1";
const char* const kFolder = "org.bluez.MediaFolder1";
const char* const kItem = "org.bluez.MediaItem1";

int64_t now_ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int64_t t0 = 0;

void say(const char* fmt, ...)
{
    printf("%6lld ms ", (long long)(now_ms() - t0));
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    printf("\n");
}

std::string bus_address()
{
    const char* a = getenv("DBUS_SYSTEM_BUS_ADDRESS");
    return a && *a ? a : "unix:path=/var/run/dbus/system_bus_socket";
}

std::string dev_path(const std::string& addr)
{
    std::string p = "/org/bluez/hci0/dev_" + addr;
    for (auto& c : p)
        if (c == ':')
            c = '_';
    return p;
}

std::string str(const BtProps& p, const std::string& k)
{
    auto it = p.find(k);
    return it != p.end() && it->second.type == BtValue::Str ? it->second.s : "";
}

int64_t num(const BtProps& p, const std::string& k)
{
    auto it = p.find(k);
    return it != p.end() && it->second.type == BtValue::Int ? it->second.i : 0;
}

std::string first_line(const char* path)
{
    char b[64] = {};
    FILE* f = fopen(path, "r");
    if (!f)
        return "absent";
    if (!fgets(b, sizeof b, f))
        b[0] = 0;
    fclose(f);
    b[strcspn(b, "\n")] = 0;
    return b;
}

std::string jpeg_dims(const std::vector<uint8_t>& b)
{
    size_t i = 2;
    while (b.size() >= 4 && i + 9 < b.size()) {
        if (b[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t m = b[i + 1];
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            char s[32];
            snprintf(s, sizeof s, "%ux%u %s", b[i + 7] << 8 | b[i + 8], b[i + 5] << 8 | b[i + 6],
                     m == 0xC2 ? "progressive" : "baseline");
            return s;
        }
        if (m == 0xFF || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) {
            i += m == 0xFF ? 1 : 2;
            continue;
        }
        i += 2 + (b[i + 2] << 8 | b[i + 3]);
    }
    return "unknown";
}

struct Bus {
    BtDbus d;
    std::map<std::string, std::map<std::string, BtProps>> objs;
    std::map<uint32_t, BtReply> replies;
    std::string player;
    std::vector<std::string> handles;
    bool log = false;
    int changes = 0;

    explicit Bus(const std::string& a) : d(a) {}

    void seen(const std::string& h)
    {
        if (!bip_handle_ok(h))
            return;
        for (auto& x : handles)
            if (x == h)
                return;
        handles.push_back(h);
    }

    void input(BtInput& in)
    {
        if (in.type == BtInput::Reply) {
            replies[in.id] = in.reply;
        } else if (in.type == BtInput::Added) {
            objs[in.path][in.iface] = in.props;
            if (in.iface == kPlayer)
                say("player added %s", in.path.c_str());
            if (log && in.iface == kItem && !player.empty() && in.path.rfind(player + "/", 0) == 0)
                say("item %s title [%s] handle [%s]", in.path.c_str(), str(in.props, "Metadata.Title").c_str(),
                    str(in.props, "Metadata.ImgHandle").c_str());
        } else if (in.type == BtInput::Removed) {
            auto it = objs.find(in.path);
            if (it != objs.end())
                it->second.erase(in.iface);
        } else if (in.type == BtInput::Changed) {
            BtProps& p = objs[in.path][in.iface];
            bool track = false;
            for (auto& kv : in.props)
                track = track || kv.first.rfind("Track.", 0) == 0;
            if (track)
                for (auto it = p.begin(); it != p.end();)
                    it = it->first.rfind("Track.", 0) == 0 ? p.erase(it) : std::next(it);
            for (auto& kv : in.props)
                p[kv.first] = kv.second;
            if (in.path == player && in.iface == kPlayer && track) {
                changes++;
                std::string h = str(p, "Track.ImgHandle");
                if (log)
                    say("track title [%s] handle [%s] item [%s]", str(p, "Track.Title").c_str(), h.c_str(),
                        str(p, "Track.Item").c_str());
                seen(h);
            }
        }
    }

    void pump(int wait_ms)
    {
        int64_t end = now_ms() + wait_ms;
        do {
            d.pump();
            BtInput in;
            while (d.take(in))
                input(in);
            int64_t left = end - now_ms();
            if (left <= 0)
                break;
            pollfd p = {d.fd(), POLLIN, 0};
            poll(&p, 1, int(left < 100 ? left : 100));
        } while (true);
    }

    bool call(const std::string& path, const char* iface, const char* method, std::vector<BtArg> args,
              int timeout_ms, BtReply& r)
    {
        BtCall c;
        c.dest = "org.bluez";
        c.path = path;
        c.iface = iface;
        c.method = method;
        c.args = std::move(args);
        uint32_t id = d.call(c);
        int64_t end = now_ms() + timeout_ms;
        while (!replies.count(id) && now_ms() < end)
            pump(50);
        if (!replies.count(id)) {
            r = BtReply();
            r.error = "timeout";
            return false;
        }
        r = replies[id];
        return r.ok;
    }

    void dump(const std::string& dev, const char* when)
    {
        int k = 0;
        for (auto& o : objs)
            if (o.first.rfind(dev, 0) == 0)
                for (auto& i : o.second) {
                    k++;
                    say("%s object %s %s connected %d player [%s] uuids %zu", when, o.first.c_str(), i.first.c_str(),
                        i.second.count("Connected") && i.second.at("Connected").b, str(i.second, "Player").c_str(),
                        i.second.count("UUIDs") ? i.second.at("UUIDs").list.size() : size_t(0));
                }
        say("%s objects %d", when, k);
    }

    bool pick(const std::string& dev, int wait_ms)
    {
        dump(dev, "before");
        int64_t end = now_ms() + wait_ms;
        int n = 0;
        for (;;) {
            for (auto& o : objs)
                if (o.second.count(kPlayer) && o.first.rfind(dev + "/", 0) == 0 && !n++)
                    player = o.first;
            if (n || now_ms() >= end)
                break;
            pump(200);
        }
        dump(dev, "after");
        say("players %d, using [%s]", n, player.c_str());
        return n > 0;
    }

    BtProps& props() { return objs[player][kPlayer]; }
};

struct Bip {
    int fd = -1;
    L2capInfo li;
    std::unique_ptr<BipSession> s;

    bool open(const std::string& addr, uint16_t psm)
    {
        say("disable_ertm %s", first_line("/sys/module/bluetooth/parameters/disable_ertm").c_str());
        bool acl = bt_acl_up(addr);
        say("acl %s", acl ? "up" : "none");
        if (!acl)
            return false;
        int64_t c0 = now_ms();
        fd = bt_l2cap_connect(addr, psm, true, 5000, li);
        say("l2cap psm 0x%04x connect %lld ms error [%s] imtu %u omtu %u mode %u", psm,
            (long long)(now_ms() - c0), li.error ? strerror(li.error) : "", li.imtu, li.omtu, li.mode);
        if (fd < 0)
            return false;
        s.reset(new BipSession(fd, li.imtu));
        c0 = now_ms();
        bool ok = s->connect();
        say("obex connect %lld ms code 0x%02x peer max %u conn %s%u error [%s]", (long long)(now_ms() - c0),
            s->code(), s->peer_max(), s->has_conn() ? "" : "none ", s->conn(), ok ? "" : s->error().c_str());
        return ok;
    }

    bool fetch(const std::string& h, const std::string& out, int& ok)
    {
        if (!s || !s->alive())
            return false;
        int64_t c0 = now_ms();
        BipSession::Step st = s->get(h);
        long t = long(now_ms() - c0);
        const std::vector<uint8_t>& b = s->body();
        bool good = st == BipSession::Done && s->code() == kObexOk && !b.empty();
        say("get %s %ld ms step %d code 0x%02x bytes %zu oversize %d dims %s error [%s]", h.c_str(), t, (int)st,
            s->code(), b.size(), s->oversize(), good ? jpeg_dims(b).c_str() : "-",
            st == BipSession::Fail ? s->error().c_str() : "");
        if (good) {
            ok++;
            std::string p = out + "/" + h + ".jpg";
            FILE* f = fopen(p.c_str(), "wb");
            if (f) {
                fwrite(b.data(), 1, b.size(), f);
                fclose(f);
            }
        }
        return st != BipSession::Fail;
    }

    bool gone()
    {
        if (fd < 0 || !s || !s->alive())
            return true;
        pollfd q = {fd, POLLIN, 0};
        if (poll(&q, 1, 0) <= 0)
            return false;
        char c;
        return recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) <= 0;
    }

    long close()
    {
        if (s && s->alive()) {
            int64_t c0 = now_ms();
            s->disconnect();
            say("obex disconnect %lld ms", (long long)(now_ms() - c0));
        }
        if (fd < 0)
            return -1;
        int64_t c0 = now_ms();
        ::close(fd);
        fd = -1;
        long t = long(now_ms() - c0);
        say("close %ld ms", t);
        return t;
    }
};

int art(const std::string& addr, uint16_t psm_arg, int secs, const std::string& out)
{
    Bus b(bus_address());
    if (!b.d.connect()) {
        say("no bus");
        return 1;
    }
    b.pump(1500);
    if (!b.pick(dev_path(addr), 15000)) {
        printf("RESULT art no player\n");
        return 1;
    }
    BtProps& p = b.props();
    int64_t obex = num(p, "ObexPort");
    std::string pre = str(p, "Track.ImgHandle");
    say("obexport 0x%04llx status [%s] title [%s] handle [%s] item [%s] playlist [%s]", (long long)obex,
        str(p, "Status").c_str(), str(p, "Track.Title").c_str(), pre.c_str(), str(p, "Track.Item").c_str(),
        str(p, "Playlist").c_str());
    uint16_t psm = psm_arg ? psm_arg : uint16_t(obex);
    if (!psm) {
        printf("RESULT art no psm\n");
        return 1;
    }
    Bip bip;
    if (!bip.open(addr, psm)) {
        bip.close();
        printf("RESULT art psm 0x%04x open failed\n", psm);
        return 1;
    }
    std::set<std::string> done;
    int ok = 0;
    uint8_t pre_code = 0;
    if (bip_handle_ok(pre)) {
        bip.fetch(pre, out, ok);
        pre_code = bip.s->code();
        done.insert(pre);
    }
    auto fetch_new = [&] {
        for (size_t i = 0; i < b.handles.size(); i++)
            if (done.insert(b.handles[i]).second)
                bip.fetch(b.handles[i], out, ok);
    };
    b.log = true;
    b.changes = 0;
    int64_t end = now_ms() + 10000;
    while (now_ms() < end) {
        b.pump(200);
        fetch_new();
    }
    int changes = b.changes;
    say("track changes in 10 s after connect: %d", changes);
    std::string folder = str(b.props(), "Playlist");
    if (folder.empty())
        folder = b.player + "/NowPlaying";
    BtReply r;
    int64_t c0 = now_ms();
    bool cf = b.call(b.player, kFolder, "ChangeFolder", {BtArg::path(folder)}, 5000, r);
    say("ChangeFolder %s %lld ms ok %d error [%s]", folder.c_str(), (long long)(now_ms() - c0), cf,
        r.error.c_str());
    c0 = now_ms();
    bool li = cf && b.call(b.player, kFolder, "ListItems", {BtArg::empty_dict()}, 10000, r);
    say("ListItems %lld ms ok %d error [%s]", (long long)(now_ms() - c0), li, cf ? r.error.c_str() : "skipped");
    b.pump(1000);
    int items = 0, with = 0;
    std::vector<std::string> listed;
    for (auto& o : b.objs) {
        auto it = o.second.find(kItem);
        if (it == o.second.end() || o.first.rfind(b.player + "/", 0) != 0)
            continue;
        items++;
        std::string h = str(it->second, "Metadata.ImgHandle");
        if (bip_handle_ok(h)) {
            with++;
            listed.push_back(h);
        }
    }
    std::string cur = str(b.props(), "Track.Item"), cur_h;
    if (b.objs.count(cur) && b.objs[cur].count(kItem))
        cur_h = str(b.objs[cur][kItem], "Metadata.ImgHandle");
    say("items %d with handle %d current item %s handle [%s]", items, with, cur.c_str(), cur_h.c_str());
    c0 = now_ms();
    bool nx = b.call(b.player, kPlayer, "Next", {}, 5000, r);
    say("Next %lld ms ok %d error [%s]", (long long)(now_ms() - c0), nx, r.error.c_str());
    end = std::max<int64_t>(t0 + secs * 1000LL, now_ms() + 8000);
    while (now_ms() < end) {
        b.pump(200);
        fetch_new();
    }
    int extra = 0;
    for (auto& h : listed)
        if (extra < 10 && done.insert(h).second) {
            bip.fetch(h, out, ok);
            extra++;
        }
    long cl = bip.close();
    printf("RESULT art psm 0x%04x imtu %u omtu %u peer_max %u pre [%s] pre_code 0x%02x changes %d items %d "
           "item_handles %d current_item_handle [%s] handles %zu fetched_ok %d close_ms %ld\n",
           psm, bip.li.imtu, bip.li.omtu, bip.s ? bip.s->peer_max() : 0, pre.c_str(), pre_code, changes, items,
           with, cur_h.c_str(), done.size(), ok, cl);
    return 0;
}

const char* const kAvrcpUuid = "0000110e-0000-1000-8000-00805f9b34fb";

bool current(Bus& b, const std::string& title, std::string& h)
{
    BtProps& p = b.props();
    h = str(p, "Track.ImgHandle");
    return bip_handle_ok(h) && str(p, "Track.Title") == title;
}

bool watch(Bus& b, const std::string& title, int ms, std::string& h)
{
    int64_t end = now_ms() + ms;
    while (now_ms() < end) {
        b.pump(100);
        if (!b.player.empty() && current(b, title, h))
            return true;
    }
    return false;
}

int first(const std::string& addr, int secs, const std::string& out, const std::string& steps)
{
    Bus b(bus_address());
    if (!b.d.connect()) {
        say("no bus");
        return 1;
    }
    b.pump(1500);
    std::string dev = dev_path(addr);
    if (!b.pick(dev, 15000)) {
        printf("RESULT first no player\n");
        return 1;
    }
    BtProps& p = b.props();
    std::string title = str(p, "Track.Title"), h;
    uint16_t psm = uint16_t(num(p, "ObexPort"));
    say("start status [%s] title [%s] handle [%s] obexport 0x%04x", str(p, "Status").c_str(), title.c_str(),
        str(p, "Track.ImgHandle").c_str(), psm);
    if (!psm) {
        printf("RESULT first no psm\n");
        return 1;
    }
    Bip bip;
    if (!bip.open(addr, psm)) {
        bip.close();
        printf("RESULT first open failed\n");
        return 1;
    }
    b.log = true;
    std::string how = "none";
    int64_t t = now_ms();
    BtReply r;
    if (current(b, title, h)) {
        how = "already";
    } else if (watch(b, title, 2000, h)) {
        how = "wait";
    }
    if (how == "none" && steps.find('p') != std::string::npos) {
        say("step pause play");
        t = now_ms();
        bool ok = b.call(b.player, kPlayer, "Pause", {}, 5000, r);
        say("Pause ok %d error [%s]", ok, r.error.c_str());
        watch(b, title, 1000, h);
        ok = b.call(b.player, kPlayer, "Play", {}, 5000, r);
        say("Play ok %d error [%s]", ok, r.error.c_str());
        if (current(b, title, h) || watch(b, title, 3000, h))
            how = "pause play";
        say("pause play %lld ms handle [%s] bip gone %d", (long long)(now_ms() - t), h.c_str(), bip.gone());
    }
    if (how == "none" && steps.find('r') != std::string::npos) {
        say("step avrcp reconnect");
        t = now_ms();
        bool ok = b.call(dev, "org.bluez.Device1", "DisconnectProfile", {BtArg::str(kAvrcpUuid)}, 10000, r);
        say("DisconnectProfile %lld ms ok %d error [%s]", (long long)(now_ms() - t), ok, r.error.c_str());
        b.pump(1000);
        bool gone = bip.gone();
        say("after avrcp disconnect bip gone %d", gone);
        if (gone) {
            bip.close();
            bip = Bip();
            say("reopen bip %d", bip.open(addr, psm));
        }
        int64_t c0 = now_ms();
        ok = b.call(dev, "org.bluez.Device1", "ConnectProfile", {BtArg::str(kAvrcpUuid)}, 10000, r);
        say("ConnectProfile %lld ms ok %d error [%s]", (long long)(now_ms() - c0), ok, r.error.c_str());
        b.player.clear();
        if (b.pick(dev, 5000) && (current(b, title, h) || watch(b, title, 5000, h)))
            how = "avrcp reconnect";
        say("avrcp reconnect %lld ms title [%s] handle [%s] bip gone %d", (long long)(now_ms() - t),
            b.player.empty() ? "" : str(b.props(), "Track.Title").c_str(), h.c_str(), bip.gone());
    }
    if (how == "none" && steps.find('n') != std::string::npos && !b.player.empty()) {
        say("step next previous");
        t = now_ms();
        bool ok = b.call(b.player, kPlayer, "Next", {}, 5000, r);
        say("Next ok %d error [%s]", ok, r.error.c_str());
        b.pump(1500);
        ok = b.call(b.player, kPlayer, "Previous", {}, 5000, r);
        say("Previous ok %d error [%s]", ok, r.error.c_str());
        if (watch(b, title, 4000, h))
            how = "next previous";
        say("next previous %lld ms title [%s] handle [%s]", (long long)(now_ms() - t),
            str(b.props(), "Track.Title").c_str(), h.c_str());
    }
    int ok = 0;
    if (how != "none" && bip_handle_ok(h)) {
        if (bip.gone()) {
            bip.close();
            bip = Bip();
            bip.open(addr, psm);
        }
        bip.fetch(h, out, ok);
    }
    int64_t end = t0 + secs * 1000LL;
    while (now_ms() < end)
        b.pump(200);
    long cl = bip.close();
    printf("RESULT first title [%s] how [%s] handle [%s] fetched_ok %d close_ms %ld\n", title.c_str(), how.c_str(),
           h.c_str(), ok, cl);
    return 0;
}

int drop(const std::string& addr, uint16_t psm, std::string h)
{
    if (!bip_handle_ok(h)) {
        Bus b(bus_address());
        if (b.d.connect()) {
            b.pump(1500);
            if (b.pick(dev_path(addr), 15000))
                h = str(b.props(), "Track.ImgHandle");
        }
    }
    if (!bip_handle_ok(h)) {
        printf("RESULT drop no handle\n");
        return 1;
    }
    Bip bip;
    if (!bip.open(addr, psm)) {
        bip.close();
        printf("RESULT drop open failed\n");
        return 1;
    }
    int gets = 0, ok = 0;
    int64_t end = now_ms() + 300000, last = now_ms();
    while (now_ms() < end) {
        int64_t c0 = now_ms();
        BipSession::Step st = bip.s->get(h);
        gets++;
        if (st == BipSession::Fail) {
            say("get %d failed after %lld ms error [%s], last ok %lld ms ago", gets, (long long)(now_ms() - c0),
                bip.s->error().c_str(), (long long)(now_ms() - last));
            break;
        }
        if (bip.s->code() == kObexOk)
            ok++;
        last = now_ms();
        if (gets % 20 == 0)
            say("gets %d ok %d last %lld ms", gets, ok, (long long)(now_ms() - c0));
    }
    std::string err = bip.s->error();
    long cl = bip.close();
    printf("RESULT drop gets %d ok %d error [%s] close_ms %ld\n", gets, ok, err.c_str(), cl);
    return 0;
}

struct De {
    uint8_t type = 0;
    uint64_t u = 0;
    std::string text;
    std::vector<De> seq;
};

bool de_parse(const uint8_t*& p, const uint8_t* end, De& out, int depth)
{
    if (p >= end || depth > 8)
        return false;
    uint8_t h = *p++;
    out.type = h >> 3;
    int si = h & 7;
    size_t len = 0;
    if (out.type == 0) {
        len = 0;
    } else if (si < 5) {
        len = size_t(1) << si;
    } else {
        size_t k = size_t(1) << (si - 5);
        if (size_t(end - p) < k)
            return false;
        for (size_t i = 0; i < k; i++)
            len = len << 8 | *p++;
    }
    if (size_t(end - p) < len)
        return false;
    const uint8_t* e = p + len;
    if (out.type == 6 || out.type == 7) {
        while (p < e) {
            De c;
            if (!de_parse(p, e, c, depth + 1))
                return false;
            out.seq.push_back(c);
        }
        return true;
    }
    if (out.type == 4 || out.type == 8)
        out.text.assign((const char*)p, len);
    else if (out.type == 3 && len == 16)
        out.u = uint64_t(p[2]) << 8 | p[3];
    else
        for (size_t i = 0; i < len && i < 8; i++)
            out.u = out.u << 8 | p[i];
    p = e;
    return true;
}

std::map<uint16_t, De> attrs(const De& rec)
{
    std::map<uint16_t, De> m;
    for (size_t i = 0; i + 1 < rec.seq.size(); i += 2)
        m[uint16_t(rec.seq[i].u)] = rec.seq[i + 1];
    return m;
}

void show_record(const char* what, std::map<uint16_t, De>& a, uint16_t& psm)
{
    uint64_t version = 0, features = a.count(0x0311) ? a[0x0311].u : 0;
    if (a.count(0x0009) && !a[0x0009].seq.empty() && a[0x0009].seq[0].seq.size() > 1)
        version = a[0x0009].seq[0].seq[1].u;
    psm = 0;
    std::string lists;
    if (a.count(0x000D))
        for (auto& stack : a[0x000D].seq) {
            std::string s;
            for (auto& d : stack.seq) {
                if (d.seq.empty())
                    continue;
                char b[32];
                snprintf(b, sizeof b, "%s0x%04llx", s.empty() ? "" : "/", (unsigned long long)d.seq[0].u);
                s += b;
                if (d.seq.size() > 1) {
                    snprintf(b, sizeof b, ":0x%04llx", (unsigned long long)d.seq[1].u);
                    s += b;
                }
            }
            lists += " [" + s + "]";
            if (stack.seq.size() > 1 && stack.seq[0].seq.size() > 1 && stack.seq[0].seq[0].u == 0x0100 &&
                !stack.seq[1].seq.empty() && stack.seq[1].seq[0].u == 0x0008)
                psm = uint16_t(stack.seq[0].seq[1].u);
        }
    say("%s version 0x%04llx features 0x%04llx additional%s obex psm 0x%04x", what, (unsigned long long)version,
        (unsigned long long)features, lists.c_str(), psm);
}

bool is_tg(std::map<uint16_t, De>& a)
{
    if (!a.count(0x0001))
        return false;
    for (auto& u : a[0x0001].seq)
        if (u.u == 0x110C)
            return true;
    return false;
}

std::vector<std::vector<uint8_t>> stored_records(const std::string& dev, std::string& err)
{
    std::vector<std::vector<uint8_t>> out;
    DBusError e;
    dbus_error_init(&e);
    DBusConnection* c = dbus_connection_open_private(bus_address().c_str(), &e);
    if (!c || !dbus_bus_register(c, &e)) {
        err = e.message ? e.message : "no bus";
        dbus_error_free(&e);
        if (c) {
            dbus_connection_close(c);
            dbus_connection_unref(c);
        }
        return out;
    }
    DBusMessage* m = dbus_message_new_method_call("org.bluez", dev.c_str(), "org.bluez.Device1", "GetServiceRecords");
    DBusMessage* r = dbus_connection_send_with_reply_and_block(c, m, 5000, &e);
    dbus_message_unref(m);
    if (!r) {
        err = e.name ? e.name : "error";
        dbus_error_free(&e);
    } else {
        DBusMessageIter it, a, b;
        if (dbus_message_iter_init(r, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &a);
            while (dbus_message_iter_get_arg_type(&a) == DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&a, &b);
                const uint8_t* p = nullptr;
                int n = 0;
                dbus_message_iter_get_fixed_array(&b, &p, &n);
                out.emplace_back(p, p + n);
                dbus_message_iter_next(&a);
            }
        }
        dbus_message_unref(r);
    }
    dbus_connection_close(c);
    dbus_connection_unref(c);
    return out;
}

int sdp(const std::string& addr)
{
    bool acl = bt_acl_up(addr);
    say("acl %s", acl ? "up" : "none");
    uint16_t live = 0, stored = 0;
    int records = 0;
    if (acl) {
        L2capInfo li;
        int64_t c0 = now_ms();
        int fd = bt_l2cap_connect(addr, 1, false, 5000, li);
        say("sdp connect %lld ms error [%s] imtu %u omtu %u", (long long)(now_ms() - c0),
            li.error ? strerror(li.error) : "", li.imtu, li.omtu);
        std::vector<uint8_t> all, cont = {0};
        bool ok = fd >= 0;
        for (int round = 0; ok && round < 32; round++) {
            std::vector<uint8_t> q = {0x06, 0x00, uint8_t(round + 1), 0, 0, 0x35, 0x03, 0x19, 0x11, 0x0C, 0xFF, 0xFF,
                                      0x35, 0x09, 0x09, 0x00, 0x09, 0x09, 0x00, 0x0D, 0x09, 0x03, 0x11};
            q.insert(q.end(), cont.begin(), cont.end());
            q[3] = uint8_t((q.size() - 5) >> 8);
            q[4] = uint8_t(q.size() - 5);
            if (send(fd, q.data(), q.size(), MSG_NOSIGNAL) != ssize_t(q.size())) {
                ok = false;
                break;
            }
            pollfd pf = {fd, POLLIN, 0};
            uint8_t buf[4096];
            ssize_t n = poll(&pf, 1, 5000) == 1 ? recv(fd, buf, sizeof buf, 0) : -1;
            if (n < 7 || buf[0] != 0x07) {
                say("sdp reply %zd bytes pdu 0x%02x", n, n > 0 ? buf[0] : 0);
                ok = false;
                break;
            }
            size_t count = size_t(buf[5] << 8 | buf[6]);
            if (7 + count + 1 > size_t(n) || 7 + count + 1 + buf[7 + count] > size_t(n)) {
                ok = false;
                break;
            }
            all.insert(all.end(), buf + 7, buf + 7 + count);
            uint8_t cl = buf[7 + count];
            cont.assign(buf + 7 + count, buf + 7 + count + 1 + cl);
            if (!cl)
                break;
        }
        if (fd >= 0)
            close(fd);
        const uint8_t* p = all.data();
        De top;
        if (ok && de_parse(p, all.data() + all.size(), top, 0)) {
            for (auto& rec : top.seq) {
                auto a = attrs(rec);
                uint16_t psm = 0;
                show_record("live", a, psm);
                records++;
                if (psm && !live)
                    live = psm;
            }
        } else {
            say("sdp failed, %zu bytes", all.size());
        }
    }
    std::string err;
    auto recs = stored_records(dev_path(addr), err);
    say("stored records %zu error [%s]", recs.size(), err.c_str());
    for (auto& r : recs) {
        const uint8_t* p = r.data();
        De rec;
        if (!de_parse(p, r.data() + r.size(), rec, 0))
            continue;
        auto a = attrs(rec);
        if (!is_tg(a))
            continue;
        uint16_t psm = 0;
        show_record("stored", a, psm);
        if (psm && !stored)
            stored = psm;
    }
    printf("RESULT sdp live_records %d live psm 0x%04x stored psm 0x%04x\n", records, live, stored);
    return 0;
}

}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    t0 = now_ms();
    std::string mode = argc > 2 ? argv[1] : "";
    if (mode == "art" && (argc == 5 || argc == 6))
        return art(argv[2], argc == 6 ? uint16_t(strtol(argv[3], nullptr, 0)) : 0, atoi(argv[argc - 2]),
                   argv[argc - 1]);
    if (mode == "first" && (argc == 5 || argc == 6))
        return first(argv[2], atoi(argv[3]), argv[4], argc == 6 ? argv[5] : "prn");
    if (mode == "sdp" && argc == 3)
        return sdp(argv[2]);
    if (mode == "drop" && (argc == 4 || argc == 5))
        return drop(argv[2], uint16_t(strtol(argv[3], nullptr, 0)), argc == 5 ? argv[4] : "");
    fprintf(stderr, "usage: funeos-bipcheck art ADDR [PSM] SECONDS OUTDIR | first ADDR SECONDS OUTDIR [STEPS] | sdp ADDR | drop ADDR PSM [HANDLE]\n");
    return 2;
}
