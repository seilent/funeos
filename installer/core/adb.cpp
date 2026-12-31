#include "adb.h"

#include <algorithm>

#include "unit.h"

namespace fd::inst {

namespace {

constexpr size_t kSyncHead = 8, kDentSize = 20, kSyncPathMax = 1024;
constexpr uint64_t kSliceMs = 1000;
constexpr unsigned kRestMs = 20;

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void put_le32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        s += (char)(uint8_t)(v >> (8 * i));
}

std::string cmd_name(uint32_t c)
{
    std::string s;
    for (int i = 0; i < 4; i++)
        s += (char)(c >> (8 * i));
    return s;
}

}

uint32_t adb_sum(const std::string& data)
{
    uint32_t s = 0;
    for (unsigned char c : data)
        s += c;
    return s;
}

std::string adb_header(const AdbMsg& m)
{
    std::string h;
    put_le32(h, m.cmd);
    put_le32(h, m.arg0);
    put_le32(h, m.arg1);
    put_le32(h, (uint32_t)m.data.size());
    put_le32(h, adb_sum(m.data));
    put_le32(h, m.cmd ^ 0xffffffffu);
    return h;
}

bool adb_parse_header(const uint8_t* h, AdbMsg& m, uint32_t& len, uint32_t& sum)
{
    m = AdbMsg();
    m.cmd = le32(h);
    m.arg0 = le32(h + 4);
    m.arg1 = le32(h + 8);
    len = le32(h + 12);
    sum = le32(h + 16);
    return le32(h + 20) == (m.cmd ^ 0xffffffffu);
}

std::string adb_wrap(const std::string& cmd) { return "{ " + cmd + "; } 2>/dev/null; echo \"rc=$?\""; }

bool adb_unwrap(const std::string& text, std::string& out, int& rc)
{
    if (text.empty() || text.back() != '\n')
        return false;
    size_t at = text.rfind("rc=", text.size() - 1);
    if (at == std::string::npos || at + 3 >= text.size() - 1 || text.size() - 1 - (at + 3) > 3)
        return false;
    int v = 0;
    for (size_t i = at + 3; i < text.size() - 1; i++) {
        if (text[i] < '0' || text[i] > '9')
            return false;
        v = v * 10 + (text[i] - '0');
    }
    rc = v;
    out = text.substr(0, at);
    return true;
}

bool Adb::fail(const std::string& why)
{
    err_ = why;
    log_.line("adb: " + why);
    return false;
}

UsbError Adb::open(const UsbDevice& d)
{
    close();
    open_step_ = "the adb interface lookup";
    const UsbIface* f = d.iface(0xff, 0x42, 0x01);
    if (!f || !f->ep_in || !f->ep_out)
        return UsbError::NotFound;
    open_step_ = "the USB open";
    UsbError e = t_.open(d.id);
    if (e == UsbError::Ok) {
        open_step_ = "the interface claim";
        e = t_.claim(f->number);
    }
    if (e != UsbError::Ok) {
        t_.close();
        log_.say("adb open %s: %s", d.id.c_str(), usb_error_name(e));
        return e;
    }
    in_ = f->ep_in;
    out_ = f->ep_out;
    open_ = true;
    version_ = 0;
    maxdata_ = 4096;
    stream_ = false;
    Board board = unit_board(unit_kind(d));
    if (board == Board::M500)
        t_.stay_awake();
    if (board == Board::DX160 || board == Board::M500) {
        uint8_t b[kAdbTextMax];
        size_t got = 1, rest = 0;
        while (got && rest < kAdbPayloadMax && t_.bulk_in(in_, b, sizeof b, got, kRestMs) == UsbError::Ok)
            rest += got;
        if (rest)
            log_.say("adb %u bytes of an earlier connection dropped", (unsigned)rest);
    }
    log_.say("adb open %s %04x:%04x serial %s", d.id.c_str(), d.vid, d.pid, d.serial.c_str());
    return UsbError::Ok;
}

void Adb::close()
{
    if (open_)
        t_.close();
    open_ = false;
    stream_ = false;
}

bool Adb::put(const AdbMsg& m)
{
    if (!open_)
        return fail("not open");
    std::string h = adb_header(m);
    UsbError e = t_.bulk_out(out_, h.data(), h.size(), (unsigned)kAdbMsgMs);
    if (e == UsbError::Ok && !m.data.empty())
        e = t_.bulk_out(out_, m.data.data(), m.data.size(), (unsigned)kAdbMsgMs);
    return e == UsbError::Ok || fail(std::string("write ") + cmd_name(m.cmd) + ": " + usb_error_name(e));
}

bool Adb::get(AdbMsg& m, uint64_t timeout_ms)
{
    timed_out_ = false;
    if (!open_)
        return fail("not open");
    uint8_t h[kAdbHeader];
    size_t got = 0;
    UsbError e = t_.bulk_in(in_, h, sizeof h, got, (unsigned)std::max<uint64_t>(1, std::min<uint64_t>(timeout_ms, 0x7fffffff)));
    if (e == UsbError::Timeout && got == kAdbHeader)
        e = UsbError::Ok;
    if (e == UsbError::Timeout) {
        timed_out_ = true;
        err_ = "no answer";
        return false;
    }
    if (e != UsbError::Ok)
        return fail(std::string("read: ") + usb_error_name(e));
    uint32_t len = 0, sum = 0;
    if (got != kAdbHeader || !adb_parse_header(h, m, len, sum))
        return fail("bad header");
    if (len > kAdbPayloadMax)
        return fail("payload of " + std::to_string(len) + " bytes");
    if (len > 0) {
        m.data.resize(len);
        e = t_.bulk_in(in_, &m.data[0], len, got, (unsigned)kAdbMsgMs);
        if (e != UsbError::Ok || got != len)
            return fail(std::string("read payload: ") + usb_error_name(e));
    }
    bool check = version_ ? version_ < kAdbVersion : sum != 0;
    if (check && adb_sum(m.data) != sum)
        return fail("checksum of " + cmd_name(m.cmd));
    return true;
}

AdbState Adb::connected(const AdbMsg& m)
{
    version_ = m.arg0;
    maxdata_ = std::min<uint32_t>(m.arg1 ? m.arg1 : 4096, kAdbHostMax);
    banner_ = m.data;
    while (!banner_.empty() && banner_.back() == '\0')
        banner_.pop_back();
    log_.say("adb connected, version %08x, maxdata %u, %s", version_, maxdata_, banner_.c_str());
    return AdbState::Connected;
}

AdbState Adb::connect(const AdbKey* key, uint64_t timeout_ms)
{
    signed_ = false;
    restarted_ = false;
    version_ = 0;
    AdbMsg c;
    c.cmd = kAdbCnxn;
    c.arg0 = kAdbVersion;
    c.arg1 = kAdbHostMax;
    c.data = std::string("host::", 7);
    if (!put(c))
        return AdbState::Failed;
    uint64_t end = c_.now_ms() + timeout_ms;
    for (;;) {
        uint64_t now = c_.now_ms();
        AdbMsg m;
        if (now >= end) {
            fail("no CNXN in " + std::to_string(timeout_ms) + " ms");
            return AdbState::Failed;
        }
        if (!get(m, end - now))
            return AdbState::Failed;
        if (m.cmd == kAdbCnxn)
            return connected(m);
        if (m.cmd != kAdbAuth || m.arg0 != kAuthToken)
            continue;
        if (!key || !key->ready()) {
            fail("the unit wants a key");
            return AdbState::Failed;
        }
        AdbMsg a;
        a.cmd = kAdbAuth;
        if (!signed_) {
            a.arg0 = kAuthSignature;
            a.data = key->sign((const uint8_t*)m.data.data(), m.data.size());
            if (a.data.empty()) {
                fail("token of " + std::to_string(m.data.size()) + " bytes not signed");
                return AdbState::Failed;
            }
            signed_ = true;
            log_.line("adb > AUTH signature");
            if (!put(a))
                return AdbState::Failed;
            continue;
        }
        a.arg0 = kAuthKey;
        a.data = key->public_text(adb_key_name());
        a.data += '\0';
        log_.line("adb > AUTH public key " + key->fingerprint());
        return put(a) ? AdbState::NeedAllow : AdbState::Failed;
    }
}

AdbState Adb::wait_allow(uint64_t timeout_ms)
{
    uint64_t end = c_.now_ms() + timeout_ms;
    for (;;) {
        uint64_t now = c_.now_ms();
        AdbMsg m;
        if (now >= end)
            return AdbState::NeedAllow;
        if (!get(m, end - now))
            return timed_out_ ? AdbState::NeedAllow : AdbState::Failed;
        if (m.cmd == kAdbCnxn)
            return connected(m);
    }
}

bool Adb::stream_open(const std::string& service)
{
    if (stream_)
        stream_close();
    if (service.size() + 1 > maxdata_)
        return fail("a service of " + std::to_string(service.size() + 1) + " bytes, the unit takes " +
                    std::to_string(maxdata_));
    local_ = next_++;
    remote_ = 0;
    rx_.clear();
    closed_ = false;
    AdbMsg o;
    o.cmd = kAdbOpen;
    o.arg0 = local_;
    o.data = service;
    o.data += '\0';
    if (!put(o))
        return false;
    uint64_t end = c_.now_ms() + kAdbMsgMs;
    for (;;) {
        AdbMsg m;
        uint64_t now = c_.now_ms();
        if (now >= end || !get(m, end - now))
            return fail("no answer to " + service);
        if (m.cmd == kAdbCnxn) {
            restarted_ = true;
            return fail("adb restarted on the unit");
        }
        if (m.arg1 != local_)
            continue;
        if (m.cmd == kAdbOkay) {
            remote_ = m.arg0;
            stream_ = true;
            return true;
        }
        if (m.cmd == kAdbClse)
            return fail("refused: " + service);
    }
}

bool Adb::pump(uint64_t timeout_ms)
{
    AdbMsg m;
    if (!get(m, timeout_ms))
        return false;
    if (m.cmd == kAdbCnxn) {
        restarted_ = true;
        return fail("adb restarted on the unit");
    }
    if (m.arg1 != local_)
        return true;
    if (m.cmd == kAdbWrte) {
        if (rx_.size() >= kSyncDataMax)
            return fail("over " + std::to_string(kSyncDataMax) + " unread bytes from the player");
        rx_ += m.data;
        AdbMsg ok;
        ok.cmd = kAdbOkay;
        ok.arg0 = local_;
        ok.arg1 = remote_;
        return closed_ || put(ok);
    }
    if (m.cmd == kAdbOkay)
        acked_ = true;
    else if (m.cmd == kAdbClse)
        closed_ = true;
    return true;
}

bool Adb::pump_until(uint64_t end, const Stop& stop)
{
    for (;;) {
        uint64_t now = c_.now_ms();
        if (now >= end) {
            timed_out_ = true;
            err_ = "no answer";
            return false;
        }
        if (!stop)
            return pump(end - now);
        if (stop())
            return true;
        if (pump(std::min(end - now, kSliceMs)))
            return true;
        if (!timed_out_)
            return false;
    }
}

bool Adb::stream_write(const std::string& data)
{
    size_t cap = std::max<size_t>(maxdata_, 1);
    uint64_t end = c_.now_ms() + kAdbMsgMs;
    for (size_t at = 0; at < data.size();) {
        if (closed_)
            return fail("stream closed by the unit");
        AdbMsg w;
        w.cmd = kAdbWrte;
        w.arg0 = local_;
        w.arg1 = remote_;
        w.data = data.substr(at, cap);
        acked_ = false;
        if (!put(w))
            return false;
        while (!acked_) {
            if (closed_)
                return fail("stream closed by the unit");
            if (!pump_until(end))
                return false;
        }
        end = c_.now_ms() + kAdbMsgMs;
        at += w.data.size();
    }
    return true;
}

bool Adb::stream_read(std::string& out, size_t n, const Stop& stop)
{
    uint64_t end = c_.now_ms() + kAdbMsgMs;
    while (rx_.size() < n) {
        if (closed_)
            return fail("stream closed by the unit");
        if (stop && stop())
            return fail("cancelled");
        if (!pump_until(end, stop))
            return false;
    }
    out = rx_.substr(0, n);
    rx_.erase(0, n);
    return true;
}

void Adb::stream_close()
{
    rx_.clear();
    if (!stream_)
        return;
    stream_ = false;
    if (closed_)
        return;
    AdbMsg c;
    c.cmd = kAdbClse;
    c.arg0 = local_;
    c.arg1 = remote_;
    if (!put(c))
        return;
    uint64_t end = c_.now_ms() + kAdbCloseMs;
    for (;;) {
        uint64_t now = c_.now_ms();
        if (closed_ || now >= end || !pump(end - now))
            break;
        rx_.clear();
    }
    closed_ = true;
}

bool Adb::exec(const std::string& cmd, const Sink& sink, uint64_t idle_ms, const std::string& refused,
               uint64_t limit_ms, const Stop& stop)
{
    log_.line("adb > exec:" + cmd);
    if (!stream_open("exec:" + cmd))
        return false;
    size_t total = 0;
    uint64_t now = c_.now_ms(), idle = now + idle_ms, end = limit_ms ? now + limit_ms : UINT64_MAX;
    for (;;) {
        bool halt = stop && stop();
        if (halt || !rx_.empty()) {
            total += rx_.size();
            bool ok = !halt && sink((const uint8_t*)rx_.data(), rx_.size());
            rx_.clear();
            if (!ok) {
                err_.clear();
                stream_close();
                if (!err_.empty() && !timed_out_)
                    return false;
                return fail(halt               ? "cancelled"
                            : refused.empty() ? "output refused after " + std::to_string(total) + " bytes"
                                              : refused);
            }
            idle = c_.now_ms() + idle_ms;
        }
        if (closed_)
            break;
        uint64_t until = std::min(idle, end);
        if (!pump_until(until, stop)) {
            stream_ = false;
            return timed_out_ && until == end ? fail("the command did not end in " + std::to_string(limit_ms) + " ms")
                                              : false;
        }
    }
    stream_ = false;
    log_.line("adb < exec " + std::to_string(total) + " bytes");
    return true;
}

bool Adb::run(const std::string& cmd, std::string& out, int& rc, uint64_t idle_ms, size_t cap, uint64_t limit_ms,
              const Stop& stop)
{
    std::string text;
    out.clear();
    rc = -1;
    bool ok = exec(adb_wrap(cmd), [&](const uint8_t* p, size_t n) {
        if (n > cap - text.size())
            return false;
        text.append((const char*)p, n);
        return true;
    }, idle_ms, "an answer of over " + std::to_string(cap) + " bytes to " + cmd.substr(0, cmd.find(' ')), limit_ms,
                   stop);
    if (!ok)
        return false;
    if (!adb_unwrap(text, out, rc))
        return fail("no rc line after " + std::to_string(text.size()) + " bytes");
    log_.say("adb < rc=%d", rc);
    return true;
}

bool Adb::once(const char* service)
{
    log_.line(std::string("adb > ") + service);
    bool ok = stream_open(service);
    close();
    return ok;
}

bool Adb::reboot_bootloader() { return once("reboot:bootloader"); }

bool Adb::reboot() { return once("reboot:"); }

std::string Adb::reply(const char* service)
{
    log_.line(std::string("adb > ") + service);
    std::string text;
    bool ok = stream_open(service);
    uint64_t end = c_.now_ms() + kAdbMsgMs;
    while (ok) {
        text.append(rx_, 0, kAdbTextMax + 1 - text.size());
        rx_.clear();
        uint64_t now = c_.now_ms();
        if (text.size() > kAdbTextMax) {
            text.resize(kAdbTextMax);
            ok = fail("a reply of over " + std::to_string(kAdbTextMax) + " bytes to " + service);
        } else if (now >= end) {
            ok = fail("the reply to " + std::string(service) + " did not end in " + std::to_string(kAdbMsgMs) + " ms");
        } else {
            ok = !closed_ && pump(std::min(kAdbCloseMs, end - now));
        }
    }
    stream_ = false;
    log_.line(std::string("adb < ") + service + " " + text);
    return text;
}

std::string Adb::root() { return reply("root:"); }

std::string Adb::unroot() { return reply("unroot:"); }

bool Adb::reboot_loader() { return once("reboot:loader"); }

bool Adb::sync_start()
{
    log_.line("adb > sync:");
    return stream_open("sync:");
}

void Adb::sync_end()
{
    rx_.clear();
    if (stream_ && !closed_)
        sync_put("QUIT", "");
    stream_close();
}

bool Adb::sync_put(const char* id, const std::string& data)
{
    std::string m(id, 4);
    put_le32(m, (uint32_t)data.size());
    m += data;
    return stream_write(m);
}

bool Adb::sync_head(std::string& id, uint32_t& len, const Stop& stop)
{
    std::string h;
    if (!stream_read(h, kSyncHead, stop))
        return false;
    id = h.substr(0, 4);
    len = le32((const uint8_t*)h.data() + 4);
    return true;
}

bool Adb::stat(const std::string& path, SyncStat& st)
{
    st = SyncStat();
    if (!stream_ || path.size() > kSyncPathMax)
        return fail("stat " + path + ": no sync stream");
    std::string r;
    if (!sync_put("STAT", path) || !stream_read(r, 16))
        return false;
    if (r.compare(0, 4, "STAT") != 0)
        return fail("stat " + path + ": reply " + r.substr(0, 4));
    const uint8_t* p = (const uint8_t*)r.data();
    st.mode = le32(p + 4);
    st.size = le32(p + 8);
    st.mtime = le32(p + 12);
    return true;
}

bool Adb::list(const std::string& path, std::vector<SyncEnt>& out, bool* full, const Stop& stop)
{
    out.clear();
    if (full)
        *full = false;
    if (!stream_ || path.size() > kSyncPathMax)
        return fail("list " + path + ": no sync stream");
    if (!sync_put("LIST", path))
        return false;
    for (uint64_t wire = 0;;) {
        std::string d;
        if (!stream_read(d, kDentSize, stop))
            return false;
        const uint8_t* p = (const uint8_t*)d.data();
        if (d.compare(0, 4, "DONE") == 0)
            return true;
        if (d.compare(0, 4, "DENT") != 0)
            return fail("list " + path + ": reply " + d.substr(0, 4));
        uint32_t len = le32(p + 16);
        if (len == 0 || len > kSyncPathMax)
            return fail("list " + path + ": name of " + std::to_string(len) + " bytes");
        wire += kDentSize + len;
        if (wire > kSumsMax) {
            if (full)
                *full = true;
            return fail("list " + path + ": over " + std::to_string(kSumsMax) + " bytes of entries");
        }
        SyncEnt e;
        e.mode = le32(p + 4);
        e.size = le32(p + 8);
        e.mtime = le32(p + 12);
        if (!stream_read(e.name, len, stop))
            return false;
        if (e.name != "." && e.name != "..")
            out.push_back(e);
    }
}

bool Adb::recv(const std::string& path, const Sink& sink, uint64_t limit_ms, const Stop& stop)
{
    if (!stream_ || path.size() > kSyncPathMax)
        return fail("recv " + path + ": no sync stream");
    if (!sync_put("RECV", path))
        return false;
    uint64_t end = limit_ms ? c_.now_ms() + limit_ms : UINT64_MAX;
    for (;;) {
        std::string id, data;
        uint32_t len = 0;
        if (stop && stop())
            return fail("recv " + path + ": cancelled");
        if (c_.now_ms() >= end)
            return fail("recv " + path + ": did not end in " + std::to_string(limit_ms) + " ms");
        if (!sync_head(id, len, stop))
            return false;
        if (id == "DONE")
            return true;
        if (len > kSyncDataMax || (id == "DATA" && len == 0))
            return fail("recv " + path + ": chunk of " + std::to_string(len) + " bytes");
        if (!stream_read(data, len, stop))
            return false;
        if (id == "FAIL")
            return fail("recv " + path + ": " + data);
        if (id != "DATA")
            return fail("recv " + path + ": reply " + id);
        if (!sink((const uint8_t*)data.data(), data.size()))
            return fail("recv " + path + ": output refused");
    }
}

bool Adb::send(const std::string& path, uint32_t mode, uint32_t mtime, const Source& src)
{
    if (!stream_ || path.size() > kSyncPathMax)
        return fail("send " + path + ": no sync stream");
    if (!sync_put("SEND", path + "," + std::to_string(mode)))
        return false;
    for (;;) {
        std::string chunk;
        if (!src(chunk))
            return fail("send " + path + ": source failed");
        if (chunk.empty())
            break;
        for (size_t at = 0; at < chunk.size(); at += kSyncDataMax)
            if (!sync_put("DATA", chunk.substr(at, kSyncDataMax)))
                return false;
    }
    std::string done("DONE", 4);
    put_le32(done, mtime);
    std::string id, msg;
    uint32_t len = 0;
    if (!stream_write(done) || !sync_head(id, len))
        return false;
    if (id == "OKAY")
        return true;
    if (id == "FAIL" && len <= kSyncPathMax && stream_read(msg, len))
        return fail("send " + path + ": " + msg);
    return fail("send " + path + ": reply " + id);
}

bool Adb::send_text(const std::string& path, uint32_t mode, uint32_t mtime, const std::string& data)
{
    bool sent = false;
    return send(path, mode, mtime, [&](std::string& chunk) {
        chunk = sent ? "" : data;
        sent = true;
        return true;
    });
}

}
