import argparse
import bisect
import os
import re
import struct
import sys

SHN_UNDEF = 0
STT_FUNC = 2
STT_SECTION = 3
STB_WEAK = 2
SHT_SYMTAB = 2
SHT_REL = 9
GATED = re.compile(r"^\.(text|data)(\..*)?$|^\.rodata$")
INFO = (".init.text", ".exit.text", ".init.data")
FIELDS = {0: 0, 1: 0x00FFFFFF, 2: 0xFFFFFFFF, 3: 0xFFFFFFFF, 28: 0x00FFFFFF, 29: 0x00FFFFFF, 40: 0, 42: 0x7FFFFFFF,
          43: 0x000F0FFF, 44: 0x000F0FFF, 45: 0x000F0FFF, 46: 0x000F0FFF}
SHF_ALLOC = 0x2
SHF_STR = 0x30
SRCTREE = re.compile(r"^(\.\./)+kernel/(?=.*\.[ch]$)")


class Ko:
    def __init__(self, path):
        self.path = path
        self.name = os.path.basename(path)
        d = self.data = open(path, "rb").read()
        if d[:6] != b"\x7fELF\x01\x01" or struct.unpack_from("<H", d, 18)[0] != 40:
            sys.exit(f"modcheck: {path} is not a little endian ARM ELF32")
        shoff, = struct.unpack_from("<I", d, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
        raw = [struct.unpack_from("<10I", d, shoff + i * shentsize) for i in range(shnum)]
        strs = raw[shstrndx][4]
        self.secs = []
        self.flags = []
        for name, typ, flags, _, off, size, link, info, _, _ in raw:
            self.secs.append((self.cstr(strs + name), typ, off, size, link, info))
            self.flags.append(flags)
        self.index = {s[0]: i for i, s in enumerate(self.secs)}
        sym = next(i for i, s in enumerate(self.secs) if s[1] == SHT_SYMTAB)
        _, _, off, size, link, _ = self.secs[sym]
        stroff = self.secs[link][2]
        self.syms = []
        self.sizes = []
        for i in range(0, size, 16):
            n, value, ssize, info, _, shndx = struct.unpack_from("<IIIBBH", d, off + i)
            self.syms.append((self.cstr(stroff + n), value, info, shndx))
            self.sizes.append(ssize)
        self.modinfo = {}
        if ".modinfo" in self.index:
            for f in self.section(".modinfo").decode(errors="replace").split("\0"):
                if "=" in f:
                    k, v = f.split("=", 1)
                    self.modinfo.setdefault(k, v)

    def cstr(self, off):
        return self.data[off:self.data.index(b"\0", off)].decode()

    def section(self, name):
        _, _, off, size, _, _ = self.secs[self.index[name]]
        return self.data[off:off + size]

    def merged(self, i):
        return self.flags[i] & SHF_STR == SHF_STR and self.flags[i] & SHF_ALLOC

    def text_at(self, i, at):
        _, _, off, size, _, _ = self.secs[i]
        end = self.data.index(b"\0", off + at) if at < size else off + at
        return SRCTREE.sub("", self.data[off + at:end].decode(errors="replace"))

    def strings(self, name):
        return [SRCTREE.sub("", t) for t in self.section(name).decode(errors="replace").split("\0") if t]

    def relocs(self, name):
        target = self.index[name]
        body = self.section(name)
        out = []
        for _, typ, off, size, _, info in self.secs:
            if typ != SHT_REL or info != target:
                continue
            for i in range(0, size, 8):
                r_off, r_info = struct.unpack_from("<II", self.data, off + i)
                sname, _, sinfo, shndx = self.syms[r_info >> 8]
                typ = r_info & 0xFF
                field = FIELDS.get(typ)
                word, = struct.unpack_from("<I", body, r_off) if r_off + 4 <= len(body) else (0,)
                addend = None if field is None else word & field
                if sinfo & 0xF == STT_SECTION:
                    if self.merged(shndx):
                        addend = self.text_at(shndx, word) if typ == 2 else None
                    sname = self.secs[shndx][0]
                out.append((r_off, typ, re.sub(r"\.\d+$", "", sname), addend))
        return sorted(out)

    def gated(self):
        return sorted(s[0] for i, s in enumerate(self.secs) if (GATED.match(s[0]) or self.merged(i)) and s[3] > 0)

    def exports(self):
        out = set()
        for name in self.index:
            if name.startswith("__ksymtab") and name != "__ksymtab_strings":
                out |= {r[2] for r in self.relocs(name) if r[0] % 8 == 0}
        return out

    def undefined(self):
        return [(s[0], s[2] >> 4 == STB_WEAK) for s in self.syms[1:] if s[3] == SHN_UNDEF and s[0]]

    def this_module(self):
        name = ".gnu.linkonce.this_module"
        if name not in self.index:
            return None, {}
        return self.secs[self.index[name]][3], {r[2]: r[0] for r in self.relocs(name)}


def compare(a, b, name):
    if name not in a.index or name not in b.index:
        return f"absent in {'ours' if name not in a.index else 'stock'}"
    if a.merged(a.index[name]):
        sa, sb = a.strings(name), b.strings(name)
        if sa == sb:
            return None
        bad = next(i for i in range(min(len(sa), len(sb)) + 1) if i >= len(sa) or i >= len(sb) or sa[i] != sb[i])
        return f"strings differ beyond the source tree prefix, first {sa[bad:bad + 1]} against {sb[bad:bad + 1]}"
    x, y = bytearray(a.section(name)), bytearray(b.section(name))
    if len(x) != len(y):
        return f"size {len(x)} against {len(y)}"
    ra, rb = a.relocs(name), b.relocs(name)
    odd = sorted({r[1] for r in ra + rb if r[3] is None})
    if odd:
        return f"relocation types {odd} not handled here (or against a string section)"
    for r in ra + rb:
        if r[0] + 4 > len(x):
            return f"relocation at {r[0]:#x} past the section end"
        keep = ~FIELDS[r[1]] & 0xFFFFFFFF
        for z in (x, y):
            w, = struct.unpack_from("<I", z, r[0])
            struct.pack_into("<I", z, r[0], w & keep)
    diff = [i for i in range(len(x)) if x[i] != y[i]]
    if diff:
        return f"{len(diff)} bytes differ outside the relocated fields, first at {diff[0]:#x}"
    if ra != rb:
        bad = next(i for i in range(min(len(ra), len(rb)) + 1) if i >= len(ra) or i >= len(rb) or ra[i] != rb[i])
        return (f"relocations or their addends differ ({len(ra)} against {len(rb)}), first {ra[bad:bad + 1]} against "
                f"{rb[bad:bad + 1]}")
    return None


def kallsyms(path):
    out = set()
    for line in open(path):
        f = line.split()
        if len(f) == 3 and f[2].startswith("__ksymtab_"):
            out.add(f[2][len("__ksymtab_"):])
    return out


def function(o, name, raw, base, addr, starts):
    at = [i for i, s in enumerate(o.syms) if s[0] == name and s[2] & 0xF == STT_FUNC and s[3] != SHN_UNDEF]
    if len(at) != 1:
        return f"{len(at)} functions named {name} in {o.name}"
    if len(addr.get(name, [])) != 1:
        return f"{len(addr.get(name, []))} symbols named {name} in the Image"
    _, value, _, shndx = o.syms[at[0]]
    size = o.sizes[at[0]]
    sec, _, off, _, _, _ = o.secs[shndx]
    if o.index[sec] != shndx:
        return f"{o.name} holds more than one {sec}"
    start = addr[name][0]
    i = bisect.bisect_right(starts, start)
    gap = starts[i] - start if i < len(starts) else None
    if gap != size:
        return f"the Image's next symbol is {gap} bytes on, {o.name} has {size} bytes"
    x = bytearray(o.data[off + value:off + value + size])
    y = bytearray(raw[start - base:start - base + size])
    if len(y) != size:
        return "the Image ends inside it"
    rel = [r for r in o.relocs(sec) if value <= r[0] and r[0] + 4 <= value + size]
    odd = sorted({r[1] for r in rel if r[1] not in FIELDS})
    if odd:
        return f"relocation types {odd} not handled here"
    for r in rel:
        keep = ~FIELDS[r[1]] & 0xFFFFFFFF
        for z in (x, y):
            w, = struct.unpack_from("<I", z, r[0] - value)
            struct.pack_into("<I", z, r[0] - value, w & keep)
    diff = [j for j in range(size) if x[j] != y[j]]
    if diff:
        return f"{len(diff)} bytes differ outside the relocated fields, first at +{diff[0]:#x}"
    print(f"layout: {o.name} {name} {size} bytes at {start:08x} equal, {len(rel)} relocated fields masked")
    return None


def layout(image, symbols, specs, bad):
    raw = open(image, "rb").read()
    addr = {}
    for line in open(symbols):
        f = line.split()
        if len(f) == 3:
            addr.setdefault(f[2], []).append(int(f[0], 16))
    starts = sorted({v for vs in addr.values() for v in vs})
    base, banner = addr.get("_text", []), addr.get("linux_banner", [])
    if len(base) != 1 or len(banner) != 1:
        sys.exit(f"modcheck: {symbols} holds {len(base)} _text and {len(banner)} linux_banner symbols")
    base, banner = base[0], banner[0]
    lands = raw[banner - base:banner - base + 14] == b"Linux version "
    print(f"layout: linux_banner at {banner:08x}, Image offset {banner - base:#x}, "
          + ("reads 'Linux version '" if lands else "does not read 'Linux version '"))
    if not lands:
        bad.append("layout: linux_banner's address does not land on the banner bytes of the Image")
    names = []
    for spec in specs:
        path, funcs = spec.split(":", 1)
        o = Ko(path)
        for name in funcs.split(","):
            e = function(o, name, raw, base, addr, starts)
            if e:
                bad.append(f"layout {o.name} {name}: {e}")
            names.append(name)
    return names


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--stock", required=True)
    p.add_argument("--rebuilt", required=True)
    p.add_argument("--want", required=True)
    p.add_argument("--free", default="")
    p.add_argument("--load", default="")
    p.add_argument("--exports", action="append", required=True)
    p.add_argument("--order")
    p.add_argument("--uses")
    p.add_argument("--image")
    p.add_argument("--symbols")
    p.add_argument("--layout", action="append", default=[])
    p.add_argument("ours", nargs="+")
    a = p.parse_args()
    if a.layout and not (a.image and a.symbols):
        p.error("--layout needs --image and --symbols")
    bad = []
    stock = {n: Ko(os.path.join(a.stock, n)) for n in sorted(os.listdir(a.stock)) if n.endswith(".ko")}
    ours = [Ko(f) for f in a.ours]

    magics = {k.modinfo.get("vermagic") for k in stock.values()}
    if len(magics) != 1 or None in magics:
        sys.exit(f"modcheck: the stock modules carry {len(magics)} vermagic strings")
    magic = magics.pop()
    for k in ours:
        if k.modinfo.get("vermagic") != magic:
            bad.append(f"{k.name} vermagic '{k.modinfo.get('vermagic')}', the stock modules '{magic}'")
    print(f"vermagic: '{magic}' on {len(stock)} stock modules, ours {'equal' if not bad else 'differ'}")

    sizes = {}
    offs = {}
    for k in stock.values():
        size, rel = k.this_module()
        sizes.setdefault(size, []).append(k.name)
        for sym, off in rel.items():
            offs.setdefault(sym, set()).add(off)
    if len(sizes) != 1 or any(len(v) != 1 for v in offs.values()):
        sys.exit(f"modcheck: the stock modules disagree on struct module: sizes {sorted(sizes)}, offsets {offs}")
    size = next(iter(sizes))
    for k in ours:
        s, rel = k.this_module()
        if s != size:
            bad.append(f"{k.name} struct module {s} bytes, the stock modules {size}")
        for sym, off in rel.items():
            if sym in offs and off not in offs[sym]:
                bad.append(f"{k.name} {sym} at struct module {off:#x}, the stock modules {min(offs[sym]):#x}")
    print(f"struct module: {size} bytes, " + ", ".join(f"{s} at {min(o):#x}" for s, o in sorted(offs.items())))

    rebuilt = [Ko(os.path.join(a.rebuilt, n)) for n in sorted(os.listdir(a.rebuilt)) if n.endswith(".ko")]
    want = sorted(n for n in a.want.split(",") if n)
    got = sorted(r.name for r in rebuilt)
    if got != want:
        bad.append(f"rebuilt {' '.join(got) or 'none'}, stock.txt names {' '.join(want) or 'none'}")
    free = {n for n in a.free.split(",") if n}
    equal = []
    for r in rebuilt:
        s = stock[r.name]
        names = sorted(set(r.gated()) | set(s.gated()))
        fails = [(n, compare(r, s, n)) for n in names]
        fails = [(n, e) for n, e in fails if e]
        info = []
        for n in INFO:
            if n in r.index or n in s.index:
                e = compare(r, s, n)
                info.append(f"{n} {'equal' if not e else e}")
        src = (r.modinfo.get("srcversion"), s.modinfo.get("srcversion"))
        if src != (None, None):
            info.append(f"srcversion {'equal' if src[0] == src[1] else f'{src[0]} against {src[1]}'}")
        if not fails:
            equal.append(r.name)
        elif r.name not in free:
            for n, e in fails:
                bad.append(f"rebuilt {r.name} {n}: {e}")
        else:
            info += [f"{n} {e}" for n, e in fails]
        same = r.data == s.data
        info.append(f"bytes {'equal' if same else 'differ'}" + ("" if r.name not in free else
                    f", {'Sony' if same else 'ours'} ships"))
        print(f"rebuilt {r.name}: {', '.join(names)} {'equal' if not fails else 'DIFFER'}; " + "; ".join(info))

    sets = []
    for f in a.exports:
        e = kallsyms(f)
        sets.append(e)
        print(f"exports: {len(e)} in {f}")
    kernel = set.intersection(*sets)
    for f, e in zip(a.exports, sets):
        if e != kernel:
            print(f"exports: {f} holds {len(e - kernel)} the others lack")
    known = kernel.copy()
    for k in stock.values():
        known |= k.exports()
    for k in stock.values():
        miss = sorted(n for n, weak in k.undefined() if not weak and n not in known)
        if miss:
            bad.append(f"stock {k.name} imports {len(miss)} names outside the exports: {' '.join(miss[:10])}")
        left = f"{len(miss)} unresolved" if miss else "all resolved"
        print(f"stock imports: {k.name} {len(k.undefined())} names, {left}")
    order = [n for n in (a.order or "").split(",") if n]
    avail = kernel.copy()
    for n in filter(None, (a.uses or "").split(",")):
        if n not in stock:
            sys.exit(f"modcheck: --uses names {n}, no stock module")
        avail |= stock[n].exports()
    seq = ours
    if order:
        got = sorted(k.name for k in ours)
        if got != sorted(order):
            bad.append(f"set {' '.join(got)}, the order names {' '.join(order)}")
        seq = [k for n in order for k in ours if k.name == n]
    else:
        for k in ours:
            avail |= k.exports()
    for k in seq:
        und = k.undefined()
        miss = sorted(n for n, weak in und if not weak and n not in avail)
        weak = sorted(n for n, w in und if w and n not in avail)
        if miss:
            src = f"the kernel, {a.uses} and the modules before it do" if order else "the kernel does"
            bad.append(f"{k.name} imports {len(miss)} names {src} not export: {' '.join(miss)}")
        print(f"imports: {k.name} {len(und)} names, {len(und) - len(miss) - len(weak)} resolved"
              + (f", weak unresolved {' '.join(weak)}" if weak else ""))
        if order:
            avail |= k.exports()

    laid = layout(a.image, a.symbols, a.layout, bad) if a.layout else []

    load = [n for n in a.load.split(",") if n]
    shipped = {k.name: k for k in ours}
    have = set(kernel)
    for n in load:
        k = shipped.get(n) or stock.get(n)
        if k is None:
            bad.append(f"load {n}: in no module set")
            continue
        und = sorted({s for s, weak in k.undefined() if not weak})
        miss = [s for s in und if s not in have]
        weak = sorted({s for s, w in k.undefined() if w and s not in have})
        if miss:
            bad.append(f"load {n} needs {len(miss)} names no export before it gives: {' '.join(miss)}")
        print(f"load: {n} {len(und)} undefined, {'all resolved' if not miss else 'unresolved ' + ' '.join(miss)}"
              + (f", weak unresolved {' '.join(weak)}" if weak else ""))
        if "__ksymtab_strings" in k.index:
            have |= set(k.strings("__ksymtab_strings"))

    for b in bad:
        print(f"FAIL: {b}")
    print(f"check: vermagic {'ok' if not any('vermagic' in b for b in bad) else 'FAIL'}")
    print(f"check: struct module {size} {'ok' if not any('struct module' in b for b in bad) else 'FAIL'}")
    print(f"check: rebuilt equal {len(equal)} of {len(rebuilt)}: {' '.join(equal) or 'none'}")
    print(f"check: imports {'ok' if not any('imports' in b for b in bad) else 'FAIL'} against {' '.join(a.exports)}"
          + (f" with {a.uses}" if a.uses else ""))
    if load:
        lo = "ok" if not any(b.startswith("load ") for b in bad) else "FAIL"
        print(f"check: load order {lo} over {len(load)} modules")
    if order:
        print(f"check: set {'ok' if not any(b.startswith('set ') for b in bad) else 'FAIL'}: {' '.join(order)}")
    if a.layout:
        print(f"check: layout {'ok' if not any(b.startswith('layout') for b in bad) else 'FAIL'}: {' '.join(laid)}")
    sys.exit(1 if bad else 0)


main()
