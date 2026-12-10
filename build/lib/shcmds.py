import fnmatch
import os
import re
import subprocess
import sys

sys.dont_write_bytecode = True
from shparse import SH_BUILTINS, SH_KEYWORDS, applet_table, path_resolve, sh_command, sh_parse

args = sys.argv[1:]
stock = None
if args[:1] == ["--stock"] and len(args) > 1:
    stock, args = args[1], args[2:]
if len(args) not in (2, 3):
    sys.exit("usage: shcmds.py [--stock STOCK_ROOT] ROOT APPLETS [BOARD]")
root, given = args[:2]
board = args[2] if len(args) > 2 else None
repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PATH = ("bin", "sbin", "usr/bin", "usr/sbin")
SHELLS = {"sh", "ash", "bash"}
SOURCED = re.compile(r'^[ \t]*(?:\.|source)[ \t]+"?(?:\$(?:r|\{r\}|\{FUNEOS_ROOT:-\})"?)?(/[A-Za-z0-9_./-]+)', re.M)
ROOTED = re.compile(r"\$(?:r|\{r\}|\{FUNEOS_ROOT:-\})(/[A-Za-z0-9_.+/-]+)")
TESTS = ("-x", "-f", "-e")
NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_.+-]*|/[A-Za-z0-9_.+/-]+")
COND = r"k[A-Za-z0-9_]+!?=[^\s|]*"
WHEN = re.compile(rf"all|-|{COND}(?:\|{COND})*")
DEFAULT = re.compile(r"\$\{[0-9]+:?-([A-Za-z_][A-Za-z0-9_]*)\}")
ASSIGN = re.compile(r"[A-Za-z_][A-Za-z0-9_]*=")
CASE_TOK = re.compile(r"\bcase\s+\S+\s+in\b|(?<![^\s;&|()])esac(?![^\s;&|)])")


def real(p):
    r = path_resolve(root, p)
    return os.path.join(root, r) if r is not None else None


def busybox(q):
    if os.path.basename(q) == "busybox":
        return True
    b = real("bin/busybox")
    if b is None or not os.path.isfile(b):
        return False
    s, t = os.stat(q), os.stat(b)
    if (s.st_dev, s.st_ino) == (t.st_dev, t.st_ino):
        return True
    if s.st_size != t.st_size:
        return False
    with open(q, "rb") as f, open(b, "rb") as g:
        return f.read() == g.read()


def found(w):
    paths = [w] if w.startswith("/") else [f"{d}/{w}" for d in PATH]
    where = "in /bin, /sbin, /usr/bin or /usr/sbin"
    why = "not in the image" if w.startswith("/") else \
        f"an applet with no link {where}" if w in applets else f"no file or link {where}"
    for p in paths:
        q = real(p)
        if q is None or not os.path.isfile(q):
            continue
        n = os.path.basename(p)
        if n == "busybox" or n in applets or not busybox(q):
            return True, ""
        why = f"/{p.lstrip('/')} reaches busybox, which has no {n} applet"
    return False, why


def text(q):
    with open(q, "rb") as f:
        return f.read().decode(errors="replace")


def as_found(p):
    s = os.path.join(top, p) if top else None
    if not s or os.path.realpath(s) != s or not os.path.isfile(s):
        return False
    with open(os.path.join(root, p), "rb") as f, open(s, "rb") as g:
        return f.read() == g.read()


def lib(m, funcs, done):
    q = real(m)
    if q is None or not os.path.isfile(q):
        sys.exit(f"shcmds: sourced file {m} not in the image")
    if q in done:
        return
    done.add(q)
    t = text(q)
    for n in SOURCED.findall(t):
        lib(n, funcs, done)
    sh_parse(t, funcs)


def first(s):
    return s.split("\n", 1)[0]


def rooted(word, raw):
    if not word[1]:
        return word[0] if word[0].startswith("/") else None
    m = ROOTED.fullmatch(raw.replace('"', ""))
    return m.group(1) if m else None


def tested(words, at, kw):
    if "!" in kw or len(words) not in (3, 4) or words[1][1] or words[1][0] not in TESTS:
        return None
    if len(words) == 4 and words[0] == ("[", False) and words[3] == ("]", False) or \
            len(words) == 3 and words[0] == ("test", False):
        return rooted(words[2], at[2][1])
    return None


def boardtest(words, at, kw, known):
    if "!" in kw:
        return None
    if words[:1] == [("[", False)] and words[-1:] == [("]", False)]:
        ws = words[1:-1]
    elif words[:1] == [("test", False)]:
        ws = words[1:]
    else:
        return None
    if len(ws) == 2 and not ws[0][1] and ws[0][0] in ("-n", "-z"):
        vi, op, c = 2, ws[0][0], ""
    elif len(ws) == 3 and not ws[1][1] and ws[1][0] in ("=", "==", "!=") and not ws[2][1]:
        vi, op, c = 1, ws[1][0], ws[2][0]
    else:
        return None
    m = re.fullmatch(r"\$\{?([A-Za-z_][A-Za-z0-9_]*)\}?", at[vi][1].replace('"', ""))
    k = known(m.group(1)) if m else None
    if k is None or k[0] == "" and '"' not in at[vi][1] and (op in ("!=", "-n") or op != "-z" and c == ""):
        return None
    v = k[0]
    val = v != "" if op == "-n" else v == "" if op == "-z" else (v == c) == (op != "!=")
    return val, (" ".join(t for _, t in at), (k[1],))


def derived(v, p, body, libs, fam):
    near = rf"(?<![A-Za-z0-9_$]){v}"
    bad = rf"\$\{{{v}:?=|\b(?:read|for|local|export|getopts|unset)\b[^\n;|&]*{near}\b|(?<![A-Za-z0-9_.$-])eval\b"
    if not board_name or any(re.search(rf"{near}=|{bad}", t) for t in libs):
        return None
    head = r'(?:\[ |test )"?\$\{?(board|fam)\}?"? = "?([A-Za-z0-9_]+)"?(?: \])?'
    const = r"[A-Za-z_][A-Za-z0-9_]*=[A-Za-z0-9_./-]*"
    top, sets = None, []
    for n, line in enumerate(body.split("\n"), 1):
        s = re.sub(r"(?:^|(?<=\s))#.*", "", line).rstrip()
        if re.search(bad, s):
            return None
        if not re.search(rf"{near}=", s):
            continue
        m = re.fullmatch(rf"{v}=([A-Za-z0-9_./-]*)", s)
        if m:
            if top is not None and top != m.group(1):
                return None
            top = m.group(1)
            continue
        m = re.fullmatch(rf"\s*{head}\s*&&\s*(?:[^;|&]+&&\s*)*(?:{const}\s+)*{v}=[A-Za-z0-9_./-]*(?:\s+{const})*", s)
        if not m or (board_name if m.group(1) == "board" else fam) in (m.group(2), None):
            return None
        sets.append((n, m.group(2)))
    if top is None or not sets:
        return None
    where = ", ".join(f"{p}:{n}" for n, _ in sets)
    return top, f"{v} set only at {where} under board {'|'.join(sorted({x for _, x in sets}))}, board {board_name}"


def case_body(t, i):
    depth, out, keep = 0, [], i
    for m in CASE_TOK.finditer(t, i):
        if m.group(0) != "esac":
            if depth == 0:
                out.append(t[keep:m.start()])
            depth += 1
        elif depth == 0:
            out.append(t[keep:m.start()])
            return "".join(out)
        else:
            depth -= 1
            keep = m.end() if depth == 0 else keep
    return None


def fam_of(texts):
    for t in texts:
        t = re.sub(r"(?m)(?:^|(?<=\s))#.*", "", t)
        for c in re.finditer(r'\bcase "?\$\{?board\}?"? in\b', t):
            body = case_body(t, c.end())
            if body is None:
                return None
            for arm in body.split(";;"):
                m = re.match(r"\s*\(?([^()]*)\)(.*)", arm, re.S)
                if not m:
                    continue
                pats = [x.strip().strip("\"'") for x in m.group(1).split("|")]
                if any("$" in x for x in pats):
                    return None
                if any(fnmatch.fnmatchcase(board_name, x) for x in pats):
                    vals = re.findall(r"(?<![A-Za-z0-9_$])fam=([^\s;&|)]*)", m.group(2))
                    ok = vals and len(set(vals)) == 1 and re.fullmatch(r"[A-Za-z0-9_]*", vals[0])
                    return vals[0] if ok else None
    return None


def chain():
    return {"g": set(), "dead": None, "true": ("", ()), "tests": True}


def join(a, b, op):
    return b if not a[0] else (f"{a[0]} {op} {b[0]}", a[1] + tuple(w for w in b[1] if w not in a[1]))


def bare(words, at):
    a = 0
    while a < len(words) and ASSIGN.match(at[a][1]):
        a += 1
    return words[a:], at[a:]


def called(words, at, funcs):
    words, at = bare(words, at)
    _, k = sh_command(words, funcs, True)
    if k >= len(words):
        return []
    w, dyn = words[k]
    if dyn:
        names = [] if ASSIGN.match(at[k][1]) else DEFAULT.findall(at[k][1])
    elif w == "trap" and w not in funcs:
        names = [words[k + 1][0]] if k + 1 < len(words) and not words[k + 1][1] else []
    elif w in funcs:
        names = [w]
        for (x, d), (_, s) in zip(words[k + 1:], at[k + 1:]):
            names += DEFAULT.findall(s) if d else [x]
    else:
        names = []
    return [n for n in names if n in funcs]


def states(ents, known, funcs, fctx):
    rows, calls = [], {}
    frames, ch, scope = [], chain(), 0
    for words, at, kw, before, sc, fname, cases in ents:
        if sc != scope:
            scope, ch = sc, chain()
            if sc is None:
                frames = [{"kind": "file", "guard": set(), "dead": None, "fname": None, "cases": 0}]
            else:
                d, g = rows[sc[1]] if sc[1] is not None else (None, set())
                frames = [{"kind": "sub", "guard": set(g), "dead": d, "cases": 0}]
        last = ch
        run = (ch["dead"], set(ch["g"] or ())) if before == "&&" else (None, set())
        if before not in ("&&", "||"):
            ch = chain()
        op = "||" if before == "||" else "&&"
        for x in kw:
            top = frames[-1]
            if x == "if":
                frames.append({"kind": "if", "guard": set(), "dead": None, "taken": None})
            elif x == "then" and top["kind"] == "if":
                top["guard"], top["dead"] = set(last["g"] or ()), top["taken"] or last["dead"]
                if not top["dead"] and last["true"]:
                    top["taken"] = last["true"]
            elif x in ("elif", "else") and top["kind"] == "if":
                top["guard"], top["dead"] = set(), top["taken"]
            elif x in ("while", "until") or x == "do" and not (top["kind"] == "loop" and not top["body"]):
                frames.append({"kind": "loop", "guard": set(), "dead": None, "body": x == "do"})
            elif x == "do":
                top["body"] = True
            elif x == "{":
                d, gd = fctx.get(fname, (None, set()))
                frames.append({"kind": "{", "guard": run[1] | gd, "dead": run[0] or d, "fname": fname,
                               "cases": len(cases)})
            elif (x, top["kind"]) in (("fi", "if"), ("}", "{"), ("done", "loop")):
                frames.pop()
            if x in ("if", "elif", "then", "else", "{", "while", "until", "do"):
                ch, run, op = chain(), (None, set()), "&&"
        dead, guard = run
        for fr in frames:
            dead = dead or fr["dead"]
            guard |= fr["guard"]
        for subj, pats in cases:
            m = re.fullmatch(r"\$\{?([A-Za-z_][A-Za-z0-9_]*)\}?", subj.replace('"', ""))
            k = known(m.group(1)) if m and not dead and pats is not None else None
            if k and not any(fnmatch.fnmatchcase(k[0], x) for x in pats):
                dead = (f"case {subj} in {'|'.join(pats)}", (k[1],))
        rows.append((dead, guard))
        if words and words[0][0] in ("return", "exit") and not words[0][1] and before == "||" and last["tests"] and \
                (frames[-1]["kind"] == "file" or frames[-1].get("fname")) and len(cases) == frames[-1]["cases"]:
            frames[-1]["guard"] |= set(last["g"] or ())
            frames[-1]["dead"] = frames[-1]["dead"] or last["dead"]
        t, ft = tested(words, at, kw), boardtest(words, at, kw, known)
        no, yes = (ft[1] if ft and not ft[0] else None), (ft[1] if ft and ft[0] else None)
        test = bool(t or ft or words and words[0] in (("[", False), ("test", False)))
        if op == "&&":
            ch = {"g": ch["g"] | {t} if ch["g"] is not None and t else ch["g"], "dead": ch["dead"] or no,
                  "true": join(ch["true"], yes, "&&") if ch["true"] and yes else None, "tests": ch["tests"] and test}
        else:
            ch = {"g": None, "dead": join(ch["dead"], no, "||") if ch["dead"] and no else None,
                  "true": ch["true"] or yes, "tests": ch["tests"] and test}
        for f in called(words, at, funcs):
            calls.setdefault(f, []).append((dead, frozenset(guard)))
    return rows, calls


def contexts(ents, known, funcs):
    fctx = {}
    for _ in range(8):
        rows, calls = states(ents, known, funcs, fctx)
        new = {f: (s[0][0] if all(d for d, _ in s) else None, set(frozenset.intersection(*(gd for _, gd in s))))
               for f, s in calls.items()}
        if new == fctx:
            break
        fctx = new
    return rows


def scan(p, body, line, out, late, depth=0, host=(), fam=None):
    funcs, raw, done = set(host), [], set()
    for m in SOURCED.findall(body):
        lib(m, funcs, done)
    if fam is None and board_name:
        fp = real("usr/bin/funeos.sh")
        fam = fam_of([body] + [text(q) for q in sorted(done)] + ([text(fp)] if fp and os.path.isfile(fp) else []))
    seen, bvars = set(), {}

    def known(name):
        if name == "fam":
            return (fam, f"fam {fam}") if fam is not None else None
        if name not in bvars:
            bvars[name] = derived(name, p, body, [text(q) for q in sorted(done)], fam)
        return bvars[name]

    def use(w, n):
        if w in funcs or w in SH_BUILTINS or w in SH_KEYWORDS or w in seen or not NAME.fullmatch(w):
            return
        seen.add(w)
        ok, why = found(w)
        if not ok:
            out.append(f"{p}:{n}: {w}: {why}")

    def shell(words, at, j):
        while j < len(words) and not words[j][1] and words[j][0].startswith("-"):
            o = words[j][0]
            if not o.startswith("--") and "c" in o[1:]:
                if j + 1 < len(words) and words[j + 1][1]:
                    late.append(f"run time, not checked: {p}:{at[j + 1][0]}: sh {o} {first(at[j + 1][1])}")
                elif j + 1 < len(words) and depth < 8:
                    scan(p, words[j + 1][0], at[j + 1][0], out, late, depth + 1, fam=fam)
                return
            j += 1

    cmds = sh_parse(body, funcs, raw, line)
    ents = [(words, *info) for words, info in zip(cmds, raw)]
    for (words, at, kw, before, sc, fname, cases), (dead, guard) in zip(ents, contexts(ents, known, funcs)):
        words, at = bare(words, at)
        wraps, k = sh_command(words, funcs, True)
        if k >= len(words):
            continue
        w, dyn = words[k]
        n = at[k][0]
        b = os.path.basename(w) if w.startswith("/") else w
        q = rooted(words[k], at[k][1])
        if dead and (q or not dyn and NAME.fullmatch(w) and w not in funcs and w not in SH_BUILTINS and
                     w not in SH_KEYWORDS):
            late.append(f"other board, not checked: {p}:{n}: {q or w} ({dead[0]}, {', '.join(dead[1])})")
            continue
        for i in wraps:
            use(words[i][0], at[i][0])
        if q and q in guard:
            late.append(f"guarded, not checked: {p}:{n}: {q}")
        elif dyn and q:
            use(q, n)
        elif dyn:
            late.append(f"run time, not checked: {p}:{n}: {first(at[k][1])}")
        elif b == "busybox" and w not in funcs:
            use(w, n)
            if k + 1 < len(words) and words[k + 1][1]:
                late.append(f"run time, not checked: {p}:{at[k + 1][0]}: {first(' '.join(t for _, t in at[k:]))}")
            elif k + 1 < len(words) and words[k + 1][0] not in applets:
                out.append(f"{p}:{at[k + 1][0]}: busybox {words[k + 1][0]}: no applet of busybox")
            elif k + 1 < len(words) and words[k + 1][0] in SHELLS:
                shell(words, at, k + 2)
        elif w in ("trap", "eval") and w not in funcs:
            a = words[k + 1] if k + 1 < len(words) else None
            if a and not (w == "trap" and not a[1] and a[0] in funcs) and \
                    (a[1] or a[0] not in ("", "-") and not a[0].startswith("-")):
                late.append(f"not read: {p}:{n}: {first(' '.join(t for _, t in at[k:]))}")
        elif w in funcs:
            for j in range(k + 1, len(words) - 1):
                c = os.path.basename(words[j][0])
                o = words[j + 1]
                if c in SHELLS and not words[j][1] and not o[1] and o[0].startswith("-") and "c" in o[0]:
                    late.append(f"not read: {p}:{at[j][0]}: {w} ... {first(' '.join(t for _, t in at[j:]))}")
                    break
        elif "/" in w and not w.startswith("/"):
            late.append(f"not read: {p}:{n}: {w}, a relative path")
        else:
            use(w, n)
            if b in SHELLS:
                shell(words, at, k + 1)
    for q in done:
        hosts.setdefault(os.path.relpath(q, root), set()).update(funcs)


with open(given, "rb") as f:
    d = f.read()
if d[:4] == b"\x7fELF":
    applets = applet_table(d)
    if applets is None:
        sys.exit(f"shcmds: no applet table in {given}")
else:
    applets = set()
    for s in d.decode(errors="replace").split("\n"):
        if re.fullmatch(r"/?[A-Za-z0-9_.+\[\]/-]+", s.strip()):
            applets.add(os.path.basename(s.strip()))
bf = real("etc/funeos/board")
board_name = (text(bf).split() or [""])[0] if bf and os.path.isfile(bf) else ""
scripts = []
for base, dirs, files in os.walk(root):
    dirs.sort()
    for n in sorted(files):
        q = os.path.join(base, n)
        if os.path.islink(q) or not os.path.isfile(q):
            continue
        with open(q, "rb") as f:
            if re.match(rb"#!/bin/sh(?:\s|$)", f.readline(64)):
                scripts.append(os.path.relpath(q, root))
bad, late, kept, read, hosts = [], [], 0, 0, {}
top = os.path.realpath(stock) if stock else None
for p in scripts:
    if as_found(p):
        late.append(f"stock as found, not checked: {p}")
        kept += 1
        continue
    scan(p, text(os.path.join(root, p)), 1, bad, late)
    read += 1
for p in sorted(set(hosts) - set(scripts)):
    if as_found(p):
        late.append(f"stock as found, not checked: {p}")
        kept += 1
        continue
    scan(p, text(os.path.join(root, p)), 1, bad, late, host=hosts[p])
    read += 1
rows, traits = 0, {}
if board:
    def trait(k):
        if k not in traits:
            r = subprocess.run([os.path.join(repo, "build/lib/trait.sh"), board, k], capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit(f"shcmds: {board}: {k} not read: {r.stderr.strip() or r.stdout.strip()}")
            traits[k] = r.stdout.strip().strip('"')
        return traits[k]

    def holds(c):
        k, op, v = re.fullmatch(r"(k[A-Za-z0-9_]+)(!?=)(.*)", c).groups()
        return (trait(k) == v) == (op == "=")

    with open(os.path.join(repo, "build/lib/playercmds.txt")) as f:
        for row in f:
            c = row.split()
            if not c:
                continue
            if len(c) != 3 or not WHEN.fullmatch(c[1]) or ":" in c[2]:
                sys.exit(f"shcmds: build/lib/playercmds.txt: bad row \"{' '.join(c)}\", want COMMAND"
                         " all|-|kTRAIT=VALUE|kTRAIT!=VALUE[|...] FILE")
            if c[1] == "-" or c[1] != "all" and not any(holds(x) for x in c[1].split("|")):
                continue
            rows += 1
            ok, why = found(c[0])
            if not ok:
                bad.append(f"build/lib/playercmds.txt: {c[0]} ({c[2]}): {why}")
for s in late:
    print(f"shcmds: {s}")
if bad:
    print("shcmds: shell scripts or the player run commands the image does not have:")
    for b in bad:
        print(f"  {b}")
    sys.exit(1)
print(f"shcmds: {read} shell scripts and sourced files and {rows} player commands{f' of {board}' if board else ''}"
      f" run only builtins, their own functions and files of the image, busybox links among them named in the"
      f" {len(applets)} applets; {kept} stock files as found and {len(late) - kept} guarded, other board, run time"
      " or unread commands listed")
