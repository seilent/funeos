import hashlib
import struct
import sys

SIZE = 44032
MD5 = "39b2664980a1cf0459ed3cce8c825db7"

ko, dst = sys.argv[1:3]
elf = open(ko, "rb").read()
if elf[:6] != b"\x7fELF\x01\x01":
    sys.exit(f"hbc3000fw: {ko} is not a 32 bit little endian ELF")
shoff, = struct.unpack_from("<I", elf, 0x20)
shentsize, shnum = struct.unpack_from("<HH", elf, 0x2e)
sh = [struct.unpack_from("<10I", elf, shoff + i * shentsize) for i in range(shnum)]
data = None
for s in sh:
    if s[1] != 2:
        continue
    strtab = sh[s[6]][4]
    for o in range(0, s[5], 16):
        name, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", elf, s[4] + o)
        if elf[strtab + name:elf.index(b"\0", strtab + name)] == b"FS_data":
            start = sh[shndx][4] + value
            data = elf[start:start + size]
if data is None:
    sys.exit(f"hbc3000fw: no FS_data in {ko}")
md5 = hashlib.md5(data).hexdigest()
if len(data) != SIZE or md5 != MD5:
    sys.exit(f"hbc3000fw: FS_data {len(data)} bytes md5 {md5}, want {SIZE} bytes md5 {MD5}")
open(dst, "wb").write(data)
print(f"kernel: {dst} {len(data)} bytes md5 {md5}, the stock FS_data of {ko}")
