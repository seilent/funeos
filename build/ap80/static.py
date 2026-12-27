import os
import re
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "lib"))
from shparse import applet_table, path_resolve

root = sys.argv[1]
bad = []
elfs = links = 0


def dynamic(d):
    if d[4:6] != b"\1\1":
        return "not a 32 bit little endian ELF file"
    at = struct.unpack_from("<I", d, 28)[0]
    size, n = struct.unpack_from("<HH", d, 42)
    kinds = {struct.unpack_from("<I", d, at + i * size)[0] for i in range(n)}
    return " and ".join(w for k, w in ((3, "INTERP"), (2, "DYNAMIC")) if k in kinds)


with open(os.path.join(root, "bin/busybox"), "rb") as f:
    applets = applet_table(f.read())
if not applets:
    sys.exit("static: no applet table in bin/busybox")
for a in ("linuxrc", "init", "sh", "mdev", "mkdosfs", "udhcpd", "ip"):
    if a not in applets:
        bad.append(f"bin/busybox: no {a} applet")
for base, dirs, files in os.walk(root):
    for n in sorted(dirs + files):
        q = os.path.join(base, n)
        p = os.path.relpath(q, root)
        if re.match(r"ld[-.].*so", n) or re.search(r"\.so(\.[0-9]+)*$", n):
            bad.append(f"{p}: a loader or a shared library")
        if os.path.islink(q):
            if path_resolve(root, p) == "bin/busybox":
                links += 1
                if n not in applets:
                    bad.append(f"{p}: bin/busybox has no {n} applet")
            continue
        if not os.path.isfile(q):
            continue
        with open(q, "rb") as f:
            d = f.read(4)
            if d != b"\x7fELF":
                continue
            d += f.read()
        elfs += 1
        why = dynamic(d)
        if why:
            bad.append(f"{p}: {why}")
if bad:
    print("static: the packed rootfs needs files it does not have:")
    for b in bad:
        print(f"  {b}")
    sys.exit(1)
print(f"static: {elfs} ELF files with no INTERP and no DYNAMIC, no loader and no shared library,"
      f" {links} links to bin/busybox named in its {len(applets)} applets")
