import gzip
import hashlib
import os
import re
import stat
import struct
import sys
import tarfile
import tempfile
import zlib

HEAD = 4096
PAGE = 4096
MAGIC = b"FNM500U1"
CHANGE = b"FNM500C1"
NAMES = ("boot", "initboot", "rootfs")
CAPS = (100663296, 33554432, 805306368)
TOTAL = 1 << 30
STATEMENT_ROOM = 208
RELEASE_AT = 24 + 64 * len(NAMES)
SLOT_AT = RELEASE_AT + 64
TEXT_AT = SLOT_AT + 12
CHANGE_MAX = HEAD - 4 - TEXT_AT
NUM = re.compile(r"0|[1-9][0-9]{0,9}")
TYPES = {"d": tarfile.DIRTYPE, "f": tarfile.REGTYPE, "l": tarfile.SYMTYPE}
IDS = ("board", "version", "seq", "build")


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


def zeros_at(path, off, n):
    with open(path, "rb") as f:
        f.seek(off)
        return f.read(n) == bytes(n)


def boot_of(path, name):
    with open(path, "rb") as f:
        h = f.read(PAGE)
    if len(h) != PAGE or h[:8] != b"ANDROID!":
        die("%s is no Android boot image" % path)
    ks, rs, hs, ver = (struct.unpack_from("<I", h, o)[0] for o in (8, 12, 20, 40))
    sig = struct.unpack_from("<I", h, 1580)[0]
    if ver != 4 or hs != 1584:
        die("%s is header version %d of %d bytes, want an Android boot image v4" % (path, ver, hs))
    if name == "boot" and (ks == 0 or rs != 0):
        die("%s holds a %d byte kernel and a %d byte ramdisk, the boot entry takes a kernel and no ramdisk" %
            (path, ks, rs))
    if name == "initboot" and (ks != 0 or rs == 0):
        die("%s holds a %d byte kernel and a %d byte ramdisk, the initboot entry takes a ramdisk and no kernel" %
            (path, ks, rs))
    n = PAGE + pages(ks) + pages(rs) + pages(sig)
    if n > os.path.getsize(path):
        die("%s: its header lengths end at %d, past its %d bytes" % (path, n, os.path.getsize(path)))


def gz_head(path):
    with open(path, "rb") as f:
        h = f.read(10)
    if h[:4] != b"\x1f\x8b\x08\x00" or h[4:8] != bytes(4):
        die("%s is no gzip stream with no name and time 0" % path)


def inputs(boot, initboot, rootfs):
    boot_of(boot, "boot")
    boot_of(initboot, "initboot")
    gz_head(rootfs)
    files = (boot, initboot, rootfs)
    for p, n, cap in zip(files, NAMES, CAPS):
        if not 0 < os.path.getsize(p) <= cap:
            die("%s is %d bytes, the %s entry holds 1 to %d" % (p, os.path.getsize(p), n, cap))
    return files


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


def rows_of(manifest):
    rows = {}
    for no, line in enumerate(open(manifest), 1):
        f = line.rstrip("\n").split(" ", 4)
        if len(f) < 4 or not f[0].startswith("./") or f[1] not in TYPES or not re.fullmatch(r"[0-7]{3,4}", f[2]) or \
                (f[1] == "d") != (len(f) == 4) or f[0] in rows:
            die("%s:%d: bad or repeated row %r" % (manifest, no, line))
        rows[f[0]] = (f[1], int(f[2], 8), f[4] if len(f) == 5 else "")
    return sorted(rows.items())


def member(p, t, mode, src, full, epoch):
    st = os.lstat(full)
    staged = 0o755 if t == "d" and not mode & 0o400 else mode
    if not {"d": stat.S_ISDIR, "f": stat.S_ISREG, "l": stat.S_ISLNK}[t](st.st_mode) or \
            (t != "l" and stat.S_IMODE(st.st_mode) != staged) or (t == "l" and os.readlink(full) != src):
        die("%s: the stage holds another type, mode or link target than its row" % p)
    i = tarfile.TarInfo(p)
    i.type = TYPES[t]
    i.mode = mode
    i.uid = i.gid = 0
    i.uname = i.gname = ""
    i.mtime = epoch
    i.size = st.st_size if t == "f" else 0
    i.linkname = src if t == "l" else ""
    return i


def cmd_rootfs(manifest, stage, epoch, out):
    rows = rows_of(manifest)
    want = dict(rows)
    for base, dirs, files in os.walk(stage):
        for n in dirs + files:
            p = "./" + os.path.relpath(os.path.join(base, n), stage)
            if p not in want:
                die("%s: in %s, not built" % (p, stage))
    if os.path.lexists(out + ".tmp"):
        os.unlink(out + ".tmp")
    fd = os.open(out + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    with os.fdopen(fd, "wb") as w, gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=w, mtime=0) as z, \
            tarfile.open(fileobj=z, mode="w|", format=tarfile.USTAR_FORMAT) as tf:
        for p, (t, m, src) in rows:
            full = os.path.join(stage, p[2:])
            i = member(p, t, m, src, full, epoch)
            try:
                if t == "f":
                    with open(full, "rb") as f:
                        tf.addfile(i, f)
                else:
                    tf.addfile(i)
            except ValueError as e:
                die("%s: %s" % (p, e))
    n = os.path.getsize(out + ".tmp")
    if n > CAPS[2]:
        os.unlink(out + ".tmp")
        die("%s is %d bytes, the rootfs entry holds %d" % (out, n, CAPS[2]))
    os.rename(out + ".tmp", out)
    print("upt: %s %d bytes, %d entries, a gzip ustar tar of root relative names, sorted, owner 0:0, time %d" %
          (out, n, len(rows), epoch))


def cmd_tree(manifest, epoch, tgz):
    gz_head(tgz)
    rows = rows_of(manifest)
    seen = []
    try:
        with tarfile.open(tgz, "r:gz") as tf:
            for m in tf:
                if len(seen) >= len(rows) or m.name != rows[len(seen)][0]:
                    die("%s: %s at %d, want %s" % (tgz, m.name, len(seen),
                                                   rows[len(seen)][0] if len(seen) < len(rows) else "the end"))
                p, (t, mode, src) = rows[len(seen)]
                seen.append(p)
                if m.type != TYPES[t] or m.mode != mode or m.uid or m.gid or m.uname or m.gname or m.mtime != epoch or \
                        m.pax_headers:
                    die("%s: %s is not type %s, mode %o, owner 0:0 with no names, time %d and no pax header" %
                        (tgz, p, t, mode, epoch))
                if t == "l" and (m.linkname != src or m.size):
                    die("%s: %s links to %s, built %s" % (tgz, p, m.linkname, src))
                if t == "d" and m.size:
                    die("%s: %s is a dir of %d bytes" % (tgz, p, m.size))
                if t == "f":
                    h = hashlib.sha256()
                    f = tf.extractfile(m)
                    for b in iter(lambda: f.read(1 << 20), b""):
                        h.update(b)
                    if m.size != os.path.getsize(src) or h.hexdigest() != sha_file(src):
                        die("%s: %s differs from %s" % (tgz, p, src))
    except (tarfile.TarError, OSError, EOFError) as e:
        die("%s does not read as a gzip tar: %s" % (tgz, e))
    if len(seen) != len(rows):
        die("%s: %d entries, %s built %d" % (tgz, len(seen), manifest, len(rows)))
    print("upt: %s holds exactly the %d built entries in sorted order, owner 0:0, time %d, modes, links and contents "
          "as built" % (tgz, len(rows), epoch))


def cmd_pack(seq, release, changes, boot, initboot, rootfs, upt):
    files = inputs(boot, initboot, rootfs)
    c = open(changes, "rb").read()
    r = release.encode()
    if len(c) > CHANGE_MAX:
        die("%s is %d bytes, the change block holds %d" % (changes, len(c), CHANGE_MAX))
    if not 0 < len(r) <= 64 or not all(0x21 <= x <= 0x7e for x in r):
        die("release name %r" % release)
    head = bytearray(HEAD)
    head[0:8] = MAGIC
    struct.pack_into("<IIQ", head, 8, 2, len(NAMES), seq)
    head[RELEASE_AT:RELEASE_AT + len(r)] = r
    if c:
        head[SLOT_AT:SLOT_AT + 8] = CHANGE
        struct.pack_into("<I", head, SLOT_AT + 8, len(c))
        head[TEXT_AT:TEXT_AT + len(c)] = c
    at = HEAD
    for i, p in enumerate(files):
        size = os.path.getsize(p)
        struct.pack_into("<16sQQ32s", head, 24 + 64 * i, NAMES[i].encode(), at, size, bytes.fromhex(sha_file(p)))
        at += blocks(size)
    if at > TOTAL:
        die("%d bytes, above %d" % (at, TOTAL))
    if max(-os.path.getsize(p) % HEAD for p in files) < STATEMENT_ROOM:
        die("no entry leaves %d bytes behind it for the inner statement: change the size of %s" % (STATEMENT_ROOM, files[-1]))
    struct.pack_into("<I", head, HEAD - 4, zlib.crc32(bytes(head[:HEAD - 4])))
    if os.path.lexists(upt + ".tmp"):
        os.unlink(upt + ".tmp")
    with os.fdopen(os.open(upt + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644), "wb") as w:
        w.write(head)
        for p in files:
            with open(p, "rb") as f:
                for b in iter(lambda: f.read(1 << 20), b""):
                    w.write(b)
            w.write(bytes(-os.path.getsize(p) % HEAD))
    os.rename(upt + ".tmp", upt)
    print("upt: %s %d bytes, seq %d, release %s, boot %d, initboot %d and rootfs %d bytes, change block %d bytes" %
          ((upt, at, seq, release) + tuple(os.path.getsize(p) for p in files) + (len(c),)))


def cmd_check(seq, release, changes, boot, initboot, rootfs, upt):
    h = read_upt(upt)
    files = inputs(boot, initboot, rootfs)
    if h["seq"] != seq or h["release"] != release:
        die("%s: seq %d release %s, the build has seq %d release %s" % (upt, h["seq"], h["release"], seq, release))
    if h["changes"] != open(changes, "rb").read():
        die("%s: the change block text is not %s" % (upt, changes))
    for ent, p in zip(h["entries"], files):
        n = os.path.getsize(p)
        if ent[2] != n or ent[3] != sha_file(p) or sha_file(upt, ent[1], n) != ent[3] or \
                not zeros_at(upt, ent[1] + n, -n % HEAD):
            die("%s: the %s entry is not %s, or its padding is not zero" % (upt, ent[0], p))
    print("upt: %s FNM500U1 v2, seq %d, release %s, change block %d bytes as %s, boot, initboot and rootfs equal to %s" %
          (upt, seq, release, len(h["changes"]), changes, " ".join(os.path.basename(p) for p in files)))


def cmd_seq(upt):
    print(read_upt(upt)["seq"])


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
    for line in h["changes"].decode(errors="replace").splitlines():
        print("changes %s" % line)


def cmd_id(upt, work, keep):
    h = read_upt(upt)
    _, off, size, sha = h["entries"][2]
    if not os.path.isdir(work):
        die("no dir %s" % work)
    if keep:
        try:
            fd, tmp = os.open(keep, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644), keep
        except FileExistsError:
            die("%s exists: read it, then remove it" % keep)
    else:
        fd, tmp = tempfile.mkstemp(dir=work)
    try:
        hs, left = hashlib.sha256(), size
        with open(upt, "rb") as f, os.fdopen(fd, "wb") as o:
            f.seek(off)
            while left:
                b = f.read(min(left, 1 << 20))
                if not b:
                    break
                hs.update(b)
                o.write(b)
                left -= len(b)
        if left or hs.hexdigest() != sha:
            die("%s: the rootfs entry is not its sha256" % upt)
        v = {}
        try:
            with tarfile.open(tmp, "r:gz") as tf:
                for m in tf:
                    k = m.name[len("./etc/funeos/"):] if m.name.startswith("./etc/funeos/") else ""
                    if k not in IDS:
                        continue
                    if k in v or not m.isreg() or m.size > 64:
                        die("the rootfs of %s has an etc/funeos/%s that is no file of one printable value" % (upt, k))
                    t = tf.extractfile(m).read().rstrip(b"\n")
                    if not re.fullmatch(rb"[\x21-\x7e]+", t):
                        die("the rootfs of %s has an etc/funeos/%s that is no file of one printable value" % (upt, k))
                    v[k] = t.decode()
        except (tarfile.TarError, OSError, EOFError) as e:
            die("the rootfs entry of %s does not read as a gzip tar: %s" % (upt, e))
    finally:
        if not keep:
            os.unlink(tmp)
    for k in IDS:
        if k not in v:
            die("the rootfs of %s has no etc/funeos/%s" % (upt, k))
    if v["seq"] != str(h["seq"]):
        die("%s head seq %d, its etc/funeos/seq %s" % (upt, h["seq"], v["seq"]))
    print("board %s\nversion %s\nseq %s\nbuild %s\nrootfs %s" % (v["board"], v["version"], v["seq"], v["build"], sha))


def main():
    a = sys.argv[1:]
    if a[:1] in (["pack"], ["check"]) and len(a) == 8 and NUM.fullmatch(a[1]):
        (cmd_pack if a[0] == "pack" else cmd_check)(int(a[1]), *a[2:8])
    elif a[:1] == ["rootfs"] and len(a) == 5 and NUM.fullmatch(a[3]):
        cmd_rootfs(a[1], a[2], int(a[3]), a[4])
    elif a[:1] == ["tree"] and len(a) == 4 and NUM.fullmatch(a[2]):
        cmd_tree(a[1], int(a[2]), a[3])
    elif a[:1] == ["seq"] and len(a) == 2:
        cmd_seq(a[1])
    elif a[:1] == ["info"] and len(a) == 2:
        cmd_info(a[1])
    elif a[:1] == ["id"] and len(a) in (3, 4):
        cmd_id(a[1], a[2], a[3] if len(a) == 4 else "")
    else:
        raise SystemExit("usage: upt.py pack|check SEQ RELEASE CHANGES BOOT INITBOOT ROOTFS UPT\n"
                         "       upt.py rootfs MANIFEST STAGE EPOCH OUT\n"
                         "       upt.py tree MANIFEST EPOCH ROOTFS\n"
                         "       upt.py seq UPT\n"
                         "       upt.py info UPT\n"
                         "       upt.py id UPT WORK [ROOTFS]")


if __name__ == "__main__":
    main()
