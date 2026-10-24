import struct
import sys

ko, symvers, release = sys.argv[1:4]
data = open(ko, "rb").read()
if data[:6] != b"\x7fELF\x02\x01":
    sys.exit(f"modcheck: {ko} is not a little endian ELF64")
shoff, = struct.unpack_from("<Q", data, 0x28)
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)


def section(i):
    name, typ, flags, addr, off, size = struct.unpack_from("<IIQQQQ", data, shoff + i * shentsize)
    return name, off, size


_, stroff, _ = section(shstrndx)
sections = {}
for i in range(shnum):
    name, off, size = section(i)
    end = data.index(b"\0", stroff + name)
    sections[data[stroff + name:end].decode()] = data[off:off + size]
for need in (".modinfo", "__versions"):
    if need not in sections:
        sys.exit(f"modcheck: {ko} has no {need} section")
info = dict(f.split("=", 1) for f in sections[".modinfo"].decode(errors="replace").split("\0") if "=" in f)
magic = info.get("vermagic", "")
if magic.split(" ")[0] != release:
    sys.exit(f"modcheck: {ko} vermagic '{magic}', the kernel release is {release}")
crcs = {}
for line in open(symvers):
    c = line.rstrip("\n").split("\t")
    crcs[c[1]] = int(c[0], 16)
vers = sections["__versions"]
bad = []
n = 0
for i in range(0, len(vers), 64):
    crc, = struct.unpack_from("<Q", vers, i)
    name = vers[i + 8:i + 64].split(b"\0")[0].decode()
    n += 1
    if crcs.get(name) != crc:
        bad.append(f"{name} {crc:#010x} against {crcs.get(name, 'none')}")
if bad:
    print(f"modcheck: {ko}: {len(bad)} of {n} imports differ from {symvers}:")
    for b in bad[:20]:
        print(f"  {b}")
    sys.exit(1)
print(f"modcheck: {ko.rsplit('/', 1)[-1]} vermagic {release}, {n} imports match Module.symvers")
