import hashlib
import re
import sys

SPEC_SHA256 = '09454c9663cbd7b33c6dfe3ad37baa1351779ad5ab73034c53fcf864ccdee825'
TABLE_CHECKSUM = 0xE619D30D
TABLE_BYTES = 5836
ROW = re.compile(r'^\|\s*\*\*([0-9A-F]{4})h\*\*\s*\|(.*)$')
CELL = re.compile(r'\b([0-9A-F]{4})h\b')


def die(msg):
    sys.stderr.write('exfatup.py: %s\n' % msg)
    sys.exit(1)


def table(spec):
    if hashlib.sha256(spec).hexdigest() != SPEC_SHA256:
        die('the specification is not the pinned commit 8ea4fb742b61 (sha256 %s)' % SPEC_SHA256)
    text = spec.decode('utf-8')
    a = text.find('**Table 25 Recommended up-case table in compressed format**')
    b = text.find('**Table 26 ', a)
    if a < 0 or b < 0:
        die('no Table 25 in the specification')
    units = []
    for line in text[a:b].splitlines():
        m = ROW.match(line)
        if not m:
            continue
        if int(m.group(1), 16) != len(units):
            die('row %sh after %d units' % (m.group(1), len(units)))
        units += [int(v, 16) for v in CELL.findall(m.group(2))]
    raw = b''.join(u.to_bytes(2, 'little') for u in units)
    check = 0
    for c in raw:
        check = ((check >> 1) | ((check & 1) << 31)) + c & 0xFFFFFFFF
    if len(raw) != TABLE_BYTES or check != TABLE_CHECKSUM:
        die('Table 25 gives %d bytes and TableChecksum %08X' % (len(raw), check))
    return raw


def header(raw):
    out = ['#pragma once', '#include <cstdint>', '', 'namespace fd {', '',
           'inline constexpr uint8_t kExfatUpcase[%d] = {' % len(raw)]
    for i in range(0, len(raw), 16):
        out.append('    ' + ' '.join('0x%02X,' % x for x in raw[i:i + 16]))
    out += ['};', '', '}', '']
    return '\n'.join(out)


def main(argv):
    if len(argv) != 3:
        die('usage: exfatup.py EXFAT_SPECIFICATION_MD OUT_HEADER')
    with open(argv[1], 'rb') as f:
        raw = table(f.read())
    with open(argv[2], 'w') as f:
        f.write(header(raw))


if __name__ == '__main__':
    main(sys.argv)
