import hashlib
import sys

UCD_URL = 'https://www.unicode.org/Public/17.0.0/ucd/UnicodeData.txt'
UCD_SHA256 = '2e1efc1dcb59c575eedf5ccae60f95229f706ee6d031835247d843c11d96470c'
BLOCKS = ((0x00C0, 0x024F), (0x0370, 0x03FF), (0x0400, 0x052F), (0x1E00, 0x1EFF), (0x1F00, 0x1FFF))
GREEK = ((0x0370, 0x03FF), (0x1F00, 0x1FFF))
LEFT_MARKS = (0x0300, 0x0301, 0x0313, 0x0314, 0x0342)


def die(msg):
    sys.stderr.write('nfdbase.py: %s\n' % msg)
    sys.exit(1)


def table(ucd):
    if hashlib.sha256(ucd).hexdigest() != UCD_SHA256:
        die('the UnicodeData.txt is not the pinned Unicode 17.0.0 file %s (sha256 %s)' % (UCD_URL, UCD_SHA256))
    dec, cat = {}, {}
    for line in ucd.decode('ascii').splitlines():
        f = line.split(';')
        if len(f) < 6:
            die('short row %s' % line)
        cp = int(f[0], 16)
        cat[cp] = f[2]
        if f[5] and not f[5].startswith('<'):
            dec[cp] = [int(x, 16) for x in f[5].split()]

    def full(cp):
        return [x for d in dec[cp] for x in full(d)] if cp in dec else [cp]

    def left(cp, marks):
        greek = any(a <= cp <= b for a, b in GREEK)
        return greek and cat.get(cp) in ('Lu', 'Lt') and any(m in LEFT_MARKS for m in marks)

    rows = []
    for a, b in BLOCKS:
        for cp in range(a, b + 1):
            if cp in dec and cat.get(cp, '').startswith('L'):
                f = full(cp)
                if len(f) > 1 and f[0] != cp and cat.get(f[0], '').startswith('L') and not left(cp, f[1:]):
                    rows.append((cp, f[0]))
    if not rows:
        die('no decomposed letters')
    return rows


def header(rows):
    out = ['#pragma once', '#include <cstdint>', '', 'namespace fd {', '',
           'inline constexpr uint16_t kNfdBase[%d][2] = {' % len(rows)]
    for i in range(0, len(rows), 6):
        out.append('    ' + ' '.join('{0x%04X, 0x%04X},' % r for r in rows[i:i + 6]))
    out += ['};', '', '}', '']
    return '\n'.join(out)


def main(argv):
    if len(argv) != 3:
        die('usage: nfdbase.py UNICODEDATA_TXT OUT_HEADER')
    with open(argv[1], 'rb') as f:
        rows = table(f.read())
    with open(argv[2], 'w') as f:
        f.write(header(rows))


if __name__ == '__main__':
    main(sys.argv)
