#!/usr/bin/env python3
import array
import os
import struct
import sys

HEAD = struct.Struct('<15I6i36s')
MAGIC = 0x544C5346
FIELDS = ('magic', 'ver', 'w', 'h', 'pitch', 'fmt', 'slot', 'twin', 'flags', 'version', 'frm', 'gen', 'seq',
          'ground', 'step', 'x0', 'y0', 'hx0', 'hy0', 'hx1', 'hy1', 'why')
NAMES = ('slot-menul0.raw', 'slot-menul1.raw', 'slot-menul1-cpu.raw')
LANES = (('r', 16), ('g', 8), ('b', 0), ('a', 24))


class Bad(Exception):
    pass


def read(path):
    try:
        raw = open(path, 'rb').read()
    except OSError as e:
        raise Bad('%s: %s' % (path, e.strerror))
    if len(raw) < HEAD.size:
        raise Bad('%s: %d bytes, under the %d byte header' % (path, len(raw), HEAD.size))
    h = dict(zip(FIELDS, HEAD.unpack_from(raw)))
    h['why'] = h['why'].split(b'\0', 1)[0].decode('ascii', 'replace')
    if h['magic'] != MAGIC or h['ver'] != 1:
        raise Bad('%s: magic 0x%08x version %d, want 0x%08x version 1' % (path, h['magic'], h['ver'], MAGIC))
    if h['fmt'] == 0:
        if h['w'] or h['h'] or len(raw) != HEAD.size:
            raise Bad('%s: absent with %dx%d and %d bytes' % (path, h['w'], h['h'], len(raw)))
        h['px'] = None
        return h
    if h['fmt'] != 1 or not h['w'] or not h['h'] or h['pitch'] != h['w'] * 4:
        raise Bad('%s: format %d %dx%d pitch %d' % (path, h['fmt'], h['w'], h['h'], h['pitch']))
    if len(raw) != HEAD.size + h['h'] * h['pitch']:
        raise Bad('%s: %d bytes, want %d' % (path, len(raw), HEAD.size + h['h'] * h['pitch']))
    px = array.array('I')
    if px.itemsize != 4:
        raise Bad('array I is %d bytes here' % px.itemsize)
    px.frombytes(raw[HEAD.size:])
    if sys.byteorder != 'little':
        px.byteswap()
    h['px'] = px
    return h


def mean8(l0, x, y):
    w, p = l0['w'], l0['px']
    a, b = y * w + x, (y + 1) * w + x
    q = (p[a], p[a + 1], p[b], p[b + 1])
    out = 0
    for _, sh in LANES:
        out |= ((sum(v >> sh & 255 for v in q) + 2) >> 2) << sh
    return out


def compare(name, l1, l0, dx, dy, region):
    hist = {n: {} for n, _ in LANES}
    w, p = l1['w'], l1['px']
    for x, y in region:
        want, got = mean8(l0, 2 * x + dx, 2 * y + dy), p[y * w + x]
        for n, sh in LANES:
            d = abs((got >> sh & 255) - (want >> sh & 255))
            hist[n][d] = hist[n].get(d, 0) + 1
    worst = {n: max(hist[n]) if hist[n] else 0 for n, _ in LANES}
    for n, _ in LANES:
        bins = ' '.join('%d:%d' % (d, c) for d, c in sorted(hist[n].items()))
        print('slotcmp: %s %s max %d, delta:count %s' % (name, n, worst[n], bins))
    return worst


def say(name, f):
    if f['px'] is None:
        print('slotcmp: %s absent: %s' % (name, f['why']))
        return
    print('slotcmp: %s %dx%d twin %d version %d from %d gen %d seq %d ground %06x at %d,%d hole %d,%d to %d,%d%s' %
          (name, f['w'], f['h'], f['twin'], f['version'], f['frm'], f['gen'], f['seq'], f['ground'], f['x0'],
           f['y0'], f['hx0'], f['hy0'], f['hx1'], f['hy1'], ', menu current' if f['flags'] & 1 else ''))


def check(l0, l1, cpu):
    for name, f, slot, step in ((NAMES[0], l0, 3, 1), (NAMES[1], l1, 4, 2), (NAMES[2], cpu, 4, 2)):
        if f['px'] is not None and (f['slot'] != slot or f['step'] != step):
            raise Bad('%s: slot %d step %d, want slot %d step %d' % (name, f['slot'], f['step'], slot, step))
    gens = [f['gen'] for f in (l0, l1, cpu) if f['px'] is not None]
    if len(set(gens)) > 1:
        raise Bad('the files are of different dumps, gen %s' % ' '.join(str(g) for g in gens))
    if l1['frm'] != l0['version']:
        raise Bad('%s derives from level 0 version %d, %s is version %d' % (NAMES[1], l1['frm'], NAMES[0],
                                                                            l0['version']))
    if cpu['px'] is not None and [cpu[k] for k in ('w', 'h', 'x0', 'y0')] != [l1[k] for k in ('w', 'h', 'x0', 'y0')]:
        raise Bad('%s is %dx%d at %d,%d, %s %dx%d at %d,%d' % (NAMES[2], cpu['w'], cpu['h'], cpu['x0'], cpu['y0'],
                                                               NAMES[1], l1['w'], l1['h'], l1['x0'], l1['y0']))
    dx, dy, w, h = l1['x0'] - l0['x0'], l1['y0'] - l0['y0'], l1['w'], l1['h']
    if 2 + dx < 0 or 2 + dy < 0 or 2 * (w - 2) + dx + 1 >= l0['w'] or 2 * (h - 2) + dy + 1 >= l0['h']:
        raise Bad('level 1 %dx%d at offset %d,%d reaches past level 0 %dx%d' % (w, h, dx, dy, l0['w'], l0['h']))
    return dx, dy


def main():
    if len(sys.argv) > 2 or (len(sys.argv) == 2 and sys.argv[1] in ('-h', '--help')):
        print('usage: slotcmp.py [dir], dir holding %s, %s and %s' % NAMES, file=sys.stderr)
        return 2
    d = sys.argv[1] if len(sys.argv) == 2 else '.'
    try:
        l0, l1, cpu = (read(os.path.join(d, n)) for n in NAMES)
        for name, f in zip(NAMES, (l0, l1, cpu)):
            say(name, f)
        for name, f in zip(NAMES, (l0, l1)):
            if f['px'] is None:
                print('RESULT slotcmp fail: %s absent, %s' % (name, f['why']))
                return 1
        dx, dy = check(l0, l1, cpu)
    except Bad as e:
        print('slotcmp: malformed: %s' % e, file=sys.stderr)
        return 2
    w, h = l1['w'], l1['h']
    x0, y0, x1, y1 = l1['hx0'], l1['hy0'], l1['hx1'], l1['hy1']
    region = [(x, y) for y in range(1, h - 1) for x in range(1, w - 1) if not (x0 <= x < x1 and y0 <= y < y1)]
    print('slotcmp: region level 1 x 1 to %d, y 1 to %d, less the hole %d,%d to %d,%d: %d texels, level 0 offset '
          '%d,%d' % (w - 2, h - 2, x0, y0, x1, y1, len(region), dx, dy))
    bound = 0 if l0['ground'] == 0 else 1
    print('slotcmp: bound at ground %06x: %d LSB a colour channel, 0 in alpha' % (l0['ground'], bound))
    pairs = [('gpu', compare('gpu level 1 against mean8 of level 0', l1, l0, dx, dy, region))]
    if cpu['px'] is None:
        print('slotcmp: cpu level 1 absent, not compared: %s' % cpu['why'])
    elif not cpu['flags'] & 1:
        print('slotcmp: cpu level 1 is not of the current menu, not compared')
    else:
        pairs.append(('cpu', compare('cpu level 1 against mean8 of level 0', cpu, l0, dx, dy, region)))
    print('slotcmp: gpu exact %s' % ('yes' if not any(pairs[0][1].values()) else 'no'))
    ok = all(m['a'] == 0 and max(m['r'], m['g'], m['b']) <= bound for _, m in pairs)
    words = ', '.join('%s max r %d g %d b %d a %d' % (n, m['r'], m['g'], m['b'], m['a']) for n, m in pairs)
    print('RESULT slotcmp %s: %s, ground %06x, %d texels%s' % ('pass' if ok else 'fail', words, l0['ground'],
                                                              len(region), '' if len(pairs) > 1 else ', no cpu'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
