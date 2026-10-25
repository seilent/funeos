import argparse
import bisect
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time

MK = ["make", "ARCH=mips", "CROSS_COMPILE=mips-linux-gnu-", "HOSTCC=gcc -fcommon"]
ROOTS = ["include", "arch/mips/include"]
ANCHOR = ("struct task_struct", "files", 688)
TAG = re.compile(r"\b(struct|union|enum)\s+([A-Za-z_]\w*)")
WORD = re.compile(r"\b[A-Za-z_]\w*\b")


def say(msg):
    print(f"abi: {msg}", flush=True)


def fail(msg):
    print(f"abi: FAIL {msg}", flush=True)
    sys.exit(1)


def strip(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    text = re.sub(r"\\\n", " ", text)
    return "\n".join("" if line.lstrip().startswith("#") else line for line in text.split("\n"))


def headers(tree):
    for root in ROOTS:
        base = os.path.join(tree, root)
        for d, dirs, files in os.walk(base):
            dirs[:] = sorted(x for x in dirs if not (d == base and x in ("uapi", "generated")))
            for f in sorted(files):
                if f.endswith(".h"):
                    p = os.path.join(d, f)
                    yield os.path.relpath(p, base), p


def match(text, i, o, c):
    depth = 0
    for j in range(i, len(text)):
        if text[j] == o:
            depth += 1
        elif text[j] == c:
            depth -= 1
            if depth == 0:
                return j
    return -1


def statement(text, start):
    i = start
    while i > 0 and text[i - 1] not in ";{}":
        i -= 1
    return i


def typedefs(texts):
    out = {}
    for text in texts:
        for m in re.finditer(r"\btypedef\s+(struct|union|enum)\s+(\w+)?\s*", text):
            j = m.end()
            if j < len(text) and text[j] == "{":
                j = match(text, j, "{", "}") + 1
                if j <= 0:
                    continue
            n = re.match(r"\s*(\w+)\s*;", text[j:])
            if n and m.group(2):
                out.setdefault(n.group(1), f"{m.group(1)} {m.group(2)}")
            elif n and text[m.end():m.end() + 1] == "{":
                out.setdefault(n.group(1), f"typedef {n.group(1)}")
    return out


ATTR = re.compile(r"\b__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)|\b__\w+\s*\([^()]*\)")


DEPTH = {}


def depth(text, pos):
    if id(text) not in DEPTH:
        marks, d = [], 0
        for m in re.finditer(r"[{}]", text):
            d += 1 if m.group() == "{" else -1
            marks.append((m.start(), d))
        DEPTH[id(text)] = ([x for x, _ in marks], [y for _, y in marks])
    pos_list, depths = DEPTH[id(text)]
    i = bisect.bisect_left(pos_list, pos)
    return depths[i - 1] if i else 0


def declaration(text, sym):
    for m in re.finditer(r"(?<![\w.>])" + re.escape(sym) + r"\b", text):
        if depth(text, m.start()):
            continue
        s = statement(text, m.start())
        head = ATTR.sub(" ", text[s:m.start()])
        rest = text[m.end():]
        if head.rstrip().endswith("(*") and re.match(r"\s*\)\s*\(", rest) and "extern" in head.split():
            return text[s:m.end() + rest.index(";") + 1]
        if re.search(r"\b(return|if|while|for|switch|sizeof)\b|[=(,&]", head) or "static" in head.split():
            continue
        if not WORD.search(head):
            continue
        r = rest.lstrip()
        if r.startswith("("):
            k = m.end() + (len(rest) - len(r))
            e = match(text, k, "(", ")")
            if e < 0:
                continue
            tail = text[e + 1:]
            stop = min([x for x in (tail.find(";"), tail.find("{")) if x >= 0] or [-1])
            if stop < 0 or tail[stop] != ";":
                continue
            return text[s:e + 1 + stop + 1]
        if "extern" in head.split() and re.match(r"(\[[^\]]*\])*\s*;", r):
            return text[s:m.end() + len(rest) - len(r) + r.index(";") + 1]
    return None


def types(decl, tdefs):
    found = {f"{k} {n}" for k, n in TAG.findall(decl)}
    for w in WORD.findall(decl):
        if w in tdefs:
            found.add(tdefs[w])
    return sorted(found)


def generate(tree, needs):
    syms = set()
    for f in needs:
        syms |= {line.strip() for line in open(f) if line.strip()}
    texts = {}
    for name, p in headers(tree):
        texts[name] = strip(open(p, errors="replace").read())
    tdefs = typedefs(texts.values())
    words = {}
    for name, text in texts.items():
        for w in set(WORD.findall(text)):
            words.setdefault(w, []).append(name)
    rows = []
    for sym in sorted(syms):
        hit = None
        for name in sorted(words.get(sym, []), key=lambda h: h.startswith("asm-generic/")):
            d = declaration(texts[name], sym)
            if d:
                hit = (name, d)
                break
        if hit:
            rows.append((sym, hit[0], ",".join(t.replace(" ", ":") for t in types(hit[1], tdefs)) or "-"))
        else:
            rows.append((sym, "none", "-"))
    return rows, tdefs


def write_list(path, rows):
    with open(path, "w") as f:
        for r in rows:
            f.write("\t".join(r) + "\n")


def run(cmd, cwd, log):
    with open(log, "a") as f:
        f.write("$ " + " ".join(cmd) + "\n")
        f.flush()
        r = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode:
        fail(f"{' '.join(cmd)} in {cwd} exited {r.returncode}, log {log}")


def scratch(name, src, patches, config, jobs, out):
    d = os.path.join(out, name)
    t = os.path.join(d, "tree")
    h = hashlib.sha256()
    for p in patches:
        h.update(open(p, "rb").read())
    h.update(open(config, "rb").read())
    key = h.hexdigest()
    ok = os.path.join(d, ".ok")
    if os.path.exists(ok) and open(ok).read().strip() == key:
        say(f"scratch {name} kept ({key[:12]})")
        return t
    say(f"scratch {name}: copy, {len(patches)} patches, olddefconfig, modules_prepare")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    log = os.path.join(d, "prepare.log")
    run(["rsync", "-a", src.rstrip("/") + "/", t + "/"], d, log)
    for p in patches:
        with open(p) as f:
            r = subprocess.run(["patch", "-p1", "-s"], cwd=t, stdin=f)
        if r.returncode:
            fail(f"patch {os.path.basename(p)} on scratch {name}")
    shutil.copy(config, os.path.join(t, ".config"))
    run(MK + ["olddefconfig"], t, log)
    run(MK + [f"-j{jobs}", "modules_prepare"], t, log)
    open(ok, "w").write(key + "\n")
    return t


GROUPS = ["linux/", "asm/", "asm-generic/", "net/", "sound/"]


def order(h):
    g = next((i for i, p in enumerate(GROUPS) if h.startswith(p)), len(GROUPS))
    return (g, h not in ("sound/core.h", "sound/pcm.h", "sound/soc.h"), h)


def probe_source(rows):
    hs = sorted({h for _, h, _ in rows if h != "none"}, key=order)
    ts = sorted({t for _, _, ts in rows if ts != "-" for t in ts.split(",")})
    lines = ["#include <linux/kernel.h>", "#include <linux/module.h>"]
    lines += [f"#include <{h}>" for h in hs]
    for i, t in enumerate(ts):
        kind, name = t.split(":")
        lines.append(f"{name if kind == 'typedef' else kind + ' ' + name} *funeos_abi_{i};")
    lines.append('MODULE_LICENSE("GPL");')
    return "\n".join(lines) + "\n", [t.replace(":", " ") for t in ts]


def build_probe(tree, d, source, log):
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    open(os.path.join(d, "probe.c"), "w").write(source)
    open(os.path.join(d, "Kbuild"), "w").write("obj-m := probe.o\nccflags-y := -g -fno-eliminate-unused-debug-types\n")
    run(MK + [f"M={d}", "modules"], tree, log)
    cmd = open(os.path.join(d, ".probe.o.cmd")).readline().split(":=", 1)[1].strip()
    cmd = re.sub(r"-Wp,-MD,\S+", "", cmd).replace("$(pound)", "#").replace("$$", "$")
    cmd = re.sub(r"\s-c\s+-o\s+\S+", f" -E -dM -o {d}/probe.macros", cmd)
    r = subprocess.run(["sh", "-c", cmd], cwd=tree)
    if r.returncode:
        fail(f"macro dump of the probe in {tree}")
    p = subprocess.run(["pahole", os.path.join(d, "probe.o")], capture_output=True, text=True)
    if p.returncode:
        fail(f"pahole on {d}/probe.o: {p.stderr.strip()}")
    open(os.path.join(d, "pahole.txt"), "w").write(p.stdout)
    e = subprocess.run(["readelf", "--debug-dump=info", os.path.join(d, "probe.o")], capture_output=True, text=True)
    if e.returncode:
        fail(f"readelf on {d}/probe.o")
    lay = layouts(p.stdout)
    lay.update(typedef_layouts(e.stdout))
    en = enums(e.stdout)
    en.update(typedef_enums(e.stdout))
    return lay, en, macros(os.path.join(d, "probe.macros"))


def layouts(text):
    out = {}
    cur = None
    depth = 0
    for line in text.split("\n"):
        m = re.match(r"^(?:typedef )?(struct|union) (\w+ )?\{", line)
        if m and depth == 0:
            cur = f"{m.group(1)} {m.group(2).strip()}" if m.group(2) else "anonymous"
            out[cur] = {"size": None, "members": []}
            depth = 1
            continue
        if cur is None:
            continue
        if line.startswith("}"):
            t = re.match(r"^\}\s*(\w+)\s*;", line)
            if cur == "anonymous":
                body = out.pop(cur)
                if t:
                    out[f"typedef {t.group(1)}"] = body
            depth = 0
            cur = None
            continue
        if re.search(r"\{\s*(/\*.*)?$", line):
            depth += 1
        if re.match(r"^\s*\}", line):
            depth -= 1
        s = re.search(r"/\* size: (\d+)", line)
        if s:
            out[cur]["size"] = int(s.group(1))
            continue
        mm = re.match(r"^\s*(.*?)\s*/\*\s*(\d+)(?::\s*(\d+))?\s+(\d+)\s*\*/", line)
        if mm and mm.group(1).rstrip().endswith(";"):
            decl = mm.group(1).rstrip()[:-1]
            name = re.findall(r"(\w+)\s*(?:\[[^\]]*\])*\s*(?::\s*\d+)?\s*$", decl)
            bits = f":{mm.group(3)}" if mm.group(3) else ""
            out[cur]["members"].append((name[0] if name else decl, f"{mm.group(2)}{bits}", mm.group(4)))
    return out


def dies(text):
    out, stack = {}, {}
    cur = None
    for line in text.split("\n"):
        m = re.match(r"\s*<(\d+)><([0-9a-f]+)>: Abbrev Number: \d+ \((DW_TAG_\w+)\)", line)
        if m:
            lv, off = int(m.group(1)), int(m.group(2), 16)
            cur = {"tag": m.group(3), "attrs": {}, "children": []}
            out[off] = cur
            if lv - 1 in stack:
                stack[lv - 1]["children"].append(cur)
            stack[lv] = cur
            continue
        a = re.match(r"\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s*(.*)$", line)
        if a and cur is not None:
            cur["attrs"][a.group(1)] = a.group(2).strip()
    return out


def name_of(die):
    v = die["attrs"].get("DW_AT_name", "")
    return re.sub(r"^\(indirect string, offset: 0x[0-9a-f]+\):\s*", "", v)


def typedef_layouts(text):
    d = dies(text)
    out = {}
    for die in d.values():
        if die["tag"] != "DW_TAG_typedef" or "DW_AT_type" not in die["attrs"]:
            continue
        ref = re.match(r"<0x([0-9a-f]+)>", die["attrs"]["DW_AT_type"])
        t = d.get(int(ref.group(1), 16)) if ref else None
        if not t or t["tag"] not in ("DW_TAG_structure_type", "DW_TAG_union_type") or name_of(t):
            continue
        if "DW_AT_declaration" in t["attrs"]:
            continue
        members = []
        for c in t["children"]:
            if c["tag"] != "DW_TAG_member":
                continue
            loc = c["attrs"].get("DW_AT_data_member_location", "0")
            m = re.search(r"DW_OP_plus_uconst: (\d+)", loc) or re.match(r"(\d+)", loc)
            bit = c["attrs"].get("DW_AT_bit_offset") or c["attrs"].get("DW_AT_data_bit_offset")
            members.append((name_of(c) or "(anonymous)", (m.group(1) if m else loc) + (f":{bit}" if bit else ""),
                            c["attrs"].get("DW_AT_byte_size", "-")))
        size = re.match(r"(\d+)", t["attrs"].get("DW_AT_byte_size", ""))
        out[f"typedef {name_of(die)}"] = {"size": int(size.group(1)) if size else None, "members": members}
    return out


def typedef_enums(text):
    d = dies(text)
    out = {}
    for die in d.values():
        if die["tag"] != "DW_TAG_typedef" or "DW_AT_type" not in die["attrs"]:
            continue
        ref = re.match(r"<0x([0-9a-f]+)>", die["attrs"]["DW_AT_type"])
        t = d.get(int(ref.group(1), 16)) if ref else None
        if not t or t["tag"] != "DW_TAG_enumeration_type" or name_of(t) or "DW_AT_declaration" in t["attrs"]:
            continue
        items = []
        for c in t["children"]:
            if c["tag"] != "DW_TAG_enumerator":
                continue
            v = re.match(r"(-?\d+)", c["attrs"].get("DW_AT_const_value", ""))
            items.append((name_of(c), int(v.group(1)) if v else None))
        if items:
            out[f"typedef {name_of(die)}"] = items
    return out


def enums(text):
    out = {}
    cur = None
    level = None
    pending = None
    for line in text.split("\n"):
        m = re.match(r"\s*<(\d+)><[0-9a-f]+>: Abbrev Number: \d+ \((DW_TAG_\w+)\)", line)
        if m:
            lv = int(m.group(1))
            if cur is not None and lv <= level:
                cur = None
            if m.group(2) == "DW_TAG_enumeration_type":
                cur, level, pending = "", lv, "enum"
            elif m.group(2) == "DW_TAG_enumerator" and cur is not None:
                pending = "item"
            else:
                pending = None
            continue
        if cur is None or pending is None:
            continue
        n = re.search(r"DW_AT_name\s*:\s*(?:\(indirect string, offset: 0x[0-9a-f]+\):\s*)?(\S+)", line)
        v = re.search(r"DW_AT_const_value\s*:\s*(-?\d+)", line)
        if pending == "enum" and n:
            cur = f"enum {n.group(1)}"
            out.setdefault(cur, [])
        elif pending == "item" and n:
            if cur == "":
                cur = f"enum (anonymous {n.group(1)})"
            out.setdefault(cur, []).append([n.group(1), None])
        elif pending == "item" and v and out.get(cur):
            out[cur][-1][1] = int(v.group(1))
    return {k: [tuple(x) for x in v] for k, v in out.items() if v}


def macros(path):
    out = {}
    for line in open(path, errors="replace"):
        m = re.match(r"#define (\S+)(?: (.*))?$", line.rstrip("\n"))
        if m and not m.group(1).startswith(("CONFIG_", "__KBUILD")):
            out[m.group(1)] = m.group(2) or ""
    return out


def differences(a, b):
    la, ea, ma = a
    lb, eb, mb = b
    lay_a, lay_b = la, lb
    out = []
    for t in sorted(set(ea) | set(eb)):
        if (t in ea) != (t in eb):
            out.append(f"{t} defined {t in ea} {t in eb}")
        elif ea[t] != eb[t]:
            xa, xb = dict(ea[t]), dict(eb[t])
            n = len(out)
            for k in sorted(set(xa) | set(xb)):
                if xa.get(k) != xb.get(k):
                    out.append(f"{t} {k} {xa.get(k, '-')} {xb.get(k, '-')}")
            if len(out) == n:
                out.append(f"{t} members differ")
    for t in sorted(set(lay_a) | set(lay_b)):
        if (t in lay_a) != (t in lay_b):
            out.append(f"{t} defined {t in lay_a} {t in lay_b}")
            continue
        if lay_a[t]["size"] != lay_b[t]["size"]:
            out.append(f"{t} size {lay_a[t]['size']} {lay_b[t]['size']}")
        if lay_a[t]["members"] != lay_b[t]["members"]:
            xa = {m[0]: m[1:] for m in lay_a[t]["members"]}
            xb = {m[0]: m[1:] for m in lay_b[t]["members"]}
            n = len(out)
            for k in sorted(set(xa) | set(xb)):
                if xa.get(k) != xb.get(k):
                    out.append(f"{t} {k} {'/'.join(xa.get(k, ('-',)))} {'/'.join(xb.get(k, ('-',)))}")
            if len(out) == n:
                out.append(f"{t} members differ")
    for k in sorted(set(ma) | set(mb)):
        if ma.get(k) != mb.get(k):
            out.append(f"macro {k} {ma.get(k, '-')!r} {mb.get(k, '-')!r}")
    return out


def anchor(lay, side):
    t, m, want = ANCHOR
    have = [x[1] for x in lay.get(t, {}).get("members", []) if x[0] == m]
    if have != [str(want)]:
        return f"anchor {t}.{m} is {have or 'missing'} in {side}, want {want}"
    return None


def allowed(path):
    out = {}
    for n, line in enumerate(open(path)):
        if not line.strip():
            continue
        f = line.rstrip("\n").split("\t")
        if len(f) != 3 or not f[0].strip() or not f[1].strip() or not f[2].strip():
            fail(f"{path} line {n + 1}: want difference, source, reason")
        if f[0] in out:
            fail(f"{path} line {n + 1}: {f[0]} listed twice")
        out[f[0]] = (f[1], f[2])
    return out


def listed_file(path):
    return [line.rstrip("\n") for line in open(path) if line.strip()] if os.path.exists(path) else []


def patch_list(kernel):
    pk = os.path.join(kernel, "patches")
    names = sorted(p for p in os.listdir(pk) if p.endswith(".patch"))
    return [os.path.join(pk, p) for p in names if p.startswith("0")] + \
        [os.path.join(pk, p) for p in names if p.startswith("v1-")]


def cmd_check(o):
    t0 = time.time()
    out = os.path.join(o.out, "abi")
    os.makedirs(out, exist_ok=True)
    rows, _ = generate(o.tree, o.need)
    gen = os.path.join(out, "headers.txt")
    write_list(gen, rows)
    want = os.path.join(o.kernel, "abi", "headers.txt")
    late = []
    if not os.path.exists(want) or open(want).read() != open(gen).read():
        subprocess.run(["diff", want if os.path.exists(want) else "/dev/null", gen])
        late.append(f"the vendor symbol list {gen} differs from kernel/abi/headers.txt")
    none = sum(1 for r in rows if r[1] == "none")
    say(f"{len(rows)} vendor symbols, {len(rows) - none} declared in {len({r[1] for r in rows if r[1] != 'none'})} headers, {none} with no declaration (reviewed in kernel/abi/headers.txt)")
    source, listed = probe_source(rows)
    pk = os.path.join(o.kernel, "patches")
    ta = scratch("a", o.sdk, [os.path.join(pk, "v1-kbuild-pound.patch")], os.path.join(o.out, "config-parity"), o.jobs, out)
    tb = scratch("b", o.sdk, patch_list(o.kernel), os.path.join(o.out, "config"), o.jobs, out)
    log = os.path.join(out, "probe.log")
    open(log, "w").close()
    a = build_probe(ta, os.path.join(out, "probe-a"), source, log)
    b = build_probe(tb, os.path.join(out, "probe-b"), source, log)
    lay_a, lay_b = a[0], b[0]
    late += [x for x in (anchor(lay_a, "A (SDK, config-parity)"), anchor(lay_b, "B (patched, config)")) if x]
    undefined = sorted(t for t in listed if not any(t in d for d in (lay_a, lay_b, a[1], b[1])))
    open(os.path.join(out, "opaque.txt"), "w").write("".join(t + "\n" for t in undefined))
    opaque = listed_file(os.path.join(o.kernel, "abi", "opaque.txt"))
    if undefined != opaque:
        subprocess.run(["diff", os.path.join(o.kernel, "abi", "opaque.txt"), os.path.join(out, "opaque.txt")])
        late.append(f"the listed types no probe defines ({len(undefined)}) differ from kernel/abi/opaque.txt ({len(opaque)})")
    allow_path = os.path.join(o.kernel, "abi", "allow.txt")
    allow = allowed(allow_path) if os.path.exists(allow_path) else {}
    diffs = differences(a, b)
    open(os.path.join(out, "diff.txt"), "w").write("".join(x + "\n" for x in diffs))
    left = [x for x in diffs if x not in allow]
    stale = [x for x in allow if x not in diffs]
    types = len(set(lay_a) | set(lay_b) | set(a[1]) | set(b[1]))
    say(f"anchor {ANCHOR[0]}.{ANCHOR[1]} {'FAILED' if any(x.startswith('anchor') for x in late) else str(ANCHOR[2]) + ' in A and B'}; {len(listed)} listed types, {len(listed) - len(undefined)} defined, {len(undefined)} opaque; {types} types and {len(set(a[2]) | set(b[2]))} macros compared")
    by = {}
    for x in diffs:
        if x in allow:
            by[allow[x][0]] = by.get(allow[x][0], 0) + 1
        else:
            say(f"DIFF {x}")
    if by:
        say("allowed " + ", ".join(f"{n} ({k})" for k, n in sorted(by.items())))
    for x in stale:
        say(f"STALE allow entry: {x}")
    if left or stale:
        late.append(f"{len(left)} differences not in kernel/abi/allow.txt, {len(stale)} allow entries with no difference")
    if late:
        fail("; ".join(late))
    with open(os.path.join(out, "report.txt"), "w") as f:
        f.write(f"symbols {len(rows)} none {none}\n")
        f.write(f"listed {len(listed)} opaque {len(undefined)}\n")
        f.write(f"compared types {types} macros {len(set(a[2]) | set(b[2]))}\n")
        f.write(f"anchor {ANCHOR[2]}\n")
        f.write(f"allowed {len(diffs)}\n")
        f.write(f"time {time.time() - t0:.0f} s\n")
    say(f"ok, {len(diffs)} differences, all in kernel/abi/allow.txt, {time.time() - t0:.0f} s")


NEGATIVES = [
    ("CONFIG_DETECT_HUNG_TASK=y", "config", None, "struct task_struct files 688/4 692/4"),
    ("CONFIG_DEBUG_MUTEXES=y", "config", None, "struct mutex size 12 20"),
    ("CONFIG_NETWORK_SECMARK=y", "config", None, "struct sk_buff size 168 176"),
    ("a struct snd_pcm_runtime member", "edit",
     ("include/sound/pcm.h", "struct snd_pcm_runtime {", "struct snd_pcm_runtime {\n\tint funeos_abi_extra;"),
     "struct snd_pcm_runtime funeos_abi_extra - 0/4"),
    ("SNDRV_PCM_RATE_384000 moved", "edit",
     ("include/sound/pcm.h", "#define SNDRV_PCM_RATE_384000\t\t(1<<14)", "#define SNDRV_PCM_RATE_384000\t\t(1<<17)"),
     "macro SNDRV_PCM_RATE_384000 '(1<<14)' '(1<<17)'"),
    ("DMA_NONE renumbered", "edit",
     ("include/linux/dma-direction.h", "DMA_NONE = 3,", "DMA_NONE = 4,"),
     "enum dma_data_direction DMA_NONE 3 4"),
]


def cmd_negatives(o):
    out = os.path.join(o.out, "abi")
    rows = [tuple(line.rstrip("\n").split("\t")) for line in open(os.path.join(out, "headers.txt"))]
    source, _ = probe_source(rows)
    log = os.path.join(out, "negatives-build.log")
    open(log, "w").close()
    a = build_probe(os.path.join(out, "a", "tree"), os.path.join(out, "probe-a"), source, log)
    allow = allowed(os.path.join(o.kernel, "abi", "allow.txt"))
    n = os.path.join(out, "n")
    tn = os.path.join(n, "tree")
    shutil.rmtree(n, ignore_errors=True)
    os.makedirs(n)
    run(["rsync", "-a", os.path.join(out, "b", "tree") + "/", tn + "/"], n, log)
    config = open(os.path.join(o.out, "config")).read()
    saved = {}
    caught = 0
    for what, kind, edit, expect in NEGATIVES:
        open(os.path.join(tn, ".config"), "w").write(config)
        for path, text in saved.items():
            open(path, "w").write(text)
        if kind == "config":
            opt = what.split("=")[0]
            text = re.sub(rf"^# {opt} is not set\n|^{opt}=.*\n", "", config, flags=re.M) + what + "\n"
            open(os.path.join(tn, ".config"), "w").write(text)
        else:
            path = os.path.join(tn, edit[0])
            saved.setdefault(path, open(path).read())
            edited = saved[path].replace(edit[1], edit[2], 1)
            if edited == saved[path]:
                fail(f"negative {what}: no '{edit[1]}' in {edit[0]}")
            open(path, "w").write(edited)
        run(MK + ["olddefconfig"], tn, log)
        if kind == "config" and what + "\n" not in open(os.path.join(tn, ".config")).read():
            fail(f"negative {what} did not stick in the scratch config")
        run(MK + [f"-j{o.jobs}", "modules_prepare"], tn, log)
        b = build_probe(tn, os.path.join(out, "probe-n"), source, log)
        left = [x for x in differences(a, b) if x not in allow]
        hit = expect in left
        caught += hit
        say(f"negative {what}: {'fails on' if hit else 'MISSED'} '{expect}', {len(left)} differences not allowed")
        for x in ([] if hit else left[:8]):
            say(f"  {x}")
    shutil.rmtree(n, ignore_errors=True)
    if caught != len(NEGATIVES):
        fail(f"{len(NEGATIVES) - caught} negatives did not fail on their expected difference")
    say(f"negatives ok, {caught} of {len(NEGATIVES)} fail on their expected difference")


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check")
    c.add_argument("--kernel", required=True)
    c.add_argument("--out", required=True)
    c.add_argument("--sdk", required=True)
    c.add_argument("--tree", required=True)
    c.add_argument("--jobs", required=True)
    c.add_argument("--need", action="append", required=True)
    n = sub.add_parser("negatives")
    n.add_argument("--kernel", required=True)
    n.add_argument("--out", required=True)
    n.add_argument("--jobs", required=True)
    o = ap.parse_args()
    {"check": cmd_check, "negatives": cmd_negatives}[o.cmd](o)


main()
