#!/usr/bin/env python3
import bisect
import glob
import lzma
import os
import re
import shutil
import subprocess
import sys

HEAD = re.compile(r'^(exit|hang|stopkill|rescue) (\S+) at (\S+) up (\S+)(.*)$')
SYM = re.compile(r'^\s+0x([0-9a-f]+)\s{2,}(?!0x|PROVIDE\b)(\S(?:.*\S)?)\s*$')
INSEC = re.compile(r'^ (\.\S+)(\s+0x[0-9a-f]+\s+0x[0-9a-f]+\s+\S.*)?$')


def store():
    conf = os.path.expanduser('~/.config/funeos/maps')
    s = os.environ.get('FUNEOS_MAPS', '')
    if not s:
        try:
            with open(conf) as f:
                s = f.readline().strip()
        except OSError:
            s = ''
    if not s:
        print('crashmap: no map store: set FUNEOS_MAPS or write the store dir as the first line of %s' % conf,
              file=sys.stderr)
        sys.exit(3)
    if not s.startswith('/'):
        print('crashmap: map store %s is not an absolute path (FUNEOS_MAPS or the first line of %s)' % (s, conf),
              file=sys.stderr)
        sys.exit(3)
    return s


def clean(s):
    out = ''
    for c in s:
        if c.isascii() and (c.islower() or c.isdigit() or c in '._-'):
            out += c
        elif c.isascii() and c.isupper():
            out += c.lower()
        else:
            out += '_'
    return out or 'none'


def read_map(path):
    raw = open(path, 'rb').read()
    if path.endswith('.xz'):
        raw = lzma.decompress(raw)
    lines = raw.decode('utf-8', 'replace').split('\n')
    start = next((i for i, l in enumerate(lines) if l.startswith('Linker script and memory map')), 0)
    secs = []
    syms = []
    i = start
    while i < len(lines):
        line = lines[i]
        m = INSEC.match(line)
        if m:
            rest = m.group(2)
            if rest is None and i + 1 < len(lines):
                i += 1
                rest = lines[i]
            f = rest.split() if rest else []
            if len(f) >= 3 and f[0].startswith('0x') and f[1].startswith('0x'):
                a, n = int(f[0], 16), int(f[1], 16)
                if n:
                    secs.append((a, a + n, m.group(1), ' '.join(f[2:])))
            i += 1
            continue
        s = SYM.match(line)
        if s and ' = ' not in s.group(2):
            syms.append((int(s.group(1), 16), s.group(2)))
        i += 1
    secs.sort()
    syms.sort()
    return secs, syms


def demangle(names):
    out = {n: n for n in names}
    raw = [n for n in names if n.startswith('_Z')]
    if not raw or not shutil.which('c++filt'):
        return out
    got = subprocess.run(['c++filt'], input='\n'.join(raw) + '\n', capture_output=True, text=True).stdout.split('\n')
    out.update({n: got[i] for i, n in enumerate(raw) if i < len(got) and got[i]})
    return out


class Map:
    def __init__(self, path):
        self.path = path
        self.secs, self.syms = read_map(path)
        self.starts = [s[0] for s in self.secs]
        self.saddr = [s[0] for s in self.syms]
        self.names = demangle(sorted({s[1] for s in self.syms}))

    def find(self, a):
        i = bisect.bisect_right(self.starts, a) - 1
        if i < 0 or a >= self.secs[i][1]:
            return None
        lo, hi, sec, obj = self.secs[i]
        j = bisect.bisect_right(self.saddr, a) - 1
        sym = None
        if j >= 0 and self.syms[j][0] >= lo:
            sym = self.syms[j]
        return sec, obj, sym


def parse(path):
    blocks = []
    cur = None
    rec = None
    for line in open(path, errors='replace').read().split('\n'):
        h = HEAD.match(line)
        if h:
            m = re.search(r' md5 ([0-9a-f]{32})', h.group(5))
            cur = {'head': line, 'kind': h.group(1), 'status': h.group(2), 'md5': m.group(1) if m else None,
                   'recs': [], 'none': False}
            blocks.append(cur)
            rec = None
            continue
        if cur is None and line.startswith('crash 1 '):
            cur = {'head': 'a record with no launcher line', 'kind': '', 'status': '', 'md5': None, 'recs': [],
                   'none': False}
            blocks.append(cur)
        if cur is None:
            continue
        if line in ('no player record', 'memory gate') or rec is None and line.startswith('anon '):
            cur['none'] = line
            continue
        r = re.match(r'^crash 1 (\S+)$', line)
        if r:
            rec = {'prog': r.group(1), 'lines': {}, 'img': [], 'ret': [], 'thr': [], 'end': False}
            cur['recs'].append(rec)
            continue
        if rec is None or rec['end']:
            continue
        w = line.split()
        if not w:
            continue
        if w[0] == 'end':
            rec['end'] = True
        elif w[0] == 'img' and len(w) == 4 and num(w[2]) is not None and num(w[3]) is not None:
            rec['img'].append((w[1], num(w[2]), num(w[3])))
        elif w[0] == 'ret':
            rec['ret'] = [v for v in (num(x) for x in w[1:]) if v is not None]
        elif w[0] == 'thr' and len(w) > 2:
            rec['thr'].append(w)
        else:
            rec['lines'][w[0]] = w
    return blocks


def kv(rec, line, key):
    w = rec['lines'].get(line, [])
    for i in range(len(w) - 1):
        if w[i] == key:
            return w[i + 1]
    return None


def num(s):
    try:
        return int(s, 16)
    except (TypeError, ValueError):
        return None


def find_key(blk, rec):
    base = store()
    if blk['md5']:
        p = os.path.join(base, blk['md5'])
        if os.path.isdir(p):
            return p, False
        if not rec or rec['prog'] == 'funeos':
            return None, False
    v = kv(rec, 'version', 'version') if rec else None
    best = None
    for b in glob.glob(os.path.join(base, '*', 'build')):
        for line in open(b, errors='replace'):
            w = line.split()
            if len(w) == 2 and w[0] == 'version' and v and clean(w[1]) == v:
                t = os.path.getmtime(b)
                if best is None or t > best[0]:
                    best = (t, os.path.dirname(b))
    return (best[1], True) if best else (None, False)


def objdump(path, at):
    tool = os.environ.get('OBJDUMP', 'objdump')
    if not shutil.which(tool):
        return []
    out = subprocess.run([tool, '-d', '--start-address=0x%x' % at, '--stop-address=0x%x' % (at + 16), path],
                         capture_output=True, text=True).stdout
    return [l for l in out.split('\n') if re.match(r'^\s+[0-9a-f]+:', l)]


def where(word, rec, mp, gl):
    for name, b, n in rec['img']:
        if b <= word < b + n:
            return '%s +0x%x' % (name, word - b)
    base = num(kv(rec, 'base', 'base')) or 0
    if rec['prog'] == 'funeos-gl' and mp is None:
        t = (kv(rec, 'base', 'text') or '').split('-', 1)
        lo = num(t[0])
        hi = num(t[1]) if len(t) == 2 else None
        if lo is not None and hi is not None and lo <= word < hi:
            out = 'funeos-gl +0x%x' % (word - base)
            if gl:
                out += ''.join('\n        ' + l.strip() for l in objdump(gl, word - base))
            return out
        return 'not in funeos-gl or an image'
    if mp is None:
        return 'no map'
    f = mp.find(word - base)
    if f is None:
        return 'past the map'
    sec, obj, sym = f
    if sym is None:
        return '%s in %s' % (sec, obj)
    return '%s +0x%x in %s' % (mp.names.get(sym[1], sym[1]), word - base - sym[0], obj)


MAPS = {}


def load(path):
    if path not in MAPS:
        MAPS[path] = Map(path)
    return MAPS[path]


def show(blk, forced):
    print(blk['head'])
    if blk['none'] and not blk['recs']:
        print('  ' + blk['none'])
    for rec in blk['recs']:
        key, by_version = (None, False) if forced else find_key(blk, rec)
        mp = None
        gl = None
        if forced:
            mp = load(forced)
        elif key and os.path.isfile(os.path.join(key, rec['prog'] + '.map.xz')):
            mp = load(os.path.join(key, rec['prog'] + '.map.xz'))
        if key and os.path.isfile(os.path.join(key, 'funeos-gl')):
            gl = os.path.join(key, 'funeos-gl')
        ver = kv(rec, 'version', 'version') or 'none'
        print('  %s thread %s sig %s mark %s hb %s version %s' %
              (rec['prog'], kv(rec, 'pid', 'thread'), kv(rec, 'sig', 'sig'), kv(rec, 'mark', 'mark'),
               kv(rec, 'mark', 'hb'), ver))
        if rec['prog'] == 'funeos-gl' and mp is None:
            print('  helper copy %s' % gl if gl else '  no helper copy kept')
        elif mp is None:
            print('  no map kept for md5 %s, version %s' % (blk['md5'] or 'none', ver))
        else:
            print('  map %s%s' % (mp.path, ' (matched by version only)' if by_version else ''))
        for k in ('pc', 'lr'):
            w = num(kv(rec, 'pc', k))
            if w is not None:
                print('  %-3s 0x%x %s' % (k, w, where(w, rec, mp, gl)))
        if 'side' in rec['lines']:
            print('  stack of its own: %s' % ' '.join(rec['lines']['side'][1:]))
        for name, b, n in rec['img']:
            print('  img %s 0x%x 0x%x' % (name, b, n))
        for w in rec['ret']:
            print('  ret 0x%x %s' % (w, where(w, rec, mp, gl)))
        for w in rec['thr']:
            print('  thread %s %s' % (w[1], w[2]))
            for i in range(3, len(w)):
                v = num(w[i])
                if v:
                    k = w[i - 1] if w[i - 1] in ('pc', 'lr') else 'ret'
                    print('    %-3s 0x%x %s' % (k, v, where(v, rec, mp, gl)))
        if not rec['end']:
            print('  cut: the block has no end line')


def main(argv):
    path = None
    last = 0
    forced = None
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == '--last' and i + 1 < len(argv):
            last = int(argv[i + 1])
            i += 2
        elif a == '--map' and i + 1 < len(argv):
            forced = argv[i + 1]
            i += 2
        elif path is None and not a.startswith('--'):
            path = a
            i += 1
        else:
            print('usage: crashmap.py <crash.log> [--last N] [--map FILE]', file=sys.stderr)
            return 2
    if path is None:
        print('usage: crashmap.py <crash.log> [--last N] [--map FILE]', file=sys.stderr)
        return 2
    blocks = parse(path)
    if last > 0:
        blocks = blocks[-last:]
    if forced is None and any(b['recs'] for b in blocks):
        store()
    for b in blocks:
        show(b, forced)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
