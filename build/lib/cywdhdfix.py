import hashlib
import struct
import sys

SHA_IN = "ac04a3d646792713e5f8a23605c795f2721e9f5d9a4efe9a55c313782e01f220"
SHA_OUT = "cc7b9bf2bc7b668f53f457731156c72450bb9599d4ffa3dd933c51e1e84f7184"
AT = 0x220
OLD = (0x8e220000, 0x30420001, 0x10400009, 0x8e220000, 0x3c050000, 0x3c040000, 0x3c020000, 0x24a51150, 0x24420000,
       0x0040f809, 0x24840000)
NEW = (0x3c020000, 0x24420000, 0x0040f809, 0x00000000, 0x3c020000, 0x24420000, 0x0040f809, 0x00000000, 0x00000000,
       0x00000000, 0x00000000)
OLD_REL = ((0x220, 6, "dhd_msg_level"), (0x22c, 6, "dhd_msg_level"), (0x230, 5, ".rodata"), (0x23c, 6, ".rodata"),
           (0x238, 5, "printk"), (0x240, 6, "printk"), (0x234, 5, "$LC126"), (0x248, 6, "$LC126"))
NEW_REL = ((0x220, 5, "bt_power_dev_exit"), (0x224, 6, "bt_power_dev_exit"), (0x230, 5, "bt_power_exit"),
           (0x234, 6, "bt_power_exit"), (None, 0, None), (None, 0, None), (None, 0, None), (None, 0, None))
GLOBAL_FUNC = 0x12

ko, dst = sys.argv[1:3]
elf = bytearray(open(ko, "rb").read())
have = hashlib.sha256(elf).hexdigest()
if have != SHA_IN:
    sys.exit(f"cywdhdfix: {ko} sha256 {have}, want the stock cywdhd.ko {SHA_IN}")
if elf[:6] != b"\x7fELF\x01\x01" or struct.unpack_from("<H", elf, 0x12)[0] != 8:
    sys.exit(f"cywdhdfix: {ko} is not a 32 bit little endian MIPS ELF")
shoff, = struct.unpack_from("<I", elf, 0x20)
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", elf, 0x2e)
sh = [struct.unpack_from("<10I", elf, shoff + i * shentsize) for i in range(shnum)]


def cstr(at):
    return elf[at:elf.index(b"\0", at)].decode()


secs = {}
for i, s in enumerate(sh):
    secs.setdefault(cstr(sh[shstrndx][4] + s[0]), []).append(i)
for n in (".text", ".init.text", ".rel.init.text", ".symtab"):
    if len(secs.get(n, ())) != 1:
        sys.exit(f"cywdhdfix: {len(secs.get(n, ()))} {n} sections in {ko}, want one")
text, init, rel, symtab = (secs[n][0] for n in (".text", ".init.text", ".rel.init.text", ".symtab"))
if sh[rel][1] != 9 or sh[rel][9] != 8 or sh[rel][6] != symtab or sh[rel][7] != init or sh[symtab][1] != 2:
    sys.exit(f"cywdhdfix: {ko} .rel.init.text is not the REL table of .init.text against .symtab")
strtab = sh[sh[symtab][6]][4]
syms = []
for o in range(0, sh[symtab][5], 16):
    name, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", elf, sh[symtab][4] + o)
    label = cstr(sh[shstrndx][4] + sh[shndx][0]) if info & 15 == 3 and shndx < shnum else cstr(strtab + name)
    syms.append((label, value, size, info, shndx))


def one(label, shndx):
    hits = [i for i, s in enumerate(syms) if s[0] == label and s[3] == GLOBAL_FUNC and s[4] == shndx]
    if len(hits) != 1:
        sys.exit(f"cywdhdfix: {len(hits)} global functions {label} in {ko}, want one")
    return hits[0]


start, size = syms[one("init_module", init)][1:3]
calls = {n: one(n, text) for n in ("bt_power_dev_exit", "bt_power_exit")}
if AT + 4 * len(OLD) > size:
    sys.exit(f"cywdhdfix: init_module in {ko} is {size} bytes, the failure exit ends at {AT + 4 * len(OLD):#x}")
at = sh[init][4] + start + AT
words = struct.unpack_from(f"<{len(OLD)}I", elf, at)
if words != OLD:
    sys.exit(f"cywdhdfix: init_module+{AT:#x} in {ko} holds {' '.join(f'{w:08x}' for w in words)},"
             f" not the stock failure exit")
rels = [struct.unpack_from("<II", elf, sh[rel][4] + o) for o in range(0, sh[rel][5], 8)]
want = [(start + off, t, label) for off, t, label in OLD_REL]
runs = [k for k in range(len(rels) - len(want) + 1)
        if [(r, i & 255, syms[i >> 8][0]) for r, i in rels[k:k + len(want)]] == want]
if len(runs) != 1:
    sys.exit(f"cywdhdfix: {len(runs)} runs of the stock failure exit relocations in {ko}, want one")
stray = [r for k, (r, i) in enumerate(rels)
         if not runs[0] <= k < runs[0] + len(want) and start + AT <= r < start + AT + 4 * len(OLD)]
if stray:
    sys.exit(f"cywdhdfix: {ko} relocates init_module at {' '.join(f'{r:#x}' for r in stray)}"
             f" outside the failure exit run")
struct.pack_into(f"<{len(NEW)}I", elf, at, *NEW)
for n, (off, t, label) in enumerate(NEW_REL):
    struct.pack_into("<II", elf, sh[rel][4] + (runs[0] + n) * 8, 0 if off is None else start + off,
                     (calls[label] << 8 | t) if label else 0)
out = hashlib.sha256(elf).hexdigest()
if out != SHA_OUT:
    sys.exit(f"cywdhdfix: patched {ko} sha256 {out}, want {SHA_OUT}")
open(dst, "wb").write(elf)
print(f"cywdhdfix: {dst} sha256 {out}, the stock {ko} whose init_module failure exit unregisters its bt power device"
      f" and driver")
