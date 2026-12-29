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
PIECE = 1 << 20
PIECE_MOST = PIECE + (PIECE >> 12) + (PIECE >> 14) + (PIECE >> 25) + 13
PACK = b"FNPACK01"
PACK_FORM = "<8sQ32sI"
MAGICS = ("FNA030U1", "FNA040U1", "FNA050U1")
BOARDS = ("a30", "a40", "a50")
JOINT = "FNA345U1"
JOINT_NAMES = tuple("heads-" + b for b in BOARDS) + ("windows",) + tuple("bootimg-" + b for b in BOARDS) + \
    tuple("tee-" + b for b in BOARDS) + ("android",)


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


def cap_of(name):
    return CAPS[NAMES.index(name.split("-")[0])]


def read_head(path, magic, names):
    d = open(path, "rb").read(HEAD)
    if len(d) != HEAD or d[:8] != magic.encode():
        die("%s is not a %s container" % (path, magic))
    ver, count, seq = struct.unpack_from("<IIQ", d, 8)
    if ver not in (2, 3) or count != len(names) or struct.unpack_from("<I", d, HEAD - 4)[0] != zlib.crc32(d[:HEAD - 4]):
        die("%s: version %d, entry count %d or header crc" % (path, ver, count))
    ents = []
    at = HEAD
    for i, n in enumerate(names):
        e, off, size, sha = struct.unpack_from("<16sQQ32s", d, 24 + 64 * i)
        if e.rstrip(b"\0") != n.encode() or off != at or not 0 < size <= cap_of(n):
            die("%s: entry %d is %r at %d size %d, want %s at %d within %d" % (path, i, e, off, size, n, at, cap_of(n)))
        ents.append((n, off, size, sha.hex()))
        at += -(-size // HEAD) * HEAD
    rel_at = 24 + 64 * len(names)
    rel = d[rel_at:rel_at + 64]
    name = rel.rstrip(b"\0")
    rest = rel_at + 64 + (struct.calcsize(PACK_FORM) if ver == 3 else 0)
    if not name or b"\0" in name or not all(0x21 <= c <= 0x7e for c in name) or d[rest:HEAD - 4].strip(b"\0"):
        die("%s: release name %r or reserved header bytes" % (path, rel))
    if os.path.getsize(path) != at:
        die("%s: %d bytes, the entries end at %d" % (path, os.path.getsize(path), at))
    full = ents[-1][2:]
    if ver == 3:
        magic, size, sha, piece = struct.unpack_from(PACK_FORM, d, rel_at + 64)
        if magic != PACK or piece != PIECE or not 0 < size <= cap_of(names[-1]) or size % HEAD:
            die("%s: packed system %r of %d bytes in pieces of %d" % (path, magic, size, piece))
        full = (size, sha.hex())
    return {"version": ver, "seq": seq, "release": name.decode(), "entries": ents, "full": full}


def own_part(joint, board):
    e = {x[0]: x for x in joint["entries"]}
    return {"version": joint["version"], "seq": joint["seq"], "release": joint["release"], "full": joint["full"],
            "entries": [(n,) + e[n + "-" + board if n + "-" + board in e else n][1:] for n in NAMES]}


def read_upg(path, magic):
    with open(path, "rb") as f:
        if f.read(8) == JOINT.encode():
            return own_part(read_head(path, JOINT, JOINT_NAMES), BOARDS[MAGICS.index(magic)])
    return read_head(path, magic, NAMES)


def pack_system(system, to):
    lens, h = [], hashlib.sha256()
    body = to + ".body"
    with open(system, "rb") as f, open(body, "wb") as w:
        for c in iter(lambda: f.read(PIECE), b""):
            z = zlib.compress(c, 9)
            lens.append(len(z))
            w.write(z)
    with open(to, "wb") as w:
        w.write(struct.pack("<%dI" % len(lens), *lens))
        with open(body, "rb") as f:
            for c in iter(lambda: f.read(PIECE), b""):
                w.write(c)
    os.unlink(body)


def system_of(path, h):
    _, off, size, _ = h["entries"][-1]
    full, want = h["full"]
    sha = hashlib.sha256()
    with open(path, "rb") as f:
        f.seek(off)
        if h["version"] == 2:
            left = size
            while left:
                c = f.read(min(left, PIECE))
                if not c:
                    die("%s ends inside its system" % path)
                left -= len(c)
                sha.update(c)
                yield c
        else:
            n = -(-full // PIECE)
            t = f.read(4 * n)
            if 4 * n >= size or len(t) != 4 * n:
                die("%s: no room for the table of %d pieces" % (path, n))
            lens = struct.unpack("<%dI" % n, t)
            if 4 * n + sum(lens) != size or not all(0 < x <= PIECE_MOST for x in lens):
                die("%s: the pieces do not add up to the packed system" % path)
            for i, x in enumerate(lens):
                room = min(PIECE, full - i * PIECE)
                z = zlib.decompressobj()
                try:
                    c = z.decompress(f.read(x), room + 1)
                except zlib.error as e:
                    die("%s: piece %d: %s" % (path, i, e))
                if len(c) != room or not z.eof or z.unused_data or z.unconsumed_tail:
                    die("%s: piece %d is not one stream of %d bytes" % (path, i, room))
                sha.update(c)
                yield c
    if sha.hexdigest() != want:
        die("%s: its system is not the one its header names" % path)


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


def write_upg(upg, magic, seq, rel, parts, full=None):
    head = bytearray(HEAD)
    head[0:8] = magic.encode()
    struct.pack_into("<IIQ", head, 8, 3 if full else 2, len(parts), seq)
    rel_at = 24 + 64 * len(parts)
    head[rel_at:rel_at + len(rel)] = rel
    if full:
        struct.pack_into(PACK_FORM, head, rel_at + 64, PACK, full[0], bytes.fromhex(full[1]), PIECE)
    at = HEAD
    for i, (n, p, _, size, sha) in enumerate(parts):
        if not 0 < size <= cap_of(n):
            die("%s is %d bytes, over the %s cap %d" % (p, size, n, cap_of(n)))
        struct.pack_into("<16sQQ32s", head, 24 + 64 * i, n.encode(), at, size, bytes.fromhex(sha))
        at += -(-size // HEAD) * HEAD
    struct.pack_into("<I", head, HEAD - 4, zlib.crc32(bytes(head[:HEAD - 4])))
    if os.path.lexists(upg + ".tmp"):
        os.unlink(upg + ".tmp")
    with os.fdopen(os.open(upg + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644), "wb") as w:
        w.write(head)
        for n, p, off, size, _ in parts:
            with open(p, "rb") as f:
                f.seek(off)
                left = size
                while left:
                    c = f.read(min(left, 1 << 20))
                    if not c:
                        die("%s ends inside %s" % (p, n))
                    w.write(c)
                    left -= len(c)
            w.write(bytes(-size % HEAD))
    os.rename(upg + ".tmp", upg)
    return at


def own_row(path, h):
    e = {**{x[0]: x[2:] for x in h["entries"]}, NAMES[-1]: h["full"]}
    rows = parse_heads(entry_bytes(path, h["entries"][0]).decode(), path + " heads")
    own = [r[3:] for r in rows if r[1] == "funeos" and r[2] == h["seq"]]
    return own == [(n,) + e[n.rstrip("12")] for n in PARTS]


def joint_check(upg):
    j = read_head(upg, JOINT, JOINT_NAMES)
    for n, off, size, sha in j["entries"]:
        if sha_file(upg, off, size) != sha:
            die("%s: entry %s does not match its sha256" % (upg, n))
    for _ in system_of(upg, j):
        pass
    return j, [b for b in BOARDS if own_row(upg, own_part(j, b))]


def cmd_join(upg, rel, ups, base):
    if not re.fullmatch(r"[!-~]{1,64}", rel):
        die("release name %r" % rel)
    if base and "test" not in os.path.basename(upg):
        die("%s holds one board's system, its name wants the word test" % upg)
    got = {}
    for p in ups:
        with open(p, "rb") as f:
            m = f.read(8).decode(errors="replace")
        if m not in MAGICS or BOARDS[MAGICS.index(m)] in got:
            die("%s is not the one a30, a40 or a50 container" % p)
        got[BOARDS[MAGICS.index(m)]] = (p, read_upg(p, m))
    if len({h["seq"] for _, h in got.values()}) != 1:
        die("the three files are not of one seq")
    if len({h["version"] for _, h in got.values()}) != 1:
        die("the three files are not all packed or all unpacked")
    if not base and len({h["entries"][i][3] for _, h in got.values() for i in (1, 4)}) != 2:
        die("the three files do not hold the same windows and android")
    parts = []
    for n in JOINT_NAMES:
        k, _, b = n.partition("-")
        p, h = got[b or base or BOARDS[0]]
        e = h["entries"][NAMES.index(k)]
        parts.append((n, p, e[1], e[2], e[3]))
    seq = got[BOARDS[0]][1]["seq"]
    _, one = got[base or BOARDS[0]]
    at = write_upg(upg + ".new", JOINT, seq, rel.encode(), parts, one["full"] if one["version"] == 3 else None)
    fits = joint_check(upg + ".new")[1]
    if fits != ([base] if base else list(BOARDS)):
        os.unlink(upg + ".new")
        die("%s: the heads of %s name its parts, want %s" % (upg, " ".join(fits) or "no board", base or "all three"))
    os.rename(upg + ".new", upg)
    print("upg: %s %d bytes, %s seq %d, its parts named by the heads of %s" % (upg, at, JOINT, seq, " ".join(fits)))


def cmd_pack(magic, seq, out, upg, committed, version, prev, packed):
    boot, tee, system = (os.path.join(out, n) for n in ("boot.img", "tz.img", "system.img"))
    own = head_rows(boot, tee, system)
    if [n for _, n, _ in own] != [os.path.getsize(p) for p in (boot, tee, tee, system)]:
        die("%s or %s is longer than its head length" % (boot, tee))
    heads = want_heads(committed, prev, magic, version, int(seq), own)
    open(os.path.join(out, "heads.txt"), "w").write(heads)
    open(os.path.join(out, "windows.txt"), "w").write(windows(system))
    rel = kernel_release(boot).encode()
    files = [os.path.join(out, n) for n in ("heads.txt", "windows.txt", "boot.img", "tz.img", "system.img")]
    if packed:
        files[-1] = os.path.join(out, "system.pack")
        pack_system(system, files[-1])
    parts = [(n, p, 0, os.path.getsize(p), sha_file(p)) for n, p in zip(NAMES, files)]
    at = write_upg(upg, magic, int(seq), rel, parts, own[-1][1:] if packed else None)
    if packed:
        os.unlink(files[-1])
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
        size, sha = h["full"] if ent[0] == NAMES[-1] else ent[2:]
        if size != os.path.getsize(p) or sha != sha_file(p) or sha_file(upg, ent[1], ent[2]) != ent[3]:
            die("%s: entry %s is not %s" % (upg, ent[0], p))
        pad = -ent[2] % HEAD
        with open(upg, "rb") as f:
            f.seek(ent[1] + ent[2])
            if f.read(pad) != bytes(pad):
                die("%s: entry %s padding is not zero" % (upg, ent[0]))
    win = entry_bytes(upg, h["entries"][1]).decode()
    full = h["full"][0]
    rows = win.split("\n")
    if rows[-1] != "" or len(rows) - 1 != -(-full // WINDOW):
        die("%s: windows holds %d rows, the system of %d bytes needs %d" %
            (upg, len(rows) - 1, full, -(-full // WINDOW)))
    got, at = [], 0
    for c in system_of(upg, h):
        if at % WINDOW == 0:
            got.append(hashlib.sha256())
        got[-1].update(c)
        at += len(c)
    at = 0
    for i, r in enumerate(rows[:-1]):
        f = r.split(" ")
        if len(f) != 4 or f[0] != str(i) or f[1] != str(at) or f[2] != str(min(WINDOW, full - at)) or \
                f[3] != got[i].hexdigest():
            die("%s: windows row %d %r differs, overlaps or leaves a gap" % (upg, i, r))
        at += int(f[2])
    if at != full:
        die("%s: windows cover %d of %d bytes" % (upg, at, full))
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
    print("upg: %s %s v%d, seq %d, release %s, entries equal to %s, %d windows recomputed, heads %d rows with %s "
          "recomputed from Sony's parts" % (upg, magic, h["version"], h["seq"], h["release"], out, len(rows) - 1,
                                             heads.count("\n"), " ".join(s.split("=")[0] for s in sony)))


def cmd_info(upg):
    d = open(upg, "rb").read(8)
    joint = d == JOINT.encode()
    if not joint and d.decode(errors="replace") not in MAGICS:
        die("%s is not an a30, a40 or a50 container" % upg)
    h = read_head(upg, JOINT, JOINT_NAMES) if joint else read_upg(upg, d.decode())
    print("magic %s" % d.decode())
    print("version %d" % h["version"])
    print("seq %d" % h["seq"])
    print("release %s" % h["release"])
    print("size %d" % os.path.getsize(upg))
    print("sha256 %s" % sha_file(upg))
    for n, off, size, sha in h["entries"]:
        print("entry %s offset %d size %d sha256 %s" % (n, off, size, sha))
    if h["version"] == 3:
        print("full %s size %d sha256 %s" % ((NAMES[-1],) + h["full"]))
    for e in h["entries"]:
        if e[0].split("-")[0] in ("heads", "windows"):
            for line in entry_bytes(upg, e).decode().splitlines():
                print("%s %s" % (e[0], line))


def cmd_system(upg, to):
    d = open(upg, "rb").read(8)
    joint = d == JOINT.encode()
    if not joint and d.decode(errors="replace") not in MAGICS:
        die("%s is not an a30, a40 or a50 container" % upg)
    h = read_head(upg, JOINT, JOINT_NAMES) if joint else read_upg(upg, d.decode())
    with os.fdopen(os.open(to, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644), "wb") as w:
        for c in system_of(upg, h):
            w.write(c)


def main():
    a = sys.argv[1:]
    if a[:1] == ["pack"] and (len(a) == 8 or a[8:] == ["packed"]) and a[1] in MAGICS:
        cmd_pack(*a[1:7], a[7] if a[7] != "-" else "", len(a) == 9)
    elif a[:1] == ["check"] and len(a) >= 8 and a[1] in MAGICS:
        cmd_check(*a[1:7], a[7] if a[7] != "-" else "", a[8:])
    elif a[:1] == ["join"] and (len(a) == 6 or (len(a) == 8 and a[6] == "test" and a[7] in BOARDS)):
        cmd_join(a[1], a[2], a[3:6], a[7] if len(a) == 8 else "")
    elif a[:1] == ["info"] and len(a) == 2:
        cmd_info(a[1])
    elif a[:1] == ["system"] and len(a) == 3:
        cmd_system(a[1], a[2])
    else:
        raise SystemExit("usage: upg.py pack MAGIC SEQ OUT UPG HEADS VERSION PREV|- [packed]\n"
                         "       upg.py check MAGIC SEQ OUT UPG HEADS VERSION PREV|- [SONYID=PARTDIR...]\n"
                         "       upg.py join JOINT RELEASE UPG UPG UPG [test BOARD]\n"
                         "       upg.py info UPG\n"
                         "       upg.py system UPG OUT")


if __name__ == "__main__":
    main()
