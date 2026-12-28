import argparse
import hashlib
import json
import os
import re
import struct
import sys
import xml.etree.ElementTree as ET
import zlib
from xml.sax.saxutils import quoteattr

HERE = os.path.dirname(os.path.abspath(__file__))
PLAYER = os.path.dirname(HERE)
FONTS = ('selawkl.ttf', 'selawk.ttf', 'selawksb.ttf', 'selawkb.ttf')
TYPES = {
    '.html': 'text/html;charset=utf-8',
    '.js': 'text/javascript;charset=utf-8',
    '.css': 'text/css;charset=utf-8',
    '.svg': 'image/svg+xml',
}
RASTER = ('.png', '.jpg', '.jpeg', '.gif', '.webp')
NAMES = set((
    'aliceblue antiquewhite aqua aquamarine azure beige bisque black blanchedalmond blue blueviolet brown burlywood '
    'cadetblue chartreuse chocolate coral cornflowerblue cornsilk crimson cyan darkblue darkcyan darkgoldenrod '
    'darkgray darkgreen darkgrey darkkhaki darkmagenta darkolivegreen darkorange darkorchid darkred darksalmon '
    'darkseagreen darkslateblue darkslategray darkslategrey darkturquoise darkviolet deeppink deepskyblue dimgray '
    'dimgrey dodgerblue firebrick floralwhite forestgreen fuchsia gainsboro ghostwhite gold goldenrod gray green '
    'greenyellow grey honeydew hotpink indianred indigo ivory khaki lavender lavenderblush lawngreen lemonchiffon '
    'lightblue lightcoral lightcyan lightgoldenrodyellow lightgray lightgreen lightgrey lightpink lightsalmon '
    'lightseagreen lightskyblue lightslategray lightslategrey lightsteelblue lightyellow lime limegreen linen magenta '
    'maroon mediumaquamarine mediumblue mediumorchid mediumpurple mediumseagreen mediumslateblue mediumspringgreen '
    'mediumturquoise mediumvioletred midnightblue mintcream mistyrose moccasin navajowhite navy oldlace olive '
    'olivedrab orange orangered orchid palegoldenrod palegreen paleturquoise palevioletred papayawhip peachpuff peru '
    'pink plum powderblue purple rebeccapurple red rosybrown royalblue saddlebrown salmon sandybrown seagreen seashell '
    'sienna silver skyblue slateblue slategray slategrey snow springgreen steelblue tan teal thistle tomato turquoise '
    'violet wheat white whitesmoke yellow yellowgreen').split())
SYSTEM = set((
    'accentcolor accentcolortext activetext buttonborder buttonface buttontext canvas canvastext field fieldtext '
    'graytext highlight highlighttext linktext mark marktext selecteditem selecteditemtext visitedtext activeborder '
    'activecaption appworkspace background buttonhighlight buttonshadow captiontext inactiveborder inactivecaption '
    'inactivecaptiontext infobackground infotext menu menutext scrollbar threeddarkshadow threedface threedhighlight '
    'threedlightshadow threedshadow window windowframe windowtext currentcolor').split())
VAR = re.compile(r'var\(\s*(--[\w-]+)')
DEFINE = re.compile(r'(?<![\w-])(--[\w-]+)\s*:')
HUE = re.compile(r'^accent\.h(\d+)\s+(#[0-9A-Fa-f]{6})\s+rgb$')
FUNCS = ('rgb', 'rgba', 'hsl', 'hsla', 'hwb', 'lab', 'lch', 'oklab', 'oklch', 'color', 'color-mix')
HEX = re.compile(r'#([0-9a-fA-F]+)(?![0-9A-Za-z_-])')
FUNC = re.compile(r'(?<![\w-])(' + '|'.join(re.escape(f) for f in FUNCS) + r')\s*\(', re.I)
IDENT = re.compile(r'(?<![\w-])-?[A-Za-z_][\w-]*')
WHOLE_HEX = re.compile(r'#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{4}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})')
WHOLE_FUNC = re.compile(r'(?:' + '|'.join(re.escape(f) for f in FUNCS) + r')\s*\(.*\)', re.I | re.S)
TOKEN = re.compile(r'#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{4}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})|transparent')
CSS_PROPS = set((
    'color background background-color background-image fill stroke stop-color flood-color lighting-color caret-color '
    'accent-color text-decoration-color column-rule-color box-shadow text-shadow outline outline-color '
    'scrollbar-color -webkit-text-fill-color -webkit-text-stroke-color').split())
JS_PROPS = re.compile(r'^(?:color|background\w*|border\w*|outline\w*|fill\w*|stroke\w*|stopColor|floodColor|'
                      r'lightingColor|caretColor|accentColor|textDecorationColor|columnRuleColor|boxShadow|textShadow|'
                      r'scrollbarColor|webkitTextFillColor|webkitTextStrokeColor|cssText)$')
ATTRS = set(('fill', 'stroke', 'style', 'color', 'stop-color', 'flood-color', 'lighting-color'))
SVG_TAGS = set(('svg', 'g', 'path', 'circle', 'ellipse', 'rect', 'polygon', 'polyline', 'line'))
SVG_ATTRS = set((
    'xmlns width height viewBox class d cx cy r rx ry x y points x1 y1 x2 y2 transform fill-rule clip-rule '
    'stroke-width stroke-linecap stroke-linejoin stroke-miterlimit opacity fill-opacity stroke-opacity fill '
    'stroke').split())
NAME_OK = re.compile(r'^/[A-Za-z0-9._~/-]{0,254}$')
SEG_OK = re.compile(r'^[A-Za-z0-9._-]+$')
REGEX_AFTER = set(('return', 'typeof', 'case', 'do', 'else', 'in', 'of', 'new', 'delete', 'void', 'throw',
                   'instanceof', 'yield', 'await'))


class Fail(Exception):
    pass


def is_color(text):
    t = text.strip()
    return bool(WHOLE_HEX.fullmatch(t) or WHOLE_FUNC.fullmatch(t) or t.lower() in NAMES)


def scan_value(value, where, css=False):
    v = re.sub(r'"(?:[^"\\]|\\.)*"|\'(?:[^\'\\]|\\.)*\'', ' ', value)
    v = re.sub(r'url\([^)]*\)', ' ', v, flags=re.I)
    for m in HEX.finditer(v):
        if len(m.group(1)) in (3, 4, 6, 8):
            raise Fail('%s: color literal %s' % (where, m.group(0)))
    m = FUNC.search(v)
    if m:
        raise Fail('%s: color function %s()' % (where, m.group(1)))
    for m in IDENT.finditer(v):
        if m.group(0).lower() in NAMES:
            raise Fail('%s: color name %s' % (where, m.group(0)))
        if css and m.group(0).lower() in SYSTEM:
            raise Fail('%s: system color %s' % (where, m.group(0)))


def css_decls(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    out = []
    buf = []
    depth = 0
    i = 0
    while i < len(text):
        c = text[i]
        if c in '"\'':
            j = i + 1
            while j < len(text) and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            buf.append(text[i:j + 1])
            i = j + 1
            continue
        if c == '{':
            depth += 1
            buf = []
        elif c == '}':
            if depth:
                out.append(''.join(buf))
            depth = max(0, depth - 1)
            buf = []
        elif c == ';':
            if depth:
                out.append(''.join(buf))
            buf = []
        else:
            buf.append(c)
        i += 1
    return out


def scan_css(text, where):
    for d in css_decls(text):
        if ':' not in d:
            continue
        name, value = d.split(':', 1)
        scan_value(value, '%s: %s' % (where, name.strip()), True)


def scan_svg(text, where):
    try:
        root = ET.fromstring(text)
    except ET.ParseError as e:
        raise Fail('%s: %s' % (where, e))
    for el in root.iter():
        tag = el.tag.split('}')[-1]
        if tag not in SVG_TAGS:
            raise Fail('%s: element %s' % (where, tag))
        for k, v in el.attrib.items():
            k = k.split('}')[-1]
            if k not in SVG_ATTRS:
                raise Fail('%s: attribute %s' % (where, k))
            if k != 'd':
                scan_value(v, '%s: %s' % (where, k))
        if (el.text or '').strip():
            raise Fail('%s: text in %s' % (where, tag))


def js_tokens(src, at=0, until=None):
    toks = []
    n = len(src)
    i = at
    depth = 0
    while i < n:
        c = src[i]
        if c in ' \t\r\n':
            i += 1
            continue
        if src.startswith('//', i):
            e = src.find('\n', i)
            i = n if e < 0 else e
            continue
        if src.startswith('/*', i):
            e = src.find('*/', i + 2)
            if e < 0:
                raise Fail('unclosed comment')
            i = e + 2
            continue
        if c in '"\'':
            j = i + 1
            s = []
            while j < n and src[j] != c:
                if src[j] == '\\':
                    j, ch = js_escape(src, j)
                    s.append(ch)
                    continue
                if src[j] == '\n':
                    raise Fail('newline in a string')
                s.append(src[j])
                j += 1
            if j >= n:
                raise Fail('unclosed string')
            toks.append(('str', ''.join(s)))
            i = j + 1
            continue
        if c == '`':
            i = js_template(src, i + 1, toks)
            continue
        if c == '/':
            prev = toks[-1] if toks else None
            if prev is None or (prev[0] == 'punct' and prev[1] not in (')', ']', '}')) or (
                    prev[0] == 'ident' and prev[1] in REGEX_AFTER):
                j = i + 1
                cls = False
                while j < n and (src[j] != '/' or cls):
                    if src[j] == '\\':
                        j += 2
                        continue
                    if src[j] == '[':
                        cls = True
                    elif src[j] == ']':
                        cls = False
                    elif src[j] == '\n':
                        raise Fail('newline in a regex')
                    j += 1
                j += 1
                while j < n and (src[j].isalnum() or src[j] == '_'):
                    j += 1
                toks.append(('regex', src[i:j]))
                i = j
                continue
        if c.isalpha() or c in '_$':
            j = i + 1
            while j < n and (src[j].isalnum() or src[j] in '_$'):
                j += 1
            toks.append(('ident', src[i:j]))
            i = j
            continue
        if c.isdigit() or (c == '.' and i + 1 < n and src[i + 1].isdigit()):
            j = i + 1
            while j < n and (src[j].isalnum() or src[j] in '._'):
                j += 1
            toks.append(('num', src[i:j]))
            i = j
            continue
        if until is not None:
            if c == '{':
                depth += 1
            elif c == '}':
                if depth == 0:
                    return toks, i + 1
                depth -= 1
        for p in ('>>>=', '===', '!==', '**=', '<<=', '>>=', '>>>', '...', '=>', '==', '!=', '<=', '>=', '&&', '||',
                  '??', '?.', '++', '--', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '<<', '>>', '**'):
            if src.startswith(p, i):
                toks.append(('punct', p))
                i += len(p)
                break
        else:
            toks.append(('punct', c))
            i += 1
    if until is not None:
        raise Fail('unclosed template expression')
    return toks, i


def js_escape(src, j):
    e = src[j + 1] if j + 1 < len(src) else ''
    simple = {'n': '\n', 't': '\t', 'r': '\r', 'b': '\b', 'f': '\f', 'v': '\v', '0': '\0'}
    if e in simple:
        return j + 2, simple[e]
    if e == 'x':
        return j + 4, chr(int(src[j + 2:j + 4], 16))
    if e == 'u':
        if src[j + 2:j + 3] == '{':
            k = src.find('}', j)
            return k + 1, chr(int(src[j + 3:k], 16))
        return j + 6, chr(int(src[j + 2:j + 6], 16))
    if e == '\n':
        return j + 2, ''
    return j + 2, e


def js_template(src, i, toks):
    part = []
    n = len(src)
    while i < n:
        c = src[i]
        if c == '\\':
            i, ch = js_escape(src, i)
            part.append(ch)
            continue
        if c == '`':
            toks.append(('tmpl', ''.join(part)))
            return i + 1
        if src.startswith('${', i):
            toks.append(('tmpl', ''.join(part)))
            part = []
            inner, i = js_tokens(src, i + 2, '}')
            toks.extend(inner)
            continue
        part.append(c)
        i += 1
    raise Fail('unclosed template')


def scan_js(text, where):
    try:
        toks, _ = js_tokens(text)
    except (Fail, ValueError, IndexError) as e:
        raise Fail('%s: %s' % (where, e))
    for k, v in toks:
        if k in ('str', 'tmpl') and v.strip() and is_color(v):
            raise Fail('%s: color string %r' % (where, v))
    for i, (k, v) in enumerate(toks):
        nxt = toks[i + 1:i + 6]
        if k == 'ident' and v == 'style' and i > 0 and toks[i - 1] == ('punct', '.'):
            if nxt[:1] and nxt[0][0] == 'punct' and nxt[0][1] in ('=', '+='):
                raise Fail('%s: style written from JS' % where)
            if len(nxt) >= 3 and nxt[0] == ('punct', '.') and nxt[1][0] == 'ident' and nxt[2][0] == 'punct' and \
                    nxt[2][1] in ('=', '+=') and JS_PROPS.match(nxt[1][1]):
                raise Fail('%s: .style.%s written from JS' % (where, nxt[1][1]))
            if len(nxt) >= 4 and nxt[0] == ('punct', '[') and nxt[1][0] == 'str' and nxt[2] == ('punct', ']') and \
                    nxt[3][0] == 'punct' and nxt[3][1] in ('=', '+='):
                name = nxt[1][1]
                if name in CSS_PROPS or JS_PROPS.match(name) or name.startswith('--'):
                    raise Fail('%s: style[%r] written from JS' % (where, name))
        if k == 'ident' and v == 'setProperty' and nxt[:1] == [('punct', '(')] and len(nxt) > 1 and \
                nxt[1][0] == 'str':
            name = nxt[1][1]
            if name in CSS_PROPS or name.startswith('--') or name.startswith('border') or name.startswith('outline'):
                raise Fail('%s: setProperty(%r) from JS' % (where, name))
        if k == 'ident' and v in ('setAttribute', 'setAttributeNS') and nxt[:1] == [('punct', '(')]:
            args = [t for t in nxt[1:] if t != ('punct', ',')]
            if v == 'setAttributeNS':
                args = args[1:]
            if args and args[0][0] == 'str' and args[0][1] in ATTRS:
                raise Fail('%s: %s(%r) from JS' % (where, v, args[0][1]))


def read_tokens(path):
    roles = {}
    order = []
    with open(path, encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            w = line.split()
            if not w:
                continue
            if w[0] != 'role' or len(w) < 2 or not re.fullmatch(r'[a-z][a-z0-9-]*', w[1]):
                raise Fail('%s:%d: want role NAME dark VALUE light VALUE' % (path, n))
            name = w[1]
            if name in roles:
                raise Fail('%s:%d: role %s twice' % (path, n, name))
            vals = {}
            rest = w[2:]
            if len(rest) % 2:
                raise Fail('%s:%d: role %s has a set with no value' % (path, n, name))
            for k, v in zip(rest[0::2], rest[1::2]):
                if k not in ('dark', 'light') or k in vals:
                    raise Fail('%s:%d: role %s set %s' % (path, n, name, k))
                if not TOKEN.fullmatch(v):
                    raise Fail('%s:%d: role %s %s value %s, want #rgb, #rgba, #rrggbb, #rrggbbaa or transparent' %
                               (path, n, name, k, v))
                vals[k] = v
            for k in ('dark', 'light'):
                if k not in vals:
                    raise Fail('%s:%d: role %s has no %s value' % (path, n, name, k))
            roles[name] = vals
            order.append(name)
    return [(r, roles[r]) for r in order]


def read_hues(path):
    hues = []
    with open(path, encoding='utf-8') as f:
        for line in f:
            m = HUE.match(line.strip())
            if m:
                hues.append((int(m.group(1)), m.group(2).lower()))
    if not hues:
        raise Fail('%s: no accent.h<degrees> rows' % path)
    return hues


def tokens_css(roles, hues):
    def block(sel, scheme, side):
        lines = ['%s {' % sel, '  color-scheme: %s;' % scheme]
        lines += ['  --%s: %s;' % (r, v[side]) for r, v in roles]
        return lines + ['}']
    out = block(':root', 'light', 'light')
    out += ['@media (prefers-color-scheme: dark) {'] + ['  ' + l for l in block(':root', 'dark', 'dark')] + ['}']
    out += block(':root[data-theme=dark], .mm', 'dark', 'dark')
    out += block(':root[data-theme=light]', 'light', 'light')
    out += ['.hue-%d { --hue: %s; }' % h for h in hues]
    return '\n'.join(out) + '\n'


def read_proto(link):
    src = os.path.join(link, 'proto.txt')
    with open(src, 'rb') as f:
        raw = f.read()
    text = raw.decode('utf-8')
    t = {'consts': {}, 'errs': {}, 'features': {}, 'enums': {}, 'msgs': {}, 'tags': {}}
    major = minor = None
    for n, line in enumerate(text.split('\n'), 1):
        w = line.split()
        if not w:
            continue
        k = w[0]
        if k == 'const' and len(w) == 3:
            v = w[2]
            if re.fullmatch(r'0x[0-9a-fA-F]+', v):
                v = int(v, 16)
            elif re.fullmatch(r'[0-9]+', v):
                v = int(v)
            t['consts'][w[1]] = v
            if w[1] == 'major':
                major = v
            if w[1] == 'minor':
                minor = v
        elif k == 'err' and len(w) == 3:
            t['errs'][w[1]] = int(w[2])
        elif k == 'feature' and len(w) == 3:
            t['features'][w[1]] = int(w[2])
        elif k == 'enum' and len(w) == 4:
            t['enums'].setdefault(w[1], {})[w[3]] = int(w[2])
        elif k == 'msg' and len(w) == 5:
            t['msgs'][w[1]] = [int(w[2], 16), w[3], w[4]]
        elif k == 'tag' and len(w) in (6, 7):
            card = w[5].split(':')[0]
            if card not in ('one', 'list'):
                raise Fail('%s:%d: tag card %s' % (src, n, w[5]))
            t['tags'].setdefault(w[1], []).append([int(w[2]), w[3], w[4], 1 if card == 'list' else 0])
        else:
            raise Fail('%s:%d: bad line' % (src, n))
    if major is None or minor is None:
        raise Fail('%s has no const major or minor' % src)
    lock = os.path.join(link, 'proto.lock')
    want = '%d %d %s' % (major, minor, hashlib.sha256(raw).hexdigest())
    with open(lock, encoding='utf-8') as f:
        have = f.read().strip()
    if have != want:
        raise Fail('%s reads %s, proto.txt gives %s: run player/tools/proto.sh' % (lock, have, want))
    return t, want


def proto_js(t, lock):
    out = ['export const lock = %s;' % json.dumps(lock)]
    for k in ('consts', 'errs', 'features', 'enums', 'msgs', 'tags'):
        out.append('export const %s = %s;' % (k, json.dumps(t[k], separators=(',', ':'), sort_keys=True)))
    return '\n'.join(out) + '\n'


def icon_parts(el):
    parts = []
    for c in el:
        tag = c.tag.split('}')[-1]
        attrs = {k.split('}')[-1]: v for k, v in sorted(c.attrib.items())}
        parts.append([tag, attrs, icon_parts(c)])
    return parts


def read_icons(d):
    icons = {}
    if not os.path.isdir(d):
        return icons
    for f in sorted(os.listdir(d)):
        p = os.path.join(d, f)
        m = re.fullmatch(r'([a-z0-9-]+)(?:\.(dark|light))?\.svg', f)
        if not m or not os.path.isfile(p):
            raise Fail('%s: want NAME.svg, NAME.dark.svg or NAME.light.svg' % p)
        with open(p, encoding='utf-8') as fh:
            text = fh.read()
        scan_svg(text, p)
        root = ET.fromstring(text)
        if root.tag.split('}')[-1] != 'svg':
            raise Fail('%s: root is not svg' % p)
        a = root.attrib
        for k in ('width', 'height', 'viewBox'):
            if k not in a:
                raise Fail('%s: no %s' % (p, k))
        key = m.group(1) + ('.' + m.group(2) if m.group(2) else '')
        icons[key] = {'w': float(a['width']), 'h': float(a['height']), 'view': a['viewBox'],
                      'parts': icon_parts(root), 'theme': m.group(2) or ''}
    for k in icons:
        base = k.split('.')[0]
        if '.' in k and base in icons:
            raise Fail('icons: %s.svg beside %s, want one form' % (base, k))
        if k.endswith('.dark') and base + '.light' not in icons or k.endswith('.light') and base + '.dark' not in icons:
            raise Fail('icons: %s has no other theme' % k)
    return icons


def path_box(d, where):
    xs, ys = [], []
    x = y = sx = sy = 0.0
    cmd = None
    toks = re.findall(r'[A-Za-z]|-?(?:\d+\.\d*|\.\d+|\d+)', d)
    i = 0
    while i < len(toks):
        if toks[i].isalpha():
            cmd = toks[i]
            i += 1
            if cmd in 'Zz':
                x, y = sx, sy
            continue
        n = {'M': 2, 'm': 2, 'L': 2, 'l': 2, 'C': 6, 'c': 6}.get(cmd)
        if n is None or any(t.isalpha() for t in toks[i:i + n]) or len(toks[i:i + n]) < n:
            raise Fail('%s: path data the favicon cannot read near %s' % (where, toks[i]))
        v = [float(t) for t in toks[i:i + n]]
        i += n
        ox, oy = (x, y) if cmd.islower() else (0.0, 0.0)
        pts = [(v[k] + ox, v[k + 1] + oy) for k in range(0, n, 2)]
        xs += [q[0] for q in pts]
        ys += [q[1] for q in pts]
        x, y = pts[-1]
        if cmd in 'Mm':
            sx, sy = x, y
            cmd = 'l' if cmd == 'm' else 'L'
    if not xs:
        raise Fail('%s: an empty path' % where)
    return min(xs), min(ys), max(xs), max(ys)


def num(v):
    t = ('%.2f' % v).rstrip('0').rstrip('.')
    return '0' if t in ('', '-', '-0') else t


def favicon_svg(icon, roles):
    roles = dict(roles)
    defs, paths = [], []
    for tag, a, _ in icon['parts']:
        k = a.get('class', '')
        stops = []
        while 'fune-%s-%d' % (k, len(stops)) in roles:
            stops.append(roles['fune-%s-%d' % (k, len(stops))]['light'])
        if tag != 'path' or len(stops) < 2:
            raise Fail('icons/fune.svg: the favicon wants paths with fune-%s-0 and fune-%s-1 roles' % (k, k))
        x0, y0, x1, y1 = path_box(a['d'], 'icons/fune.svg')
        defs.append('<linearGradient id=%s gradientUnits="userSpaceOnUse" x1="%s" y1="%s" x2="%s" y2="%s">%s'
                    '</linearGradient>' % (quoteattr(k), num(x1), num(y0), num(x0), num(y1), ''.join(
                        '<stop offset="%s" stop-color="%s"/>' % (num(n / (len(stops) - 1)), c)
                        for n, c in enumerate(stops))))
        rule = ' fill-rule=%s' % quoteattr(a['fill-rule']) if 'fill-rule' in a else ''
        paths.append('<path fill=%s%s d=%s/>' % (quoteattr('url(#%s)' % k), rule, quoteattr(a['d'])))
    if 'fune-tile' not in roles:
        raise Fail('tokens: the favicon wants the fune-tile role')
    view = [v for v in re.split(r'[\s,]+', icon['view'].strip()) if v]
    if len(view) != 4:
        raise Fail('icons/fune.svg: the favicon wants a viewBox of 4 numbers, got %r' % icon['view'])
    vx, vy, vw, vh = (float(v) for v in view)
    side = vh * 3 / 2
    at = 'translate(%s %s)' % (num((side - vw) / 2 - vx), num((side - vh) / 2 - vy))
    px = '%g' % (icon['h'] * 3 / 2)
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="%s" height="%s" viewBox="0 0 %s %s"><defs>%s</defs>'
            '<rect width="%s" height="%s" fill="%s"/><g transform="%s">%s</g></svg>\n' %
            (px, px, num(side), num(side), ''.join(defs), num(side), num(side), roles['fune-tile']['light'], at,
             ''.join(paths)))


def icons_js(icons):
    plain = {k: {x: v[x] for x in ('w', 'h', 'view', 'parts')} for k, v in icons.items()}
    return 'export const icons = %s;\n' % json.dumps(plain, separators=(',', ':'), sort_keys=True)


def gz(data):
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    body = c.compress(data) + c.flush()
    return b'\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff' + body + struct.pack('<II', zlib.crc32(data), len(data))


def app_files(app):
    for base, dirs, names in os.walk(app):
        dirs.sort()
        rel_dir = os.path.relpath(base, app)
        if rel_dir == 'icons' or rel_dir.startswith('icons' + os.sep):
            continue
        for n in sorted(names):
            yield os.path.join(base, n), os.path.normpath(os.path.join(rel_dir, n)).replace(os.sep, '/')


def check_vars(files, roles):
    css = [v.decode('utf-8') for k, v in files.items() if k.endswith('.css')]
    known = set('--' + r for r, _ in roles) | {'--hue'}
    for text in css:
        known |= set(DEFINE.findall(re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)))
    for rel, data in sorted(files.items()):
        if rel.endswith(('.css', '.js', '.html')):
            for name in VAR.findall(data.decode('utf-8')):
                if name not in known:
                    raise Fail('%s: var(%s) names no role or custom property' % (rel, name))


def collect(app):
    files = {}
    for p, rel in app_files(app):
        ext = os.path.splitext(p)[1].lower()
        if ext in RASTER:
            raise Fail('%s: a raster image, draw it as SVG or CSS on tokens' % p)
        if ext == '.svg':
            raise Fail('%s: an SVG outside icons/' % p)
        if ext not in TYPES:
            raise Fail('%s: no type for %s' % (p, ext))
        if os.path.islink(p) or not os.path.isfile(p):
            raise Fail('%s: not a regular file' % p)
        if rel in ('proto.js', 'tokens.css', 'icons.js', 'favicon.svg'):
            raise Fail('%s: a generated name' % p)
        with open(p, 'rb') as f:
            data = f.read()
        text = data.decode('utf-8')
        if ext == '.css':
            scan_css(text, p)
        elif ext == '.js':
            scan_js(text, p)
        files[rel] = data
    for base, dirs, names in os.walk(os.path.join(app, 'icons')):
        for n in names:
            if os.path.splitext(n)[1].lower() in RASTER:
                raise Fail('%s: a raster image, draw it as SVG or CSS on tokens' % os.path.join(base, n))
    return files


def build(app, tokens, link, hues, fonts, out):
    roles = read_tokens(tokens)
    files = collect(app)
    check_vars(files, roles)
    gen = {}
    icons = {}
    if files:
        table, lock = read_proto(link)
        gen['proto.js'] = proto_js(table, lock).encode('utf-8')
        gen['tokens.css'] = tokens_css(roles, read_hues(hues)).encode('utf-8')
        icons = read_icons(os.path.join(app, 'icons'))
        gen['icons.js'] = icons_js(icons).encode('utf-8')
        if 'fune' in icons:
            gen['favicon.svg'] = favicon_svg(icons['fune'], roles).encode('utf-8')
        for k in ('proto.js', 'icons.js'):
            scan_js(gen[k].decode('utf-8'), k)
    tree = dict(files)
    tree.update(gen)
    rows = []
    packed = {}
    for rel in sorted(tree):
        name = '/' if rel == 'index.html' else '/' + rel
        path = 'web/' + rel + '.gz'
        data = gz(tree[rel])
        packed[rel + '.gz'] = data
        rows.append((name, TYPES[os.path.splitext(rel)[1]], len(data), hashlib.sha256(data).hexdigest(), path))
    if tree:
        if fonts is None:
            raise Fail('no fonts dir for the manifest font rows')
        for f in FONTS:
            p = os.path.join(fonts, f)
            if not os.path.isfile(p):
                raise Fail('no %s for the manifest' % p)
            with open(p, 'rb') as fh:
                data = fh.read()
            rows.append(('/fonts/' + f, 'font/ttf', len(data), hashlib.sha256(data).hexdigest(), 'fonts/' + f))
    rows.sort()
    for name, typ, size, etag, path in rows:
        if not NAME_OK.fullmatch(name) or any(not SEG_OK.fullmatch(s) or s in ('.', '..') for s in path.split('/')):
            raise Fail('manifest row %s %s: a name or path the helper refuses' % (name, path))
        if size > 0xffffffff:
            raise Fail('manifest row %s: over 4294967295 bytes' % name)
    manifest = ''.join('%s %s %d %s %s\n' % r for r in rows)
    if len(rows) > 256 or len(manifest) > 65536:
        raise Fail('manifest of %d rows, %d bytes: over 256 rows or 64 KiB' % (len(rows), len(manifest)))
    fresh(out)
    for rel, data in packed.items():
        p = os.path.join(out, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as fh:
            fh.write(data)
    with open(os.path.join(out, 'manifest'), 'w', encoding='utf-8') as fh:
        fh.write(manifest)
    total = sum(len(v) for v in packed.values())
    print('build.py: %d files, %d gz bytes, tokens.css %d gz bytes' %
          (len(packed), total, len(packed.get('tokens.css.gz', b''))))
    for side in ('dark', 'light'):
        some = {k: v for k, v in icons.items() if v['theme'] in ('', side)}
        size = len(gz(icons_js(some).encode('utf-8')))
        print('build.py: icons drawn for %s %d, %d gz bytes' % (side, len(some), size))


def fresh(d):
    if os.path.exists(d) and os.listdir(d):
        raise Fail('%s is not empty' % d)
    os.makedirs(d, exist_ok=True)


def main():
    ap = argparse.ArgumentParser(prog='build.py')
    ap.add_argument('--app', default=os.path.join(HERE, 'app'))
    ap.add_argument('--tokens', default=os.path.join(HERE, 'tokens.txt'))
    ap.add_argument('--link', default=os.path.join(PLAYER, 'link'))
    ap.add_argument('--hues', default=os.path.join(PLAYER, 'ui', 'tokens.txt'))
    ap.add_argument('--fonts')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    try:
        build(a.app, a.tokens, a.link, a.hues, a.fonts, a.out)
    except Fail as e:
        print('build.py: %s' % e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
