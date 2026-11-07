#!/usr/bin/env python3
import hashlib
import os
import re
import sys

tables = [("kFwKeys", "fw-keys"), ("kSvcKeys", "svc-keys")]
test_ids = {"f35ad3afb9592032", "40641c5f7b95a20f", "9a455e4f49dc3706", "f672c69e6b8a1aee"}
p256 = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
b256 = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B


def fail(msg):
    print("keys.py: " + msg, file=sys.stderr)
    sys.exit(1)


def load(path):
    keys = []
    if os.path.islink(path):
        fail(f"{path}: a symlink, want a directory")
    if not os.path.isdir(path):
        return keys
    for name in sorted(os.listdir(path)):
        full = os.path.join(path, name)
        if os.path.islink(full):
            fail(f"{full}: a symlink, want a regular file")
        if os.path.isdir(full):
            continue
        m = re.fullmatch(r"([0-9a-f]{16})\.pub", name)
        if not m:
            fail(f"{full}: want <16 hex>.pub")
        with open(full) as f:
            text = f.read().strip()
        if not re.fullmatch(r"04[0-9a-f]{128}", text):
            fail(f"{full}: want one line of 130 hex starting 04")
        point = bytes.fromhex(text)
        if hashlib.sha256(point).hexdigest()[:16] != m.group(1):
            fail(f"{full}: the name is not the key id of the point")
        x = int.from_bytes(point[1:33], "big")
        y = int.from_bytes(point[33:], "big")
        if not (0 < x < p256 and 0 < y < p256) or (y * y - (x * x * x - 3 * x + b256)) % p256 != 0:
            fail(f"{full}: the point is not on P-256")
        keys.append((m.group(1), point))
    return keys


def entries(keys):
    out = []
    for kid, point in keys:
        idb = ", ".join(f"0x{b:02x}" for b in bytes.fromhex(kid))
        pb = ", ".join(f"0x{b:02x}" for b in point)
        out.append(f"    Key{{{{{idb}}}, {{{pb}}}}},")
    return out


def absent(root, bins):
    points = []
    for _, sub in tables:
        points += load(os.path.join(root, sub, "test"))
    if not points:
        fail("no test keys to look for")
    for b in bins:
        with open(b, "rb") as f:
            data = f.read()
        for kid, point in points:
            if point in data:
                print(f"keys.py: {b} carries the test key {kid}", file=sys.stderr)
                sys.exit(3)


def present_fw(root, bins):
    points = load(os.path.join(root, "fw-keys", "test"))
    if not points:
        fail("no firmware test keys to look for")
    for b in bins:
        with open(b, "rb") as f:
            data = f.read()
        for kid, point in points:
            if point not in data:
                fail(f"{b} lacks the firmware test key {kid}")


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "--absent":
        absent(sys.argv[2], sys.argv[3:])
        return
    if len(sys.argv) >= 3 and sys.argv[1] == "--present-fw":
        present_fw(sys.argv[2], sys.argv[3:])
        return
    if len(sys.argv) != 3:
        fail("usage: keys.py BUILD_DIR OUT | keys.py --absent|--present-fw BUILD_DIR BIN...")
    root, dst = sys.argv[1], sys.argv[2]
    seen = {}
    lines = ["#pragma once", ""]
    for var, sub in tables:
        for test in (False, True):
            path = os.path.join(root, sub, "test") if test else os.path.join(root, sub)
            keys = load(path)
            for kid, _ in keys:
                if not test and kid in test_ids:
                    fail(f"test key {kid} in the release dir {path}")
                if kid in seen:
                    fail(f"key id {kid} in {seen[kid]} and {path}")
                seen[kid] = path
            name = var + ("Test" if test else "")
            if test:
                lines.append("#if defined(FD_SIG_TESTKEY) || defined(FD_SIG_FWTEST)" if sub == "fw-keys" else "#ifdef FD_SIG_TESTKEY")
            lines.append(f"constexpr std::array<Key, {len(keys)}> {name}{{{{")
            lines += entries(keys)
            lines.append("}};")
            if test:
                lines.append("#endif")
            lines.append("")
    text = "\n".join(lines)
    try:
        with open(dst) as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    tmp = f"{dst}.{os.getpid()}.tmp"
    with open(tmp, "w") as f:
        f.write(text)
    os.replace(tmp, dst)


main()
