import hashlib
import os
import re
import stat
import struct
import sys
import time
import zlib

MAGIC = 0x06101831
INO_NODE = 0
INO_NODE_SZ = 160
PAD_NODE = 5
SB_NODE = 6
UUID_OFF = 108


def crc(buf):
    return ~zlib.crc32(buf) & 0xFFFFFFFF


def nodes(img, leb):
    for base in range(0, len(img), leb):
        off = 0
        while off + 24 <= leb:
            at = base + off
            magic, _, _, length, ntype = struct.unpack_from("<IIQIB", img, at)
            if magic != MAGIC:
                break
            if length < 24 or off + length > leb:
                sys.exit(f"fwnorm: bad node length {length} at {at}")
            yield at, length, ntype
            if ntype == PAD_NODE:
                length += struct.unpack_from("<I", img, at + 24)[0]
                if off + length > leb:
                    sys.exit(f"fwnorm: bad padding at {at}")
            off += (length + 7) & ~7


def fix(path, leb, want):
    img = bytearray(open(path, "rb").read())
    sb = None
    inos = 0
    for at, length, ntype in nodes(img, leb):
        if struct.unpack_from("<I", img, at + 4)[0] != crc(img[at + 8:at + length]):
            sys.exit(f"fwnorm: bad node crc at {at} in {path}")
        if at < leb and ntype != SB_NODE:
            continue
        if ntype == INO_NODE:
            if length < INO_NODE_SZ:
                sys.exit(f"fwnorm: short inode node at {at} in {path}")
            mtime = struct.unpack_from("<Q", img, at + 72)[0]
            mnsec = struct.unpack_from("<I", img, at + 88)[0]
            struct.pack_into("<QQ", img, at + 56, mtime, mtime)
            struct.pack_into("<II", img, at + 80, mnsec, mnsec)
        elif ntype == SB_NODE:
            sb = (at, length)
        else:
            continue
        struct.pack_into("<I", img, at + 4, crc(img[at + 8:at + length]))
        inos += ntype == INO_NODE
    if sb is None:
        sys.exit(f"fwnorm: no superblock node in {path}")
    if inos != want:
        sys.exit(f"fwnorm: {inos} inode nodes in {path}, the tree has {want}")
    at, length = sb
    img[at + UUID_OFF:at + UUID_OFF + 16] = bytes(16)
    struct.pack_into("<I", img, at + 4, crc(img[at + 8:at + length]))
    uuid = bytearray(hashlib.sha256(img).digest()[:16])
    uuid[6] = uuid[6] & 0x0F | 0x50
    uuid[8] = uuid[8] & 0x3F | 0x80
    img[at + UUID_OFF:at + UUID_OFF + 16] = uuid
    struct.pack_into("<I", img, at + 4, crc(img[at + 8:at + length]))
    open(path, "wb").write(img)
    print(f"fwnorm: {inos} inodes, uuid {uuid.hex()}")


def mtimes(path, leb, root):
    from ubireader.ubi_io import ubi_file
    from ubireader.ubifs import ubifs, walk

    fs = ubifs(ubi_file(path, leb, 0, None))
    inodes = {}
    walk.index(fs, fs.master_node.root_lnum, fs.master_node.root_offs, inodes, [])
    todo = [(1, root)]
    done = 0
    while todo:
        inum, p = todo.pop()
        t = inodes[inum]["ino"].mtime_sec
        os.utime(p, (t, t), follow_symlinks=False)
        done += 1
        for d in inodes[inum].get("dent", []):
            todo.append((d.inum, os.path.join(p, d.name)))
    print(f"fwnorm: {done} mtimes set under {root}")


def tree(path, leb):
    from ubireader import settings
    from ubireader.ubi_io import ubi_file
    from ubireader.ubifs import ubifs, walk

    settings.error_action = "exit"
    fs = ubifs(ubi_file(path, leb, 0, None))
    inodes = {}
    walk.index(fs, fs.master_node.root_lnum, fs.master_node.root_offs, inodes, [])
    return fs, inodes


def find(inodes, parts, name):
    inum = 1
    for n, part in enumerate(parts):
        if not stat.S_ISDIR(inodes[inum]["ino"].mode):
            sys.exit(f"fwnorm: {'/'.join(parts[:n])} in {name} is no directory")
        hits = [d.inum for d in inodes[inum].get("dent", []) if d.name == part]
        if len(hits) != 1 or hits[0] not in inodes:
            sys.exit(f"fwnorm: {len(hits)} of {'/'.join(parts)} in {name}, want one")
        inum = hits[0]
    return inodes[inum]


def regular(fs, inodes, parts, name):
    from ubireader.ubifs.output import _process_reg_file

    node, p = find(inodes, parts, name), "/".join(parts)
    if not stat.S_ISREG(node["ino"].mode):
        sys.exit(f"fwnorm: {p} in {name} is not a regular file")
    return _process_reg_file(fs, node, p)


def seq(path, leb, name):
    fs, inodes = tree(path, leb)
    text = regular(fs, inodes, ("etc", "funeos", "seq"), name).decode("ascii", "replace").strip()
    if not re.fullmatch(r"0|[1-9][0-9]{0,9}", text):
        sys.exit(f"fwnorm: etc/funeos/seq in {name} holds {text!r}, not a seq")
    print(text)


def bins(path, leb, name, out):
    fs, inodes = tree(path, leb)
    data = regular(fs, inodes, ("usr", "bin", "funeos"), name)
    want = regular(fs, inodes, ("etc", "funeos", "build"), name).decode("ascii", "replace").strip()
    if hashlib.md5(data).hexdigest() != want:
        sys.exit(f"fwnorm: usr/bin/funeos in {name} is not the md5 {want!r} of its etc/funeos/build")
    names = sorted(d.name for d in find(inodes, ("usr", "bin"), name).get("dent", []))
    with open(os.path.join(out, "funeos"), "wb") as f:
        f.write(data)
    with open(os.path.join(out, "names"), "w") as f:
        f.writelines(n + "\n" for n in names)


def iso(path, epoch):
    img = bytearray(open(path, "rb").read())
    pvd = 16 * 2048
    if img[pvd:pvd + 6] != b"\x01CD001":
        sys.exit(f"fwnorm: no primary volume descriptor in {path}")
    t = time.gmtime(epoch)
    vol = time.strftime("%Y%m%d%H%M%S", t).encode() + b"00\x00"
    for off in (813, 830, 864):
        img[pvd + off:pvd + off + 17] = vol
    rec = bytes([t.tm_year - 1900, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, 0])
    img[pvd + 156 + 18:pvd + 156 + 25] = rec
    lba, size = struct.unpack_from("<I", img, pvd + 156 + 2)[0], struct.unpack_from("<I", img, pvd + 156 + 10)[0]
    at, end, n = lba * 2048, lba * 2048 + size, 0
    while at < end:
        if img[at] == 0:
            at = (at // 2048 + 1) * 2048
            continue
        img[at + 18:at + 25] = rec
        at += img[at]
        n += 1
    open(path, "wb").write(img)
    print(f"fwnorm: iso dates {time.strftime('%Y-%m-%d %H:%M:%S', t)} on {n} records")


if len(sys.argv) == 5 and sys.argv[1] == "ubifs":
    fix(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
elif len(sys.argv) == 5 and sys.argv[1] == "mtimes":
    mtimes(sys.argv[2], int(sys.argv[3]), sys.argv[4])
elif len(sys.argv) == 4 and sys.argv[1] == "iso":
    iso(sys.argv[2], int(sys.argv[3]))
elif len(sys.argv) == 5 and sys.argv[1] == "seq":
    seq(sys.argv[2], int(sys.argv[3]), sys.argv[4])
elif len(sys.argv) == 6 and sys.argv[1] == "bins":
    bins(sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5])
else:
    sys.exit("usage: fwnorm.py ubifs IMAGE LEB INODES | mtimes IMAGE LEB ROOTFS | iso IMAGE EPOCH | seq IMAGE LEB NAME |"
             " bins IMAGE LEB NAME DIR")
