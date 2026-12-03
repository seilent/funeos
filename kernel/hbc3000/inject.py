import importlib.resources
import json
import re
import shutil
import sys
from apycula.chipdb import load_chipdb

STRENGTH = 5
IOLOC = re.compile(r"IO([TBRL])(\d+)(\w)")


class Refused(Exception):
    pass


def load_routes(path):
    out = []
    for line in open(path):
        f = line.split()
        if f:
            out.append((f[0], f[1], f[2], f[3], f[4], f[5:]))
    return out


def pad_bel(db, pin):
    io = db.pinout["GW1N-1"]["QFN48"].get(pin)
    if io is None:
        raise Refused(f"package pin {pin} is not a QFN48 pin")
    side, num, idx = IOLOC.fullmatch(io[0]).groups()
    n = int(num) - 1
    x, y = {"T": (n, 0), "B": (n, db.rows - 1), "L": (0, n), "R": (db.cols - 1, n)}[side]
    return f"X{x}Y{y}/IOB{idx}"


def cst_pin(cst, port):
    for line in open(cst):
        m = re.match(r'\s*IO_LOC\s+"([^"]+)"\s+(\S+)\s*;', line)
        if m and m.group(1) == port:
            return m.group(2)
    raise Refused(f"no IO_LOC for {port} in {cst}")


def find_cell(m, bel, key):
    hits = [(n, c) for n, c in m["cells"].items() if c.get("attributes", {}).get(key) == bel]
    if len(hits) != 1:
        raise Refused(f"{len(hits)} cells carry {key} {bel}, one wanted")
    return hits[0]


def bit_of(c, port, name):
    bits = c["connections"].get(port)
    if not bits or len(bits) != 1 or not isinstance(bits[0], int):
        raise Refused(f"cell {name} port {port} is not one routed bit")
    return bits[0]


def sinks_of(m, bit):
    out = []
    for n, c in m["cells"].items():
        dirs = c.get("port_directions", {})
        for p, bits in c["connections"].items():
            if dirs.get(p) == "input" and bit in bits:
                out.append((n, p))
    return out


def resolve(m, route, cst, db, allow):
    key, sbel, spin, kbel, kpin, pips = route
    if not pips:
        raise Refused(f"route {key} has no pips")
    sname, scell = find_cell(m, sbel, "NEXTPNR_BEL" if sbel.split("/")[1].startswith("CLKDIV") else "BEL")
    bit = bit_of(scell, spin, sname)
    if kbel.split("/")[1].startswith("IOB"):
        port = [p for p, v in m.get("ports", {}).items() if v.get("direction") == "output"
                and pad_bel(db, cst_pin(cst, p)) == kbel]
        if len(port) != 1:
            raise Refused(f"{len(port)} output ports sit on {kbel}, one wanted")
        pbits = m["ports"][port[0]]["bits"]
        obufs = [(n, c) for n, c in m["cells"].items() if c["type"] in ("OBUF", "IOBUF")
                 and c["connections"].get("O" if c["type"] == "OBUF" else "IO") == pbits]
        if len(obufs) != 1:
            raise Refused(f"{len(obufs)} buffers drive port {port[0]}, one wanted")
        kname, kcell = obufs[0]
    else:
        kname, kcell = find_cell(m, kbel, "BEL")
    if bit_of(kcell, kpin, kname) != bit:
        raise Refused(f"{kname}.{kpin} is not on the net of {sname}.{spin}")
    users = sinks_of(m, bit)
    extra = [u for u in users if u != (kname, kpin)]
    if (kname, kpin) not in users or any(f"{n}.{p}" not in allow for n, p in extra):
        raise Refused(f"net of {sname}.{spin} has sinks {users}, only {kname}.{kpin} and allowed keepers wanted")
    t, _, s = pips[0].split("/")
    swire = f"{t}/{s}"
    entries = [f"{swire};;{STRENGTH}"]
    for p in pips:
        t, d, _ = p.split("/")
        entries.append(f"{t}/{d};{p};{STRENGTH}")
    t, d, _ = pips[-1].split("/")
    return key, bit, sname, kname, ";".join(entries), swire, f"{t}/{d}", [f"{n}.{p}" for n, p in extra]


def inject(path_in, path_out, routes, cst, allow):
    if not routes:
        shutil.copyfile(path_in, path_out)
        return [f"inject: no routes, {path_in} copied unchanged"]
    with importlib.resources.path("apycula", "GW1N-1.msgpack.xz") as p:
        db = load_chipdb(p)
    d = json.load(open(path_in))
    if "hbc3000" not in d.get("modules", {}):
        raise Refused(f"no module hbc3000 in {path_in}")
    m = d["modules"]["hbc3000"]
    lines = []
    for r in routes:
        key, bit, sname, kname, routing, swire, kwire, keepers = resolve(m, r, cst, db, allow)
        nn = f"$fpgaroute${key}"
        if nn in m["netnames"]:
            raise Refused(f"netname {nn} exists already")
        m["netnames"][nn] = {"hide_name": 1, "bits": [bit], "attributes": {"ROUTING": routing}}
        lines.append(f"inject: {key} bit {bit} {sname} to {kname}, {len(r[5])} pips at strength {STRENGTH}, {swire} to {kwire}"
                     + (f", keeper sinks left to the routers: {', '.join(keepers)}" if keepers else ""))
    json.dump(d, open(path_out, "w"), indent=1)
    return lines


def main():
    a = sys.argv[1:]
    allow = set()
    if a[:1] == ["--allow"]:
        allow = set(x for x in a[1].split(",") if x)
        a = a[2:]
    if len(a) != 4:
        print("usage: inject.py [--allow cell.port,..] routes.txt hbc3000.cst in.json out.json")
        return 2
    try:
        for line in inject(a[2], a[3], load_routes(a[0]), a[1], allow):
            print(line)
    except Refused as e:
        print(f"inject: {e}, refused")
        return 1
    print(f"inject: wrote {a[3]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
