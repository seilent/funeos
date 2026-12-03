import sys
import importlib.resources
from apycula.chipdb import load_chipdb
from apycula import chipdb, bslib, bitmatrix

CFG_SET = {(0, 0): [(3, 26), (3, 28)], (0, 19): [(4, 63)]}
HDR10 = bytearray.fromhex("1000000000000000")
PAGE = 256

src, dst_fs, dst_fw = sys.argv[1:4]
with importlib.resources.path("apycula", "GW1N-1.msgpack.xz") as p:
    db = load_chipdb(p)
bm, hdr, ftr, extra = bslib.read_bitstream(src)
if extra:
    sys.exit(f"post: {src} has extra slots")
tiles = chipdb.tile_bitmap(db, bm, empty=True)
for (row, col), bits in CFG_SET.items():
    for r, c in bits:
        tiles[(row, col)][r][c] = 1
used = set()
for line in open(sys.argv[4]):
    pin = line.split()[0]
    used.add(db.pinout["GW1N-1"]["QFN48"][pin][0])
cleared = 0
for row in range(db.rows):
    for col in range(db.cols):
        td = db[row, col]
        for name in td.bels:
            if not name.startswith("IOB"):
                continue
            idx = name[3:]
            loc = {0: f"IOT{col + 1}{idx}", db.rows - 1: f"IOB{col + 1}{idx}"}.get(row) or (f"IOL{row + 1}{idx}" if col == 0 else f"IOR{row + 1}{idx}")
            if loc in used:
                continue
            r, c, ttyp = row, col, td.ttyp
            if td.bels[name].fuse_cell_offset:
                r, c = r + td.bels[name].fuse_cell_offset[0], c + td.bels[name].fuse_cell_offset[1]
                ttyp = db[r, c].ttyp
            tbl = db.longval.get(ttyp, {}).get(f"IOB{idx}")
            if tbl is None:
                continue
            for y, x in {b for v in tbl.values() for b in v}:
                if tiles[(r, c)][y][x]:
                    tiles[(r, c)][y][x] = 0
                    cleared += 1
out = chipdb.fuse_bitmap(db, tiles)
changed = sum(1 for r in range(len(bm)) for c in range(len(bm[0])) if bm[r][c] != out[r][c])
if hdr[4][0] != 0x10:
    sys.exit(f"post: header line 4 is {hdr[4].hex()}, not the 0x10 command")
hdr[4] = HDR10
packed = bitmatrix.packbits(bitmatrix.fliplr(out))
code = int(bitmatrix.bsum(packed[0::2]) * 256 + bitmatrix.bsum(packed[1::2])) & 0xffff
if len(sys.argv) > 5:
    if not (len(sys.argv[5]) == 4 and all(ch in "0123456789abcdef" for ch in sys.argv[5])):
        sys.exit(f"post: user code {sys.argv[5]} is not four lowercase hex digits")
    code = int(sys.argv[5], 16)
if ftr[1][0] != 0x0A:
    sys.exit(f"post: footer line 1 is {ftr[1].hex()}, not the 0x0a user code record")
ftr[1] = bytearray.fromhex(f"{0x0A << 56 | code:016x}")
bslib.write_bitstream(dst_fs, out, hdr, ftr, False, None)
stream = b"".join(int(line, 2).to_bytes(len(line) // 8, "big") for line in open(dst_fs).read().split())
fw = b"GW1N" + stream
fw += b"\xff" * (-len(fw) % PAGE)
open(dst_fw, "wb").write(fw)
print(f"post: {changed} fuses changed ({cleared} cleared at unused IO sites), user code {code:04x}, stream {len(stream)} bytes, container {len(fw)} bytes")
