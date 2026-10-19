import struct
import sys


def sections(elf):
    if elf[:6] != b"\x7fELF\x01\x01":
        sys.exit("not a 32 bit little endian ELF")
    shoff, = struct.unpack_from("<I", elf, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", elf, 0x2e)
    sh = [struct.unpack_from("<10I", elf, shoff + i * shentsize) for i in range(shnum)]
    names = sh[shstrndx][4]
    out = []
    for s in sh:
        end = elf.index(b"\0", names + s[0])
        out.append((elf[names + s[0]:end].decode(), s))
    return out


def controls(path):
    elf = open(path, "rb").read()
    sh = sections(elf)
    symtab = next(s for n, s in sh if s[1] == 2)
    strtab = sh[symtab[6]][1][4]
    syms = []
    for o in range(0, symtab[5], 16):
        name, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", elf, symtab[4] + o)
        end = elf.index(b"\0", strtab + name)
        syms.append((elf[strtab + name:end].decode(), value, shndx))
    relocs = {}
    for n, s in sh:
        if s[1] != 9:
            continue
        target = s[7]
        for o in range(0, s[5], 8):
            off, info = struct.unpack_from("<II", elf, s[4] + o)
            relocs[(target, off)] = info >> 8

    def word(sec, off):
        return struct.unpack_from("<I", elf, sh[sec][1][4] + off)[0]

    def target(sec, off):
        sym = relocs.get((sec, off))
        if sym is None:
            return None
        name, value, shndx = syms[sym]
        return name, shndx, value + word(sec, off)

    found = []
    for (sec, off), sym in sorted(relocs.items()):
        if syms[sym][0] != "snd_soc_info_volsw":
            continue
        base = off - 28
        _, nsec, noff = target(sec, base + 12)
        strs = sh[nsec][1][4]
        name = elf[strs + noff:elf.index(b"\0", strs + noff)].decode()
        _, psec, poff = target(sec, base + 44)
        mn, mx, pmax, reg, rreg, shift, rshift = struct.unpack_from("<7i", elf, sh[psec][1][4] + poff)
        iface, access, count = word(sec, base), word(sec, base + 20), word(sec, base + 24)
        has = "".join(c if target(sec, base + o) else "-" for c, o in (("g", 32), ("p", 36)))
        found.append((name, iface, access, count, mn, mx, pmax, reg, rreg, shift, rshift, has))
    return found


def table(paths):
    rows = []
    for p in paths:
        rows += controls(p)
    return sorted(rows)


def show(rows):
    for r in rows:
        print("%-24s iface %d access %#x count %d min %d max %d platform_max %d reg %d rreg %d shift %d rshift %d %s" % r)


args = sys.argv[1:]
extra = []
while "--extra" in args:
    i = args.index("--extra")
    extra.append(args[i + 1])
    del args[i:i + 2]
if "--" in args:
    i = args.index("--")
    a, b = table(args[:i]), table(args[i + 1:])
    names = {r[0] for r in a}
    only = [r for r in b if r[0] in extra and r[0] not in names]
    b = [r for r in b if r not in only]
    if a != b:
        print("vendor:")
        show(a)
        print("open:")
        show(b)
        sys.exit("check: FAIL mixer controls differ from the vendor modules")
    missing = sorted(set(extra) - names - {r[0] for r in only})
    if missing:
        sys.exit("check: FAIL open only controls missing: %s" % ", ".join(missing))
    line = "check: %d mixer controls equal the vendor modules" % len(a)
    if only:
        line += ", %d open only (%s)" % (len(only), ", ".join(r[0] for r in only))
    print(line)
elif args:
    show(table(args))
else:
    sys.exit("usage: kctl.py [--extra NAME]... KO... [-- KO...]")
