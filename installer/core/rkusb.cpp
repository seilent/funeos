#include "rkusb.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "unit.h"

namespace fd::inst {

namespace {

constexpr RkPart kTable[] = {
#define FD_DX160_LAYOUT(n, s, z, g) {n, s, z, g},
#define FD_DX160_IBASSO(f, n, s)
#define FD_DX160_DATA_UUID(u)
#include "dx160.inc"
#undef FD_DX160_LAYOUT
#undef FD_DX160_IBASSO
#undef FD_DX160_DATA_UUID
};
constexpr size_t kTableLen = std::size(kTable);

constexpr uint32_t kCbwSign = 0x43425355, kCswSign = 0x53425355;
constexpr size_t kCbwLen = 31, kCswLen = 13;
constexpr uint8_t kFlagIn = 0x80, kFlagOut = 0x00;
constexpr RkOp kTestReady = {0x00, 0x00, 6, kFlagIn, 0, "TEST_UNIT_READY"};
constexpr RkOp kFlashInfo = {0x1a, 0x00, 6, kFlagIn, 1, "READ_FLASH_INFO"};
constexpr RkOp kReadLba = {0x14, 0x00, 10, kFlagIn, 2, "READ_LBA"};
constexpr RkOp kWriteLba = {0x15, 0x00, 10, kFlagOut, 3, "WRITE_LBA"};
constexpr RkOp kReset = {0xff, 0x01, 6, kFlagOut, 4, "DEVICE_RESET"};
const char* const kWriteNames[] = {"boot", "resource", "backup", "userdata", "misc"};

static_assert(kTestReady.slot == 0 && kFlashInfo.slot == 1 && kReadLba.slot == 2 && kWriteLba.slot == 3 &&
                  kReset.slot == 4 && kRkResidues == 5,
              "rkusb: one residue slot per command template");

constexpr bool same(const char* a, const char* b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

constexpr bool table_ok()
{
    uint64_t end = kRkParm;
    for (size_t i = 0; i < kTableLen; i++) {
        const RkPart& p = kTable[i];
        if (p.start < end || p.grow != (i + 1 == kTableLen) || (p.grow && p.size) || same(p.name, "parameter"))
            return false;
        for (size_t k = 0; k < i; k++)
            if (same(kTable[k].name, p.name))
                return false;
        end = (uint64_t)p.start + p.size;
    }
    return same(kTable[kTableLen - 1].name, "userdata");
}

static_assert(table_ok(), "dx160.inc: the layout rows overlap, repeat a name or do not end in the one userdata row");

void put_le32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

void put_be32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (24 - 8 * i));
}

uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool space(uint8_t c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

RkStatus usb_status(UsbError e)
{
    return e == UsbError::Timeout ? RkStatus::Timeout : e == UsbError::Partial ? RkStatus::Short : RkStatus::Usb;
}

RkStatus csw_form(const uint8_t* b, size_t got, uint32_t tag)
{
    if (got != kCswLen)
        return RkStatus::Short;
    if (le32(b) != kCswSign)
        return RkStatus::Sign;
    if (le32(b + 4) != tag)
        return RkStatus::Tag;
    return b[12] > 1 ? RkStatus::Status : RkStatus::Ok;
}

bool hex_num(const uint8_t* p, size_t n, size_t& at, uint64_t& v)
{
    if (at + 2 > n || p[at] != '0' || p[at + 1] != 'x')
        return false;
    size_t from = at += 2;
    v = 0;
    for (; at < n; at++) {
        uint8_t c = p[at];
        int d = c >= '0' && c <= '9'   ? c - '0'
                : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                       : -1;
        if (d < 0)
            break;
        if (v >> 60)
            return false;
        v = v << 4 | (uint64_t)d;
    }
    return at > from;
}

struct Entry {
    const uint8_t* name = nullptr;
    size_t len = 0;
    uint64_t start = 0, size = 0;
    bool grow = false;
};

bool mtd_entry(const uint8_t* p, size_t n, Entry& e)
{
    size_t at = 0;
    if (n && p[0] == '-') {
        e.grow = true;
        at = 1;
    } else if (!hex_num(p, n, at, e.size)) {
        return false;
    }
    if (at >= n || p[at++] != '@' || !hex_num(p, n, at, e.start) || at >= n || p[at++] != '(')
        return false;
    e.name = p + at;
    while (at < n && ((p[at] >= 'a' && p[at] <= 'z') || p[at] == '_'))
        at++;
    e.len = (size_t)(p + at - e.name);
    if (!e.len)
        return false;
    if (at < n && p[at] == ':') {
        size_t flag = ++at;
        while (at < n && p[at] >= 'a' && p[at] <= 'z')
            at++;
        if (at == flag)
            return false;
    }
    return at + 1 == n && p[at] == ')';
}

bool named(const Entry& e, const char* s) { return strlen(s) == e.len && memcmp(e.name, s, e.len) == 0; }

const char* mtd_check(const uint8_t* d, size_t size, unsigned& entry)
{
    entry = 0;
    if (memcmp(d, "PARM", 4) != 0)
        return "no PARM block at LBA 0";
    uint64_t n = le32(d + 4);
    if (n > size - 8)
        return "the PARM length passes the block";
    const uint8_t* p = d + 8;
    const char key[] = "mtdparts=";
    const size_t k = sizeof key - 1;
    size_t from = 0, to = 0;
    for (size_t at = 0; to == from && at + k <= n; at++) {
        if (memcmp(p + at, key, k) != 0)
            continue;
        size_t i = at + k;
        while (i < n && p[i] != ':' && !space(p[i]))
            i++;
        if (i > at + k && i < n && p[i] == ':') {
            from = to = i + 1;
            while (to < n && !space(p[to]))
                to++;
        }
        if (i > at + k)
            at = i - 1;
    }
    if (to == from)
        return "no mtdparts in the PARM block";
    size_t row = 0;
    for (size_t at = from;;) {
        size_t comma = at;
        while (comma < to && p[comma] != ',')
            comma++;
        Entry e;
        entry++;
        if (!mtd_entry(p + at, comma - at, e))
            return "an mtdparts entry of another form";
        if (named(e, "parameter")) {
            if (e.grow || e.start || e.size != kRkParm)
                return "parameter is not 0x2000@0x0";
        } else {
            if (row == kTableLen)
                return "an mtdparts entry past the compiled table";
            const RkPart& w = kTable[row++];
            if (!named(e, w.name) || e.start != w.start || e.grow != w.grow || (!w.grow && e.size != w.size))
                return "an mtdparts entry that differs from the compiled table";
        }
        if (comma == to)
            return row == kTableLen ? nullptr : "the mtdparts list ends before the compiled table";
        at = comma + 1;
    }
}

const RkPart* table_part(const char* name)
{
    for (const RkPart& p : kTable)
        if (same(p.name, name))
            return &p;
    return nullptr;
}

}

const RkPart* rk_part(const char* name) { return table_part(name); }

const char* rk_status_name(RkStatus s)
{
    switch (s) {
    case RkStatus::Ok:
        return "ok";
    case RkStatus::Interface:
        return "interface or endpoints of another form";
    case RkStatus::Usb:
        return "usb error";
    case RkStatus::Timeout:
        return "timeout";
    case RkStatus::Short:
        return "short transfer";
    case RkStatus::Sign:
        return "CSW of another signature";
    case RkStatus::Tag:
        return "CSW of another tag";
    case RkStatus::Status:
        return "CSW status other than 0 or 1";
    case RkStatus::Residue:
        return "nonzero residue";
    case RkStatus::Failed:
        return "the loader answered failed";
    case RkStatus::Layout:
        return "layout of another form";
    case RkStatus::NotReady:
        return "no checked session for this command";
    case RkStatus::NotAllowed:
        return "target not allowed";
    case RkStatus::Range:
        return "outside target range";
    case RkStatus::Stopped:
        return "transfer stopped";
    case RkStatus::Cut:
        break;
    }
    return "not sent, the session has ended";
}

std::string rk_error_text(const RkError& e)
{
    bool u = e.usb != UsbError::Ok;
    char b[160];
    snprintf(b, sizeof b, "%s%s%s%s%s", e.step, *e.step ? ": " : "", rk_status_name(e.status), u ? " " : "",
             u ? usb_error_name(e.usb) : "");
    return b;
}

RkError Rkusb::fail(RkStatus s, const char* step, UsbError e)
{
    bool u = e != UsbError::Ok;
    log_.say("rkusb %s: %s%s%s", step, rk_status_name(s), u ? " " : "", u ? usb_error_name(e) : "");
    return {s, e, step};
}

RkError Rkusb::cut(RkStatus s, const char* step, UsbError e)
{
    cut_ = true;
    return fail(s, step, e);
}

RkError Rkusb::live(const char* step)
{
    if (cut_ || ended_)
        return fail(RkStatus::Cut, step);
    if (!open_)
        return fail(RkStatus::NotReady, step);
    return {};
}

RkError Rkusb::cbw(const RkOp& op, uint32_t lba, uint16_t count, uint32_t length)
{
    uint8_t b[kCbwLen] = {};
    put_le32(b, kCbwSign);
    put_le32(b + 4, ++tag_);
    put_le32(b + 8, length);
    b[12] = op.flags;
    b[14] = op.cb;
    b[15] = op.code;
    b[16] = op.sub;
    put_be32(b + 17, lba);
    b[22] = (uint8_t)(count >> 8);
    b[23] = (uint8_t)count;
    UsbError e = t_.bulk_out(kRkOut, b, sizeof b, kRkCbwMs);
    return e == UsbError::Ok ? RkError() : cut(usb_status(e), op.name, e);
}

void Rkusb::csw_log(const char* step, const uint8_t* b, size_t got)
{
    log_.say("rkusb %s: csw of %u bytes %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x", step, (unsigned)got,
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12]);
}

RkError Rkusb::csw(const RkOp& op, uint32_t lba, unsigned timeout_ms)
{
    uint8_t b[kCswLen] = {};
    size_t got = 0;
    UsbError e = t_.bulk_in(kRkIn, b, sizeof b, got, timeout_ms);
    if (e != UsbError::Ok)
        return cut(usb_status(e), op.name, e);
    RkStatus bad = csw_form(b, got, tag_);
    if (bad != RkStatus::Ok) {
        csw_log(op.name, b, got);
        return cut(bad, op.name);
    }
    uint32_t left = le32(b + 8);
    residue(op, left, lba);
    if (kRkResidueCheck && left && (op.code == kReadLba.code || op.code == kWriteLba.code))
        return cut(RkStatus::Residue, op.name);
    return b[12] == 1 ? fail(RkStatus::Failed, op.name) : RkError();
}

RkError Rkusb::data_in(const RkOp& op, void* data, size_t n, size_t least, unsigned timeout_ms)
{
    size_t got = 0;
    UsbError e = t_.bulk_in(kRkIn, data, n, got, timeout_ms);
    if (e != UsbError::Ok)
        return cut(usb_status(e), op.name, e);
    return got < least ? cut(RkStatus::Short, op.name) : RkError();
}

RkError Rkusb::chunk(uint32_t lba, uint16_t count, uint8_t* out)
{
    size_t length = (size_t)count * kRkSector;
    RkError e = cbw(kReadLba, lba, count, (uint32_t)length);
    if (e.ok())
        e = data_in(kReadLba, out, length, length, kRkReadMs);
    if (e.ok())
        e = csw(kReadLba, lba, kRkReadMs);
    return e;
}

void Rkusb::residue(const RkOp& op, uint32_t v, uint32_t lba)
{
    RkResidue& r = residues_[op.slot];
    r.op = op.name;
    r.csws++;
    if (!v)
        return;
    if (!r.nonzero)
        log_.say("rkusb %s at lba %u: residue %u, its first nonzero", op.name, lba, v);
    r.low = r.nonzero && r.low < v ? r.low : v;
    r.high = r.high > v ? r.high : v;
    r.nonzero++;
}

const RkPart& Rkusb::userdata() const { return kTable[kTableLen - 1]; }

RkError Rkusb::open(const UsbDevice& d)
{
    if (cut_)
        return fail(RkStatus::Cut, "the session open");
    close();
    const UsbIface* i = d.ifaces.size() == 1 ? &d.ifaces[0] : nullptr;
    bool ours = d.vid == kRockVid && d.pid == kRockLoaderPid && (d.bcd_usb & 1) && d.configs == 1 && i &&
                i->number == 0 && i->cls == 0xff && i->sub == 0x06 && i->proto == 0x05 && i->eps == 2 &&
                i->ep_in == kRkIn && i->ep_out == kRkOut && i->in_size == kRkPacket && i->out_size == kRkPacket;
    if (!ours) {
        UsbIface none;
        const UsbIface& f = i ? *i : none;
        log_.say("rkusb %04x:%04x bcdUSB %04x, %u configurations, %u interfaces, the first %u %02x/%02x/%02x with %u "
                 "endpoints, in %02x of %u, out %02x of %u",
                 d.vid, d.pid, d.bcd_usb, d.configs, (unsigned)d.ifaces.size(), f.number, f.cls, f.sub, f.proto, f.eps,
                 f.ep_in, f.in_size, f.ep_out, f.out_size);
        return fail(RkStatus::Interface, "the interface check");
    }
    UsbError e = t_.open(d.id);
    if (e != UsbError::Ok)
        return fail(RkStatus::Usb, "the USB open", e);
    e = t_.claim(0);
    if (e != UsbError::Ok) {
        t_.close();
        return fail(RkStatus::Usb, "the interface claim", e);
    }
    open_ = true;
    ready_ = checked_ = parm_ = ended_ = false;
    tag_ = (uint32_t)c_.now_ms();
    emmc_ = 0;
    log_.say("rkusb open %s", d.id.c_str());
    RkError r = ready();
    return r.ok() ? flash_info() : r;
}

RkError Rkusb::ready()
{
    RkError e = cbw(kTestReady, 0, 0, 0);
    return e.ok() ? csw(kTestReady, 0, kRkReadyMs) : e;
}

RkError Rkusb::flash_info()
{
    uint8_t b[kRkInfoMax] = {};
    RkError e = cbw(kFlashInfo, 0, 0, (uint32_t)kRkInfoMin);
    if (e.ok())
        e = data_in(kFlashInfo, b, sizeof b, kRkInfoMin, kRkInfoMs);
    if (e.ok())
        e = csw(kFlashInfo, 0, kRkInfoMs);
    if (!e.ok())
        return e;
    emmc_ = le32(b);
    ready_ = true;
    log_.say("rkusb flash info %02x%02x%02x%02x %02x%02x %02x %02x %02x %02x %02x, %llu sectors", b[0], b[1], b[2],
             b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], (unsigned long long)emmc_);
    return {};
}

RkError Rkusb::layout(std::vector<uint8_t>& parm)
{
    const char* step = "the layout check";
    checked_ = parm_ = false;
    parm.clear();
    RkError e = live(step);
    if (!e.ok())
        return e;
    if (!ready_)
        return fail(RkStatus::NotReady, step);
    parm.resize((size_t)kRkParm * kRkSector);
    for (uint32_t at = 0; at < kRkParm; at += kRkChunk) {
        e = chunk(at, kRkChunk, parm.data() + (size_t)at * kRkSector);
        if (!e.ok())
            return e;
    }
    parm_ = memcmp(parm.data(), "PARM", 4) == 0;
    unsigned entry = 0;
    const char* why = mtd_check(parm.data(), parm.size(), entry);
    if (!why && emmc_ <= (uint64_t)kRkBase + userdata().start)
        why = "the eMMC ends before userdata";
    if (why) {
        log_.say("rkusb %s: %s, at mtdparts entry %u", step, why, entry);
        return fail(RkStatus::Layout, step);
    }
    checked_ = true;
    log_.say("rkusb layout ok, %u entries, userdata from %u to %llu", (unsigned)kTableLen, userdata().start,
             (unsigned long long)end());
    return {};
}

RkError Rkusb::read(uint64_t lba, uint64_t count, RkSink sink, void* arg)
{
    const char* step = kReadLba.name;
    RkError e = live(step);
    if (!e.ok())
        return e;
    if (!ready_)
        return fail(RkStatus::NotReady, step);
    if (lba > UINT32_MAX || count > (uint64_t)UINT32_MAX + 1 - lba)
        return fail(RkStatus::Range, step);
    std::vector<uint8_t> buf((size_t)kRkChunk * kRkSector);
    for (uint64_t done = 0; done < count;) {
        uint16_t n = (uint16_t)std::min<uint64_t>(kRkChunk, count - done);
        e = chunk((uint32_t)(lba + done), n, buf.data());
        if (!e.ok())
            return e;
        if (!sink(arg, buf.data(), (size_t)n * kRkSector))
            return fail(RkStatus::Stopped, step);
        done += n;
    }
    return {};
}

RkError Rkusb::write(const char* name, uint64_t at, const uint8_t* data, size_t n)
{
    const char* step = kWriteLba.name;
    RkError e = live(step);
    if (!e.ok())
        return e;
    if (!checked_)
        return fail(RkStatus::NotReady, step);
    const RkPart* p = nullptr;
    for (const char* k : kWriteNames)
        if (same(name, k))
            p = table_part(name);
    if (!p) {
        log_.say("rkusb %s: %s is no write target", step, name);
        return fail(RkStatus::NotAllowed, step);
    }
    uint64_t limit = p->grow ? end() : (uint64_t)p->start + p->size, room = limit > p->start ? limit - p->start : 0;
    if (!n || n % kRkSector || p->start < kRkFloor || (same(name, "boot") && n > kRkBootMax) || at > room ||
        n / kRkSector > room - at) {
        log_.say("rkusb %s: %s at sector %llu, %llu bytes, room %llu sectors", step, name, (unsigned long long)at,
                 (unsigned long long)n, (unsigned long long)room);
        return fail(RkStatus::Range, step);
    }
    for (size_t off = 0; off < n;) {
        size_t take = std::min<size_t>(n - off, (size_t)kRkChunk * kRkSector);
        uint64_t lba = p->start + at + off / kRkSector, count = take / kRkSector, length = count * kRkSector;
        if (length != take || lba < p->start || lba + count > limit || lba + count > (uint64_t)UINT32_MAX + 1)
            return cut(RkStatus::Range, step);
        e = cbw(kWriteLba, (uint32_t)lba, (uint16_t)count, (uint32_t)length);
        if (!e.ok())
            return e;
        UsbError u = t_.bulk_out(kRkOut, data + off, take, kRkWriteMs);
        if (u != UsbError::Ok)
            return cut(usb_status(u), step, u);
        e = csw(kWriteLba, (uint32_t)lba, kRkWriteMs);
        if (!e.ok())
            return e;
        off += take;
    }
    return {};
}

RkError Rkusb::reset()
{
    const char* step = kReset.name;
    RkError e = live(step);
    if (!e.ok())
        return e;
    e = cbw(kReset, 0, 0, 0);
    if (!e.ok())
        return e;
    ended_ = true;
    uint8_t b[kCswLen] = {};
    size_t got = 0;
    UsbError u = t_.bulk_in(kRkIn, b, sizeof b, got, kRkResetMs);
    if (u == UsbError::Timeout || u == UsbError::NoDevice) {
        log_.say("rkusb %s: no CSW (%s), the unit resets", step, usb_error_name(u));
        return {};
    }
    if (u != UsbError::Ok)
        return fail(RkStatus::Usb, step, u);
    RkStatus bad = csw_form(b, got, tag_);
    if (bad == RkStatus::Ok && b[12] == 1)
        bad = RkStatus::Failed;
    if (bad != RkStatus::Ok) {
        csw_log(step, b, got);
        return fail(bad, step);
    }
    log_.say("rkusb %s: answered", step);
    return {};
}

void Rkusb::close()
{
    if (open_)
        t_.close();
    open_ = false;
    ready_ = false;
    checked_ = false;
}

}
