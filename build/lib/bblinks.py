import os
import sys

stock, image = sys.argv[1:3]


def table(path):
    with open(path, "rb") as f:
        d = f.read()
    i = d.find(b"[\0[[\0")
    if i < 0:
        sys.exit(f"bblinks: no applet table in {path}")
    return {n.decode() for n in d[i:d.index(b"\0\0", i)].split(b"\0")}


def resolve(root, p, depth=0):
    q = os.path.join(root, p)
    if depth > 16 or not os.path.islink(q):
        return p
    t = os.readlink(q)
    return resolve(root, t.lstrip("/") if t.startswith("/") else os.path.normpath(os.path.join(os.path.dirname(p), t)),
                   depth + 1)


def links(root):
    out = {}
    for base, dirs, files in os.walk(root):
        for n in dirs + files:
            p = os.path.relpath(os.path.join(base, n), root)
            if os.path.islink(os.path.join(root, p)) and resolve(root, p) == "bin/busybox":
                out[p] = os.readlink(os.path.join(root, p))
    return out


bb = os.path.join(image, "bin/busybox")
if os.path.islink(bb) or not os.path.isfile(bb):
    sys.exit(f"bblinks: {bb} is not a file")
names = table(bb)
want = links(stock)
have = links(image)
bad = []
for p, t in sorted(want.items()):
    if have.get(p) != t:
        bad.append(f"{p}: -> {t} in stock, {have.get(p)} in the image")
    elif os.path.basename(p) not in names:
        bad.append(f"{p}: {os.path.basename(p)} not in the applet table")
for p in sorted(set(have) - set(want)):
    bad.append(f"{p}: a busybox link stock does not have")
if "linuxrc" not in want:
    bad.append("linuxrc: not a stock busybox link")
for a in ("linuxrc", "init"):
    if a not in names:
        bad.append(f"{a}: not in the applet table")
if bad:
    print("bblinks: busybox links broken:")
    for b in bad[:20]:
        print(f"  {b}")
    sys.exit(1)
spare = sorted(names - {os.path.basename(p) for p in want})
print(f"bblinks: {len(want)} stock busybox links as stock, each name in the {len(names)} name applet table of bin/busybox,"
      f" linuxrc and init in it; names with no link: {' '.join(spare) or 'none'}")
