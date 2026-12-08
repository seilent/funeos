import hashlib
import os
import re
import stat
import subprocess
import sys

TYPES = {stat.S_IFDIR: "d", stat.S_IFREG: "f", stat.S_IFLNK: "l"}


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


def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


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


def main():
    a = sys.argv[1:]
    if a[:1] == ["tree"] and len(a) == 4:
        cmd_tree(*a[1:])
    else:
        raise SystemExit("usage: sysimg.py tree DEBUGFS IMG NEWDIR")


if __name__ == "__main__":
    main()
