import fnmatch
import re
import subprocess
import sys


def sections(path, first='Linker script and memory map', last=None):
    lines = open(path).read().split('\n')
    start = next(i for i, l in enumerate(lines) if l.startswith(first))
    out = []
    current = None
    i = start
    while i < len(lines):
        line = lines[i]
        if last and line.startswith(last):
            break
        head = re.match(r'^(\.\S+)', line)
        if head:
            current = head.group(1)
        m = re.match(r'^ (\.\S+)(\s+0x[0-9a-f]+\s+0x[0-9a-f]+\s+\S.*)?$', line)
        if m:
            rest = m.group(2)
            if rest is None and i + 1 < len(lines):
                i += 1
                rest = lines[i]
            f = rest.split() if rest else []
            if len(f) >= 3 and f[0].startswith('0x') and f[1].startswith('0x'):
                out.append((current, m.group(1), int(f[1], 16), ' '.join(f[2:])))
        i += 1
    return out


def size_of(path, name):
    for line in open(path):
        m = re.match(r'^' + re.escape(name) + r'\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)', line)
        if m:
            return int(m.group(1), 16), int(m.group(2), 16)
    return None


def key(f):
    m = re.search(r'([^/]+\.a\([^)]+\))$', f)
    return m.group(1) if m else '/'.join(f.split('/')[-2:])


def pattern(f, sec):
    m = re.search(r'([^/]+\.a)\(([^)]+)\)$', f)
    if m:
        return '*%s:%s(%s)' % (m.group(1), m.group(2), sec)
    parts = f.split('/')
    return '*/%s(%s)' % ('/'.join(parts[-2:]), sec)


def claims(text):
    return [(obj, secs.split()) for obj, secs in re.findall(r'\*/(fa/[\w.]+)\(([^)]*)\)', text)]


def claimed(k, sec, by):
    return any(k == obj and any(fnmatch.fnmatchcase(sec, p) for p in pats) for obj, pats in by)


def pb(ld, plt, real, binary, objdump):
    blocks = dict(re.findall(r'^\s*(\.\w+)\s*:[^{]*\{([^}]*)\}', open(ld).read(), re.M))
    want, setup = claims(blocks.get('.rt', '')), claims(blocks.get('.rtsetup', ''))
    need, missing = set(), []
    for out, sec, size, f in sections(real):
        if not size or not (sec.startswith('.text') or sec.startswith('.rodata')):
            continue
        k = key(f)
        if claimed(k, sec, setup):
            continue
        if claimed(k, sec, want):
            need.add((sec, k))
            if out != '.rt':
                missing.append((sec, k, f))
    rt = size_of(real, '.rt')
    if not rt:
        print('rtcheck: no .rt section in %s' % real)
        return 1
    for sec, k, f in sorted(set(missing), key=lambda x: (x[1], x[0])):
        print('rtcheck: outside .rt: %s %s, add %s' % (k, sec, pattern(f, sec)))
    allowed = set(l.strip() for l in open(plt) if l.strip())
    d = subprocess.run([objdump, '-d', '--start-address=0x%x' % rt[0], '--stop-address=0x%x' % (rt[0] + rt[1]), binary],
                       capture_output=True, text=True, check=True).stdout
    called = set(re.findall(r'\sb(?:l)?\s+[0-9a-f]+\s+<([^>@+]+)@plt>', d))
    off = sorted(called - allowed)
    for n in off:
        print('rtcheck: .rt calls %s through the PLT, not in %s' % (n, plt.split('/')[-1]))
    setup_at = size_of(real, '.rtsetup') or (0, 0)
    fn, out_of = '', set()
    for line in d.split('\n'):
        m = re.match(r'^[0-9a-f]+ <(.+)>:$', line)
        if m:
            fn = m.group(1)
            continue
        m = re.search(r'\s(?:bl?|b\.\w+|cbn?z|tbn?z)\s+(?:[^<]*,\s*)?([0-9a-f]+)\s+<([^>]+)>', line)
        if not m or m.group(2).endswith('@plt') or '@plt+' in m.group(2):
            continue
        t = int(m.group(1), 16)
        if rt[0] <= t < rt[0] + rt[1]:
            continue
        if setup_at[0] <= t < setup_at[0] + setup_at[1] and fn == '_ZN2fa6Engine11output_loopEv':
            continue
        out_of.add((fn, re.sub(r'\+0x[0-9a-f]+$', '', m.group(2))))
    for f, t in sorted(out_of):
        print('rtcheck: .rt %s branches to %s outside .rt' % (f, t))
    print('rtcheck: %d sections reached from the output thread, %d outside .rt; .rt 0x%x, %d bytes; %d PLT names, '
          '%d off the list; %d branches out of .rt' % (len(need), len(set(missing)), rt[0], rt[1], len(called),
                                                       len(off), len(out_of)))
    return 1 if missing or off or out_of else 0


def main():
    if sys.argv[1] == '--pb':
        return pb(*sys.argv[2:7])
    probe, real = sys.argv[1], sys.argv[2]
    need = set()
    for out, sec, size, f in sections(probe):
        if size and (sec.startswith('.text') or sec.startswith('.rodata')):
            need.add((sec, key(f)))
    linked = sections(real)
    have = set((sec, key(f)) for out, sec, size, f in linked if out == '.rt')
    stubs = set((sec, key(f)) for out, sec, size, f in linked if f == 'linker stubs')
    need = set(n for n in need if n[1] != 'linker stubs' or n in stubs)
    gone = set((sec, key(f)) for out, sec, size, f in sections(real, 'Discarded input sections', 'Memory Configuration'))
    missing = sorted(need - have - gone, key=lambda x: (x[1], x[0]))
    kept = {}
    for out, sec, size, f in linked:
        if size:
            kept.setdefault(sec, []).append((out, f))
    copies = sorted(set((sec, key(f), k) for sec, k in need & gone if re.match(r'\.(text|rodata)(\.unlikely)?\._Z', sec)
                        for out, f in kept.get(sec, []) if out != '.rt' and key(f) != k))
    rt = size_of(real, '.rt')
    if not rt:
        print('rtcheck: no .rt section in %s' % real)
        return 1
    for sec, f in missing:
        print('rtcheck: outside .rt: %s %s, add %s' % (f, sec, pattern(f, sec)))
    for sec, f, k in copies:
        print('rtcheck: outside .rt: %s %s, the copy the link keeps of %s\'s, add *(%s)' % (f, sec, k, sec))
    print('rtcheck: %d sections reached from the output thread, %d outside .rt; .rt 0x%x, %d bytes' %
          (len(need), len(missing) + len(copies), rt[0], rt[1]))
    return 1 if missing or copies else 0


sys.exit(main())
