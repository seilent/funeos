import hashlib
import struct
import sys

module, out = sys.argv[1:3]
SYMBOL = b"FS_data\0"
SIZE = 44032
MD5 = "39b2664980a1cf0459ed3cce8c825db7"
EM_MIPS = 8
ET_REL = 1
SHT_PROGBITS = 1
SHT_SYMTAB = 2


def fail(why):
    sys.exit(f"hbc3000fw: {module}: {why}")


def bitstream(elf):
    shoff = struct.unpack_from("<I", elf, 32)[0]
    shnum = struct.unpack_from("<H", elf, 48)[0]
    sections = [struct.unpack_from("<10I", elf, shoff + 40 * i) for i in range(shnum)]
    for _, kind, _, _, offset, size, link, *_ in sections:
        if kind != SHT_SYMTAB:
            continue
        names = sections[link][4]
        for at in range(offset, offset + size, 16):
            name, value, length, _, _, index = struct.unpack_from("<IIIBBH", elf, at)
            if elf[names + name:names + name + len(SYMBOL)] != SYMBOL:
                continue
            if sections[index][1] != SHT_PROGBITS:
                fail("FS_data is not in a data section")
            start = sections[index][4] + value
            return elf[start:start + length]
    fail("no FS_data symbol")


data = open(module, "rb").read()
if data[:6] != b"\x7fELF\x01\x01" or data[16:20] != struct.pack("<HH", ET_REL, EM_MIPS):
    fail("not a 32 bit little endian MIPS relocatable ELF")
try:
    block = bitstream(data)
except (struct.error, IndexError):
    fail("damaged ELF, its tables do not fit the file")
if len(block) != SIZE:
    fail(f"FS_data is {len(block)} bytes, want {SIZE}")
md5 = hashlib.md5(block).hexdigest()
if md5 != MD5:
    fail(f"FS_data has md5 {md5}, want {MD5}")
with open(out, "wb") as f:
    f.write(block)
