#include "fastboot.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "unit.h"

namespace fd::inst {

namespace {

int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool hex8(const std::string& s, uint32_t& out)
{
    if (s.size() != 8)
        return false;
    uint32_t v = 0;
    for (char c : s) {
        int d = hex_digit(c);
        if (d < 0)
            return false;
        v = v << 4 | (uint32_t)d;
    }
    out = v;
    return true;
}

unsigned left_ms(uint64_t end, uint64_t now)
{
    return (unsigned)std::min<uint64_t>(end > now ? end - now : 1, 0x7fffffff);
}

const char* probe_name(FbProbe p)
{
    switch (p) {
    case FbProbe::Ours:
        return "ours";
    case FbProbe::Other:
        return "another board";
    case FbProbe::Desync:
        return "out of step";
    case FbProbe::Silent:
        break;
    }
    return "silent";
}

}

const FbLoader kFbA105 = {"a105", "0x19000000", true, false, false},
               kFbM500 = {"m500", m500_guess::kDownloadMin, false, true, true};

const char* fb_status_name(FbStatus s)
{
    switch (s) {
    case FbStatus::Okay:
        return "OKAY";
    case FbStatus::Fail:
        return "FAIL";
    case FbStatus::Data:
        return "DATA";
    case FbStatus::Timeout:
        return "no reply";
    case FbStatus::OutTimeout:
        return "write timeout";
    case FbStatus::Bad:
        return "bad reply";
    case FbStatus::Usb:
        break;
    }
    return "usb error";
}

std::string fb_reply_text(const FbReply& r)
{
    std::string s = fb_status_name(r.status);
    if (r.status == FbStatus::Usb)
        s += std::string(" ") + usb_error_name(r.usb);
    if (!r.text.empty())
        s += " " + r.text;
    return s;
}

std::string fb_what(const std::string& cmd, const std::string& part)
{
    auto starts = [&](const std::string& p) { return cmd.rfind(p, 0) == 0; };
    if (cmd == "getvar:unlocked")
        return "the lock state read";
    if (cmd == "getvar:current-slot")
        return "the active slot read";
    for (const char* p : {"getvar:slot-successful:", "getvar:slot-unbootable:", "getvar:slot-retry-count:"})
        if (starts(p))
            return "the boot state read of slot " + cmd.substr(strlen(p));
    if (cmd == "getvar:partition-size:all")
        return "the disk size read";
    if (starts("getvar:partition-size:"))
        return "the size read of " + cmd.substr(22);
    if (cmd == "flashing get_unlock_ability")
        return "the unlock permission read";
    if (starts("set_active:"))
        return "the switch to slot " + cmd.substr(11);
    if (starts("download:"))
        return "the transfer of " + part;
    if (starts("flash:"))
        return "the write of " + cmd.substr(6);
    if (cmd == "oem unlock")
        return "the unlock";
    if (cmd == "flashing lock")
        return "the lock";
    if (starts("erase:"))
        return "the erase of " + cmd.substr(6);
    return "'" + cmd + "'";
}

int fb_ability(const FbReply& r)
{
    if (!r.ok() || r.info.empty() || r.info.back().empty())
        return -1;
    char c = r.info.back().back();
    return c == '1' ? 1 : c == '0' ? 0 : -1;
}

bool fb_number(const std::string& text, uint64_t& out)
{
    if (text.empty())
        return false;
    bool hex = text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    uint64_t v = 0;
    for (size_t i = hex ? 2 : 0; i < text.size(); i++) {
        char c = text[i];
        int d = hex ? hex_digit(c) : c >= '0' && c <= '9' ? c - '0' : -1;
        if (d < 0 || v > (UINT64_MAX >> 4))
            return false;
        v = v * (hex ? 16 : 10) + (uint64_t)d;
    }
    out = v;
    return true;
}

uint64_t fb_flash_ms(size_t n) { return 30000 + (uint64_t)n / 1000; }

UsbError Fastboot::open(const UsbDevice& d, bool busy_unlock, const std::string& want_serial, const FbLoader& loader,
                        uint64_t flush_max)
{
    close();
    loader_ = &loader;
    max_ = 0;
    open_step_ = "the fastboot download size";
    if (!fb_number(loader.download_max, max_))
        return UsbError::Other;
    flush_ = loader.serial_probe ? max_ : flush_max;
    open_step_ = "the fastboot interface lookup";
    const UsbIface* f = d.iface(0xff, 0x42, 0x03);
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
        log_.say("fastboot open %s: %s", d.id.c_str(), usb_error_name(e));
        return e;
    }
    id_ = d.id;
    in_ = f->ep_in;
    out_ = f->ep_out;
    busy_ = busy_unlock;
    open_ = true;
    tainted_ = false;
    fault_ = FbFault();
    probed_ = false;
    clean_ = false;
    serial_.clear();
    probe_text_.clear();
    probe_ = FbProbe::Silent;
    log_.say("fastboot open %s serial %s%s", d.id.c_str(), d.serial.c_str(), busy_unlock ? ", unlock running" : "");
    if (busy_unlock)
        return UsbError::Ok;
    int drained = drain();
    probe_ = check(d, want_serial, e);
    probed_ = true;
    clean_ = clean_ && drained == 0 && probe_ == FbProbe::Ours;
    log_.say("fastboot probe %s: %s", probe_name(probe_), probe_text_.c_str());
    if (e != UsbError::Ok)
        close();
    return e;
}

FbProbe Fastboot::check(const UsbDevice& d, const std::string& want, UsbError& e)
{
    bool by_serial = d.serial.empty() && loader_->serial_probe;
    bool bound = flush_ > 0 && !by_serial && !want.empty() && lower(d.serial) == lower(want);
    std::string cmd = by_serial ? "getvar:serialno" : "getvar:max-download-size";
    bool resent = false, flushed = false;
    e = UsbError::Ok;
    for (;;) {
        FbReply r = send(cmd, kFbGetvarMs);
        clean_ = !resent && !flushed;
        probe_text_ = cmd + " " + fb_reply_text(r);
        if (r.status == FbStatus::Usb) {
            e = r.usb;
            open_step_ = "the fastboot probe " + cmd;
            return FbProbe::Silent;
        }
        if (r.status == FbStatus::Timeout && bound && !flushed) {
            flushed = true;
            if (!flush())
                return FbProbe::Silent;
            continue;
        }
        if (r.status == FbStatus::Timeout)
            return flushed ? FbProbe::Desync : FbProbe::Silent;
        if (r.status == FbStatus::OutTimeout)
            return FbProbe::Silent;
        if (by_serial && r.ok() && !r.text.empty()) {
            serial_ = r.text;
            return want.empty() || lower(r.text) == lower(want) ? FbProbe::Ours : FbProbe::Other;
        }
        if (by_serial && r.status == FbStatus::Fail && resent)
            return FbProbe::Other;
        uint64_t size = 0;
        bool fits = loader_->at_least && fb_number(r.text, size) && size >= max_;
        if (!by_serial && r.ok() && (fits || r.text == loader_->download_max)) {
            max_ = std::max(max_, size);
            return FbProbe::Ours;
        }
        if (resent)
            return bound ? FbProbe::Desync : FbProbe::Silent;
        resent = true;
        drain();
    }
}

FbProbe Fastboot::identify(const std::string& want)
{
    FbReply r = command("getvar:serialno", kFbGetvarMs);
    probe_text_ = "getvar:serialno " + fb_reply_text(r);
    if (r.ok() && !r.text.empty()) {
        serial_ = r.text;
        return lower(r.text) == lower(want) ? FbProbe::Ours : FbProbe::Other;
    }
    return r.ok() || r.status == FbStatus::Fail ? FbProbe::Other : FbProbe::Silent;
}

void Fastboot::close()
{
    if (open_)
        t_.close();
    open_ = false;
}

FbReply Fastboot::reply(uint64_t timeout_ms)
{
    FbReply r;
    uint64_t end = c_.now_ms() + timeout_ms;
    for (;;) {
        uint64_t now = c_.now_ms();
        if (now >= end) {
            r.status = FbStatus::Timeout;
            return r;
        }
        uint8_t buf[kFbPacketMax];
        size_t got = 0;
        UsbError e = t_.bulk_in(in_, buf, sizeof buf, got, left_ms(end, now));
        if (e == UsbError::Timeout) {
            r.status = FbStatus::Timeout;
            return r;
        }
        if (e != UsbError::Ok) {
            r.status = FbStatus::Usb;
            r.usb = e;
            return r;
        }
        if (got < 4) {
            r.status = FbStatus::Bad;
            r.text = "short reply";
            return r;
        }
        std::string head((const char*)buf, 4), rest((const char*)buf + 4, got - 4);
        rest.erase(rest.find_last_not_of('\0') + 1);
        if (head == "INFO") {
            log_.line("fastboot < INFO " + rest);
            r.info.push_back(rest);
            continue;
        }
        r.text = rest;
        if (head == "OKAY") {
            r.status = FbStatus::Okay;
        } else if (head == "FAIL") {
            r.status = FbStatus::Fail;
        } else if (head == "DATA" && hex8(rest.substr(0, 8), r.data)) {
            r.status = FbStatus::Data;
        } else {
            r.status = FbStatus::Bad;
            r.text.assign((const char*)buf, got);
        }
        return r;
    }
}

FbReply Fastboot::command(const std::string& cmd, uint64_t timeout_ms)
{
    if (!open_ || !tainted())
        return send(cmd, timeout_ms);
    FbReply r;
    r.status = busy_ ? FbStatus::Timeout : fault_.status;
    r.usb = busy_ ? UsbError::Ok : fault_.usb;
    if (r.status == FbStatus::Timeout)
        log_.line("fastboot: " + cmd + " not sent, an earlier reply is missing");
    else
        log_.line("fastboot: " + cmd + " not sent, " + fault_.cmd + " failed: " + fb_reply_text(r));
    return r;
}

void Fastboot::keep(const FbReply& r, const std::string& cmd, uint64_t wait_ms, size_t sent, size_t size)
{
    bool failed = r.status == FbStatus::Timeout || r.status == FbStatus::OutTimeout || r.status == FbStatus::Usb;
    if (!probed_ || busy_ || !failed || r.usb == UsbError::NoDevice || fault_.status != FbStatus::Okay)
        return;
    fault_.status = r.status;
    fault_.usb = r.usb;
    fault_.cmd = cmd;
    fault_.wait_ms = wait_ms;
    fault_.sent = sent;
    fault_.size = size;
}

FbReply Fastboot::send(const std::string& cmd, uint64_t timeout_ms)
{
    FbReply r;
    if (!open_ || cmd.empty() || cmd.size() > kFbCommandMax) {
        r.status = FbStatus::Bad;
        r.text = open_ ? "command length" : "not open";
        return r;
    }
    log_.line("fastboot > " + cmd);
    UsbError e = t_.bulk_out(out_, cmd.data(), cmd.size(), kFbCommandMs);
    if (e != UsbError::Ok) {
        r.status = e == UsbError::Timeout ? FbStatus::OutTimeout : FbStatus::Usb;
        r.usb = e;
        keep(r, cmd, kFbCommandMs);
        log_.line("fastboot < " + fb_reply_text(r));
        return r;
    }
    r = reply(timeout_ms);
    if (r.status == FbStatus::Timeout)
        tainted_ = true;
    keep(r, cmd, timeout_ms);
    log_.line("fastboot < " + fb_reply_text(r));
    return r;
}

FbReply Fastboot::getvar(const std::string& name) { return command("getvar:" + name, kFbGetvarMs); }

FbReply Fastboot::download(const uint8_t* data, size_t n)
{
    if (open_ && loader_->stay_awake)
        t_.stay_awake();
    FbReply r = transfer(data, n);
    t_.rest();
    return r;
}

FbReply Fastboot::transfer(const uint8_t* data, size_t n)
{
    FbReply r;
    if (n == 0 || n > max_ || n > UINT32_MAX) {
        r.status = FbStatus::Bad;
        r.text = "download size";
        return r;
    }
    char cmd[32];
    snprintf(cmd, sizeof cmd, "download:%08x", (unsigned)n);
    r = command(cmd, kFbGetvarMs);
    if (r.status != FbStatus::Data) {
        if (r.status == FbStatus::Okay) {
            r.status = FbStatus::Bad;
            r.text = "no DATA";
        }
        return r;
    }
    if (r.data != n) {
        r.status = FbStatus::Bad;
        r.text = "DATA for another size";
        return r;
    }
    for (size_t at = 0; at < n;) {
        size_t take = std::min(kFbChunk, n - at);
        UsbError e = t_.bulk_out(out_, data + at, take, kFbChunkMs);
        if (e != UsbError::Ok) {
            r = FbReply();
            r.status = e == UsbError::Timeout ? FbStatus::OutTimeout : FbStatus::Usb;
            r.usb = e;
            r.after_data = true;
            keep(r, cmd, kFbChunkMs, at, n);
            log_.line("fastboot data: " + fb_reply_text(r));
            return r;
        }
        at += take;
    }
    r = reply(fb_flash_ms(n));
    r.after_data = true;
    if (r.status == FbStatus::Timeout)
        tainted_ = true;
    keep(r, cmd, fb_flash_ms(n), n, n);
    log_.line("fastboot data " + std::to_string(n) + " bytes < " + fb_reply_text(r));
    return r;
}

FbReply Fastboot::flash(const std::string& part, const uint8_t* data, size_t n)
{
    FbReply r = download(data, n);
    if (!r.ok())
        return r;
    return command("flash:" + part, fb_flash_ms(n));
}

FbReply Fastboot::set_active(const std::string& slot) { return command("set_active:" + slot, kFbGetvarMs); }

FbReply Fastboot::erase(const std::string& part) { return command("erase:" + part, kFbEraseMs); }

FbReply Fastboot::reboot() { return send("reboot", kFbGetvarMs); }

FbReply Fastboot::oem_unlock() { return command("oem unlock", kFbUnlockMs); }

FbReply Fastboot::flashing_lock() { return command("flashing lock", kFbUnlockMs); }

FbReply Fastboot::unlock_ability() { return command("flashing get_unlock_ability", kFbGetvarMs); }

int Fastboot::drain()
{
    int n = 0;
    while (open_ && n < 64) {
        uint8_t buf[kFbPacketMax];
        size_t got = 0;
        if (t_.bulk_in(in_, buf, sizeof buf, got, kFbDrainMs) != UsbError::Ok)
            break;
        log_.line("fastboot drained " + std::string((const char*)buf, std::min<size_t>(got, sizeof buf)));
        n++;
    }
    return n;
}

bool Fastboot::flush()
{
    log_.line("fastboot flush: zeros until a reply");
    std::string zero(kFbChunk, '\0');
    uint64_t sent = 0;
    int writes = 0;
    bool replied = false;
    std::string end;
    while (!replied && sent < flush_ + kFbChunk) {
        UsbError e = t_.bulk_out(out_, zero.data(), zero.size(), kFbFlushMs);
        writes++;
        if (e != UsbError::Ok) {
            log_.say("fastboot flush: write %d: %s", writes, usb_error_name(e));
            return false;
        }
        sent += zero.size();
        uint8_t buf[kFbPacketMax];
        size_t got = 0;
        replied = t_.bulk_in(in_, buf, sizeof buf, got, kFbFlushReadMs) == UsbError::Ok;
        if (replied)
            end.assign((const char*)buf, got);
    }
    if (!replied) {
        log_.say("fastboot flush: no reply in %d writes", writes);
        return false;
    }
    uint8_t z = 0;
    UsbError e = t_.bulk_out(out_, &z, 1, kFbCommandMs);
    drain();
    tainted_ = false;
    fault_ = FbFault();
    log_.say("fastboot flush: %d writes, ended by %s, closing byte %s", writes, end.c_str(), usb_error_name(e));
    return e == UsbError::Ok;
}

}
