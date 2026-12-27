import gzip
import lzma
import os
import struct
import sys

KINDS = {"d": 0o040000, "f": 0o100000, "l": 0o120000, "c": 0o020000}


def rows(manifest):
    want = {}
    for line in open(manifest):
        p, t, m, frm, *src = line.rstrip("\n").split(" ", 4)
        want[p[2:]] = (t, int(m, 8), src[0] if src else "")
    return want


def write(manifest, stage, epoch, out, comp="gzip", fname=""):
    blob = bytearray()

    def entry(ino, name, mode, nlink, data, rmaj=0, rmin=0):
        n = name.encode() + b"\0"
        h = b"070701" + b"".join(b"%08X" % v for v in (ino, mode, 0, 0, nlink, epoch, len(data), 0, 0, rmaj, rmin, len(n), 0))
        blob.extend(h + n + b"\0" * (-(len(h) + len(n)) % 4) + data + b"\0" * (-len(data) % 4))

    for ino, (p, t, m, frm, *src) in enumerate(sorted(line.rstrip("\n").split(" ", 4) for line in open(manifest)), 1):
        name, full = p[2:], os.path.join(stage, p[2:])
        if t == "f":
            data = open(full, "rb").read()
        elif t == "l":
            data = os.readlink(full).encode()
        else:
            data = b""
        major, minor = map(int, src[0].split(":")) if t == "c" else (0, 0)
        entry(ino, name, KINDS[t] | (0o777 if t == "l" else int(m, 8)), 2 if t == "d" else 1, data, major, minor)
    entry(0, "TRAILER!!!", 0, 1, b"")
    blob.extend(b"\0" * (-len(blob) % 512))
    with open(out, "wb") as f:
        if comp == "lzma":
            f.write(lzma.compress(bytes(blob), lzma.FORMAT_ALONE, preset=9))
        else:
            z = gzip.compress(bytes(blob), 9, mtime=0)
            if fname:
                assert z[3] == 0, f"gzip header flags {z[3]}, want none"
                z = z[:3] + b"\x08" + z[4:10] + fname.encode("ascii") + b"\0" + z[10:]
            f.write(z)


def unpack(img, root):
    dirs, links = [], set()
    os.mkdir(root)
    for name, (v, data) in sorted(read(img)[0].items()):
        parts = name.split("/")
        assert not name.startswith("/") and ".." not in parts, f"{name}: not a relative name inside the root"
        assert not any("/".join(parts[:i]) in links for i in range(1, len(parts))), f"{name}: under a link"
        full, t, mode = os.path.join(root, name), v[1] >> 12, v[1] & 0o7777
        if t == 4:
            os.makedirs(full, exist_ok=True)
            dirs.append((full, mode))
        elif t == 8:
            fd = os.open(full, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
            with os.fdopen(fd, "wb") as f:
                f.write(data)
            os.chmod(full, mode)
        elif t == 10:
            os.symlink(data.decode(), full)
            links.add(name)
    for full, mode in reversed(dirs):
        os.chmod(full, mode)


def read(img, lz=True):
    d = open(img, "rb").read()
    ksz, rsz, page = struct.unpack_from("<I", d, 8)[0], struct.unpack_from("<I", d, 16)[0], struct.unpack_from("<I", d, 36)[0]
    at = page + -(-ksz // page) * page
    if d[at:at + 4] == b"\x88\x16\x88\x58":
        at, rsz = at + 512, rsz - 512
    kind = "gzip" if d[at:at + 2] == b"\x1f\x8b" or not lz else "lzma"
    blob = gzip.decompress(d[at:at + rsz]) if kind == "gzip" else lzma.decompress(d[at:at + rsz], lzma.FORMAT_ALONE)
    got, at = {}, 0
    while True:
        assert blob[at:at + 6] == b"070701", f"newc magic at {at}"
        v = [int(blob[at + 6 + 8 * i:at + 14 + 8 * i], 16) for i in range(13)]
        at += 110
        name = blob[at:at + v[11] - 1].decode()
        at += v[11] + (-(110 + v[11]) % 4)
        data = blob[at:at + v[6]]
        at += v[6] + (-v[6] % 4)
        if name == "TRAILER!!!":
            break
        assert name not in got, f"{name} twice"
        assert v[0] not in {g[0][0] for g in got.values()}, f"{name}: inode {v[0]} twice"
        assert v[4] == (2 if v[1] >> 12 == 4 else 1), f"{name}: nlink {v[4]}"
        got[name] = (v, data)
    assert not blob[at:].strip(b"\0"), "bytes after the trailer"
    return got, rsz, len(blob), kind


def check(manifest, img, epoch, machine=183, root=False, lz=False):
    arch, cls = {183: ("aarch64", 2), 40: ("arm", 1)}[machine]
    got, rsz, size, kind = read(img, root or lz)
    assert not lz or kind == "lzma", f"{os.path.basename(img)} ramdisk is {kind}, built lzma"
    want = rows(manifest)
    stock = {c[0][2:] for c in (line.split(" ", 4) for line in open(manifest)) if c[3] == "stock"} if root else set()
    assert set(got) == set(want), f"entries differ: {sorted(set(got) ^ set(want))[:10]}"
    elf = dyn = rel = 0
    for name, (t, m, src) in want.items():
        v, data = got[name]
        mode = v[1]
        assert mode >> 12 == KINDS[t] >> 12 and mode & 0o7777 == m, f"{name}: mode {mode:o}, built {t} {m:o}"
        assert v[2] == 0 and v[3] == 0 and v[5] == epoch, f"{name}: owner {v[2]}:{v[3]} or mtime {v[5]}"
        assert not mode & 0o6000, f"{name}: setuid or setgid"
        if t == "f":
            assert data == open(src, "rb").read(), f"{name}: content differs from {src}"
            if data[:4] == b"\x7fELF":
                etype, mach = struct.unpack_from("<HH", data, 16)
                if data[4] == 2:
                    phoff, = struct.unpack_from("<Q", data, 32)
                    phsz, phn = struct.unpack_from("<HH", data, 54)
                else:
                    phoff, = struct.unpack_from("<I", data, 28)
                    phsz, phn = struct.unpack_from("<HH", data, 42)
                interp = any(struct.unpack_from("<I", data, phoff + i * phsz)[0] in ((2, 3) if root else (3,)) for i in range(phn))
                obj = root and etype not in (2, 3)
                assert data[4] == cls and mach == machine and (not (interp or obj) or name in stock), f"{name}: not a static {arch} ELF"
                elf += 1
                dyn += interp
                rel += obj
        elif t == "l":
            assert data.decode() == src, f"{name}: link to {data.decode()}, built {src}"
        elif t == "c":
            assert (v[9], v[10]) == tuple(map(int, src.split(":"))), f"{name}: device {v[9]}:{v[10]}"
    init = want.get("init")
    script = init and init[0] == "f" and init[1] == 0o755 and got["init"][1].startswith(b"#!/bin/sh\n")
    assert script or root and init == ("l", 0o777, "bin/busybox"), "no /init script or busybox link" if root else "no /init script"
    assert want.get("bin/sh") == ("l", 0o777, "../bin/busybox"), "/bin/sh is not busybox"
    assert want.get("dev/console") == ("c", 0o600, "5:1"), "no /dev/console"
    print(f"cpio: {os.path.basename(img)} ramdisk {kind} newc, {len(got)} entries as built (owner 0:0, mtime {epoch}, no setuid"
          f" or setgid), {elf - dyn - rel} static {arch} ELF{f', {dyn} dynamic stock ELF' if dyn else ''}"
          f"{f', {rel} relocatable stock ELF' if rel else ''},"
          f" /init {'a #!/bin/sh script' if script else 'busybox init'}, {rsz} bytes, {size} unpacked")


verb, args = (sys.argv[1], sys.argv[2:]) if len(sys.argv) > 1 else ("", [])
if verb == "write" and (len(args) == 4 or len(args) == 5 and args[4] in ("gzip", "lzma") or
                        len(args) == 6 and args[4] == "gzip" and args[5]):
    write(args[0], args[1], int(args[2]), *args[3:])
elif verb == "unpack" and len(args) == 2:
    unpack(args[0], args[1])
elif verb == "read" and len(args) == 1:
    for name, (v, data) in sorted(read(args[0])[0].items()):
        print(f"{v[1]:o} {v[2]}:{v[3]} {v[5]} {v[6]} {name}")
elif verb == "find" and len(args) >= 2:
    for name, (v, data) in sorted(read(args[0])[0].items()):
        for t in args[1:]:
            if t.encode() in data:
                print(f"{name} {t}")
elif verb == "check" and len(args) >= 3 and args[3:] in ([], ["183"], ["40"], ["root"], ["183", "root"], ["40", "root"],
                                                         ["lzma"], ["183", "lzma"], ["40", "lzma"]):
    root = len(args) > 3 and args[-1] == "root"
    lz = len(args) > 3 and args[-1] == "lzma"
    check(args[0], args[1], int(args[2]), *map(int, args[3:len(args) - (root or lz)]), root=root, lz=lz)
else:
    print("usage: cpio.py write MANIFEST STAGE EPOCH OUT [gzip [FNAME]|lzma] | read IMG | find IMG TEXT... | unpack IMG DIR"
          " | check MANIFEST IMG EPOCH [MACHINE] [root|lzma]",
          file=sys.stderr)
    sys.exit(2)
