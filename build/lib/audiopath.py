import hashlib
import os
import re
import struct
import sys
import tarfile

board, root, overlay_file, stock, *reports = sys.argv[1:]
repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
cache = os.environ.get("FUNEOS_CACHE") or os.path.join(os.path.expanduser("~"), ".cache", "funeos")
BOARDS = ("v1", "r1", "ap80")
WINDOW = 64
DISTINCT = 8
DROPPED = {".modinfo", "__ksymtab_strings", ".strtab", ".dynstr", ".symtab"}
STOCK_OK = {("v1", "lib/firmware/hbc3000.fw", "39b2664980a1cf0459ed3cce8c825db7")}
SHF_EXECINSTR = 4
SHT_NOBITS = 8
bad = []
notes = []


def elf(data):
    if data[:4] != b"\x7fELF" or data[4] not in (1, 2) or data[5] not in (1, 2):
        return None
    e = "<" if data[5] == 1 else ">"
    try:
        if data[4] == 1:
            etype, = struct.unpack_from(e + "H", data, 16)
            phoff, shoff = struct.unpack_from(e + "II", data, 28)
            phsz, phn, shsz, shn, shstr = struct.unpack_from(e + "HHHHH", data, 42)
            ph = [struct.unpack_from(e + "8I", data, phoff + i * phsz) for i in range(phn)]
            ph = [(t, o, va, fs) for t, o, va, pa, fs, ms, fl, al in ph]
            sh = [struct.unpack_from(e + "10I", data, shoff + i * shsz) for i in range(shn)]
            sh = [(n, t, fl, o, sz, lk, es) for n, t, fl, a, o, sz, lk, inf, al, es in sh]
            dyn = e + "iI"
        else:
            etype, = struct.unpack_from(e + "H", data, 16)
            phoff, shoff = struct.unpack_from(e + "QQ", data, 32)
            phsz, phn, shsz, shn, shstr = struct.unpack_from(e + "HHHHH", data, 54)
            ph = [struct.unpack_from(e + "IIQQQQQQ", data, phoff + i * phsz) for i in range(phn)]
            ph = [(t, o, va, fs) for t, fl, o, va, pa, fs, ms, al in ph]
            sh = [struct.unpack_from(e + "IIQQQQIIQQ", data, shoff + i * shsz) for i in range(shn)]
            sh = [(n, t, fl, o, sz, lk, es) for n, t, fl, a, o, sz, lk, inf, al, es in sh]
            dyn = e + "qQ"
    except struct.error:
        return {"type": None, "bad": True, "sections": [], "interp": False, "needed": []}

    def cstr(o):
        end = data.find(b"\0", o)
        return data[o:end if end >= 0 else len(data)].decode("latin-1")

    names = sh[shstr][3] if shstr < len(sh) else None
    sections = [{"name": cstr(names + n) if names is not None else "", "type": t, "flags": fl, "off": o, "size": sz,
                 "link": lk, "entsize": es} for n, t, fl, o, sz, lk, es in sh]
    interp = any(t == 3 for t, o, va, fs in ph)
    needed = []
    for t, o, va, fs in ph:
        if t != 2:
            continue
        step = struct.calcsize(dyn)
        ents = [struct.unpack_from(dyn, data, o + i) for i in range(0, fs - step + 1, step)]
        offs = [v for k, v in ents if k == 1]
        strtab = next((v for k, v in ents if k == 5), None)
        base = next((lo + strtab - lva for lt, lo, lva, lfs in ph if lt == 1 and strtab is not None and
                     lva <= strtab < lva + lfs), None)
        if offs and base is None:
            needed.append("?")
        elif offs:
            needed += [cstr(base + v) for v in offs]
    return {"type": etype, "bad": False, "endian": e, "class": data[4], "sections": sections, "interp": interp,
            "needed": needed}


def symbols(data, e):
    out = []
    for s in e["sections"]:
        if s["type"] != 2:
            continue
        strtab = e["sections"][s["link"]]["off"]
        fmt = e["endian"] + ("IIIBBH" if e["class"] == 1 else "IBBHQQ")
        for o in range(s["off"], s["off"] + s["size"], s["entsize"]):
            v = struct.unpack_from(fmt, data, o)
            name, value, size, shndx = (v[0], v[1], v[2], v[5]) if e["class"] == 1 else (v[0], v[4], v[5], v[3])
            if size and 0 < shndx < len(e["sections"]):
                end = data.find(b"\0", strtab + name)
                out.append((e["sections"][shndx]["name"], value, size, data[strtab + name:end].decode("latin-1")))
    return out


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def md5(b):
    return hashlib.md5(b).hexdigest()


def table(name):
    rows = []
    with open(os.path.join(repo, "build", "lib", name)) as f:
        for n, line in enumerate(f, 1):
            if line.strip():
                rows.append((n, line.rstrip("\n")))
    return rows


paths, trees, sources, devs, stocks, pins = [], [], [], {}, {}, []
for n, line in table("audio-path.txt"):
    c = line.split()
    if c[0] == "pin" and len(c) == 4:
        pins.append((c[1], c[2], c[3]))
    elif c[0] == "source" and len(c) == 3 and c[1] in BOARDS:
        if c[1] == board:
            sources.append(c[2])
    elif c[0] in BOARDS and (len(c) == 2 or len(c) == 4 and c[2] == "dev" or
                             len(c) == 4 and c[2] == "stock" and (c[0], c[1], c[3]) in STOCK_OK):
        if c[0] != board:
            continue
        (trees if c[1].endswith("/") else paths).append(c[1])
        if len(c) == 4:
            (devs if c[2] == "dev" else stocks)[c[1]] = c[3]
    else:
        stock_rows = ", ".join(f"{b} {p} stock {m}" for b, p, m in sorted(STOCK_OK))
        sys.exit(f"audiopath: build/lib/audio-path.txt:{n}: want BOARD PATH, BOARD PATH dev MD5, {stock_rows},"
                 f" source BOARD PATH or pin PREFIX TARBALL MEMBER")
if not paths:
    sys.exit(f"audiopath: build/lib/audio-path.txt lists no audio path for {board}")

stock_sha = {}
for n, line in table("stock.sha256"):
    h, where, p = line.split(" ", 2)
    stock_sha.setdefault(h, []).append(f"{where}:{p}")
libs = {(p.split(":", 1)[1], h) for h, ps in stock_sha.items() for p in ps
        if re.match(r"lib(asound|atopology)\.so", os.path.basename(p))}

allow = []
for n, line in table("stock-allow.txt"):
    c = line.split("\t")
    if len(c) != 5 or c[0] not in ("hardware fact", "interface names"):
        sys.exit(f"audiopath: build/lib/stock-allow.txt:{n}: want kind TAB source TAB where TAB file TAB what")
    allow.append({"n": n, "kind": c[0], "src": c[1], "where": c[2], "file": c[3], "used": 0})

with open(os.path.join(repo, "player", "bt", "build.sh")) as f:
    pinned = dict(re.findall(r'"([^ "]+\.tar\.[a-z0-9]+) https?://\S+ ([0-9a-f]{64})"', f.read()))
members = {}


def upstream(p, h):
    for prefix, tarname, member in pins:
        if not p.startswith(prefix):
            continue
        if tarname not in pinned:
            sys.exit(f"audiopath: build/lib/audio-path.txt pins {tarname}, player/bt/build.sh pins no such source")
        if tarname not in members:
            t = os.path.join(cache, tarname)
            if not os.path.isfile(t) or sha256(open(t, "rb").read()) != pinned[tarname]:
                sys.exit(f"audiopath: no {t} with the sha256 {pinned[tarname]} player/bt/build.sh pins")
            with tarfile.open(t) as tf:
                members[tarname] = {m.name: sha256(tf.extractfile(m).read()) for m in tf if m.isfile()}
        m = member + p[len(prefix):]
        if members[tarname].get(m) == h:
            return f"{tarname} {m} (pin {pinned[tarname][:8]})"
    return None


overlay = set()
with open(overlay_file) as f:
    for line in f:
        c = line.split()
        if len(c) == 4 and c[1] == "f":
            overlay.add(c[0][2:])

built = {}
for r in reports:
    with open(r) as f:
        for line in f:
            c = line.split()
            if len(c) >= 3 and c[0] in ("module", "dev"):
                built.setdefault(c[1], set()).add(c[2])

data_idx, full_idx = {}, {}
src_syms = {}
for p in sources:
    q = os.path.join(stock, p)
    if not os.path.isfile(q):
        sys.exit(f"audiopath: no stock {p} in {stock}")
    with open(q, "rb") as f:
        b = f.read()
    e = elf(b)
    if e is None or e["bad"]:
        sys.exit(f"audiopath: stock {p} is not an ELF")
    label = f"{board}:{p}"
    src_syms[label] = symbols(b, e)
    for s in e["sections"]:
        if s["type"] == SHT_NOBITS or s["name"] in DROPPED:
            continue
        text = s["flags"] & SHF_EXECINSTR
        if not text and not s["name"].startswith((".rodata", ".data")):
            continue
        body = b[s["off"]:s["off"] + s["size"]]
        for i in range(0, len(body) - WINDOW + 1, WINDOW):
            w = body[i:i + WINDOW]
            if len(set(w)) < DISTINCT:
                continue
            full_idx.setdefault(w, (label, s["name"], i))
            if not text:
                data_idx.setdefault(w, (label, s["name"], i))


def symbol_at(label, sect, off):
    for name, value, size, sym in src_syms.get(label, ()):
        if name == sect and value <= off < value + size:
            return sym, off - value
    return None, 0


def span(row):
    m = re.fullmatch(r"([^+]+)\+0x([0-9a-f]+)-0x([0-9a-f]+)", row["where"])
    if m:
        return m.group(1), int(m.group(2), 16), int(m.group(3), 16)
    for name, value, size, sym in src_syms.get(row["src"], ()):
        if sym == row["where"]:
            return name, value, value + size
    return None


for row in allow:
    row["span"] = span(row) if row["src"] in src_syms else None
    if row["src"] in src_syms and row["span"] is None:
        sys.exit(f"audiopath: build/lib/stock-allow.txt:{row['n']}: no {row['where']} in {row['src']}")


def allowed(p, label, sect, off):
    for row in allow:
        if row["span"] and row["src"] == label and row["file"] in (p, "*") and row["span"][0] == sect and \
                row["span"][1] <= off and off + WINDOW <= row["span"][2]:
            row["used"] += 1
            return row
    return None


scanned = windows_hit = 0


def scan(p, b, e, idx):
    global scanned, windows_hit
    d = bytearray(b)
    if e is not None:
        for s in e["sections"]:
            if s["name"] in DROPPED and s["type"] != SHT_NOBITS:
                d[s["off"]:s["off"] + s["size"]] = bytes(s["size"])
    d = bytes(d)
    scanned += len(d)
    runs = []
    for j in range(len(d) - WINDOW + 1):
        hit = idx.get(d[j:j + WINDOW])
        if hit is None:
            continue
        windows_hit += 1
        row = allowed(p, *hit)
        if row is not None:
            continue
        label, sect, off = hit
        last = runs[-1] if runs else None
        if last and last[1] == label and last[2] == sect and j - last[0] == off - last[3] and j <= last[4] + WINDOW:
            last[4] = j
            continue
        runs.append([j, label, sect, off, j])
    for j, label, sect, off, end in runs:
        sym, rel = symbol_at(label, sect, off)
        where = f"{sect}+0x{off:x}" + (f" ({sym}+0x{rel:x})" if sym else "")
        bad.append(f"{p}+0x{j:x}: {end - j + WINDOW} bytes as {label} {where}, no allow row")


recipe = os.path.join(repo, "build", board, "image.conf")
absent = set()
if os.path.isfile(recipe) and not os.path.lexists(os.path.join(root, "usr/bin/funeos-devctl")):
    with open(recipe) as f:
        absent = {w for line in f if line.startswith("devonly ") for w in line.split()[1:]}


def listed():
    for p in paths:
        if p not in absent:
            yield p
    for t in trees:
        if t.rstrip("/") in absent:
            continue
        top = os.path.join(root, t)
        if not os.path.isdir(top):
            bad.append(f"{t}: listed, not in the image")
            continue
        for base, dirs, files in os.walk(top):
            for n in sorted(files):
                yield os.path.relpath(os.path.join(base, n), root)


try:
    seq = int(open(os.path.join(root, "etc", "funeos", "seq")).read().strip())
except (OSError, ValueError):
    sys.exit("audiopath: no etc/funeos/seq in the image")

count = {"files": 0, "modules": 0, "static": 0, "stock": 0}
for p in listed():
    q = os.path.join(root, p)
    if not os.path.lexists(q):
        bad.append(f"{p}: listed, not in the image")
        continue
    if os.path.islink(q) or not os.path.isfile(q):
        bad.append(f"{p}: not a regular file")
        continue
    count["files"] += 1
    if p not in overlay:
        bad.append(f"{p}: the stock file, not an overlay")
        continue
    with open(q, "rb") as f:
        b = f.read()
    if p in stocks and md5(b) == stocks[p]:
        count["stock"] += 1
        notes.append(f"{p}: md5 {stocks[p]}, the stock configuration cut from the stock module at kernel build")
        continue
    h = sha256(b)
    if h in stock_sha:
        pin = upstream(p, h)
        if pin:
            notes.append(f"{p}: the bytes of {', '.join(stock_sha[h])}, upstream {pin}")
        else:
            bad.append(f"{p}: sha256 {h[:16]} is the stock {', '.join(stock_sha[h])}, no upstream pin")
        continue
    e = elf(b)
    if e is not None and e["bad"]:
        bad.append(f"{p}: an ELF header that does not parse")
        continue
    idx = full_idx
    if p.endswith(".ko"):
        if md5(b) in built.get(os.path.basename(p), ()):
            count["modules"] += 1
            idx = data_idx
        else:
            bad.append(f"{p}: md5 {md5(b)} is in no kernel report")
    if e is not None and e["type"] in (2, 3):
        if e["interp"]:
            bad.append(f"{p}: has a PT_INTERP")
        if e["needed"]:
            bad.append(f"{p}: NEEDS {' '.join(e['needed'])}")
        if not e["interp"] and not e["needed"]:
            count["static"] += 1
    if p in devs and md5(b) == devs[p]:
        if seq == 0:
            notes.append(f"{p}: md5 {devs[p]}, the dev only file, refused in a release")
        else:
            bad.append(f"{p}: md5 {devs[p]} is the dev only file, refused in a release image (seq {seq})")
        continue
    scan(p, b, e, idx)

if os.path.lexists(os.path.join(root, "module_driver", "vendor")):
    bad.append("module_driver/vendor/ in the image")
lib_paths = {p for p, h in libs}
lib_shas = {h for p, h in libs}
elves = 0
for base, dirs, files in os.walk(root):
    for n in sorted(files + [d for d in dirs if os.path.islink(os.path.join(base, d))]):
        q = os.path.join(base, n)
        p = os.path.relpath(q, root)
        if p in lib_paths or re.match(r"lib(asound|atopology)\.so", n):
            bad.append(f"{p}: a libasound or libatopology in the image")
        if os.path.islink(q) or not os.path.isfile(q):
            continue
        with open(q, "rb") as f:
            b = f.read()
        if sha256(b) in lib_shas:
            bad.append(f"{p}: the bytes of a stock libasound or libatopology")
        e = elf(b)
        if e is None:
            continue
        if e["bad"]:
            bad.append(f"{p}: an ELF header that does not parse")
            continue
        elves += 1
        need = [x for x in e["needed"] if x.startswith("libasound")]
        if need:
            bad.append(f"{p}: NEEDS {' '.join(need)}")

for row in allow:
    if row["span"] and not row["used"]:
        notes.append(f"build/lib/stock-allow.txt:{row['n']}: covers no window in this image")
for line in notes:
    print(f"audiopath: {board}: {line}")
if bad:
    print(f"audiopath: {board}: stock bytes in the audio path:")
    for line in bad[:40]:
        print(f"  {line}")
    if len(bad) > 40:
        print(f"  and {len(bad) - 40} more")
    sys.exit(1)
kinds = {}
for row in allow:
    if row["used"]:
        kinds[row["kind"]] = kinds.get(row["kind"], 0) + row["used"]
print(f"audiopath: {board}: {count['files'] - count['stock']} audio path files ours, {count['stock']} stock by its row"
      f" ({count['modules']} modules in the kernel report,"
      f" {count['static']} static ELF), {scanned} bytes scanned against {len(full_idx)} windows of {len(sources)} stock"
      f" modules, {windows_hit} windows allowed ({', '.join(f'{k} {v}' for k, v in sorted(kinds.items())) or 'none'}),"
      f" no module_driver/vendor, no libasound or libatopology, none of {elves} ELF files NEEDS libasound")
