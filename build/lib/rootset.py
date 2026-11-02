import os
import re
import subprocess
import sys

rootfs, out, variant, deleted_file, manifest = sys.argv[1:6]
orphans = sys.argv[6:] == ["--orphans"]

A105_ROOTS = [
    "init", "sbin/init", "bin/sh", "etc/init.d/rcS", "etc/init.d/rcK", "etc/init.d/S10_a105_early",
    "etc/init.d/S05adb", "sbin/usb_adb_enable.sh", "etc/init.d/S92_03_start_music_player", "usr/bin/funeos.sh", "usr/bin/funeos",
    "etc/init.d/S93_a105_stockcopy", "bin/nice",
    "usr/bin/funeos-abrefill", "usr/bin/funeos-wdt", "usr/bin/funeos-fbmsg", "usr/bin/funeos-fatck", "usr/bin/funeos-syncfs",
    "usr/bin/funeos-fwsig", "usr/bin/adbd", "usr/bin/adbon", "usr/bin/umtprd", "sbin/mdev", "sbin/hwclock",
    "sbin/watchdog", "bin/mount", "bin/umount", "sbin/reboot", "sbin/poweroff", "bin/kill", "usr/bin/tail",
    "bin/dd", "usr/bin/od", "usr/bin/tr", "usr/bin/head", "bin/sed", "bin/grep", "usr/bin/killall", "usr/bin/setsid",
    "bin/sleep", "bin/cat", "bin/mkdir", "bin/ln", "bin/rm", "bin/ls", "usr/bin/awk", "usr/bin/mkfifo", "bin/pidof",
    "bin/chown", "bin/chmod",
    "usr/bin/md5sum", "usr/bin/find", "usr/bin/wc", "bin/dmesg", "usr/bin/nohup", "sbin/mkdosfs",
    "sbin/e2fsck", "sbin/mke2fs", "usr/bin/printf", "usr/bin/flock",
    "usr/libexec/funeos-wifi/funeos-wifi", "usr/libexec/funeos-wifi/udhcpc.script", "usr/sbin/wpa_supplicant",
    "sbin/insmod", "sbin/rmmod", "sbin/ifconfig", "sbin/route", "sbin/udhcpc", "bin/uname", "bin/mktemp",
    "usr/libexec/funeos-bt/funeos-bt", "usr/libexec/funeos-bt/bluetoothd", "usr/libexec/funeos-bt/bluealsad",
    "usr/bin/btattach", "usr/bin/btmgmt", "usr/bin/dbus-daemon",
]
A105_RUNTIME = ("proc/", "sys/", "dev/", "tmp/", "data/", "vendor/", "mnt/", "run/")
A105_MARKERS = {"etc/funeos/norefill"}


def a105(root):
    bad = []

    def inside(p, depth=0):
        q = os.path.join(root, p)
        if depth > 16:
            return None
        if os.path.islink(q):
            t = os.readlink(q)
            n = t.lstrip("/") if t.startswith("/") else os.path.normpath(os.path.join(os.path.dirname(p), t))
            return inside(n, depth + 1)
        return p if os.path.lexists(q) else None

    def elf(q):
        with open(q, "rb") as f:
            h = f.read(64)
            if h[:4] != b"\x7fELF":
                return None
            if h[4] != 2 or h[5] != 1 or int.from_bytes(h[18:20], "little") != 183:
                return "not aarch64"
            phoff = int.from_bytes(h[32:40], "little")
            phentsize = int.from_bytes(h[54:56], "little")
            phnum = int.from_bytes(h[56:58], "little")
            f.seek(phoff)
            for _ in range(phnum):
                t = int.from_bytes(f.read(phentsize)[:4], "little")
                if t in (2, 3):
                    return "dynamic"
        return "static"

    for p in ("etc/inittab", "etc/funeos/board", "etc/funeos/ab.conf", "etc/passwd", "etc/group", "etc/shadow"):
        if not os.path.isfile(os.path.join(root, p)):
            bad.append(f"{p}: missing")
    for p in A105_ROOTS:
        r = inside(p)
        if r is None:
            bad.append(f"{p}: missing")
        elif not os.path.isfile(os.path.join(root, r)) or not os.access(os.path.join(root, r), os.X_OK):
            bad.append(f"{p}: not an executable file")
    nelf = 0
    for base, dirs, files in os.walk(root):
        for n in dirs + files:
            q = os.path.join(base, n)
            p = os.path.relpath(q, root)
            if os.path.islink(q):
                t = os.readlink(q)
                if t.startswith("/vendor/") or t.lstrip("/").startswith(A105_RUNTIME):
                    continue
                if inside(p) is None:
                    bad.append(f"{p}: link to {t} leads nowhere")
                continue
            if not os.path.isfile(q):
                continue
            e = elf(q)
            if e is not None:
                nelf += 1
                if e != "static":
                    bad.append(f"{p}: {e}")
                continue
            with open(q, "rb") as f:
                body = f.read()
            if body.startswith(b"#!"):
                interp = body.split(b"\n", 1)[0][2:].split()[0].decode().lstrip("/")
                if inside(interp) is None:
                    bad.append(f"{p}: interpreter /{interp} missing")
                own = p.startswith("etc/init.d/") or p == "usr/bin/adbon"
                for m in re.findall(rb'\$r/([A-Za-z0-9_./-]+)', body) if own else []:
                    m = m.decode().rstrip("/")
                    if not m.startswith(A105_RUNTIME) and m not in A105_MARKERS and "$" not in m and inside(m) is None:
                        bad.append(f"{p}: names /{m}, not in the image")
                srcs = re.findall(rb'^[ \t]*\.[ \t]+"?\$r/([A-Za-z0-9_./-]+)', body, re.M)
                for m in srcs if own or p == "usr/bin/funeos.sh" else []:
                    if inside(m.decode()) is None:
                        bad.append(f"{p}: sources /{m.decode()}, not in the image")
    with open(os.path.join(root, "etc/inittab")) as f:
        for line in f:
            c = line.strip().split(":", 3)
            if len(c) == 4 and c[3] and inside(c[3].split()[0].lstrip("/")) is None:
                bad.append(f"etc/inittab: {c[3]} missing")
    if bad:
        print("rootset: a105: runtime set broken:")
        for b in bad[:20]:
            print(f"  {b}")
        sys.exit(1)
    print(f"rootset: a105: {len(A105_ROOTS)} runtime paths executable, {nelf} ELF files static aarch64, every link,"
          " interpreter and named path in the image")
    sys.exit(0)


if variant == "a105":
    a105(rootfs)

ROOTS = {
    "adb": [
        "usr/bin/hiby_player", "usr/bin/hiby_player.sh", "usr/bin/sys_server", "usr/bin/early_mount",
        "bin/ntfs-3g", "bin/mount.exfat-fuse", "lib/libfuse.so.2.9.4",
        "sbin/wpa_supplicant", "sbin/wpa_cli", "sbin/airkiss", "sbin/akiss", "sbin/wifi_on.sh", "sbin/wifi_off.sh",
        "bin/iw",
        "usr/bin/bt_init", "usr/bin/bt_done", "usr/bin/bt_enable", "usr/bin/bt_disable", "usr/bin/bt_codec",
        "usr/bin/bt_ldac", "usr/bin/bt_deamon", "usr/bin/bt_suspend", "usr/bin/bt_resume", "usr/sbin/bluetoothd",
        "usr/bin/bt-agent", "usr/bin/bt-monitor", "usr/bin/bt-media", "usr/bin/bt-adapter", "usr/bin/bt-device",
        "usr/bin/bccmd", "usr/bin/hciattach", "usr/sbin/hciconfig", "usr/bin/sa_config", "usr/bin/dbus-daemon",
        "usr/bin/dbus-uuidgen", "etc/csr8811.psr",
        "sbin/adbd", "sbin/adbserver.sh", "sbin/kill_adbserver.sh", "bin/busybox", "linuxrc", "etc/inittab",
        "usr/bin/recovery_all.sh", "usr/sbin/ubimkvol",
    ],
    "player": [
        "bin/busybox", "linuxrc", "etc/inittab", "sbin/adbd", "sbin/adbserver.sh", "sbin/kill_adbserver.sh",
        "usr/bin/dbus-daemon", "usr/bin/bccmd", "usr/bin/hciattach", "usr/bin/sa_config", "etc/csr8811.psr",
        "usr/resource/fonts/default.otf", "usr/resource/fonts/Korean.ttf",
        "usr/bin/sys_server", "usr/bin/early_mount", "bin/ntfs-3g", "bin/mount.exfat-fuse", "lib/libfuse.so.2.9.4",
        "sbin/wpa_supplicant", "sbin/wpa_cli", "sbin/airkiss", "sbin/akiss", "sbin/wifi_on.sh", "sbin/wifi_off.sh",
        "bin/iw", "usr/bin/recovery_all.sh", "usr/sbin/ubimkvol", "usr/bin/amixer", "usr/bin/aplay",
        "etc/asound.conf", "bin/mkfs.fat", "bin/mkfs.vfat", "bin/kill", "sbin/reboot", "sbin/poweroff", "usr/bin/tail",
    ],
    "v1": [
        "bin/busybox", "linuxrc", "etc/inittab", "etc/profile", "etc/init.d/adb/S440adb", "sbin/adbserver.sh",
        "usr/bin/adbd", "usr/bin/adbon", "usr/bin/adboff", "usr/bin/usb_dev_mass_storage.sh", "usr/bin/bootmode.sh",
        "usr/bin/recovery_all.sh", "usr/sbin/flash_erase", "usr/sbin/nandwrite", "usr/bin/mount_ubifs.sh",
        "usr/sbin/ubiattach", "usr/sbin/ubimkvol", "usr/bin/brcm_patchram_plus", "usr/sbin/wpa_supplicant",
        "usr/sbin/wpa_cli", "etc/wpa_supplicant.conf", "usr/bin/dbus-daemon", "usr/bin/cmd_jpeg_display",
        "usr/bin/amixer", "usr/sbin/alsactl", "sbin/mkdosfs", "usr/bin/md5sum", "lib/libgcc_s.so.1",
        "usr/bin/uac_device_config.sh", "usr/resource/fonts/default.otf", "usr/resource/fonts/Korean.ttf",
        "usr/resource/fonts/Thai.ttf",
    ],
    "r1": [
        "bin/busybox", "linuxrc", "etc/inittab", "etc/profile", "etc/init.d/adb/S440adb", "sbin/adbserver.sh",
        "usr/bin/adbd", "usr/bin/adbon", "usr/bin/adboff", "usr/bin/usb_dev_mass_storage.sh", "usr/bin/bootmode.sh",
        "usr/bin/recovery_all.sh", "usr/sbin/flash_erase", "usr/sbin/nandwrite", "usr/bin/mount_ubifs.sh",
        "usr/sbin/ubiattach", "usr/sbin/ubimkvol", "usr/bin/brcm_patchram_plus", "usr/sbin/wpa_supplicant",
        "usr/sbin/wpa_cli", "etc/wpa_supplicant.conf", "usr/bin/dbus-daemon", "usr/bin/cmd_jpeg_display",
        "usr/bin/amixer", "usr/sbin/alsactl", "sbin/mkdosfs", "usr/bin/md5sum", "lib/libgcc_s.so.1",
        "usr/bin/uac_device_config.sh", "usr/resource/fonts/default.otf", "usr/resource/fonts/Korean.ttf",
        "usr/resource/fonts/Thai.ttf",
    ],
}
DIRS = {
    "adb": ["usr/resource/fonts", "usr/resource/litegui", "usr/resource/str", "usr/resource/layout",
            "usr/lib/alsa-lib", "etc/dbus-1", "etc/bluetooth"],
    "player": ["firmware"],
    "v1": ["module_driver", "etc/ota_bin", "lib/firmware/bt_bcm", "lib/firmware/wifi_bcm", "etc/dbus-1"],
    "r1": ["module_driver", "etc/ota_bin", "lib/firmware/bt_bcm", "lib/firmware/wifi_bcm", "etc/dbus-1"],
}
BOOT = {
    "player": ["etc/init.d/S35_funeos_data", "etc/init.d/S36_funeos_logo"], "v1": ["etc/init.d/S35_funeos_data"],
    "r1": ["etc/init.d/S35_funeos_data"],
}
OVERLAYS = {"v1": ["build/v1/rootfs"], "r1": ["build/r1/rootfs"], "x1600": ["build/x1600/rootfs"],
            "kernel": ["kernel/rootfs"], "player": ["build/rootfs", "build/ap80/rootfs"], "adb": ["build/ap80/adb"]}
REPLACED_OK = {
    "v1": {"lib/firmware/wifi_bcm/nvram_ap6212a.txt", "module_driver/leds_sgm31324_add.sh", "etc/init.d/adb/S440adb",
           "usr/bin/bootmode.sh", "usr/sbin/flash_erase", "usr/sbin/nandwrite", "usr/sbin/ubiattach",
           "usr/sbin/ubimkvol", "bin/busybox", "module_driver/driver_default_init_script.sh"},
    "r1": {"etc/logo.jpeg", "module_driver/lcd_lg35583.sh", "etc/init.d/adb/S440adb",
           "lib/firmware/wifi_bcm/nvram_ap6212a.txt", "usr/bin/bootmode.sh", "usr/sbin/flash_erase", "usr/sbin/nandwrite",
           "usr/sbin/ubiattach", "usr/sbin/ubimkvol", "bin/busybox",
           "module_driver/driver_default_init_script.sh"},
}
NAMED_OK = {
    "player": {
        "usr/bin/sys_server": {"usr/bin/bt-adapter", "usr/bin/bt-connect", "usr/bin/bt-control", "usr/bin/bt-device",
                               "usr/bin/bt_deamon", "usr/bin/bt_disable", "usr/bin/bt_enable"},
    },
    "v1": {
        "overlay usr/libexec/funeos-bt/funeos-bt": {"usr/bin/hciattach"},
    },
    "r1": {
        "overlay usr/libexec/funeos-bt/funeos-bt": {"usr/bin/hciattach"},
    },
}
SVC_DIR = "usr/libexec/funeos-svc"
SVC_VARIANTS = {"v1", "r1"}
if variant not in ROOTS:
    print(f"rootset: no runtime set for variant {variant}")
    sys.exit(1)
LIBDIRS = ["lib", "usr/lib", "usr/lib/alsa-lib"]
DLOPEN = re.compile(rb"lib[A-Za-z0-9_+\-.]*\.so(?:\.[0-9]+)*")


def full(p):
    return os.path.join(rootfs, p)


def is_elf(p):
    try:
        with open(full(p), "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def needed(p):
    r = subprocess.run(["readelf", "-d", full(p)], capture_output=True, text=True)
    return re.findall(r"Shared library: \[([^\]]+)\]", r.stdout)


def resolve(name):
    found = []
    for d in LIBDIRS:
        p = os.path.join(d, name)
        while os.path.lexists(full(p)):
            found.append(p)
            if not os.path.islink(full(p)):
                return found
            t = os.readlink(full(p))
            p = os.path.normpath(os.path.join(os.path.dirname(p), t)) if not t.startswith("/") else t.lstrip("/")
    return found


overlay = set()
sources = {}
with open(manifest) as f:
    for line in f:
        c = line.split()
        overlay.add(c[0][2:])
        sources[c[0][2:]] = c[3]
scripts = sorted(os.path.join(d, n) for d in ("etc/init.d", "sbin") for n in os.listdir(full(d))
                 if d == "etc/init.d" or n.endswith(".sh"))

deleted = {}
with open(deleted_file) as f:
    for line in f:
        p, t = line.rstrip("\n").rsplit(" ", 1)
        deleted[p[2:]] = t
required = set()
todo = [p for p in scripts if p not in overlay and p not in deleted and os.path.isfile(full(p))]
for r in ROOTS[variant]:
    if not os.path.lexists(full(r)):
        print(f"rootset: root {r} not in the stock rootfs")
        sys.exit(1)
    todo.append(r)
for d in DIRS[variant]:
    for base, dirs, files in os.walk(full(d)):
        for n in files:
            todo.append(os.path.relpath(os.path.join(base, n), rootfs))
while todo:
    p = todo.pop()
    if p in required:
        continue
    required.add(p)
    if os.path.islink(full(p)):
        t = os.readlink(full(p))
        todo.append(os.path.normpath(os.path.join(os.path.dirname(p), t)) if not t.startswith("/") else t.lstrip("/"))
        continue
    if not is_elf(p):
        continue
    names = set(needed(p))
    if p in ("usr/bin/hiby_player", "usr/bin/sys_server") or p.startswith("usr/lib/alsa-lib"):
        with open(full(p), "rb") as f:
            names |= {m.decode() for m in DLOPEN.findall(f.read())}
    for n in names:
        todo.extend(resolve(n))

if orphans:
    rows = []
    for base, dirs, files in os.walk(rootfs):
        for n in files:
            p = os.path.relpath(os.path.join(base, n), rootfs)
            if p not in required and p not in overlay and p not in deleted and \
                    not any(p.startswith(d + "/") for d, t in deleted.items() if t == "d"):
                rows.append((os.lstat(full(p)).st_size, p))
    for size, p in sorted(rows, reverse=True):
        print(f"{size}\t{p}")
    sys.exit(0)


def listing(name):
    rows = {}
    with open(os.path.join(out, name + ".list")) as f:
        for line in f:
            c = line.rstrip("\n").split("\t")
            rows[c[0][2:]] = c
    sums = {}
    with open(os.path.join(out, name + ".sha")) as f:
        for line in f:
            s, p = line.rstrip("\n").split("  ", 1)
            sums[p[2:]] = s
    return rows, sums


orig, orig_sha = listing("orig")
image, image_sha = listing(variant)
bad = []
for p in sorted(required):
    if p in deleted:
        bad.append(f"{p}: deleted")
    elif p in overlay and sources[p] != "kernel" and p not in REPLACED_OK.get(variant, ()):
        bad.append(f"{p}: replaced by an overlay")
    elif p in overlay:
        continue
    elif p not in image:
        bad.append(f"{p}: missing from the image")
    elif image[p][1] != orig[p][1] or int(image[p][2], 8) != int(orig[p][2], 8) & 0o1777 or \
            image_sha.get(p) != orig_sha.get(p):
        bad.append(f"{p}: differs from stock")
for p in BOOT.get(variant, ()):
    if p not in overlay or p not in image or image[p][1] != "f" or not int(image[p][2], 8) & 0o111:
        bad.append(f"{p}: boot script not an executable overlay file in the image")

repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
with open(os.path.join(repo, "build", "lib", "svc.txt")) as f:
    listed = {line.split()[0] for line in f if line.strip()}
helpers = {}
for p in sorted(overlay):
    if not p.startswith(SVC_DIR + "/"):
        continue
    parts = p[len(SVC_DIR) + 1:].split("/")
    if variant not in SVC_VARIANTS or parts[0] not in listed:
        bad.append(f"{p}: helper path of no build/lib/svc.txt helper for {variant}")
    elif len(parts) > 2:
        bad.append(f"{p}: not a helper file")
    elif len(parts) == 2:
        helpers.setdefault(parts[0], set()).add(parts[1])
for i, names in sorted(helpers.items()):
    exe = f"{SVC_DIR}/{i}/funeos-{i}"
    if names != {f"funeos-{i}", "manifest"}:
        bad.append(f"{SVC_DIR}/{i}: holds {sorted(names)}, want funeos-{i} and manifest")
    elif exe not in image or image[exe][1] != "f" or int(image[exe][2], 8) & 0o7777 != 0o755:
        bad.append(f"{exe}: helper not an 0755 file in the image")

texts = {}
for p in sorted(required | {q for q in scripts if q not in overlay and q not in deleted}):
    if os.path.isfile(full(p)) and not os.path.islink(full(p)):
        with open(full(p), "rb") as f:
            texts[p] = re.findall(rb"[\x20-\x7e]{4,}", f.read())
own = {os.path.basename(p) for p in sources}
for p, src in sorted(sources.items()):
    q = next((q for q in (os.path.join(repo, d, p) for d in OVERLAYS.get(src, ())) if os.path.isfile(q)), "")
    if q and not os.path.islink(q):
        with open(q, "rb") as f:
            body = f.read()
        if body.startswith(b"#!"):
            texts["overlay " + p] = re.findall(rb"[\x20-\x7e]{4,}", body)


def names(run, b):
    return run == b or run.endswith(b"/" + b) or run.startswith(b + b" ") or b"/" + b + b" " in run or \
        b" " + b + b" " in run


def named(runs):
    out = set()
    for r in runs:
        parts = r.split(b" ")
        out.add(r)
        out.add(r.rsplit(b"/", 1)[-1])
        out.update(parts[1:-1])
        out.update(x.rsplit(b"/", 1)[-1] for x in parts[:-1])
    return out


words = {q: named(runs) for q, runs in texts.items()}
for p, t in sorted(deleted.items()):
    if t == "d" or variant in ("v1", "r1") and os.path.dirname(p) in deleted:
        continue
    b = os.path.basename(p).encode()
    for q, runs in texts.items():
        if p in NAMED_OK.get(variant, {}).get(q, ()):
            continue
        if q.startswith("overlay ") and b.decode() in own:
            continue
        if (b in words[q] if b" " not in b and b"/" not in b else any(names(r, b) for r in runs)):
            bad.append(f"{p}: deleted but named by {q}")

if bad:
    print(f"rootset: {variant}: runtime set broken:")
    for b in bad[:20]:
        print(f"  {b}")
    sys.exit(1)
print(f"rootset: {variant}: {len(required)} runtime paths intact, {len(deleted)} deleted paths named by none")
