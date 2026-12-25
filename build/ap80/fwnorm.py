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
DATA_NODE = 1
DENT_NODE = 2
XENT_NODE = 3
TRUN_NODE = 4
PAD_NODE = 5
PAD_NODE_SZ = 28
PAD_BYTE = b"\xce"
SB_NODE = 6
MST_NODE = 7
REF_NODE = 8
IDX_NODE = 9
ORPH_NODE = 11
MST_NO_ORPHS = 2
UUID_OFF = 108
BLOCK = 4096
PAGE = 2048
KEY_MASK = 0x1FFFFFFF
FILE_MAX = 64 << 20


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


def tree(path, leb, name):
    from ubireader import settings
    from ubireader.ubi_io import ubi_file
    from ubireader.ubifs import ubifs, walk

    whole(path, leb, name)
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


def content(fs, node, p, name):
    from ubireader.ubifs.misc import decompress

    size, seen = node["ino"].size, set()
    if size > FILE_MAX:
        sys.exit(f"fwnorm: {p} in {name} has {size} bytes, more than {FILE_MAX}")
    buf = bytearray(size)
    for d in node.get("data", []):
        n = d.key["khash"] & 0x1FFFFFFF
        at = n * BLOCK
        fs.file.seek(d.offset)
        raw = fs.file.read(d.compr_len)
        part = decompress(d.compr_type, d.size, raw)
        if n in seen or len(raw) != d.compr_len or d.size != min(BLOCK, size - at) or len(part) != d.size:
            sys.exit(f"fwnorm: block {n} of {p} in {name} does not read")
        seen.add(n)
        buf[at:at + d.size] = part
    return bytes(buf)


def regular(fs, inodes, parts, name):
    node, p = find(inodes, parts, name), "/".join(parts)
    if not stat.S_ISREG(node["ino"].mode):
        sys.exit(f"fwnorm: {p} in {name} is not a regular file")
    return content(fs, node, p, name)


def seq(path, leb, name):
    fs, inodes = tree(path, leb, name)
    text = regular(fs, inodes, ("etc", "funeos", "seq"), name).decode("ascii", "replace").strip()
    if not re.fullmatch(r"0|[1-9][0-9]{0,9}", text):
        sys.exit(f"fwnorm: etc/funeos/seq in {name} holds {text!r}, not a seq")
    print(text)


def player(fs, inodes, name):
    data = regular(fs, inodes, ("usr", "bin", "funeos"), name)
    want = regular(fs, inodes, ("etc", "funeos", "build"), name).decode("ascii", "replace").strip()
    if hashlib.md5(data).hexdigest() != want:
        sys.exit(f"fwnorm: usr/bin/funeos in {name} is not the md5 {want!r} of its etc/funeos/build")
    return data


def ident(path, leb, name):
    fs, inodes = tree(path, leb, name)
    player(fs, inodes, name)
    for k in ("board", "version", "seq", "build"):
        text = regular(fs, inodes, ("etc", "funeos", k), name).decode("ascii", "replace").rstrip("\n")
        if not re.fullmatch(r"[!-~]{1,64}", text):
            sys.exit(f"fwnorm: etc/funeos/{k} in {name} is not one printable value")
        print(k, text)


def r5(name):
    a = 0
    for c in name:
        c -= (c & 0x80) << 1
        a = (a + (c << 4) + (c >> 4)) * 11 & 0xFFFFFFFF
    a &= KEY_MASK
    return a if a > 2 else a + 3


def leaf(node, ntype):
    inum, low = struct.unpack_from("<II", node, 24)
    if low >> 29 != ntype or not 0 < inum <= KEY_MASK or node[32:40].strip(b"\0"):
        return False
    low &= KEY_MASK
    if ntype == INO_NODE:
        return low == 0 and len(node) >= INO_NODE_SZ and \
            len(node) == INO_NODE_SZ + struct.unpack_from("<I", node, 112)[0] and node[116:132].strip(b"\0") == b""
    if ntype == DATA_NODE:
        return len(node) > 48 and struct.unpack_from("<H", node, 44)[0] <= 2
    n = struct.unpack_from("<H", node, 50)[0] if len(node) > 57 else 0
    name = node[56:56 + n]
    return n > 0 and len(node) == 57 + n and node[-1] == 0 and 0 not in name and low == r5(name) and \
        node[44:48] == b"\0\0\0\0"


def indexed(img, leb, name):
    todo, places, last = [struct.unpack_from("<II", img, leb + 48) + (None, None, None)], set(), None
    while todo:
        lnum, offs, size, want, up = todo.pop()
        at = lnum * leb + offs
        if offs + 24 > leb or at + 24 > len(img) or struct.unpack_from("<I", img, at)[0] != MAGIC:
            sys.exit(f"fwnorm: the index of {name} names no node at {lnum}:{offs}")
        if at in places:
            sys.exit(f"fwnorm: the index of {name} names the node at {at} twice")
        length, ntype = struct.unpack_from("<IB", img, at + 16)
        places.add(at)
        if size not in (None, length) or offs + length > leb:
            sys.exit(f"fwnorm: the node at {at} in {name} has another length than its branch")
        if ntype == IDX_NODE:
            n, level = struct.unpack_from("<HH", img, at + 24)
            if n == 0 or length != 28 + 20 * n or up not in (None, level + 1):
                sys.exit(f"fwnorm: bad index node at {at} in {name}")
            rows = [struct.unpack_from("<III8s", img, at + 28 + 20 * i) + (level,) for i in range(n)]
            if want not in (None, rows[0][3]):
                sys.exit(f"fwnorm: the index node at {at} in {name} has another first key than its branch")
            todo += reversed(rows)
        elif ntype in (INO_NODE, DATA_NODE, DENT_NODE):
            inum, low = struct.unpack_from("<II", img, at + 24)
            if up != 0 or img[at + 24:at + 32] != want or not leaf(img[at:at + length], ntype):
                sys.exit(f"fwnorm: the node at {at} in {name} does not fit its branch or its own lengths")
            if last is not None and ((inum, low) < last or ((inum, low) == last and ntype != DENT_NODE)):
                sys.exit(f"fwnorm: the keys of {name} are not in order at {at}")
            last = (inum, low)
        else:
            sys.exit(f"fwnorm: the index of {name} names a node of type {ntype} at {at}")
    return places


def whole(path, leb, name):
    img = open(path, "rb").read()
    if len(img) % leb or len(img) < 4 * leb:
        sys.exit(f"fwnorm: {name} is not whole LEBs")
    log, lpt = struct.unpack_from("<II", img, 56)
    ends, seen, masters = [0] * (len(img) // leb), [], []
    for at, length, ntype in nodes(img, leb):
        if struct.unpack_from("<I", img, at + 4)[0] != crc(img[at + 8:at + length]):
            sys.exit(f"fwnorm: bad node crc at {at} in {name}")
        if ntype in (XENT_NODE, TRUN_NODE, REF_NODE, ORPH_NODE):
            sys.exit(f"fwnorm: a node of type {ntype} at {at} in {name}, no fresh file system has one")
        if ntype == MST_NODE:
            masters.append(at)
        elif at >= leb and ntype in (INO_NODE, DATA_NODE, DENT_NODE, IDX_NODE):
            seen.append(at)
        if ntype == PAD_NODE:
            length += struct.unpack_from("<I", img, at + 24)[0]
        ends[at // leb] = at % leb + (length + 7 & ~7)
    for n, end in enumerate(ends):
        rest, gap = img[n * leb + end:(n + 1) * leb], -end % PAGE
        if gap < PAD_NODE_SZ and rest[:gap] == PAD_BYTE * gap:
            rest = rest[gap:]
        if not 3 + log <= n < 3 + log + lpt and rest.strip(b"\xff"):
            sys.exit(f"fwnorm: bytes after the last node of LEB {n} in {name}")
    if masters != [leb, 2 * leb] or img[leb + 24:leb + 512] != img[2 * leb + 24:2 * leb + 512]:
        sys.exit(f"fwnorm: {name} has other master nodes than one equal pair")
    if struct.unpack_from("<I", img, leb + 40)[0] != MST_NO_ORPHS:
        sys.exit(f"fwnorm: the master node of {name} has other flags than a fresh file system")
    if sorted(indexed(img, leb, name)) != seen:
        sys.exit(f"fwnorm: the index of {name} does not name each of its {len(seen)} nodes")


def write(path, leb, name, out):
    fs, inodes = tree(path, leb, name)
    todo, dirs, modes = [(1, "")], set(), []
    while todo:
        inum, rel = todo.pop()
        if inum in dirs:
            sys.exit(f"fwnorm: the directory /{rel} in {name} is in the tree twice")
        dirs.add(inum)
        modes.append((os.path.join(out, rel), stat.S_IMODE(inodes[inum]["ino"].mode)))
        names = set()
        for d in inodes[inum].get("dent", []):
            p = os.path.join(rel, d.name)
            if d.name in ("", ".", "..") or "/" in d.name or "\0" in d.name or d.name in names:
                sys.exit(f"fwnorm: the name {d.name!r} in /{rel} of {name} is no plain name or there twice")
            names.add(d.name)
            node = inodes.get(d.inum, {})
            if "ino" not in node:
                sys.exit(f"fwnorm: {p} in {name} has no inode")
            mode, to = node["ino"].mode, os.path.join(out, p)
            if stat.S_ISDIR(mode):
                os.mkdir(to)
                todo.append((d.inum, p))
            elif stat.S_ISREG(mode):
                with open(to, "xb") as f:
                    f.write(content(fs, node, p, name))
                modes.append((to, stat.S_IMODE(mode)))
            elif stat.S_ISLNK(mode):
                to_name = node["ino"].data
                if not to_name or b"\0" in to_name or len(to_name) != node["ino"].size:
                    sys.exit(f"fwnorm: the link {p} in {name} does not read")
                os.symlink(os.fsdecode(to_name), to)
            else:
                sys.exit(f"fwnorm: {p} in {name} has the mode {mode:o}, no file, directory or link")
    for p, mode in reversed(modes):
        os.chmod(p, mode)


def bins(path, leb, name, out):
    fs, inodes = tree(path, leb, name)
    data = player(fs, inodes, name)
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


def names(path, name):
    with open(path, "rb") as f:
        f.seek(16 * 2048)
        kinds = []
        while not kinds or kinds[-1] != 255:
            vd = f.read(2048)
            if len(vd) != 2048 or vd[1:6] != b"CD001" or len(kinds) == 2:
                sys.exit(f"fwnorm: {name} has other volume descriptors than one primary and the end")
            kinds.append(vd[0])
            if len(kinds) == 1:
                if vd[128:132] != b"\0\x08\x08\0":
                    sys.exit(f"fwnorm: {name} has another block size than 2048")
                lba, size = struct.unpack_from("<I", vd, 158)[0], struct.unpack_from("<I", vd, 166)[0]
        if kinds != [1, 255] or not 0 < size <= 1 << 20:
            sys.exit(f"fwnorm: {name} has other volume descriptors than one primary and the end")
        f.seek(lba * 2048)
        img = f.read(size)
    if len(img) != size:
        sys.exit(f"fwnorm: the root directory of {name} does not read")
    at, have = 0, []
    while at < size:
        n = img[at]
        if n == 0:
            at = (at // 2048 + 1) * 2048
            continue
        rec = img[at:at + n]
        k = rec[32] if len(rec) == n > 33 else 0
        own = rec[33:33 + k] in (b"\0", b"\1")
        if k == 0 or n != 33 + k + (k + 1) % 2 or rec[1] or rec[26] or rec[27] or rec[25] != (2 if own else 0):
            sys.exit(f"fwnorm: the directory record at {at} in {name} is not that of a plain file")
        if not own:
            have.append(rec[33:33 + k].decode("ascii", "replace"))
        at += n
    print("\n".join(have))


if len(sys.argv) == 5 and sys.argv[1] == "ubifs":
    fix(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
elif len(sys.argv) == 5 and sys.argv[1] == "mtimes":
    mtimes(sys.argv[2], int(sys.argv[3]), sys.argv[4])
elif len(sys.argv) == 4 and sys.argv[1] == "iso":
    iso(sys.argv[2], int(sys.argv[3]))
elif len(sys.argv) == 4 and sys.argv[1] == "names":
    names(sys.argv[2], sys.argv[3])
elif len(sys.argv) == 5 and sys.argv[1] == "seq":
    seq(sys.argv[2], int(sys.argv[3]), sys.argv[4])
elif len(sys.argv) == 6 and sys.argv[1] == "bins":
    bins(sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5])
elif len(sys.argv) == 5 and sys.argv[1] == "id":
    ident(sys.argv[2], int(sys.argv[3]), sys.argv[4])
elif len(sys.argv) == 6 and sys.argv[1] == "tree":
    write(sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5])
else:
    sys.exit("usage: fwnorm.py ubifs IMAGE LEB INODES | mtimes IMAGE LEB ROOTFS | iso IMAGE EPOCH | names IMAGE NAME |"
             " seq IMAGE LEB NAME | bins IMAGE LEB NAME DIR | id IMAGE LEB NAME | tree IMAGE LEB NAME DIR")
