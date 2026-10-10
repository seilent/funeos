import sys

from ubireader.ubi_io import ubi_file
from ubireader.ubifs import ubifs, walk

SKIP = {"padding", "padding1", "padding2", "hash_mst", "hmac", "hmac_wkm", "uuid", "file_offset", "errors"}

image, leb = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 126976
fs = ubifs(ubi_file(image, leb, 0, None))
sb = fs.superblock_node
inodes = {}
walk.index(fs, fs.master_node.root_lnum, fs.master_node.root_offs, inodes, [])
print(f"root_mode={inodes[1]['ino'].mode & 0o7777:o}")
for name in sorted(vars(sb)):
    if name.startswith("_") or name in SKIP:
        continue
    print(f"{name}={getattr(sb, name)}")
