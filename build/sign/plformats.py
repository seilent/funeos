#!/usr/bin/env python3
import os
import re
import stat
import sys

ROW = re.compile(r"([A-Za-z][A-Za-z0-9]*) (\S*)(?: player ([a-z0-9]+\.bin))?")
TABLE = "etc/funeos/datatable"
PLAYER = "usr/bin/funeos"


def refuse(text):
    print("no " + text)
    sys.exit(1)


def rows(path):
    out = {}
    with open(path, encoding="ascii") as f:
        text = f.read()
    if not text.endswith("\n"):
        refuse(f"{path} has no last newline")
    for line in text[:-1].split("\n"):
        m = ROW.fullmatch(line)
        if not m:
            refuse(f"{path} has the line {line!r}, want <row> <value> [player <file>]")
        if m[1] in out:
            refuse(f"{path} has the row {m[1]} twice")
        out[m[1]] = (m[2], m[3])
    return out


def magic(value):
    raw = re.sub(rb"\\x([0-9a-f]{2})", lambda m: bytes([int(m[1], 16)]), value.encode("ascii"))
    return raw.rstrip(b"\0")


def forms(raw):
    def each(join, form):
        return join.join(form(c) for c in raw)

    def escaped(c):
        return b"(?:%s|(?i:\\\\x0*%02x)|\\\\0*%o)" % (re.escape(bytes([c])), c, c)

    def quoted(c):
        return b"'" + escaped(c) + b"'"

    def hexed(data):
        return rb"[\s,:]*".join(b"(?:0[xX])?%02x" % c for c in data)

    return re.compile(
        b"|".join([
            each(b"", escaped),
            each(rb"\s*,\s*", quoted),
            b"(?i:" + hexed(raw) + b")",
            b"(?i:" + hexed(raw[::-1]) + b")",
        ])
    )


def files(root):
    def stop(e):
        raise e

    for top, dirs, names in os.walk(root, onerror=stop):
        dirs.sort()
        for name in sorted(names):
            path = os.path.join(top, name)
            if stat.S_ISREG(os.lstat(path).st_mode):
                yield os.path.relpath(path, root), path


def main():
    if len(sys.argv) < 4:
        print("usage: plformats.py PIN_FORMATS BUILD_FORMATS PIN_ROOTFS [UNPACKED_FILE...]", file=sys.stderr)
        return 2
    pin, build, root = rows(sys.argv[1]), rows(sys.argv[2]), sys.argv[3]
    bad = []
    for name, (value, _) in pin.items():
        if name not in build:
            bad.append(f"{name} {value}, the build has no {name}")
        elif build[name][0] != value:
            bad.append(f"{name} {value}, the build has {build[name][0]}")
    added = [name for name in build if name not in pin]
    for name in added:
        if not build[name][1]:
            bad.append(f"no {name}, the build has {build[name][0]} with no player mark")
    if not bad and [n for n in build if n in pin] != list(pin):
        bad.append("its rows in another order")
    if bad:
        for b in bad:
            print("no " + b)
        return 1
    marks = {}
    for name in added:
        value, file = build[name]
        marks.setdefault(file, []).append(name)
    find = []
    for file, names in marks.items():
        raws = [magic(build[n][0]) for n in names if not build[n][0].isdigit()]
        if len(names) != 2 or len(raws) != 1 or len(raws[0]) < 4:
            refuse(f"{' '.join(names)} marked player only for {file}, want one magic row of 4 bytes or more and one "
                   "version row")
        find.append((file, names, forms(raws[0]), re.compile(re.escape(file.encode()))))
    seen = 0
    listed = {}
    packed = [(os.path.basename(p), p) for p in sys.argv[4:]]
    for rel, path in [*files(root), *packed] if find else ():
        seen += 1
        with open(path, "rb") as f:
            data = f.read()
        for file, names, form, word in find:
            row = b"cards/*/" + file.encode()
            if rel == TABLE:
                listed[file] = row in data
            hit = form.search(data)
            for m in word.finditer(data) if not hit else ():
                known = rel in (TABLE, PLAYER) and data[max(0, m.start() - 8):m.end()] == row
                if not known:
                    hit = m
                    break
                listed.setdefault(file, False)
                if rel == PLAYER:
                    listed[file, PLAYER] = True
            if hit:
                refuse(f"{' '.join(names)} marked player only, {rel} of the pin reads {file} (byte {hit.start()})")
    for rel in (TABLE, PLAYER) if find else ():
        if not os.path.isfile(os.path.join(root, rel)):
            refuse(f"{root} is no whole rootfs, it has no {rel} ({seen} files read)")
    for file, names, _, _ in find:
        if listed.get((file, PLAYER)) and not listed.get(file):
            refuse(f"{' '.join(names)} marked player only, {PLAYER} of the pin names {file} and {TABLE} does not")
        for name in names:
            print(f"adds {name} (player only, {file})")
    return 0


sys.exit(main())
