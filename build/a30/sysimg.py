import hashlib
import os
import re
import shutil
import stat
import subprocess
import sys

TYPES = {stat.S_IFDIR: "d", stat.S_IFREG: "f", stat.S_IFLNK: "l"}
MODELS = ("a30", "a50")


def die(msg):
    raise SystemExit("sysimg: " + msg)


def batch(debugfs, img, cmds):
    r = subprocess.run([debugfs, "-c", "-f", "-", img], input="".join(c + "\n" for c in cmds), capture_output=True,
                       text=True, errors="surrogateescape")
    err = [l for l in r.stderr.splitlines() if not l.startswith("debugfs ") and "catastrophic mode" not in l]
    if r.returncode != 0 or err:
        die("debugfs on %s: rc %d %s" % (img, r.returncode, " ".join(err)[:400]))
    out, cur = [], None
    for line in r.stdout.splitlines():
        if line.startswith("debugfs: "):
            cur = []
            out.append(cur)
        elif cur is not None:
            cur.append(line)
    if len(out) != len(cmds):
        die("debugfs on %s answered %d of %d commands" % (img, len(out), len(cmds)))
    return out


def quote(p):
    if '"' in p or "\n" in p or "\\" in p:
        die("path %r" % p)
    return '"' + p + '"'


def ls_tree(debugfs, img):
    ents = {}
    level = ["/"]
    while level:
        nxt = []
        for d, lines in zip(level, batch(debugfs, img, ["ls -p " + quote(d) for d in level])):
            for line in lines:
                f = line.split("/")
                if len(f) < 8 or f[1] == "0":
                    continue
                name = "/".join(f[5:-2])
                if name == "..":
                    continue
                if name == ".":
                    if d == "/":
                        ents["."] = (int(f[1]), int(f[2], 8), int(f[3]), int(f[4]))
                    continue
                p = d.rstrip("/") + "/" + name
                ents[p[1:]] = (int(f[1]), int(f[2], 8), int(f[3]), int(f[4]))
                if stat.S_ISDIR(int(f[2], 8)):
                    nxt.append(p)
        level = nxt
    if "." not in ents:
        die("%s: no root directory read" % img)
    return ents


def labels(debugfs, img, ents):
    paths = sorted(ents)
    out = {}
    for p, lines in zip(paths, batch(debugfs, img, ["ea_list <%d>" % ents[p][0] for p in paths])):
        attrs = [l for l in lines if l.startswith("  ")]
        if not attrs:
            out[p] = "-"
            continue
        m = re.fullmatch(r'  security\.selinux \(\d+\) = "(.*)"', attrs[0])
        if len(attrs) != 1 or not m or " " in m.group(1):
            die("%s: %s holds xattrs other than one security.selinux string: %r" % (img, p, attrs))
        out[p] = m.group(1)
    return out


def unescape(s):
    b, i = bytearray(), 0
    while i < len(s):
        if s[i] != "\\":
            b += s[i].encode()
            i += 1
        elif re.fullmatch(r"[0-7]{3}", s[i + 1:i + 4]):
            b.append(int(s[i + 1:i + 4], 8))
            i += 4
        elif s[i + 1:i + 2] in ("\\", '"'):
            b += s[i + 1].encode()
            i += 2
        else:
            die("label escape in %r" % s)
    return bytes(b)


def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def read_list(path):
    out = {}
    for line in open(path, encoding="utf-8", errors="surrogateescape"):
        f = line.rstrip("\n").split(" ", 6)
        if len(f) != 7 or f[6] in out:
            die("%s: bad row %r" % (path, line))
        out[f[6]] = f[:6]
    return out


def write_list(path, rows):
    with open(path, "w", encoding="utf-8", errors="surrogateescape") as w:
        for p in sorted(rows):
            w.write(" ".join(rows[p]) + " " + p + "\n")


def cmd_tree(debugfs, img, dst):
    ents = ls_tree(debugfs, img)
    lab = labels(debugfs, img, ents)
    for p, (_, mode, _, _) in ents.items():
        if stat.S_IFMT(mode) not in TYPES:
            die("%s: %s has mode %o, not a dir, file or link" % (img, p, mode))
    os.mkdir(dst, 0o700)
    tops = sorted(p for p in ents if p != "." and "/" not in p)
    batch(debugfs, img, ["rdump " + " ".join(quote("/" + t) for t in tops) + " " + quote(dst)])
    rows = {}
    for p in sorted(ents, key=lambda q: (q.count("/"), q), reverse=True):
        _, mode, uid, gid = ents[p]
        full = dst if p == "." else os.path.join(dst, p)
        st = os.lstat(full)
        t = TYPES[stat.S_IFMT(mode)]
        if TYPES.get(stat.S_IFMT(st.st_mode)) != t:
            die("%s: rdump gave %s another type" % (img, p))
        os.lchown(full, uid, gid)
        if t != "l":
            os.chmod(full, stat.S_IMODE(mode))
        what = md5(full) if t == "f" else os.readlink(full) if t == "l" else "-"
        if " " in what:
            die("%s: %s links to %r" % (img, p, what))
        rows[p] = [t, str(uid), str(gid), "%o" % stat.S_IMODE(mode), what, lab[p]]
    seen = {"."}
    for root, dirs, files in os.walk(dst):
        for n in dirs + files:
            seen.add(os.path.relpath(os.path.join(root, n), dst))
    if seen != set(ents):
        die("%s: rdump tree and listing differ: %s" % (img, sorted(seen ^ set(ents))[:10]))
    write_list(dst + ".list", rows)
    print("sysimg: %s to %s, %d entries, list %s" % (img, dst, len(rows), dst + ".list"))


def edits(path, model):
    ops = []
    for no, raw in enumerate(open(path).read().split("\n"), 1):
        if not raw.strip():
            continue
        w = raw.split(" ")
        if w[0] in MODELS:
            if len(w) == 1 or not w[1]:
                die("%s:%d: %r names a model and no edit" % (path, no, raw))
            if w[0] != model:
                continue
            w = w[1:]
        if w[0] == "remove" and len(w) == 2 or w[0] in ("swap", "over") and len(w) == 3:
            ops.append(tuple(w))
        elif w[0] in ("replace", "with") and len(w) >= 3:
            ops.append((w[0], w[1], " ".join(w[2:])))
        else:
            die("%s:%d: %r" % (path, no, raw))
    for i, o in enumerate(ops):
        if (o[0] == "replace") != (i + 1 < len(ops) and ops[i + 1][0] == "with" and ops[i + 1][1] == o[1]) or \
                o[0] == "with" and (i == 0 or ops[i - 1][0] != "replace"):
            die("%s: replace and with lines do not pair at %r" % (path, o))
    return ops


def line_edit(data, pairs, name):
    lines = data.split(b"\n")
    for old, new in pairs:
        hits = [i for i, l in enumerate(lines) if l == old.encode()]
        if len(hits) != 1:
            die("%s has %d lines %r" % (name, len(hits), old))
        lines[hits[0]] = new.encode()
    return b"\n".join(lines)


def lock_passwd(data):
    out = []
    for l in data.split(b"\n"):
        f = l.split(b":")
        if len(f) > 1:
            f[1] = b"*"
        out.append(b":".join(f))
    return b"\n".join(out)


def manifest(path):
    rows = []
    for line in open(path):
        f = line.rstrip("\n").split(" ", 5)
        if len(f) != 6 or f[0] not in "dfl":
            die("%s: bad row %r" % (path, line))
        rows.append(f)
    return sorted(rows, key=lambda f: f[5])


def plan(ops, stock):
    base = read_list(os.path.join(stock, "a50-1.02", "system.list"))
    rows = {p: list(r) for p, r in base.items()}
    files, prop = [], {}
    for o in ops:
        if o[0] == "remove":
            if rows.get(o[1], ["?"])[0] != "f":
                die("remove %s: no such file in the A50 1.02 system" % o[1])
            del rows[o[1]]
        elif o[0] in ("swap", "over"):
            src = read_list(os.path.join(stock, o[1], "system.list"))
            pre = o[2] + "/"
            have = [p for p in rows if p.startswith(pre)] if o[0] == "swap" else [p for p in src if p.startswith(pre)]
            have = [p for p in have if (rows if o[0] == "swap" else src)[p][0] == "f"]
            if not have:
                die("%s %s %s: no files" % o)
            for p in have:
                if src.get(p, ["?"])[0] != "f" or rows.get(os.path.dirname(p), ["?"])[0] != "d":
                    die("%s %s %s: %s has no file in %s or no dir in the A50 1.02 system" % (o + (p, o[1])))
                if rows.get(p, ["f"])[0] != "f":
                    die("%s %s %s: %s is a %s in the A50 1.02 system, not a file" % (o + (p, rows[p][0])))
                rows[p] = list(src[p])
                files.append((os.path.join(stock, o[1], "system", p), p))
        elif o[0] == "replace":
            prop.setdefault(o[1], []).append([o[2], None])
        else:
            prop[o[1]][-1][1] = o[2]
    return rows, files, prop


def label_of(rows, p):
    q = p
    while q not in rows or rows[q][5] == "-":
        if q == ".":
            return "-"
        q = os.path.dirname(q) or "."
    return rows[q][5]


def cmd_expect(ops_path, model, stock, pay, out):
    rows, _, prop = plan(edits(ops_path, model), stock)
    tree = os.path.join(stock, "a50-1.02", "system")
    for name, pairs in prop.items():
        rows[name][4] = hashlib.md5(line_edit(open(os.path.join(tree, name), "rb").read(), pairs, name)).hexdigest()
    rows["etc/passwd"][4] = hashlib.md5(lock_passwd(open(os.path.join(tree, "etc/passwd"), "rb").read())).hexdigest()
    for r in rows.values():
        if r[0] == "f":
            r[3] = "%o" % (int(r[3], 8) & ~0o6000)
    for t, uid, gid, mode, what, p in manifest(pay):
        if p in rows:
            if t != "d" or rows[p][0] != "d":
                die("payload %s %s is already in the system" % (t, p))
            continue
        rows[p] = [t, uid, gid, mode, what, label_of(rows, os.path.dirname(p) or ".")]
    write_list(out, rows)
    print("sysimg: expected %s, %d entries" % (out, len(rows)))


def cmd_compose(ops_path, model, stock, paydir, pay, dst):
    ops = edits(ops_path, model)
    rows, files, prop = plan(ops, stock)
    tree = os.path.join(stock, "a50-1.02", "system")
    if subprocess.run(["cp", "-a", "--", tree, dst]).returncode != 0:
        die("cp -a %s %s failed" % (tree, dst))
    for o in ops:
        if o[0] == "remove":
            os.unlink(os.path.join(dst, o[1]))
    for src, p in files:
        if subprocess.run(["cp", "-a", "--", src, os.path.join(dst, p)]).returncode != 0:
            die("cp -a %s failed" % src)
    for name, pairs in prop.items():
        full = os.path.join(dst, name)
        data = line_edit(open(full, "rb").read(), pairs, name)
        with open(full, "r+b") as f:
            f.write(data)
            f.truncate()
    full = os.path.join(dst, "etc/passwd")
    data = lock_passwd(open(full, "rb").read())
    with open(full, "r+b") as f:
        f.write(data)
        f.truncate()
    for root, dirs, fs in os.walk(dst):
        for n in fs:
            full = os.path.join(root, n)
            st = os.lstat(full)
            if stat.S_ISREG(st.st_mode) and st.st_mode & 0o6000:
                os.chmod(full, stat.S_IMODE(st.st_mode) & ~0o6000)
    for t, uid, gid, mode, what, p in manifest(pay):
        full = os.path.join(dst, p)
        if os.path.lexists(full):
            if t != "d" or not os.path.isdir(full) or os.path.islink(full):
                die("payload %s %s is already in the system" % (t, p))
            continue
        if t == "d":
            os.mkdir(full)
        elif t == "l":
            os.symlink(what, full)
        else:
            shutil.copyfile(os.path.join(paydir, p), full)
            if md5(full) != what:
                die("payload %s is not its manifest md5" % p)
        os.lchown(full, int(uid), int(gid))
        if t != "l":
            os.chmod(full, int(mode, 8))
    gone = {os.path.basename(o[1]) for o in ops if o[0] == "remove"}
    for root, dirs, fs in os.walk(dst):
        for n in dirs + fs:
            if n in gone:
                die("%s is in the composed system, a name build/a30/system.txt removes" %
                    os.path.relpath(os.path.join(root, n), dst))
    print("sysimg: composed %s for %s, none of the %d removed names in it" % (dst, model, len(gone)))


def cmd_meta(listing, vals, out):
    rows = read_list(listing)
    os.mkdir(vals, 0o700)
    n, links = {}, 0
    with open(out, "w") as w:
        for p in sorted(rows):
            t, _, _, mode, _, lab = rows[p]
            path = quote("/" if p == "." else "/" + p)
            if t == "l" and mode != "777":
                w.write("sif %s mode 0120%s\n" % (path, mode.rjust(3, "0")))
                links += 1
            if lab == "-":
                continue
            if lab not in n:
                n[lab] = os.path.join(vals, str(len(n)))
                open(n[lab], "wb").write(unescape(lab))
            w.write("ea_set -f %s %s security.selinux\n" % (quote(n[lab]), path))
    print("sysimg: %s, %d link modes, %d labels in %d values" %
          (out, links, sum(1 for r in rows.values() if r[5] != "-"), len(n)))


def main():
    a = sys.argv[1:]
    if a[:1] == ["tree"] and len(a) == 4:
        cmd_tree(*a[1:])
    elif a[:1] == ["expect"] and len(a) == 6 and a[2] in MODELS:
        cmd_expect(*a[1:])
    elif a[:1] == ["compose"] and len(a) == 7 and a[2] in MODELS:
        cmd_compose(*a[1:])
    elif a[:1] == ["meta"] and len(a) == 4:
        cmd_meta(*a[1:])
    else:
        raise SystemExit("usage: sysimg.py tree DEBUGFS IMG NEWDIR\n"
                         "       sysimg.py expect EDITS MODEL STOCK MANIFEST OUT\n"
                         "       sysimg.py compose EDITS MODEL STOCK PAYLOAD MANIFEST NEWDIR\n"
                         "       sysimg.py meta LIST NEWDIR OUT")


if __name__ == "__main__":
    main()
