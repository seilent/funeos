import sys
import unicodedata

SBASE, SCOUNT = 0xAC00, 11172
LATIN = ((0x30, 0x39), (0x41, 0x5A), (0x61, 0x7A), (0xC0, 0x24F))
TURKIC = (0x130, 0x131)
CLASSES = (('L', 1), ('M', 2), ('Nd', 3), ('N', 4), ('Pc', 5), ('P', 6), ('S', 7))
CLASS, CASED, IGNORABLE, SPACE = 7, 8, 16, 32
SIGMA, FINAL, ALPHA = '\u03a3', '\u03c2', '\u0391'


def die(msg):
    sys.stderr.write('unitab.py: %s\n' % msg)
    sys.exit(1)


def points():
    return [cp for cp in range(0x110000) if not 0xD800 <= cp <= 0xDFFF]


def hangul(cp):
    return SBASE <= cp < SBASE + SCOUNT


def latin(cp):
    return any(a <= cp <= b for a, b in LATIN)


def klass(cat):
    for name, v in CLASSES:
        if cat.startswith(name):
            return v
    return 0


def cased(c):
    return c.islower() or c.isupper() or unicodedata.category(c) == 'Lt'


def ignorable(c, is_cased):
    if is_cased:
        return (ALPHA + SIGMA + c).lower()[1] == FINAL
    return (ALPHA + c + SIGMA).lower()[-1] == FINAL


def prop(cp):
    if 0xD800 <= cp <= 0xDFFF:
        return 0
    c = chr(cp)
    cat = unicodedata.category(c)
    v = klass(cat)
    k = cased(c)
    if k:
        v |= CASED
    if ignorable(c, k):
        v |= IGNORABLE
    if cat in ('Zs', 'Zl', 'Zp'):
        v |= SPACE
    return v


def ccc(cp):
    return 0 if 0xD800 <= cp <= 0xDFFF else unicodedata.combining(chr(cp))


def runs(value):
    at, vals = [], []
    for cp in range(0x110000):
        v = value(cp)
        if not vals or v != vals[-1]:
            at.append(cp)
            vals.append(v)
    return at, vals


def lowers():
    simple, special = {}, {}
    for cp in points():
        c = chr(cp)
        low = c.lower()
        if low == c:
            continue
        if len(low) == 1:
            simple[cp] = ord(low)
        else:
            special[cp] = [ord(x) for x in low]
    if sorted(special) != [0x130]:
        die('lowercase expansions other than U+0130: %s' % ' '.join('%04X' % cp for cp in sorted(special)))
    return simple, special[0x130]


def low_runs(simple):
    first, last, delta, step = [], [], [], []
    for cp in sorted(simple):
        d = simple[cp] - cp
        if first and delta[-1] == d:
            s = step[-1] or cp - last[-1]
            if s in (1, 2) and cp == last[-1] + s and (s == 1 or last[-1] + 1 not in simple):
                last[-1] = cp
                step[-1] = s
                continue
        first.append(cp)
        last.append(cp)
        delta.append(d)
        step.append(0)
    return first, last, delta, [s or 1 for s in step]


def decomps(form):
    out = {}
    for cp in points():
        if hangul(cp):
            continue
        c = chr(cp)
        d = unicodedata.normalize(form, c)
        if d != c:
            out[cp] = d
    return out


def pool(*maps):
    data, at = bytearray(), {}
    for m in maps:
        for cp in sorted(m):
            s = m[cp]
            if s not in at:
                at[s] = len(data)
                data += s.encode('utf-8')
    return data, at


def table(m, at):
    cps = sorted(m)
    offs = [at[m[cp]] for cp in cps]
    lens = [len(m[cp].encode('utf-8')) for cp in cps]
    if max(lens) > 255:
        die('a decomposition over 255 bytes')
    return cps, offs, lens


def comps():
    out = []
    for cp in points():
        if hangul(cp):
            continue
        c = chr(cp)
        d = unicodedata.decomposition(c)
        if not d or d.startswith('<'):
            continue
        parts = [int(x, 16) for x in d.split()]
        if len(parts) == 2 and unicodedata.normalize('NFC', c) == c:
            out.append((parts[0], parts[1], cp))
    return sorted(out)


def related(c):
    out = set()
    for f in (c.lower(), c.upper(), c.casefold()):
        if len(f) == 1:
            out.add(ord(f))
    return out


def latin_ci():
    out = set()
    for cp in points():
        if latin(cp) or cp in TURKIC:
            continue
        if any(latin(x) for x in related(chr(cp))):
            out.add(cp)
    for a, b in LATIN:
        for cp in range(a, b + 1):
            for x in related(chr(cp)):
                if not latin(x) and x not in TURKIC:
                    out.add(x)
    return sorted(out)


def ascii_ci():
    out = []
    for cp in points():
        if cp < 0x80:
            continue
        f = chr(cp).casefold()
        if len(f) == 1 and 'a' <= f <= 'z':
            out.append((cp, ord(f)))
    return out


SIZES = {'uint8_t': 1, 'uint16_t': 2, 'uint32_t': 4, 'int32_t': 4}


def arr(lines, sizes, ctype, name, vals, fmt, per):
    lines.append('inline constexpr %s %s[%d] = {' % (ctype, name, len(vals)))
    for i in range(0, len(vals), per):
        lines.append('    ' + ' '.join((fmt % v) + ',' for v in vals[i:i + per]))
    lines.append('};')
    sizes.append((name, len(vals) * SIZES[ctype]))


def main(argv):
    if len(argv) != 3:
        die('usage: unitab.py UNICODE_VERSION OUT_HEADER')
    version = unicodedata.unidata_version
    if version != argv[1]:
        die('Python has Unicode %s, %s expected' % (version, argv[1]))
    prop_at, prop_val = runs(prop)
    ccc_at, ccc_val = runs(ccc)
    simple, special = lowers()
    low_first, low_last, low_delta, low_step = low_runs(simple)
    kd, cd = decomps('NFKD'), decomps('NFD')
    data, at = pool(kd, cd)
    off = 'uint16_t' if len(data) < 0x10000 else 'uint32_t'
    kd_cp, kd_at, kd_len = table(kd, at)
    cd_cp, cd_at, cd_len = table(cd, at)
    comp = comps()
    lci = latin_ci()
    aci = ascii_ci()
    lines, sizes = ['#pragma once', '#include <cstdint>', '', 'namespace fd {', ''], []
    lines.append('inline constexpr char kUniVersion[] = "%s";' % version)
    lines.append('inline constexpr uint8_t %s;' % ', '.join('kUni%s = %d' % c for c in CLASSES))
    lines.append('inline constexpr uint8_t kUniClass = %d, kUniCased = %d, kUniIgnorable = %d, kUniSpace = %d;' %
                 (CLASS, CASED, IGNORABLE, SPACE))
    lines.append('inline constexpr uint32_t kUniLowSpecial = 0x130;')
    arr(lines, sizes, 'uint32_t', 'kUniLowSpecialTo', special, '0x%X', 10)
    arr(lines, sizes, 'uint32_t', 'kUniPropAt', prop_at, '0x%X', 10)
    arr(lines, sizes, 'uint8_t', 'kUniPropVal', prop_val, '%d', 20)
    arr(lines, sizes, 'uint32_t', 'kUniCccAt', ccc_at, '0x%X', 10)
    arr(lines, sizes, 'uint8_t', 'kUniCccVal', ccc_val, '%d', 20)
    arr(lines, sizes, 'uint32_t', 'kUniLowFirst', low_first, '0x%X', 10)
    arr(lines, sizes, 'uint32_t', 'kUniLowLast', low_last, '0x%X', 10)
    arr(lines, sizes, 'int32_t', 'kUniLowDelta', low_delta, '%d', 12)
    arr(lines, sizes, 'uint8_t', 'kUniLowStep', low_step, '%d', 20)
    arr(lines, sizes, 'uint32_t', 'kUniKdCp', kd_cp, '0x%X', 10)
    arr(lines, sizes, off, 'kUniKdAt', kd_at, '%d', 14)
    arr(lines, sizes, 'uint8_t', 'kUniKdLen', kd_len, '%d', 20)
    arr(lines, sizes, 'uint32_t', 'kUniCdCp', cd_cp, '0x%X', 10)
    arr(lines, sizes, off, 'kUniCdAt', cd_at, '%d', 14)
    arr(lines, sizes, 'uint8_t', 'kUniCdLen', cd_len, '%d', 20)
    arr(lines, sizes, 'uint8_t', 'kUniPool', list(data), '0x%02X', 16)
    arr(lines, sizes, 'uint32_t', 'kUniCompA', [c[0] for c in comp], '0x%X', 10)
    arr(lines, sizes, 'uint32_t', 'kUniCompB', [c[1] for c in comp], '0x%X', 10)
    arr(lines, sizes, 'uint32_t', 'kUniCompC', [c[2] for c in comp], '0x%X', 10)
    arr(lines, sizes, 'uint32_t', 'kUniLatinCi', lci, '0x%X', 10)
    arr(lines, sizes, 'uint32_t', 'kUniCiCp', [c[0] for c in aci], '0x%X', 10)
    arr(lines, sizes, 'uint8_t', 'kUniCiTo', [c[1] for c in aci], '%d', 20)
    lines += ['', '}', '']
    with open(argv[2], 'w') as f:
        f.write('\n'.join(lines))
    total = sum(n for _, n in sizes)
    print('unitab.py: Unicode %s, %d table bytes in %s' % (version, total, argv[2]))
    for name, n in sizes:
        print('  %s %d' % (name, n))


if __name__ == '__main__':
    main(sys.argv)
