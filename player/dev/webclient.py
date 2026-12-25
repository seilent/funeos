#!/usr/bin/env python3
import argparse
import base64
import fcntl
import hashlib
import hmac
import math
import os
import secrets
import select
import shlex
import socket
import struct
import sys
import time
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
PROTO = os.environ.get('FUNEOS_PROTO', os.path.join(HERE, '..', 'link', 'proto.txt'))
VECTORS = os.environ.get('FUNEOS_VECTORS', os.path.join(HERE, '..', 'link', 'vectors.txt'))
SUBPROTOCOL = 'funeos-link.1'
WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
WIDTH = {'u8': 1, 'bool': 1, 'u16': 2, 'u32': 4, 'i32': 4, 'u64': 8, 'i64': 8}
CONTEXT = b'funeos-web login 1'
REPLY_S = 95
END_WAIT_S = 600
SYNC_BYTES = 262144

P25519 = 2 ** 255 - 19
P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffff
N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551
B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
G = (0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296,
     0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5)
M_HEX = '02886e2f97ace46e55ba9dd7242579f2993b64e16ef3dcab95afd497333d8fa12f'
N_HEX = '03d8bbd6c639c62937b04d997f38c3770719c629d7014d49a24b4f98baa1292b49'


class LinkError(Exception):
    pass


class Refused(LinkError):
    def __init__(self, code, text):
        super().__init__('code %d %s' % (code, text))
        self.code = code
        self.text = text


class Fault(Exception):
    pass


class Proto:
    def __init__(self, path):
        self.const = {}
        self.err = {}
        self.feature = {}
        self.enums = {}
        self.msgs = {}
        self.types = {}
        self.tags = {}
        self.nums = {}
        with open(path, encoding='utf-8') as f:
            for line in f:
                w = line.split()
                if not w:
                    continue
                if w[0] == 'const':
                    self.const[w[1]] = w[2]
                elif w[0] == 'err':
                    self.err[w[1]] = int(w[2])
                elif w[0] == 'feature':
                    self.feature[w[1]] = int(w[2])
                elif w[0] == 'enum':
                    self.enums.setdefault(w[1], {})[int(w[2])] = w[3]
                elif w[0] == 'msg':
                    self.msgs[int(w[2], 0)] = w[1]
                    self.types[w[1]] = int(w[2], 0)
                elif w[0] == 'tag':
                    self.tags[(w[1], int(w[2]))] = (w[3], w[4], w[5] == 'list')
                    self.nums[(w[1], w[3])] = (int(w[2]), w[4])
        self.errname = {v: k for k, v in self.err.items()}

    def num(self, name):
        return int(self.const[name], 0)

    def kind(self, t):
        if t in WIDTH or t in ('str', 'bytes'):
            return t
        return 'enum' if t in self.enums else 'rec'

    def scope(self, t, flags):
        if flags & self.num('flagError'):
            return 'error'
        name = self.msgs.get(t)
        if name is None:
            return ''
        return name + '.reply' if flags & self.num('flagReply') else name


class Field:
    def __init__(self, tag, name, typ, lst, value):
        self.tag = tag
        self.name = name
        self.typ = typ
        self.lst = lst
        self.value = value


def decode(p, scope, data, out):
    at = 0
    while at < len(data):
        if len(data) - at < 3:
            raise Fault('tlvOverrun')
        tag = data[at]
        n = int.from_bytes(data[at + 1:at + 3], 'little')
        at += 3
        if len(data) - at < n:
            raise Fault('tlvOverrun')
        v = data[at:at + n]
        at += n
        d = p.tags.get((scope, tag))
        if d is None:
            out.append(Field(tag, None, None, False, v))
            continue
        name, typ, lst = d
        if not lst and any(o.name is not None and o.tag == tag for o in out):
            raise Fault('duplicate')
        k = p.kind(typ)
        w = WIDTH.get(typ, 1 if k == 'enum' else 0)
        if w and n != w:
            raise Fault('width')
        if k == 'bool':
            if v[0] > 1:
                raise Fault('bool')
            value = v[0]
        elif k in ('i32', 'i64'):
            value = int.from_bytes(v, 'little', signed=True)
        elif k in ('str', 'bytes'):
            value = v
        elif k == 'rec':
            value = []
            decode(p, typ, v, value)
        else:
            value = int.from_bytes(v, 'little')
        out.append(Field(tag, name, typ, lst, value))


def decode_frame(p, t, flags, body, out):
    if flags & p.num('flagError') and not flags & p.num('flagReply'):
        raise Fault('errorWithoutReply')
    reply = flags & (p.num('flagReply') | p.num('flagError'))
    if t not in p.msgs and not reply:
        return
    decode(p, p.scope(t, flags), body, out)
    if t == p.types['HELLO'] and not reply and get(out, 'magic', 0) != p.num('magic'):
        raise Fault('badMagic')


def encode(p, fields):
    out = b''
    for f in fields:
        if f.name is None:
            v = f.value
        else:
            k = p.kind(f.typ)
            if k == 'rec':
                v = encode(p, f.value)
            elif k in ('str', 'bytes'):
                v = f.value
            elif k in ('i32', 'i64'):
                v = f.value.to_bytes(WIDTH[k], 'little', signed=True)
            else:
                v = f.value.to_bytes(WIDTH.get(f.typ, 1), 'little')
        out += bytes([f.tag]) + struct.pack('<H', len(v)) + v
    return out


def build(p, scope, pairs):
    fields = []
    for name, value in pairs:
        tag, typ = p.nums[(scope, name)]
        if isinstance(value, str):
            value = value.encode('utf-8')
        elif isinstance(value, bool):
            value = int(value)
        fields.append(Field(tag, name, typ, False, value))
    return encode(p, fields)


def get(fields, name, default=None):
    for f in fields:
        if f.name == name:
            return f.value
    return default


def frame(t, flags, seq, body):
    return struct.pack('<HBBH', len(body), t, flags, seq) + body


def unknown_enum(p, fields):
    for f in fields:
        if f.name is None:
            continue
        k = p.kind(f.typ)
        if k == 'enum' and f.value not in p.enums[f.typ]:
            return True
        if k == 'rec' and unknown_enum(p, f.value):
            return True
    return False


def esc(s):
    return s.replace('\\', '\\\\').replace('\n', '\\n').replace('\t', '\\t')


def render(p, fields, prefix, out):
    idx = {}
    for f in fields:
        if f.name is None:
            i = idx.get('@unknown', 0)
            idx['@unknown'] = i + 1
            out.append(('%s@unknown[%d]' % (prefix, i), str(f.tag)))
            continue
        key = prefix + f.name
        if f.lst:
            i = idx.get(f.name, 0)
            idx[f.name] = i + 1
            key += '[%d]' % i
        k = p.kind(f.typ)
        if k == 'rec':
            render(p, f.value, key + '.', out)
        elif k == 'bool':
            out.append((key, 'true' if f.value else 'false'))
        elif k == 'str':
            out.append((key, esc(f.value.decode('utf-8', 'surrogateescape'))))
        elif k == 'bytes':
            out.append((key, f.value.hex()))
        elif k == 'enum':
            out.append((key, p.enums[f.typ].get(f.value, str(f.value))))
        else:
            out.append((key, str(f.value)))


class Reader:
    def __init__(self, p):
        self.p = p
        self.buf = b''
        self.dead = None

    def feed(self, b):
        self.buf += b

    def next(self):
        if self.dead:
            return ('fault', self.dead[0], self.dead[1])
        if len(self.buf) < 6:
            return ('wait',)
        hdr = struct.unpack('<HBBH', self.buf[:6])
        if hdr[0] > self.p.num('maxPayload'):
            self.dead = (hdr, 'oversize')
        elif hdr[2] & self.p.num('flagReserved'):
            self.dead = (hdr, 'reservedFlags')
        if self.dead:
            return ('fault', self.dead[0], self.dead[1])
        if len(self.buf) < 6 + hdr[0]:
            return ('wait',)
        body = self.buf[6:6 + hdr[0]]
        self.buf = self.buf[6 + hdr[0]:]
        return ('frame', hdr, body)


def sha256(b):
    return hashlib.sha256(b).digest()


def hmac256(k, b):
    return hmac.new(k, b, hashlib.sha256).digest()


def hkdf_expand(prk, info, n):
    out = b''
    t = b''
    i = 1
    while len(out) < n:
        t = hmac256(prk, t + info + bytes([i]))
        out += t
        i += 1
    return out[:n]


def hkdf(salt, ikm, info, n):
    return hkdf_expand(hmac256(salt or bytes(32), ikm), info, n)


def x25519(k, u):
    k = bytearray(k)
    k[0] &= 248
    k[31] &= 127
    k[31] |= 64
    s = int.from_bytes(k, 'little')
    x1 = int.from_bytes(u, 'little') & ((1 << 255) - 1)
    x2, z2, x3, z3, swap = 1, 0, x1, 1, 0
    for t in range(254, -1, -1):
        bit = (s >> t) & 1
        if swap ^ bit:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = bit
        a = (x2 + z2) % P25519
        aa = a * a % P25519
        b = (x2 - z2) % P25519
        bb = b * b % P25519
        e = (aa - bb) % P25519
        c = (x3 + z3) % P25519
        d = (x3 - z3) % P25519
        da = d * a % P25519
        cb = c * b % P25519
        x3 = (da + cb) * (da + cb) % P25519
        z3 = x1 * (da - cb) * (da - cb) % P25519
        x2 = aa * bb % P25519
        z2 = e * (aa + 121665 * e) % P25519
    if swap:
        x2, z2 = x3, z3
    return (x2 * pow(z2, P25519 - 2, P25519) % P25519).to_bytes(32, 'little')


def ec_add(a, b):
    if a is None:
        return b
    if b is None:
        return a
    if a[0] == b[0]:
        if (a[1] + b[1]) % P == 0:
            return None
        lam = (3 * a[0] * a[0] - 3) * pow(2 * a[1], -1, P) % P
    else:
        lam = (b[1] - a[1]) * pow(b[0] - a[0], -1, P) % P
    x = (lam * lam - a[0] - b[0]) % P
    return (x, (lam * (a[0] - x) - a[1]) % P)


def ec_mul(k, pt):
    r = None
    for bit in bin(k % N)[2:]:
        r = ec_add(r, r)
        if bit == '1':
            r = ec_add(r, pt)
    return r


def ec_neg(pt):
    return None if pt is None else (pt[0], (P - pt[1]) % P)


def on_curve(pt):
    x, y = pt
    return 0 <= x < P and 0 <= y < P and (y * y - x * x * x + 3 * x - B) % P == 0


def ec_enc(pt):
    return b'\x04' + pt[0].to_bytes(32, 'big') + pt[1].to_bytes(32, 'big')


def ec_dec(b):
    if len(b) == 65 and b[0] == 4:
        pt = (int.from_bytes(b[1:33], 'big'), int.from_bytes(b[33:], 'big'))
    elif len(b) == 33 and b[0] in (2, 3):
        x = int.from_bytes(b[1:], 'big')
        y = pow((x * x * x - 3 * x + B) % P, (P + 1) // 4, P)
        if y & 1 != b[0] & 1:
            y = P - y
        pt = (x, y)
    else:
        raise LinkError('not a P-256 point: %d bytes' % len(b))
    if not on_curve(pt):
        raise LinkError('not a P-256 point')
    return pt


M = ec_dec(bytes.fromhex(M_HEX))
NPT = ec_dec(bytes.fromhex(N_HEX))


def lenfield(b):
    return struct.pack('<Q', len(b)) + b


def commit(pb, nb):
    return sha256(pb + nb)


def sas(pb, pd, nb, nd):
    v = int.from_bytes(sha256(b'funeos-web sas' + pb + pd + nb + nd)[:8], 'big')
    return '%06d' % (v % 1000000)


def pair_keys(shared, pb, pd, nb, nd):
    token = hkdf(nb + nd, shared, b'funeos-web token 1' + pb + pd, 32)
    key = hkdf(b'', token, b'funeos-web key 1' + nb + nd, 32)
    pad = hkdf(nb + nd, shared, b'funeos-web account 1' + pb + pd, 97)
    return token, key, pad


def proof(t, nonce, boot):
    return hmac256(t, b'funeos-web auth 1' + nonce + struct.pack('<Q', boot))


def rotate(t, nonce):
    return hkdf(b'', t, b'funeos-web rot 1' + nonce, 32)


def session_key(t, nonce, boot):
    return hkdf(b'', t, b'funeos-web key 1' + nonce + struct.pack('<Q', boot), 32)


def seal_mac(k, ctr, inner):
    return hmac256(k, struct.pack('<I', ctr) + inner)[:16]


def derive_w(pw, idp, idv, salt, iterations):
    prk = hashlib.pbkdf2_hmac('sha256', lenfield(pw) + lenfield(idp) + lenfield(idv), salt, iterations, 32)
    okm = hkdf_expand(prk, b'funeos-web w 1', 80)
    return int.from_bytes(okm[:40], 'big') % N, int.from_bytes(okm[40:], 'big') % N


def spake_share(w0, x):
    return ec_add(ec_mul(x, G), ec_mul(w0, M))


def spake_keys(context, idp, idv, w0, w1, x, X, Y):
    t = ec_add(Y, ec_neg(ec_mul(w0, NPT)))
    if t is None:
        raise LinkError('the device share is w0 N')
    Z = ec_mul(x, t)
    V = ec_mul(w1, t)
    tt = b''.join(lenfield(b) for b in (context, idp, idv, ec_enc(M), ec_enc(NPT), ec_enc(X), ec_enc(Y), ec_enc(Z),
                                        ec_enc(V), w0.to_bytes(32, 'big')))
    main = sha256(tt)
    ck = hkdf(b'', main, b'ConfirmationKeys', 64)
    return {'tt': tt, 'Z': Z, 'V': V, 'shared': hkdf(b'', main, b'SharedKey', 32),
            'confirm_p': hmac256(ck[:32], ec_enc(Y)), 'confirm_v': hmac256(ck[32:], ec_enc(X))}


def fold(user):
    return ''.join(chr(ord(c) + 32) if 'A' <= c <= 'Z' else c for c in user)


def ws_accept(key):
    return base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()


def ws_mask(data, m):
    n = len(data)
    k = (m * (n // 4 + 1))[:n]
    return (int.from_bytes(data, 'big') ^ int.from_bytes(k, 'big')).to_bytes(n, 'big')


def http_head(s, buf=b''):
    while b'\r\n\r\n' not in buf:
        b = s.recv(4096)
        if not b:
            raise LinkError('connection closed before the response head')
        buf += b
        if len(buf) > 65536:
            raise LinkError('response head over 64 KiB')
    head, rest = buf.split(b'\r\n\r\n', 1)
    lines = head.decode('latin-1').split('\r\n')
    w = lines[0].split(' ', 2)
    if len(w) < 2 or not w[0].startswith('HTTP/') or not w[1].isdigit():
        raise LinkError('bad status line %r' % lines[0])
    headers = []
    for line in lines[1:]:
        k, _, v = line.partition(':')
        headers.append((k.strip(), v.strip()))
    return lines[0], int(w[1]), headers, rest


class Ws:
    def __init__(self, ip, port, timeout):
        host, _, at = ip.partition(':')
        self.s = socket.create_connection((host, int(at or port)), timeout)
        key = base64.b64encode(secrets.token_bytes(16)).decode()
        req = ('GET /link HTTP/1.1\r\nHost: %s\r\nOrigin: http://%s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
               'Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: %s\r\n\r\n'
               % (ip, ip, key, SUBPROTOCOL))
        self.s.sendall(req.encode())
        line, status, headers, self.buf = http_head(self.s)
        h = {k.lower(): v for k, v in headers}
        if status != 101:
            raise LinkError('websocket upgrade: %s' % line)
        if h.get('sec-websocket-accept') != ws_accept(key):
            raise LinkError('websocket upgrade: Sec-WebSocket-Accept %r' % h.get('sec-websocket-accept'))
        if h.get('sec-websocket-protocol') != SUBPROTOCOL:
            raise LinkError('websocket upgrade: Sec-WebSocket-Protocol %r' % h.get('sec-websocket-protocol'))

    def put(self, op, data):
        n = len(data)
        if n < 126:
            h = struct.pack('!BB', 0x80 | op, 0x80 | n)
        elif n < 65536:
            h = struct.pack('!BBH', 0x80 | op, 0x80 | 126, n)
        else:
            h = struct.pack('!BBQ', 0x80 | op, 0x80 | 127, n)
        m = secrets.token_bytes(4)
        try:
            self.s.settimeout(10)
            self.s.sendall(h + m + ws_mask(data, m))
        except socket.timeout:
            raise LinkError('send timed out')
        except OSError as e:
            raise LinkError('send: %s' % e)

    def fill(self, until):
        left = until - time.monotonic()
        if left <= 0:
            raise socket.timeout()
        try:
            self.s.settimeout(left)
            b = self.s.recv(65536)
        except socket.timeout:
            raise
        except OSError as e:
            raise LinkError('recv: %s' % e)
        if not b:
            raise LinkError('connection closed')
        self.buf += b

    def take_ready(self):
        return bool(self.buf)

    def take(self):
        b = self.buf
        if len(b) < 2:
            return None
        op, n, at = b[0] & 0x0f, b[1] & 0x7f, 2
        if n == 126:
            if len(b) < 4:
                return None
            n, at = struct.unpack('!H', b[2:4])[0], 4
        elif n == 127:
            if len(b) < 10:
                return None
            n, at = struct.unpack('!Q', b[2:10])[0], 10
        m = None
        if b[1] & 0x80:
            if len(b) < at + 4:
                return None
            m, at = b[at:at + 4], at + 4
        if len(b) < at + n:
            return None
        data = b[at:at + n]
        self.buf = b[at + n:]
        return op, ws_mask(data, m) if m else data

    def recv(self, until):
        while True:
            got = self.take()
            if got is None:
                self.fill(until)
                continue
            op, data = got
            if op in (0, 2):
                return data
            if op == 9:
                self.put(10, data)
            elif op == 8:
                code = struct.unpack('!H', data[:2])[0] if len(data) >= 2 else 1005
                raise LinkError('websocket closed %d %s' % (code, data[2:].decode('utf-8', 'replace')))
            elif op != 10:
                raise LinkError('websocket opcode %d' % op)

    def close(self):
        try:
            self.put(8, struct.pack('!H', 1000))
        except (OSError, LinkError):
            pass
        self.s.close()


class Link:
    def __init__(self, p, ip, port=80, timeout=10, ws=None):
        self.p = p
        self.ws = ws or Ws(ip, port, timeout)
        self.rd = Reader(p)
        self.seq = 0
        self.key = None
        self.ctr = 0
        self.pushes = []
        self.hello = None
        self.at = 0.0

    def next_seq(self):
        self.seq = self.seq % 65535 + 1
        return self.seq

    def put(self, name, pairs, flags=None):
        t = self.p.types[name]
        seq = self.next_seq()
        flags = self.p.num('flagWant') if flags is None else flags
        self.ws.put(2, frame(t, flags, seq, build(self.p, name, pairs)))
        return seq

    def sealed(self, name, pairs, flags=None):
        if self.key is None:
            raise LinkError('no session key for %s' % name)
        t = self.p.types[name]
        seq = self.next_seq()
        flags = self.p.num('flagWant') if flags is None else flags
        inner = frame(t, flags, seq, build(self.p, name, pairs))
        if len(inner) > self.p.num('maxPayload') - 32:
            raise LinkError('%s over the sealed size' % name)
        self.ctr += 1
        outer = build(self.p, 'WEB_SEALED', [('ctr', self.ctr), ('frame', inner),
                                              ('mac', seal_mac(self.key, self.ctr, inner))])
        self.ws.put(2, frame(self.p.types['WEB_SEALED'], 0, self.next_seq(), outer))
        return seq

    def pump(self, until):
        self.rd.feed(self.ws.recv(until))
        got = []
        while True:
            k = self.rd.next()
            if k[0] == 'wait':
                return got
            if k[0] == 'fault':
                self.pushes.extend(got)
                raise LinkError('link fault %s' % k[2])
            (n, t, flags, seq), body = k[1], k[2]
            fields = []
            try:
                decode_frame(self.p, t, flags, body, fields)
            except Fault as e:
                self.pushes.extend(got)
                raise LinkError('link fault %s in %s' % (e, self.p.msgs.get(t, t)))
            reply = flags & (self.p.num('flagReply') | self.p.num('flagError'))
            if t == self.p.types['PING'] and not reply:
                self.ws.put(2, frame(t, self.p.num('flagReply'), seq, b''))
                continue
            if t == self.p.types['BYE']:
                r = get(fields, 'reason')
                self.pushes.extend(got)
                raise LinkError('BYE %s' % self.p.enums['BYE_REASON'].get(r, r))
            got.append((t, flags, seq, fields, time.monotonic()))

    def wait(self, name, seq, secs):
        t = self.p.types[name]
        rf = self.p.num('flagReply') | self.p.num('flagError')
        until = time.monotonic() + secs
        got = [g for g in self.pushes if g[0] == t and g[2] == seq and g[1] & rf][:1]
        if got:
            self.pushes.remove(got[0])
        while True:
            if not got:
                try:
                    got = self.pump(until)
                except socket.timeout:
                    raise LinkError('no %s reply in %d s' % (name, secs))
            for i, g in enumerate(got):
                if g[0] == t and g[2] == seq and g[1] & rf:
                    self.pushes.extend(got[i + 1:])
                    self.at = g[4]
                    if g[1] & self.p.num('flagError'):
                        raise Refused(get(g[3], 'code', 0), (get(g[3], 'text') or b'').decode('utf-8', 'replace'))
                    return g[3]
                self.pushes.append(g)
            got = []

    def ask(self, name, pairs, secs=10):
        return self.wait(name, self.put(name, pairs), secs)

    def push(self, name, secs):
        t = self.p.types[name]
        until = time.monotonic() + secs
        while True:
            for i, g in enumerate(self.pushes):
                if g[0] == t and not g[1] & self.p.num('flagReply'):
                    return self.pushes.pop(i)[3]
            try:
                self.pushes.extend(self.pump(until))
            except socket.timeout:
                raise LinkError('no %s in %d s' % (name, secs))

    def open(self):
        p = self.p
        r = self.ask('HELLO', [('magic', p.num('magic')), ('major', p.num('major')), ('minor', p.num('minor')),
                               ('appVersion', 'webclient'),
                               ('features', 1 << p.feature['web'] | 1 << p.feature['libDelete'])])
        nonce, web_id = get(r, 'webNonce'), get(r, 'webId')
        if not nonce or len(nonce) != p.num('webNonceBytes') or not web_id or len(web_id) != p.num('webIdBytes'):
            raise LinkError('HELLO reply has no web nonce or web id')
        self.hello = {'nonce': nonce, 'id': web_id, 'boot': get(r, 'bootId', 0), 'account': get(r, 'webAccount', 0),
                      'usb_setup': get(r, 'webUsbSetup', 0),
                      'board': (get(r, 'board') or b'').decode(), 'version': (get(r, 'version') or b'').decode(),
                      'snap': get(r, 'snapRev', 0)}
        return self.hello

    def close(self):
        self.ws.close()


def say(*a):
    print(*a, flush=True)


def password(user):
    pw = os.environ.get('FUNEOS_WEB_PASSWORD')
    if pw is None:
        pw = sys.stdin.readline().rstrip('\n')
    pw = unicodedata.normalize('NFC', pw)
    if len(pw) < 8 or len(pw.encode('utf-8')) > 64 or pw == user:
        raise LinkError('the password needs at least 8 characters, at most 64 bytes, and not the username')
    return pw.encode('utf-8')


def check_user(user):
    if not 1 <= len(user.encode('utf-8')) <= 32 or not user.isprintable():
        raise LinkError('the username needs 1 to 32 bytes of printable text')


def do_pair(p, a):
    link = Link(p, a.ip)
    h = link.open()
    say('hello %s %s web account %s' % (h['board'], h['version'], 'yes' if h['account'] else 'no'))
    sk, nb = secrets.token_bytes(32), secrets.token_bytes(16)
    pb = x25519(sk, b'\x09' + bytes(31))
    try:
        r = link.ask('WEB_PAIR_BEGIN', [('commit', commit(pb, nb))], REPLY_S)
    except Refused as e:
        if e.code == p.err['busy'] and e.text == 'pairing':
            raise LinkError('someone else is pairing: press NO on the device')
        raise LinkError('pairing %s: press PAIR BROWSER on the device first' % e)
    pd, nd = get(r, 'key') or b'', get(r, 'nonce') or b''
    if len(pd) != 32 or len(nd) != 16:
        raise LinkError('WEB_PAIR_BEGIN reply key %d bytes, nonce %d bytes' % (len(pd), len(nd)))
    code = sas(pb, pd, nb, nd)
    shared = x25519(sk, pd)
    if not any(shared):
        raise LinkError('the device pairing key is a small order point')
    say('sas %s %s' % (code[:3], code[3:]))
    r = link.ask('WEB_PAIR_END', [('key', pb), ('nonce', nb), ('label', a.label)], REPLY_S)
    tid = get(r, 'tokenId', 0)
    _, link.key, pad = pair_keys(shared, pb, pd, nb, nd)
    say('paired tokenId %d' % tid)
    return link, pad


def cmd_pair(p, a):
    link, _ = do_pair(p, a)
    link.close()


def cmd_account(p, a):
    check_user(a.user)
    pw = password(a.user)
    link, pad = do_pair(p, a)
    salt = secrets.token_bytes(p.num('webSaltBytes'))
    w0, w1 = derive_w(pw, fold(a.user).encode('utf-8'), link.hello['id'], salt, a.iterations)
    v = w0.to_bytes(32, 'big') + ec_enc(ec_mul(w1, G))
    verifier = bytes(x ^ y for x, y in zip(v, pad))
    seq = link.sealed('WEB_ACCOUNT', [('user', a.user), ('salt', salt), ('iterations', a.iterations),
                                      ('verifier', verifier)])
    r = link.wait('WEB_ACCOUNT', seq, REPLY_S)
    say('account %s tokenId %d' % (a.user, get(r, 'tokenId', 0)))
    link.close()


def login_hello(link):
    h = link.open()
    if not h['boot']:
        raise LinkError('HELLO reply has no bootId: no session key')
    return h


def do_login(p, a):
    check_user(a.user)
    pw = password(a.user)
    info = Link(p, a.ip)
    h = info.open()
    r = info.ask('WEB_LOGIN_INFO', [('user', a.user)])
    info.close()
    salt, it = get(r, 'salt') or b'', get(r, 'iterations', 0)
    if len(salt) != p.num('webSaltBytes') or not p.num('webIterationsMin') <= it <= p.num('webIterationsMax'):
        raise LinkError('WEB_LOGIN_INFO salt %d bytes, iterations %d' % (len(salt), it))
    idp = fold(a.user).encode('utf-8')
    w0, w1 = derive_w(pw, idp, h['id'], salt, it)
    link = Link(p, a.ip)
    h2 = login_hello(link)
    if h2['id'] != h['id']:
        raise LinkError('the web id changed between the two sessions')
    x = secrets.randbelow(N - 1) + 1
    X = spake_share(w0, x)
    try:
        r = link.ask('WEB_LOGIN_BEGIN', [('user', a.user), ('share', ec_enc(X))], REPLY_S)
    except Refused as e:
        raise LinkError('login %s' % e)
    Y = ec_dec(get(r, 'share') or b'')
    k = spake_keys(CONTEXT, idp, h['id'], w0, w1, x, X, Y)
    if not hmac.compare_digest(k['confirm_v'], get(r, 'confirm') or b''):
        link.close()
        raise LinkError('login refused: the device confirm does not match (user or password)')
    try:
        r = link.ask('WEB_LOGIN_END', [('confirm', k['confirm_p']), ('remember', a.remember), ('label', a.label)],
                     REPLY_S)
    except Refused as e:
        raise LinkError('login %s' % e)
    link.key = session_key(k['shared'], h2['nonce'], h2['boot'])
    link.ctr = 0
    tid = get(r, 'tokenId')
    if a.remember and a.token_file:
        if tid is None:
            raise LinkError('WEB_LOGIN_END remembered no session: no tokenId in its reply')
        with TokenLock(a.token_file):
            token_write(a.token_file, {'tokenId': tid, 'cur': remembered_token(k['shared']), 'next': None})
    say('login %s name %s%s' % (a.user, (get(r, 'name') or b'').decode('utf-8', 'replace'),
                                 ' tokenId %d' % tid if tid is not None else ''))
    return link


def remembered_token(shared):
    return hkdf(b'', shared, b'funeos-web token 1', 32)


def token_dir_ok(path):
    d = os.path.dirname(os.path.abspath(path))
    mode = os.stat(d).st_mode & 0o777
    if mode & 0o077:
        raise LinkError('the token dir %s is mode %o, want 700' % (d, mode))


def token_read(path):
    token_dir_ok(path)
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    except FileNotFoundError:
        return None
    with os.fdopen(fd, encoding='ascii') as f:
        if os.fstat(f.fileno()).st_mode & 0o077:
            raise LinkError('the token file %s is open to others' % path)
        rec = dict(line.strip().partition(' ')[::2] for line in f if line.strip())
    try:
        return {'tokenId': int(rec['tokenId']), 'cur': bytes.fromhex(rec['cur']),
                'next': bytes.fromhex(rec['next']) if rec.get('next') else None}
    except (KeyError, ValueError):
        raise LinkError('the token file %s is malformed' % path)


def token_write(path, rec):
    token_dir_ok(path)
    tmp = path + '.new'
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, 'w', encoding='ascii') as f:
        os.fchmod(f.fileno(), 0o600)
        f.write('tokenId %d\ncur %s\n' % (rec['tokenId'], rec['cur'].hex()))
        if rec['next']:
            f.write('next %s\n' % rec['next'].hex())
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


class TokenLock:
    def __init__(self, path, secs=2 * (10 + 2 * REPLY_S)):
        self.path = path + '.lock'
        self.secs = secs
        self.fd = None

    def __enter__(self):
        token_dir_ok(self.path)
        self.fd = os.open(self.path, os.O_WRONLY | os.O_CREAT | os.O_NOFOLLOW, 0o600)
        until = time.monotonic() + self.secs
        while True:
            try:
                fcntl.flock(self.fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                return self
            except BlockingIOError:
                if time.monotonic() >= until:
                    os.close(self.fd)
                    raise LinkError('%s held by another run for %d s' % (self.path, self.secs))
                time.sleep(0.1)

    def __exit__(self, *exc):
        os.close(self.fd)


def auth_order(rec):
    return [rec['next'], rec['cur']] if rec['next'] else [rec['cur']]


def do_auth(p, a, mk=None):
    mk = mk or (lambda: Link(p, a.ip))
    with TokenLock(a.token_file):
        rec = token_read(a.token_file)
        if rec is None:
            raise LinkError('no remembered session in %s' % a.token_file)
        last = None
        for t in auth_order(rec):
            link = mk()
            h = login_hello(link)
            try:
                r = link.ask('WEB_AUTH', [('tokenId', rec['tokenId']), ('proof', proof(t, h['nonce'], h['boot']))],
                             REPLY_S)
            except Refused as e:
                link.close()
                if e.code != p.err['refused']:
                    raise LinkError('auth %s' % e)
                last = e
                continue
            nxt = rotate(t, h['nonce'])
            token_write(a.token_file, {'tokenId': rec['tokenId'], 'cur': t, 'next': nxt})
            link.key = session_key(nxt, h['nonce'], h['boot'])
            link.ctr = 0
            link.wait('DEV_NAME', link.sealed('DEV_NAME', []), REPLY_S)
            token_write(a.token_file, {'tokenId': rec['tokenId'], 'cur': nxt, 'next': None})
            say('login %s name %s tokenId %d by token' % (a.user, (get(r, 'name') or b'').decode('utf-8', 'replace'),
                                                        rec['tokenId']))
            return link
        raise LinkError('auth %s for tokenId %d, and no password login after it' % (last, rec['tokenId']))


def do_session(p, a):
    if a.token_file and not a.remember:
        return do_auth(p, a)
    return do_login(p, a)


def cmd_login(p, a):
    do_session(p, a).close()


def cmd_state(p, a):
    link = do_session(p, a)
    out = []
    render(p, link.push('STATE', a.wait), '', out)
    for k, v in out:
        say('STATE %s %s' % (k, v))
    link.close()


def cmd_get(p, a):
    for method in ('HEAD', 'GET'):
        try:
            s = socket.create_connection((a.ip, 80), a.wait)
        except ConnectionRefusedError:
            say('%s %s refused' % (method, a.path))
            return 3
        s.settimeout(a.wait)
        s.sendall(('%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n' % (method, a.path, a.ip)).encode())
        line, status, headers, rest = http_head(s)
        body = rest
        while method == 'GET':
            b = s.recv(65536)
            if not b:
                break
            body += b
        s.close()
        say('%s %s %s' % (method, a.path, line))
        for k, v in headers:
            say('  %s: %s' % (k, v))
        if method == 'GET':
            say('  body %d bytes' % len(body))
    return 0


def ms_since(t0):
    return (time.monotonic() - t0) * 1000


def quant(v, q):
    if not v:
        return 0.0
    s = sorted(v)
    return s[max(0, math.ceil(q * len(s)) - 1)]


def range_get(ip, path, a, b, secs):
    s = socket.create_connection((ip, 80), secs)
    s.settimeout(secs)
    s.sendall(('GET %s HTTP/1.1\r\nHost: %s\r\nRange: bytes=%d-%d\r\nConnection: close\r\n\r\n'
               % (path, ip, a, b)).encode())
    line, status, headers, rest = http_head(s)
    total = {k.lower(): v for k, v in headers}.get('content-range', '').rpartition('/')[2]
    n = len(rest)
    while True:
        x = s.recv(65536)
        if not x:
            break
        n += len(x)
    s.close()
    return status, n, int(total) if total.isdigit() else 0


class Opts:
    def __init__(self, words):
        self.pos = [w for w in words if '=' not in w]
        self.kv = dict(w.split('=', 1) for w in words if '=' in w)

    def get(self, k, d=None):
        return self.kv.get(k, d)

    def num(self, k, d):
        return float(self.kv[k]) if k in self.kv else d


class Run:
    def __init__(self, p, link, ip):
        self.p = p
        self.link = link
        self.ip = ip
        self.n = 0
        self.snap = link.hello.get('snap', 0)
        self.state = {}
        self.trash = []
        self.names = {}
        self.bg = []
        self.kept = None
        self.acked = None
        self.window = {}
        self.rf = p.num('flagReply') | p.num('flagError')

    def out(self, verb, code, t, *kv):
        say('step %d %s %s ms %.1f%s at %.3f' % (self.n, verb, code, t,
                                                  ''.join(' %s %s' % (kv[i], kv[i + 1]) for i in range(0, len(kv), 2)),
                                                  time.time()))

    def enum(self, e, name):
        for k, v in self.p.enums[e].items():
            if v == name:
                return k
        raise LinkError('%s has no %s' % (e, name))

    def code(self, e):
        return '%s:%s' % (self.p.errname.get(e.code, e.code), e.text.replace(' ', '_') or '-')

    def reply(self, name, seq, t0, secs=REPLY_S):
        try:
            r = self.link.wait(name, seq, secs)
            return r, 'ok', (self.link.at - t0) * 1000
        except Refused as e:
            return None, self.code(e), (self.link.at - t0) * 1000

    def send(self, name, pairs, sealed):
        return self.link.sealed(name, pairs) if sealed else self.link.put(name, pairs)

    def call(self, name, pairs, sealed, secs=REPLY_S):
        t0 = time.monotonic()
        return self.reply(name, self.send(name, pairs, sealed), t0, secs)

    def poll(self, secs):
        until = time.monotonic() + secs
        while True:
            try:
                self.link.pushes.extend(self.link.pump(until))
            except socket.timeout:
                return

    def peek(self):
        if self.link.ws.take_ready() or select.select([self.link.ws.s], [], [], 0)[0]:
            self.poll(0.005)

    def take(self, name):
        t = self.p.types[name]
        got = [g for g in self.link.pushes if g[0] == t and not g[1] & self.rf]
        self.link.pushes = [g for g in self.link.pushes if not (g[0] == t and not g[1] & self.rf)]
        return got

    def seen(self, f):
        out = []
        render(self.p, f, '', out)
        d = dict(out)
        self.state.update(d)
        if 'snapRev' in d:
            self.snap = int(d['snapRev'])
        return d

    def states(self):
        for g in self.take('STATE'):
            self.seen(g[3])

    def track(self, w):
        if w.startswith('@'):
            if w[1:] not in self.names:
                raise LinkError('no row named %s found' % w[1:])
            return self.names[w[1:]][0]
        return int(w)

    def step(self, text):
        self.n += 1
        w = shlex.split(text)
        if w[0] == 'bg':
            return self.st_bg(w[1:])
        getattr(self, 'st_' + w[0])(w[1:])

    def st_sleep(self, w):
        t0 = time.monotonic()
        end = t0 + float(w[0])
        while time.monotonic() < end:
            self.poll(min(0.5, end - time.monotonic()))
        self.states()
        self.out('sleep', 'ok', ms_since(t0))

    def st_state(self, w):
        t0 = time.monotonic()
        secs = float(w[0]) if w else 15
        self.poll(0.3)
        got = self.take('STATE')
        while not got and time.monotonic() < t0 + secs:
            self.poll(min(0.5, t0 + secs - time.monotonic()))
            got = self.take('STATE')
        for g in got:
            self.seen(g[3])
        keys = ('source', 'output', 'playing', 'track', 'positionMs', 'volume', 'libRev', 'snapRev', 'cardFreeMiB')
        self.out('state', 'ok' if got else 'none', ms_since(t0),
                 *[x for k in keys if k in self.state for x in (k, self.state[k])])

    def st_until(self, w):
        t0 = time.monotonic()
        key, want = w[0], w[1]
        secs = float(w[2]) if len(w) > 2 else 15
        at = None
        while at is None and time.monotonic() < t0 + secs:
            for g in self.take('STATE'):
                if self.seen(g[3]).get(key) == want and at is None:
                    at = (g[4] - t0) * 1000
            if at is None:
                self.poll(min(0.25, t0 + secs - time.monotonic()))
        self.out('until', 'ok' if at is not None else 'none', at if at is not None else ms_since(t0), key, want)

    def st_storage(self, w):
        r, code, t = self.call('STORAGE_GET', [], False)
        out = []
        if r is not None:
            render(self.p, r, '', out)
        self.out('storage', code, t, *[x for kv in out for x in kv])

    def st_list(self, w):
        d = w[0] if w else ''
        rows, pages, offset, rev, total, code = [], 0, 0, None, 0, 'ok'
        t0 = time.monotonic()
        while True:
            pairs = [('dir', d), ('offset', offset)] + ([('rev', rev)] if rev is not None else [])
            r, code, _ = self.call('CARD_LIST', pairs, False)
            if r is None:
                break
            pages += 1
            rev, total = get(r, 'rev', 0), get(r, 'total', 0)
            got = [f.value for f in r if f.name == 'entry']
            rows += got
            offset += len(got)
            if not get(r, 'more', 0) or not got:
                break
        t = ms_since(t0)
        if len(w) > 1:
            with open(w[1], 'w', encoding='utf-8', errors='surrogateescape') as f:
                for e in rows:
                    f.write('%s\t%s\t%d\t%s\n' % ((get(e, 'name') or b'').decode('utf-8', 'surrogateescape'),
                                                 'dir' if get(e, 'dir', 0) else 'file', get(e, 'size', 0),
                                                 'locked' if get(e, 'locked', 0) else '-'))
        self.out('list', code, t, 'dir', d or '/', 'pages', pages, 'entries', len(rows), 'total', total)

    def st_trash(self, w):
        rows, total, code = [], 0, 'ok'
        t0 = time.monotonic()
        while True:
            r, code, _ = self.call('TRASH_LIST', [('offset', len(rows))], False)
            if r is None:
                break
            total = get(r, 'total', 0)
            got = [f.value for f in r if f.name == 'entry']
            rows += got
            if not get(r, 'more', 0) or not got:
                break
        self.trash = [get(e, 'id', 0) for e in rows]
        for e in rows:
            path = esc((get(e, 'path') or b'').decode('utf-8', 'replace'))
            say('trash %d %s size %d files %d' % (get(e, 'id', 0), path, get(e, 'size', 0), get(e, 'files', 0)))
        self.out('trash', code, ms_since(t0), 'entries', len(rows), 'total', total)

    def op_pairs(self, w):
        o = Opts(w)
        kind = o.pos[0]
        pairs = [('op', self.enum('CARD_OP_KIND', kind))]
        rest = o.pos[1:]
        if kind == 'restore':
            ids = self.trash if rest == ['all'] else [int(x) for x in rest]
            pairs += [('trash', i) for i in ids]
        else:
            pairs += [('path', x) for x in rest]
        if o.get('to') is not None:
            pairs.append(('to', o.get('to')))
        if o.get('rev') is not None:
            pairs.append(('rev', int(o.get('rev'))))
        for u in (o.get('upload') or '').split(','):
            if u:
                pairs.append(('upload', int(u)))
        return kind, pairs

    def op_out(self, verb, r, code, t, kind):
        kv = ['kind', kind]
        if r is not None:
            kv += ['done', get(r, 'done', 0), 'failed', get(r, 'failed', 0), 'dropped', get(r, 'dropped', 0),
                   'lists', get(r, 'lists', 0)]
            fp = [esc((f.value or b'').decode('utf-8', 'replace')) for f in r if f.name == 'failedPath']
            fw = [self.p.enums['CARD_OP_FAIL'].get(f.value, str(f.value)) for f in r if f.name == 'failedWhy']
            for i, x in enumerate(fp):
                kv += ['failedPath', '%s:%s' % (x.replace(' ', '_'), fw[i] if i < len(fw) else '-')]
        self.out(verb, code, t, *kv)

    def st_op(self, w):
        kind, pairs = self.op_pairs(w)
        r, code, t = self.call('CARD_OP', pairs, True)
        self.op_out('op', r, code, t, kind)

    def st_bg(self, w):
        t0 = time.monotonic()
        if w[0] == 'op':
            kind, pairs = self.op_pairs(w[1:])
            self.bg.append((self.n, 'op', 'CARD_OP', self.send('CARD_OP', pairs, True), t0, kind))
        elif w[0] == 'transport':
            self.bg.append((self.n, 'transport', 'TRANSPORT', self.transport(w[1:]), t0, w[1]))
        else:
            raise LinkError('bg takes op or transport, not %s' % w[0])
        self.out('bg', 'sent', 0.0, 'verb', w[0], 'what', w[1])

    def st_join(self, w):
        for n, verb, name, seq, t0, what in self.bg:
            r, code, t = self.reply(name, seq, t0)
            self.n, keep = n, self.n
            if verb == 'op':
                self.op_out('op', r, code, t, what)
            else:
                self.out('transport', code, t, 'cmd', what)
            self.n = keep
        self.bg = []

    def transport(self, w):
        pairs = [('cmd', self.enum('TRANSPORT_CMD', w[0]))]
        if len(w) > 1:
            pairs.append(('seekMs', int(w[1])))
        return self.send('TRANSPORT', pairs, True)

    def st_transport(self, w):
        t0 = time.monotonic()
        r, code, t = self.reply('TRANSPORT', self.transport(w), t0)
        self.out('transport', code, t, 'cmd', w[0])

    def st_plan(self, w):
        r, code, t = self.call('CARD_PLAN', [('dir', w[0]), ('bytes', int(w[1])), ('files', int(w[2])),
                                             ('dirs', int(w[3]))], True)
        kv = []
        if r is not None:
            for k in ('ok', 'free', 'shortfall', 'dataShortfall'):
                kv += [k, get(r, k, 0)]
        self.out('plan', code, t, *kv)

    def lib_page(self, view, parent, offset, count):
        pairs = [('view', view), ('offset', offset), ('count', count)]
        if parent:
            pairs.append(('parent', parent))
        r, code, t = self.call('LIB_GET', pairs, False)
        libs = self.take('LIB')
        if r is not None and not libs:
            self.poll(0.5)
            libs = self.take('LIB')
        rows, total = [], 0
        for g in libs:
            total = get(g[3], 'total', total)
            if get(g[3], 'snapRev') is not None:
                self.snap = get(g[3], 'snapRev')
            rows += [f.value for f in g[3] if f.name == 'row']
        nxt = get(r, 'next') if r is not None else None
        return code, t, rows, total, nxt

    def st_lib(self, w):
        o = Opts(w)
        view = self.enum('VIEW', o.pos[0])
        pages, count = int(o.num('pages', 1)), int(o.num('count', 50))
        offset, times, nrows, total, code = 0, [], 0, 0, 'ok'
        t0 = time.monotonic()
        dump = open(o.get('rows'), 'w', encoding='utf-8', errors='replace') if o.get('rows') else None
        for i in range(pages):
            code, t, rows, total, nxt = self.lib_page(view, o.get('parent'), offset, count)
            if code != 'ok':
                break
            times.append(t)
            nrows += len(rows)
            for r in rows:
                name = (get(r, 'name') or b'').decode('utf-8', 'replace')
                self.names.setdefault(name, (get(r, 'first', 0), get(r, 'count', 0)))
                if dump:
                    dump.write('%s\t%d\t%d\t%d\t%d\n' % (name, get(r, 'first', 0), get(r, 'count', 0),
                                                         get(r, 'durationMs', 0), get(r, 'added', 0)))
            offset = nxt if nxt is not None else 0
        if dump:
            dump.close()
        self.out('lib', code, ms_since(t0), 'view', o.pos[0], 'pages', len(times), 'rows', nrows, 'total', total,
                 'p50', '%.1f' % quant(times, 0.5), 'p95', '%.1f' % quant(times, 0.95),
                 'max', '%.1f' % max(times or [0]))

    def st_find(self, w):
        o = Opts(w)
        view = self.enum('VIEW', o.pos[0])
        want = o.pos[1:]
        wait = o.num('wait', 0)
        offset, code, tries, n = 0, 'ok', 0, 1
        t0 = time.monotonic()
        while True:
            while any(x not in self.names for x in want):
                code, t, rows, total, nxt = self.lib_page(view, o.get('parent'), offset, 50)
                if code.startswith('busy') and tries < 20:
                    tries += 1
                    self.poll(1)
                    continue
                if code != 'ok' or not rows:
                    break
                for r in rows:
                    name = (get(r, 'name') or b'').decode('utf-8', 'replace')
                    if name in want:
                        self.names[name] = (get(r, 'first', 0), get(r, 'count', 0))
                offset += len(rows)
                if nxt is None and offset >= total:
                    break
            if all(x in self.names for x in want) or time.monotonic() - t0 >= wait:
                break
            self.out('find.try', 'missing' if code == 'ok' else code, ms_since(t0), 'try', n)
            n += 1
            offset, tries = 0, 0
            self.poll(1)
        kv = []
        for x in want:
            kv += [x.replace(' ', '_'), '%d:%d' % self.names[x] if x in self.names else 'missing']
        if wait:
            kv += ['tries', n]
        self.out('find', code if all(x in self.names for x in want) else 'missing', ms_since(t0), *kv)

    def st_dap(self, w):
        o = Opts(w)
        ids = [self.track(x) for x in o.pos[0].split(',')]
        r, code, t = self.call('PLAY', [('track', i) for i in ids] + [('start', int(o.num('start', 0)))], True)
        self.out('dap', code, t, 'tracks', len(ids))

    def st_libdel(self, w):
        o = Opts(w)
        self.poll(0.2)
        self.states()
        pairs = [('snapRev', self.snap), ('bootId', self.link.hello['boot'])]
        if o.get('album'):
            pairs += [('album', self.track(o.get('album'))), ('count', int(o.get('count')))]
        else:
            pairs.append(('track', self.track(o.get('track'))))
        r, code, t = self.call('LIB_DELETE', pairs, True)
        kv = ['deleted', get(r, 'deleted', 0), 'failed', get(r, 'failed', 0)] if r is not None else []
        self.out('libdel', code, t, *kv)

    def ack(self, uid, at, secs):
        until = time.monotonic() + secs
        best = None
        seen = self.window.setdefault(uid, [0, 0])
        while True:
            for g in self.take('CARD_ACK'):
                if get(g[3], 'id', 0) != uid:
                    continue
                c = get(g[3], 'code')
                if c is not None:
                    text = (get(g[3], 'text') or b'').decode('utf-8', 'replace') or '-'
                    return 'abort', self.p.enums['ABORT_CODE'].get(c, str(c)), text, get(g[3], 'durable', 0), g[4]
                best = max(best or 0, get(g[3], 'durable', 0))
                if get(g[3], 'durable') is not None:
                    self.acked = (g[4], get(g[3], 'durable', 0))
                seen[0] = max(seen[0], get(g[3], 'durable', 0))
                seen[1] = max(seen[1], get(g[3], 'wrote', 0))
            if at is None or (best is not None and best >= at) or seen[0] >= at:
                return 'ok', None, None, best or 0, None
            left = until - time.monotonic()
            if left <= 0:
                return 'wait', None, None, best or 0, None
            self.poll(min(left, 0.5))

    def quiet(self, uid, secs):
        until = time.monotonic() + secs
        while True:
            for g in self.take('CARD_ACK'):
                if get(g[3], 'id', 0) == uid and get(g[3], 'code') is None and get(g[3], 'text') == b'quiet':
                    return True
                if get(g[3], 'id', 0) == uid and get(g[3], 'code') is not None:
                    return False
            left = until - time.monotonic()
            if left <= 0:
                return False
            self.poll(min(left, 0.5))

    def room(self, uid, need, secs):
        until = time.monotonic() + secs
        while True:
            k = self.ack(uid, None, 0)
            if k[0] == 'abort' or self.window[uid][1] >= need:
                return k
            left = until - time.monotonic()
            if left <= 0:
                return 'wait', None, None, k[3], None
            self.poll(min(left, 0.05))

    def abort_wait(self, uid, secs):
        until = time.monotonic() + secs
        while time.monotonic() < until:
            k = self.ack(uid, None, 0)
            if k[0] == 'abort':
                return k
            self.poll(0.1)
        return None

    def upload(self, local, remote, o):
        size, mtime = os.path.getsize(local), int(os.stat(local).st_mtime)
        mark, chunk, window = self.p.num('fileMarkBytes'), self.p.num('fileChunk'), self.p.num('fileWindowBytes')
        restart = 'restart' in o.pos
        t0 = time.monotonic()
        while True:
            pairs = [('path', remote), ('size', size), ('mtime', mtime)]
            if 'replace' in o.pos:
                pairs.append(('replace', True))
            if restart:
                pairs.append(('restart', True))
            r, code, t = self.call('CARD_PUT', pairs, True)
            if r is None:
                return code, {'path': remote, 'put_ms': '%.1f' % t}
            uid, at = get(r, 'id', 0), get(r, 'offset', 0)
            self.window[uid] = [0, at]
            info = {'id': uid, 'from': at, 'size': size, 'put_ms': '%.1f' % t}
            self.out('put.open', 'ok', t, 'id', uid, 'from', at, 'size', size, 'path', remote.replace(' ', '_'))
            if 'probe' in o.pos:
                c, code, tc = self.call('CARD_OP', [('op', self.enum('CARD_OP_KIND', 'close')), ('upload', uid)], True)
                info.update({'probed': 1, 'close': code, 'sent': 0})
                return 'ok', info
            h = hashlib.sha256()
            f = open(local, 'rb')
            left = at
            while left:
                b = f.read(min(1 << 20, left))
                if not b:
                    raise LinkError('%s is shorter than the offset %d' % (local, at))
                h.update(b)
                left -= len(b)
            good, miss, sent0, waits, marks, played = at, None, at, [], [], None
            t1 = time.monotonic()
            cut, play, until, pmark = int(o.num('cut', 0)), o.get('play'), o.num('until', 0), int(o.num('pmark', 1))
            result = None
            try:
                while result is None:
                    end = min(size, good + mark)
                    while at < end:
                        n = min(chunk, end - at)
                        k = self.room(uid, at + n - window, REPLY_S)
                        if k[0] == 'ok':
                            data = f.read(n)
                            if play == 'before' and played is None and at + n == end and end == pmark * mark:
                                played = (self.transport(['play']), time.monotonic())
                            self.link.put('CARD_DATA', [('id', uid), ('offset', at), ('data', data)], 0)
                            h.update(data)
                            at += n
                            if (play == 'sync' and played is None and at > (pmark - 1) * mark and
                                    at // SYNC_BYTES != (at - n) // SYNC_BYTES):
                                played = (self.transport(['play']), time.monotonic())
                            if cut and at >= cut:
                                say('put cut at %d of %d, id %d, the client exits with no close' % (at, size, uid))
                                os._exit(9)
                            self.peek()
                            k = self.ack(uid, None, 0)
                        if k[0] != 'ok':
                            result = 'ack_timeout'
                            if k[0] == 'abort':
                                result = 'aborted:%s:%s' % (k[1], k[2].replace(' ', '_'))
                            info.update({'durable': k[3], 'abort_at': at})
                            if played and k[0] == 'abort':
                                info['play_to_abort_ms'] = '%.1f' % ((k[4] - played[1]) * 1000)
                            break
                        if until and time.monotonic() >= until:
                            c, code, tc = self.call('CARD_OP', [('op', self.enum('CARD_OP_KIND', 'close')),
                                                                ('upload', uid)], True)
                            result = 'stopped'
                            info['close'] = code
                            break
                    if result is not None:
                        break
                    if at > good and at % mark == 0:
                        tw = time.monotonic()
                        k = self.ack(uid, at, REPLY_S)
                        waits.append(ms_since(tw))
                        if k[0] != 'ok':
                            result = 'ack_timeout'
                            if k[0] == 'abort':
                                result = 'aborted:%s:%s' % (k[1], k[2].replace(' ', '_'))
                            info.update({'durable': k[3], 'abort_at': at})
                            if played and k[0] == 'abort':
                                info['play_to_abort_ms'] = '%.1f' % ((k[4] - played[1]) * 1000)
                            break
                        pairs = [('id', uid), ('offset', at), ('sha256', h.copy().digest())]
                        if play == 'during' and played is None:
                            tm0 = time.monotonic()
                            ms = self.send('CARD_MARK', pairs, True)
                            played = (self.transport(['play']), time.monotonic())
                            m, code, tm = self.reply('CARD_MARK', ms, tm0)
                            info.update({'mark': code, 'mark_good': get(m, 'good', 0) if m is not None else '-',
                                         'mark_at': at})
                            k = self.abort_wait(uid, 5)
                            result = 'no_abort'
                            if k is not None:
                                result = 'aborted:%s:%s' % (k[1], k[2].replace(' ', '_'))
                                info.update({'durable': k[3], 'abort_at': at,
                                             'play_to_abort_ms': '%.1f' % ((k[4] - played[1]) * 1000)})
                            break
                        m, code, tm = self.call('CARD_MARK', pairs, True)
                        marks.append(tm)
                        if m is None:
                            result = 'mark:' + code
                            break
                        g = get(m, 'good', 0)
                        if g == at:
                            good = at
                        elif miss == good:
                            result = 'mark_miss_twice'
                            break
                        else:
                            miss, good, at = good, g, g
                            self.window[uid] = [g, g]
                            f.seek(0)
                            h = hashlib.sha256()
                            left = g
                            while left:
                                b = f.read(min(1 << 20, left))
                                if not b:
                                    raise LinkError('%s is shorter than the good offset %d' % (local, g))
                                h.update(b)
                                left -= len(b)
                            info['rewound'] = g
                            continue
                    if at >= size:
                        while True:
                            e, code, te = self.call('CARD_END', [('id', uid), ('sha256', h.digest())], True)
                            if e is not None or not (code.startswith('busy') and 'mtp' in code):
                                break
                            info['end_waits'] = info.get('end_waits', 0) + 1
                            if not self.quiet(uid, END_WAIT_S):
                                break
                        info['end_ms'] = '%.1f' % te
                        if e is None and code.startswith('crc') and not restart:
                            restart = True
                            info['crc_restart'] = 1
                            break
                        result = code
                        if e is not None:
                            info['landed'] = esc((get(e, 'path') or b'').decode('utf-8', 'replace')).replace(' ', '_')
            except LinkError as e:
                info.update({'sent': at - sent0, 'good': good})
                self.out('put', 'link_lost', ms_since(t0), *[x for k in sorted(info) for x in (k, info[k])])
                say('put link lost at %d of %d, good %d, id %d: %s' % (at, size, good, uid, e))
                raise
            finally:
                f.close()
            if result is None:
                continue
            secs = time.monotonic() - t1
            info.update({'sent': at - sent0, 'secs': '%.2f' % secs,
                         'MBps': '%.2f' % ((at - sent0) / 1e6 / secs if secs > 0 else 0),
                         'mark_wait_p95': '%.1f' % quant(waits, 0.95), 'mark_p95': '%.1f' % quant(marks, 0.95),
                         'total_ms': '%.1f' % ms_since(t0)})
            if played:
                r2, c2, t2 = self.reply('TRANSPORT', played[0], played[1])
                info.update({'play': c2, 'play_ms': '%.1f' % t2})
                start = None
                until = time.monotonic() + 5
                while start is None and time.monotonic() < until:
                    for g in self.take('STATE'):
                        if self.seen(g[3]).get('playing') == 'true' and g[4] > played[1] and start is None:
                            start = (g[4] - played[1]) * 1000
                    if start is None:
                        self.poll(0.1)
                info['play_to_state_ms'] = '%.1f' % start if start is not None else 'none'
                self.ack(uid, None, 0)
                if self.acked and self.acked[0] > played[1]:
                    info.update({'late_durable': self.acked[1],
                                 'play_to_durable_ms': '%.1f' % ((self.acked[0] - played[1]) * 1000)})
                else:
                    info['play_to_durable_ms'] = 'none'
            return result, info

    def st_put(self, w):
        o = Opts(w)
        code, info = self.upload(o.pos[0], o.pos[1], o)
        self.out('put', code, float(info.get('total_ms', info.get('put_ms', 0))),
                 *[x for k in sorted(info) for x in (k, info[k])])

    def st_putloop(self, w):
        o = Opts(w)
        secs, cap = o.num('secs', 600), int(o.num('max', 2 << 30))
        start, t0 = time.time(), time.monotonic()
        stop = t0 + secs
        n, files, sent, code = 0, 0, 0, 'ok'
        while time.monotonic() < stop and sent < cap:
            c, info = self.upload(o.pos[0], '%s.%d' % (o.pos[1], n), Opts(['until=%f' % stop]))
            n += 1
            sent += int(info.get('sent', 0))
            if c == 'ok':
                files += 1
            elif c != 'stopped':
                code = c
                break
        secs = time.monotonic() - t0
        self.out('putloop', code, secs * 1000, 'files', files, 'uploads', n, 'bytes', sent,
                 'MBps', '%.2f' % (sent / 1e6 / secs if secs > 0 else 0), 'capped', int(sent >= cap),
                 'start_at', '%.3f' % start, 'end_at', '%.3f' % time.time())

    def st_require(self, w):
        t0 = time.monotonic()
        self.poll(0.3)
        self.states()
        if w[0] not in self.state:
            self.st_state(['5'])
        have, want = self.state.get(w[0], '-'), w[1].split(',')
        self.out('require', 'ok' if have in want else 'mismatch', ms_since(t0), w[0], have, 'want', w[1])
        if have not in want:
            raise LinkError('STATE %s is %s, not one of %s' % (w[0], have, w[1]))

    def st_batch(self, w):
        o = Opts(w)
        src, dest = o.pos[0].rstrip('/'), o.pos[1].rstrip('/')
        dirs, files = [dest], []
        for root, ds, fs in os.walk(src):
            ds.sort()
            rel = os.path.relpath(root, src)
            base = dest if rel == '.' else dest + '/' + rel.replace(os.sep, '/')
            dirs += [base + '/' + d for d in ds]
            files += [(os.path.join(root, x), base + '/' + x) for x in sorted(fs)]
        dirs.sort(key=lambda d: d.count('/'))
        nbytes = sum(os.path.getsize(x[0]) for x in files)
        parent = dest.rsplit('/', 1)[0] if '/' in dest else ''
        t0 = time.monotonic()
        r, code, t = self.call('CARD_LIST', [('dir', parent), ('offset', 0)], False)
        self.out('batch.list', code, t, 'dir', parent or '/')
        r, code, t = self.call('CARD_PLAN', [('dir', parent), ('bytes', nbytes), ('files', len(files)),
                                             ('dirs', len(dirs))], True)
        self.out('batch.plan', code, t, 'ok', get(r, 'ok', 0) if r is not None else '-', 'bytes', nbytes,
                 'files', len(files), 'dirs', len(dirs))
        if r is None or not get(r, 'ok', 0):
            return
        tm, bad = time.monotonic(), 0
        for d in dirs:
            m, code, t = self.call('CARD_OP', [('op', self.enum('CARD_OP_KIND', 'mkdir')), ('path', d)], True)
            bad += code != 'ok'
        self.out('batch.mkdir', 'ok' if not bad else 'failed:%d' % bad, ms_since(tm), 'dirs', len(dirs))
        tp, done, sent = time.monotonic(), 0, 0
        opens, datas, ends = [], [], []
        code = 'ok'
        for local, remote in files:
            code, info = self.upload(local, remote, Opts([]))
            if code != 'ok':
                break
            done += 1
            sent += int(info.get('sent', 0))
            end = float(info.get('end_ms', 0))
            opens.append(float(info['put_ms']))
            datas.append(float(info['secs']) * 1000 - end)
            ends.append(end)
        secs = time.monotonic() - tp
        kv = []
        for k, v in (('open', opens), ('data', datas), ('end', ends)):
            kv += [k + '_mean', '%.1f' % (sum(v) / len(v) if v else 0), k + '_p95', '%.1f' % quant(v, 0.95)]
        self.out('batch.put', code, secs * 1000, 'files', done, 'of', len(files), 'bytes', sent,
                 'MBps', '%.2f' % (sent / 1e6 / secs if secs > 0 else 0), *kv)
        self.out('batch', code, ms_since(t0), 'files', done, 'bytes', nbytes)

    def web_play(self, track):
        self.poll(0.1)
        self.states()
        r, code, t = self.call('WEB_PLAY', [('track', track), ('snapRev', self.snap)], True)
        if r is None:
            self.out('play.open', code, t, 'track', track)
            return None
        s = {'id': get(r, 'playId', 0), 'url': '/s/' + (get(r, 'stream') or b'').hex(), 'size': get(r, 'size', 0),
             'dur': get(r, 'durationMs', 0), 'served': 0, 'track': track}
        s['rate'] = s['size'] / s['dur'] if s['dur'] else 0
        self.out('play.open', code, t, 'track', track, 'playId', s['id'], 'size', s['size'], 'durationMs', s['dur'],
                 'mime', (get(r, 'mime') or b'').decode())
        return s

    def st_play(self, w):
        o = Opts(w)
        tracks = [self.track(x) for x in o.pos[0].split(',')]
        each, ahead, pre = o.num('each', 0) * 1000, o.num('ahead', 30) * 1000, o.num('pre', 20) * 1000
        chunk, sample = int(o.num('chunk', 262144)), self.p.num('webSampleMs')
        t0 = time.monotonic()
        cur = self.web_play(tracks[0])
        if cur is None:
            return
        nxt, left, tried = None, tracks[1:], False
        clock, last, playing, first, waiting, low, low_b, sent_at = 0.0, time.monotonic(), False, None, 0, None, None, 0
        reads, codes, changes, plays, first_at, change_at = [], {}, 0, 1, 0.0, 0.0
        while True:
            now = time.monotonic()
            if playing:
                clock += (now - last) * 1000
            last = now
            limit = min(cur['dur'], each) if each else cur['dur']
            if clock >= limit:
                if not left and 'keep' in o.pos:
                    self.kept = cur
                else:
                    self.link.sealed('WEB_PLAY_END', [('playId', cur['id'])], 0)
                if not left:
                    break
                cur, nxt, left, clock, tried = nxt, None, left[1:], 0.0, False
                if cur is None:
                    break
                changes += 1
                plays += 1
                change_at = change_at or time.time()
                sent_at = 0
                continue
            lead = cur['served'] / cur['rate'] - clock if cur['rate'] else 0
            if playing and lead <= 0 and cur['served'] < cur['size']:
                playing = False
                waiting += first is not None
                say('play waiting at %d ms of play %d, %d bytes served' % (clock, cur['id'], cur['served']))
            if not playing and (cur['served'] >= cur['size'] or cur['served'] >= (clock + 2000) * cur['rate']):
                playing = True
                if first is None:
                    first, first_at = ms_since(t0), time.time()
            if playing and first is not None:
                if low is None or lead < low:
                    low, low_b = lead, cur['served'] - int(clock * cur['rate'])
            if playing and (now - sent_at) * 1000 >= sample:
                pairs = [('playId', cur['id']), ('positionMs', int(clock)), ('playing', True)]
                self.link.sealed('WEB_PLAYED', pairs, 0)
                sent_at = now
            if left and not tried and limit - clock <= pre:
                tried = True
                nxt = self.web_play(left[0])
                plays += nxt is not None
            s = None
            if cur['served'] < cur['size'] and cur['served'] < (clock + ahead) * cur['rate']:
                s = cur
            elif nxt and nxt['served'] < min(nxt['size'], ahead * nxt['rate']):
                s = nxt
            if s is None:
                self.poll(0.05)
                continue
            tr = time.monotonic()
            b = min(s['size'], s['served'] + chunk) - 1
            try:
                status, n, total = range_get(self.ip, s['url'], s['served'], b, 10)
            except (OSError, LinkError) as e:
                status, n, total = 'err:%s' % type(e).__name__, 0, 0
            reads.append(ms_since(tr))
            codes[status] = codes.get(status, 0) + 1
            if status != 206:
                say('play read %s at %d of play %d' % (status, s['served'], s['id']))
                break
            s['served'] += n
            if total:
                s['size'], s['rate'] = total, total / s['dur'] if s['dur'] else 0
        self.states()
        self.out('play', 'ok' if not codes or set(codes) == {206} else 'read_failed', ms_since(t0),
                 'dap_playing', self.state.get('playing', '-'), 'plays', plays,
                 'changes', changes, 'first_ms', '%.1f' % (first or 0), 'first_at', '%.3f' % first_at,
                 'change_at', '%.3f' % change_at, 'waiting', waiting,
                 'low_lead_ms', '%.0f' % (low or 0), 'low_lead_bytes', low_b or 0, 'reads', len(reads),
                 'read_p95', '%.1f' % quant(reads, 0.95),
                 'statuses', ','.join('%s:%d' % kv for kv in sorted(codes.items(), key=str)))

    def st_range(self, w):
        t0 = time.monotonic()
        if self.kept is None:
            return self.out('range', 'no_stream', 0.0)
        a = int(w[0]) if w else 0
        try:
            status, n, _ = range_get(self.ip, self.kept['url'], a, a + 65535, 5)
        except (OSError, LinkError) as e:
            status, n = 'err:%s' % type(e).__name__, 0
        self.out('range', status, ms_since(t0), 'playId', self.kept['id'], 'bytes', n)

    def st_end(self, w):
        t0 = time.monotonic()
        if self.kept is not None:
            self.link.sealed('WEB_PLAY_END', [('playId', self.kept['id'])], 0)
            self.kept = None
        self.out('end', 'ok', ms_since(t0))


def cmd_run(p, a):
    link = do_session(p, a)
    r = Run(p, link, a.ip)
    try:
        for s in a.steps:
            r.step(s)
    finally:
        link.close()


def cmd_logs(p, a):
    link = do_session(p, a)
    r = Run(p, link, a.ip)
    data, ident, pieces, last = b'', 0, 0, False
    t0 = time.monotonic()
    try:
        while not last and not (a.pieces and pieces >= a.pieces):
            f, code, t = r.call('LOGS_GET', [('id', ident), ('at', len(data))], True, p.num('svcReplyMs') / 1000)
            if f is None:
                raise LinkError('LOGS_GET %s at %d bytes, %d pieces' % (code, len(data), pieces))
            if get(f, 'at', 0) != len(data) or (ident and get(f, 'id', 0) != ident):
                raise LinkError('LOGS_GET out of order at %d bytes, %d pieces' % (len(data), pieces))
            ident = get(f, 'id', 0)
            data += get(f, 'data') or b''
            last = bool(get(f, 'last', 0))
            pieces += 1
    finally:
        link.close()
    if last:
        with open(a.out, 'wb') as z:
            z.write(data)
    say('logs %s bytes %d pieces %d ms %.0f' % (a.out if last else 'stopped', len(data), pieces, ms_since(t0)))


def load_vectors(path):
    vecs = []
    at = {}
    with open(path, encoding='utf-8', errors='surrogateescape') as f:
        for line in f:
            line = line.rstrip('\n')
            k, name, rest = (line.split(' ', 2) + ['', ''])[:3]
            if k == 'vec':
                at[name] = len(vecs)
                vecs.append({'name': name, 'bytes': b'', 'reads': [], 'dec': [], 'act': ''})
                continue
            v = vecs[at[name]]
            if k == 'hex':
                v['bytes'] += bytes.fromhex(rest)
            elif k == 'reads':
                v['reads'] = [int(x) for x in rest.split(',')]
            elif k == 'act':
                v['act'] = rest
            elif k == 'dec':
                key, _, value = rest.partition(' ')
                v['dec'].append((key, value))
    return vecs


def header_lines(p, hdr, prefix, out):
    n, t, flags, seq = hdr
    out += [(prefix + 'len', str(n)), (prefix + 'type', p.msgs.get(t, '0x%02x' % t)),
            (prefix + 'flags', '0x%02x' % flags), (prefix + 'seq', str(seq))]


def check_vector(p, v, fail):
    rd = Reader(p)
    out = []
    act = 'accept'
    closed = False
    fi = 0
    pos = 0
    for r in v['reads'] or [len(v['bytes'])]:
        if closed:
            break
        rd.feed(v['bytes'][pos:pos + r])
        pos += r
        while not closed:
            k = rd.next()
            if k[0] == 'wait':
                break
            if k[0] == 'fault':
                header_lines(p, k[1], '%d.' % fi, out)
                out.append(('%d.close' % fi, k[2]))
                act, closed = 'close', True
                break
            (n, t, flags, seq), body = k[1], k[2]
            pre = '%d.' % fi
            fi += 1
            header_lines(p, k[1], pre, out)
            fields = []
            fault = None
            try:
                decode_frame(p, t, flags, body, fields)
            except Fault as e:
                fault = str(e)
            render(p, fields, pre + 'body.', out)
            if fault:
                out.append((pre + 'close', fault))
                act, closed = 'close', True
                break
            reply = flags & (p.num('flagReply') | p.num('flagError'))
            if not reply and t not in p.msgs:
                act = 'reply' if flags & p.num('flagWant') else 'skip'
            elif not reply and flags & p.num('flagWant') and unknown_enum(p, fields):
                act = 'reply'
            elif t in p.msgs and encode(p, fields) != body:
                fail('%s: frame %d encodes to other bytes' % (v['name'], fi - 1))
    if not closed and (rd.buf or pos != len(v['bytes'])):
        fail('%s: %d bytes left over' % (v['name'], len(rd.buf)))
    if act != v['act']:
        fail('%s: act %s, want %s' % (v['name'], act, v['act']))
    if out != v['dec']:
        for i in range(max(len(out), len(v['dec']))):
            g = out[i] if i < len(out) else None
            w = v['dec'][i] if i < len(v['dec']) else None
            if g != w:
                fail('%s: got %r want %r' % (v['name'], g, w))
                break


def vec_frame(vecs, name):
    for v in vecs:
        if v['name'] == name:
            return v['bytes']
    raise KeyError(name)


def vec_fields(p, vecs, name):
    b = vec_frame(vecs, name)
    n, t, flags, seq = struct.unpack('<HBBH', b[:6])
    fields = []
    decode_frame(p, t, flags, b[6:6 + n], fields)
    return (t, flags, seq), fields


def selftest(p):
    checks = [0]
    failed = []

    def fail(msg):
        failed.append(msg)

    def check(ok, msg):
        checks[0] += 1
        if not ok:
            fail(msg)

    vecs = load_vectors(VECTORS)

    class FakeWs:
        def __init__(self, msgs):
            self.msgs = list(msgs)
            self.sent = []

        def recv(self, until):
            if not self.msgs:
                raise socket.timeout()
            return self.msgs.pop(0)

        def put(self, op, data):
            self.sent.append((op, data))

    reply = frame(p.types['WEB_LOGIN_END'], p.num('flagReply'), 9, build(p, 'WEB_LOGIN_END.reply', [('name', 'fune r1')]))
    state = frame(p.types['STATE'], 0, 3, build(p, 'STATE', [('playing', True)]))
    ping = frame(p.types['PING'], p.num('flagWant'), 4, b'')
    bye = frame(p.types['BYE'], 0, 5, build(p, 'BYE', [('reason', 2)]))
    fake = FakeWs([reply + ping + state])
    link = Link(p, None, ws=fake)
    got = link.wait('WEB_LOGIN_END', 9, 1)
    try:
        st = link.push('STATE', 1)
    except LinkError:
        st = []
    check(get(got, 'name') == b'fune r1' and get(st, 'playing') == 1 and
          fake.sent == [(2, frame(p.types['PING'], p.num('flagReply'), 4, b''))],
          'link: a STATE in the same message as the reply is kept for push, the PING between them answered')
    link = Link(p, None, ws=FakeWs([state + bye]))
    try:
        link.wait('WEB_LOGIN_END', 9, 1)
        byed = False
    except LinkError as e:
        byed = str(e) == 'BYE refused'
    try:
        kept = get(link.push('STATE', 1), 'playing') == 1
    except LinkError:
        kept = False
    check(byed and kept, 'link: a STATE before a BYE in one message is kept')
    for v in vecs:
        check_vector(p, v, fail)
    checks[0] += len(vecs)
    check(len(vecs) >= 60, 'vectors.txt has %d vectors' % len(vecs))
    h = bytes.fromhex
    check(x25519(h('a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4'),
                 h('e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c')).hex() ==
          'c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552', 'x25519: RFC 7748 5.2 first vector')
    check(x25519(h('4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d'),
                 h('e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493')).hex() ==
          '95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957', 'x25519: RFC 7748 5.2 second vector')
    k = u = b'\x09' + bytes(31)
    for i in range(1000):
        k, u = x25519(k, u), k
        if i == 0:
            check(k.hex() == '422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079',
                  'x25519: RFC 7748 5.2 one iteration')
    check(k.hex() == '684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51',
          'x25519: RFC 7748 5.2 1000 iterations')
    base = b'\x09' + bytes(31)
    ka = h('77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a')
    kb = h('5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb')
    pb, pd = x25519(ka, base), x25519(kb, base)
    shared = x25519(ka, pd)
    check(pb.hex() == '8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a' and
          pd.hex() == 'de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f' and
          shared.hex() == '4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742' and
          x25519(kb, pb) == shared, 'x25519: RFC 7748 6.1 keys and shared secret')
    ikm = bytes([0x0b]) * 22
    prk = hmac256(h('000102030405060708090a0b0c'), ikm)
    check(prk.hex() == '077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5' and
          hkdf_expand(prk, h('f0f1f2f3f4f5f6f7f8f9'), 42).hex() ==
          '3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865',
          'hkdf: RFC 5869 test case 1, extract and expand')
    check(hkdf(bytes(range(0x60, 0xb0)), bytes(range(0x50)), bytes(range(0xb0, 0x100)), 82).hex() ==
          'b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c59045a99cac7827271cb41c65e590e09da3275600c2f'
          '09b8367793a9aca3db71cc30c58179ec3e87c14c01d5c1f3434f1d87', 'hkdf: RFC 5869 test case 2')
    check(hkdf(b'', ikm, b'', 42).hex() ==
          '8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8',
          'hkdf: RFC 5869 test case 3')
    check(hmac256(bytes([0x0b]) * 20, b'Hi There').hex() ==
          'b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7' and
          hmac256(b'Jefe', b'what do ya want for nothing?').hex() ==
          '5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843', 'hmac: RFC 4231 cases 1 and 2')
    check(hashlib.pbkdf2_hmac('sha256', b'passwd', b'salt', 1, 64).hex() ==
          '55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1'
          'e30bd509112041d3a19783', 'pbkdf2: RFC 7914 11 first vector')
    check(ws_accept('dGhlIHNhbXBsZSBub25jZQ==') == 's3pPLMBiTxaQ9kYGzzhZRbK+xOo=', 'websocket: RFC 6455 accept key')
    m = secrets.token_bytes(4)
    data = secrets.token_bytes(1000)
    check(ws_mask(ws_mask(data, m), m) == data and ws_mask(b'', m) == b'', 'websocket: masking round trip')

    nb, nd, nonce = bytes(range(16)), bytes(range(16, 32)), bytes(range(32, 48))
    boot = 0x1122334455667788
    token, key, pad = pair_keys(shared, pb, pd, nb, nd)
    check(commit(pb, nb).hex() == 'c288f1b99596594082bc7d2c3684e2baef0516454e44b3cd6d7bcbd8845f4c55',
          'pairing: commit')
    check(sas(pb, pd, nb, nd) == '847361', 'pairing: SAS')
    check(token.hex() == 'b4399fb3bc90063ea2b39bce2b10a0c181ed91fc7af88bfb81070157de2a6d3f' and
          key.hex() == '3458ac17a4c6d7a5bf6643b7c7ed5909c089838d13771e08533c9dbcc8b5037f', 'pairing: token and key')
    check(pad.hex() == '923b5fe1c4f91ec76c0f321fc94f7f358951958f2cb094d31b7b1ba34d24b0c5e065c193cae2ed82d673e02246ab'
          'd9b044da8e881dc1ab336e2e0d0422acd2ec554fe4f156f27a160a43865607ce528752dae6579b8e668256fc1a673f03e165fc',
          'pairing: account pad')
    nxt = rotate(token, nonce)
    sess = session_key(nxt, nonce, boot)
    check(proof(token, nonce, boot).hex() == 'c4473fe349a68bedf13c79a415074836dd22bbab876829341f8577a2f0b68c6d' and
          nxt.hex() == '85a4eb95879e4ccf31cca30806825b5aa4cd556183059bf75db2e7b270300331' and
          sess.hex() == 'a444c60a9599e521e1ca7d6811876d10c5193c72e805ba225ac0cdf45adee48f', 'auth: proof, next, key')

    want = p.num('flagWant')

    def same_frame(name, t, flags, seq, pairs):
        got = frame(p.types[t], flags, seq, build(p, t, pairs))
        check(got == vec_frame(vecs, name), 'vectors.txt %s: built %s' % (name, got.hex()))

    same_frame('hello', 'HELLO', want, 1, [('magic', p.num('magic')), ('major', 1), ('minor', 0),
                                           ('appVersion', '0.1.0')])
    same_frame('web_pair_begin', 'WEB_PAIR_BEGIN', want, 140, [('commit', commit(pb, nb))])
    same_frame('web_pair_end', 'WEB_PAIR_END', want, 141, [('key', pb), ('nonce', nb), ('label', 'laptop')])
    same_frame('web_auth', 'WEB_AUTH', want, 142, [('tokenId', 439041101), ('proof', proof(token, nonce, boot))])
    inner = frame(p.types['PING'], want, 7, b'')
    same_frame('web_sealed', 'WEB_SEALED', 0, 143, [('ctr', 1), ('frame', inner),
                                                    ('mac', seal_mac(sess, 1, inner))])
    _, f = vec_fields(p, vecs, 'web_pair_begin_reply')
    check(get(f, 'key') == pd and get(f, 'nonce') == nd, 'vectors.txt web_pair_begin_reply: Pd and nd')

    w0 = int('bb8e1bbcf3c48f62c08db243652ae55d3e5586053fca77102994f23ad95491b3', 16)
    w1 = int('7e945f34d78785b8a3ef44d0df5a1a97d6b3b460409a345ca7830387a74b1dba', 16)
    x = int('d1232c8e8693d02368976c174e2088851b8365d0d79a9eee709c6a05a2fad539', 16)
    y = int('717a72348a182085109c8d3917d6c43d59b224dc6a7fc4f0483232fa6516d8b3', 16)
    L = ec_enc(ec_mul(w1, G))
    check(on_curve(G) and ec_mul(N - 1, G) == ec_neg(G) and ec_add(ec_mul(N - 1, G), G) is None,
          'p-256: G on the curve, (N - 1) G is -G')
    check(L.hex() == '04eb7c9db3d9a9eb1f8adab81b5794c1f13ae3e225efbe91ea487425854c7fc00f00bfedcbd09b2400142d40a14f2064ef'
          '31dfaa903b91d1faea7093d835966efd', 'spake2+: RFC 9383 C L = w1 G')
    X = spake_share(w0, x)
    Y = ec_add(ec_mul(y, G), ec_mul(w0, NPT))
    check(ec_enc(X).hex() == '04ef3bd051bf78a2234ec0df197f7828060fe9856503579bb1733009042c15c0c1de127727f418b5966af'
          'adfdd95a6e4591d171056b333dab97a79c7193e341727', 'spake2+: RFC 9383 C shareP')
    check(ec_enc(Y).hex() == '04c0f65da0d11927bdf5d560c69e1d7d939a05b0e88291887d679fcadea75810fb5cc1ca7494db39e82ff'
          '2f50665255d76173e09986ab46742c798a9a68437b048', 'spake2+: RFC 9383 C shareV')
    k = spake_keys(b'SPAKE2+-P256-SHA256-HKDF-SHA256-HMAC-SHA256 Test Vectors', b'client', b'server', w0, w1, x, X, Y)
    check(ec_enc(k['Z']).hex() == '04bbfce7dd7f277819c8da21544afb7964705569bdf12fb92aa388059408d50091a0c5f1d3127f568'
          '13b5337f9e4e67e2ca633117a4fbd559946ab474356c41839' and
          ec_enc(k['V']).hex() == '0458bf27c6bca011c9ce1930e8984a797a3419797b936629a5a937cf2f11c8b9514b82b993da8a46e6'
          '64f23db7c01edc87faa530db01c2ee405230b18997f16b68', 'spake2+: RFC 9383 C Z and V')
    check(k['tt'].hex() ==
          '38000000000000005350414b45322b2d503235362d5348413235362d484b44462d5348413235362d484d41432d53484132353620'
          '5465737420566563746f72730600000000000000636c69656e74060000000000000073657276657241000000000000000488'
          '6e2f97ace46e55ba9dd7242579f2993b64e16ef3dcab95afd497333d8fa12f5ff355163e43ce224e0b0e65ff02ac8e5c7be094'
          '19c785e0ca547d55a12e2d20410000000000000004d8bbd6c639c62937b04d997f38c3770719c629d7014d49a24b4f98baa129'
          '2b4907d60aa6bfade45008a636337f5168c64d9bd36034808cd564490b1e656edbe7410000000000000004ef3bd051bf78a223'
          '4ec0df197f7828060fe9856503579bb1733009042c15c0c1de127727f418b5966afadfdd95a6e4591d171056b333dab97a79c7'
          '193e341727410000000000000004c0f65da0d11927bdf5d560c69e1d7d939a05b0e88291887d679fcadea75810fb5cc1ca7494'
          'db39e82ff2f50665255d76173e09986ab46742c798a9a68437b048410000000000000004bbfce7dd7f277819c8da21544afb79'
          '64705569bdf12fb92aa388059408d50091a0c5f1d3127f56813b5337f9e4e67e2ca633117a4fbd559946ab474356c418394100'
          '0000000000000458bf27c6bca011c9ce1930e8984a797a3419797b936629a5a937cf2f11c8b9514b82b993da8a46e664f23db7'
          'c01edc87faa530db01c2ee405230b18997f16b682000000000000000bb8e1bbcf3c48f62c08db243652ae55d3e5586053fca77'
          '102994f23ad95491b3', 'spake2+: RFC 9383 C transcript TT with M and N pinned')
    check(k['confirm_p'].hex() == '926cc713504b9b4d76c9162ded04b5493e89109f6d89462cd33adc46fda27527' and
          k['confirm_v'].hex() == '9747bcc4f8fe9f63defee53ac9b07876d907d55047e6ff2def2e7529089d3e68' and
          k['shared'].hex() == '0c5f8ccd1413423a54f6c1fb26ff01534a87f893779c6e68666d772bfd91f3e7',
          'spake2+: RFC 9383 C confirmP, confirmV, K_shared')
    v = w0.to_bytes(32, 'big') + L
    salt = b'\x07' + bytes(31)
    same_frame('web_account', 'WEB_ACCOUNT', want, 154, [('user', 'alice'), ('salt', salt), ('iterations', 120000),
                                                         ('verifier', bytes(a ^ b for a, b in zip(v, pad)))])
    same_frame('web_login_info', 'WEB_LOGIN_INFO', want, 155, [('user', 'alice')])
    same_frame('web_login_begin', 'WEB_LOGIN_BEGIN', want, 156, [('user', 'alice'), ('share', ec_enc(X))])
    same_frame('web_login_end', 'WEB_LOGIN_END', want, 157, [('confirm', k['confirm_p']), ('remember', True),
                                                             ('label', 'work laptop')])
    _, f = vec_fields(p, vecs, 'web_login_begin_reply')
    check(get(f, 'share') == ec_enc(Y) and get(f, 'confirm') == k['confirm_v'],
          'vectors.txt web_login_begin_reply: shareV and confirmV')
    _, f = vec_fields(p, vecs, 'web_login_info_reply')
    check(get(f, 'salt') == salt and get(f, 'iterations') == 120000, 'vectors.txt web_login_info_reply: salt')
    w = derive_w(b'correct horse', b'alice', bytes(8), salt, p.num('webIterationsMin'))
    check(0 < w[0] < N and 0 < w[1] < N and w != derive_w(b'correct horse', b'bob', bytes(8), salt,
                                                          p.num('webIterationsMin')),
          'password: w0 and w1 in range, bound to the prover id')
    for msg in failed:
        print('FAIL %s' % msg)
    print('selftest: %d checks, %d failed, %d vectors' % (checks[0], len(failed), len(vecs)))
    return 1 if failed else 0


def main(argv):
    ap = argparse.ArgumentParser(prog='webclient.py', description='funeOS web link client (password from '
                                 'FUNEOS_WEB_PASSWORD or the first stdin line)')
    ap.add_argument('--selftest', action='store_true')
    sub = ap.add_subparsers(dest='verb')
    g = sub.add_parser('get')
    g.add_argument('ip')
    g.add_argument('path')
    g.add_argument('--wait', type=float, default=5)
    for name in ('pair', 'account', 'login', 'state', 'run', 'logs'):
        s = sub.add_parser(name)
        s.add_argument('ip')
        s.add_argument('--label', default='webclient')
        if name != 'pair':
            s.add_argument('--user', required=True)
        if name == 'account':
            s.add_argument('--iterations', type=int, default=0)
        if name in ('login', 'state', 'run', 'logs'):
            s.add_argument('--remember', action='store_true')
            s.add_argument('--token-file')
        if name == 'state':
            s.add_argument('--wait', type=float, default=15)
        if name == 'run':
            s.add_argument('steps', nargs='+')
        if name == 'logs':
            s.add_argument('out', nargs='?', default='funeos-logs.zip')
            s.add_argument('--pieces', type=int, default=0)
    a = ap.parse_args(argv)
    p = Proto(PROTO)
    if a.selftest:
        return selftest(p)
    if a.verb is None:
        ap.print_usage(sys.stderr)
        return 2
    if a.verb == 'account' and not a.iterations:
        a.iterations = p.num('webIterationsMin')
    try:
        if a.verb == 'get':
            return cmd_get(p, a)
        {'pair': cmd_pair, 'account': cmd_account, 'login': cmd_login, 'state': cmd_state, 'run': cmd_run,
         'logs': cmd_logs}[a.verb](p, a)
    except (LinkError, OSError) as e:
        print('webclient.py: %s %s: %s' % (a.verb, a.ip, e), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
