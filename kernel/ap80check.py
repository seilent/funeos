import argparse
import re
import struct
import subprocess
import sys
import zlib

CHIP = 128 << 20
GUARD = 16 << 20
EXEMPT = {
    "kscratch": ("kernel", 0x700000, 0x900000, 0, 0),
    "logopix": ("logo", 0x80000, 0x300000, 0x2c0000, 0x2e0000),
}
FIXED = (
    ("uboot", 0x0, 0x80000),
    ("logo", 0x80000, 0x280000),
    ("kernel", 0x300000, 0x600000),
    ("recovery", 0x900000, 0x700000),
    ("rootfs", 0x1000000, 0x4000000),
    ("data", 0x5000000, 0x3000000),
)
RO = {
    "m1": {"uboot": True, "logo": True, "kernel": True, "recovery": True, "rootfs": True, "data": True},
    "m2": {"uboot": True, "logo": True, "kernel": True, "recovery": True, "rootfs": False, "data": False,
           "kscratch": False},
    "m8": {"uboot": True, "logo": True, "kernel": True, "recovery": True, "rootfs": False, "data": False,
           "logopix": False},
}
SLEEP_PINS = (
    ("gpa", {26, 27, 28, 29, 30, 31}, {20, 21, 22, 23, 24, 25}, {17}),
    ("gpb", {7, 8, 9, 10, 27, 28, 29}, {31}, {6}),
    ("gpc", {14, 15, 23, 28, 29, 30, 31}, {26, 27}, set()),
    ("gpd", {2, 5}, {0, 1}, set()),
)
UIMAGE_MAX = 4194304
LOAD = 0x80F00000
HEAD = [
    ("lui", "t0,0xb000"), ("ori", "t0,t0,0x20"), ("lw", "t1,0(t0)"), ("lui", "t2,0xfffb"), ("ori", "t2,t2,0xffff"),
    ("and", "t1,t1,t2"), ("sw", "t1,0(t0)"), ("lui", "t0,0xb000"), ("ori", "t0,t0,0x2000"), ("sb", "zero,4(t0)"),
    ("lui", "t1,0x1"), ("sw", "t1,60(t0)"), ("li", "t1,42"), ("sh", "t1,12(t0)"), ("li", "t1,%d"), ("sh", "t1,0(t0)"),
    ("sh", "zero,8(t0)"), ("li", "t1,1"), ("sb", "t1,4(t0)"),
]


def fail(msg):
    sys.exit("ap80check: " + msg)


def size(s):
    m = re.fullmatch(r"(0x[0-9a-fA-F]+|[0-9]+)([kKmMgG]?)", s)
    if not m:
        fail("bad size " + s)
    n = int(m.group(1), 0)
    return n << {"": 0, "k": 10, "m": 20, "g": 30}[m.group(2).lower()]


def mtdparts(line, level):
    found = [w[len("mtdparts="):] for w in line.split() if w.startswith("mtdparts=")]
    if len(found) != 1:
        fail("want one mtdparts= in the command line, found %d" % len(found))
    devs = found[0].split(";")
    if len(devs) != 1 or not devs[0].startswith("sfc_nand:"):
        fail("mtdparts= must name only sfc_nand")
    parts, off, fill = [], 0, False
    for p in devs[0][len("sfc_nand:"):].split(","):
        if fill:
            fail("partition %s after a fill up partition, cmdlinepart refuses the whole line" % p)
        m = re.fullmatch(r"(-|[0-9a-fA-Fx]+[kKmMgG]?)(?:@([0-9a-fA-Fx]+[kKmMgG]?))?(?:\(([^)]*)\))?(ro)?(lk)?", p)
        if not m:
            fail("cmdlinepart cannot parse " + p)
        if m.group(1) == "-":
            fill = True
        if m.group(2) is not None:
            off = size(m.group(2))
        sz = CHIP - off if fill else size(m.group(1))
        name = m.group(3)
        if not name:
            fail("unnamed partition " + p)
        if off + sz > CHIP:
            fail("%s ends past the chip" % name)
        parts.append((name, off, sz, bool(m.group(4))))
        off += sz
    for i, (name, o, sz) in enumerate(FIXED):
        if i >= len(parts) or parts[i][:3] != (name, o, sz):
            fail("mtd%d must be %s at 0x%x size 0x%x, got %s" % (i, name, o, sz, parts[i:i + 1]))
    for name, o, sz, ro in parts[len(FIXED):]:
        if name not in EXEMPT:
            fail("extra partition %s not in %s" % (name, tuple(EXEMPT)))
    want = RO[level]
    out = []
    for i, (name, o, sz, ro) in enumerate(parts):
        clamp = o < GUARD and name not in EXEMPT
        if name in EXEMPT and not ro:
            host, start, end, hs, he = EXEMPT[name]
            if o < start or o + sz > end or (o < he and o + sz > hs):
                fail("%s 0x%x to 0x%x outside 0x%x to 0x%x or over 0x%x to 0x%x" % (name, o, o + sz, start, end, hs, he))
            for other, oo, osz, oro in parts:
                if other in (name, host):
                    continue
                if (oro or (oo < GUARD and other not in EXEMPT)) and o < oo + osz and o + sz > oo:
                    fail("%s overlaps read only %s" % (name, other))
        if name not in want:
            fail("partition %s not expected at level %s" % (name, level))
        if ro != want[name]:
            fail("%s %s in the line, want %s at level %s" % (name, "ro" if ro else "rw", "ro" if want[name] else "rw", level))
        eff = ro or clamp
        if o < GUARD and not eff and name not in EXEMPT:
            fail("%s writable below 16 MiB" % name)
        out.append("mtd%d %s 0x%07x 0x%07x %s%s" % (i, name, o, sz, "ro" if eff else "rw", " clamp" if clamp and not ro else ""))
    return out


def config(path, level, pm):
    c = {}
    for line in open(path):
        m = re.match(r"(CONFIG_[A-Z0-9_]+)=(.*)", line)
        if m:
            c[m.group(1)] = m.group(2)
    need = {
        "CONFIG_CMDLINE_BOOL": "y", "CONFIG_MTD_CMDLINE_PARTS": "y", "CONFIG_PANIC_TIMEOUT": "0",
        "CONFIG_WATCHDOG_NOWAYOUT": "y", "CONFIG_INGENIC_WDT": "y", "CONFIG_MTD_INGENIC_SFC_AP80_CLAMP": "y",
        "CONFIG_AP80_RESET": "y", "CONFIG_AP80_USBPHY": "y", "CONFIG_BUILTIN_DTB": "y", "CONFIG_DT_AP80": "y",
        "CONFIG_AP80_AXP": "y", "CONFIG_BATTERY_AP80": "y", "CONFIG_SWITCH_AP80_JACK": "y",
        "CONFIG_KEYBOARD_AP80_REMOTE": "y",
        "CONFIG_RTC_DRV_AP80": "y", "CONFIG_RTC_HCTOSYS": "y", "CONFIG_NLS_CODEPAGE_936": "y",
        "CONFIG_USB_DWC2_NEW_DUAL_ROLE": "y", "CONFIG_USB_DWC2_NEW_EXT_VBUS_DETECT": "y", "CONFIG_AP80_USB_HOST": "y",
        "CONFIG_USB_CONFIGFS_F_FS": "y", "CONFIG_USB_CONFIGFS_MASS_STORAGE": "y", "CONFIG_USB_CONFIGFS_F_UAC_SA": "y",
        "CONFIG_USB_CONFIGFS_NCM": "y", "CONFIG_SND_USB_AUDIO": "y", "CONFIG_RFKILL": "y", "CONFIG_BT_BREDR": "y",
        "CONFIG_BT_RFCOMM": "y", "CONFIG_BT_HCIUART_H4": "y", "CONFIG_BT_AP80_POWER": "y",
        "CONFIG_SERIAL_INGENIC_LARGE_BAUDRATE": "y", "CONFIG_INPUT_UINPUT": "y",
        "CONFIG_PSTORE_CONSOLE": "y", "CONFIG_PSTORE_PMSG": "y", "CONFIG_PSTORE_RAM": "y", "CONFIG_LOCKUP_DETECTOR": "y",
        "CONFIG_INET": "y", "CONFIG_PACKET": "y", "CONFIG_SECCOMP": "y", "CONFIG_SECCOMP_FILTER": "y",
    }
    for k, v in need.items():
        if c.get(k) != v:
            fail("%s=%s, want %s" % (k, c.get(k, "off"), v))
    for k in ("CONFIG_CMDLINE_OVERRIDE", "CONFIG_MTD_UBI_FASTMAP", "CONFIG_RTC_SYSTOHC", "CONFIG_INGENIC_EFUSE_V1",
              "CONFIG_INGENIC_SFCNAND_FMW", "CONFIG_FLASH_RESERVED_PART", "CONFIG_MTD_NAND_ECC_BCH",
              "CONFIG_MTD_PARTITIONED_MASTER", "CONFIG_REGULATOR", "CONFIG_BATTERY_CW2015", "CONFIG_SWITCH_GPIO",
              "CONFIG_I2C_CHARDEV", "CONFIG_USB_DWC2", "CONFIG_USB_DWC2_NEW_EXT_ID_PIN", "CONFIG_BT_HS", "CONFIG_IPV6",
              "CONFIG_USB_CONFIGFS_ECM", "CONFIG_USB_CONFIGFS_RNDIS", "CONFIG_USB_CONFIGFS_EEM"):
        if k in c:
            fail("%s must be off" % k)
    for k in ("CONFIG_PM", "CONFIG_PM_SLEEP", "CONFIG_SUSPEND", "CONFIG_CPU_PM", "CONFIG_AP80_SLEEP"):
        if (c.get(k) == "y") != pm:
            fail("%s=%s, want %s" % (k, c.get(k, "off"), "y" if pm else "off"))
    debug = "CONFIG_PM_DEBUG" in c
    if debug and not pm:
        fail("CONFIG_PM_DEBUG must be off")
    if debug != ("CONFIG_AP80_SLEEP_DEBUG" in c):
        fail("CONFIG_AP80_SLEEP_DEBUG does not follow CONFIG_PM_DEBUG")
    for k in ("CONFIG_PM_AUTOSLEEP", "CONFIG_PM_WAKELOCKS", "CONFIG_PM_TEST_SUSPEND", "CONFIG_SUSPEND_TEST",
              "CONFIG_HIBERNATION"):
        if k in c:
            fail("%s must be off" % k)
    rtc = [k for k in c if k.startswith("CONFIG_RTC_DRV_") and k != "CONFIG_RTC_DRV_AP80"]
    if rtc:
        fail("an RTC driver besides ours is on: " + " ".join(rtc))
    if level == "m1" and "CONFIG_MTD_UBI" in c:
        fail("CONFIG_MTD_UBI must be off at level m1")
    secs = int(c.get("CONFIG_AP80_HEAD_WDT_SECS", "0"))
    if not 1 <= secs <= 1424:
        fail("CONFIG_AP80_HEAD_WDT_SECS %d, want 1 to 1424" % secs)
    line = c.get("CONFIG_CMDLINE", "").strip('"')
    for w in ("panic=0", "clk_ignore_unused") + (("rdinit=/init",) if level == "m1" else ()) + (
            ("usbcore.autosuspend=-1",) if pm else ()):
        if w not in line.split():
            fail("%s missing from CONFIG_CMDLINE" % w)
    if level != "m1" and ("CONFIG_BLK_DEV_INITRD" in c or [w for w in line.split() if w.startswith("rdinit=")]):
        fail("an initramfs at level %s, where the kernel boots the rootfs" % level)
    return line, secs, debug


def uimage(path):
    d = open(path, "rb").read()
    if len(d) > UIMAGE_MAX:
        fail("uImage %d bytes, U-Boot reads %d" % (len(d), UIMAGE_MAX))
    h = struct.unpack(">7I4B32s", d[:64])
    magic, hcrc, _, dsize, load, ep, dcrc, os_, arch, typ, comp = h[:11]
    if magic != 0x27051956:
        fail("uImage magic 0x%08x" % magic)
    if zlib.crc32(d[:4] + b"\0" * 4 + d[8:64]) != hcrc:
        fail("uImage header CRC")
    if dsize != len(d) - 64 or zlib.crc32(d[64:]) != dcrc:
        fail("uImage data size or CRC")
    if (os_, arch, typ, comp, load, ep) != (5, 5, 2, 0, LOAD, LOAD):
        fail("uImage os %d arch %d type %d comp %d load 0x%x entry 0x%x" % (os_, arch, typ, comp, load, ep))
    return d, h[11].rstrip(b"\0").decode()


def head(dis, text, image, secs):
    ins = []
    for line in open(dis):
        m = re.match(r"\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)\s*(\S*)", line)
        if m:
            ins.append((int(m.group(1), 16), m.group(2), m.group(3)))
    tdr = secs * 46
    tdr = "%d" % tdr if tdr <= 0x7fff else "0x%x" % tdr
    want = [(op, arg.replace("%d", tdr)) for op, arg in HEAD]
    seq = [(op, arg) for _, op, arg in ins]
    at = next((i for i in range(len(seq)) if seq[i:i + len(want)] == want), None)
    if at is None:
        fail("the WDT arm sequence is not in the xImage head")
    end = ins[at + len(want) - 1][0] + 4
    if ins[at][0] > 0x40:
        fail("the WDT arm starts at 0x%x, not at the head start" % ins[at][0])
    t = open(text, "rb").read()
    if image[64:64 + end] != t[:end]:
        fail("the xImage payload does not start with the head and its WDT arm")
    return ins[at][0], end


def dtb(path):
    s = subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", path], check=True, capture_output=True, text=True).stdout

    def node(name):
        m = re.search(r"\n\t*%s \{(.*?)\n\t*\};" % re.escape(name), s, re.S)
        if not m:
            fail("no %s node in the DTB" % name)
        return m.group(1)

    def cells(name, prop):
        m = re.search(r"\n\t*%s = <([^>]*)>;" % re.escape(prop), node(name))
        return [int(x, 16) for x in m.group(1).split()] if m else []

    def gpio(name, prop, bank, pin, low):
        have, want = cells(name, prop), cells(bank, "phandle") + [pin, low, 0]
        if have != want:
            fail("%s %s is %s, want %s for %s %d" % (name, prop, have, want, bank, pin))
    if 'status = "disabled";' not in node("efuse@0x13540000"):
        fail("efuse@0x13540000 not disabled")
    for n, want in (("rtc@0x10003000", "hidizs,ap80-rtc"), ("pmic@34", "hidizs,ap80-axp192"),
                    ("gauge@62", "hidizs,ap80-cw2015"), ("headset-jack", "hidizs,ap80-jack"),
                    ("earpods_adc.0", "hidizs,ap80-remote"), ("bluetooth-power", "hidizs,ap80-bt")):
        if 'compatible = "%s";' % want not in node(n) or 'status = "disabled";' in node(n):
            fail("%s is not %s or is disabled" % (n, want))
    if len(re.findall(r"\n\t*pmic@", s)) != 1 or len(re.findall(r"\breg = <0x34>;", s)) != 1:
        fail("want one node at 0x34, the power chip")
    if cells("memory", "reg") != [0, 0x4000000] or cells("ramoops@13f0000", "reg") != [0x13f0000, 0x10000]:
        fail("want 64 MB of memory and the crash records in the 64 KiB at 0x13f0000")
    if 'compatible = "ramoops";' not in node("ramoops@13f0000") or "unbuffered;" not in node("ramoops@13f0000"):
        fail("ramoops@13f0000 is not an unbuffered ramoops node")
    if "clocks = " not in node("tcu@0x10002000"):
        fail("tcu node has no clocks")
    if 'compatible = "ingenic,watchdog";' not in node("watchdog@0x10002000"):
        fail("no watchdog@0x10002000")
    otg = node("otg_new@0x13500000")
    if "clocks = " not in otg or 'clock-names = "gate_otg";' not in otg:
        fail("otg_new has no gate_otg clock")
    for want in ("g-rx-fifo-size = <0x21d>;", "g-np-tx-fifo-size = <0x100>;",
                 "g-tx-fifo-size = <0x100 0x100 0x100 0x100 0x100 0x100 0x100 0x100>;"):
        if want not in otg:
            fail("otg_new FIFO layout differs from 3.10 plus tx fifo 8: no " + want)
    msc0 = node("msc@0x13450000")
    if "ingenic,removal-removable;" not in msc0 or "removal-dontcare" in msc0:
        fail("msc0 wants removal-removable")
    gpio("msc@0x13450000", "ingenic,cd-gpios", "gpb", 6, 1)
    if "voltage-ranges = <0xce4 0xd48>;" not in msc0 or "max-frequency = <0x28df2b6>;" not in msc0:
        fail("msc0 wants voltage-ranges 3300 3400 and max-frequency 42857142 as on 3.10")
    if 'dr_mode = "otg";' not in otg or "external-id-pin;" in otg:
        fail("otg_new wants dr_mode otg and no external-id-pin")
    phy = node("otg_new_phy")
    for want in ("external-vbus-detect;", "disable-sw-switch-id;", "enable-vbus-wakeup;"):
        if want not in phy:
            fail("otg_new_phy has no " + want)
    for key in ("play", "next", "previous", "power"):
        if "wakeup-source;" not in node(key):
            fail("key %s is no wake source" % key)
    for bank, pull, npul, left in SLEEP_PINS:
        low = set(range(6 if bank == "gpd" else 32)) - pull - npul - left
        for kind, want in (("low", low), ("pull", pull), ("npul", npul)):
            have = cells(bank, "ingenic,gpio-sleep-" + kind)
            if sorted(have) != sorted(want):
                fail("%s gpio-sleep-%s is %s, want %s" % (bank, kind, sorted(have), sorted(want)))
    gpio("otg_new_phy", "ingenic,vbus-dete-gpio", "gpa", 17, 0)
    gpio("otg_new_phy", "ingenic,id-dete-gpio", "gpd", 2, 1)
    gpio("otg_new_phy", "ingenic,drvvbus-gpio", "gpb", 25, 0)
    gpio("bluetooth-power", "hidizs,supply-gpio", "gpd", 4, 0)
    gpio("bluetooth-power", "hidizs,reset-gpio", "gpc", 19, 0)
    if 'status = "okay";' not in node("serial@0x10030000"):
        fail("serial@0x10030000, the Bluetooth chip's port, is not on")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", required=True)
    ap.add_argument("--ximage", required=True)
    ap.add_argument("--head-dis", required=True)
    ap.add_argument("--head-text", required=True)
    ap.add_argument("--dtb", required=True)
    ap.add_argument("--level", default="m1")
    ap.add_argument("--pm", action="store_true")
    a = ap.parse_args()
    line, secs, debug = config(a.config, a.level, a.pm)
    for p in mtdparts(line, a.level):
        print("check: " + p)
    image, name = uimage(a.ximage)
    start, end = head(a.head_dis, a.head_text, image, secs)
    dtb(a.dtb)
    print("check: cmdline " + line)
    if a.pm:
        print("check: sleep on, PM_DEBUG " + ("on" if debug else "off"))
    print("check: uImage %d bytes of %d, none at 0x%x, %s, CRCs ok" % (len(image), UIMAGE_MAX, LOAD, name))
    print("check: head WDT arm %d s at head 0x%x to 0x%x, 24 MHz / 512 / 1024" % (secs, start, end))
    print("check: dtb efuse disabled, our rtc, pmic, gauge, jack, remote and Bluetooth power, tcu clocks, "
          "watchdog node, otg gate_otg clock, otg by PA17, PD2 and PB25, uart0 on, "
          "msc0 card detect by PB6, crash records at 0x13f0000, wake by the four keys and 5 V in")


main()
