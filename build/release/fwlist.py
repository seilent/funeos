#!/usr/bin/env python3
import argparse
import datetime
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FWSEQ = os.path.join(HERE, "..", "sign", "fwseq.sh")
FWSTATE = os.path.join(HERE, "..", "sign", "fwstate.py")
INSTALLER = os.path.join(HERE, "..", "..", "installer", "VERSION")
MAGIC = b"FNFWSIG1"
END = b"FNFWEND1"
STATEMENT_MAX = 512
LIST_MAX = 64 * 1024
RELEASE_MAX = 32
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
UTC = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z")
HEX64 = re.compile(r"[0-9a-f]{64}")
SIG = re.compile(r"(?:[0-9a-f]{2})+")
PIN = re.compile(r"[0-9a-f]{32}")
NO_UTC = "1970-01-01T00:00:00Z"
FEED = "player-1"
MIN_INSTALLER = "minInstaller"
NOTE_LINES, NOTE_TEXT = 3, 40
NOTE = re.compile(r"[\x20-\x7e]{1,%d}" % NOTE_TEXT)
PLSHOW = ("key", "board", "version", "seq", "pin", "pinver", "size", "sha", "notes_size", "notes_sha")
PLSHOW_GL = PLSHOW + ("helper_size", "helper_sha")
TOP = ("index.json", "index.json.sig", "index.json.tmp", "index.html")
BOARD = re.compile(r"[\x21-\x7e]{1,16}")
seqs = {}
sigs = {}


def fail(msg):
    print("fwlist.py: " + msg, file=sys.stderr)
    sys.exit(1)


def stamp(v):
    if not isinstance(v, str) or not UTC.fullmatch(v):
        return False
    try:
        datetime.datetime.strptime(v, "%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        return False
    return True


def unique(pairs):
    out = {}
    for k, v in pairs:
        if k in out:
            raise ValueError(f"key {k!r} twice")
        out[k] = v
    return out


def fwseq(v):
    if not re.fullmatch(r"v[0-9.]{1,24}", v):
        return 0
    if v not in seqs:
        r = subprocess.run(["bash", FWSEQ, v], capture_output=True, text=True)
        if r.returncode != 0 or not re.fullmatch(r"[0-9]+\n", r.stdout):
            fail(f"fwseq.sh {v!r} failed: {r.stderr.strip()}")
        seqs[v] = int(r.stdout)
    return seqs[v]


def printable(b):
    return all(0x21 <= c <= 0x7E for c in b)


def parse(b):
    if len(b) > STATEMENT_MAX or b[:8] != MAGIC or len(b) < 16:
        return None
    at = 16
    f = {"key": b[8:16].hex()}
    for k in ("board", "version"):
        if at >= len(b) or b[at] > len(b) - at - 1:
            return None
        n = b[at]
        f[k] = b[at + 1 : at + 1 + n]
        at += 1 + n
    if len(b) != at + 12 + 32 + 64:
        return None
    if not f["board"] or not printable(f["board"]) or not f["version"] or len(f["version"]) > 64:
        return None
    if not printable(f["version"]):
        return None
    f["board"], f["version"] = f["board"].decode(), f["version"].decode()
    f["seq"], f["size"] = struct.unpack_from("<IQ", b, at)
    f["sha"] = b[at + 12 : at + 44].hex()
    f["r"] = int.from_bytes(b[-64:-32], "big")
    f["s"] = int.from_bytes(b[-32:], "big")
    return f


def read(path):
    with open(path, "rb") as f:
        return f.read()


def statement(path):
    f = parse(read(path))
    if f is None:
        fail(f"{path} is not an FNFWSIG1 statement")
    return f


def utc(path):
    t = read(path).decode(errors="replace")
    if not t.endswith("\n") or not UTC.fullmatch(t[:-1]):
        fail(f"{path} is not one UTC line")
    return t[:-1]


def tool(v):
    return isinstance(v, str) and re.fullmatch(r"[0-9.]+", v) and v.count(".") == 2 and fwseq("v" + v) != 0


def site(path):
    boards, keys, installer = {}, [], None
    for n, line in enumerate(read(path).decode().splitlines(), 1):
        w = line.split()
        if len(w) >= 2 and (w[1] == "listed" and len(w) <= 3 or w[1] == "held" and len(w) >= 3) and \
                re.fullmatch(r"[a-z0-9]+", w[0]) and w[0] != "key":
            if w[0] in boards:
                fail(f"{path}:{n} names {w[0]} twice")
            since = fwseq(w[2]) if w[1] == "listed" and len(w) == 3 else 0
            if w[1] == "listed" and len(w) == 3 and since == 0:
                fail(f"{path}:{n}: {w[0]} listed from {w[2]}, outside fwseq.sh's rule or seq 0")
            boards[w[0]] = (w[1], since)
        elif len(w) == 2 and w[0] == "key" and re.fullmatch(r"[0-9a-f]{16}", w[1]):
            keys.append(w[1])
        elif len(w) == 2 and w[0] == "installer":
            if installer or not tool(w[1]):
                fail(f"{path}:{n}: installer {w[1]}, want one version of the installer, N.N.N with no v")
            newest = read(INSTALLER).decode().strip() if os.path.isfile(INSTALLER) else ""
            if fwseq("v" + newest) == 0:
                fail(f"{INSTALLER} holds no version")
            if fwseq("v" + w[1]) > fwseq("v" + newest):
                fail(f"{path}:{n}: installer {w[1]} is newer than installer/VERSION, {newest}")
            installer = w[1]
        else:
            fail(f"{path}:{n} is not a board, key or installer line: {line!r}")
    if not any(s == "listed" for s, _ in boards.values()):
        fail(f"{path} lists no board")
    return boards, keys, installer


def sizes(path):
    out = {}
    for n, line in enumerate(read(path).decode().splitlines(), 1):
        w = line.split(" ", 3)
        if len(w) != 4 or w[0] not in ("f", "d", "l"):
            fail(f"{path}:{n} is not a list line")
        if w[0] == "f":
            if not w[1].isdigit():
                fail(f"{path}:{n} has no size")
            out[w[3]] = int(w[1])
    return out


def version_dir(fw, v, boards, have):
    d = os.path.join(fw, v)
    if not os.path.isdir(d) or os.path.islink(d):
        fail(f"{d} is not a version dir")
    seq = fwseq(v)
    if seq == 0:
        fail(f"{d}: {v} is outside fwseq.sh's rule or seq 0")
    held = [b for b, (s, _) in boards.items() if s == "held"]
    e = {"version": v, "seq": seq}
    if not os.path.isfile(os.path.join(d, "published")):
        fail(f"{d} has no published")
    e["published"] = utc(os.path.join(d, "published"))
    if os.path.lexists(os.path.join(d, "promoted")):
        e["promoted"] = utc(os.path.join(d, "promoted"))
    for p in sorted(have):
        if p.startswith(f"fw/{v}/") and any(p[len(v) + 4 :].startswith(b + ".") for b in held):
            fail(f"{p} is a file of a held board")
    got = {}
    for name in sorted(os.listdir(d)):
        for b in held:
            if name.startswith(b + "."):
                fail(f"{d}/{name} is a file of {b}, held")
        if not name.endswith(".sig"):
            continue
        st = statement(os.path.join(d, name))
        img = name[:-4]
        if boards.get(st["board"], ("",))[0] != "listed":
            fail(f"{d}/{name} is a statement for {st['board']}, not a listed board")
        if boards[st["board"]][1] > seq:
            fail(f"{d}/{name} is a statement for {st['board']}, listed only from seq {boards[st['board']][1]}")
        if st["board"] in got:
            fail(f"{d} holds two statements for {st['board']}")
        if st["version"] != v or st["seq"] != seq:
            fail(f"{d}/{name} names {st['version']} seq {st['seq']}, the dir is {v} seq {seq}")
        p = f"fw/{v}/{img}"
        if p not in have:
            fail(f"{d}/{name}: no {p} on the site")
        if have[p] != st["size"]:
            fail(f"{d}/{name} says {st['size']} bytes, {p} is {have[p]}")
        sig = read(os.path.join(d, name))
        if have.get(p + ".sig") != len(sig):
            fail(f"{d}/{name} is {len(sig)} bytes, {p}.sig on the site is {have.get(p + '.sig')}")
        got[st["board"]] = {"size": st["size"], "sha256": st["sha"], "sigSize": len(sig),
                            "sigSha256": hashlib.sha256(sig).hexdigest()}
        sigs[v, st["board"]] = sig.hex()
    if not got:
        fail(f"{d} holds no statement")
    e["boards"] = {b: got[b] for b in sorted(got)}
    return e


def plstatement(path):
    r = subprocess.run(["python3", FWSTATE, "plshow", path], capture_output=True, text=True)
    w = r.stdout.split()
    if r.returncode != 0 or len(w) not in (len(PLSHOW), len(PLSHOW_GL)):
        fail(f"{path} does not read: {r.stderr.strip()}")
    f = {"helper_size": "0", **dict(zip(PLSHOW_GL, w))}
    for k in ("seq", "size", "notes_size", "helper_size"):
        f[k] = int(f[k])
    return f


def player_dir(pl, v, boards, have):
    d = os.path.join(pl, v)
    if not os.path.isdir(d) or os.path.islink(d):
        fail(f"{d} is not a version dir")
    seq = fwseq(v)
    if seq == 0:
        fail(f"{d}: {v} is outside fwseq.sh's rule or seq 0")
    held = [b for b, (s, _) in boards.items() if s == "held"]
    e = {"version": v, "seq": seq}
    if not os.path.isfile(os.path.join(d, "published")):
        fail(f"{d} has no published")
    e["published"] = utc(os.path.join(d, "published"))
    if os.path.lexists(os.path.join(d, "promoted")):
        e["promoted"] = utc(os.path.join(d, "promoted"))
    for p in sorted(have):
        if p.startswith(f"player/{v}/") and any(p[len(v) + 8 :].startswith(b + "-") for b in held):
            fail(f"{p} is a file of a held board")
    got = {}
    for name in sorted(os.listdir(d)):
        for b in held:
            if name.startswith(b + "-"):
                fail(f"{d}/{name} is a file of {b}, held")
        if not name.endswith(".sig"):
            continue
        st = plstatement(os.path.join(d, name))
        fnpl = st["board"] + "-player.fnpl"
        if name != fnpl + ".sig":
            fail(f"{d}/{name} is a statement for {st['board']}, want the name {fnpl}.sig")
        if boards.get(st["board"], ("",))[0] != "listed":
            fail(f"{d}/{name} is a statement for {st['board']}, not a listed board")
        if boards[st["board"]][1] > seq:
            fail(f"{d}/{name} is a statement for {st['board']}, listed only from seq {boards[st['board']][1]}")
        if st["version"] != v or st["seq"] != seq:
            fail(f"{d}/{name} names {st['version']} seq {st['seq']}, the dir is {v} seq {seq}")
        p = f"player/{v}/{fnpl}"
        if p not in have or p + ".sha256" not in have:
            fail(f"{d}/{name}: no {p} with its .sha256 on the site")
        sig = read(os.path.join(d, name))
        if have.get(p + ".sig") != len(sig):
            fail(f"{d}/{name} is {len(sig)} bytes, {p}.sig on the site is {have.get(p + '.sig')}")
        if have[p] != st["size"] + st["notes_size"] + st["helper_size"] + len(sig) + 12:
            fail(f"{d}/{name} says {st['size']} ELF, {st['notes_size']} notes and {st['helper_size']} helper bytes, "
                 f"{p} is {have[p]}")
        s = os.path.join(d, fnpl + ".sha256")
        m = os.path.isfile(s) and re.fullmatch(r"([0-9a-f]{64})  " + re.escape(fnpl) + "\n",
                                               read(s).decode(errors="replace"))
        if not m:
            fail(f"{d}/{fnpl}.sha256 is not one sum line for {fnpl}")
        got[st["board"]] = {"image": st["pinver"], "pin": st["pin"], "size": have[p], "sha256": m[1],
                            "sigSize": len(sig), "sigSha256": hashlib.sha256(sig).hexdigest()}
    if not got:
        fail(f"{d} holds no statement")
    e["boards"] = {b: got[b] for b in sorted(got)}
    return e


def notes(path, v):
    if not os.path.isfile(path) or os.path.islink(path):
        fail(f"no {path}")
    b = read(path)
    if not b.endswith(b"\n"):
        fail(f"{path} does not end in a newline")
    out = []
    for n, line in enumerate(b[:-1].split(b"\n"), 1):
        w, sp, t = line.decode(errors="replace").partition(" ")
        if w != v or not sp:
            fail(f"{path}:{n} is not a {v} line")
        out.append(t)
    return out


def feed_entry(e, kind, d):
    o = {"version": e["version"], "seq": e["seq"], "kind": kind}
    o.update((k, e[k]) for k in ("published", "promoted") if k in e)
    o["notes"] = notes(os.path.join(d, "notes.txt"), e["version"])
    o["boards"] = e["boards"]
    return o


def channels(dirs):
    rel = sorted((e for e in dirs if "promoted" in e), key=lambda e: -e["seq"])
    top = max((e["seq"] for e in rel), default=0)
    rest = sorted((e for e in dirs if "promoted" not in e), key=lambda e: -e["seq"])
    return rel, [rest[0]] if rest and rest[0]["seq"] > top else []


def carry(es):
    seen = set()
    for e in es:
        for b, f in e["boards"].items() if e["kind"] == "image" else ():
            if b not in seen:
                f["sig"] = sigs[e["version"], b]
                seen.add(b)


def build(a):
    boards, _, _ = site(a.site)
    have = sizes(a.list)
    dirs = []
    if os.path.isdir(a.fw):
        for v in sorted(os.listdir(a.fw)):
            dirs.append(version_dir(a.fw, v, boards, have))
    rel, early = channels(dirs)
    stamps = [e["published"] for e in dirs] + [e["promoted"] for e in rel]
    o = {"format": 1, "built": max(stamps, default=NO_UTC), "release": rel[:RELEASE_MAX], "early": early}
    data = (json.dumps(o, indent=2) + "\n").encode()
    reader(data, "the list")
    tmp = a.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, a.out)
    print(f"fwlist.py: {a.out} release {' '.join(e['version'] for e in rel[:RELEASE_MAX]) or '-'} early "
          f"{' '.join(e['version'] for e in early) or '-'}")


def player(a):
    if not stamp(a.built):
        fail(f"built {a.built!r} is not a UTC stamp of a real date")
    boards, _, installer = site(a.site)
    have = sizes(a.list)
    dirs = []
    fw, pl = os.path.join(a.tree, "fw"), os.path.join(a.tree, "player")
    if not os.path.isdir(fw) or os.path.islink(fw):
        fail(f"{a.tree} holds no fw/ dir")
    for v in sorted(os.listdir(fw)):
        if v not in TOP:
            dirs.append(feed_entry(version_dir(fw, v, boards, have), "image", os.path.join(fw, v)))
    if os.path.isdir(pl):
        for v in sorted(os.listdir(pl)):
            if v not in TOP:
                dirs.append(feed_entry(player_dir(pl, v, boards, have), "player", os.path.join(pl, v)))
    vs = [e["version"] for e in dirs]
    both = sorted({v for v in vs if vs.count(v) > 1})
    if both:
        fail(f"{' '.join(both)} under both fw/ and player/")
    rel, early = channels(dirs)
    rel = rel[:RELEASE_MAX]
    for n in sorted({e["seq"] // 1000000 for e in rel + early if e["kind"] == "player"}):
        i = max((e for e in dirs if e["kind"] == "image" and e["seq"] // 1000000 == n), key=lambda e: e["seq"],
                default=None)
        if i is not None and i not in rel and i not in early:
            (rel if "promoted" in i else early).append(i)
    rel.sort(key=lambda e: -e["seq"])
    early.sort(key=lambda e: -e["seq"])
    carry(rel)
    carry(early)
    o = {"format": FEED, "built": a.built, "release": rel, "early": early}
    if installer:
        o[MIN_INSTALLER] = installer
    data = (json.dumps(o, indent=2) + "\n").encode()
    reader(data, "the list", FEED)
    tmp = a.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, a.out)
    print(f"fwlist.py: {a.out} built {a.built} release {' '.join(e['version'] for e in rel) or '-'} "
          f"early {' '.join(e['version'] for e in early) or '-'}" + (f" installer {installer}" if installer else ""))


def jint(v):
    return type(v) is int


def reader(data, what, form=1):
    if len(data) > LIST_MAX:
        fail(f"{what} is {len(data)} bytes, over {LIST_MAX}")
    try:
        o = json.loads(data.decode("utf-8"), object_pairs_hook=unique)
    except (UnicodeDecodeError, ValueError) as e:
        fail(f"{what} is not UTF-8 JSON with one of each key: {e}")
    if not isinstance(o, dict) or type(o.get("format")) is not type(form) or o["format"] != form:
        fail(f"{what} is not format {form}")
    feed = form == FEED
    if feed and not stamp(o.get("built")):
        fail(f"{what} built {o.get('built')!r} is not a UTC stamp of a real date")
    if feed and MIN_INSTALLER in o and not tool(o[MIN_INSTALLER]):
        fail(f"{what} {MIN_INSTALLER} {o[MIN_INSTALLER]!r} is no version of the installer, N.N.N with no v")
    seen, lines = set(), set()
    for ch in ("release", "early"):
        for e in o.get(ch) if feed and isinstance(o.get(ch), list) else []:
            if isinstance(e, dict) and e.get("kind") == "player" and jint(e.get("seq")):
                lines.add(e["seq"] // 1000000)
    for ch in ("release", "early"):
        es = o.get(ch)
        if not isinstance(es, list):
            fail(f"{what} has no {ch} list")
        if ch == "early" and len(es) > 1 + len(lines):
            fail(f"{what} has {len(es)} early entries")
        if feed and len(es) > RELEASE_MAX + len(lines):
            fail(f"{what} has {len(es)} {ch} entries, over {RELEASE_MAX} and the kept images")
        for e in es:
            if not isinstance(e, dict) or not isinstance(e.get("version"), str):
                fail(f"{what}: a {ch} entry with no version")
            v = e["version"]
            if fwseq(v) == 0:
                fail(f"{what}: {v!r} is outside fwseq.sh's rule or seq 0")
            if not jint(e.get("seq")) or e["seq"] != fwseq(v):
                fail(f"{what}: {v} seq {e.get('seq')!r}, want {fwseq(v)}")
            if v in seen:
                fail(f"{what}: {v} twice")
            seen.add(v)
            if feed:
                if e.get("kind") not in ("image", "player"):
                    fail(f"{what}: {v} kind {e.get('kind')!r}, want image or player")
                ns = e.get("notes")
                if not isinstance(ns, list) or not 1 <= len(ns) <= NOTE_LINES or not all(
                        isinstance(t, str) and NOTE.fullmatch(t) and t[0] != " " and t[-1] != " " for t in ns):
                    fail(f"{what}: {v} notes are not 1 to {NOTE_LINES} lines of 1 to {NOTE_TEXT} printable bytes")
            bs = e.get("boards")
            if not isinstance(bs, dict) or not bs:
                fail(f"{what}: {v} has no boards")
            for b, f in bs.items():
                if feed and not BOARD.fullmatch(b):
                    fail(f"{what}: {v} board {b!r} is not 1 to 16 printable bytes")
                if not isinstance(f, dict) or not jint(f.get("size")) or not jint(f.get("sigSize")):
                    fail(f"{what}: {v} {b} size or sigSize is not an integer")
                if not all(isinstance(f.get(k), str) and HEX64.fullmatch(f[k]) for k in ("sha256", "sigSha256")):
                    fail(f"{what}: {v} {b} sha256 or sigSha256 is not 64 hex")
                if feed and "sig" in f:
                    s = bytes.fromhex(f["sig"]) if isinstance(f["sig"], str) and SIG.fullmatch(f["sig"]) else b""
                    if len(s) != f["sigSize"] or hashlib.sha256(s).hexdigest() != f["sigSha256"]:
                        fail(f"{what}: {v} {b} sig is not the hex of its statement")
                if feed and e["kind"] == "player":
                    if not isinstance(f.get("pin"), str) or not PIN.fullmatch(f["pin"]):
                        fail(f"{what}: {v} {b} pin is not 32 lowercase hex")
                    i = f.get("image")
                    q = fwseq(i) if isinstance(i, str) else 0
                    if q == 0 or q >= e["seq"] or q // 1000000 != e["seq"] // 1000000:
                        fail(f"{what}: {v} {b} image {i!r} is not a version below {v} in its image line")
    es = o["release"] + o["early"] if feed else []
    images = {e["seq"] // 1000000 for e in es if e["kind"] == "image"}
    for e in es:
        if e["kind"] == "player" and e["seq"] // 1000000 not in images:
            fail(f"{what}: {e['version']} has no image entry of its line {e['seq'] // 1000000}")
    return o


def check(a):
    reader(read(a.file), a.file)
    print(f"fwlist.py: {a.file} reads")


def player_check(a):
    reader(read(a.file), a.file, FEED)
    print(f"fwlist.py: {a.file} reads as {FEED}")


def show(a):
    f = statement(a.statement)
    print(f["key"], f["board"], f["version"], f["seq"], f["size"], f["sha"])


def s1(a):
    with open(a.image, "rb") as f:
        size = f.seek(0, 2)
        if size < 12:
            fail(f"{a.image} has no trailer")
        f.seek(size - 12)
        tail = f.read(12)
        n = struct.unpack("<I", tail[:4])[0]
        if tail[4:] != END or n > STATEMENT_MAX or n > size - 12:
            fail(f"{a.image} has no trailer")
        f.seek(size - 12 - n)
        b = f.read(n)
    st = parse(b)
    if st is None or st["size"] != size - 12 - n or st["size"] % 2048:
        fail(f"{a.image} has a damaged trailer")
    tmp = a.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(b)
    os.replace(tmp, a.out)


def lax(b):
    at = 16
    f = {}
    for k in ("board", "version"):
        n = b[at]
        f[k] = b[at + 1 : at + 1 + n]
        at += 1 + n
    return f


SHAPES = {
    "plain": lambda f, b, p: True,
    "key2": lambda f, b, p: True,
    "flip": lambda f, b, p: True,
    "swap": lambda f, b, p: True,
    "unknown": lambda f, b, p: True,
    "r-high": lambda f, b, p: b[-64] >= 0x80,
    "r-lead0": lambda f, b, p: b[-64] == 0,
    "s-high": lambda f, b, p: b[-32] >= 0x80,
    "s-lead0": lambda f, b, p: b[-32] == 0,
    "r-zero": lambda f, b, p: f["r"] == 0,
    "s-zero": lambda f, b, p: f["s"] == 0,
    "r-n": lambda f, b, p: f["r"] == N,
    "s-n": lambda f, b, p: f["s"] == N,
    "s-max": lambda f, b, p: f["s"] == (1 << 256) - 1,
    "version65": lambda f, b, p: len(lax(b)["version"]) == 65,
    "version-ctl": lambda f, b, p: any(c < 0x21 for c in lax(b)["version"]),
    "version-empty": lambda f, b, p: lax(b)["version"] == b"",
    "board-empty": lambda f, b, p: lax(b)["board"] == b"",
    "long": lambda f, b, p: b == p + b"\0",
    "short": lambda f, b, p: b == p[:-1],
}


def vectors_fwseq(lines):
    out = []
    for n, line in enumerate(lines, 1):
        w = line.split()
        if len(w) == 3 and w[0] == "fwseq":
            out.append(f"fwseq {w[1]} {fwseq(w[1])}")
        elif len(w) == 4 and w[0] == "device":
            head = w[1].split("-", 1)[0]
            s = fwseq(head)
            out.append(f"device {w[1]} {s} {'none' if s == 0 else 'exact' if head == w[1] else 'suffixed'}")
        else:
            fail(f"line {n} is not a fwseq or device line")
    return out


def vectors_fwsig(lines):
    out, keys, image, plain = [], {}, None, None
    with tempfile.TemporaryDirectory() as d:
        for n, line in enumerate(lines, 1):
            w = line.split()
            if len(w) == 4 and w[0] == "image":
                body = bytes.fromhex(w[2]) * int(w[1])
                image = os.path.join(d, "image")
                with open(image, "wb") as f:
                    f.write(body)
                out.append(f"image {len(body)} {w[2]} {hashlib.sha256(body).hexdigest()}")
            elif len(w) == 4 and w[0] == "key":
                pem = os.path.join(d, "key.pem")
                subprocess.run(["python3", FWSTATE, "test-key", "--seed", w[3], "--out", pem], check=True)
                kid, point = subprocess.run(["python3", FWSTATE, "pub", "--key", pem], check=True, capture_output=True,
                                            text=True).stdout.split()
                keys[kid] = point
                out.append(f"key {kid} {point} {w[3]}")
            elif len(w) == 3 and w[1] in SHAPES and image:
                b = bytes.fromhex(w[2])
                if w[1] == "plain":
                    plain = b
                f = parse(b)
                if f is None:
                    o = "layout"
                elif f["key"] not in keys:
                    o = "key"
                else:
                    st = os.path.join(d, "st")
                    with open(st, "wb") as x:
                        x.write(b)
                    r = subprocess.run(["python3", FWSTATE, "check", "--testkey", "--image", image, "--statement", st,
                                        "--board", f["board"]], capture_output=True, text=True)
                    if r.returncode == 0:
                        o = "ok"
                    elif r.stderr.strip().endswith("signature does not verify"):
                        o = "signature"
                    else:
                        fail(f"line {n} {w[1]}: {r.stderr.strip()}")
                if plain is None or not SHAPES[w[1]](f, b, plain):
                    fail(f"line {n} {w[1]} is not the statement its name says")
                out.append(f"{o} {w[1]} {w[2]}")
            else:
                fail(f"line {n} is not an image, key or known vector line, or comes before the image line")
    return out


def vectors(a):
    lines = read(a.file).decode().splitlines()
    out = vectors_fwseq(lines) if a.kind == "fwseq" else vectors_fwsig(lines)
    sys.stdout.write("\n".join(out) + "\n")


def main():
    p = argparse.ArgumentParser(prog="fwlist.py")
    sub = p.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--site", required=True)
    b.add_argument("--fw", required=True)
    b.add_argument("--list", required=True)
    b.add_argument("--out", required=True)
    c = sub.add_parser("check")
    c.add_argument("file")
    pl = sub.add_parser("player")
    pl.add_argument("--site", required=True)
    pl.add_argument("--tree", required=True)
    pl.add_argument("--list", required=True)
    pl.add_argument("--built", required=True)
    pl.add_argument("--out", required=True)
    pc = sub.add_parser("player-check")
    pc.add_argument("file")
    s = sub.add_parser("show")
    s.add_argument("statement")
    t = sub.add_parser("s1")
    t.add_argument("--image", required=True)
    t.add_argument("--out", required=True)
    v = sub.add_parser("vectors")
    v.add_argument("kind", choices=("fwseq", "fwsig"))
    v.add_argument("file")
    a = p.parse_args()
    {"build": build, "check": check, "player": player, "player-check": player_check, "show": show, "s1": s1,
     "vectors": vectors}[a.cmd](a)


main()
