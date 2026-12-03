import functools
import gzip
import hashlib
import re
import struct
import sys

MTK_MAGIC = 0x58881688
GUARDED = (b"optproc_for_boot.sh", b"optproc_for_boot_1291.sh", b"optproc_for_updater.sh",
           b"optproc_for_updater_1291.sh", b"sony_tovis_updater.sh", b"cxd3778gf_ucom_fwupdate.sh",
           b"cxd3778gf_ucom_fwerase.sh", b"nfc_cxd225x_updater.sh")
SONYDRV = re.compile(rb"/system/bin/load_sony_driver(?![_0-9A-Za-z])")
RELEASE_BANNED = (b"start adbd", b"start sshd", b"start icx_console", b"class_start hagoromo")
MODELS = ("a30", "a50")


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


def cpio_entry(f, name, data, upper):
    nb = name.encode() + b"\0"
    f = list(f)
    f[6] = len(data)
    f[11] = len(nb)
    fmt = b"%08X" if upper else b"%08x"
    e = b"070701" + b"".join(fmt % x for x in f) + nb
    e += b"\0" * (pad(len(e), 4) - len(e))
    e += data
    e += b"\0" * (pad(len(e), 4) - len(e))
    return e


def add_import(rc, line):
    lines = rc.split(b"\n")
    last = max((i for i, l in enumerate(lines) if l.startswith(b"import ")), default=-1)
    lines.insert(last + 1, line)
    return b"\n".join(lines)


def line_edits(name, data, md5, ops):
    got = hashlib.md5(data).hexdigest()
    if got != md5:
        raise SystemExit("%s md5 %s, the edits name %s" % (name, got, md5))
    lines = data.split(b"\n")
    count = len(lines) - 1 if lines[-1] == b"" else len(lines)
    put = {}
    for n0, n1, old, new in ops:
        if n0 < 1 or n1 < n0 or n1 > count:
            raise SystemExit("%s has no lines %d to %d" % (name, n0, n1))
        for n in range(n0, n1 + 1):
            if n in put:
                raise SystemExit("%s line %d edited twice" % (name, n))
            l = lines[n - 1]
            if old is not None and l.strip() != old:
                raise SystemExit("%s line %d is %r, the edits name %r" % (name, n, l, old))
            put[n] = None if new is None else l[:len(l) - len(l.lstrip())] + new
    out = []
    for n, l in enumerate(lines, 1):
        if n not in put:
            out.append(l)
        elif put[n] is not None:
            out.append(put[n])
    return b"\n".join(out)


def file_edit(name, md5, ops, data):
    d = line_edits(name, data, md5, ops)
    return add_import(d, b"import /init.funeos.rc") if name == "init.rc" else d


def read_edits(path, base, rootfs, model):
    files = {}
    adds = []
    pend = None
    for no, raw in enumerate(open(path, "rb").read().split(b"\n"), 1):
        if not raw.strip():
            continue
        m = raw.split(b" ", 1)
        if m[0].decode() in MODELS:
            if len(m) == 1 or not m[1].strip():
                raise SystemExit("%s:%d: %r names a model and no edit" % (path, no, raw))
            if m[0].decode() != model:
                continue
            raw = m[1]
        w = raw.split(b" ", 3)
        op = w[0].decode()
        bad = "%s:%d: %r" % (path, no, raw)
        if pend is not None and op != "with":
            raise SystemExit(bad + " follows a replace with no with line")
        if op == "file" and len(w) == 3:
            name = w[1].decode()
            if name in files:
                raise SystemExit(bad + " names its file twice")
            files[name] = (w[2].decode(), [])
        elif op in ("drop", "replace", "with", "range") and len(w) == 4 and w[2].isdigit():
            name = w[1].decode()
            n = int(w[2])
            if name not in files:
                raise SystemExit(bad + " edits a file with no file line")
            if op == "drop":
                files[name][1].append((n, n, w[3].strip(), None))
            elif op == "replace":
                pend = (name, n, w[3].strip())
            elif op == "with":
                if pend is None or pend[:2] != (name, n):
                    raise SystemExit(bad + " is not its replace's line")
                files[name][1].append((n, n, pend[2], w[3].strip()))
                pend = None
            elif w[3].isdigit():
                files[name][1].append((n, int(w[3]), None, None))
            else:
                raise SystemExit(bad)
        elif op == "add" and len(w) == 4 and b" " not in w[3]:
            adds.append((w[1].decode(), open(base + "/" + w[2].decode(), "rb").read(), w[3].decode()))
        elif op == "cut" and len(raw.split(b" ")) == 6:
            _, entry, src, md5, n, stock = raw.decode().split(" ")
            if rootfs is None:
                raise SystemExit(bad + " needs --rootfs")
            data = open(rootfs + "/" + src, "rb").read()
            if hashlib.md5(data).hexdigest() != md5 or not n.isdigit():
                raise SystemExit(bad + ": %s md5 %s" % (src, hashlib.md5(data).hexdigest()))
            lines = data.split(b"\n")
            if len(lines) <= int(n):
                raise SystemExit(bad + ": %s has %d lines" % (src, len(lines) - 1))
            adds.append((entry, b"\n".join(lines[:int(n)]) + b"\n", stock))
        else:
            raise SystemExit(bad)
    if pend is not None:
        raise SystemExit("%s ends on a replace with no with line" % path)
    if "init.rc" not in files:
        raise SystemExit("%s edits no init.rc" % path)
    names = [a[0] for a in adds]
    if len(set(names)) != len(names) or set(names) & set(files):
        raise SystemExit("%s adds a name twice or adds an edited file" % path)
    if "init.funeos.rc" not in names:
        raise SystemExit("%s adds no init.funeos.rc, which init.rc imports" % path)
    return {n: functools.partial(file_edit, n, m, o) for n, (m, o) in files.items()}, adds


def build(src, kern, edit, adds):
    b = parse_boot(src)
    kernel = b["kernel"]
    if kern is not None:
        k = parse_boot(kern)
        for lo, hi, what in ((12, 16, "kernel address"), (20, 24, "ramdisk address"), (32, 36, "tags address"),
                             (36, 40, "page size"), (48, 576, "name or cmdline")):
            if k["hdr"][lo:hi] != b["hdr"][lo:hi]:
                raise SystemExit("kernel image has another " + what)
        mtk_split(k["kernel"], b"KERNEL")
        kernel = k["kernel"]
    mh, gz = mtk_split(b["ramdisk"], b"ROOTFS")
    cpio = gzip.decompress(gz)
    ents, tail = cpio_parse(cpio)
    if tail.strip(b"\0"):
        raise SystemExit("data after the cpio trailer: %d bytes" % len(tail))
    if b"".join(cpio_entry(e["f"], e["name"], e["data"], e["upper"]) for e in ents) != cpio[:len(cpio) - len(tail)]:
        raise SystemExit("cpio re-encode differs from the original")
    names = [e["name"] for e in ents]
    for n, _, _ in adds:
        if n in names:
            raise SystemExit("ramdisk already has " + n)
    for n in edit:
        if n not in names:
            raise SystemExit("ramdisk has no " + n)
    rc = next(e for e in ents if e["name"] == "init.rc")
    for want in (b"\nservice adbd /sbin/adbd", b"\non property:sys.sony.bootmode=1"):
        if want not in rc["data"]:
            raise SystemExit("init.rc lacks %r" % want)
    binl = next((e for e in ents if e["name"] == "bin"), None)
    if not binl or binl["f"][1] & 0o170000 != 0o120000 or binl["data"] != b"/system/bin":
        raise SystemExit("bin is not a link to /system/bin")
    byname = {e["name"]: e for e in ents}
    ino = max(e["f"][0] for e in ents) + 1
    out = []
    for e in ents[:-1]:
        if e["name"] in edit:
            out.append(cpio_entry(e["f"], e["name"], edit[e["name"]](e["data"]), e["upper"]))
        else:
            out.append(e["raw"])
    for n, data, base_name in adds:
        base = byname.get(base_name)
        if base is None:
            raise SystemExit("ramdisk has no %s for %s's mode" % (base_name, n))
        f = list(base["f"])
        f[0] = ino
        ino += 1
        f[4] = 1
        out.append(cpio_entry(f, n, data, base["upper"]))
    out.append(ents[-1]["raw"])
    body = b"".join(out)
    total = len(body)
    if tail and len(cpio) % 512 == 0:
        total = pad(total, 512)
    body += b"\0" * (total - len(body))
    ngz = gzip.compress(body, compresslevel=9, mtime=0)
    nmh = bytearray(mh)
    struct.pack_into("<I", nmh, 4, len(ngz))
    nrd = bytes(nmh) + ngz
    ps = b["ps"]
    hdr = bytearray(b["hdr"])
    struct.pack_into("<I", hdr, 8, len(kernel))
    struct.pack_into("<I", hdr, 16, len(nrd))
    old_id = bytes(b["hdr"][576:608])
    id_policy = "kept"
    if old_id[:20] == boot_id(b["kernel"], b["ramdisk"], b["second"]):
        hdr[576:608] = boot_id(kernel, nrd, b["second"]) + b"\0" * 12
        id_policy = "recomputed"
    img = bytes(hdr)
    for part in (kernel, nrd, b["second"]):
        img += part + b"\0" * (pad(len(part), ps) - len(part))
    return img, {"src_end": b["end"], "id": id_policy, "cpio_in": len(cpio), "cpio_out": len(body)}


def release_check(nd):
    if "sbin/funeos-adb.sh" in nd:
        raise SystemExit("the release entry set holds sbin/funeos-adb.sh")
    names = ["init.rc"]
    for l in nd["init.rc"]["data"].split(b"\n"):
        w = l.split()
        if len(w) == 2 and w[0] == b"import":
            names.append(w[1].decode().lstrip("/"))
    for n in names:
        if n not in nd:
            raise SystemExit("init.rc imports %s, which the ramdisk lacks" % n)
        for l in nd[n]["data"].split(b"\n"):
            if l.strip() in RELEASE_BANNED:
                raise SystemExit("%s runs %r" % (n, l.strip().decode()))
    return names


def check(src, img, kern, edit, adds):
    a = parse_boot(src)
    b = parse_boot(img)
    want_kernel = parse_boot(kern)["kernel"] if kern is not None else a["kernel"]
    if b["kernel"] != want_kernel or a["second"] != b["second"]:
        raise SystemExit("kernel or second is not the expected one")
    if struct.unpack_from("<I", b["hdr"], 8)[0] != len(want_kernel):
        raise SystemExit("boot header kernel_size")
    if b["end"] != len(img):
        raise SystemExit("image length %d, header end %d" % (len(img), b["end"]))
    ha, hb = a["hdr"], b["hdr"]
    if ha[:8] != hb[:8] or ha[12:16] != hb[12:16] or ha[20:576] != hb[20:576] or ha[608:] != hb[608:]:
        raise SystemExit("boot header changed outside kernel_size, ramdisk_size and id")
    if struct.unpack_from("<I", hb, 16)[0] != len(b["ramdisk"]):
        raise SystemExit("boot header ramdisk_size")
    if ha[576:596] == boot_id(a["kernel"], a["ramdisk"], a["second"]):
        if hb[576:608] != boot_id(b["kernel"], b["ramdisk"], b["second"]) + b"\0" * 12:
            raise SystemExit("boot header id is not the SHA1 of the new image")
    elif ha[576:608] != hb[576:608]:
        raise SystemExit("boot header id changed")
    omh, ogz = mtk_split(a["ramdisk"], b"ROOTFS")
    nmh, ngz = mtk_split(b["ramdisk"], b"ROOTFS")
    if omh[:4] != nmh[:4] or omh[8:] != nmh[8:]:
        raise SystemExit("MTK header changed outside its size")
    oe, _ = cpio_parse(gzip.decompress(ogz))
    ne, _ = cpio_parse(gzip.decompress(ngz))
    od = {e["name"]: e for e in oe}
    nd = {e["name"]: e for e in ne}
    added = {n for n, _, _ in adds}
    if set(nd) - set(od) != added or set(od) - set(nd):
        raise SystemExit("entry set changed beyond the added files")
    for n, e in od.items():
        if n in edit:
            if nd[n]["raw"] != cpio_entry(e["f"], n, edit[n](e["data"]), e["upper"]):
                raise SystemExit(n + " change is not the listed edits")
        elif nd[n]["raw"] != e["raw"]:
            raise SystemExit("entry changed: " + n)
    for n, data, base_name in adds:
        e = nd[n]
        if e["data"] != data:
            raise SystemExit(n + " content")
        if e["f"][1:4] != od[base_name]["f"][1:4] or e["f"][2:4] != [0, 0]:
            raise SystemExit("%s mode, uid or gid is not %s's with uid and gid 0" % (n, base_name))
        if n.startswith("sbin/") and (e["f"][1] & 0o170000 != 0o100000 or e["f"][1] & 0o111 == 0):
            raise SystemExit(n + " is not an executable file")
    sd = nd.get("sbin/funeos-sonydrv.sh")
    if sd is not None and (not sd["data"].startswith(b"#!/system/bin/sh\n") or b"dacdat" in sd["data"]):
        raise SystemExit("sbin/funeos-sonydrv.sh does not start #!/system/bin/sh or names dacdat")
    for n, e in nd.items():
        for g in GUARDED:
            if g in n.encode() or g in e["data"]:
                raise SystemExit("%s names %s" % (n, g.decode()))
        if sd is not None and SONYDRV.search(e["data"]):
            raise SystemExit("%s names /system/bin/load_sony_driver" % n)
    rcs = release_check(nd)
    rows = []
    for e in ne[:-1]:
        n = e["name"]
        mark = "+" if n in added else "e" if n in edit else "="
        rows.append("%s %06o %d %d %d %s %s" % (mark, e["f"][1], e["f"][2], e["f"][3], len(e["data"]),
                                               hashlib.md5(e["data"]).hexdigest(), n))
    return rows, rcs


def main():
    usage = ("usage: mkboot.py <bootimg> <base> <out> --model a30|a50 --edits <edits.txt> --rootfs <dir>"
             " [--kernel-from <bootimg>] [--list <file>]")
    if len(sys.argv) < 4:
        raise SystemExit(usage)
    src_path, base, out = sys.argv[1:4]
    kern = None
    opt = {}
    rest = sys.argv[4:]
    while rest:
        if rest[0] not in ("--kernel-from", "--model", "--edits", "--rootfs", "--list") or len(rest) < 2:
            raise SystemExit(usage)
        if rest[0] in opt:
            raise SystemExit(rest[0] + " given twice")
        opt[rest[0]] = rest[1]
        rest = rest[2:]
    if any(k not in opt for k in ("--model", "--edits", "--rootfs")) or opt["--model"] not in MODELS:
        raise SystemExit(usage)
    if "--kernel-from" in opt:
        kraw = open(opt["--kernel-from"], "rb").read()
        kern = kraw[:parse_boot(kraw)["end"]]
    edit, adds = read_edits(opt["--edits"], base, opt["--rootfs"], opt["--model"])
    raw = open(src_path, "rb").read()
    end = parse_boot(raw)["end"]
    if len(raw) < end:
        raise SystemExit("image is %d bytes, its header needs %d" % (len(raw), end))
    src = raw[:end]
    img, info = build(src, kern, edit, adds)
    rows, rcs = check(src, img, kern, edit, adds)
    if len(img) > 16777216:
        raise SystemExit("image %d bytes is over the 16 MiB bootimg" % len(img))
    open(out, "wb").write(img)
    if "--list" in opt:
        open(opt["--list"], "w").write("\n".join(rows) + "\n")
    print("src %d md5 %s" % (len(src), hashlib.md5(src).hexdigest()))
    print("out %d md5 %s" % (len(img), hashlib.md5(img).hexdigest()))
    print("id %s, cpio %d to %d" % (info["id"], info["cpio_in"], info["cpio_out"]))
    if kern is not None:
        print("kernel from %d bytes md5 %s" % (len(parse_boot(kern)["kernel"]), hashlib.md5(parse_boot(kern)["kernel"]).hexdigest()))
    print("model %s" % opt["--model"])
    print("edited %s" % " ".join(sorted(edit)))
    print("added %s" % " ".join(n for n, _, _ in adds))
    print("release rc %s: no %s" % (" ".join(rcs), ", ".join(b.decode() for b in RELEASE_BANNED)))


if __name__ == "__main__":
    main()
