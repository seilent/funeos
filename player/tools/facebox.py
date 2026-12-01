import hashlib
import os
import re
import sys
from fractions import Fraction

from fontTools.ttLib import TTFont

font_h, font_cpp, tokens = sys.argv[1:4]


def grab(path, pattern, what):
    m = re.search(pattern, open(path).read())
    if not m:
        sys.exit('facebox.py: %s not found in %s' % (what, path))
    return m.groups()


def fixed(name):
    for line in open(tokens):
        f = line.split()
        if len(f) == 3 and f[0] == name:
            v = float(f[1]) * 65536
            return int(v - 0.5) if v < 0 else int(v + 0.5)
    sys.exit('facebox.py: no %s in %s' % (name, tokens))


top, bottom = (int(v) for v in grab(font_h, r'kFaceTopMille = (\d+), kFaceBottomMille = (\d+);', 'the face box'))
han, han_em, han_rise = grab(font_cpp, r'kHanFaces\[\] = \{\{"([^"]+)", tok::(\w+), tok::(\w+)\}\};', 'kHanFaces')
em, rise = fixed(han_em), fixed(han_rise)
faces = [os.path.join(d, n) for d in sys.argv[4:] if os.path.isdir(d) for n in sorted(os.listdir(d))
         if n.endswith(('.ttf', '.otf'))]
bad = 0
for p in faces:
    head = TTFont(p, lazy=True)['head']
    raw = head.unitsPerEm
    views = [('', raw, 0)]
    if os.path.basename(p) == han:
        views.append((' han', (raw * 65536 * 2 + em) // (em * 2), Fraction((raw * rise * 2 + 65536) // 131072, raw)))
    sha = hashlib.sha256(open(p, 'rb').read()).hexdigest()[:16]
    for view, upem, lift in views:
        up = Fraction(head.yMax, upem) + lift
        down = Fraction(-head.yMin, upem) - lift
        print('face %s%s %s upem %d top %.4f bottom %.4f' % (os.path.basename(p), view, sha, upem, up, down))
        if up * 1000 > top or down * 1000 > bottom:
            print('facebox.py: %s%s reaches %.4f em up and %.4f em down, past kFaceTopMille %d or kFaceBottomMille %d'
                  ' in %s' % (p, view, up, down, top, bottom, font_h), file=sys.stderr)
            bad = 1
sys.exit(bad)
