#!/usr/bin/env python3
import argparse
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile

TAG = b"funeos-fw-v1"
SVC_TAG = b"funeos-svc-v1"
PL_TAG = b"funeos-player-v1"
P256_DER = bytes.fromhex("06082a8648ce3d030107")
END = b"FNFWEND1"
PL_END = b"FNPLEND1"
STATEMENT_MAX = 512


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
    point = public_point(a.key)
    kid = hashlib.sha256(point).digest()[:8]
    size, sha = sha256_file(a.image)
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
    tmp = a.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(body + sig)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, a.out)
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
    with open(tmp, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def embed(a):
    if os.path.realpath(a.out) == os.path.realpath(a.image):
        fail(f"embed writes a new file, never over {a.image}")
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


def strip(a):
    data = read(a.image)
    _, body = trailer(data, a.image)
    if os.path.realpath(a.out) == os.path.realpath(a.image):
        fail(f"strip writes a new file, never over {a.image}")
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
    size, sha = sha256_file(a.image)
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


def plsign(a):
    point = public_point(a.key)
    kid = hashlib.sha256(point).digest()[:8]
    size, sha = sha256_file(a.elf)
    if not 0 <= a.seq <= 0xFFFFFFFF:
        fail(f"seq {a.seq} out of range")
    body = b"FNPLSIG1" + kid + text("board", a.board, 16) + text("version", a.version, 64) + struct.pack("<I", a.seq)
    body += pin_bytes(a.pin) + text("pin version", a.pinver, 64) + struct.pack("<Q", size) + sha
    write(a.out, body + signed_by(a.key, PL_TAG, body))
    print(f"fwstate.py: {a.out} key {kid.hex()} board {a.board} version {a.version} seq {a.seq} pin {a.pin} "
          f"pin version {a.pinver} size {size} sha256 {sha.hex()}")


def plparse(b):
    if len(b) > STATEMENT_MAX or b[:8] != b"FNPLSIG1":
        return None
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
    if not label("pinver", 64) or len(b) != at + 8 + 32 + 64:
        return None
    f["size"] = struct.unpack_from("<Q", b, at)[0]
    f["sha"] = b[at + 8 : at + 40]
    return f


def plstatement(b, what):
    f = plparse(b)
    if f is None:
        fail(f"{what} is not an FNPLSIG1 statement")
    return f


def plembed(a):
    if os.path.realpath(a.out) == os.path.realpath(a.elf):
        fail(f"plembed writes a new file, never over {a.elf}")
    size, sha = sha256_file(a.elf)
    s = read(a.statement)
    f = plstatement(s, a.statement)
    if f["size"] != size or f["sha"] != sha:
        fail(f"{a.statement} is not a statement over the {size} bytes of {a.elf}")
    write(a.out, read(a.elf) + s + struct.pack("<I", len(s)) + PL_END)
    print(f"fwstate.py: {a.out} {a.elf} with its statement, {size + len(s) + 12} bytes")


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


def raw(a):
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
    tmp = a.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(sig)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, a.out)
    print(f"fwstate.py: {a.out} key {kid.hex()} statement sha256 {hashlib.sha256(body).hexdigest()}")


def test_key(a):
    d = hashlib.sha256(a.seed.encode()).digest()
    der = bytes.fromhex("30310201010420") + d + bytes.fromhex("a00a") + P256_DER
    pem = openssl("ec", "-inform", "DER", "-outform", "PEM", data=der)
    fd = os.open(a.out, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(pem)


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
    ps.add_argument("--out", required=True)
    pe = sub.add_parser("plembed")
    pe.add_argument("--elf", required=True)
    pe.add_argument("--statement", required=True)
    pe.add_argument("--out", required=True)
    i = sub.add_parser("id")
    i.add_argument("--image", required=True)
    c = sub.add_parser("check")
    c.add_argument("--image", required=True)
    c.add_argument("--statement", required=True)
    c.add_argument("--board", required=True)
    c.add_argument("--testkey", action="store_true")
    a = p.parse_args()
    if a.cmd == "sign":
        sign(a)
    elif a.cmd == "embed":
        embed(a)
    elif a.cmd == "strip":
        strip(a)
    elif a.cmd == "plsign":
        plsign(a)
    elif a.cmd == "plembed":
        plembed(a)
    elif a.cmd == "same":
        same(a)
    elif a.cmd == "id":
        iso_id(a)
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
