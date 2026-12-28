import hashlib
import struct
import sys

MTK_MAGIC = 0x58881688
MTK_RAMDISK = (b"ROOTFS", b"RECOVERY")
RAM = {12: 0x80008000, 20: 0x84000000, 32: 0x80000100}
WRITER = b"funeos-writer"


def pad(n, p):
    return -(-n // p) * p


def parse_boot(d):
    if d[:8] != b"ANDROID!":
        raise SystemExit("not an Android boot image")
    ks, ka, rs, ra, ss, sa, ta, ps = struct.unpack_from("<8I", d, 8)
    k0 = ps
    r0 = k0 + pad(ks, ps)
    s0 = r0 + pad(rs, ps)
    end = s0 + pad(ss, ps)
    return {
        "ps": ps,
        "hdr": d[:ps],
        "kernel": d[k0:k0 + ks],
        "ramdisk": d[r0:r0 + rs],
        "second": d[s0:s0 + ss],
        "end": end,
    }


def boot_id(k, r, s):
    h = hashlib.sha1()
    for b in (k, r, s):
        h.update(b)
        h.update(struct.pack("<I", len(b)))
    return h.digest()


def mtk_split(blob, want):
    magic, size = struct.unpack_from("<II", blob, 0)
    name = blob[8:40].rstrip(b"\0")
    if magic != MTK_MAGIC or name != want:
        raise SystemExit("bad MTK header: %08x %r" % (magic, name))
    if size != len(blob) - 512:
        raise SystemExit("MTK size %d, payload %d" % (size, len(blob) - 512))
    return blob[:512], blob[512:]


def mtk_header(name, size):
    return struct.pack("<II", MTK_MAGIC, size) + name.ljust(32, b"\0") + b"\xff" * 472


def mtk_kernel(src, z):
    head, own = mtk_split(src, b"KERNEL")
    if mtk_header(b"KERNEL", len(own)) != head:
        raise SystemExit("the stock KERNEL header is not the one mkboot.py writes")
    if struct.unpack_from("<III", z, 0x24) != (0x016F2818, 0, len(z)):
        raise SystemExit("not a zImage of %d bytes" % len(z))
    return mtk_header(b"KERNEL", len(z)) + z


def cpio_parse(data):
    out = []
    o = 0
    while True:
        h = data[o:o + 110]
        if h[:6] != b"070701":
            raise SystemExit("not a newc cpio entry at %d" % o)
        f = [int(h[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
        n0 = o + 110
        name = data[n0:n0 + f[11] - 1].decode()
        d0 = pad(n0 + f[11], 4)
        d1 = d0 + f[6]
        nxt = pad(d1, 4)
        out.append({"name": name, "f": f, "raw": data[o:nxt], "data": data[d0:d1], "upper": not any(c in b"abcdef" for c in h[6:110])})
        o = nxt
        if name == "TRAILER!!!":
            return out, data[o:]


def stock(path):
    raw = open(path, "rb").read()
    end = parse_boot(raw)["end"]
    if len(raw) < end:
        raise SystemExit("%s is %d bytes, its header needs %d" % (path, len(raw), end))
    return raw[:end]


def own(src, rd, name, z=None):
    b = parse_boot(src)
    mtk_split(b["kernel"], b"KERNEL")
    mh, _ = mtk_split(b["ramdisk"], b"ROOTFS")
    if rd[:2] != b"\x1f\x8b":
        raise SystemExit("the ramdisk is not gzip")
    if name not in MTK_RAMDISK:
        raise SystemExit("ramdisk header name %r, want ROOTFS or RECOVERY" % name)
    nmh = bytearray(mh)
    struct.pack_into("<I", nmh, 4, len(rd))
    nmh[8:40] = name.ljust(32, b"\0")
    nrd = bytes(nmh) + rd
    hdr = bytearray(b["hdr"])
    kern = b["kernel"]
    if z is not None:
        kern = mtk_kernel(kern, z)
        struct.pack_into("<I", hdr, 8, len(kern))
        for o, a in RAM.items():
            struct.pack_into("<I", hdr, o, a)
    struct.pack_into("<I", hdr, 16, len(nrd))
    policy = "kept"
    if bytes(b["hdr"][576:596]) == boot_id(b["kernel"], b["ramdisk"], b["second"]):
        hdr[576:608] = boot_id(kern, nrd, b["second"]) + b"\0" * 12
        policy = "recomputed"
    elif z is not None:
        raise SystemExit("the stock boot's id is not the sum of its parts")
    img = bytes(hdr)
    for part in (kern, nrd, b["second"]):
        img += part + b"\0" * (pad(len(part), b["ps"]) - len(part))
    if name == b"RECOVERY":
        img += WRITER.ljust(b["ps"], b"\0")
    return img, policy


def check(src, rd, img, cap, name, z=None):
    want, policy = own(src, rd, name, z)
    if img != want:
        raise SystemExit("boot.img does not rebuild byte equal from the stock boot and the ramdisk")
    a, b = parse_boot(src), parse_boot(img)
    ha, hb = a["hdr"], b["hdr"]
    free = {16} if z is None else {8, 16, *RAM}
    if any(ha[o:o + 4] != hb[o:o + 4] for o in range(0, 576, 4) if o not in free) or ha[608:] != hb[608:]:
        raise SystemExit("boot header changed outside %s and id" % ("ramdisk_size" if z is None else "the sizes, the RAM addresses"))
    if z is not None:
        if any(hb[64:576]) or any(hb[608:1632]):
            raise SystemExit("the boot header holds a command line")
        if any(struct.unpack_from("<I", hb, o)[0] != v for o, v in RAM.items()):
            raise SystemExit("the boot header holds other RAM addresses")
        if mtk_split(b["kernel"], b"KERNEL")[1] != z:
            raise SystemExit("the kernel is not the zImage")
    elif a["kernel"] != b["kernel"]:
        raise SystemExit("kernel is not the stock boot's")
    if a["second"] != b["second"] or b["end"] + (b["ps"] if name == b"RECOVERY" else 0) != len(img):
        raise SystemExit("second or length is not the stock boot's")
    omh, _ = mtk_split(a["ramdisk"], b"ROOTFS")
    nmh, gz = mtk_split(b["ramdisk"], name)
    if omh[:4] != nmh[:4] or omh[40:] != nmh[40:] or gz != rd:
        raise SystemExit("ramdisk header changed outside its size and name, or the ramdisk is not ramdisk.img")
    if len(img) > cap:
        raise SystemExit("boot.img %d bytes, the bootimg partition holds %d" % (len(img), cap))
    return policy


def main():
    a = sys.argv[1:]
    if a[:1] == ["kernel"] and len(a) == 3:
        _, z = mtk_split(parse_boot(stock(a[1]))["kernel"], b"KERNEL")
        open(a[2], "wb").write(z)
        return
    z = None
    if (a[:1], len(a)) in ((["own"], 6), (["check"], 7)):
        z = open(a.pop(), "rb").read()
    if a[:1] == ["own"] and len(a) == 5:
        src, rd, name = stock(a[1]), open(a[2], "rb").read(), a[4].encode()
        img, policy = own(src, rd, name, z)
        open(a[3], "wb").write(img)
    elif a[:1] == ["check"] and len(a) == 6 and a[4].isdigit():
        src, rd, img, name = stock(a[1]), open(a[2], "rb").read(), open(a[3], "rb").read(), a[5].encode()
        policy = check(src, rd, img, int(a[4]), name, z)
    else:
        raise SystemExit("usage: mkboot.py own <stock boot> <ramdisk.img> <out> ROOTFS|RECOVERY [zImage]\n"
                         "       mkboot.py check <stock boot> <ramdisk.img> <boot.img> <cap> ROOTFS|RECOVERY [zImage]\n"
                         "       mkboot.py kernel <stock boot> <zImage out>")
    k = parse_boot(img)["kernel"]
    print("stock %d md5 %s" % (len(src), hashlib.md5(src).hexdigest()))
    print("kernel %d md5 %s" % (len(k), hashlib.md5(k).hexdigest()))
    named = "" if name == b"ROOTFS" else ", named " + name.decode()
    print("ramdisk %d gzip md5 %s in the stock ROOTFS header%s" % (len(rd), hashlib.md5(rd).hexdigest(), named))
    print("id %s" % policy)
    if a[0] == "own":
        print("out %d md5 %s" % (len(img), hashlib.md5(img).hexdigest()))
    else:
        print("boot.img %d md5 %s rebuilt byte equal, within %s" % (len(img), hashlib.md5(img).hexdigest(), a[4]))


if __name__ == "__main__":
    main()
