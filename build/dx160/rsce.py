import hashlib, struct, sys

BLOCK = 512


def blocks(n):
    return -(-n // BLOCK)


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
    return entries


def write(path, entries):
    head = bytearray(BLOCK)
    head[0:4] = b"RSCE"
    head[8:11] = bytes([1, 1, 1])
    struct.pack_into("<I", head, 12, len(entries))
    table = bytearray()
    body = bytearray()
    at = 1 + len(entries)
    for name, data in entries:
        n = name.encode()
        if len(n) >= 220:
            sys.exit("rsce.py: entry name %s is over 219 bytes" % name)
        e = bytearray(BLOCK)
        e[0:4] = b"ENTR"
        e[4:4 + len(n)] = n
        struct.pack_into("<II", e, 260, at, len(data))
        table += e
        body += data + bytes(blocks(len(data)) * BLOCK - len(data))
        at += blocks(len(data))
    open(path, "wb").write(bytes(head + table + body))


def main():
    mode, args = sys.argv[1] if len(sys.argv) > 1 else "", sys.argv[2:]
    if mode == "list" and len(args) == 1:
        for name, at, data in read(args[0]):
            print(name, at, len(data), hashlib.md5(data).hexdigest())
        return
    if mode == "repack" and len(args) == 2:
        write(args[1], [(name, data) for name, at, data in read(args[0])])
        return
    if mode == "swap" and len(args) >= 4 and len(args) % 2 == 0:
        new = {}
        for name, f in zip(args[2::2], args[3::2]):
            if name in new:
                sys.exit("rsce.py: entry %s named twice" % name)
            new[name] = open(f, "rb").read()
        entries = read(args[0])
        missing = set(new) - {name for name, at, data in entries}
        if missing:
            sys.exit("rsce.py: %s has no entry %s" % (args[0], " ".join(sorted(missing))))
        write(args[1], [(name, new.get(name, data)) for name, at, data in entries])
        return
    sys.exit("rsce.py: list IN, repack IN OUT or swap IN OUT NAME FILE [NAME FILE]...")


main()
