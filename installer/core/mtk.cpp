#include "mtk.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "unit.h"

namespace fd::inst {

namespace {

#include "da.inc"

struct DaImage {
    const uint8_t* stage1;
    size_t stage1_len;
    uint32_t stage1_addr, stage1_sig;
    const uint8_t* stage2;
    size_t stage2_len;
    uint32_t stage2_addr;
};

DaImage da_image()
{
    return {kDaStage1, sizeof kDaStage1, kDaStage1Addr, kDaStage1Sig, kDaStage2, sizeof kDaStage2, kDaStage2Addr};
}

#ifdef _WIN32
constexpr uint8_t kMtkReadHost = 0x0b;
#else
constexpr uint8_t kMtkReadHost = 0x0c;
#endif

constexpr uint8_t kCmdWrite32 = 0xd4, kCmdJumpDa = 0xd5, kCmdRead = 0xd6, kCmdSendDa = 0xd7;
constexpr uint8_t kCmdTargetConfig = 0xd8, kCmdFinish = 0xd9, kCmdSwitchPart = 0x60, kCmdWriteData = 0x62;
constexpr uint8_t kCmdUsbCheck = 0x72, kCmdHwSwVer = 0xfc, kCmdHwCode = 0xfd, kCmdBlVer = 0xfe, kCmdVersion = 0xff;
constexpr uint8_t kCmdMeId = 0xe1;
constexpr uint8_t kRspAck = 0x5a, kRspSync = 0xc0, kRspCont = 0x69;
const char* const kWriteNames[] = {"android", "bootimg", "tee1", "tee2", "recovery", "logo", "contents", "misc"};

void put_be16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

void put_be32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

void put_be64(uint8_t* p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (56 - 8 * i));
}

uint64_t get_be64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}

uint16_t da_xor16(const uint8_t* p, size_t n)
{
    uint32_t c = 0;
    size_t i = 0;
    for (; i + 1 < n; i += 2)
        c ^= (uint32_t)p[i] | (uint32_t)p[i + 1] << 8;
    if (i < n)
        c ^= p[i];
    return (uint16_t)c;
}

uint16_t byte_sum(const uint8_t* p, size_t n)
{
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++)
        c += p[i];
    return (uint16_t)c;
}

}

const char* mtk_status_name(MtkStatus s)
{
    switch (s) {
    case MtkStatus::Ok:
        return "ok";
    case MtkStatus::Handshake:
        return "no handshake";
    case MtkStatus::Echo:
        return "echo mismatch";
    case MtkStatus::Status:
        return "status error";
    case MtkStatus::Checksum:
        return "checksum mismatch";
    case MtkStatus::Sync:
        return "no loader sync";
    case MtkStatus::Chip:
        return "wrong chip";
    case MtkStatus::Short:
        return "short packet";
    case MtkStatus::Ack:
        return "missing ack";
    case MtkStatus::WriteAck:
        return "write not confirmed";
    case MtkStatus::Dram:
        return "no dram";
    case MtkStatus::Transfer:
        return "transfer stopped";
    case MtkStatus::Timeout:
        return "timeout";
    case MtkStatus::Usb:
        return "usb error";
    case MtkStatus::NotAllowed:
        return "target not allowed";
    case MtkStatus::Range:
        return "outside target range";
    case MtkStatus::NotReady:
        return "no checked chip for a DA load";
    case MtkStatus::NoDa:
        return "no DA loaded";
    case MtkStatus::Cut:
        break;
    }
    return "not sent, an earlier transfer failed";
}

std::string mtk_error_text(const MtkError& e)
{
    std::string s = e.step.empty() ? std::string(mtk_status_name(e.status)) : e.step + ": " + mtk_status_name(e.status);
    if (e.usb != UsbError::Ok)
        s += std::string(" ") + usb_error_name(e.usb);
    return s;
}

const MtkTarget* MtkAllowlist::find(const std::string& name) const
{
    for (const MtkTarget& t : targets)
        if (t.name == name)
            return &t;
    return nullptr;
}

MtkError Mtk::fail(MtkStatus s, const char* step, UsbError e)
{
    MtkError r;
    r.status = s;
    r.usb = e;
    r.step = step;
    if (e != UsbError::Ok)
        log_.say("mtk %s: %s %s", step, mtk_status_name(s), usb_error_name(e));
    else
        log_.say("mtk %s: %s", step, mtk_status_name(s));
    return r;
}

MtkError Mtk::send(const void* data, size_t n, unsigned timeout_ms, const char* step)
{
    UsbError e = t_.bulk_out(out_, data, n, timeout_ms);
    if (e == UsbError::Ok)
        return {};
    return fail(e == UsbError::Timeout ? MtkStatus::Timeout : MtkStatus::Usb, step, e);
}

MtkError Mtk::recv(void* data, size_t n, unsigned timeout_ms, const char* step)
{
    uint8_t* p = (uint8_t*)data;
    size_t have = 0;
    uint64_t end = c_.now_ms() + timeout_ms;
    while (have < n) {
        if (buf_at_ < buf_len_) {
            size_t take = std::min(buf_len_ - buf_at_, n - have);
            memcpy(p + have, buf_ + buf_at_, take);
            buf_at_ += take;
            have += take;
            continue;
        }
        uint64_t now = c_.now_ms();
        if (now >= end)
            return fail(MtkStatus::Timeout, step);
        size_t got = 0, whole = (n - have) / sizeof buf_ * sizeof buf_;
        unsigned left = (unsigned)std::min<uint64_t>(end - now, 0x7fffffff);
        UsbError e = t_.bulk_in(in_, whole ? p + have : buf_, whole ? whole : sizeof buf_, got, left);
        ins_++;
        if (e == UsbError::Timeout)
            return fail(MtkStatus::Timeout, step);
        if (e != UsbError::Ok)
            return fail(MtkStatus::Usb, step, e);
        if (whole) {
            have += got;
            continue;
        }
        buf_at_ = 0;
        buf_len_ = got;
    }
    return {};
}

MtkError Mtk::echo(const void* data, size_t n, unsigned timeout_ms, const char* step)
{
    uint8_t tmp[8];
    if (n > sizeof tmp)
        return fail(MtkStatus::Echo, step);
    MtkError e = send(data, n, timeout_ms, step);
    if (!e.ok())
        return e;
    e = recv(tmp, n, timeout_ms, step);
    if (!e.ok())
        return e;
    if (memcmp(tmp, data, n) != 0)
        return fail(MtkStatus::Echo, step);
    return {};
}

MtkError Mtk::echo_u32(uint32_t v, const char* step)
{
    uint8_t w[4];
    put_be32(w, v);
    return echo(w, 4, kMtkCmdMs, step);
}

MtkError Mtk::recv_u16(uint16_t& v, unsigned timeout_ms, const char* step)
{
    uint8_t b[2];
    MtkError e = recv(b, 2, timeout_ms, step);
    if (e.ok())
        v = (uint16_t)(b[0] << 8 | b[1]);
    return e;
}

MtkError Mtk::recv_u32(uint32_t& v, unsigned timeout_ms, const char* step)
{
    uint8_t b[4];
    MtkError e = recv(b, 4, timeout_ms, step);
    if (e.ok())
        v = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    return e;
}

MtkError Mtk::expect(uint8_t want, MtkStatus miss, unsigned timeout_ms, const char* step)
{
    uint8_t b = 0;
    MtkError e = recv(&b, 1, timeout_ms, step);
    if (!e.ok())
        return e;
    if (b != want)
        return fail(miss, step);
    return {};
}

MtkError Mtk::keep(MtkError e, uint64_t sent, uint64_t size)
{
    e.sent = sent;
    e.size = size;
    if (e.status == MtkStatus::Timeout || e.status == MtkStatus::Usb || e.status == MtkStatus::Short ||
        e.status == MtkStatus::Transfer || e.status == MtkStatus::Checksum)
        cut_ = true;
    return e;
}

MtkError Mtk::write_answer(uint8_t want, unsigned timeout_ms, const char* step, uint64_t sent, uint64_t size)
{
    uint8_t b = 0;
    MtkError e = recv(&b, 1, timeout_ms, step);
    if (!e.ok())
        return keep(e, sent, size);
    if (b == want)
        return {};
    std::string more;
    char x[3];
    for (; buf_at_ < buf_len_; buf_at_++) {
        snprintf(x, sizeof x, "%02x", buf_[buf_at_]);
        more += x;
    }
    log_.say("mtk %s: answer %02x where %02x was due, %llu of %llu bytes sent, then [%s]", step, b, want,
             (unsigned long long)sent, (unsigned long long)size, more.c_str());
    cut_ = true;
    return keep(fail(MtkStatus::WriteAck, step), sent, size);
}

MtkError Mtk::da_ready(const char* step)
{
    if (cut_)
        return fail(MtkStatus::Cut, step);
    if (!loaded_)
        return fail(MtkStatus::NoDa, step);
    return {};
}

MtkError Mtk::open(const UsbDevice& d)
{
    if (cut_)
        return fail(MtkStatus::Cut, "the session open");
    close();
    const UsbIface* data = nullptr;
    for (const UsbIface& i : d.ifaces)
        if (i.cls == 0x0a && i.ep_in && i.ep_out) {
            data = &i;
            break;
        }
    if (!data)
        return fail(MtkStatus::Usb, "the download mode interface lookup", UsbError::NotFound);
    UsbError e = t_.open(d.id);
    if (e != UsbError::Ok)
        return fail(MtkStatus::Usb, "the USB open", e);
    e = t_.claim(0);
    if (e != UsbError::Ok) {
        t_.close();
        return fail(MtkStatus::Usb, "the control interface claim", e);
    }
    if (data->number != 0) {
        e = t_.claim(data->number);
        if (e != UsbError::Ok) {
            t_.close();
            return fail(MtkStatus::Usb, "the data interface claim", e);
        }
    }
    in_ = data->ep_in;
    out_ = data->ep_out;
    id_ = d.id;
    open_ = true;
    ready_ = false;
    loaded_ = false;
    buf_at_ = buf_len_ = 0;
    chip_ = MtkChip();
    emmc_ = MtkEmmc();
    meid_.clear();
    speed_ = 0;
    log_.say("mtk open %s pid %04x", d.id.c_str(), d.pid);
    MtkError r = handshake(d.pid);
    if (!r.ok())
        return r;
    r = chip_reads();
    if (!r.ok())
        return r;
    ready_ = true;
    return {};
}

MtkError Mtk::handshake(uint16_t pid)
{
    uint8_t coding[7] = {0x00, 0x10, 0x0e, 0x00, 0x00, 0x00, 0x08};
    t_.control_out(0x21, 0x20, 0, 0, coding, sizeof coding, kMtkControlMs);
    t_.control_out(0x21, 0x22, 0x0002, 0, nullptr, 0, kMtkControlMs);

    const uint8_t seq[4] = {0xa0, 0x0a, 0x50, 0x05};
    uint8_t flush[kMtkInPacket];
    size_t got = 0;
    if (pid == kMtkPid) {
        uint8_t first = 0xa0;
        t_.bulk_out(out_, &first, 1, kMtkHandshakeMs);
        t_.bulk_in(in_, flush, sizeof flush, got, kMtkFlushMs);
    }
    for (int attempt = 1; attempt <= kMtkHandshakeTries; attempt++) {
        bool ok = true;
        for (uint8_t b : seq) {
            if (t_.bulk_out(out_, &b, 1, kMtkHandshakeMs) != UsbError::Ok) {
                ok = false;
                break;
            }
            uint8_t back = 0;
            if (t_.bulk_in(in_, &back, 1, got, kMtkHandshakeMs) != UsbError::Ok || got != 1 ||
                back != (uint8_t)~b) {
                ok = false;
                break;
            }
        }
        if (ok) {
            log_.say("mtk handshake ok, attempt %d", attempt);
            return {};
        }
        c_.sleep_ms(kMtkRetryMs);
        t_.bulk_in(in_, flush, sizeof flush, got, kMtkFlushMs);
    }
    return fail(MtkStatus::Handshake, "the handshake");
}

MtkError Mtk::chip_reads()
{
    const char* step = "the chip id read";
    uint8_t cmd = kCmdHwCode;
    MtkError e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint32_t v = 0;
    e = recv_u32(v, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    chip_.hw_code = v >> 16 & 0xffff;
    if (chip_.hw_code != kMtkHwCode) {
        log_.say("mtk chip hw %04x", chip_.hw_code);
        return fail(MtkStatus::Chip, "the chip check");
    }

    e = watchdog_off();
    if (!e.ok())
        return e;

    cmd = kCmdTargetConfig;
    e = echo(&cmd, 1, kMtkCmdMs, "the target config read");
    if (!e.ok())
        return e;
    uint8_t tc[6];
    e = recv(tc, sizeof tc, kMtkCmdMs, "the target config read");
    if (!e.ok())
        return e;
    chip_.target_config = (uint32_t)tc[0] << 24 | (uint32_t)tc[1] << 16 | (uint32_t)tc[2] << 8 | tc[3];
    uint16_t tcstatus = (uint16_t)(tc[4] << 8 | tc[5]);
    if (tcstatus > 0xff)
        return fail(MtkStatus::Status, "the target config read");
    chip_.secure_boot = chip_.target_config & 0x1;

    e = read_versions();
    if (!e.ok())
        return e;
    return read_meid();
}

MtkError Mtk::watchdog_off()
{
    const char* step = "the watchdog write";
    uint8_t cmd = kCmdWrite32;
    MtkError e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = echo_u32(kMtkWatchdogReg, step);
    if (!e.ok())
        return e;
    e = echo_u32(1, step);
    if (!e.ok())
        return e;
    uint16_t status = 0;
    e = recv_u16(status, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (status > 0xff)
        return fail(MtkStatus::Status, step);
    e = echo_u32(kMtkWatchdogVal, step);
    if (!e.ok())
        return e;
    e = recv_u16(status, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (status > 0xff)
        return fail(MtkStatus::Status, step);
    return {};
}

MtkError Mtk::read_versions()
{
    uint8_t cmd = kCmdBlVer, b = 0;
    MtkError e = send(&cmd, 1, kMtkCmdMs, "the bootloader version read");
    if (!e.ok())
        return e;
    e = recv(&b, 1, kMtkCmdMs, "the bootloader version read");
    if (!e.ok())
        return e;
    chip_.bl_version = b;

    cmd = kCmdVersion;
    e = send(&cmd, 1, kMtkCmdMs, "the version read");
    if (!e.ok())
        return e;
    e = recv(&b, 1, kMtkCmdMs, "the version read");
    if (!e.ok())
        return e;
    chip_.brom_version = b;

    const char* step = "the hardware version read";
    cmd = kCmdHwSwVer;
    e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t hs[8];
    e = recv(hs, sizeof hs, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    chip_.hw_sub_code = (uint16_t)(hs[0] << 8 | hs[1]);
    chip_.hw_version = (uint16_t)(hs[2] << 8 | hs[3]);
    chip_.sw_version = (uint16_t)(hs[4] << 8 | hs[5]);
    uint16_t status = (uint16_t)(hs[6] << 8 | hs[7]);
    log_.say("mtk chip hw %04x sub %04x hw ver %04x sw ver %04x target %08x", chip_.hw_code, chip_.hw_sub_code,
             chip_.hw_version, chip_.sw_version, chip_.target_config);
    if (status > 0xff)
        return fail(MtkStatus::Status, step);
    if (chip_.hw_version < kMtkHwVersionFloor)
        return fail(MtkStatus::Chip, "the chip check");
    return {};
}

MtkError Mtk::read_meid()
{
    const char* step = "the me id read";
    uint8_t cmd = kCmdBlVer, res = 0;
    MtkError e = send(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = recv(&res, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (res != kCmdBlVer)
        return {};
    cmd = kCmdMeId;
    e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint32_t length = 0;
    e = recv_u32(length, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (length > 64)
        return fail(MtkStatus::Short, step);
    meid_.resize(length);
    if (length) {
        e = recv(meid_.data(), length, kMtkCmdMs, step);
        if (!e.ok())
            return e;
    }
    uint8_t st[2];
    e = recv(st, sizeof st, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if ((st[0] | st[1]) != 0)
        return fail(MtkStatus::Status, step);
    return {};
}

MtkError Mtk::load_da()
{
    const char* step = "the DA load";
    if (cut_)
        return fail(MtkStatus::Cut, step);
    if (!ready_)
        return fail(MtkStatus::NotReady, step);
    ready_ = false;
    DaImage da = da_image();
    MtkError e = send_da(da.stage1_addr, da.stage1_sig, da.stage1, da.stage1_len);
    if (!e.ok())
        return e;
    e = jump_da(da.stage1_addr);
    if (!e.ok())
        return e;
    e = expect(kRspSync, MtkStatus::Sync, kMtkCmdMs, "the DA sync");
    if (!e.ok())
        return e;
    e = da_results();
    if (!e.ok())
        return e;
    e = stage2_config();
    if (!e.ok())
        return e;
    e = stage2_send(da.stage2_addr, da.stage2, da.stage2_len);
    if (!e.ok())
        return e;
    e = flash_reports();
    if (!e.ok())
        return e;
    e = usb_check_status();
    if (!e.ok())
        return e;
    loaded_ = true;
    log_.say("mtk da loaded, user area %llu bytes, speed byte %u", (unsigned long long)emmc_.ua_size, speed_);
    return {};
}

MtkError Mtk::send_da(uint32_t addr, uint32_t sig_len, const uint8_t* data, size_t n)
{
    const char* step = "the DA stage 1 send";
    uint8_t cmd = kCmdSendDa;
    MtkError e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = echo_u32(addr, step);
    if (!e.ok())
        return e;
    e = echo_u32((uint32_t)n, step);
    if (!e.ok())
        return e;
    e = echo_u32(sig_len, step);
    if (!e.ok())
        return e;
    uint16_t status = 0;
    e = recv_u16(status, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (status > 0xff)
        return fail(MtkStatus::Status, step);
    e = send(data, n, kMtkStageMs, step);
    if (!e.ok())
        return e;
    uint16_t checksum = 0;
    e = recv_u16(checksum, kMtkStageMs, step);
    if (!e.ok())
        return e;
    e = recv_u16(status, kMtkStageMs, step);
    if (!e.ok())
        return e;
    uint16_t want = da_xor16(data, n);
    if (checksum != want) {
        log_.say("mtk %s: checksum %04x against %04x", step, checksum, want);
        return fail(MtkStatus::Checksum, step);
    }
    if (status > 0xff)
        return fail(MtkStatus::Status, step);
    return {};
}

MtkError Mtk::jump_da(uint32_t addr)
{
    const char* step = "the DA jump";
    uint8_t cmd = kCmdJumpDa;
    MtkError e = echo(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t w[4];
    put_be32(w, addr);
    e = send(w, sizeof w, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint32_t back = 0;
    e = recv_u32(back, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (back != addr)
        return fail(MtkStatus::Echo, step);
    uint16_t status = 0;
    e = recv_u16(status, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (status != 0)
        return fail(MtkStatus::Status, step);
    return {};
}

MtkError Mtk::da_results()
{
    const char* step = "the DA storage result";
    uint32_t nand_info = 0;
    MtkError e = recv_u32(nand_info, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint16_t nand_ids = 0;
    e = recv_u16(nand_ids, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    for (uint16_t i = 0; i < nand_ids; i++) {
        uint16_t id = 0;
        e = recv_u16(id, kMtkCmdMs, step);
        if (!e.ok())
            return e;
    }
    uint32_t emmc_info = 0;
    e = recv_u32(emmc_info, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = recv(emmc_.result_ids, sizeof emmc_.result_ids, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    log_.say("mtk %s: nand %08x emmc %08x", step, nand_info, emmc_info);
    uint8_t ack = kRspAck;
    e = send(&ack, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t three[3];
    return recv(three, sizeof three, kMtkCmdMs, step);
}

MtkError Mtk::stage2_config()
{
    const char* step = "the stage 2 config";
    const uint16_t nor_chip = 0x0008;
    const uint8_t nor_chip_select = 0x00;
    const uint32_t nand_acccon = 0x7007ffff;
    const uint8_t bmt_flag = 0x01;
    const uint32_t bmt_part_size = 0x00000000;
    const uint8_t force_charge = 0x01, reset_keys = 0x01, ext_clock = 0x02, msdc_boot_ch = 0x00;

    uint8_t cfg[18];
    size_t o = 0;
    cfg[o++] = chip_.brom_version;
    cfg[o++] = chip_.bl_version;
    put_be16(cfg + o, nor_chip);
    o += 2;
    cfg[o++] = nor_chip_select;
    put_be32(cfg + o, nand_acccon);
    o += 4;
    cfg[o++] = bmt_flag;
    put_be32(cfg + o, bmt_part_size);
    o += 4;
    cfg[o++] = force_charge;
    cfg[o++] = reset_keys;
    cfg[o++] = ext_clock;
    cfg[o++] = msdc_boot_ch;
    MtkError e = send(cfg, o, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    c_.sleep_ms(kMtkConfigWaitMs);
    uint32_t code = 0;
    e = recv_u32(code, kMtkStageMs, step);
    if (!e.ok())
        return e;
    if (code != 0)
        return fail(MtkStatus::Dram, step);
    return {};
}

MtkError Mtk::stage2_send(uint32_t addr, const uint8_t* data, size_t n)
{
    const char* step = "the DA stage 2 send";
    uint8_t head[12];
    put_be32(head, addr);
    put_be32(head + 4, (uint32_t)n);
    put_be32(head + 8, kMtkStagePacket);
    MtkError e = send(head, sizeof head, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = expect(kRspAck, MtkStatus::Ack, kMtkStageMs, step);
    if (!e.ok())
        return e;
    for (size_t at = 0; at < n; at += kMtkStagePacket) {
        size_t take = std::min<size_t>(kMtkStagePacket, n - at);
        e = send(data + at, take, kMtkStageMs, step);
        if (!e.ok())
            return e;
        e = expect(kRspAck, MtkStatus::Ack, kMtkStageMs, step);
        if (!e.ok())
            return e;
    }
    c_.sleep_ms(kMtkStageWaitMs);
    uint8_t ack = kRspAck;
    e = send(&ack, 1, kMtkStageMs, step);
    if (!e.ok())
        return e;
    return expect(kRspAck, MtkStatus::Ack, kMtkStageMs, step);
}

MtkError Mtk::flash_reports()
{
    const char* step = "the flash reports";
    uint8_t nor[0x1c];
    MtkError e = recv(nor, sizeof nor, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t nand[0x11];
    e = recv(nand, sizeof nand, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint16_t nand_ids = (uint16_t)(nand[15] << 8 | nand[16]);
    for (uint16_t i = 0; i < nand_ids; i++) {
        uint8_t id[2];
        e = recv(id, sizeof id, kMtkCmdMs, step);
        if (!e.ok())
            return e;
    }
    uint8_t info2[9];
    e = recv(info2, sizeof info2, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t emmc[0x5c];
    e = recv(emmc, sizeof emmc, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    emmc_.status = (uint32_t)emmc[0] << 24 | (uint32_t)emmc[1] << 16 | (uint32_t)emmc[2] << 8 | emmc[3];
    if (emmc_.status != 0) {
        log_.say("mtk %s: emmc status %08x", step, emmc_.status);
        return fail(MtkStatus::Status, step);
    }
    emmc_.ua_size = get_be64(emmc + 60);
    for (size_t i = 0; i < sizeof emmc_.cid; i++)
        emmc_.cid[i] = emmc[68 + (i ^ 3)];
    memcpy(emmc_.fw_version, emmc + 84, sizeof emmc_.fw_version);
    uint8_t sdc[0x1c];
    e = recv(sdc, sizeof sdc, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t conf[0x26];
    e = recv(conf, sizeof conf, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t status[4];
    e = recv(status, sizeof status, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t pass[0xa];
    e = recv(pass, sizeof pass, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    if (pass[0] == kRspAck)
        return {};
    if (pass[4] == kRspAck) {
        uint8_t more = 0;
        return recv(&more, 1, kMtkCmdMs, step);
    }
    return fail(MtkStatus::Ack, step);
}

MtkError Mtk::usb_check_status()
{
    const char* step = "the USB status check";
    uint8_t cmd = kCmdUsbCheck;
    MtkError e = send(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = expect(kRspAck, MtkStatus::Ack, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    return recv(&speed_, 1, kMtkCmdMs, step);
}

MtkError Mtk::switch_part(uint8_t part, const char* write_step, uint64_t size)
{
    const char* step = write_step ? write_step : "the partition switch";
    auto answer = [&] {
        return write_step ? write_answer(kRspAck, kMtkCmdMs, step, 0, size)
                          : expect(kRspAck, MtkStatus::Ack, kMtkCmdMs, step);
    };
    uint8_t cmd = kCmdSwitchPart;
    MtkError e = send(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = answer();
    if (!e.ok())
        return e;
    e = send(&part, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    return answer();
}

MtkError Mtk::read(uint64_t addr, uint64_t length, const MtkSink& sink)
{
    const char* step = "the read";
    MtkError e = da_ready(step);
    if (!e.ok())
        return e;
    e = switch_part(kMtkUserPart);
    if (!e.ok())
        return e;
    uint8_t head[23];
    head[0] = kCmdRead;
    head[1] = kMtkReadHost;
    head[2] = kMtkReadStorage;
    put_be64(head + 3, addr);
    put_be64(head + 11, length);
    put_be32(head + 19, kMtkReadPacket);
    e = send(head, 3 + 8 + 8 + 4, kMtkReadMs, step);
    if (!e.ok())
        return keep(e, 0, length);
    e = expect(kRspAck, MtkStatus::Ack, kMtkReadMs, step);
    if (!e.ok())
        return keep(e, 0, length);
    std::vector<uint8_t> buf(kMtkReadPacket);
    uint64_t left = length;
    while (left > 0) {
        size_t take = (size_t)std::min<uint64_t>(left, kMtkReadPacket);
        uint32_t ins = ins_;
        e = recv(buf.data(), take, kMtkReadMs, step);
        ins = ins_ - ins;
        if (!e.ok())
            return keep(e, length - left, length);
        uint16_t checksum = 0;
        e = recv_u16(checksum, kMtkReadMs, step);
        if (!e.ok())
            return keep(e, length - left, length);
        uint16_t sum = byte_sum(buf.data(), take);
        if (left == length)
            log_.say("mtk %s: first packet checksum %04x, byte sum %04x, xor16 %04x, %u bulk ins", step, checksum, sum,
                     da_xor16(buf.data(), take), ins);
        if (checksum != sum) {
            log_.say("mtk %s: checksum %04x against %04x", step, checksum, sum);
            return keep(fail(MtkStatus::Checksum, step), length - left, length);
        }
        if (!sink(buf.data(), take))
            return keep(fail(MtkStatus::Transfer, step), length - left, length);
        uint8_t ack = kRspAck;
        e = send(&ack, 1, kMtkReadMs, step);
        if (!e.ok())
            return keep(e, length - left, length);
        left -= take;
    }
    return {};
}

MtkError Mtk::write(const MtkAllowlist& allow, const std::string& name, const uint8_t* data, size_t n)
{
    std::string step = "the write of " + name;
    MtkError e = da_ready(step.c_str());
    if (!e.ok())
        return e;
    const MtkTarget* t = nullptr;
    for (const char* k : kWriteNames)
        if (name == k)
            t = allow.find(name);
    if (!t)
        return fail(MtkStatus::NotAllowed, step.c_str());
    uint64_t length = (n + 511) / 512 * 512, ua = emmc_.ua_size;
    if (t->start < kMtkPartBase || t->start % 512 || t->size % 512 || length > t->size ||
        (name == "contents" && n > kMtkContentsMax) || (name == "misc" && n > kMtkMiscMax) || t->start > ua ||
        length > ua - t->start)
        return fail(MtkStatus::Range, step.c_str());
    std::string switch_step = "the partition switch for " + name;
    e = switch_part(kMtkUserPart, switch_step.c_str(), length);
    if (!e.ok())
        return e;
    uint8_t head[23];
    head[0] = kCmdWriteData;
    head[1] = kMtkWriteStorage;
    head[2] = kMtkUserPart;
    put_be64(head + 3, t->start);
    put_be64(head + 11, length);
    put_be32(head + 19, kMtkWritePacket);
    e = send(head, 3 + 8 + 8 + 4, kMtkWriteMs, step.c_str());
    if (!e.ok())
        return keep(e, 0, length);
    e = write_answer(kRspAck, kMtkWriteMs, step.c_str(), 0, length);
    if (!e.ok())
        return e;
    std::vector<uint8_t> buf(kMtkWritePacket);
    uint64_t off = 0;
    while (off < length) {
        size_t take = (size_t)std::min<uint64_t>(kMtkWritePacket, length - off);
        size_t from = off < n ? (size_t)std::min<uint64_t>(take, n - off) : 0;
        if (from)
            memcpy(buf.data(), data + off, from);
        if (from < take)
            memset(buf.data() + from, 0, take - from);
        uint8_t ack = kRspAck;
        e = send(&ack, 1, kMtkWriteMs, step.c_str());
        if (!e.ok())
            return keep(e, off, length);
        e = send(buf.data(), take, kMtkWriteMs, step.c_str());
        if (!e.ok())
            return keep(e, off, length);
        uint8_t sum[2];
        put_be16(sum, byte_sum(buf.data(), take));
        e = send(sum, sizeof sum, kMtkWriteMs, step.c_str());
        if (!e.ok())
            return keep(e, off, length);
        e = write_answer(kRspCont, kMtkWriteMs, step.c_str(), off + take, length);
        if (!e.ok())
            return e;
        off += take;
    }
    return {};
}

MtkError Mtk::finish(uint32_t mode)
{
    const char* step = "the session end";
    MtkError e = da_ready(step);
    if (!e.ok())
        return e;
    uint8_t cmd = kCmdFinish;
    e = send(&cmd, 1, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = expect(kRspAck, MtkStatus::Ack, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    uint8_t w[4];
    put_be32(w, mode);
    e = send(w, sizeof w, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    e = expect(kRspAck, MtkStatus::Ack, kMtkCmdMs, step);
    if (!e.ok())
        return e;
    UsbError re = t_.reset();
    log_.say("mtk session end, port reset %s", usb_error_name(re));
    loaded_ = false;
    return {};
}

void Mtk::close()
{
    if (open_)
        t_.close();
    open_ = false;
    ready_ = false;
    loaded_ = false;
}

}
