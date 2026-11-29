import argparse
import glob
import os
import re
import struct
import subprocess
import sys

VERMAGIC = "4.4.94+ preempt mod_unload MIPS32_R2 32BIT"
NM = "mips-linux-gnu-nm"
OBJCOPY = "mips-linux-gnu-objcopy"
OBJDUMP = "mips-linux-gnu-objdump"

ap = argparse.ArgumentParser()
ap.add_argument("kernel")
ap.add_argument("out")
ap.add_argument("stock")
ap.add_argument("sysmap")
ap.add_argument("level")
ap.add_argument("--table")
ap.add_argument("--tag")
ap.add_argument("--values", action="store_true")
ap.add_argument("--params")
args = ap.parse_args()
kernel, out, stock, sysmap, level = args.kernel, args.out, args.stock, args.sysmap, args.level
tsv = args.table or os.path.join(kernel, "modules.tsv")
tag = args.tag or out
tname = os.path.relpath(tsv, kernel)
bad = []


def table():
    rows = []
    for n, line in enumerate(open(tsv)):
        f = line.rstrip("\n").split("\t")
        if n == 0 or not line.strip():
            continue
        if len(f) != 5:
            sys.exit(f"check: {tname} line {n + 1}: {len(f)} fields, want 5")
        rows.append(dict(zip(("set", "module", "vendor", "file", "source"), f)))
    return rows


def modinfo(ko):
    r = subprocess.run([OBJCOPY, "-O", "binary", "--only-section=.modinfo", ko, "/dev/stdout"],
                       capture_output=True, check=True)
    info = {}
    for item in r.stdout.split(b"\0"):
        if b"=" in item:
            k, v = item.decode(errors="replace").split("=", 1)
            info.setdefault(k, []).append(v)
    r = subprocess.run([NM, ko], capture_output=True, text=True, check=True)
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) == 3 and p[2].startswith("__param_str_"):
            info.setdefault("param", []).append(p[2][len("__param_str_"):])
    return info


def syms(ko):
    r = subprocess.run([NM, ko], capture_output=True, text=True, check=True)
    und, exp = set(), set()
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) == 2 and p[0] == "U":
            und.add(p[1])
        elif len(p) == 3 and p[2].startswith("__ksymtab_"):
            exp.add(p[2][len("__ksymtab_"):])
    return und, exp


def loads(sh):
    text = re.sub(r"\\\n", " ", open(sh, errors="replace").read())
    found = []
    for line in text.splitlines():
        m = re.search(r"\binsmod\s+(\S+\.ko)\b(.*)", line)
        if m:
            pairs = re.findall(r"(?:^|\s)([A-Za-z_][A-Za-z0-9_]*)=(\"[^\"]*\"|\S*)", m.group(2))
            found.append((os.path.basename(m.group(1))[:-3], pairs))
    return found


def params(sh):
    return [(ko, [k for k, _ in pairs]) for ko, pairs in loads(sh)]


def source_path(src):
    if src.startswith("out:"):
        return os.path.join(out, src[4:])
    if src.startswith("kernel/"):
        return os.path.join(kernel, src[len("kernel/"):])
    return None


exports = set()
for line in open(sysmap):
    p = line.split()
    if len(p) >= 3 and p[2].startswith("__ksymtab_"):
        exports.add(p[2][len("__ksymtab_"):])

vendor = {os.path.basename(k)[:-3]: k for k in sorted(glob.glob(os.path.join(stock, "module_driver", "*.ko")))}
built = {os.path.basename(k)[:-3]: k for k in sorted(glob.glob(os.path.join(out, "modules", "*.ko")))}
if args.tag:
    built.update({os.path.basename(k)[:-3]: k for k in sorted(glob.glob(os.path.join(tag, "modules", "*.ko")))})
rows = table() if level == "all" else []
info = {k: modinfo(p) for k, p in list(vendor.items()) + [("open:" + n, p) for n, p in built.items()]}
vsyms = {n: syms(p) for n, p in vendor.items()}

for n in built:
    vm = info["open:" + n].get("vermagic", ["?"])[0].strip()
    if vm != VERMAGIC:
        bad.append(f"{n}.ko vermagic '{vm}'")
vv = {info[n].get("vermagic", ["?"])[0].strip() for n in vendor}
if vv != {VERMAGIC}:
    bad.append(f"vendor vermagic {sorted(vv)}")
print(f"check: {len(built)} built and {len(vendor)} vendor modules, vermagic {VERMAGIC}" if not bad else "check: vermagic mismatch")

need = set()
own = set()
for n, (u, e) in vsyms.items():
    need |= u
    own |= e
need -= own
missing = sorted(need - exports)
print(f"check: {len(vendor)} vendor modules import {len(need)} kernel symbols, {len(missing)} missing")
bad += [f"vendor import {s} not exported by the kernel" for s in missing]
open(os.path.join(tag, "modules-need.txt"), "w").write("".join(s + "\n" for s in sorted(need)))

for r in rows:
    src = source_path(r["source"])
    if r["source"] != "-" and (src is None or not os.path.exists(src)):
        bad.append(f"{tname} {r['set']} {r['file']}: no source {r['source']}")
    if r["module"] != "-" and r["module"] not in built:
        bad.append(f"{tname} {r['set']} {r['file']}: module {r['module']} not built")
    elif r["module"] != "-" and src and os.path.realpath(src) != os.path.realpath(built[r["module"]]):
        bad.append(f"{tname} {r['set']} {r['file']}: source {r['source']} is not the checked {built[r['module']]}")
    if r["vendor"] != "-" and not os.path.exists(os.path.join(stock, r["vendor"])):
        bad.append(f"{tname} {r['set']} {r['file']}: no vendor file {r['vendor']}")

sets = sorted({r["set"] for r in rows})
provides = {}
for r in rows:
    if r["module"] in built:
        replaced = vsyms.get(os.path.basename(r["vendor"])[:-3], (set(), set()))[1]
        for e in syms(built[r["module"]])[1] - replaced:
            provides.setdefault(e, set()).add(r["set"])
needs = {s: set() for s in sets}
for r in rows:
    if r["module"] in built:
        for u in syms(built[r["module"]])[0] - exports:
            needs[r["set"]] |= provides.get(u, set()) - {r["set"]}
for s in sets:
    if needs[s]:
        print(f"check: set {s} needs {' '.join(sorted(needs[s]))}")
open(os.path.join(tag, "sets-need.txt"), "w").write("".join(f"{s}\t{n}\n" for s in sets for n in sorted(needs[s])))
combos = []
for c in [sorted({s} | needs[s]) for s in sets] + ([sets] if sets else []):
    if c not in combos:
        combos.append(c)
for combo in combos:
    mods = {n: ("vendor", vendor[n]) for n in vendor}
    for r in rows:
        if r["set"] in combo and r["module"] != "-" and r["module"] in built:
            if r["vendor"] != "-":
                mods.pop(os.path.basename(r["vendor"])[:-3], None)
            mods[r["module"]] = ("open", built[r["module"]])
    have = set(exports)
    allsyms = {}
    for n, (kind, p) in mods.items():
        allsyms[n] = vsyms[n] if kind == "vendor" else syms(p)
        have |= allsyms[n][1]
    unresolved = 0
    for n, (und, _) in allsyms.items():
        for s in sorted(und - have):
            bad.append(f"set {'+'.join(combo)}: {n}.ko imports {s}, nothing in the image exports it")
            unresolved += 1
        key = n if mods[n][0] == "vendor" else "open:" + n
        for d in ",".join(info[key].get("depends", [""])).split(","):
            if d and d not in mods:
                bad.append(f"set {'+'.join(combo)}: {n}.ko depends on {d}, not in the image")
    print(f"check: set {'+'.join(combo)}: {len(mods)} modules, {unresolved} unresolved imports")

scripts = []
for r in rows:
    if r["file"].endswith(".sh") and r["source"] != "-":
        scripts.append((r["file"], source_path(r["source"]), True))
    if r["vendor"].endswith(".ko"):
        base = r["vendor"][:-3]
        for sh in glob.glob(os.path.join(stock, os.path.dirname(base), "*.sh")):
            if any(k == os.path.basename(base) for k, _ in params(sh)):
                scripts.append((os.path.relpath(sh, stock), sh, False))
checked = 0
for name, sh, ours in scripts:
    for ko, names in params(sh):
        cands = []
        if "open:" + ko in info and any(r["module"] == ko for r in rows):
            cands.append(("open", info["open:" + ko]))
        if ko in info and not cands:
            cands.append(("vendor", info[ko]))
        if not cands:
            bad.append(f"{name}: loads {ko}.ko, not in the image")
        for kind, i in cands:
            known = {p.split(":", 1)[0] for p in i.get("parmtype", []) + i.get("parm", [])} | set(i.get("param", []))
            for p in names:
                if p not in known:
                    bad.append(f"{name}: {ko}.ko ({kind}) has no parameter {p}")
            checked += 1
print(f"check: {checked} load script and module pairs, parameters checked")

mine = {}
if args.params and level == "all":
    pname = os.path.relpath(args.params, kernel)
    facts = {}
    for n, line in enumerate(open(args.params)):
        f = line.rstrip("\n").split("\t")
        if n == 0 or not line.strip():
            continue
        if len(f) != 4:
            sys.exit(f"check: {pname} line {n + 1}: {len(f)} fields, want 4")
        if f[1] in facts.setdefault(f[0], {}):
            bad.append(f"{pname} line {n + 1}: {f[0]} {f[1]} twice")
        facts[f[0]][f[1]] = f[2]
        if f[3].split(":", 1)[0] == "ours":
            mine.setdefault(f[0], {})[f[1]] = f[2]
    for ko, want in facts.items():
        if ko not in built:
            bad.append(f"{pname}: {ko}.ko is not built")
            continue
        names = set(info["open:" + ko].get("param", []))
        for p in sorted(want):
            if p not in names:
                bad.append(f"{pname}: {ko}.ko has no parameter {p}")
        found = [(name, pairs) for name, sh, ours in scripts if ours for k, pairs in loads(sh) if k == ko]
        if not found:
            bad.append(f"{pname}: no script of {tname} loads {ko}.ko")
        for name, pairs in found:
            have = dict(pairs)
            if len(have) != len(pairs):
                bad.append(f"{name}: {ko}.ko gets a parameter twice")
            diff = sorted(k for k in set(want) | set(have) if want.get(k) != have.get(k))
            if diff:
                bad.append(f"{name}: {ko}.ko " + ", ".join(
                    f"{k}={have.get(k, 'unset')} ({pname} {want.get(k, 'unset')})" for k in diff))
        print(f"check: {pname} {ko}.ko: {len(want)} parameters of the built module, "
              f"{len(found)} loads with their values")

AIC_FIELDS = ("info", "pad", "formats", "rates", "rate_min", "rate_max", "channels_min", "channels_max",
              "buffer_bytes_max", "period_bytes_min", "period_bytes_max", "periods_min", "periods_max", "fifo_size")
AIC_TABLES = {
    "aic_pcm_hardware": {"buffer_bytes_max": 0x200000, "period_bytes_min": 0x100, "period_bytes_max": 0x200000,
                         "periods_min": 2, "periods_max": 127},
    "aic_capture_hardware": {"buffer_bytes_max": 0x200000, "period_bytes_min": 0x1000, "period_bytes_max": 0x200000,
                             "periods_min": 4, "periods_max": 15},
}


def aic_tables(ko):
    head = open(ko, "rb").read(6)
    order = "<" if head[5] == 1 else ">"
    r = subprocess.run([OBJDUMP, "-t", ko], capture_output=True, text=True, check=True)
    found = {}
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) >= 5 and p[-1] in AIC_TABLES:
            found[p[-1]] = (p[-3], int(p[0], 16), int(p[-2], 16))
    for name, want in AIC_TABLES.items():
        if name not in found:
            bad.append(f"soc_aic.ko has no {name}")
            continue
        sec, off, size = found[name]
        if size != 64:
            bad.append(f"soc_aic.ko {name} is {size} bytes, want 64")
            continue
        data = subprocess.run([OBJCOPY, "-O", "binary", f"--only-section={sec}", ko, "/dev/stdout"],
                              capture_output=True, check=True).stdout[off:off + size]
        have = dict(zip(AIC_FIELDS, struct.unpack_from(order + "IIQ" + "I" * 11, data)))
        for k, v in want.items():
            if have[k] != v:
                bad.append(f"soc_aic.ko {name} {k} {have[k]:#x}, want {v:#x}")
        print(f"check: soc_aic.ko {name} " + " ".join(f"{k} {have[k]:#x}" for k in want))


if level == "all" and "soc_aic" in built:
    aic_tables(built["soc_aic"])

def carries(have, ref):
    return all(have.get(k) == v for k, v in ref.items())


if args.values:
    compared = 0
    for r in rows:
        if not r["file"].endswith(".sh") or r["source"] == "-":
            continue
        ref = os.path.join(stock, r["file"])
        if not os.path.exists(ref):
            kos = [ko for ko, _ in loads(source_path(r["source"]))]
            if kos and all(ko not in vendor and any(x["module"] == ko and x["vendor"] == "-" for x in rows) for ko in kos):
                continue
            bad.append(f"{r['file']}: replaces no stock script in {stock}")
            continue
        want = {}
        for ko, pairs in loads(ref):
            have = dict(pairs)
            for k, v in sorted(mine.get(ko, {}).items()):
                if k in have and have[k] != v:
                    print(f"check: {r['file']}: {ko}.ko {k}={v} in place of the stock {have[k]}, ours")
            want.setdefault(ko, []).append(dict(have, **mine.get(ko, {})))
        ours = [(ko, dict(pairs)) for ko, pairs in loads(source_path(r["source"]))]
        for ko, stock_pairs in [(k, p) for k, v in want.items() for p in v]:
            if not any(k == ko and carries(h, stock_pairs) for k, h in ours):
                bad.append(f"{r['file']}: the stock load of {ko}.ko has no load with the same values here")
        for ko, pairs in loads(source_path(r["source"])):
            have = dict(pairs)
            if ko not in want:
                bad.append(f"{r['file']}: loads {ko}.ko, the stock script does not")
            elif not any(carries(have, ref) for ref in want[ko]):
                ref_pairs = want[ko][0]
                diff = sorted(k for k in ref_pairs if ref_pairs.get(k) != have.get(k))
                bad.append(f"{r['file']}: {ko}.ko " + ", ".join(f"{k}={have.get(k)} (stock {ref_pairs.get(k)})" for k in diff))
            compared += 1
    print(f"check: {compared} module loads in replaced scripts carry the stock values")

if bad:
    for b in bad:
        print(f"check: FAIL {b}")
    sys.exit(1)
print("check: ok")
