import sys

src = sys.argv[1]
out = sys.argv[2]
wrapper = open(sys.argv[3], "rb").read()
extras = []
for a in sys.argv[4:]:
    mode, rest = a.split(":", 1)
    dest, path = rest.split("=", 1)
    extras.append((dest, int(mode, 8), open(path, "rb").read()))

data = open(src, "rb").read()
pos = 0
ents = []
while True:
    h = data[pos:pos + 110]
    f = [int(h[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
    mode, uid, gid, size, nsz = f[1], f[2], f[3], f[6], f[11]
    name = data[pos + 110:pos + 110 + nsz - 1].decode()
    p = (pos + 110 + nsz + 3) & ~3
    body = data[p:p + size]
    pos = (p + size + 3) & ~3
    if name == "TRAILER!!!":
        break
    ents.append((name, mode, uid, gid, body))

new = []
have = set()
for name, mode, uid, gid, body in ents:
    have.add(name)
    if name == "init":
        new.append(("init", 0o100755, 0, 0, wrapper))
        new.append(("init.real", mode, uid, gid, body))
        have.add("init.real")
    else:
        new.append((name, mode, uid, gid, body))
for dest, mode, body in extras:
    parts = dest.split("/")
    for i in range(1, len(parts)):
        d = "/".join(parts[:i])
        if d not in have:
            have.add(d)
            new.append((d, 0o040755, 0, 0, b""))
    new.append((dest, 0o100000 | mode, 0, 0, body))
    have.add(dest)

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
