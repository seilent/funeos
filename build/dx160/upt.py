import gzip
import hashlib
import os
import re
import struct
import sys
import zlib

HEAD = 4096
PAGE = 2048
MAGIC = b"FND160U1"
CHANGE = b"FND160C1"
NAMES = ("heads", "boots", "system", "logo")
CAPS = (65536, 134217728, 117440512, 16777216)
TOTAL = 256 << 20
BOOT_MAX = 33554432
RECOVERY_MAX = 42774528
RELEASE_AT = 24 + 64 * len(NAMES)
SLOT_AT = RELEASE_AT + 64
TEXT_AT = SLOT_AT + 12
CHANGE_MAX = HEAD - 4 - TEXT_AT
FW = re.compile(r"[0-9]+(\.[0-9]+)+")
NUM = re.compile(r"0|[1-9][0-9]{0,9}")
SHA = re.compile(r"[0-9a-f]{64}")
HEX = re.compile(r"0x[0-9a-f]+")
PART = re.compile(r"[a-z_]+")


def die(msg):
    raise SystemExit("upt: " + msg)


def sha_file(path, off=0, n=None):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        f.seek(off)
        want = os.path.getsize(path) - off if n is None else n
        left = want
        while left:
            b = f.read(min(left, 1 << 20))
            if not b:
                die("%s is shorter than %d bytes" % (path, off + want))
            h.update(b)
            left -= len(b)
    return h.hexdigest()


def pages(n):
    return -(-n // PAGE) * PAGE


def blocks(n):
    return -(-n // HEAD) * HEAD


def length(x, cap):
    return NUM.fullmatch(x) is not None and 0 < int(x) <= cap


def stock_row(fw, path):
    with open(path, "rb") as f:
        h = f.read(PAGE)
    if len(h) != PAGE or h[:8] != b"ANDROID!" or struct.unpack_from("<I", h, 36)[0] != PAGE:
        die("%s is no Android boot image with %d byte pages" % (path, PAGE))
    ks, rs, ss = (struct.unpack_from("<I", h, o)[0] for o in (8, 16, 24))
    n = PAGE + pages(ks) + pages(rs) + pages(ss)
    if n > BOOT_MAX or n > os.path.getsize(path):
        die("%s: its header lengths end at %d, past the file or %d bytes" % (path, n, BOOT_MAX))
    return ("ibasso", fw, "image", n, sha_file(path, 0, n))


def row_of(f):
    if f[0] == "ibasso" and len(f) == 5 and FW.fullmatch(f[1]) and f[2] == "image" and length(f[3], BOOT_MAX) and \
            SHA.fullmatch(f[4]):
        return ("ibasso", f[1], "image", int(f[3]), f[4])
    if f[0] == "boot" and len(f) == 5 and FW.fullmatch(f[1]) and NUM.fullmatch(f[2]) and length(f[3], BOOT_MAX) and \
            SHA.fullmatch(f[4]):
        return ("boot", f[1], int(f[2]), int(f[3]), f[4])
    if f[0] == "funeos" and len(f) == 9 and NUM.fullmatch(f[1]) and FW.fullmatch(f[2]) and f[3] == "boot" and \
            length(f[4], BOOT_MAX) and SHA.fullmatch(f[5]) and f[6] == "system" and length(f[7], CAPS[2]) and \
            SHA.fullmatch(f[8]):
        return ("funeos", int(f[1]), f[2], "boot", int(f[4]), f[5], "system", int(f[7]), f[8])
    if f[0] == "writer" and len(f) == 5 and NUM.fullmatch(f[1]) and FW.fullmatch(f[2]) and \
            length(f[3], RECOVERY_MAX) and SHA.fullmatch(f[4]):
        return ("writer", int(f[1]), f[2], int(f[3]), f[4])
    return None


def text_of(rows):
    return "".join(" ".join(str(x) for x in r) + "\n" for r in rows)


def parse_heads(text, where, boots_size):
    lines = text.split("\n")
    if lines[-1] != "":
        die("%s does not end in a newline" % where)
    kinds = ("ibasso", "boot", "funeos", "writer")
    rows = []
    for no, line in enumerate(lines[:-1], 1):
        r = row_of(line.split(" "))
        if r is None or (rows and kinds.index(r[0]) < kinds.index(rows[-1][0])):
            die("%s:%d: bad or misplaced heads row %r" % (where, no, line))
        rows.append(r)
    ib = [r[1] for r in rows if r[0] == "ibasso"]
    boots = [r for r in rows if r[0] == "boot"]
    fu = [r for r in rows if r[0] == "funeos"]
    if not ib or len(set(ib)) != len(ib) or [r[1] for r in boots] != ib:
        die("%s: the boot rows are not one per ibasso row, in its order" % where)
    at = 0
    for r in boots:
        if r[2] != at:
            die("%s: boot %s at %d, want %d" % (where, r[1], r[2], at))
        at += blocks(r[3])
    if at != boots_size:
        die("%s: the boot rows cover %d bytes, the boots entry holds %d" % (where, at, boots_size))
    keys = [(r[1], r[2]) for r in fu]
    if len(set(keys)) != len(keys) or [r[1] for r in fu] != sorted(r[1] for r in fu) or any(r[2] not in ib for r in fu):
        die("%s: funeos rows repeat, fall in seq or name a firmware with no ibasso row" % where)
    wr = [r for r in rows if r[0] == "writer"]
    wkeys = [(r[1], r[2]) for r in wr]
    if len(set(wkeys)) != len(wkeys) or [r[1] for r in wr] != sorted(r[1] for r in wr) or \
            sorted(wkeys) != sorted(keys):
        die("%s: writer rows repeat, fall in seq or are not one per funeos row" % where)
    return rows


def installer_rows(path):
    rows = []
    lines = open(path).read().split("\n")
    if lines[-1] != "":
        die("%s does not end in a newline" % path)
    for no, line in enumerate(lines[:-1], 1):
        f = line.split(" ")
        if f[0] != "ibasso":
            continue
        r = row_of(f)
        if r is None:
            die("%s:%d: bad ibasso row %r" % (path, no, line))
        rows.append(r)
    return rows


def writer_rows(path, fws):
    rows = {}
    lines = open(path).read().split("\n")
    if lines[-1] != "":
        die("%s does not end in a newline" % path)
    for no, line in enumerate(lines[:-1], 1):
        f = line.split(" ")
        if len(f) != 3 or not FW.fullmatch(f[0]) or f[0] in rows or not length(f[1], RECOVERY_MAX) or \
                not SHA.fullmatch(f[2]):
            die("%s:%d: bad or repeated writer row %r" % (path, no, line))
        rows[f[0]] = (int(f[1]), f[2])
    if sorted(rows) != sorted(fw for fw, _, _ in fws):
        die("%s has writer rows for %s, the build's firmwares are %s" %
            (path, " ".join(sorted(rows)) or "none", " ".join(sorted(fw for fw, _, _ in fws))))
    return rows


def read_upt(path):
    with open(path, "rb") as f:
        d = f.read(HEAD)
    if len(d) != HEAD or d[:8] != MAGIC:
        die("%s is no %s container" % (path, MAGIC.decode()))
    ver, count, seq = struct.unpack_from("<IIQ", d, 8)
    if ver != 2 or count != len(NAMES) or struct.unpack_from("<I", d, HEAD - 4)[0] != zlib.crc32(d[:HEAD - 4]):
        die("%s: version %d, entry count %d or header crc" % (path, ver, count))
    ents, at = [], HEAD
    for i, n in enumerate(NAMES):
        e, off, size, sha = struct.unpack_from("<16sQQ32s", d, 24 + 64 * i)
        if e[:len(n)] != n.encode() or e[len(n):].strip(b"\0") or off != at or not 0 < size <= CAPS[i]:
            die("%s: entry %d is %r at %d size %d, want %s at %d within %d" % (path, i, e, off, size, n, at, CAPS[i]))
        ents.append((n, off, size, sha.hex()))
        at += blocks(size)
    name = d[RELEASE_AT:SLOT_AT].rstrip(b"\0")
    if not name or b"\0" in name or not all(0x21 <= c <= 0x7e for c in name):
        die("%s: release name %r" % (path, d[RELEASE_AT:SLOT_AT]))
    text = b""
    if d[SLOT_AT:HEAD - 4].strip(b"\0"):
        n = struct.unpack_from("<I", d, SLOT_AT + 8)[0]
        if d[SLOT_AT:SLOT_AT + 8] != CHANGE or not 1 <= n <= CHANGE_MAX or d[TEXT_AT + n:HEAD - 4].strip(b"\0"):
            die("%s: the change block is no %s block of 1 to %d bytes" % (path, CHANGE.decode(), CHANGE_MAX))
        text = d[TEXT_AT:TEXT_AT + n]
    size = os.path.getsize(path)
    if size != at or size > TOTAL:
        die("%s: %d bytes, the entries end at %d, at most %d" % (path, size, at, TOTAL))
    return {"seq": seq, "release": name.decode(), "entries": ents, "changes": text}


def entry_bytes(path, ent):
    with open(path, "rb") as f:
        f.seek(ent[1])
        b = f.read(ent[2])
    if hashlib.sha256(b).hexdigest() != ent[3]:
        die("%s: entry %s does not match its sha256" % (path, ent[0]))
    return b


def want_heads(seq, installer, prev, fws, system, writer):
    wrows = writer_rows(writer, fws)
    inst = installer_rows(installer)
    got = [stock_row(fw, stock) for fw, stock, _ in fws]
    if inst != got:
        die("the ibasso rows of %s are not the stock boots' of build/dx160/kernel.txt, which are, in its order:\n%s" %
            (installer, text_of(got).rstrip("\n")))
    ib, fu, wr = inst, [], []
    if prev:
        p = read_upt(prev)
        if p["seq"] == 0 or seq <= p["seq"]:
            die("seq %d is not above the seq %d of %s, or that file is no release" % (seq, p["seq"], prev))
        rows = parse_heads(entry_bytes(prev, p["entries"][0]).decode(), prev + " heads", p["entries"][1][2])
        pi = [r for r in rows if r[0] == "ibasso"]
        if any(r not in inst for r in pi):
            die("%s drops an ibasso row of %s" % (installer, prev))
        ib = pi + [r for r in inst if r not in pi]
        fu = [r for r in rows if r[0] == "funeos"]
        wr = [r for r in rows if r[0] == "writer"]
    img = {fw: path for fw, _, path in fws}
    ssize, ssha = os.path.getsize(system), sha_file(system)
    boots, at = [], 0
    for r in ib:
        n, s = os.path.getsize(img[r[1]]), sha_file(img[r[1]])
        boots.append(("boot", r[1], at, n, s))
        fu.append(("funeos", seq, r[1], "boot", n, s, "system", ssize, ssha))
        wr.append(("writer", seq, r[1]) + wrows[r[1]])
        at += blocks(n)
    rows = ib + boots + fu + wr
    parse_heads(text_of(rows), "the new heads", at)
    return text_of(rows).encode(), [img[r[1]] for r in ib], at


def fws_of(a):
    fws = [tuple(a[i:i + 3]) for i in range(0, len(a), 3)]
    if not fws or len({f[0] for f in fws}) != len(fws) or not all(FW.fullmatch(f[0]) for f in fws):
        die("firmware ids %s, want distinct dotted numbers" % " ".join(f[0] for f in fws))
    return fws


def logo_of(gz, table):
    rows = [l.split() for l in open(table) if l.split()[:1] == ["logo"]]
    if len(rows) != 1 or len(rows[0]) != 4 or not NUM.fullmatch(rows[0][2]):
        die("%s has no one logo row of a BMP md5, its size and a gzip md5" % table)
    md5, size, zmd5 = rows[0][1], int(rows[0][2]), rows[0][3]
    z = open(gz, "rb").read()
    if hashlib.md5(z).hexdigest() != zmd5:
        die("%s is md5 %s, the logo row of %s has %s" % (gz, hashlib.md5(z).hexdigest(), table, zmd5))
    b = gzip.decompress(z)
    if len(b) != size or hashlib.md5(b).hexdigest() != md5:
        die("%s gunzips to %d bytes md5 %s, the logo row has %d bytes md5 %s" %
            (gz, len(b), hashlib.md5(b).hexdigest(), size, md5))
    return b


def cmd_pack(seq, release, changes, system, writer, logo, table, installer, upt, prev, fws):
    heads, imgs, bsize = want_heads(seq, installer, prev, fws, system, writer)
    lg = logo_of(logo, table)
    c = open(changes, "rb").read()
    r = release.encode()
    ssize = os.path.getsize(system)
    if not 0 < len(heads) <= CAPS[0] or not 0 < bsize <= CAPS[1] or not 0 < ssize <= CAPS[2] or \
            not 0 < len(lg) <= CAPS[3]:
        die("heads %d, boots %d, system %d or logo %d bytes, over the caps %d, %d, %d and %d" %
            ((len(heads), bsize, ssize, len(lg)) + CAPS))
    if len(c) > CHANGE_MAX:
        die("%s is %d bytes, the change block holds %d" % (changes, len(c), CHANGE_MAX))
    if not 0 < len(r) <= 64 or not all(0x21 <= x <= 0x7e for x in r):
        die("release name %r" % release)
    h = hashlib.sha256()
    for p in imgs:
        with open(p, "rb") as f:
            for b in iter(lambda: f.read(1 << 20), b""):
                h.update(b)
        h.update(bytes(-os.path.getsize(p) % HEAD))
    head = bytearray(HEAD)
    head[0:8] = MAGIC
    struct.pack_into("<IIQ", head, 8, 2, len(NAMES), seq)
    head[RELEASE_AT:RELEASE_AT + len(r)] = r
    if c:
        head[SLOT_AT:SLOT_AT + 8] = CHANGE
        struct.pack_into("<I", head, SLOT_AT + 8, len(c))
        head[TEXT_AT:TEXT_AT + len(c)] = c
    at = HEAD
    for i, (size, sha) in enumerate(((len(heads), hashlib.sha256(heads).digest()), (bsize, h.digest()),
                                     (ssize, bytes.fromhex(sha_file(system))), (len(lg), hashlib.sha256(lg).digest()))):
        struct.pack_into("<16sQQ32s", head, 24 + 64 * i, NAMES[i].encode(), at, size, sha)
        at += blocks(size)
    if at > TOTAL:
        die("%d bytes, above %d" % (at, TOTAL))
    struct.pack_into("<I", head, HEAD - 4, zlib.crc32(bytes(head[:HEAD - 4])))
    if os.path.lexists(upt + ".tmp"):
        os.unlink(upt + ".tmp")
    with os.fdopen(os.open(upt + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644), "wb") as w:
        w.write(head)
        w.write(heads + bytes(-len(heads) % HEAD))
        for p in imgs + [system]:
            with open(p, "rb") as f:
                for b in iter(lambda: f.read(1 << 20), b""):
                    w.write(b)
            w.write(bytes(-os.path.getsize(p) % HEAD))
        w.write(lg + bytes(-len(lg) % HEAD))
    os.rename(upt + ".tmp", upt)
    print("upt: %s %d bytes, seq %d, release %s, heads %d rows, %d boot images, logo %d bytes, change block %d bytes" %
          (upt, at, seq, release, heads.count(b"\n"), len(imgs), len(lg), len(c)))


def zeros_at(path, off, n):
    with open(path, "rb") as f:
        f.seek(off)
        return f.read(n) == bytes(n)


def cmd_check(seq, release, changes, system, writer, logo, table, installer, upt, prev, fws):
    h = read_upt(upt)
    lg = logo_of(logo, table)
    if h["seq"] != seq or h["release"] != release:
        die("%s: seq %d release %s, the build has seq %d release %s" % (upt, h["seq"], h["release"], seq, release))
    if h["changes"] != open(changes, "rb").read():
        die("%s: the change block text is not %s" % (upt, changes))
    heads, imgs, bsize = want_heads(seq, installer, prev, fws, system, writer)
    e = h["entries"]
    if entry_bytes(upt, e[0]) != heads:
        die("%s: heads differs from %s, the previous file and this build's own rows" % (upt, installer))
    if e[1][2] != bsize or e[2][2] != os.path.getsize(system):
        die("%s: boots %d and system %d bytes, the build has %d and %d" %
            (upt, e[1][2], e[2][2], bsize, os.path.getsize(system)))
    for ent in e:
        if sha_file(upt, ent[1], ent[2]) != ent[3] or not zeros_at(upt, ent[1] + ent[2], -ent[2] % HEAD):
            die("%s: entry %s does not match its sha256 or its padding is not zero" % (upt, ent[0]))
    at = e[1][1]
    for p in imgs:
        n = os.path.getsize(p)
        if sha_file(upt, at, n) != sha_file(p) or not zeros_at(upt, at + n, -n % HEAD):
            die("%s: the boots bytes at %d are not %s" % (upt, at - e[1][1], p))
        at += blocks(n)
    if sha_file(upt, e[2][1], e[2][2]) != sha_file(system):
        die("%s: the system entry is not %s" % (upt, system))
    if e[3][2] != len(lg) or entry_bytes(upt, e[3]) != lg:
        die("%s: the logo entry is not the logo row's BMP, %s gunzipped" % (upt, logo))
    print("upt: %s FND160U1 v2, seq %d, release %s, change block %d bytes as %s, heads %d rows recomputed, boots %s, "
          "system and logo equal to the build" % (upt, seq, release, len(h["changes"]), changes, heads.count(b"\n"),
                                                  " ".join(os.path.basename(p) for p in imgs)))


def cmd_table(path):
    lines = open(path).read().split("\n")
    if lines[-1] != "":
        die("%s does not end in a newline" % path)
    end, names, last, heads = 0x2000, set(), "", False
    for no, line in enumerate(lines[:-1], 1):
        f = line.split(" ")
        if f[0] == "ibasso":
            heads = True
            continue
        ok = f[0] == "layout" and len(f) == 4 and PART.fullmatch(f[1]) and HEX.fullmatch(f[2]) and \
            (f[3] == "-" or HEX.fullmatch(f[3]))
        if not ok or heads or last == "userdata" or f[1] in names or int(f[2], 16) < end or \
                (f[3] != "-" and int(f[3], 16) == 0) or (f[3] == "-") != (f[1] == "userdata"):
            die("%s:%d: bad, repeated, overlapping or misplaced row %r" % (path, no, line))
        names.add(f[1])
        last = f[1]
        end = int(f[2], 16) + (0 if f[3] == "-" else int(f[3], 16))
    if last != "userdata":
        die("%s: the layout rows do not end in the userdata grow row" % path)
    print("upt: %s, %d layout rows ending in the userdata grow row, %d ibasso rows" %
          (path, len(names), len(installer_rows(path))))


def cmd_seq(upt):
    seq = read_upt(upt)["seq"]
    print(seq)


def cmd_info(upt):
    h = read_upt(upt)
    print("magic %s" % MAGIC.decode())
    print("version 2")
    print("seq %d" % h["seq"])
    print("release %s" % h["release"])
    print("size %d" % os.path.getsize(upt))
    print("sha256 %s" % sha_file(upt))
    for n, off, size, sha in h["entries"]:
        print("entry %s offset %d size %d sha256 %s" % (n, off, size, sha))
    for line in entry_bytes(upt, h["entries"][0]).decode().splitlines():
        print("heads %s" % line)
    for line in h["changes"].decode(errors="replace").splitlines():
        print("changes %s" % line)


def main():
    a = sys.argv[1:]
    if a[:1] in (["pack"], ["check"]) and len(a) >= 14 and (len(a) - 11) % 3 == 0 and NUM.fullmatch(a[1]):
        (cmd_pack if a[0] == "pack" else cmd_check)(int(a[1]), a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9],
                                                    a[10] if a[10] != "-" else "", fws_of(a[11:]))
    elif a[:1] == ["head"] and len(a) == 3 and FW.fullmatch(a[1]):
        sys.stdout.write(text_of([stock_row(a[1], a[2])]))
    elif a[:1] == ["table"] and len(a) == 2:
        cmd_table(a[1])
    elif a[:1] == ["seq"] and len(a) == 2:
        cmd_seq(a[1])
    elif a[:1] == ["info"] and len(a) == 2:
        cmd_info(a[1])
    else:
        raise SystemExit("usage: upt.py pack|check SEQ RELEASE CHANGES SYSTEM WRITER LOGO TABLE INSTALLER UPT PREV|-\n"
                         "           FW STOCK IMAGE...\n"
                         "       upt.py head FW STOCK\n"
                         "       upt.py table INSTALLER\n"
                         "       upt.py seq UPT\n"
                         "       upt.py info UPT")


if __name__ == "__main__":
    main()
