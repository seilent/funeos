import os
import re
import subprocess
import sys

rootfs, out, variant, deleted_file, manifest = sys.argv[1:6]

ROOTS = [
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
]
DIRS = ["usr/resource/fonts", "usr/resource/litegui", "usr/resource/str", "usr/resource/layout", "usr/lib/alsa-lib",
        "etc/dbus-1", "etc/bluetooth"]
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
with open(manifest) as f:
    for line in f:
        overlay.add(line.split()[0][2:])
scripts = sorted(os.path.join(d, n) for d in ("etc/init.d", "sbin") for n in os.listdir(full(d))
                 if d == "etc/init.d" or n.endswith(".sh"))

required = set()
todo = [p for p in scripts if p not in overlay and os.path.isfile(full(p))]
for r in ROOTS:
    if not os.path.lexists(full(r)):
        print(f"stockset: root {r} not in the stock rootfs")
        sys.exit(1)
    todo.append(r)
deleted = {}
with open(deleted_file) as f:
    for line in f:
        p, t = line.split()
        deleted[p[2:]] = t
for d in DIRS:
    for base, dirs, files in os.walk(full(d)):
        for n in files:
            p = os.path.relpath(os.path.join(base, n), rootfs)
            if p not in deleted:
                todo.append(p)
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
    elif p in overlay:
        bad.append(f"{p}: replaced by an overlay")
    elif p not in image:
        bad.append(f"{p}: missing from the image")
    elif image[p][1:3] != orig[p][1:3] or image_sha.get(p) != orig_sha.get(p):
        bad.append(f"{p}: differs from stock")

texts = {}
for p in sorted(required | set(scripts)):
    if os.path.isfile(full(p)) and not os.path.islink(full(p)):
        with open(full(p), "rb") as f:
            texts[p] = re.findall(rb"[\x20-\x7e]{4,}", f.read())


def names(run, b):
    return run == b or run.endswith(b"/" + b) or run.startswith(b + b" ") or b"/" + b + b" " in run or \
        b" " + b + b" " in run


for p, t in sorted(deleted.items()):
    if t == "d":
        continue
    b = os.path.basename(p).encode()
    for q, runs in texts.items():
        if any(names(r, b) for r in runs):
            bad.append(f"{p}: deleted but named by {q}")

if bad:
    print(f"stockset: {variant}: stock fallback set broken:")
    for b in bad[:20]:
        print(f"  {b}")
    sys.exit(1)
print(f"stockset: {variant}: {len(required)} stock fallback paths intact, {len(deleted)} deleted paths named by none")
