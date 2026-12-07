import gzip, hashlib, struct, sys

BLOCK = 512


def read(path):
    d = open(path, "rb").read()
    if len(d) < 16 or d[:4] != b"RSCE":
        sys.exit("rsce.py: %s has no RSCE header" % path)
    tbl, esz, n = d[9], d[10], struct.unpack_from("<I", d, 12)[0]
    entries = []
    for i in range(n):
        o = (tbl + i * esz) * BLOCK
        e = d[o:o + BLOCK]
        if len(e) < BLOCK:
            sys.exit("rsce.py: %s entry %d ends past the file" % (path, i))
        if e[:4] != b"ENTR":
            sys.exit("rsce.py: %s entry %d has no ENTR tag" % (path, i))
        name = e[4:224].split(b"\0")[0].decode(errors="replace")
        hs, at, size = struct.unpack_from("<III", e, 256)
        if hs:
            sys.exit("rsce.py: %s entry %s has a hash of %d bytes" % (path, name, hs))
        if at * BLOCK + size > len(d):
            sys.exit("rsce.py: %s entry %s ends past the file" % (path, name))
        entries.append((name, at, d[at * BLOCK:at * BLOCK + size]))
    return d, (tbl + n * esz) * BLOCK, entries


def swap(src, out, new):
    d, head, entries = read(src)
    x = bytearray(d)
    spans = []
    for name in sorted(new):
        e = [(at, data) for n, at, data in entries if n == name]
        if len(e) != 1:
            sys.exit("rsce.py: %s has %d entries %s, want 1" % (src, len(e), name))
        at, data = e[0]
        if len(new[name]) != len(data):
            sys.exit("rsce.py: %s entry %s is %d bytes, its new content %d" % (src, name, len(data), len(new[name])))
        x[at * BLOCK:at * BLOCK + len(data)] = new[name]
        spans.append((name, at, len(data)))
    y = bytearray(x)
    for name, at, size in spans:
        if x[at * BLOCK:at * BLOCK + size] != new[name]:
            sys.exit("rsce.py: %s entry %s overlaps another named entry" % (src, name))
        y[at * BLOCK:at * BLOCK + size] = d[at * BLOCK:at * BLOCK + size]
    for name, at, data in entries:
        if name not in new and x[at * BLOCK:at * BLOCK + len(data)] != data:
            sys.exit("rsce.py: %s entry %s overlaps a named entry" % (src, name))
    if x[:head] != d[:head]:
        sys.exit("rsce.py: the RSCE header and table of %s change in the swap" % src)
    if y != d:
        sys.exit("rsce.py: the swap changes bytes of %s outside the named entries' contents" % src)
    open(out, "wb").write(x)
    if open(out, "rb").read() != x:
        sys.exit("rsce.py: %s reads back other than written" % out)
    print("rsce.py: %s, %d bytes: %s replaced; the header and table (%d bytes, %d entries) and every other byte as in %s"
          % (out, len(x), ", ".join("%s at block %d, %d bytes" % s for s in spans), head, len(entries), src))


def logo(src, out, gz, table):
    rows = [l.split() for l in open(table) if l.split()[:1] == ["logo"]]
    if len(rows) != 1 or len(rows[0]) != 4 or not rows[0][2].isdigit():
        sys.exit("rsce.py: %s has no one logo row of a BMP md5, its size and a gzip md5" % table)
    md5, size, zmd5 = rows[0][1], int(rows[0][2]), rows[0][3]
    z = open(gz, "rb").read()
    if hashlib.md5(z).hexdigest() != zmd5:
        sys.exit("rsce.py: %s is md5 %s, the logo row of %s has %s" % (gz, hashlib.md5(z).hexdigest(), table, zmd5))
    bmp = gzip.decompress(z)
    if len(bmp) != size or hashlib.md5(bmp).hexdigest() != md5:
        sys.exit("rsce.py: %s gunzips to %d bytes md5 %s, the logo row has %d bytes md5 %s"
                 % (gz, len(bmp), hashlib.md5(bmp).hexdigest(), size, md5))
    for name, at, data in read(src)[2]:
        if name in ("logo.bmp", "logo_kernel.bmp") and data[:54] != bmp[:54]:
            sys.exit("rsce.py: the logo's 54 byte header differs from the %s of %s" % (name, src))
    row = 1080 * 3
    if any(bmp[54:54 + 420 * row]) or any(bmp[54 + 1500 * row:]):
        sys.exit("rsce.py: the logo has lit pixels outside rows 420 to 1499")
    print("rsce.py: logo %s, %d bytes, from %s md5 %s, its header as the logo.bmp and logo_kernel.bmp of %s,"
          " rows outside 420 to 1499 black" % (md5, size, gz, zmd5, src))
    swap(src, out, {"logo.bmp": bmp, "logo_kernel.bmp": bmp})


def main():
    mode, args = sys.argv[1] if len(sys.argv) > 1 else "", sys.argv[2:]
    if mode == "list" and len(args) == 1:
        for name, at, data in read(args[0])[2]:
            print(name, at, len(data), hashlib.md5(data).hexdigest())
        return
    if mode == "logo" and len(args) == 4:
        logo(*args)
        return
    sys.exit("rsce.py: list IN or logo IN OUT GZ TABLE")


main()
