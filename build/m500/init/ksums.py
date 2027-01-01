import re
import struct
import sys

PAGE = 4096


def die(why):
    sys.exit("ksums.py: " + why)


boot, symvers, out = sys.argv[1:]
image = open(boot, "rb").read()
if image[:8] != b"ANDROID!" or len(image) < PAGE or struct.unpack_from("<I", image, 40)[0] != 4:
    die(boot + " is no boot image of header version 4")
kernel = image[PAGE:PAGE + struct.unpack_from("<I", image, 8)[0]]

kinds = {"EXPORT_SYMBOL": {}, "EXPORT_SYMBOL_GPL": {}}
for n, line in enumerate(open(symvers), 1):
    row = line.rstrip("\n").split("\t")
    if len(row) < 4 or not re.fullmatch("0x[0-9a-f]{8}", row[0]) or row[2] != "vmlinux" or row[3] not in kinds:
        die("%s:%d is no row of a symbol of the kernel itself" % (symvers, n))
    name = row[1].encode()
    if not re.fullmatch(rb"[A-Za-z0-9_.$]+", name) or any(name in k for k in kinds.values()):
        die("%s:%d has a bad or a second name" % (symvers, n))
    kinds[row[3]][name] = int(row[0], 16)

for kind, rows in kinds.items():
    run = b"".join(struct.pack("<I", rows[name]) for name in sorted(rows))
    if not run or kernel.count(run) != 1:
        die("the %d sums of %s in %s are not in %s, they are not from one kernel build" %
            (len(rows), kind, symvers, boot))

forms = set(re.findall(rb"\d+\.\d+\.\d+[!-~]*( SMP [ -~]*\bmodversions\b[ -~]*)\0", kernel))
if len(forms) != 1:
    die("%s names %d kernel forms, want one" % (boot, len(forms)))

rows = sorted((name, crc) for kind in kinds.values() for name, crc in kind.items())
with open(out, "wb") as f:
    f.write(b"FNKSUM01" + struct.pack("<I", len(rows)) + forms.pop() + b"\0")
    for name, crc in rows:
        f.write(name + b"\0" + struct.pack("<I", crc))
print("kernel sums: %d names of %s" % (len(rows), boot))
