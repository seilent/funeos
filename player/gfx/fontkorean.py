import sys

from fontTools.ttLib import TTFont

if len(sys.argv) < 5:
    sys.exit('usage: fontkorean.py KOREAN DEFAULT OUT FACE...')
korean, default, out, *faces = sys.argv[1:]


def cmap(p):
    return set(TTFont(p, lazy=True)['cmap'].getBestCmap().keys())


k = cmap(korean)
d = cmap(default)
f = set.intersection(*[cmap(p) for p in faces])
hangul = set(range(0x1100, 0x1200)) | set(range(0xAC00, 0xD7B0))
keep = sorted((k - d - f) | (k & hangul))
runs = []
for c in keep:
    if runs and c == runs[-1][1] + 1:
        runs[-1][1] = c
    else:
        runs.append([c, c])
words = ['%04X' % a if a == b else '%04X-%04X' % (a, b) for a, b in runs]
lines, cur = [], ''
for w in words:
    if cur and len(cur) + 1 + len(w) > 119:
        lines.append(cur)
        cur = w
    else:
        cur = w if not cur else cur + ' ' + w
lines.append(cur)
open(out, 'w').write('\n'.join(lines) + '\n')
print('fontkorean.py: %d code points, %d runs, %d lines' % (len(keep), len(runs), len(lines)))
