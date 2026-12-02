import sys

from fontTools.ttLib import TTFont

src, dst, family = sys.argv[1:]
t = TTFont(src, recalcBBoxes=False, recalcTimestamp=False)
style = t['name'].getDebugName(2)
old = t['name'].getDebugName(6)
ps = family.replace(' ', '') + style
for r in t['name'].names:
    if r.nameID in (1, 16):
        r.string = family
    elif r.nameID == 3:
        r.string = r.toUnicode().replace(old, ps)
    elif r.nameID == 4:
        r.string = family + ' ' + style
    elif r.nameID == 6:
        r.string = ps
for r in t['name'].names:
    s = r.toUnicode(errors='replace')
    if r.nameID not in (0, 7, 13, 14) and ('nanum' in s.lower() or '나눔' in s):
        sys.exit('fontname.py: name %d (%d %d 0x%x) holds %s' % (r.nameID, r.platformID, r.platEncID, r.langID, s))
t.save(dst)
