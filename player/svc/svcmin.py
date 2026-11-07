#!/usr/bin/env python3
import os
import re
import sys


def fail(msg):
    print("svcmin.py: " + msg, file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) != 3:
        fail("usage: svcmin.py LIST OUT")
    src, dst = sys.argv[1], sys.argv[2]
    rows = []
    seen = set()
    with open(src) as f:
        for n, line in enumerate(f, 1):
            if not line.strip():
                continue
            m = re.fullmatch(r"([a-z0-9]{1,12}) ([1-9][0-9]{0,9})", line.rstrip("\n"))
            if not m or int(m.group(2)) > 0xFFFFFFFF:
                fail(f"{src}:{n}: want <id> <version>")
            if m.group(1) in seen:
                fail(f"{src}:{n}: {m.group(1)} twice")
            seen.add(m.group(1))
            rows.append((m.group(1), int(m.group(2))))
    lines = ["#pragma once", "", f"constexpr std::array<std::pair<const char*, uint32_t>, {len(rows)}> kSvcMinimum{{{{"]
    lines += [f'    {{"{i}", {v}u}},' for i, v in rows]
    lines += ["}};", ""]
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
