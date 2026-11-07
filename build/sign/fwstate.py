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
P256_DER = bytes.fromhex("06082a8648ce3d030107")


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
    a = p.parse_args()
    if a.cmd == "sign":
        sign(a)
    elif a.cmd == "raw":
        raw(a)
    elif a.cmd == "test-key":
        if not a.seed.startswith("funeos-") or "-test-" not in a.seed:
            fail("test-key takes a test seed only")
        test_key(a)
    else:
        pub(a)


main()
