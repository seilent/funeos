import sys

out = sys.argv[1]
wrapper = open(sys.argv[2], "rb").read()
extras = []
for a in sys.argv[3:]:
    mode, rest = a.split(":", 1)
    dest, path = rest.split("=", 1)
    extras.append((dest, int(mode, 8), open(path, "rb").read() if path else b""))

new = [(d, 0o040755, 0, 0, b"") for d in ("dev", "mnt", "proc", "sys")]
new.append(("init", 0o100755, 0, 0, wrapper))
have = {n[0] for n in new}
for dest, mode, body in extras:
    parts = dest.rstrip("/").split("/")
    for i in range(1, len(parts)):
        d = "/".join(parts[:i])
        if d not in have:
            have.add(d)
            new.append((d, 0o040755, 0, 0, b""))
    if not dest.endswith("/"):
        new.append((dest, 0o100000 | mode, 0, 0, body))
    elif dest[:-1] not in have:
        new.append((dest[:-1], 0o040000 | mode, 0, 0, b""))
    have.add(dest.rstrip("/"))

buf = bytearray()
n = [1]


def emit(name, mode, uid, gid, body):
    n[0] += 1
    nm = name.encode() + b"\0"
    hdr = "070701" + "".join("%08x" % v for v in (n[0], mode, uid, gid, 1, 0, len(body), 0, 0, 0, 0, len(nm), 0))
    buf.extend(hdr.encode())
    buf.extend(nm)
    while len(buf) % 4:
        buf.append(0)
    buf.extend(body)
    while len(buf) % 4:
        buf.append(0)


for e in new:
    emit(*e)
emit("TRAILER!!!", 0, 0, 0, b"")
open(out, "wb").write(bytes(buf))
for name, mode, uid, gid, body in new:
    print("%-34s %o %d %d %d" % (name, mode, uid, gid, len(body)))
