import hashlib
import io
import os
import sys
import zipfile

UNIHAN = '18.0.0'
SOURCES = {
    'jisx0213-2004-std.txt': ('http://x0213.org/codetable/jisx0213-2004-std.txt',
                              '388ae7822cbf0aecff09b8466dd630ea343673d01a3c7df9d61947ad1ad5b2dd'),
    'CP932.TXT': ('https://www.unicode.org/Public/MAPPINGS/VENDORS/MICSFT/WINDOWS/CP932.TXT',
                  'c9bc0b0cd42e0fbcb82a09635bb5abed86afbdd4abc9e76fa5716638217cb59f'),
    'Unihan.zip': ('https://www.unicode.org/Public/%s/ucd/Unihan.zip' % UNIHAN,
                   '4c93ea9c1f636451729a840978f1667a53886af37ba854fdcce109721c63d43e'),
}
HAN = ((0x3400, 0x4DBF), (0x4E00, 0x9FFF), (0xF900, 0xFAFF), (0x20000, 0x3FFFF))
BLOCKS = HAN[:3]
CP932_JIS = set(range(0x81, 0x85)) | set(range(0x88, 0xA0)) | set(range(0xE0, 0xEB))
CP932_EXT = {0xED, 0xEE, 0xFA, 0xFB, 0xFC}


def die(msg):
    sys.stderr.write('jahan.py: %s\n' % msg)
    sys.exit(1)


def han(c):
    return any(a <= c <= b for a, b in HAN)


def load(src, name):
    url, want = SOURCES[name]
    path = os.path.join(src, name)
    if not os.path.exists(path):
        die('%s not in %s: it is %s, sha256 %s' % (name, src, url, want))
    with open(path, 'rb') as f:
        data = f.read()
    got = hashlib.sha256(data).hexdigest()
    if got != want:
        die('%s sha256 %s, want %s' % (name, got, want))
    return data


def x0213(data):
    out = set()
    for line in data.decode('utf-8').splitlines():
        if line.startswith('#'):
            continue
        f = line.split('\t')
        if len(f) < 2 or f[0][:2] not in ('3-', '4-'):
            continue
        u = f[1].strip()
        if not u.startswith('U+') or '+' in u[2:]:
            continue
        c = int(u[2:], 16)
        if han(c):
            out.add(c)
    return out


def cp932(data):
    jis, ext = set(), set()
    for line in data.decode('latin-1').splitlines():
        if line.startswith('#'):
            continue
        f = line.split('\t')
        if len(f) < 2 or not f[0].startswith('0x') or not f[1].strip().startswith('0x'):
            continue
        b, c = int(f[0], 16), int(f[1].strip(), 16)
        if not han(c) or b < 0x100:
            continue
        lead = b >> 8
        if lead in CP932_JIS:
            jis.add(c)
        elif lead in CP932_EXT:
            ext.add(c)
        else:
            die('CP932 Han 0x%04X at lead 0x%02X' % (b, lead))
    return jis, ext


def unihan(data):
    fields = {'kJis0': set(), 'kJIS0213': set(), 'kIBMJapan': set()}
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for line in z.read('Unihan_OtherMappings.txt').decode('utf-8').splitlines():
            if not line.startswith('U+'):
                continue
            cp, field, _ = line.split('\t', 2)
            if field in fields:
                fields[field].add(int(cp[2:], 16))
    return fields


def diff(name, ours, theirs):
    a, b = sorted(ours - theirs), sorted(theirs - ours)
    print('%s: %d ours, %d Unihan, %d only ours, %d only Unihan' % (name, len(ours), len(theirs), len(a), len(b)))
    for c in a[:20]:
        print('  only ours U+%04X' % c)
    for c in b[:20]:
        print('  only Unihan U+%04X' % c)
    return not a and not b


def ranges(cps):
    first, last = [], []
    for c in sorted(cps):
        if last and c == last[-1] + 1:
            last[-1] = c
        else:
            first.append(c)
            last.append(c)
    return first, last


def arr(lines, ctype, name, vals, fmt, per):
    lines.append('inline constexpr %s %s[%d] = {' % (ctype, name, len(vals)))
    for i in range(0, len(vals), per):
        lines.append('    ' + ' '.join((fmt % v) + ',' for v in vals[i:i + per]))
    lines.append('};')


def main(argv):
    if len(argv) != 3:
        die('usage: jahan.py SOURCE_DIR OUT_HEADER')
    src = argv[1]
    plane = x0213(load(src, 'jisx0213-2004-std.txt'))
    jis, ext = cp932(load(src, 'CP932.TXT'))
    u = unihan(load(src, 'Unihan.zip'))
    ok = diff('cp932 JIS X 0208 kanji against kJis0', jis, u['kJis0'])
    ok = diff('JIS X 0213:2004 against kJis0 and kJIS0213', plane, u['kJis0'] | u['kJIS0213']) and ok
    rest = sorted(ext - plane)
    ibm = [c for c in rest if c in u['kIBMJapan']]
    none = [c for c in rest if c not in u['kIBMJapan']]
    print('cp932 extension kanji: %d, %d not in JIS X 0213, %d of them with kIBMJapan, %d with no Unihan field' %
          (len(ext), len(rest), len(ibm), len(none)))
    for c in none:
        print('  no Unihan field U+%04X' % c)
    for c in (0x525D, 0x5653, 0x20B9F):
        if c not in plane or c not in u['kJIS0213']:
            print('JIS X 0213:2004 addition U+%04X missing' % c)
            ok = False
    if not ok:
        die('the mapping files and Unihan differ')
    cps = jis | ext | plane
    bits, at = bytearray(), []
    for lo, hi in BLOCKS:
        at.append(len(bits) * 8)
        block = bytearray((hi - lo + 8) // 8)
        for c in cps:
            if lo <= c <= hi:
                block[(c - lo) >> 3] |= 1 << ((c - lo) & 7)
        bits += block
    up_first, up_last = ranges(c for c in cps if c > BLOCKS[-1][1])
    lines = ['#pragma once', '#include <cstdint>', '', 'namespace fd {', '']
    lines.append('inline constexpr char kJaHanUnihan[] = "%s";' % UNIHAN)
    arr(lines, 'uint32_t', 'kJaHanLo', [b[0] for b in BLOCKS], '0x%X', 10)
    arr(lines, 'uint32_t', 'kJaHanHi', [b[1] for b in BLOCKS], '0x%X', 10)
    arr(lines, 'uint32_t', 'kJaHanAt', at, '%d', 10)
    arr(lines, 'uint8_t', 'kJaHanBits', list(bits), '0x%02X', 16)
    arr(lines, 'uint32_t', 'kJaHanUpFirst', up_first, '0x%X', 10)
    arr(lines, 'uint32_t', 'kJaHanUpLast', up_last, '0x%X', 10)
    lines += ['', '}', '']
    with open(argv[2], 'w') as f:
        f.write('\n'.join(lines))
    size = len(bits) + 4 * (3 * len(BLOCKS) + 2 * len(up_first))
    print('jahan.py: Unihan %s, %d code points, %d table bytes in %s' % (UNIHAN, len(cps), size, argv[2]))


if __name__ == '__main__':
    main(sys.argv)
