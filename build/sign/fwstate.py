#!/usr/bin/env python3
import argparse
import datetime
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

TAG = b"funeos-fw-v1"
SVC_TAG = b"funeos-svc-v1"
PL_TAG = b"funeos-player-v1"
FEED_TAG = b"funeos-feed-v1"
LIST_MAX = 64 * 1024
NOTES_MAX = 8192
HELPER_MAX = 4194304
CHANGE_VERSIONS, CHANGE_LINES, CHANGE_TEXT = 16, 3, 40
NOTES_CUT = True
P256_DER = bytes.fromhex("06082a8648ce3d030107")
END = b"FNFWEND1"
PL_END = b"FNPLEND1"
STATEMENT_MAX = 512
BLOCK = 4096


def fail(msg):
    print("fwstate.py: " + msg, file=sys.stderr)
    sys.exit(1)


def openssl(*args, data=None):
    r = subprocess.run(["openssl", *args], input=data, capture_output=True)
    if r.returncode != 0:
        fail("openssl " + " ".join(args) + ": " + r.stderr.decode(errors="replace").strip())
    return r.stdout


def public_point(key):
    der = openssl("pkey", "-in", key, "-pubout", "-outform", "DER")
    if len(der) < 65 or der[-65] != 4 or P256_DER not in der:
        fail(f"{key} is not a P-256 key")
    return der[-65:]


def der_len(b, at):
    n = b[at]
    if n < 0x80:
        return n, at + 1
    k = n & 0x7F
    return int.from_bytes(b[at + 1 : at + 1 + k], "big"), at + 1 + k


def raw_signature(der):
    if der[0] != 0x30:
        fail("signature is not a DER sequence")
    _, at = der_len(der, 1)
    out = b""
    for _ in range(2):
        if der[at] != 0x02:
            fail("signature integer missing")
        n, at = der_len(der, at + 1)
        v = int.from_bytes(der[at : at + n], "big")
        at += n
        out += v.to_bytes(32, "big")
    return out


def sha256_file(path):
    h = hashlib.sha256()
    size = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
            size += len(b)
    return size, h.digest()


def text(name, value, cap):
    b = value.encode()
    if not 1 <= len(b) <= cap or not re.fullmatch(rb"[\x21-\x7e]+", b):
        fail(f"{name} {value!r}: want 1 to {cap} printable ASCII bytes")
    return bytes([len(b)]) + b


def sign(a):
    distinct(a.key, a.image, a.out)
    point = public_point(a.key)
    kid = hashlib.sha256(point).digest()[:8]
    size, sha = head_sum(a.image) if a.head else sha256_file(a.image)
    if a.size is not None:
        size = a.size
    if not 0 <= a.seq <= 0xFFFFFFFF:
        fail(f"seq {a.seq} out of range")
    body = b"FNFWSIG1" + kid + text("board", a.board, 255) + text("version", a.version, 64)
    body += struct.pack("<IQ", a.seq, size) + sha
    with tempfile.TemporaryDirectory() as d:
        msg = os.path.join(d, "msg")
        with open(msg, "wb") as f:
            f.write(TAG + b"\0" + body)
        der = openssl("dgst", "-sha256", "-sign", a.key, msg)
        sig = raw_signature(der)
        pub = os.path.join(d, "pub.pem")
        with open(pub, "wb") as f:
            f.write(openssl("pkey", "-in", a.key, "-pubout"))
        sigf = os.path.join(d, "sig.der")
        with open(sigf, "wb") as f:
            f.write(der)
        openssl("dgst", "-sha256", "-verify", pub, "-signature", sigf, msg)
    write(a.out, body + sig)
    print(f"fwstate.py: {a.out} key {kid.hex()} board {a.board} version {a.version} seq {a.seq} size {size} "
          f"sha256 {sha.hex()}")


def statement(b, what):
    if not 8 + 8 + 2 + 12 + 32 + 64 <= len(b) <= STATEMENT_MAX or b[:8] != b"FNFWSIG1":
        fail(f"{what} is not an FNFWSIG1 statement")
    at = 16
    f = {"key": b[8:16].hex()}
    for k in ("board", "version"):
        if at >= len(b) or at + 1 + b[at] > len(b):
            fail(f"{what} is not an FNFWSIG1 statement")
        n = b[at]
        f[k] = b[at + 1 : at + 1 + n].decode(errors="replace")
        at += 1 + n
    if len(b) != at + 12 + 32 + 64:
        fail(f"{what} is not an FNFWSIG1 statement")
    f["seq"], f["size"] = struct.unpack_from("<IQ", b, at)
    f["sha"] = b[at + 12 : at + 44]
    return f


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    tmp = path + ".tmp"
    try:
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644)
    except FileExistsError:
        fail(f"{tmp} exists: read it, then remove it")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        os.unlink(tmp)
        raise
    d = os.open(os.path.dirname(os.path.abspath(path)), os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(d)
    finally:
        os.close(d)


def embed(a):
    distinct(a.image, a.statement, a.out)
    size, sha = sha256_file(a.image)
    s1 = read(a.statement)
    f = statement(s1, a.statement)
    if size % 2048 or f["size"] != size or f["sha"] != sha:
        fail(f"{a.statement} is not a statement over the {size} bytes of {a.image}")
    with open(a.image, "rb") as i:
        iso = i.read()
    write(a.out, iso + s1 + struct.pack("<I", len(s1)) + END)
    print(f"fwstate.py: {a.out} {a.image} with its statement, {size + len(s1) + 12} bytes")


def trailer(data, what):
    if len(data) < 12 or data[-8:] != END:
        fail(f"{what} has no trailer")
    n = struct.unpack("<I", data[-12:-8])[0]
    if n > STATEMENT_MAX or len(data) < 12 + n:
        fail(f"{what} has a damaged trailer")
    f = statement(data[-12 - n : -12], what + " trailer")
    body = len(data) - 12 - n
    if f["size"] != body or body % 2048:
        fail(f"{what} has a damaged trailer")
    return f, body


def container(path):
    with open(path, "rb") as f:
        total = os.fstat(f.fileno()).st_size
        h = f.read(BLOCK)
        n = struct.unpack_from("<I", h, 12)[0] if len(h) == BLOCK else 0
        if not re.fullmatch(rb"FN[A-Z0-9]{4}U1", h[:8]) or not 0 < n <= 32 or \
                struct.unpack_from("<I", h, BLOCK - 4)[0] != zlib.crc32(h[: BLOCK - 4]):
            fail(f"{path} is no firmware container")
        fills, at = [], BLOCK
        for i in range(n):
            off, size = struct.unpack_from("<QQ", h, 24 + 64 * i + 16)
            if off != at or not 0 < size <= total - off:
                fail(f"{path}: entry {i} is not behind the one before it")
            end = off + size
            at = -(-end // BLOCK) * BLOCK
            f.seek(end)
            fills.append((end, f.read(at - end)))
    if at != total or fills[-1][0] + len(fills[-1][1]) != total:
        fail(f"{path} is {total} bytes, its entries end at {at}")
    return h, total, fills


def head_sum(path):
    h, total, _ = container(path)
    return total, hashlib.sha256(h).digest()


def fill_statement(fill):
    if fill[-8:] != END or len(fill) < 12:
        return b""
    n = struct.unpack("<I", fill[-12:-8])[0]
    return fill[-12 - n : -12] if 0 < n <= min(STATEMENT_MAX, len(fill) - 12) else b""


def fill_at(path):
    _, total, fills = container(path)
    at, s1 = 0, b""
    for end, fill in fills:
        got = b"" if s1 else fill_statement(fill)
        if got:
            at, s1 = end + len(fill) - 12 - len(got), got
            fill = fill[: -12 - len(got)]
        if fill.strip(b"\0"):
            fail(f"{path}: the fill at {end} is not zero")
    return at, s1, total, fills


def patched(image, out, at, data):
    tmp = out + ".tmp"
    try:
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644)
    except FileExistsError:
        fail(f"{tmp} exists: read it, then remove it")
    try:
        with os.fdopen(fd, "wb") as o:
            with open(image, "rb") as i:
                shutil.copyfileobj(i, o, 1 << 20)
            o.seek(at)
            o.write(data)
            o.flush()
            os.fsync(o.fileno())
        os.replace(tmp, out)
    except BaseException:
        os.unlink(tmp)
        raise


def inside(a):
    distinct(a.image, a.statement, a.out)
    s1 = read(a.statement)
    f = statement(s1, a.statement)
    if (f["size"], f["sha"]) != head_sum(a.image):
        fail(f"{a.statement} is not a statement over the head of {a.image}")
    _, old, _, fills = fill_at(a.image)
    if old:
        fail(f"{a.image} holds a statement already")
    data = s1 + struct.pack("<I", len(s1)) + END
    at = next((end + len(b) - len(data) for end, b in fills if len(b) >= len(data)), 0)
    if not at:
        fail(f"{a.image}: no fill behind an entry has room for the {len(data)} bytes of a statement")
    patched(a.image, a.out, at, data)
    print(f"fwstate.py: {a.out} {a.image} with its statement at {at}, {len(data)} bytes")


def outside(a):
    distinct(a.image, a.out, *([a.statement] if a.statement else []))
    at, s1, total, _ = fill_at(a.image)
    if not s1:
        fail(f"{a.image} holds no statement")
    f = statement(s1, f"the statement in {a.image}")
    if (f["size"], f["sha"]) != head_sum(a.image):
        fail(f"the statement in {a.image} is not one over its head")
    patched(a.image, a.out, at, bytes(len(s1) + 12))
    if a.statement:
        write(a.statement, s1)
    print(f"fwstate.py: {a.out} the {total} bytes of {a.image} without the statement at {at}")


def strip(a):
    distinct(a.image, a.out)
    data = read(a.image)
    _, body = trailer(data, a.image)
    write(a.out, data[:body])
    print(f"fwstate.py: {a.out} the {body} ISO bytes of {a.image}")


def same(a):
    x, y = statement(read(a.a), a.a), statement(read(a.b), a.b)
    for k in ("key", "board", "version", "seq"):
        if x[k] != y[k]:
            fail(f"{a.a} {k} {x[k]}, {a.b} {k} {y[k]}")


def der_int(v):
    b = v.to_bytes(32, "big").lstrip(b"\0") or b"\0"
    if b[0] & 0x80:
        b = b"\0" + b
    return b"\x02" + bytes([len(b)]) + b


def check(a):
    st = read(a.statement)
    f = statement(st, a.statement)
    size, sha = head_sum(a.image) if a.head else sha256_file(a.image)
    if f["board"] != a.board or f["size"] != size or f["sha"] != sha:
        fail(f"{a.statement} is not a {a.board} statement over the {size} bytes of {a.image}")
    keys = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fw-keys")
    dirs = [keys, os.path.join(keys, "test")] if a.testkey else [keys]
    pub = [p for p in (os.path.join(d, f["key"] + ".pub") for d in dirs) if os.path.isfile(p) and not os.path.islink(p)]
    if not pub:
        fail(f"{a.statement} key {f['key']} is in no build/sign/fw-keys table{' or its test table' if a.testkey else ''}")
    point = bytes.fromhex(open(pub[0]).read().strip())
    spki = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200") + point
    r, s = int.from_bytes(st[-64:-32], "big"), int.from_bytes(st[-32:], "big")
    seq = der_int(r) + der_int(s)
    with tempfile.TemporaryDirectory() as d:
        paths = {k: os.path.join(d, k) for k in ("msg", "pub.der", "sig.der")}
        for k, v in (("msg", TAG + b"\0" + st[:-64]), ("pub.der", spki), ("sig.der", b"\x30" + bytes([len(seq)]) + seq)):
            with open(paths[k], "wb") as o:
                o.write(v)
        pem = openssl("pkey", "-pubin", "-inform", "DER", "-in", paths["pub.der"])
        with open(os.path.join(d, "pub.pem"), "wb") as o:
            o.write(pem)
        r = subprocess.run(["openssl", "dgst", "-sha256", "-verify", os.path.join(d, "pub.pem"), "-signature",
                            paths["sig.der"], paths["msg"]], capture_output=True)
    if r.returncode != 0:
        fail(f"{a.statement} signature does not verify")
    print(f"fwstate.py: {a.statement} checks over {a.image}, key {f['key']} version {f['version']} seq {f['seq']}")


def signed_by(key, tag, body):
    with tempfile.TemporaryDirectory() as d:
        msg = os.path.join(d, "msg")
        with open(msg, "wb") as f:
            f.write(tag + b"\0" + body)
        der = openssl("dgst", "-sha256", "-sign", key, msg)
        pub = os.path.join(d, "pub.pem")
        with open(pub, "wb") as f:
            f.write(openssl("pkey", "-in", key, "-pubout"))
        sigf = os.path.join(d, "sig.der")
        with open(sigf, "wb") as f:
            f.write(der)
        openssl("dgst", "-sha256", "-verify", pub, "-signature", sigf, msg)
    return raw_signature(der)


def pin_bytes(value):
    if not re.fullmatch(r"[0-9a-f]{32}", value):
        fail(f"pin {value!r}: want 32 lowercase hex")
    return bytes.fromhex(value)


def version_ok(v):
    return re.fullmatch(r"[A-Za-z0-9._+-]{1,64}", v) is not None and v[0] not in ".-" and ".." not in v


def changes_problem(b, own):
    if len(b) > NOTES_MAX:
        return f"over {NOTES_MAX} bytes"
    seen, last, run, at, n = [], None, 0, 0, 0
    while at < len(b):
        n += 1
        e = b.find(b"\n", at)
        if e < 0:
            return f"line {n} has no newline"
        v, sp, t = b[at:e].partition(b" ")
        at, v = e + 1, v.decode("latin-1")
        if not sp or not version_ok(v):
            return f"line {n} has no version"
        if not re.fullmatch(rb"[\x20-\x7e]{1,%d}" % CHANGE_TEXT, t) or t[:1] == b" " or t[-1:] == b" ":
            return f"line {n} text is not 1 to {CHANGE_TEXT} printable bytes"
        if n == 1 and own and v != own:
            return f"line {n} is not {own}"
        if v == last:
            run += 1
            if run > CHANGE_LINES:
                return f"{v} has more than {CHANGE_LINES} lines"
            continue
        if v in seen:
            return f"{v} is in two runs"
        seen.append(v)
        if len(seen) > CHANGE_VERSIONS:
            return f"more than {CHANGE_VERSIONS} versions"
        last, run = v, 1
    if own and not seen:
        return f"no line for {own}"
    return ""


def notes_of(path, own, pin, tag):
    with open(path, "rb") as f:
        b = f.read(NOTES_MAX + 1)
    why = changes_problem(b, own) or ("" if 1 <= len(b) <= NOTES_MAX else f"{len(b)} bytes, want 1 to {NOTES_MAX}")
    last = tag + 1
    for v in [] if why else dict.fromkeys(line.split(b" ", 1)[0].decode() for line in b.splitlines()):
        q = fwseq(v)
        if not pin < q <= tag or q >= last:
            why = f"{v} seq {q} is not newest first above the pin's {pin} and at most {own}'s {tag}"
            break
        last = q
    if why:
        fail(f"notes {path}: {why}")
    return b


def distinct(*paths):
    real = [os.path.realpath(p) for p in paths]
    if len(set(real)) != len(real):
        fail(f"two of these are one file: {' '.join(paths)}")


def changes_runs(path):
    body = read(path)
    if body and not body.endswith(b"\n"):
        fail(f"{path} does not end in a newline")
    runs = {}
    for n, line in enumerate(body[:-1].split(b"\n") if body else [], 1):
        why = changes_problem(line + b"\n", "").replace("line 1 ", "", 1)
        v = line.split(b" ", 1)[0].decode("latin-1")
        if not why and v in runs and list(runs)[-1] != v:
            why = f"{v} is in two runs"
        if not why and len(runs.get(v, [])) == CHANGE_LINES:
            why = f"{v} has more than {CHANGE_LINES} lines"
        if not why and v not in runs and fwseq(v) == 0:
            why = f"{v} gives no seq"
        if why:
            fail(f"{path}:{n}: {why}")
        runs.setdefault(v, []).append(line + b"\n")
    kp = os.path.join(os.path.dirname(path), "kinds.txt")
    if os.path.exists(kp):
        kb, seen = read(kp), set()
        if kb and not kb.endswith(b"\n"):
            fail(f"{kp} does not end in a newline")
        for n, line in enumerate(kb[:-1].split(b"\n") if kb else [], 1):
            v, _, k = line.decode("latin-1").partition(" ")
            if not version_ok(v):
                fail(f"{kp}:{n}: has no version")
            if k not in ("image", "player"):
                fail(f"{kp}:{n}: {v} kind {k!r}, want image or player")
            if v in seen:
                fail(f"{kp}:{n}: {v} twice")
            seen.add(v)
        for v in runs:
            if v not in seen:
                fail(f"{kp} has no line for {v}")
    return runs, {v: fwseq(v) for v in runs}


def imgchanges(a):
    distinct(a.changes, a.out)
    runs, seqs = changes_runs(a.changes)
    pick = sorted((v for v in runs if seqs[v] <= a.seq), key=lambda v: -seqs[v])[:CHANGE_VERSIONS]
    out = b"".join(b"".join(runs[v]) for v in pick)
    why = changes_problem(out, "") or ("" if len(out) <= NOTES_MAX else f"{len(out)} bytes, over {NOTES_MAX}")
    if why:
        fail(f"the changes at seq {a.seq}: {why}")
    write(a.out, out)
    print(f"fwstate.py: {a.out} {len(pick)} versions at or below seq {a.seq}, {len(out)} bytes")


def plnotes(a):
    distinct(a.changes, a.out)
    runs, seqs = changes_runs(a.changes)
    if a.version not in runs:
        fail(f"{a.changes} has no line for {a.version}")
    tag, pin = fwseq(a.version), fwseq(a.pin)
    if tag == 0 or pin == 0 or pin >= tag:
        fail(f"pin {a.pin} seq {pin} is not below {a.version}'s {tag}")
    pick = sorted((v for v in runs if pin < seqs[v] < tag), key=lambda v: -seqs[v])
    cut = pick[CHANGE_VERSIONS - 1 :]
    if cut:
        if not NOTES_CUT:
            fail(f"{1 + len(pick)} versions above {a.pin}, over {CHANGE_VERSIONS}: sign a newer image pin first")
        pick = pick[: CHANGE_VERSIONS - 1]
    out = b"".join(runs[a.version]) + b"".join(b"".join(runs[v]) for v in pick)
    why = changes_problem(out, a.version) or ("" if len(out) <= NOTES_MAX else f"{len(out)} bytes, over {NOTES_MAX}")
    if why:
        fail(f"the notes of {a.version}: {why}")
    write(a.out, out)
    print(f"fwstate.py: {a.out} {a.version} over {a.pin}, {1 + len(pick)} versions, {len(out)} bytes")
    if cut:
        print(f"fwstate.py: {a.out} leaves out {' '.join(cut)}")


def plsign(a):
    distinct(a.key, a.elf, a.notes, a.out, *([a.helper] if a.helper else []))
    if a.gl != (a.helper is not None):
        fail("--helper goes with --gl, and --gl with --helper")
    form = r"v([0-9]+)\.([0-9]+)\.([0-9]+)(\.[0-9]+)?"
    v, p = re.fullmatch(form, a.version), re.fullmatch(form, a.pinver)
    if not v or not v[4] and v[3] == "0":
        fail(f"version {a.version!r}: want a player update vX.Y.Z with Z above 0 or a hotfix vX.Y.Z.N")
    if not p:
        fail(f"pin version {a.pinver!r}: want vX.Y.Z or vX.Y.Z.N")
    n, q = fwseq(a.version), fwseq(a.pinver)
    if n == 0:
        fail(f"version {a.version} gives no seq")
    if n < 5000000:
        fail(f"version {a.version} seq {n} is under 5000000, the player update line starts at the v0.5 image line")
    if a.seq != n:
        fail(f"seq {a.seq} is not fwseq.sh's {n} for {a.version}")
    if q == 0:
        fail(f"pin version {a.pinver} gives no seq")
    if q >= n:
        fail(f"pin version {a.pinver} seq {q} is not below {a.version}'s {n}")
    if q // 1000000 != n // 1000000:
        fail(f"pin version {a.pinver} is not of {a.version}'s image line {n // 1000000}")
    head = text("board", a.board, 16) + text("version", a.version, 64) + struct.pack("<I", a.seq)
    pin = pin_bytes(a.pin) + text("pin version", a.pinver, 64)
    notes = notes_of(a.notes, a.version, q, n)
    size, sha = sha256_file(a.elf)
    hsize, hsha = sha256_file(a.helper) if a.gl else (0, b"")
    if a.gl and not 1 <= hsize <= HELPER_MAX:
        fail(f"helper {a.helper} is {hsize} bytes, want 1 to {HELPER_MAX}")
    point = public_point(a.key)
    kid = hashlib.sha256(point).digest()[:8]
    body = ((b"FNPLSIG2" if a.gl else b"FNPLSIG1") + kid + head + pin + struct.pack("<Q", size) + sha +
            struct.pack("<H", len(notes)) + hashlib.sha256(notes).digest())
    if a.gl:
        body += struct.pack("<Q", hsize) + hsha
    write(a.out, body + signed_by(a.key, PL_TAG, body))
    print(f"fwstate.py: {a.out} key {kid.hex()} board {a.board} version {a.version} seq {a.seq} pin {a.pin} "
          f"pin version {a.pinver} size {size} sha256 {sha.hex()} notes {len(notes)}" +
          (f" helper {hsize} sha256 {hsha.hex()}" if a.gl else ""))


def unique(pairs):
    out = {}
    for k, v in pairs:
        if k in out:
            raise ValueError(f"key {k!r} twice")
        out[k] = v
    return out


def stamp(v, what):
    if not isinstance(v, str) or not re.fullmatch(r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z", v):
        fail(f"{what} {v!r} is not a UTC stamp")
    try:
        return datetime.datetime.strptime(v, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=datetime.timezone.utc)
    except ValueError:
        fail(f"{what} {v!r} is not a UTC stamp")


def feed_built(body, path, published):
    if len(body) > LIST_MAX:
        fail(f"{path} is {len(body)} bytes, over {LIST_MAX}")
    try:
        f = json.loads(body, object_pairs_hook=unique)
    except ValueError as e:
        fail(f"{path} is not JSON with one of each key: {e}")
    if not isinstance(f, dict) or f.get("format") != "player-1":
        fail(f"{path} is not a player-1 list")
    built, last = stamp(f.get("built"), f"{path} built"), stamp(published, "the published built")
    if built <= last:
        fail(f"{path} built {f['built']} is not above the published list's {published}")
    if built > datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(minutes=5):
        fail(f"{path} built {f['built']} is ahead of this host's clock")
    return f["built"]


def feedbuilt(a):
    built = feed_built(read(a.list), a.list, a.published)
    print(f"fwstate.py: {a.list} built {built}, above the published {a.published}")


def feed_file(point, body, sig):
    return hashlib.sha256(point).digest()[:8] + sig if verifies(point, FEED_TAG, body, sig) else None


def feedsign(a):
    distinct(a.list, a.key, a.out)
    body = read(a.list)
    built = feed_built(body, a.list, a.published)
    sign = os.path.dirname(os.path.abspath(__file__))
    point = public_point(a.key)
    kid = hashlib.sha256(point).digest()[:8]
    if a.test:
        keys = os.path.join(sign, "feed-keys", "test")
    else:
        keys = os.path.join(sign, "feed-keys")
        rows = [line.split() for line in read(os.path.join(sign, "keys.txt")).decode().splitlines()]
        row = [w[2:] for w in rows if len(w) == 4 and w[1] == kid.hex()]
        if row != [["feed", "sign"]]:
            fail(f"the key {kid.hex()} is not the feed sign key in keys.txt")
    pub = os.path.join(keys, kid.hex() + ".pub")
    if os.path.islink(pub) or not os.path.isfile(pub) or read(pub).decode().strip() != point.hex():
        fail(f"the key {kid.hex()} of {a.key} is not {pub}")
    out = feed_file(point, body, signed_by(a.key, FEED_TAG, body))
    if out is None:
        fail(f"the signature over {a.list} does not verify with {pub}")
    write(a.out, out)
    print(f"fwstate.py: {a.out} key {kid.hex()} over {a.list}, built {built}, {len(body)} bytes "
          f"sha256 {hashlib.sha256(body).hexdigest()}")


def plparse(b):
    if len(b) > STATEMENT_MAX or b[:8] not in (b"FNPLSIG1", b"FNPLSIG2"):
        return None
    gl = b[:8] == b"FNPLSIG2"
    f = {"key": b[8:16].hex()}
    at = 16

    def label(k, cap):
        nonlocal at
        n = b[at] if at < len(b) else -1
        v = b[at + 1 : at + 1 + n]
        if not 1 <= n <= cap or len(v) != n or not re.fullmatch(rb"[\x21-\x7e]+", v):
            return False
        f[k] = v.decode()
        at += 1 + n
        return True

    if not label("board", 16) or not label("version", 64) or at + 20 > len(b):
        return None
    f["seq"], f["pin"] = struct.unpack_from("<I", b, at)[0], b[at + 4 : at + 20].hex()
    at += 20
    if not label("pinver", 64) or len(b) != at + 8 + 32 + 2 + 32 + (40 if gl else 0) + 64:
        return None
    f["size"] = struct.unpack_from("<Q", b, at)[0]
    f["sha"] = b[at + 8 : at + 40]
    f["notes_size"] = struct.unpack_from("<H", b, at + 40)[0]
    f["notes_sha"] = b[at + 42 : at + 74]
    f["helper_size"] = struct.unpack_from("<Q", b, at + 74)[0] if gl else 0
    f["helper_sha"] = b[at + 82 : at + 114] if gl else b""
    if gl and not 1 <= f["helper_size"] <= HELPER_MAX:
        return None
    return f if 1 <= f["notes_size"] <= NOTES_MAX else None


def plstatement(b, what):
    f = plparse(b)
    if f is None:
        fail(f"{what} is not an FNPLSIG1 or FNPLSIG2 statement")
    return f


def plshow(a):
    f = plstatement(read(a.statement), a.statement)
    gl = [f["helper_size"], f["helper_sha"].hex()] if f["helper_size"] else []
    print(f["key"], f["board"], f["version"], f["seq"], f["pin"], f["pinver"], f["size"], f["sha"].hex(),
          f["notes_size"], f["notes_sha"].hex(), *gl)


def plembed(a):
    distinct(a.elf, a.statement, a.notes, a.out, *([a.helper] if a.helper is not None else []))
    size, sha = sha256_file(a.elf)
    s = read(a.statement)
    f = plstatement(s, a.statement)
    notes = read(a.notes)
    helper = read(a.helper) if a.helper is not None else b""
    if f["size"] != size or f["sha"] != sha:
        fail(f"{a.statement} is not a statement over the {size} bytes of {a.elf}")
    if f["notes_size"] != len(notes) or f["notes_sha"] != hashlib.sha256(notes).digest():
        fail(f"{a.statement} is not a statement over the notes {a.notes}")
    if (a.helper is not None) != (f["helper_size"] > 0):
        fail(f"{a.statement} is {'an FNPLSIG2' if f['helper_size'] else 'an FNPLSIG1'} statement: "
             f"--helper goes with FNPLSIG2 only")
    if f["helper_size"] and (f["helper_size"] != len(helper) or f["helper_sha"] != hashlib.sha256(helper).digest()):
        fail(f"{a.statement} is not a statement over the helper {a.helper}")
    write(a.out, read(a.elf) + notes + helper + s + struct.pack("<I", len(s)) + PL_END)
    print(f"fwstate.py: {a.out} {a.elf} with its notes{', helper' if helper else ''} and statement, "
          f"{size + len(notes) + len(helper) + len(s) + 12} bytes")


def plstrip(a):
    distinct(a.file, a.elf, a.notes, *([a.helper] if a.helper is not None else []))
    data = read(a.file)
    n = struct.unpack_from("<I", data, len(data) - 12)[0] if len(data) >= 12 and data[-8:] == PL_END else -1
    if not 0 <= n <= min(STATEMENT_MAX, len(data) - 12):
        fail(f"{a.file} has no FNPLEND1 trailer")
    f = plstatement(data[-12 - n : -12], a.file)
    if (a.helper is not None) != (f["helper_size"] > 0):
        fail(f"{a.file} holds {'an FNPLSIG2' if f['helper_size'] else 'an FNPLSIG1'} statement: "
             f"--helper goes with FNPLSIG2 only")
    cut = len(data) - 12 - n - f["notes_size"] - f["helper_size"]
    at = max(cut, 0)
    elf, notes = data[:at], data[at : at + f["notes_size"]]
    helper = data[at + f["notes_size"] : len(data) - 12 - n]
    if cut < 0 or len(elf) != f["size"] or hashlib.sha256(elf).digest() != f["sha"]:
        fail(f"{a.file}: the ELF is not its statement's")
    if hashlib.sha256(notes).digest() != f["notes_sha"]:
        fail(f"{a.file}: the notes are not its statement's")
    if f["helper_size"] and hashlib.sha256(helper).digest() != f["helper_sha"]:
        fail(f"{a.file}: the helper is not its statement's")
    write(a.elf, elf)
    write(a.notes, notes)
    if a.helper is not None:
        write(a.helper, helper)
    print(f"fwstate.py: {a.file} gives {a.elf} ({len(elf)} bytes) and {a.notes} ({len(notes)} bytes)" +
          (f" and {a.helper} ({len(helper)} bytes)" if a.helper is not None else ""))


def iso_id(a):
    with open(a.image, "rb") as f:
        def at(sector, n):
            f.seek(sector * 2048)
            b = f.read(n)
            if len(b) != n:
                fail(f"{a.image} ends inside sector {sector}")
            return b

        root = None
        for s in range(16, 32):
            vd = at(s, 2048)
            if vd[1:6] != b"CD001" or vd[0] == 255:
                break
            if vd[0] == 2 and vd[88:90] == b"%/" and vd[90] in b"@CE":
                root = struct.unpack_from("<I", vd, 158)[0], struct.unpack_from("<I", vd, 166)[0]
                break
        if not root or not 0 < root[1] <= 1 << 16:
            fail(f"{a.image} has no Joliet root")
        d = at(root[0], root[1])
        i = 0
        while i < len(d):
            n = d[i]
            if n == 0:
                i = (i // 2048 + 1) * 2048
                continue
            if n < 34 or i + n > len(d) or i % 2048 + n > 2048:
                fail(f"{a.image} has a bad root record")
            name = d[i + 33 : i + 33 + min(d[i + 32], n - 33)].decode("utf-16-be", errors="replace").split(";")[0]
            lba, size = struct.unpack_from("<I", d, i + 2)[0], struct.unpack_from("<I", d, i + 10)[0]
            if name == "funeos.id" and not d[i + 25] & 2:
                if size > 4096:
                    fail(f"{a.image} funeos.id over 4096 bytes")
                sys.stdout.write(at(lba, size).decode(errors="replace"))
                return
            i += n
    fail(f"{a.image} has no funeos.id")


def upt_id(a):
    distinct(a.image, *([a.system] if a.system else []))
    if not os.path.isdir(a.work):
        fail(f"no dir {a.work}")
    with open(a.image, "rb") as f:
        h = f.read(4096)
        total = os.fstat(f.fileno()).st_size
        if len(h) != 4096 or h[:8] != b"FNA105U1" or struct.unpack_from("<II", h, 8) != (2, 5):
            fail(f"{a.image} is no container v2 (FNA105U1, 5 entries)")
        if struct.unpack_from("<I", h, 4092)[0] != zlib.crc32(h[:4092]):
            fail(f"{a.image} header CRC differs")
        ents = [struct.unpack_from("<16sQQ32s", h, 24 + 64 * i) for i in range(5)]
        name, off, size, sha = ents[0]
        if name.rstrip(b"\0") != b"system" or off != 4096 or not 0 < size <= total - off:
            fail(f"{a.image} has no system entry 0")
        end = 4096
        for _, o, n, _ in sorted(ents, key=lambda e: e[1]):
            if o < end or o + n > total:
                fail(f"{a.image} has an entry outside the file or over another")
            end = o + n
        with tempfile.TemporaryDirectory(dir=a.work) as d:
            img = a.system or os.path.join(d, "system.img")
            hs, left = hashlib.sha256(), size
            try:
                fd = os.open(img, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644)
            except FileExistsError:
                fail(f"{img} exists: read it, then remove it")
            with os.fdopen(fd, "wb") as o:
                while left:
                    b = f.read(min(left, 1 << 20))
                    if not b:
                        break
                    hs.update(b)
                    o.write(b)
                    left -= len(b)
            if left or hs.digest() != sha:
                os.unlink(img)
                fail(f"{a.image}: the system entry is not its sha256")
            r = os.path.join(d, "r")
            keys = ("board", "version", "seq", "build")
            try:
                u = subprocess.run(["unsquashfs", "-q", "-d", r, img, *(f"etc/funeos/{k}" for k in keys)],
                                   stdin=subprocess.DEVNULL, capture_output=True)
            except OSError as e:
                fail(f"unsquashfs does not run: {e.strerror}")
            if u.returncode != 0:
                fail(f"unsquashfs refuses the system.img of {a.image}: " + u.stderr.decode(errors="replace").strip())
            for q in (r, os.path.join(r, "etc"), os.path.join(r, "etc", "funeos")):
                if os.path.islink(q) or not os.path.isdir(q):
                    fail(f"the system.img of {a.image} has no etc/funeos dir")
            v = {}
            for k in keys:
                q = os.path.join(r, "etc", "funeos", k)
                if not os.path.lexists(q):
                    fail(f"the system.img of {a.image} has no etc/funeos/{k}")
                ok = os.path.isfile(q) and not os.path.islink(q) and os.path.getsize(q) <= 64
                t = read(q).rstrip(b"\n") if ok else b""
                if not re.fullmatch(rb"[\x21-\x7e]+", t):
                    fail(f"the system.img of {a.image} has an etc/funeos/{k} that is no file of one printable value")
                v[k] = t.decode()
    s = struct.unpack_from("<Q", h, 16)[0]
    if v["seq"] != str(s):
        fail(f"{a.image} head seq {s}, its etc/funeos/seq {v['seq']}")
    print(f"board {v['board']}\nversion {v['version']}\nseq {v['seq']}\nbuild {v['build']}\nsystem {sha.hex()}")


def raw(a):
    distinct(a.key, a.body, a.out)
    with open(a.body, "rb") as f:
        body = f.read()
    if not body.startswith(b"FNSVCST2") or len(body) < 16:
        fail(f"{a.body} is not an FNSVCST2 statement")
    point = public_point(a.key)
    kid = hashlib.sha256(point).digest()[:8]
    if body[8:16] != kid:
        fail(f"{a.body} names key {body[8:16].hex()}, the key file is {kid.hex()}")
    with tempfile.TemporaryDirectory() as d:
        msg = os.path.join(d, "msg")
        with open(msg, "wb") as f:
            f.write(SVC_TAG + b"\0" + body)
        der = openssl("dgst", "-sha256", "-sign", a.key, msg)
        sig = raw_signature(der)
        pub = os.path.join(d, "pub.pem")
        with open(pub, "wb") as f:
            f.write(openssl("pkey", "-in", a.key, "-pubout"))
        sigf = os.path.join(d, "sig.der")
        with open(sigf, "wb") as f:
            f.write(der)
        openssl("dgst", "-sha256", "-verify", pub, "-signature", sigf, msg)
    write(a.out, sig)
    print(f"fwstate.py: {a.out} key {kid.hex()} statement sha256 {hashlib.sha256(body).hexdigest()}")


def test_key(a):
    d = hashlib.sha256(a.seed.encode()).digest()
    der = bytes.fromhex("30310201010420") + d + bytes.fromhex("a00a") + P256_DER
    pem = openssl("ec", "-inform", "DER", "-outform", "PEM", data=der)
    fd = os.open(a.out, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(pem)


EC_P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
EC_N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
EC_G = (0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
        0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5)


def ec_add(p, q):
    if p is None or q is None:
        return p or q
    if p[0] == q[0] and (p[1] + q[1]) % EC_P == 0:
        return None
    if p == q:
        m = (3 * p[0] * p[0] - 3) * pow(2 * p[1], -1, EC_P) % EC_P
    else:
        m = (q[1] - p[1]) * pow(q[0] - p[0], -1, EC_P) % EC_P
    x = (m * m - p[0] - q[0]) % EC_P
    return x, (m * (p[0] - x) - p[1]) % EC_P


def ec_mul(k, p):
    out = None
    while k:
        if k & 1:
            out = ec_add(out, p)
        p = ec_add(p, p)
        k >>= 1
    return out


def fixed_sign(d, msg, want):
    z = int.from_bytes(hashlib.sha256(msg).digest(), "big")
    for i in range(1 << 16):
        k = int.from_bytes(hashlib.sha256(d.to_bytes(32, "big") + msg + i.to_bytes(4, "big")).digest(), "big") % EC_N
        r = ec_mul(k, EC_G)[0] % EC_N if k else 0
        s = pow(k, -1, EC_N) * (z + r * d) % EC_N if r else 0
        if s and want(r.to_bytes(32, "big"), s.to_bytes(32, "big")):
            return r.to_bytes(32, "big") + s.to_bytes(32, "big")
    fail("no nonce gives the signature shape")


def verifies(point, tag, body, sig):
    spki = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200") + point
    seq = der_int(int.from_bytes(sig[:32], "big")) + der_int(int.from_bytes(sig[32:], "big"))
    with tempfile.TemporaryDirectory() as d:
        paths = {k: os.path.join(d, k) for k in ("msg", "pub.der", "sig.der", "pub.pem")}
        for k, v in (("msg", tag + b"\0" + body), ("pub.der", spki), ("sig.der", b"\x30" + bytes([len(seq)]) + seq)):
            with open(paths[k], "wb") as o:
                o.write(v)
        with open(paths["pub.pem"], "wb") as o:
            o.write(openssl("pkey", "-pubin", "-inform", "DER", "-in", paths["pub.der"]))
        r = subprocess.run(["openssl", "dgst", "-sha256", "-verify", paths["pub.pem"], "-signature", paths["sig.der"],
                            paths["msg"]], capture_output=True)
    return r.returncode == 0


def fwseq(version):
    r = subprocess.run(["bash", os.path.join(os.path.dirname(os.path.abspath(__file__)), "fwseq.sh"), version],
                       capture_output=True, text=True)
    if r.returncode != 0 or not re.fullmatch(r"[0-9]+\n", r.stdout):
        fail(f"fwseq.sh {version!r} failed: {r.stderr.strip()}")
    return int(r.stdout)


def plvectors(a):
    keys, points = {}, {}
    with tempfile.TemporaryDirectory() as d:
        for seed in ("funeos-fw-test-1", "funeos-fw-test-2", "funeos-fwother-test-1", "funeos-feed-test-1"):
            pem = os.path.join(d, seed + ".pem")
            test_key(argparse.Namespace(seed=seed, out=pem))
            point = public_point(pem)
            k = int.from_bytes(hashlib.sha256(seed.encode()).digest(), "big")
            if ec_mul(k, EC_G) != (int.from_bytes(point[1:33], "big"), int.from_bytes(point[33:], "big")):
                fail(f"{seed}: openssl and the scalar multiply give other points")
            keys[seed] = k
            points[seed] = point
    kid = {s: hashlib.sha256(p).digest()[:8] for s, p in points.items()}
    elf = b"\x7f" * 4096
    sha = hashlib.sha256(elf).digest()
    pinver = "v0.5.0"
    pin = hashlib.md5(pinver.encode()).digest()
    seq = fwseq("v0.5.1")

    def label(v):
        return bytes([len(v)]) + v

    notes = b"v0.5.1 Player fixes\n"
    snotes = {"hotfix": b"v0.5.1.1 Clock fix\n" + notes, "hotfix-z0": b"v0.5.0.1 Clock fix\n"}

    def body(board=b"v1", version=b"v0.5.1", n=seq, pv=pinver.encode(), seed="funeos-fw-test-1", nb=notes, ns=None):
        return (b"FNPLSIG1" + kid[seed] + label(board) + label(version) + struct.pack("<I", n) + pin + label(pv) +
                struct.pack("<Q", len(elf)) + sha + struct.pack("<H", len(nb) if ns is None else ns) +
                hashlib.sha256(nb).digest())

    def low(b):
        return 0 < b[0] < 0x80

    def signed(b, want=lambda r, s: low(r) and low(s), seed="funeos-fw-test-1", tag=PL_TAG):
        return b + fixed_sign(keys[seed], tag + b"\0" + b, want)

    plain = signed(body())
    pb, ps = plain[:-64], plain[-64:]
    high = (EC_N - int.from_bytes(ps[32:], "big")).to_bytes(32, "big")
    fwbody = b"FNFWSIG1" + kid["funeos-fw-test-1"] + label(b"v1") + label(b"v0.5.1") + struct.pack("<IQ", seq, len(elf))
    flip = bytearray(pb)
    flip[pb.index(b"v0.5.1") + 5] ^= 1
    cases = [
        ("ok", "plain", plain),
        ("ok", "hotfix", signed(body(version=b"v0.5.1.1", n=fwseq("v0.5.1.1"), nb=snotes["hotfix"]))),
        ("ok", "hotfix-z0", signed(body(version=b"v0.5.0.1", n=fwseq("v0.5.0.1"), nb=snotes["hotfix-z0"]))),
        ("ok", "key2", signed(body(seed="funeos-fw-test-2"), seed="funeos-fw-test-2")),
        ("ok", "r-high", signed(pb, lambda r, s: r[0] >= 0x80 and low(s))),
        ("ok", "r-lead0", signed(pb, lambda r, s: r[0] == 0 and low(s))),
        ("ok", "s-high", pb + ps[:32] + high),
        ("ok", "s-lead0", signed(pb, lambda r, s: low(r) and s[0] == 0)),
        ("signature", "r-zero", pb + bytes(32) + ps[32:]),
        ("signature", "s-zero", pb + ps[:32] + bytes(32)),
        ("signature", "r-n", pb + EC_N.to_bytes(32, "big") + ps[32:]),
        ("signature", "s-n", pb + ps[:32] + EC_N.to_bytes(32, "big")),
        ("signature", "s-max", pb + ps[:32] + b"\xff" * 32),
        ("signature", "flip", bytes(flip) + ps),
        ("signature", "swap", pb + ps[32:] + ps[:32]),
        ("signature", "fwtag", signed(pb, tag=TAG)),
        ("key", "unknown", signed(body(seed="funeos-fwother-test-1"), seed="funeos-fwother-test-1")),
        ("key", "feedkey", signed(body(seed="funeos-feed-test-1"), seed="funeos-feed-test-1")),
        ("layout", "fwsig", signed(fwbody + sha, tag=TAG)),
        ("layout", "version65", signed(body(version=b"v" + b"a" * 64))),
        ("layout", "version-ctl", signed(body(version=b"v0.5.1\x01"))),
        ("layout", "version-empty", signed(body(version=b""))),
        ("layout", "board-empty", signed(body(board=b""))),
        ("layout", "board17", signed(body(board=b"v" * 17))),
        ("layout", "pinver-empty", signed(body(pv=b""))),
        ("layout", "pinver65", signed(body(pv=b"v" + b"a" * 64))),
        ("layout", "notes0", signed(body(ns=0))),
        ("layout", "notes8193", signed(body(ns=NOTES_MAX + 1))),
        ("layout", "long", plain + b"\0"),
        ("layout", "short", plain[:-1]),
    ]
    more = b"".join(b"v0.5.0.%d Fix %d\n" % (i, i) for i in range(15, 0, -1))
    ncases = [
        ("ok", "plain", notes),
        ("ok", "three", notes + b"v0.5.1 Clock fix\nv0.5.1 Scrobbling fixes\n"),
        ("ok", "sixteen", notes + more),
        ("bad", "version", notes + b"v0..1 Fix\n"),
        ("bad", "two-runs", notes + b"v0.5.0.1 Fix\nv0.5.1 Fix\n"),
        ("bad", "four", notes * 4),
        ("bad", "seventeen", notes + b"v0.5.0.16 Fix 16\n" + more),
        ("bad", "text41", b"v0.5.1 " + b"a" * 41 + b"\n"),
        ("bad", "lead-space", b"v0.5.1  Player fixes\n"),
        ("bad", "trail-space", b"v0.5.1 Player fixes \n"),
        ("bad", "byte", b"v0.5.1 Player\x7ffixes\n"),
        ("bad", "no-newline", notes[:-1]),
        ("bad", "own", b"v0.5.0.1 Fix\n" + notes),
    ]
    feed = b'{"format": "player-1", "built": "2026-12-01T00:00:00Z", "release": [], "early": []}\n'
    feed_built(feed, "the vector feed", "1970-01-01T00:00:00Z")
    fk = "funeos-feed-test-1"
    fcases = [("ok", "signed", fk, FEED_TAG), ("signature", "playertag", fk, PL_TAG),
              ("key", "fwkey", "funeos-fw-test-1", FEED_TAG)]
    bad_n = bytearray(notes)
    bad_n[-2] ^= 1
    files = [("size", "short", 0, plain + struct.pack("<I", len(plain)) + PL_END),
             ("size", "notes-sha", len(elf), bytes(bad_n) + plain + struct.pack("<I", len(plain)) + PL_END)]
    table = {kid[k].hex(): points[k] for k in ("funeos-fw-test-1", "funeos-fw-test-2")}
    fnpl = elf + notes + plain + struct.pack("<I", len(plain)) + PL_END
    out = [f"elf {len(elf)} 7f {sha.hex()}", f"notes {len(notes)} {hashlib.sha256(notes).hexdigest()} {notes.hex()}",
           f"pin {pin.hex()} {pinver}"]
    out += [f"key {kid[k].hex()} {points[k].hex()} {k}" for k in ("funeos-fw-test-1", "funeos-fw-test-2")]
    out.append(f"feedkey {kid[fk].hex()} {points[fk].hex()} {fk}")
    out.append(f"fnpl {len(fnpl)} {hashlib.sha256(fnpl).hexdigest()}")

    def verdict(b):
        f = plparse(b)
        if f is None:
            return "layout"
        if f["key"] not in table:
            return "key"
        return "ok" if verifies(table[f["key"]], PL_TAG, b[:-64], b[-64:]) else "signature"

    for want, name, b in cases:
        got = verdict(b)
        if got != want:
            fail(f"{name} reads {got}, want {want}")
        out.append(f"{got} {name} {b.hex()}")
    for want, name, b in ncases:
        got = "bad" if changes_problem(b, "v0.5.1") else "ok"
        if got != want:
            fail(f"notes {name} reads {got}, want {want}")
        out.append(f"n{got} {name} {b.hex()}")
    for name, b in snotes.items():
        out.append(f"snotes {name} {len(b)} {hashlib.sha256(b).hexdigest()} {b.hex()}")
    for want, name, at, rest in files:
        got = fnpl_verdict(elf[:at] + rest, table)
        if got != want:
            fail(f"file {name} reads {got}, want {want}")
        out.append(f"file {got} {name} {at} {rest.hex()}")
    for want, name, seed, tag in fcases:
        sig = fixed_sign(keys[seed], tag + b"\0" + feed, lambda r, s: low(r) and low(s))
        if kid[seed] != kid[fk]:
            got = "key"
        else:
            got = "ok" if feed_file(points[fk], feed, sig) is not None else "signature"
        if got != want:
            fail(f"feed {name} reads {got}, want {want}")
        out.append(f"feed {got} {name} {feed.hex()} {(kid[seed] + sig).hex()}")
    img = bytes(4096)
    isig = signed(b"FNFWSIG1" + kid["funeos-fw-test-1"] + label(b"v1") + label(b"v0.5.0") +
                  struct.pack("<IQ", fwseq("v0.5.0"), len(img)) + hashlib.sha256(img).digest(), tag=TAG)

    def hexsha(b):
        return hashlib.sha256(b).hexdigest()

    day = "2026-12-01T00:00:00Z"
    good = {"format": "player-1", "built": "2026-12-02T00:00:00Z",
            "release": [{"version": "v0.5.0", "seq": fwseq("v0.5.0"), "kind": "image", "published": day,
                         "promoted": day, "notes": ["Player updates without a full flash"],
                         "boards": {"v1": {"size": len(img), "sha256": hexsha(img), "sigSize": len(isig),
                                           "sigSha256": hexsha(isig)}}}],
            "early": [{"version": "v0.5.1", "seq": seq, "kind": "player", "published": day, "notes": ["Player fixes"],
                       "boards": {"v1": {"image": pinver, "pin": pin.hex(), "size": len(fnpl), "sha256": hexsha(fnpl),
                                         "sigSize": len(plain), "sigSha256": hexsha(plain)}}}]}

    def dump(o):
        return (json.dumps(o, indent=2) + "\n").encode()

    def edit(fn):
        o = json.loads(dump(good))
        fn(o, o["release"][0], o["early"][0], o["release"][0]["boards"]["v1"], o["early"][0]["boards"]["v1"])
        return dump(o)

    def twice(old, new):
        b = dump(good)
        if b.count(old.encode()) != 1:
            fail(f"the vector list holds {old} other than once")
        return b.replace(old.encode(), f"{old}, {new}".encode())

    def kept(o, i, p, ib, pb):
        line = {k: v for k, v in i.items() if k != "promoted"}
        p.update(version="v0.6.1", seq=fwseq("v0.6.1"))
        pb.update(image="v0.6.0")
        o["early"].append(dict(line, version="v0.6.0", seq=fwseq("v0.6.0")))

    form, rule, kinds, notes_rule = ("is not format player-1", "is not a UTC stamp", "want image or player",
                                     "notes are not")
    lcases = [
        ("ok", "entries", "", dump(good)),
        ("ok", "kept-image", "", edit(kept)),
        ("bad", "early-two", "early entries", edit(lambda o, i, p, ib, pb: o.update(
            early=[dict(i, version="v0.6.0", seq=fwseq("v0.6.0")),
                   dict(i, version="v0.5.1.1", seq=fwseq("v0.5.1.1"))]))),
        ("bad", "format-1", form, edit(lambda o, i, p, ib, pb: o.update(format=1))),
        ("bad", "format-name", form, edit(lambda o, i, p, ib, pb: o.update(format="player-2"))),
        ("bad", "built-form", rule, edit(lambda o, i, p, ib, pb: o.update(built="2026-12-02 00:00:00"))),
        ("bad", "built-date", rule, edit(lambda o, i, p, ib, pb: o.update(built="2026-02-30T00:00:00Z"))),
        ("bad", "version", "outside fwseq.sh's rule", edit(lambda o, i, p, ib, pb: p.update(version="v0.5.01"))),
        ("bad", "seq", f"want {seq}", edit(lambda o, i, p, ib, pb: p.update(seq=5001))),
        ("bad", "seq-string", f"want {seq}", edit(lambda o, i, p, ib, pb: p.update(seq=str(seq)))),
        ("bad", "twice", "twice", edit(lambda o, i, p, ib, pb: o["release"].append(i))),
        ("bad", "channels", "twice", edit(lambda o, i, p, ib, pb: o.update(early=[i]))),
        ("bad", "size-string", "not an integer", edit(lambda o, i, p, ib, pb: pb.update(size=str(len(fnpl))))),
        ("bad", "sigsize-float", "not an integer", edit(lambda o, i, p, ib, pb: ib.update(sigSize=float(len(isig))))),
        ("bad", "size-missing", "not an integer", edit(lambda o, i, p, ib, pb: pb.pop("size"))),
        ("bad", "hash-upper", "not 64 hex", edit(lambda o, i, p, ib, pb: pb.update(sha256=hexsha(fnpl).upper()))),
        ("bad", "sigsha-missing", "not 64 hex", edit(lambda o, i, p, ib, pb: ib.pop("sigSha256"))),
        ("ok", "kind-image", "", edit(lambda o, i, p, ib, pb: p.update(
            version="v0.5.4", seq=fwseq("v0.5.4"), kind="image",
            boards={"v1": {k: x for k, x in pb.items() if k not in ("pin", "image")}}))),
        ("ok", "kind-player", "", edit(lambda o, i, p, ib, pb: p.update(
            version="v0.5.4", seq=fwseq("v0.5.4"), kind="player"))),
        ("bad", "kind-other", kinds, edit(lambda o, i, p, ib, pb: p.update(kind="package"))),
        ("bad", "kind-missing", kinds, edit(lambda o, i, p, ib, pb: i.pop("kind"))),
        ("bad", "notes-41", notes_rule, edit(lambda o, i, p, ib, pb: p.update(notes=["a" * 41]))),
        ("bad", "notes-space", notes_rule, edit(lambda o, i, p, ib, pb: p.update(notes=["Player fixes "]))),
        ("bad", "notes-byte", notes_rule, edit(lambda o, i, p, ib, pb: p.update(notes=["Player fix" + chr(0xE9)]))),
        ("bad", "notes-newline", notes_rule, edit(lambda o, i, p, ib, pb: p.update(notes=["Player\nfixes"]))),
        ("bad", "notes-four", notes_rule, edit(lambda o, i, p, ib, pb: p.update(notes=["Player fixes"] * 4))),
        ("bad", "notes-zero", notes_rule, edit(lambda o, i, p, ib, pb: p.update(notes=[]))),
        ("bad", "notes-missing", notes_rule, edit(lambda o, i, p, ib, pb: i.pop("notes"))),
        ("bad", "pin-upper", "pin is not", edit(lambda o, i, p, ib, pb: pb.update(pin=pin.hex().upper()))),
        ("bad", "pin-missing", "pin is not", edit(lambda o, i, p, ib, pb: pb.pop("pin"))),
        ("bad", "image-above", "is not a version below", edit(lambda o, i, p, ib, pb: pb.update(image="v0.5.2"))),
        ("bad", "image-line", "is not a version below", edit(lambda o, i, p, ib, pb: pb.update(image="v0.4.5"))),
        ("bad", "image-missing", "is not a version below", edit(lambda o, i, p, ib, pb: pb.pop("image"))),
        ("bad", "board-empty", "printable bytes", edit(lambda o, i, p, ib, pb: p.update(boards={"": pb}))),
        ("bad", "board17", "printable bytes", edit(lambda o, i, p, ib, pb: p.update(boards={"v" * 17: pb}))),
        ("bad", "board-space", "printable bytes", edit(lambda o, i, p, ib, pb: p.update(boards={"v 1": pb}))),
        ("bad", "dup-deep", "one of each key",
         twice(f'"pin": "{pin.hex()}"', f'"pin": "{hashlib.md5(b"v0.5.1").hexdigest()}"')),
        ("bad", "dup-top", "one of each key",
         twice('"built": "2026-12-02T00:00:00Z"', '"built": "2026-12-03T00:00:00Z"')),
        ("bad", "no-image", "no image entry of its line", edit(lambda o, i, p, ib, pb: o.update(release=[]))),
    ]
    feed_built(lcases[0][3], "the vector list with entries", "1970-01-01T00:00:00Z")
    fwlist = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "release", "fwlist.py")
    with tempfile.TemporaryDirectory() as d:
        for want, name, why, b in lcases:
            sig = fixed_sign(keys[fk], FEED_TAG + b"\0" + b, lambda r, s: low(r) and low(s))
            if feed_file(points[fk], b, sig) is None:
                fail(f"feed {name}: the signature does not verify")
            path = os.path.join(d, name)
            with open(path, "wb") as f:
                f.write(b)
            r = subprocess.run(["python3", fwlist, "player-check", path], capture_output=True, text=True)
            got = "ok" if r.returncode == 0 else "bad"
            if got != want or why not in r.stderr:
                fail(f"feed {name} reads {got} ({r.stderr.strip()}), want {want} by {why!r}")
            out.append(f"feed {got} {name} {b.hex()} {(kid[fk] + sig).hex()}")
    if fnpl_verdict(fnpl, table) != "ok":
        fail("the fnpl does not read ok")
    helper = b"\x7e" * 4096
    hsha = hashlib.sha256(helper).digest()

    def gbody(hs=len(helper), magic=b"FNPLSIG2", **kw):
        return magic + body(board=b"a105", **kw)[8:] + struct.pack("<Q", hs) + hsha

    gplain = signed(gbody())
    gcases = [
        ("ok", "gl-plain", gplain),
        ("layout", "gl-helper0", signed(gbody(hs=0))),
        ("layout", "gl-helper-cap", signed(gbody(hs=HELPER_MAX + 1))),
        ("layout", "gl-sig1-body", signed(b"FNPLSIG2" + body(board=b"a105")[8:])),
        ("layout", "gl-sig2-body", signed(b"FNPLSIG1" + gbody()[8:])),
    ]
    bad_h = bytearray(helper)
    bad_h[-1] ^= 1
    gtail = gplain + struct.pack("<I", len(gplain)) + PL_END
    gfiles = [("size", "gl-helper-sha", len(elf), notes + bytes(bad_h) + gtail),
              ("size", "gl-short", len(elf), notes + gtail)]
    gfnpl = elf + notes + helper + gtail
    out.append(f"helper {len(helper)} 7e {hsha.hex()}")
    out.append(f"glfnpl {len(gfnpl)} {hashlib.sha256(gfnpl).hexdigest()}")
    for want, name, b in gcases:
        got = verdict(b)
        if got != want:
            fail(f"{name} reads {got}, want {want}")
        out.append(f"{got} {name} {b.hex()}")
    for want, name, at, rest in gfiles:
        got = fnpl_verdict(elf[:at] + rest, table)
        if got != want:
            fail(f"file {name} reads {got}, want {want}")
        out.append(f"file {got} {name} {at} {rest.hex()}")
    if fnpl_verdict(gfnpl, table) != "ok":
        fail("the gl fnpl does not read ok")
    write(a.out, ("\n".join(out) + "\n").encode())
    print(f"fwstate.py: {a.out} {len(cases)} statements, {len(ncases)} notes blocks, {len(files)} files, "
          f"{len(fcases)} feeds, {len(lcases)} lists with entries, {len(gcases)} gl statements, {len(gfiles)} gl files")


def fnpl_verdict(data, table):
    n = struct.unpack_from("<I", data, len(data) - 12)[0] if len(data) >= 12 and data[-8:] == PL_END else -1
    f = plparse(data[-12 - n : -12]) if 0 <= n <= min(STATEMENT_MAX, len(data) - 12) else None
    if f is None:
        return "layout"
    cut = len(data) - 12 - n - f["notes_size"] - f["helper_size"]
    if cut < 0:
        return "size"
    if f["key"] not in table:
        return "key"
    if cut != f["size"]:
        return "size"
    if not verifies(table[f["key"]], PL_TAG, data[-12 - n : -76], data[-76:-12]):
        return "signature"
    if hashlib.sha256(data[:cut]).digest() != f["sha"]:
        return "size"
    if hashlib.sha256(data[cut : cut + f["notes_size"]]).digest() != f["notes_sha"]:
        return "size"
    helper = data[cut + f["notes_size"] : len(data) - 12 - n]
    if f["helper_size"] and hashlib.sha256(helper).digest() != f["helper_sha"]:
        return "size"
    return "ok"


def pub(a):
    point = public_point(a.key)
    print(hashlib.sha256(point).hexdigest()[:16], point.hex())


def main():
    p = argparse.ArgumentParser(prog="fwstate.py")
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("sign")
    s.add_argument("--key", required=True)
    s.add_argument("--board", required=True)
    s.add_argument("--version", required=True)
    s.add_argument("--seq", type=int, required=True)
    s.add_argument("--image", required=True)
    s.add_argument("--size", type=int)
    s.add_argument("--head", action="store_true")
    s.add_argument("--out", required=True)
    t = sub.add_parser("test-key")
    t.add_argument("--seed", required=True)
    t.add_argument("--out", required=True)
    k = sub.add_parser("pub")
    k.add_argument("--key", required=True)
    r = sub.add_parser("raw")
    r.add_argument("--key", required=True)
    r.add_argument("--body", required=True)
    r.add_argument("--out", required=True)
    e = sub.add_parser("embed")
    e.add_argument("--image", required=True)
    e.add_argument("--statement", required=True)
    e.add_argument("--out", required=True)
    n = sub.add_parser("inside")
    n.add_argument("--image", required=True)
    n.add_argument("--statement", required=True)
    n.add_argument("--out", required=True)
    o = sub.add_parser("outside")
    o.add_argument("--image", required=True)
    o.add_argument("--out", required=True)
    o.add_argument("--statement")
    x = sub.add_parser("strip")
    x.add_argument("--image", required=True)
    x.add_argument("--out", required=True)
    m = sub.add_parser("same")
    m.add_argument("a")
    m.add_argument("b")
    ps = sub.add_parser("plsign")
    ps.add_argument("--key", required=True)
    ps.add_argument("--board", required=True)
    ps.add_argument("--version", required=True)
    ps.add_argument("--seq", type=int, required=True)
    ps.add_argument("--pin", required=True)
    ps.add_argument("--pinver", required=True)
    ps.add_argument("--elf", required=True)
    ps.add_argument("--notes", required=True)
    ps.add_argument("--helper")
    ps.add_argument("--gl", action="store_true")
    ps.add_argument("--out", required=True)
    ic = sub.add_parser("imgchanges")
    ic.add_argument("--changes", required=True)
    ic.add_argument("--seq", type=int, required=True)
    ic.add_argument("--out", required=True)
    pn = sub.add_parser("plnotes")
    pn.add_argument("--changes", required=True)
    pn.add_argument("--pin", required=True)
    pn.add_argument("--version", required=True)
    pn.add_argument("--out", required=True)
    pe = sub.add_parser("plembed")
    pe.add_argument("--elf", required=True)
    pe.add_argument("--statement", required=True)
    pe.add_argument("--notes", required=True)
    pe.add_argument("--helper")
    pe.add_argument("--out", required=True)
    fs = sub.add_parser("feedsign")
    fs.add_argument("--key", required=True)
    fs.add_argument("--list", required=True)
    fs.add_argument("--published", required=True)
    fs.add_argument("--out", required=True)
    fs.add_argument("--test", action="store_true")
    fb = sub.add_parser("feedbuilt")
    fb.add_argument("--list", required=True)
    fb.add_argument("--published", required=True)
    pw = sub.add_parser("plshow")
    pw.add_argument("statement")
    px = sub.add_parser("plstrip")
    px.add_argument("--file", required=True)
    px.add_argument("--elf", required=True)
    px.add_argument("--notes", required=True)
    px.add_argument("--helper")
    pv = sub.add_parser("plvectors")
    pv.add_argument("--out", required=True)
    i = sub.add_parser("id")
    i.add_argument("--image", required=True)
    u = sub.add_parser("upt-id")
    u.add_argument("--image", required=True)
    u.add_argument("--work", required=True)
    u.add_argument("--system")
    c = sub.add_parser("check")
    c.add_argument("--image", required=True)
    c.add_argument("--statement", required=True)
    c.add_argument("--board", required=True)
    c.add_argument("--testkey", action="store_true")
    c.add_argument("--head", action="store_true")
    a = p.parse_args()
    if a.cmd == "sign":
        sign(a)
    elif a.cmd == "embed":
        embed(a)
    elif a.cmd == "inside":
        inside(a)
    elif a.cmd == "outside":
        outside(a)
    elif a.cmd == "strip":
        strip(a)
    elif a.cmd == "plsign":
        plsign(a)
    elif a.cmd == "plembed":
        plembed(a)
    elif a.cmd == "plnotes":
        plnotes(a)
    elif a.cmd == "imgchanges":
        imgchanges(a)
    elif a.cmd == "plstrip":
        plstrip(a)
    elif a.cmd == "plshow":
        plshow(a)
    elif a.cmd == "plvectors":
        plvectors(a)
    elif a.cmd == "feedsign":
        feedsign(a)
    elif a.cmd == "feedbuilt":
        feedbuilt(a)
    elif a.cmd == "same":
        same(a)
    elif a.cmd == "id":
        iso_id(a)
    elif a.cmd == "upt-id":
        upt_id(a)
    elif a.cmd == "check":
        check(a)
    elif a.cmd == "raw":
        raw(a)
    elif a.cmd == "test-key":
        if not a.seed.startswith("funeos-") or "-test-" not in a.seed:
            fail("test-key takes a test seed only")
        test_key(a)
    else:
        pub(a)


main()
