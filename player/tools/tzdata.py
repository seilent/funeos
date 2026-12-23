import hashlib
import os
import struct
import subprocess
import sys
import tarfile
import tempfile
import unicodedata

TZ_URL = 'https://data.iana.org/time-zones/releases/tzdata2026f.tar.gz'
TZ_SHA256 = '01b4a91cec5167ed48c11e8ab78f2048cead78ce94b0cafcad0ae8c5a3044d3d'
RELEASE = '2026f'
SOURCES = ('africa', 'antarctica', 'asia', 'australasia', 'europe', 'northamerica', 'southamerica', 'etcetera',
           'backward')
FROM = 1767225600
UNTIL = 4102444800


def die(msg):
    sys.stderr.write('tzdata.py: %s\n' % msg)
    sys.exit(1)


def tab(text):
    return [line.split('\t') for line in text.splitlines() if line and not line.startswith('#')]


def tzif(path):
    with open(path, 'rb') as f:
        b = f.read()
    if b[:4] != b'TZif' or b[4:5] not in (b'2', b'3', b'4'):
        die('%s is not a TZif v2 or later file' % path)

    def counts(at):
        return struct.unpack('>6l', b[at + 20:at + 44])

    isut, isstd, leap, n, types, chars = counts(0)
    at = 44 + n * 5 + types * 6 + chars + leap * 8 + isstd + isut
    if b[at:at + 4] != b'TZif':
        die('%s has no 64 bit block' % path)
    isut, isstd, leap, n, types, chars = counts(at)
    at += 44
    times = struct.unpack('>%dq' % n, b[at:at + n * 8])
    at += n * 8
    idx = b[at:at + n]
    at += n
    offs = [struct.unpack('>lBB', b[at + i * 6:at + i * 6 + 6])[0] for i in range(types)]
    at += types * 6 + chars + leap * 12 + isstd + isut
    foot = b[at:].split(b'\n')
    if len(foot) < 3 or foot[0] != b'' or not foot[1]:
        die('%s has no footer rule' % path)
    return [(t, offs[i]) for t, i in zip(times, idx)], offs[0], foot[1].decode('ascii')


class Rule:
    def __init__(self, text):
        self.s, self.p = text, 0
        self.name()
        self.std = -self.hms()
        self.dst = None
        if self.p < len(self.s):
            self.name()
            self.dst = self.std + 3600
            if self.p < len(self.s) and self.s[self.p] != ',':
                self.dst = -self.hms()
            if self.p >= len(self.s) or self.s[self.p] != ',':
                die('rule %s has summer time and no dates' % text)
            self.p += 1
            self.start = self.date()
            if self.p >= len(self.s) or self.s[self.p] != ',':
                die('rule %s has no end date' % text)
            self.p += 1
            self.end = self.date()
        if self.p != len(self.s):
            die('rule %s has trailing text' % text)

    def name(self):
        s, p = self.s, self.p
        if p < len(s) and s[p] == '<':
            e = s.find('>', p)
            if e < 0:
                die('rule %s has an open <' % s)
            self.p = e + 1
            return
        e = p
        while e < len(s) and s[e].isalpha():
            e += 1
        if e - p < 3:
            die('rule %s has a short name at %d' % (s, p))
        self.p = e

    def hms(self):
        s = self.s
        sign = 1
        if self.p < len(s) and s[self.p] in '+-':
            sign = -1 if s[self.p] == '-' else 1
            self.p += 1
        parts = []
        while True:
            e = self.p
            while e < len(s) and s[e].isdigit():
                e += 1
            if e == self.p:
                die('rule %s has no number at %d' % (s, self.p))
            parts.append(int(s[self.p:e]))
            self.p = e
            if len(parts) == 3 or self.p >= len(s) or s[self.p] != ':':
                break
            self.p += 1
        while len(parts) < 3:
            parts.append(0)
        return sign * (parts[0] * 3600 + parts[1] * 60 + parts[2])

    def date(self):
        s = self.s
        if s[self.p] == 'M':
            self.p += 1
            f = []
            for i in range(3):
                e = self.p
                while e < len(s) and s[e].isdigit():
                    e += 1
                f.append(int(s[self.p:e]))
                self.p = e
                if i < 2:
                    if self.p >= len(s) or s[self.p] != '.':
                        die('rule %s has a bad M date' % s)
                    self.p += 1
            if not (1 <= f[0] <= 12 and 1 <= f[1] <= 5 and 0 <= f[2] <= 6):
                die('rule %s has an M date out of range' % s)
            d = ('M', f[0], f[1], f[2])
        else:
            kind = 'J' if s[self.p] == 'J' else 'N'
            if kind == 'J':
                self.p += 1
            e = self.p
            while e < len(s) and s[e].isdigit():
                e += 1
            n = int(s[self.p:e])
            self.p = e
            if (kind == 'J' and not 1 <= n <= 365) or (kind == 'N' and not 0 <= n <= 365):
                die('rule %s has a day out of range' % s)
            d = (kind, n, 0, 0)
        t = 7200
        if self.p < len(s) and s[self.p] == '/':
            self.p += 1
            t = self.hms()
        return d, t

    def offset(self, t):
        if self.dst is None:
            return self.std
        off = None
        for at, o in self.changes(t):
            if at <= t:
                off = o
        return off

    def changes(self, t):
        y = civil(t // 86400)[0]
        out = []
        for year in range(y - 1, y + 3):
            out.append((day(year, self.start[0]) * 86400 + self.start[1] - self.std, year * 2, self.dst))
            out.append((day(year, self.end[0]) * 86400 + self.end[1] - self.dst, year * 2 + 1, self.std))
        out.sort()
        return [(at, o) for at, _, o in out]


def days(y, m, d):
    y -= m <= 2
    era = (y if y >= 0 else y - 399) // 400
    yoe = y - era * 400
    doy = (153 * (m + (-3 if m > 2 else 9)) + 2) // 5 + d - 1
    doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return era * 146097 + doe - 719468


def civil(z):
    z += 719468
    era = (z if z >= 0 else z - 146096) // 146097
    doe = z - era * 146097
    yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
    doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
    mp = (5 * doy + 2) // 153
    m = mp + (3 if mp < 10 else -9)
    return yoe + era * 400 + (m <= 2), m, doy - (153 * mp + 2) // 5 + 1


def leap(y):
    return y % 4 == 0 and (y % 100 != 0 or y % 400 == 0)


def day(y, d):
    kind, a, b, c = d
    if kind == 'N':
        return days(y, 1, 1) + a
    if kind == 'J':
        return days(y, 1, 1) + a - 1 + (1 if leap(y) and a >= 60 else 0)
    first = days(y, a, 1)
    n = 1 + (c - (first + 4) % 7) % 7 + 7 * (b - 1)
    length = days(y + (a == 12), a % 12 + 1, 1) - first
    if n > length:
        n -= 7
    return first + n - 1


def run(rule, after, until):
    if rule.dst is None:
        return []
    ats = set()
    for year in range(civil(after // 86400)[0], civil(until // 86400)[0] + 2):
        for at, _ in rule.changes(days(year, 7, 1) * 86400):
            if after < at < until:
                ats.add(at)
    out, cur = [], rule.offset(after)
    for at in sorted(ats):
        o = rule.offset(at)
        if o != cur:
            out.append((at, o))
            cur = o
    return out


def changes(trans, first, foot):
    rule = Rule(foot)
    last = trans[-1][0] if trans else None
    base = first
    for t, o in trans:
        if t <= FROM:
            base = o
    if last is None or last < FROM:
        base = rule.offset(FROM)
    truth, cur = [], base
    for t, o in trans:
        if FROM < t < UNTIL and o != cur:
            truth.append((t, o))
            cur = o
    tail_from = max(last, FROM) if last is not None else FROM
    for t, o in run(rule, tail_from, UNTIL):
        if o != cur:
            truth.append((t, o))
            cur = o
    for k in range(len(truth) + 1):
        at = truth[k - 1][0] if k else FROM
        off = truth[k - 1][1] if k else base
        if rule.offset(at) != off:
            continue
        if run(rule, at, UNTIL) == truth[k:]:
            return base, truth[:k], rule
    die('rule %s does not continue its zone' % foot)


def fold(s):
    return ''.join(c for c in unicodedata.normalize('NFD', s) if unicodedata.category(c) != 'Mn').casefold()


def letters(s):
    return ''.join(c for c in s if c.isalnum()).casefold()


def cstr(s):
    out = []
    for byte in s.encode('utf-8'):
        if byte == 0x22 or byte == 0x5C:
            out.append('\\' + chr(byte))
        elif 0x20 <= byte < 0x7F:
            out.append(chr(byte))
        else:
            out.append('\\%03o' % byte)
    return '"' + ''.join(out) + '"'


def build(tarball, zic):
    with open(tarball, 'rb') as f:
        raw = f.read()
    if hashlib.sha256(raw).hexdigest() != TZ_SHA256:
        die('%s is not the pinned tzdata %s %s (sha256 %s)' % (tarball, RELEASE, TZ_URL, TZ_SHA256))
    with tempfile.TemporaryDirectory() as tmp:
        with tarfile.open(tarball) as t:
            t.extractall(tmp, filter='data')
        with open(os.path.join(tmp, 'version')) as f:
            if f.read().strip() != RELEASE:
                die('%s holds no version %s' % (tarball, RELEASE))
        out = os.path.join(tmp, 'out')
        subprocess.run([zic, '-b', 'fat', '-d', out] + [os.path.join(tmp, s) for s in SOURCES], check=True)
        with open(os.path.join(tmp, 'zone.tab'), encoding='utf-8') as f:
            rows = tab(f.read())
        with open(os.path.join(tmp, 'iso3166.tab'), encoding='utf-8') as f:
            names = {r[0]: r[1] for r in tab(f.read())}
        links = {}
        for s in SOURCES:
            with open(os.path.join(tmp, s), encoding='utf-8') as f:
                for line in f:
                    w = line.split('#', 1)[0].split()
                    if len(w) == 3 and w[0] == 'Link':
                        links[w[2]] = w[1]
        zones = []
        for r in rows:
            if len(r) < 3 or r[0] not in names:
                die('zone.tab row %s has no country' % r)
            trans, first, foot = tzif(os.path.join(out, r[2]))
            base, explicit, rule = changes(trans, first, foot)
            city = r[2].rsplit('/', 1)[-1].replace('_', ' ')
            note = r[3] if len(r) > 3 else ''
            if note and letters(note) == letters(city):
                city = note
            zones.append({'cc': r[0], 'id': r[2], 'city': city, 'note': note, 'rule': foot, 'base': base,
                          'changes': explicit})
    codes = sorted({z['cc'] for z in zones}, key=lambda c: (fold(names[c]), c))
    order = {c: i for i, c in enumerate(codes)}
    zones.sort(key=lambda z: (order[z['cc']], fold(z['city']), fold(z['note']), z['id']))
    seen = set()
    for z in zones:
        k = (z['cc'], z['city'], z['note'])
        if k in seen:
            die('country %s lists %s (%s) twice' % k)
        seen.add(k)
    index = {z['id']: i for i, z in enumerate(zones)}
    linked = []
    for name in sorted(links):
        t, hops = links[name], 0
        while t not in index and t in links and hops < 8:
            t, hops = links[t], hops + 1
        if t in index and name not in index:
            linked.append((name, index[t]))
    return codes, names, zones, linked


def header(codes, names, zones, linked):
    out = ['#pragma once', '#include <cstdint>', '', 'namespace fd::tzdata {', '',
           'struct Country {', '    const char* code;', '    const char* name;', '    uint16_t first, count;', '};', '',
           'struct Zone {', '    const char* id;', '    const char* city;', '    const char* note;',
           '    const char* rule;', '    int32_t base;', '    uint16_t country, first, count;', '};', '',
           'struct Change {', '    int64_t at;', '    int32_t off;', '};', '',
           'struct Link {', '    const char* from;', '    uint16_t zone;', '};', '',
           'inline constexpr char kRelease[] = %s;' % cstr(RELEASE),
           'inline constexpr int64_t kFrom = %d, kUntil = %d;' % (FROM, UNTIL), '']
    out.append('inline constexpr Country kCountries[%d] = {' % len(codes))
    at = 0
    for c in codes:
        n = sum(1 for z in zones if z['cc'] == c)
        out.append('    {%s, %s, %d, %d},' % (cstr(c), cstr(names[c]), at, n))
        at += n
    out += ['};', '']
    changes = [ch for z in zones for ch in z['changes']]
    if not changes or len(changes) > 65535 or len(zones) > 65535:
        die('%d explicit changes over %d zones do not fit the table' % (len(changes), len(zones)))
    out.append('inline constexpr Zone kZones[%d] = {' % len(zones))
    at = 0
    for z in zones:
        out.append('    {%s, %s, %s, %s, %d, %d, %d, %d},' % (
            cstr(z['id']), cstr(z['city']), cstr(z['note']), cstr(z['rule']), z['base'], codes.index(z['cc']), at,
            len(z['changes'])))
        at += len(z['changes'])
    out += ['};', '', 'inline constexpr Change kChanges[%d] = {' % len(changes)]
    for i in range(0, len(changes), 4):
        out.append('    ' + ' '.join('{%d, %d},' % ch for ch in changes[i:i + 4]))
    out += ['};', '', 'inline constexpr Link kLinks[%d] = {' % len(linked)]
    for name, i in linked:
        out.append('    {%s, %d},' % (cstr(name), i))
    out += ['};', '', '}', '']
    return '\n'.join(out)


def main(argv):
    if len(argv) != 4:
        die('usage: tzdata.py TZDATA_TARBALL ZIC OUT_HEADER')
    text = header(*build(argv[1], argv[2]))
    with open(argv[3], 'w', encoding='ascii') as f:
        f.write(text)


if __name__ == '__main__':
    main(sys.argv)
