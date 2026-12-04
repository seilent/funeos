import re
import sys

patch, board = sys.argv[1], sys.argv[2]
hexnum = r"0x[0-9a-fA-F]+"
d = dict(re.findall(r"^\+#define\s+(AP80FB_SLEEP|AP80FB_WAIT_DONE)\s+(.+?)\s*$", open(patch).read(), re.M))
for k in ("AP80FB_SLEEP", "AP80FB_WAIT_DONE"):
    if not re.fullmatch(hexnum, d.get(k, "")):
        sys.exit(f"fw: {k} in {patch} is {d.get(k, 'missing')}, want a hex literal")
m = re.search(r"kKernels\[\] = \{(.*?)\};", open(board).read(), re.S)
rows = re.findall(r"\{([^{}]*)\}", re.sub(r'"[^"]*"', '""', m.group(1))) if m else []
f = [w.strip() for w in rows[1].split(",")] if len(rows) == 2 else []
if len(f) < 8 or not (re.fullmatch(hexnum, f[6]) and re.fullmatch(hexnum, f[7])):
    sys.exit(f"fw: no 4.4 row in the kKernels of {board} with fb_sleep and fb_wait as hex literals")
for name, have, k in (("fb_sleep", f[6], "AP80FB_SLEEP"), ("fb_wait", f[7], "AP80FB_WAIT_DONE")):
    if int(have, 16) != int(d[k], 16):
        sys.exit(f"fw: the 4.4 row's {name} is {have}, the panel driver's {k} is {d[k]}")
print(f"fw: panel driver sleep {d['AP80FB_SLEEP']} and wait {d['AP80FB_WAIT_DONE']}, equal to the player's 4.4 row")
