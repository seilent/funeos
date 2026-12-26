import os
import re
import struct
import sys

PRE = re.compile(r"#define PART_PRELOADER .*?(?=/\*preloader re-name)", re.S)
SIZES = re.compile(r"#define PART_SIZE_PRELOADER.*?(?=\n\n)", re.S)
REGION = {1: "EMMC_PART_BOOT1", 8: "EMMC_PART_USER"}


def once(pat, new, text):
    text, n = re.subn(pat, lambda m: new, text)
    if n != 1:
        raise SystemExit("part.py: %d places for %r, want 1" % (n, getattr(pat, "pattern", pat)))
    return text


def main():
    stock, src, out = sys.argv[1:4]
    img = open(stock + "/Image", "rb").read()
    rows = [line.split() for line in open(stock + "/kallsyms")]
    addrs = sorted({int(r[0], 16) for r in rows})
    sym = {r[2]: int(r[0], 16) for r in rows if r[2] in ("_text", "PartInfo_Private", "MBR_EBR_px")}
    base = sym["_text"]

    def size(a):
        return next(x for x in addrs if x > a) - a

    def text(a):
        o = a - base
        return img[o:img.index(b"\0", o)].decode("ascii")

    at = sym["PartInfo_Private"]
    parts = []
    for o in range(at - base, at - base + size(at), 40):
        name, _, bytes_, start, kind, index, region, _ = struct.unpack_from("<IIQQIIII", img, o)
        if kind != 1 or region not in REGION:
            raise SystemExit("part.py: part %s has type %d, region %d" % (text(name), kind, region))
        parts.append((text(name), bytes_, start, index, REGION[region]))
    at = sym["MBR_EBR_px"]
    chain = []
    for o in range(at - base, at - base + size(at), 24):
        chain.append((img[o:o + 8].rstrip(b"\0").decode("ascii"), struct.unpack_from("<4i", img, o + 8)))

    h = open(src + "/bx8590p4_em5linux/common/partition_define.h").read()
    h = once(PRE, "".join('#define PART_%s "%s"\n' % (p[0].upper(), p[0].upper()) for p in parts), h)
    h = once(SIZES, "\n".join("#define PART_SIZE_%s (%dULL)" % (p[0].upper(), p[1]) for p in parts), h)
    for name, val in (("PART_NUM", len(parts)), ("MBR_COUNT", len(chain)), ("PART_MAX_COUNT", 50)):
        h = once(r"#define %s\s+\d+" % name, "#define %s %d" % (name, val), h)
    v = open(src + "/bx8590p4_em5linux/common/partition_define_private.h").read()
    v = v[:v.index("static const struct excel_info")]
    v += "static const struct excel_info PartInfo_Private[PART_NUM]={\n"
    v += "".join('\t{"%s",%dULL,0x%xULL, EMMC, %d,%s},\n' % p for p in parts) + "};\n\n"
    v += "#ifdef CONFIG_MTK_EMMC_SUPPORT\nstruct MBR_EBR_struct MBR_EBR_px[MBR_COUNT]={\n"
    v += "".join('\t{"%s", {%s}},\n' % (n, ", ".join(map(str, r))) for n, r in chain if n) + "};\n\n"
    v += "EXPORT_SYMBOL(MBR_EBR_px);\n#endif\n"
    os.makedirs(out)
    open(out + "/partition_define.h", "w").write(h)
    open(out + "/partition_define_private.h", "w").write(v)
    open(out + "/pmt.h", "w").write(open(src + "/bx8590m2_linux/common/pmt.h").read())
    print("kernel: %d parts and %d chain rows from the shipped kernel's own table" % (len(parts), len(chain)))


if __name__ == "__main__":
    main()
