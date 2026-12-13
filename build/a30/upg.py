import hashlib
import lzma
import os
import re
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkboot

HEAD = 4096
NAMES = ("heads", "windows", "bootimg", "tee", "android")
CAPS = (65536, 4096, 0x1000000, 0x500000, 0x32000000)
PARTS = {"bootimg": 0x1000000, "tee1": 0x500000, "tee2": 0x500000, "android": 0x32000000}
WINDOW = 64 << 20
RELEASE_AT = 24 + 64 * len(NAMES)
MAGICS = ("FNA030U1", "FNA040U1", "FNA050U1")


def die(msg):
    raise SystemExit("upg: " + msg)


def sha_file(path, off=0, n=None):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        f.seek(off)
        left = os.path.getsize(path) - off if n is None else n
        while left:
            b = f.read(min(left, 1 << 20))
            if not b:
                die("%s is shorter than %d" % (path, off + n))
            h.update(b)
            left -= len(b)
    return h.hexdigest()


def tee_len(d):
    magic, n = struct.unpack_from("<II", d, 0)
    if magic != mkboot.MTK_MAGIC:
        die("no MTK header in the TEE")
    return -(-(512 + n) // 2048) * 2048


def head_rows(boot, tee, system):
    b = open(boot, "rb").read()
    t = open(tee, "rb").read()
    be, tl = mkboot.parse_boot(b)["end"], tee_len(t)
    if be > len(b) or tl > len(t) or b[be:].strip(b"\0") or t[tl:].strip(b"\0"):
        die("%s or %s holds bytes past its head length" % (boot, tee))
    st = hashlib.sha256(t[:tl]).hexdigest()
    return [("bootimg", be, hashlib.sha256(b[:be]).hexdigest()), ("tee1", tl, st), ("tee2", tl, st),
            ("android", os.path.getsize(system), sha_file(system))]


def parse_heads(text, where):
    rows, ids = [], []
    lines = text.split("\n")
    if lines[-1] != "":
        die("%s does not end in a newline" % where)
    for no, line in enumerate(lines[:-1], 1):
        f = line.split(" ")
        ok = len(f) == 6 and re.fullmatch(r"[A-Za-z0-9._+-]+", f[0]) and f[1] in ("sony", "funeos") and \
            re.fullmatch(r"0|[1-9][0-9]{0,9}", f[2]) and f[3] in PARTS and re.fullmatch(r"[1-9][0-9]*", f[4]) and \
            re.fullmatch(r"[0-9a-f]{64}", f[5])
        if not ok or int(f[4]) > PARTS[f[3]]:
            die("%s:%d: bad heads row %r" % (where, no, line))
        rows.append((f[0], f[1], int(f[2]), f[3], int(f[4]), f[5]))
    for i in range(0, len(rows), 4):
        g = rows[i:i + 4]
        if len(g) != 4 or {r[0] for r in g} != {g[0][0]} or {r[1:3] for r in g} != {g[0][1:3]} or \
                [r[3] for r in g] != list(PARTS) or g[0][0] in ids:
            die("%s: rows %d to %d are not one id's bootimg, tee1, tee2 and android" % (where, i + 1, i + 4))
        ids.append(g[0][0])
    seqs = [r[2] for r in rows[::4] if r[1] == "funeos"]
    if seqs != sorted(set(seqs)):
        die("%s: funeos rows are not in rising seq order" % where)
    return rows


def text_of(rows):
    return "".join("%s %s %d %s %d %s\n" % r for r in rows)


def read_upg(path, magic):
    d = open(path, "rb").read(HEAD)
    if len(d) != HEAD or d[:8] != magic.encode():
        die("%s is not a %s container" % (path, magic))
    ver, count, seq = struct.unpack_from("<IIQ", d, 8)
    if ver != 2 or count != len(NAMES) or struct.unpack_from("<I", d, HEAD - 4)[0] != zlib.crc32(d[:HEAD - 4]):
        die("%s: version %d, entry count %d or header crc" % (path, ver, count))
    ents = []
    at = HEAD
    for i, n in enumerate(NAMES):
        e, off, size, sha = struct.unpack_from("<16sQQ32s", d, 24 + 64 * i)
        if e.rstrip(b"\0").decode() != n or e[len(n):].strip(b"\0") or off != at or not 0 < size <= CAPS[i]:
            die("%s: entry %d is %r at %d size %d, want %s at %d within %d" % (path, i, e, off, size, n, at, CAPS[i]))
        ents.append((n, off, size, sha.hex()))
        at += -(-size // HEAD) * HEAD
    rel = d[RELEASE_AT:RELEASE_AT + 64]
    name = rel.rstrip(b"\0")
    if not name or b"\0" in name or not all(0x21 <= c <= 0x7e for c in name) or d[RELEASE_AT + 64:HEAD - 4].strip(b"\0"):
        die("%s: release name %r or reserved header bytes" % (path, rel))
    if os.path.getsize(path) != at:
        die("%s: %d bytes, the entries end at %d" % (path, os.path.getsize(path), at))
    return {"seq": seq, "release": name.decode(), "entries": ents}


def entry_bytes(path, ent):
    with open(path, "rb") as f:
        f.seek(ent[1])
        b = f.read(ent[2])
    if hashlib.sha256(b).hexdigest() != ent[3]:
        die("%s: entry %s does not match its sha256" % (path, ent[0]))
    return b


def kernel_release(boot):
    k = mkboot.parse_boot(open(boot, "rb").read())["kernel"]
    _, z = mkboot.mtk_split(k, b"KERNEL")
    i = 0
    while True:
        i = z.find(b"\xfd7zXZ\x00", i)
        if i < 0:
            die("%s: no xz stream in the kernel decompresses" % boot)
        try:
            raw = lzma.LZMADecompressor(format=lzma.FORMAT_XZ).decompress(z[i:])
            break
        except lzma.LZMAError:
            i += 1
    m = re.search(rb"Linux version ([!-~]{1,64}) \(", raw)
    if not m:
        die("%s: no Linux version banner in the kernel" % boot)
    return m.group(1).decode()


def windows(system):
    size = os.path.getsize(system)
    rows = []
    for i, off in enumerate(range(0, size, WINDOW)):
        n = min(WINDOW, size - off)
        rows.append("%d %d %d %s\n" % (i, off, n, sha_file(system, off, n)))
    return "".join(rows)


def want_heads(committed, prev, magic, version, seq, own):
    base = parse_heads(open(committed).read(), committed)
    if prev:
        p = read_upg(prev, magic)
        rows = parse_heads(entry_bytes(prev, p["entries"][0]).decode(), prev + " heads")
        extra = [r for r in base if r not in rows]
        if any(r[1] != "sony" for r in extra):
            die("%s holds funeos rows %s's heads lack" % (committed, prev))
        if seq <= p["seq"]:
            die("seq %d is not above %s's seq %d" % (seq, prev, p["seq"]))
        base = rows + extra
    rows = base + [(version, "funeos", seq, part, n, sha) for part, n, sha in own]
    parse_heads(text_of(rows), "the new heads")
    return text_of(rows)


def cmd_pack(magic, seq, out, upg, committed, version, prev):
    boot, tee, system = (os.path.join(out, n) for n in ("boot.img", "tz.img", "system.img"))
    heads = want_heads(committed, prev, magic, version, int(seq), head_rows(boot, tee, system))
    open(os.path.join(out, "heads.txt"), "w").write(heads)
    open(os.path.join(out, "windows.txt"), "w").write(windows(system))
    rel = kernel_release(boot).encode()
    files = [os.path.join(out, n) for n in ("heads.txt", "windows.txt", "boot.img", "tz.img", "system.img")]
    head = bytearray(HEAD)
    head[0:8] = magic.encode()
    struct.pack_into("<IIQ", head, 8, 2, len(NAMES), int(seq))
    head[RELEASE_AT:RELEASE_AT + len(rel)] = rel
    at = HEAD
    for i, (n, p) in enumerate(zip(NAMES, files)):
        size = os.path.getsize(p)
        if not 0 < size <= CAPS[i]:
            die("%s is %d bytes, over the %s cap %d" % (p, size, n, CAPS[i]))
        struct.pack_into("<16sQQ32s", head, 24 + 64 * i, n.encode(), at, size, bytes.fromhex(sha_file(p)))
        at += -(-size // HEAD) * HEAD
    struct.pack_into("<I", head, HEAD - 4, zlib.crc32(bytes(head[:HEAD - 4])))
    if os.path.lexists(upg + ".tmp"):
        os.unlink(upg + ".tmp")
    with os.fdopen(os.open(upg + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644), "wb") as w:
        w.write(head)
        for p in files:
            with open(p, "rb") as f:
                for c in iter(lambda: f.read(1 << 20), b""):
                    w.write(c)
            w.write(bytes(-os.path.getsize(p) % HEAD))
    os.rename(upg + ".tmp", upg)
    print("upg: %s %d bytes, %s seq %s release %s, heads %d rows, windows %d rows" %
          (upg, at, magic, seq, rel.decode(), heads.count("\n"), windows_count(system)))


def windows_count(system):
    return -(-os.path.getsize(system) // WINDOW)


def cmd_check(magic, seq, out, upg, committed, version, prev, sony):
    h = read_upg(upg, magic)
    if h["seq"] != int(seq):
        die("%s: seq %d, the build has %s" % (upg, h["seq"], seq))
    boot, tee, system = (os.path.join(out, n) for n in ("boot.img", "tz.img", "system.img"))
    if h["release"] != kernel_release(boot):
        die("%s: release %s, the kernel says %s" % (upg, h["release"], kernel_release(boot)))
    files = [os.path.join(out, n) for n in ("heads.txt", "windows.txt", "boot.img", "tz.img", "system.img")]
    for ent, p in zip(h["entries"], files):
        if ent[2] != os.path.getsize(p) or ent[3] != sha_file(p) or sha_file(upg, ent[1], ent[2]) != ent[3]:
            die("%s: entry %s is not %s" % (upg, ent[0], p))
        pad = -ent[2] % HEAD
        with open(upg, "rb") as f:
            f.seek(ent[1] + ent[2])
            if f.read(pad) != bytes(pad):
                die("%s: entry %s padding is not zero" % (upg, ent[0]))
    win = entry_bytes(upg, h["entries"][1]).decode()
    android = h["entries"][4]
    rows = win.split("\n")
    if rows[-1] != "" or len(rows) - 1 != -(-android[2] // WINDOW):
        die("%s: windows holds %d rows, the android entry %d bytes needs %d" %
            (upg, len(rows) - 1, android[2], -(-android[2] // WINDOW)))
    at = 0
    for i, r in enumerate(rows[:-1]):
        f = r.split(" ")
        if len(f) != 4 or f[0] != str(i) or f[1] != str(at) or f[2] != str(min(WINDOW, android[2] - at)) or \
                f[3] != sha_file(upg, android[1] + at, int(f[2])):
            die("%s: windows row %d %r differs, overlaps or leaves a gap" % (upg, i, r))
        at += int(f[2])
    if at != android[2]:
        die("%s: windows cover %d of %d bytes" % (upg, at, android[2]))
    heads = entry_bytes(upg, h["entries"][0]).decode()
    if heads != want_heads(committed, prev, magic, version, int(seq), head_rows(boot, tee, system)):
        die("%s: heads differs from %s, the previous file and this build's own row" % (upg, committed))
    got = {}
    for r in parse_heads(heads, upg + " heads"):
        got.setdefault(r[0], []).append(r[3:])
    for s in sony:
        sid, d = s.split("=", 1)
        if got.get(sid) != head_rows(*(os.path.join(d, x) for x in ("2.bin", "5.bin", "6.bin"))):
            die("%s: the %s rows are not Sony's %s parts over their head lengths" % (upg, sid, d))
    print("upg: %s %s v2, seq %d, release %s, entries equal to %s, %d windows recomputed, heads %d rows with %s "
          "recomputed from Sony's parts" % (upg, magic, h["seq"], h["release"], out, len(rows) - 1,
                                             heads.count("\n"), " ".join(s.split("=")[0] for s in sony)))


def cmd_info(upg):
    d = open(upg, "rb").read(8)
    if d.decode(errors="replace") not in MAGICS:
        die("%s is not an a30, a40 or a50 container" % upg)
    h = read_upg(upg, d.decode())
    print("magic %s" % d.decode())
    print("version 2")
    print("seq %d" % h["seq"])
    print("release %s" % h["release"])
    print("size %d" % os.path.getsize(upg))
    print("sha256 %s" % sha_file(upg))
    for n, off, size, sha in h["entries"]:
        print("entry %s offset %d size %d sha256 %s" % (n, off, size, sha))
    for line in entry_bytes(upg, h["entries"][0]).decode().splitlines():
        print("heads %s" % line)
    for line in entry_bytes(upg, h["entries"][1]).decode().splitlines():
        print("windows %s" % line)


def main():
    a = sys.argv[1:]
    if a[:1] == ["pack"] and len(a) == 8 and a[1] in MAGICS:
        cmd_pack(*a[1:7], a[7] if a[7] != "-" else "")
    elif a[:1] == ["check"] and len(a) >= 8 and a[1] in MAGICS:
        cmd_check(*a[1:7], a[7] if a[7] != "-" else "", a[8:])
    elif a[:1] == ["info"] and len(a) == 2:
        cmd_info(a[1])
    else:
        raise SystemExit("usage: upg.py pack MAGIC SEQ OUT UPG HEADS VERSION PREV|-\n"
                         "       upg.py check MAGIC SEQ OUT UPG HEADS VERSION PREV|- [SONYID=PARTDIR...]\n"
                         "       upg.py info UPG")


if __name__ == "__main__":
    main()
