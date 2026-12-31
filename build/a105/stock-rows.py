import hashlib
import os
import subprocess
import sys

repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
if len(sys.argv) not in (3, 4, 5):
    sys.exit("usage: python3 build/a105/stock-rows.py OTA_DIR OUT [STOCK_TXT [VENDOR_FW_TXT]]")
ota, dest = sys.argv[1:3]
table = sys.argv[3] if len(sys.argv) > 3 else os.path.join(repo, "build/a105/stock.txt")
vfw = sys.argv[4] if len(sys.argv) > 4 else os.path.join(repo, "kernel/boards/a105/vendor-fw.txt")

MODELS = [f"icx1293_{i:03d}" for i in range(6)]
IMAGES = [("m4_os.img", 40960), ("vendor.img", 209715200)]
RELOCK = [("vbmeta", 4096), ("boot", 50331648), ("dtbo", 4194304), ("system", 3145728000), ("vendor", 209715200),
          ("bootloader", 6963200)]
KINDS = {"version", "m4_os.img", "vendor.img", "also", "relock", "part", "bootb"}


def stop(why):
    sys.exit(f"stock-rows: {why}")


def debugfs(img, path):
    r = subprocess.run(["debugfs", "-R", f"cat {path}", img], capture_output=True)
    return r.stdout


def prop(img, path, key):
    for line in debugfs(img, path).decode(errors="replace").splitlines():
        if line.startswith(key + "="):
            return line[len(key) + 1:].strip()
    stop(f"no {key} in {path} of {img}")


def service(d):
    sums = {}
    for line in open(os.path.join(d, "md5.txt")):
        f = line.split()
        if len(f) == 2:
            sums[f[1]] = f[0]
    want = {n: b for n, b in IMAGES}
    want.update({n + ".img": b for n, b in RELOCK})
    for name, size in want.items():
        p = os.path.join(d, name)
        if name not in sums:
            stop(f"{d}/md5.txt has no {name}")
        have = os.stat(p).st_size
        if have != size:
            stop(f"{p} is {have} bytes, its row length is {size}")
    vendor = os.path.join(d, "vendor.img")
    model = prop(vendor, "/build.prop", "ro.product.vendor.name")
    if model not in MODELS:
        stop(f"{d}: model id {model}, want icx1293_000 to icx1293_005")
    version = prop(os.path.join(d, "system.img"), "/system/build.prop", "ro.build.display.id")
    for line in open(vfw):
        _, target, md5 = line.split()
        data = debugfs(vendor, "/" + target)
        if not data:
            stop(f"{model} ({d}): /vendor/{target} missing")
        if hashlib.md5(data).hexdigest() != md5:
            stop(f"{model} ({d}): /vendor/{target} md5 {hashlib.md5(data).hexdigest()}, {vfw} has {md5}")
    rows = [f"{model} version {version}"]
    rows += [f"{model} {n} {sums[n]} {b}" for n, b in IMAGES]
    rows += [f"{model} relock {n} {b} {sums[n + '.img']}" for n, b in RELOCK]
    return model, version, rows, sums


old = [line.split() for line in open(table) if line.strip()]
for r in old:
    if len(r) < 3 or r[1] not in KINDS or (r[1] == "bootb" and len(r) != 4) or (r[1] == "also" and len(r) != 6):
        stop(f"{table}: row {' '.join(r)} not known")
parts = [r for r in old if r[0] == MODELS[0] and r[1] == "part"]
if len(parts) != 28:
    stop(f"{table}: {len(parts)} part rows for {MODELS[0]}, want 28")

got = {}
for d in sorted(os.listdir(ota)):
    if not d.startswith("img") or not os.path.isfile(os.path.join(ota, d, "md5.txt")):
        continue
    model, version, rows, sums = service(os.path.join(ota, d))
    if model in got and got[model][1] != rows:
        stop(f"{model}: {got[model][0]} and {d} differ")
    got.setdefault(model, (d, rows, version, [], sums))[3].append(d[3:])
for m in MODELS:
    if m not in got:
        stop(f"no service in {ota} for {m}")

out = []
for m in MODELS:
    _, rows, version, _, sums = got[m]
    for r in old:
        if r[0] == m and r[1] in ("m4_os.img", "vendor.img") and r[2] != sums[r[1]]:
            stop(f"{table}: {m} {r[1]} {r[2]} differs from the OTA")
    boot = sums["boot.img"]
    bootb = [r for r in old if r[0] == m and r[1] == "bootb"]
    for r in bootb:
        if r[3].startswith("stock-") and r[2] != boot:
            stop(f"{table}: bootb {r[2]} {r[3]} is not {m}'s stock boot {boot}")
    also = [" ".join(r) for r in old if r[0] == m and r[1] == "also"]
    out += rows[:3] + also + rows[3:]
    out += [" ".join([m] + r[1:]) for r in parts]
    out += [" ".join(r) for r in bootb]
with open(dest + ".tmp", "w") as f:
    f.write("\n".join(out) + "\n")
os.replace(dest + ".tmp", dest)
for m in MODELS:
    _, rows, version, svc, _ = got[m]
    print(f"stock-rows: {m} from service {', '.join(svc)}, {version}", file=sys.stderr)
    for r in rows[1:]:
        print(f"    {r}", file=sys.stderr)
