import re, sys
here = sys.argv[1]
lines = open(here + "/installer.txt").read().splitlines()
rows = [l.split(" ") for l in lines]
def num(x, what):
    if not re.fullmatch(r"0x[0-9a-f]+", x):
        sys.exit("installer.txt: %s is %r, not a hex number" % (what, x))
    return int(x, 16)
for b in sys.argv[2:]:
    got = [" ".join(l.split()[2:8]) for l in lines if l.split()[:2] == ["heads", b]]
    want = [l for l in open("%s/heads-%s.txt" % (here, b)).read().splitlines() if l.split()[1:2] == ["sony"]]
    if got != want:
        sys.exit("installer.txt: the %s heads rows are not the sony rows of heads-%s.txt" % (b, b))
for s in [r[1] for r in rows if r[0] == "set"]:
    rng = [r for r in rows if r[0] == "range" and r[1] == s]
    lay = [r for r in rows if r[0] == "layout" and r[1] == s]
    names = [r[2] for r in lay]
    if len(rng) != 1 or names.count("contents") != 1:
        sys.exit("installer.txt: set %s has %d range rows and %d contents rows" % (s, len(rng), names.count("contents")))
    lo, hi = num(rng[0][2], s + " range start"), num(rng[0][3], s + " range end")
    at = lo
    for r in lay[:names.index("contents")]:
        if num(r[4], s + " " + r[2] + " start") != at:
            sys.exit("installer.txt: set %s row %s starts at %s, not at %#x where the row before ends" % (s, r[2], r[4], at))
        at += num(r[5], s + " " + r[2] + " size")
    c = num(lay[names.index("contents")][4], s + " contents start")
    if at != hi or c != hi:
        sys.exit("installer.txt: set %s rows end at %#x, contents starts at %#x, the range ends at %#x" % (s, at, c, hi))
    print("installer.txt: set %s, %d rows before contents tile %#x to %#x" % (s, names.index("contents"), lo, hi))
