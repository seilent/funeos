import os
import sys

stock, ours = sys.argv[1:3]
top = "usr/share/alsa"


def files(root):
    out = set()
    for base, dirs, names in os.walk(root):
        for n in names:
            out.add(os.path.relpath(os.path.join(base, n), root))
    return out


s, o = files(stock), files(ours)
for p in sorted(s & o):
    for r in (stock, ours):
        if os.path.islink(os.path.join(r, p)) or not os.path.isfile(os.path.join(r, p)):
            sys.exit(f"alsalist: {top}/{p} in {r} is not a regular file")
rows = [f"overlay {top}/{p}" for p in sorted(s & o)] + [f"add {top}/{p}" for p in sorted(o - s)]
gone = set()
for p in sorted(s - o):
    parts = p.split("/")
    n = next((i for i in range(1, len(parts)) if not any(q.startswith("/".join(parts[:i]) + "/") for q in o)), len(parts))
    gone.add("/".join(parts[:n]))
rows += [f"delete {top}/{p}" for p in sorted(gone)]
print("\n".join(rows))
