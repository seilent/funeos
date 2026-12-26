#!/usr/bin/env python3
import hashlib
import os
import re
import struct
import sys

MAGIC = b"FNWRIMG1"
FOOT = len(MAGIC) + 8 + 32
IMG_MAX = 0x1000000


def fail(msg):
    print("addwriter.py: " + msg, file=sys.stderr)
    sys.exit(1)


def read(path):
    with open(path, "rb") as f:
        return f.read()


def split(path):
    data = read(path)
    m = re.search(rb"\nfuneos-trust [a-z]+\n\Z", data)
    if not m or data[:4] != b"\x7fELF":
        fail(f"{path} is no player that ends in its trust line")
    end, mark = m.start(), m.group()
    foot = data[max(end - FOOT, 0) : end]
    if foot[: len(MAGIC)] != MAGIC:
        return data[:end], None, mark
    size = struct.unpack_from("<Q", foot, len(MAGIC))[0]
    at = end - FOOT - size
    if not 0 < size <= IMG_MAX or at <= 0:
        fail(f"{path} names a writer of {size} bytes")
    img = data[at : at + size]
    if hashlib.sha256(img).digest() != foot[-32:]:
        fail(f"{path} holds a writer that differs from its sum")
    return data[:at], img, mark


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in ("put", "check"):
        fail("usage: addwriter.py put|check FUNEOS RECOVERY_IMG")
    player, img = sys.argv[2], read(sys.argv[3])
    sha = hashlib.sha256(img)
    if not 0 < len(img) <= IMG_MAX:
        fail(f"{sys.argv[3]} is {len(img)} bytes, want 1 to {IMG_MAX}")
    elf, held, mark = split(player)
    if sys.argv[1] == "check":
        if held != img:
            fail(f"{player} carries {'another' if held else 'no'} writer, want {sys.argv[3]}")
    else:
        tmp = f"{player}.{os.getpid()}.tmp"
        with open(tmp, "wb") as f:
            f.write(elf + img + MAGIC + struct.pack("<Q", len(img)) + sha.digest() + mark)
        os.chmod(tmp, os.stat(player).st_mode & 0o777)
        os.replace(tmp, player)
    print(f"addwriter.py: {player} carries the writer {sha.hexdigest()}, {len(img)} bytes")


main()
