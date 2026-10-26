import os
import stat
import sys


def pad(f, n):
    f.write(b"\0" * ((4 - n % 4) % 4))


def entry(f, ino, name, mode, uid, gid, mtime, data=b"", rdev=(0, 0), nlink=1):
    name = name.lstrip("/").encode() + b"\0"
    hdr = "070701" + "".join("%08X" % v for v in (
        ino, mode, uid, gid, nlink, mtime, len(data), 0, 0, rdev[0], rdev[1], len(name), 0))
    f.write(hdr.encode())
    f.write(name)
    pad(f, 110 + len(name))
    f.write(data)
    pad(f, len(data))


def main():
    src, out, mtime = sys.argv[1], sys.argv[2], int(sys.argv[3])
    rows = []
    for line in open(src):
        line = line.split()
        if line:
            rows.append(line)
    rows.sort(key=lambda r: r[1])
    with open(out, "wb") as f:
        for ino, r in enumerate(rows, 721):
            kind, name = r[0], r[1]
            if kind == "dir":
                entry(f, ino, name, stat.S_IFDIR | int(r[2], 8), int(r[3]), int(r[4]), mtime, nlink=2)
            elif kind == "file":
                data = open(r[2], "rb").read()
                entry(f, ino, name, stat.S_IFREG | int(r[3], 8), int(r[4]), int(r[5]), mtime, data)
            elif kind == "slink":
                entry(f, ino, name, stat.S_IFLNK | int(r[3], 8), int(r[4]), int(r[5]), mtime, r[2].encode())
            elif kind == "nod":
                t = stat.S_IFCHR if r[5] == "c" else stat.S_IFBLK
                entry(f, ino, name, t | int(r[2], 8), int(r[3]), int(r[4]), mtime, rdev=(int(r[6]), int(r[7])))
            else:
                sys.exit("cpio.py: unknown entry " + kind)
        entry(f, 0, "TRAILER!!!", 0, 0, 0, 0)
        n = f.tell()
        f.write(b"\0" * ((512 - n % 512) % 512))


main()
