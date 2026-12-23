import hashlib
import os
import re
import sys

from fontTools.ttLib import TTFont

UNIDATA_SHA256 = 'ff58e5823bd095166564a006e47d111130813dcf8bf234ef79fa51a870edb48f'
HERE = os.path.dirname(os.path.abspath(__file__))
FONT_CPP = os.path.normpath(os.path.join(HERE, '..', 'gfx', 'font.cpp'))
FONT_H = os.path.normpath(os.path.join(HERE, '..', 'gfx', 'font.h'))
MAIN_CPP = os.path.normpath(os.path.join(HERE, '..', 'app', 'main.cpp'))
RESCUE_CPP = os.path.normpath(os.path.join(HERE, '..', 'app', 'rescue_main.cpp'))
YPOGEGRAMMENI = 0x0345
GREEK = ((0x0370, 0x03FF), (0x1F00, 0x1FFF))
DROP = {0x0300, 0x0301, 0x0304, 0x0306, 0x0313, 0x0314, 0x0342}
DIALYTIKA = 0x0308
SHARP_S, CAPITAL_SHARP_S = 0x00DF, 0x1E9E
FINAL_SIGMA, SIGMA = 0x03C2, 0x03A3
FORMATS = {0, 4, 6, 12, 13}
RANGE = re.compile(r'\{(0x[0-9A-Fa-f]+), (0x[0-9A-Fa-f]+)\}')
DIRS = (('UPPER', 'Upper'), ('lower', 'Lower'))


def die(msg):
    sys.stderr.write('fontcase.py: %s\n' % msg)
    sys.exit(1)


def read(path):
    try:
        with open(path) as f:
            return f.read()
    except OSError as e:
        die('cannot read %s: %s' % (path, e.strerror))


def grab(text, pattern, what, path):
    m = re.search(pattern, text, re.S)
    if not m:
        die('%s not found in %s' % (what, path))
    return m


def range_tables(text):
    return {m.group(1): [(int(a, 16), int(b, 16)) for a, b in RANGE.findall(m.group(2))]
            for m in re.finditer(r'std::pair<uint32_t, uint32_t> (k\w+)\[\] = \{(.*?)\};', text, re.S)}


def cut_ranges(v, cut):
    for lo, hi in cut:
        out = []
        for a, b in v:
            if hi < a or lo > b:
                out.append((a, b))
                continue
            if a < lo:
                out.append((a, lo - 1))
            if b > hi:
                out.append((hi + 1, b))
        v = out
    return v


def split_last(expr):
    depth = 0
    for i in range(len(expr) - 1, -1, -1):
        c = expr[i]
        if c in ')}':
            depth += 1
        elif c in '({':
            depth -= 1
        elif c == ',' and depth == 0:
            return expr[:i].strip(), expr[i + 1:].strip()
    die('no argument split in %s in %s' % (expr, FONT_CPP))


def ranges_of(expr, tables):
    m = re.fullmatch(r'\{std::begin\((k\w+)\), std::end\(\1\)\}', expr)
    if m:
        if m.group(1) not in tables:
            die('no %s ranges in %s or %s' % (m.group(1), FONT_CPP, FONT_H))
        return tables[m.group(1)]
    if expr.startswith('cut_ranges(') and expr.endswith(')'):
        a, b = split_last(expr[len('cut_ranges('):-1])
        if b not in tables:
            die('no %s ranges in %s or %s' % (b, FONT_CPP, FONT_H))
        return cut_ranges(ranges_of(a, tables), tables[b])
    die('saver_ranges returns %s, which fontcase.py does not read, in %s' % (expr, FONT_CPP))


def fallback_faces(text, path):
    return re.findall(r'fall \+ "/([^"]+)"', grab(text, r'fonts\.open\(\w+, \{(.*?)\}', 'the fallback faces',
                                                  path).group(1))


def sources():
    cpp, h, main = read(FONT_CPP), read(FONT_H), read(MAIN_CPP)
    tables = range_tables(cpp)
    tables.update(range_tables(h))
    prim = re.findall(r'"([^"]+)"', grab(cpp, r'kFaceFiles\[Fonts::kPrimFaces\] = \{(.*?)\};', 'kFaceFiles',
                                         FONT_CPP).group(1))
    serif = grab(cpp, r'kSerifFace = "([^"]+)";', 'kSerifFace', FONT_CPP).group(1)
    han_files = re.findall(r'\{"([^"]+)"', grab(cpp, r'kHanFaces\[\] = \{(.*?)\};', 'kHanFaces', FONT_CPP).group(1))
    han_name = grab(cpp, r'v\.ranges\.assign\(std::begin\((k\w+)\), std::end\(\1\)\)', 'the Han view ranges',
                    FONT_CPP).group(1)
    if han_name not in tables:
        die('no %s ranges in %s' % (han_name, FONT_CPP))
    body = grab(cpp, r'saver_ranges\(SaverSet set\)\s*\{\s*switch \(set\) \{(.*?)\n    \}\n\}', 'saver_ranges',
                FONT_CPP).group(1)
    sets = {}
    for label, expr in re.findall(r'(case k\w+|default):\s*return (.*?);', body, re.S):
        sets[label.replace('case ', '')] = ranges_of(' '.join(expr.split()).replace('( ', '(').replace(' )', ')'),
                                                    tables)
    if 'default' not in sets:
        die('saver_ranges has no default in %s' % FONT_CPP)
    rows = re.findall(r'\{"([^"]+)",[^{}]*?, (kSaver\w+)\}',
                      grab(cpp, r'kSaverFaces\[\] = \{(.*?)\};', 'kSaverFaces', FONT_CPP).group(1), re.S)
    if not rows:
        die('no kSaverFaces rows in %s' % FONT_CPP)
    saver = [(f, s, sets.get(s, sets['default'])) for f, s in rows]
    fall = fallback_faces(main, MAIN_CPP)
    rescue = fallback_faces(read(RESCUE_CPP), RESCUE_CPP)
    if rescue != fall:
        die('the fallback faces differ: %s in %s, %s in %s' % (' '.join(fall), MAIN_CPP, ' '.join(rescue), RESCUE_CPP))
    if len(prim) != 5 or not fall:
        die('%d kFaceFiles names in %s and %d fallback faces in %s' % (len(prim), FONT_CPP, len(fall), MAIN_CPP))
    return prim, serif, fall, (han_files, tables[han_name]), saver


def unidata(path):
    try:
        with open(path, 'rb') as f:
            raw = f.read()
    except OSError as e:
        die('cannot read %s: %s' % (path, e.strerror))
    if hashlib.sha256(raw).hexdigest() != UNIDATA_SHA256:
        die('%s is not the pinned Unicode 16.0.0 UnicodeData.txt (sha256 %s)' % (path, UNIDATA_SHA256))
    cat, dec, up, low = {}, {}, {}, {}
    for line in raw.decode('utf-8').splitlines():
        f = line.split(';')
        if len(f) != 15:
            die('%s: a line with %d fields' % (path, len(f)))
        c = int(f[0], 16)
        cat[c] = f[2]
        if f[5] and not f[5].startswith('<'):
            dec[c] = [int(v, 16) for v in f[5].split()]
        if f[12]:
            up[c] = int(f[12], 16)
        if f[13]:
            low[c] = int(f[13], 16)
    return cat, dec, up, low


def cmap(path):
    if not os.path.isfile(path):
        die('no %s' % path)
    with open(path, 'rb') as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    font = TTFont(path, lazy=True)
    pick = None
    for t in font['cmap'].tables:
        if (t.platformID == 3 and t.platEncID in (1, 10)) or t.platformID == 0:
            pick = t
    if pick is None or pick.format not in FORMATS:
        die('%s has no cmap subtable stb_truetype reads' % path)
    notdef = font.getGlyphOrder()[0]
    return {c for c, g in pick.cmap.items() if g != notdef}, sha


def inside(c, ranges):
    return any(a <= c <= b for a, b in ranges)


class Faces:
    def __init__(self, fonts, fallback, prim, serif, fall, han, saver):
        self.names = ['kFaceFiles'] + fall
        self.files = []
        self.weights = []
        for n in prim:
            m, sha = cmap(os.path.join(fonts, n))
            self.weights.append([m])
            self.files.append((n, sha, len(m)))
        for n in fall:
            m, sha = cmap(os.path.join(fallback, n))
            for w in self.weights:
                w.append(m)
            self.files.append((n, sha, len(m)))
        self.serif_name, self.serif = serif, None
        if os.path.exists(os.path.join(fonts, serif)):
            self.serif, sha = cmap(os.path.join(fonts, serif))
            self.files.append((serif, sha, len(self.serif)))
        self.han = han
        self.saver = saver

    def draw(self, c, w):
        for i, m in enumerate(self.weights[w]):
            if c in m:
                return i
        return None

    def serif_draw(self, c, w):
        return 'serif' if self.serif is not None and c in self.serif else self.draw(c, w)

    def view(self, c, face, saver):
        name = self.names[face]
        if not saver:
            return 'han' if name in self.han[0] and inside(c, self.han[1]) else ''
        for f, s, r in self.saver:
            if f == name and inside(c, r):
                return s
        return ''


class Data:
    def __init__(self, cat, dec, up, low):
        self.cat, self.dec, self.up, self.low = cat, dec, up, low

    def full(self, c):
        return [x for d in self.dec[c] for x in self.full(d)] if c in self.dec else [c]

    def compose(self, seq):
        hits = [c for c in self.dec if len(self.dec[c]) > 1 and self.full(c) == seq]
        if len(hits) > 1:
            die('%s each decompose to %s' % (', '.join('U+%04X' % c for c in hits),
                                             ' '.join('U+%04X' % c for c in seq)))
        return hits[0] if hits else None

    def greek(self, c):
        return any(a <= c <= b for a, b in GREEK) and self.cat[c].startswith('L')

    def greek_upper(self, c):
        base, *marks = self.full(c)
        kept = [m for m in marks if m not in DROP and m != DIALYTIKA]
        if kept:
            return None, 'Greek with %s U+%04X' % ('ypogegrammeni' if kept[0] == YPOGEGRAMMENI else 'mark', kept[0])
        cap = self.up.get(base, base)
        if DIALYTIKA not in marks:
            return cap, ''
        t = self.compose([cap, DIALYTIKA])
        return t, '' if t is not None else 'Greek, no letter is U+%04X with dialytika' % cap

    def target(self, c, direction):
        if direction == 'lower':
            return self.low.get(c), ''
        if self.greek(c):
            return self.greek_upper(c)
        t = self.up.get(c)
        return CAPITAL_SHARP_S if c == SHARP_S and t is None else t, ''

    def cased(self, c):
        k = self.cat.get(c, 'Cn')
        return not k.startswith('M') and k != 'Sk'


def build(ud, faces):
    weights = range(len(faces.weights))
    for w in weights:
        f = faces.draw(SIGMA, w)
        if f is not None and FINAL_SIGMA in faces.weights[w][f]:
            die('U+03C2 has a glyph in %s, the face of U+03A3: the final sigma rule lands with that face'
                % faces.names[f])
    out = {}
    for direction, _ in DIRS:
        taken, left = [], []
        for c in sorted(ud.cat):
            t, why = ud.target(c, direction)
            if why and c >= 0x80 and ud.cased(c):
                left.append((c, None, why))
                continue
            if c < 0x80 or t is None or t == c or not ud.cased(c) or not ud.cased(t):
                continue
            src = [faces.draw(c, w) for w in weights]
            dst = [faces.draw(t, w) for w in weights]
            none = [None] * len(src)
            sharp = c == SHARP_S and direction == 'UPPER' and ud.up.get(c) is None
            if None not in src and src == dst:
                for w in weights:
                    for saver in (False, True):
                        a, b = faces.view(c, src[w], saver), faces.view(t, dst[w], saver)
                        if a != b:
                            die('U+%04X and U+%04X split across the %s view of %s' % (
                                c, t, a or b, faces.names[src[w]]))
                rule = 'one face'
            elif src == none and None not in dst and len(set(dst)) == 1 and not sharp:
                rule = 'no face'
            else:
                if sharp:
                    left.append((c, t, 'sharp s, U+1E9E not in the face of U+00DF'))
                elif src == none and dst == none:
                    left.append((c, t, 'no face for either letter'))
                elif dst == none:
                    left.append((c, t, 'no face for the pair'))
                else:
                    left.append((c, t, 'split across faces'))
                continue
            if c > 0xFFFF or t > 0xFFFF:
                die('%s U+%04X to U+%04X is above U+FFFF' % (direction, c, t))
            face = faces.names[dst[0]]
            serif = [(faces.serif_draw(c, w), faces.serif_draw(t, w)) for w in weights]
            taken.append((c, t, rule, face, any(a is not None and b is not None and a != b for a, b in serif)))
        out[direction] = (taken, left)
    return out


def page_index(taken):
    starts, i = [], 0
    for p in range(256):
        starts.append(i)
        while i < len(taken) and taken[i][0] >> 8 == p:
            i += 1
    starts.append(len(taken))
    return starts


def header(table):
    out = ['#pragma once', '#include <cstdint>', '', 'namespace fd::fontkey {', '']
    for direction, name in DIRS:
        taken = table[direction][0]
        starts = page_index(taken)
        out.append('inline constexpr uint16_t k%sCasePage[%d] = {' % (name, len(starts)))
        for i in range(0, len(starts), 16):
            out.append('    ' + ' '.join('%d,' % v for v in starts[i:i + 16]))
        out += ['};', '', 'inline constexpr uint16_t k%sCase[%d][2] = {' % (name, len(taken))]
        for i in range(0, len(taken), 6):
            out.append('    ' + ' '.join('{0x%04X, 0x%04X},' % (c, t) for c, t, *_ in taken[i:i + 6]))
        out += ['};', '']
    out += ['}', '']
    return '\n'.join(out)


def report(table, faces):
    out = ['face %s %s cmap %d' % (n, sha[:16], k) for n, sha, k in faces.files]
    if faces.serif is None:
        out.append('face %s absent: serif styles draw from the weight faces, no serif split pairs' % faces.serif_name)
    for direction, _ in DIRS:
        taken, left = table[direction]
        out.append('%s: %d pairs' % (direction, len(taken)))
        for rule in ('one face', 'no face'):
            got = [p for p in taken if p[2] == rule]
            per = {}
            for p in got:
                per[p[3]] = per.get(p[3], 0) + 1
            out.append('%s %s: %d (%s)' % (direction, rule, len(got),
                                          ', '.join('%s %d' % (f, n) for f, n in sorted(per.items()))))
        pages = {}
        for c, *_ in taken:
            pages[c >> 8] = pages.get(c >> 8, 0) + 1
        out.append('%s by page: %s' % (direction, ', '.join('%02X: %d' % (p, n) for p, n in sorted(pages.items()))))
        out += ['%s no face U+%04X to U+%04X, %s' % (direction, c, t, f) for c, t, r, f, _ in taken if r == 'no face']
        out += ['%s serif split U+%04X to U+%04X' % (direction, c, t) for c, t, _, _, s in taken if s]
        out += ['%s out U+%04X to %s, %s' % (direction, c, 'none' if t is None else 'U+%04X' % t, why)
                for c, t, why in left]
    weights = range(len(faces.weights))
    draws = sorted({faces.names[f] for f in (faces.draw(CAPITAL_SHARP_S, w) for w in weights) if f is not None})
    out.append('U+1E9E drawn by %s' % (', '.join(draws) if draws else 'no face'))
    return '\n'.join(out) + '\n'


def pairs_in(text, name, path):
    m = grab(text, r'k%sCase\[\d+\]\[2\] = \{(.*?)\};' % name, 'k%sCase' % name, path)
    return [(int(a, 16), int(b, 16)) for a, b in RANGE.findall(m.group(1))]


def compare(text, path, table):
    try:
        with open(path) as f:
            old = f.read()
    except OSError as e:
        die('cannot read %s: %s' % (path, e.strerror))
    if old == text:
        return
    for direction, name in DIRS:
        have = pairs_in(old, name, path)
        want = [(c, t) for c, t, *_ in table[direction][0]]
        for i in range(max(len(have), len(want))):
            a = 'U+%04X to U+%04X' % have[i] if i < len(have) else 'nothing'
            b = 'U+%04X to U+%04X' % want[i] if i < len(want) else 'nothing'
            if a != b:
                die('%s %s pair %d is %s, the faces give %s: run fontcase.py write' % (path, direction, i, a, b))
    die('%s is not the header the faces give: run fontcase.py write' % path)


def main(argv):
    if len(argv) != 6 or argv[1] not in ('write', 'check'):
        die('usage: fontcase.py write|check UNICODEDATA FONTS_DIR FALLBACK_DIR HEADER')
    ud = Data(*unidata(argv[2]))
    prim, serif, fall, han, saver = sources()
    faces = Faces(argv[3], argv[4], prim, serif, fall, han, saver)
    table = build(ud, faces)
    text = header(table)
    sys.stdout.write(report(table, faces))
    if argv[1] == 'check':
        compare(text, argv[5], table)
        return
    with open(argv[5], 'w') as f:
        f.write(text)


if __name__ == '__main__':
    main(sys.argv)
