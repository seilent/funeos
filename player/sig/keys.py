#!/usr/bin/env python3
import hashlib
import os
import re
import sys

tables = [("kFwKeys", "fw-keys"), ("kSvcKeys", "svc-keys")]
purposes = {"fw-keys": "firmware", "svc-keys": "svc", "feed-keys": "feed"}
roles = ("sign", "next", "retired")
test_ids = {"f35ad3afb9592032", "40641c5f7b95a20f", "9a455e4f49dc3706", "f672c69e6b8a1aee", "679cd25a22a27595"}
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


def rows(root):
    path = os.path.join(root, "keys.txt")
    if os.path.islink(path) or not os.path.isfile(path):
        fail(f"{path}: want a regular file")
    out, names = {}, set()
    with open(path) as f:
        for n, line in enumerate(f, 1):
            v = line.rstrip("\n").split(" ")
            form = r"funeos-(firmware|svc|svc-index|feed)(?:-next|-[1-9][0-9]*)?"
            m = re.fullmatch(form, v[0]) if len(v) == 4 else None
            if not m or m.group(1) != v[2] or not re.fullmatch(r"[0-9a-f]{16}", v[1]) or v[3] not in roles:
                fail(f"{path}:{n}: want <funeos-purpose-generation> <16 hex> <purpose> <sign|next|retired>")
            if m.group(1) == "feed" and (not re.fullmatch(r"funeos-feed-[1-9][0-9]*", v[0]) or v[3] == "next"):
                fail(f"{path}:{n}: want a feed row funeos-feed-<generation>, sign or retired")
            if v[1] in test_ids:
                fail(f"{path}:{n}: the test key {v[1]} has no row")
            if v[0] in names or v[1] in out:
                fail(f"{path}:{n}: {v[0]} {v[1]} is in an earlier row")
            names.add(v[0])
            out[v[1]] = (v[0], v[2], v[3])
    return out


def check_rows(root, release):
    path = os.path.join(root, "keys.txt")
    have = rows(root)
    for sub, keys in release.items():
        for kid, _ in keys:
            row = have.get(kid)
            if not row or row[1] != purposes[sub]:
                fail(f"{os.path.join(root, sub, kid)}.pub has no {purposes[sub]} row in {path}")
    sign = {}
    for kid, (name, purpose, role) in have.items():
        sub = next((d for d, p in purposes.items() if p == purpose), None)
        if role != "retired" and (sub is None or kid not in {k for k, _ in release.get(sub, [])}):
            fail(f"{path}: {name} {kid} is {role} with no {sub or purpose} .pub")
        if role == "sign":
            if purpose in sign:
                fail(f"{path}: {sign[purpose]} and {name} both sign {purpose}")
            sign[purpose] = name
    for sub, purpose in purposes.items():
        if purpose not in sign and (sub != "feed-keys" or release.get(sub)):
            fail(f"{path}: no {purpose} row is sign")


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
        points += [(kid, point, "test") for kid, point in load(os.path.join(root, sub, "test"))]
    if not points:
        fail("no test keys to look for")
    for path in (os.path.join(root, "feed-keys"), os.path.join(root, "feed-keys", "test")):
        points += [(kid, point, "feed") for kid, point in load(path)]
    for b in bins:
        with open(b, "rb") as f:
            data = f.read()
        for kid, point, what in points:
            if point in data:
                print(f"keys.py: {b} carries the {what} key {kid}", file=sys.stderr)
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


classes = {"release": (False, False), "fwtest": (True, False), "testkey": (True, True)}


def point_class(root, b, data):
    fw = [point in data for _, point in load(os.path.join(root, "fw-keys", "test"))]
    svc = [point in data for _, point in load(os.path.join(root, "svc-keys", "test"))]
    if not fw or not svc:
        fail("no firmware or svc test keys to look for")
    for cls, (f, s) in classes.items():
        if fw == [f] * len(fw) and svc == [s] * len(svc):
            return cls
    print(f"keys.py: {b} carries {sum(fw)} of the {len(fw)} firmware and {sum(svc)} of the {len(svc)} svc test keys",
          file=sys.stderr)
    return "mixed"


def trust(root, b):
    with open(b, "rb") as f:
        data = f.read()
    marks = re.findall(rb"(?<=\n)funeos-trust ([a-z]*)(?=\n)", data)
    if len(marks) != 1 or marks[0].decode() not in classes:
        fail(f"{b}: trust marks {[m.decode() for m in marks]}, want one of release, fwtest, testkey")
    cls = marks[0].decode()
    got = point_class(root, b, data)
    if got != cls:
        fail(f"{b}: a {cls} mark on the test keys of a {got} build")
    print(cls)


def points(root, b):
    with open(b, "rb") as f:
        print(point_class(root, b, f.read()))


def feed_test(root, b):
    keys = load(os.path.join(root, "feed-keys", "test"))
    if not keys:
        fail("no feed test keys to look for")
    with open(b, "rb") as f:
        data = f.read()
    got = [point in data for _, point in keys]
    if any(got) and not all(got):
        fail(f"{b} carries {sum(got)} of the {len(got)} feed test keys")
    print("present" if all(got) else "absent")


def main():
    if sys.argv[1:2] in (["--trust"], ["--points"], ["--feed-test"]):
        if len(sys.argv) != 4:
            fail("usage: keys.py --trust|--points|--feed-test BUILD_DIR BIN")
        {"--trust": trust, "--points": points, "--feed-test": feed_test}[sys.argv[1]](sys.argv[2], sys.argv[3])
        return
    if len(sys.argv) >= 3 and sys.argv[1] == "--absent":
        absent(sys.argv[2], sys.argv[3:])
        return
    if len(sys.argv) >= 3 and sys.argv[1] == "--present-fw":
        present_fw(sys.argv[2], sys.argv[3:])
        return
    feed = sys.argv[1:2] == ["--feed"]
    if len(sys.argv) != 3 + feed:
        fail("usage: keys.py [--feed] BUILD_DIR OUT | keys.py --absent|--present-fw BUILD_DIR BIN... | "
             "keys.py --trust|--points|--feed-test BUILD_DIR BIN")
    root, dst = sys.argv[1 + feed], sys.argv[2 + feed]
    seen, release = {}, {}
    lines = ["#pragma once", ""]
    for var, sub in tables + [("kFeedKeys", "feed-keys")]:
        for test in (False, True):
            path = os.path.join(root, sub, "test") if test else os.path.join(root, sub)
            keys = load(path)
            if not test:
                release[sub] = keys
            for kid, _ in keys:
                if not test and kid in test_ids:
                    fail(f"test key {kid} in the release dir {path}")
                if kid in seen:
                    fail(f"key id {kid} in {seen[kid]} and {path}")
                seen[kid] = path
            if feed != (sub == "feed-keys"):
                continue
            name = var + ("Test" if test else "")
            if test:
                lines.append("#if defined(FD_SIG_TESTKEY) || defined(FD_SIG_FWTEST)" if sub == "fw-keys"
                             else "#ifdef FD_SIG_FWTEST" if feed else "#ifdef FD_SIG_TESTKEY")
            lines.append(f"constexpr std::array<Key, {len(keys)}> {name}{{{{")
            lines += entries(keys)
            lines.append("}};")
            if test:
                lines.append("#endif")
            lines.append("")
    check_rows(root, release)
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
