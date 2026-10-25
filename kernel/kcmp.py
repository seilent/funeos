import hashlib
import re
import struct
import sys
import zlib

UTS = 65


def gzip_header(data, i, path):
    flags = data[i + 3]
    j = i + 10
    if flags & 0x04:
        if j + 2 > len(data):
            sys.exit(f"kcmp: gzip header extra field truncated in {path}")
        j += 2 + struct.unpack("<H", data[j:j + 2])[0]
    for bit in (0x08, 0x10):
        if flags & bit:
            end = data.find(b"\0", j)
            if end < 0:
                sys.exit(f"kcmp: gzip header field 0x{bit:02x} not terminated in {path}")
            j = end + 1
    if flags & 0x02:
        j += 2
    if j > len(data):
        sys.exit(f"kcmp: gzip header truncated in {path}")
    return j, flags


def image(path):
    data = open(path, "rb").read()
    i = data.find(b"\x1f\x8b\x08")
    if i < 0:
        sys.exit(f"kcmp: no gzip stream in {path}")
    z = zlib.decompressobj(31)
    raw = z.decompress(data[i:])
    end, flags = gzip_header(data, i, path)
    head = bytearray(data[:end])
    if i >= 64 and head[:4] == b"\x27\x05\x19\x56":
        head[4:16] = bytes(12)
        head[24:28] = bytes(4)
    head[i + 4:i + 8] = bytes(4)
    if flags & 0x02:
        head[end - 2:end] = bytes(2)
    n = len(data) - i - len(z.unused_data)
    size = struct.pack("<HBBHBB", n >> 16, 0x05, 0x3C, n & 0xFFFF, 0xA5, 0x34)
    at = find(bytes(head), size)
    if len(at) != 1:
        sys.exit(f"kcmp: {len(at)} lui/ori pairs loading the gzip length {n} in the {path} decompressor, want 1")
    head[at[0]:at[0] + 2] = bytes(2)
    head[at[0] + 4:at[0] + 6] = bytes(2)
    if z.unused_data.strip(b"\0"):
        sys.exit(f"kcmp: bytes other than zero after the gzip stream in {path}")
    return raw, bytes(head)


def find(raw, pattern):
    if isinstance(pattern, bytes):
        pattern = re.escape(pattern)
    return [m.start() for m in re.finditer(pattern, raw)]


def one(raw, pattern, what, path):
    hits = find(raw, pattern)
    if len(hits) != 1:
        sys.exit(f"kcmp: {len(hits)} {what} in {path}, want 1")
    return hits[0]


def regions(raw, path):
    notes = find(raw, struct.pack("<III", 4, 20, 3) + b"GNU\0")
    if not notes:
        sys.exit(f"kcmp: no GNU build id note in {path}")
    banner = one(raw, re.compile(rb"Linux version [0-9]"), "linux_banner strings", path)
    end = raw.index(b"\0", banner)
    proc = one(raw, b"%s version %s (", "linux_proc_banner strings", path)
    uts = one(raw, b"Linux".ljust(UTS, b"\0") + b"(none)".ljust(UTS, b"\0"), "init_uts_ns names", path) + 3 * UTS
    r = {f"build id {i + 1}": (n + 16, n + 36) for i, n in enumerate(notes)}
    r.update({"linux_banner": (banner, end), "linux_proc_banner": (proc, raw.index(b"\0", proc)),
              "init_uts_ns version": (uts, uts + UTS)})
    return r


def dtb(raw):
    for m in re.finditer(b"\xd0\x0d\xfe\xed", raw):
        size = struct.unpack(">I", raw[m.start() + 4:m.start() + 8])[0]
        if 1000 < size < 200000:
            return hashlib.md5(raw[m.start():m.start() + size]).hexdigest()
    return None


def text(raw, r):
    return raw[r[0]:r[1]].rstrip(b"\0").decode(errors="replace").strip()


def stop(why):
    for x in bad + [why]:
        print(f"kcmp: FAIL {x}")
    sys.exit(1)


a_path, b_path = sys.argv[1:3]
(a, oa), (b, ob) = image(a_path), image(b_path)
bad = []
print(f"kcmp: {a_path} {len(a)} bytes, {b_path} {len(b)} bytes")
if oa != ob:
    bad.append("the bytes before the compressed data differ (beyond the uImage CRCs, time and size, the gzip time and the decompressor's gzip length)")
if len(a) != len(b):
    stop("lengths differ")
ra, rb = regions(a, a_path), regions(b, b_path)
allowed = []
if list(ra) != list(rb):
    stop(f"regions {' '.join(ra)} and {' '.join(rb)}")
for name in ra:
    if ra[name][0] != rb[name][0]:
        bad.append(f"{name} at 0x{ra[name][0]:x} and 0x{rb[name][0]:x}")
    r = (ra[name][0], max(ra[name][1], rb[name][1]))
    allowed.append(r)
    show = a[r[0]:r[1]].hex() if name.startswith("build id") else text(a, r)
    other = b[r[0]:r[1]].hex() if name.startswith("build id") else text(b, r)
    print(f"kcmp: {name} at 0x{r[0]:x}, {r[1] - r[0]} bytes: '{show}' and '{other}'")
da, db = dtb(a), dtb(b)
print(f"kcmp: device tree md5 {da} and {db}")
if da is None or da != db:
    bad.append("device tree differs or is missing")
runs = []
inside = 0
i = 0
n = len(a)
while i < n:
    if a[i] == b[i]:
        i += 1
        continue
    j = i
    while j < n and a[j] != b[j]:
        j += 1
    if any(lo <= i and j <= hi for lo, hi in allowed):
        inside += j - i
    else:
        runs.append((i, j))
    i = j
for lo, hi in runs[:20]:
    bad.append(f"0x{lo:x} to 0x{hi:x}: {hi - lo} bytes differ outside the version regions")
if len(runs) > 20:
    bad.append(f"{len(runs) - 20} more runs outside the version regions")
if bad:
    stop(bad.pop())
print(f"kcmp: ok, {inside} bytes differ, all inside the build id notes, linux_banner, linux_proc_banner and init_uts_ns version")
