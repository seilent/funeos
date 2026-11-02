#include "fastboot.h"

#include <algorithm>
#include <cstdio>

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

}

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

UsbError Fastboot::open(const UsbDevice& d, bool busy_unlock)
{
    close();
    const UsbIface* f = d.iface(0xff, 0x42, 0x03);
    if (!f || !f->ep_in || !f->ep_out)
        return UsbError::NotFound;
    UsbError e = t_.open(d.id);
    if (e == UsbError::Ok)
        e = t_.claim(f->number);
    if (e == UsbError::Ok && !busy_unlock)
        e = t_.set_alt(f->number, 0);
    if (e != UsbError::Ok) {
        t_.close();
        log_.say("fastboot open %s: %s", d.id.c_str(), usb_error_name(e));
        return e;
    }
    iface_ = f->number;
    in_ = f->ep_in;
    out_ = f->ep_out;
    busy_ = busy_unlock;
    open_ = true;
    log_.say("fastboot open %s serial %s%s", d.id.c_str(), d.serial.c_str(), busy_unlock ? ", unlock running" : "");
    return UsbError::Ok;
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
        } else if (head == "DATA" && hex8(rest, r.data)) {
            r.status = FbStatus::Data;
        } else {
            r.status = FbStatus::Bad;
            r.text = "unknown reply " + head;
        }
        return r;
    }
}

FbReply Fastboot::command(const std::string& cmd, uint64_t timeout_ms)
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
        if (e == UsbError::Timeout)
            r.status = FbStatus::Timeout;
        r.usb = e;
        log_.line("fastboot < " + fb_reply_text(r));
        return r;
    }
    r = reply(timeout_ms);
    log_.line("fastboot < " + fb_reply_text(r));
    return r;
}

FbReply Fastboot::getvar(const std::string& name)
{
    FbReply r = command("getvar:" + name, kFbGetvarMs);
    if (r.status != FbStatus::Timeout || busy_)
        return r;
    log_.line("fastboot: no reply, reset and alt setting 0");
    UsbError e = t_.reset();
    if (e == UsbError::Ok)
        e = t_.set_alt(iface_, 0);
    if (e != UsbError::Ok) {
        r.status = FbStatus::Usb;
        r.usb = e;
        return r;
    }
    return command("getvar:" + name, kFbGetvarMs);
}

FbReply Fastboot::download(const uint8_t* data, size_t n)
{
    FbReply r;
    if (n == 0 || n > kFbDownloadMax) {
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
            r.usb = e;
            log_.line("fastboot data: " + fb_reply_text(r));
            return r;
        }
        at += take;
    }
    r = reply(fb_flash_ms(n));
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

FbReply Fastboot::reboot() { return command("reboot", kFbGetvarMs); }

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

}
