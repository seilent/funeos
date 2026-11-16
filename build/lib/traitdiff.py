import os
import re
import subprocess
import sys

if len(sys.argv) != 3:
    sys.exit("usage: traitdiff.py BASE HEAD | --names HEADER")
repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
decl = re.compile(r"\b(k[A-Z][A-Za-z0-9_]*)\s*(\[[^\]]*\])?\s*(=|\{)")


def git(*args):
    r = subprocess.run(["git", "-C", repo, *args], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"traitdiff: git {' '.join(args)}: {r.stderr.strip()}")
    return r.stdout


def split(s):
    out, depth, quote, cur = [], 0, None, ""
    for i, c in enumerate(s):
        if quote:
            if c == quote and s[i - 1] != "\\":
                quote = None
        elif c in "\"'":
            quote = c
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif c == "," and depth == 0:
            out.append(cur)
            cur = ""
            continue
        cur += c
    out.append(cur)
    return out


def traits(text):
    out = {}
    for st in re.findall(r"^constexpr\s[^;]*;", text, re.M):
        st = " ".join(st[len("constexpr"):-1].split())
        m = decl.search(st)
        if not m:
            continue
        kind = st[:m.start()].strip()
        for d in split(st[m.start():]):
            d = d.strip()
            n = re.match(r"k[A-Z][A-Za-z0-9_]*", d)
            if n:
                out[n.group(0)] = f"{kind} {d}"
    return out


def headers(rev):
    names = git("ls-tree", "--name-only", f"{rev}:player/board").split()
    return {n: traits(git("show", f"{rev}:player/board/{n}")) for n in names if n.endswith(".h")}


if sys.argv[1] == "--names":
    with open(sys.argv[2]) as f:
        print("\n".join(sorted(traits(f.read()))))
    sys.exit(0)
base, head = headers(sys.argv[1]), headers(sys.argv[2])
for h in sorted(set(base) | set(head)):
    a, b = base.get(h, {}), head.get(h, {})
    for k in sorted(set(a) | set(b)):
        if k not in b:
            print(f"{h} - {a[k]}")
        elif k not in a:
            print(f"{h} + {b[k]}")
        elif a[k] != b[k]:
            print(f"{h} ~ {a[k]} -> {b[k]}")
