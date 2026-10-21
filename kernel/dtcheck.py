import hashlib
import re
import struct
import subprocess
import sys
import tempfile
import zlib

ximage, stock = sys.argv[1:3]
NODE = "\treserved-memory {"
WANT_PARENT = ["#address-cells = <0x01>;", "#size-cells = <0x01>;", "ranges;"]
WANT_CHILD = "ramoops@3ff0000 {"
WANT_RAMOOPS = ['compatible = "ramoops";', "reg = <0x3ff0000 0x10000>;"]


def fail(why):
    print(f"dtcheck: {why}")
    sys.exit(1)


data = open(ximage, "rb").read()
start = data.find(b"\x1f\x8b\x08")
if start < 0:
    fail("no gzip stream in the xImage")
raw = zlib.decompressobj(31).decompress(data[start:])
for m in re.finditer(b"\xd0\x0d\xfe\xed", raw):
    size = struct.unpack(">I", raw[m.start() + 4:m.start() + 8])[0]
    if 1000 < size < 200000:
        dtb = raw[m.start():m.start() + size]
        break
else:
    fail("no device tree in the xImage")

with tempfile.NamedTemporaryFile(suffix=".dtb") as f:
    f.write(dtb)
    f.flush()
    text = subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", "-o", "-", f.name], capture_output=True,
                          check=True).stdout.decode().replace("\\0", '", "')
lines = text.split("\n")
starts = [i for i, l in enumerate(lines) if l == NODE]
if len(starts) != 1:
    fail(f"{len(starts)} /reserved-memory nodes, want 1")
a = starts[0]
b = next((i for i in range(a + 1, len(lines)) if lines[i] == "\t};"), None)
if b is None:
    fail("/reserved-memory has no end")
body = lines[a + 1:b]
top = [l.strip() for l in body if l.startswith("\t\t") and not l.startswith("\t\t\t")]
for w in WANT_PARENT:
    if w not in top:
        fail(f"/reserved-memory lacks '{w}'")
if WANT_CHILD not in top:
    fail("no /reserved-memory/ramoops@3ff0000")
c = body.index("\t\t" + WANT_CHILD)
child = []
for l in body[c + 1:]:
    if l == "\t\t};":
        break
    child.append(l.strip())
for w in WANT_RAMOOPS:
    if w not in child:
        fail(f"ramoops@3ff0000 lacks '{w}'")
if a > 0 and lines[a - 1] == "":
    a -= 1
rest = "\n".join(lines[:a] + lines[b + 1:])
if rest != open(stock).read():
    fail("the device tree without /reserved-memory differs from stock")
print(f"check: dtb stock+ramoops {hashlib.md5(dtb).hexdigest()}")
