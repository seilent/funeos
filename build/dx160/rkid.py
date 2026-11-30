import hashlib, struct, sys


def rkid(d):
    ks, ka, rs, ra, ss, sa, ta, ps = struct.unpack_from("<8I", d, 8)
    unused = d[40:48]
    name = d[48:64]
    cmdline = d[64:576]
    pg = lambda x: (x + ps - 1) // ps * ps
    ko = ps
    ro = ko + pg(ks)
    so = ro + pg(rs)
    h = hashlib.sha1()
    h.update(d[ko:ko + ks]); h.update(struct.pack("<I", ks))
    h.update(d[ro:ro + rs]); h.update(struct.pack("<I", rs))
    h.update(d[so:so + ss]); h.update(struct.pack("<I", ss))
    h.update(struct.pack("<I", ta)); h.update(struct.pack("<I", ps))
    h.update(unused); h.update(name); h.update(cmdline)
    return h.digest(), so + pg(ss)


def main():
    mode, path = sys.argv[1], sys.argv[2]
    d = bytearray(open(path, "rb").read())
    if d[:8] != b"ANDROID!":
        sys.exit("rkid.py: %s is no Android boot image" % path)
    dig, end = rkid(d)
    ks, rs, ss = (struct.unpack_from("<I", d, o)[0] for o in (8, 16, 24))
    if ks % 4 or rs % 4 or ss % 4:
        sys.exit("rkid.py: kernel, ramdisk and second sizes %d %d %d must be multiples of 4 (U-Boot hashes in words)" % (ks, rs, ss))
    if mode == "check":
        print(path, "id", bytes(d[576:596]).hex(), "rk", dig.hex(), "ok" if d[576:596] == dig else "MISMATCH")
        sys.exit(0 if d[576:596] == dig else 1)
    if mode == "fix":
        d[576:608] = dig + b"\0" * 12
        open(path, "wb").write(d)
        print(path, "id set", dig.hex(), "end", end)
        return
    sys.exit("rkid.py: mode check or fix")


main()
