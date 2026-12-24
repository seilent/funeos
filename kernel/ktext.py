#!/usr/bin/env python3
import bisect
import struct
import sys
import zlib

PAGE = 4096
KSEG0 = 0x80000000
MAGIC = b"KTEXT1\n\0"
BOOT = ("tlbmiss_handler_setup_pgd:tlbmiss_handler_setup_pgd_end", "handle_tlbm:handle_tlbm_end", "handle_tlbs:handle_tlbs_end",
        "handle_tlbl:handle_tlbl_end", "clear_page:__clear_page_end", "copy_page:__copy_page_end")


def die(msg):
    sys.exit("ktext.py: " + msg)


class Kernel:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.b = b = f.read()
        if b[:6] != b"\x7fELF\x01\x01":
            die("%s is not a 32 bit little endian ELF" % path)
        phoff, shoff = struct.unpack_from("<II", b, 28)
        phsize, phnum, shsize, shnum, _ = struct.unpack_from("<HHHHH", b, 42)
        self.load = [struct.unpack_from("<8I", b, phoff + i * phsize) for i in range(phnum)]
        secs = [struct.unpack_from("<10I", b, shoff + i * shsize) for i in range(shnum)]
        self.sym = {}
        self.funcs = []
        for s in secs:
            if s[1] != 2:
                continue
            names = secs[s[6]][4]
            for i in range(s[5] // 16):
                name, value, _, info, _, shndx = struct.unpack_from("<IIIBBH", b, s[4] + i * 16)
                if not name:
                    continue
                at = names + name
                n = b[at:b.index(b"\0", at)].decode("ascii", "replace")
                self.sym.setdefault(n, value)
                if shndx and info & 15 == 2:
                    self.funcs.append((value, n))
        self.funcs.sort()
        self.addrs = [f[0] for f in self.funcs]
        self.text, self.etext = self.at("_text"), self.at("_etext")
        self.rodata, self.erodata = self.at("__start_rodata"), self.at("__end_rodata")
        note = [s for s in secs if s[1] == 7 and b[s[4]:s[4] + 16] == struct.pack("<III", 4, 20, 3) + b"GNU\0"]
        if len(note) != 1:
            die("%s has %d build id notes, want 1" % (path, len(note)))
        self.id = b[note[0][4] + 16:note[0][4] + 36]
        self.holes = []
        for pair in BOOT:
            a, z = (self.at(n) for n in pair.split(":"))
            if not self.text <= a < z <= self.etext:
                die("%s is outside the code" % pair)
            self.holes.append((a - self.text, z - a))

    def at(self, name):
        if name not in self.sym:
            die("no symbol %s" % name)
        return self.sym[name]

    def read(self, a, n):
        for p in self.load:
            if p[0] == 1 and p[2] <= a and a + n <= p[2] + p[4]:
                return self.b[p[1] + a - p[2]:p[1] + a - p[2] + n]
        die("no loaded segment holds %08x..%08x" % (a, a + n))

    def near(self, a):
        i = bisect.bisect_right(self.addrs, a) - 1
        return "%s+0x%x" % (self.funcs[i][1], a - self.funcs[i][0]) if i >= 0 else "?"


def make(vmlinux, out):
    k = Kernel(vmlinux)
    if (k.text | k.rodata) % PAGE:
        die("_text %08x or __start_rodata %08x is not page aligned" % (k.text, k.rodata))
    text = bytearray(k.read(k.text, k.etext - k.text))
    for at, n in k.holes:
        text[at:at + n] = bytes(n)
    sums = [zlib.crc32(bytes(text[i:i + PAGE])) for i in range(0, len(text), PAGE)]
    with open(out, "wb") as f:
        f.write(MAGIC + k.id + struct.pack("<5I", k.text - KSEG0, len(text), k.rodata - KSEG0, k.erodata - k.rodata,
                                           len(k.holes)))
        for h in k.holes:
            f.write(struct.pack("<2I", *h))
        f.write(struct.pack("<%dI" % len(sums), *sums))
    print("ktext: %d pages of code from %08x, %d boot written ranges of %d bytes left out, build id %s"
          % (len(sums), k.text, len(k.holes), sum(h[1] for h in k.holes), k.id.hex()))


def show(rec, vmlinux):
    k = Kernel(vmlinux)
    with open(rec, encoding="ascii") as f:
        lines = f.read().splitlines()
    end = next((i for i, line in enumerate(lines) if line.startswith("data ")), None)
    if end is None:
        die("%s has no data line" % rec)
    print("\n".join(lines[:end + 1]))
    if "build " + k.id.hex() not in lines[:end]:
        die("the record is of another kernel, %s has %s" % (vmlinux, k.id.hex()))
    for line in lines[end + 1:]:
        a, have = line.split()
        a, have = int(a, 16) + KSEG0, bytes.fromhex(have)
        have = have[:max(0, k.etext - a)]
        want = k.read(a, len(have))
        for o in range(0, len(have), 4):
            at = a + o - k.text
            if have[o:o + 4] != want[o:o + 4] and not any(h <= at < h + z for h, z in k.holes):
                print("%08x %-40s built %08x read %08x" % (a + o, k.near(a + o), struct.unpack("<I", want[o:o + 4])[0],
                                                          struct.unpack("<I", have[o:o + 4])[0]))


if len(sys.argv) == 4 and sys.argv[1] == "make":
    make(sys.argv[2], sys.argv[3])
elif len(sys.argv) == 3 and sys.argv[1] == "id":
    print(Kernel(sys.argv[2]).id.hex())
elif len(sys.argv) == 4 and sys.argv[1] == "show":
    show(sys.argv[2], sys.argv[3])
else:
    die("usage: ktext.py make VMLINUX SUMS | ktext.py show RECORD VMLINUX | ktext.py id VMLINUX")
