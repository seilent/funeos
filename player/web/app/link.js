import * as P from './proto.js';
import { utf8, text } from './bytes.js';

export const C = P.consts;
export const F = P.features;
export const E = P.errs;
export const V = P.enums;

const WIDTH = { u8: 1, u16: 2, u32: 4, u64: 8, i32: 4, i64: 8, bool: 1, enum: 1 };

const kindOf = (t) => t in WIDTH ? t : t === 'str' || t === 'bytes' ? t : /^[A-Z][A-Z0-9_]*$/.test(t) ? 'enum' : 'rec';

const scopes = {};
for (const [scope, rows] of Object.entries(P.tags)) {
  const s = { num: new Map(), field: new Map(), all: [] };
  for (const [num, field, type, list] of rows) {
    const def = { scope, num, field, type, list: !!list, kind: kindOf(type) };
    s.num.set(num, def);
    s.field.set(field, def);
    s.all.push(def);
  }
  scopes[scope] = s;
}

const enumName = {};
for (const [kind, vals] of Object.entries(P.enums)) {
  enumName[kind] = new Map();
  for (const [name, v] of Object.entries(vals))
    enumName[kind].set(v, name);
}

const byId = new Map();
const byName = {};
for (const [name, [id, dir, mode]] of Object.entries(P.msgs)) {
  const m = { name, id, dir, mode };
  byId.set(id, m);
  byName[name] = m;
}

export const REPLY = C.flagReply;
export const ERROR = C.flagError;
export const WANT = C.flagWant;

export class Fault extends Error {
  constructor(name) {
    super('link fault ' + name);
    this.fault = name;
  }
}

export function msg(key) {
  return typeof key === 'number' ? byId.get(key) : byName[key];
}

export function scopeOf(type, flags) {
  if (flags & ERROR)
    return 'error';
  const m = byId.get(type);
  if (!m)
    return '';
  return flags & REPLY ? m.name + '.reply' : m.name;
}

export function enumValue(kind, name) {
  const v = (P.enums[kind] || {})[name];
  if (v === undefined)
    throw new Error('no ' + kind + ' value ' + name);
  return v;
}

function readLe(b, at, n) {
  let v = 0n;
  for (let i = n - 1; i >= 0; i--)
    v = v << 8n | BigInt(b[at + i]);
  return v;
}

function value(def, b, at, len) {
  switch (def.kind) {
  case 'bool':
    if (b[at] > 1)
      throw new Fault('bool');
    return b[at] === 1;
  case 'enum': {
    const name = enumName[def.type] && enumName[def.type].get(b[at]);
    return name === undefined ? b[at] : name;
  }
  case 'u8':
    return b[at];
  case 'u16':
    return b[at] | b[at + 1] << 8;
  case 'u32':
    return Number(readLe(b, at, 4));
  case 'i32':
    return Number(BigInt.asIntN(32, readLe(b, at, 4)));
  case 'u64':
    return readLe(b, at, 8);
  case 'i64':
    return BigInt.asIntN(64, readLe(b, at, 8));
  case 'str':
    return text(b.subarray(at, at + len));
  case 'bytes':
    return b.slice(at, at + len);
  default:
    return decode(def.type, b, at, at + len);
  }
}

export function decode(scope, b, start = 0, end = b.length) {
  const s = scopes[scope];
  const out = [];
  let at = start;
  while (at < end) {
    if (end - at < C.tlvHeaderBytes)
      throw new Fault('tlvOverrun');
    const tag = b[at];
    const len = b[at + 1] | b[at + 2] << 8;
    at += C.tlvHeaderBytes;
    if (end - at < len)
      throw new Fault('tlvOverrun');
    const def = s && s.num.get(tag);
    if (!def) {
      out.push({ tag, def: null, value: b.slice(at, at + len), known: false });
      at += len;
      continue;
    }
    if (!def.list && out.some((f) => f.def === def))
      throw new Fault('duplicate');
    const w = WIDTH[def.kind];
    if (w && len !== w)
      throw new Fault('width');
    const v = value(def, b, at, len);
    out.push({ tag, def, value: v, known: def.kind !== 'enum' || typeof v === 'string' });
    at += len;
  }
  return out;
}

export function view(fields) {
  const o = {};
  for (const f of fields) {
    if (!f.def)
      continue;
    const v = f.def.kind === 'rec' ? view(f.value) : f.value;
    if (f.def.list)
      (o[f.def.field] = o[f.def.field] || []).push(v);
    else
      o[f.def.field] = v;
  }
  return o;
}

export function unknownEnum(fields) {
  return fields.some((f) => (f.def && !f.known) || (f.def && f.def.kind === 'rec' && unknownEnum(f.value)));
}

function put(out, def, v) {
  let b;
  switch (def.kind) {
  case 'bool':
    b = [v ? 1 : 0];
    break;
  case 'enum':
    b = [typeof v === 'number' ? v : enumValue(def.type, v)];
    break;
  case 'str':
    b = utf8(v);
    break;
  case 'bytes':
    b = v;
    break;
  case 'rec':
    b = encode(def.type, v);
    break;
  default: {
    const n = BigInt(v);
    const bits = BigInt(WIDTH[def.kind] * 8);
    const lo = def.kind[0] === 'i' ? -(1n << (bits - 1n)) : 0n;
    if (n < lo || n >= lo + (1n << bits))
      throw new Error(def.scope + '.' + def.field + ' out of range');
    let x = BigInt.asUintN(64, n);
    b = new Uint8Array(WIDTH[def.kind]);
    for (let i = 0; i < b.length; i++) {
      b[i] = Number(x & 0xffn);
      x >>= 8n;
    }
  }
  }
  if (b.length > 0xffff)
    throw new Error(def.scope + '.' + def.field + ' over 65535 bytes');
  out.push(def.num, b.length & 0xff, b.length >> 8);
  for (const x of b)
    out.push(x);
}

export function tagNum(scope, field) {
  const def = scopes[scope] && scopes[scope].field.get(field);
  if (!def)
    throw new Error(scope + ' has no field ' + field);
  return def.num;
}

export function encode(scope, body = {}) {
  const s = scopes[scope];
  for (const k of Object.keys(body))
    if (!s || !s.field.has(k))
      throw new Error(scope + ' has no field ' + k);
  const out = [];
  if (s)
    for (const def of s.all) {
      const v = body[def.field];
      if (v === undefined || v === null)
        continue;
      if (def.list)
        for (const x of v)
          put(out, def, x);
      else
        put(out, def, v);
    }
  return Uint8Array.from(out);
}

export function frame(type, flags, seq, body) {
  if (body.length > C.maxPayload)
    throw new Error('a frame over ' + C.maxPayload + ' bytes');
  const out = new Uint8Array(C.headerBytes + body.length);
  out[0] = body.length & 0xff;
  out[1] = body.length >> 8;
  out[2] = type;
  out[3] = flags;
  out[4] = seq & 0xff;
  out[5] = seq >> 8;
  out.set(body, C.headerBytes);
  return out;
}

export class Reader {
  constructor() {
    this.buf = new Uint8Array(0);
    this.at = 0;
    this.fault = null;
    this.head = null;
  }

  feed(b) {
    const left = this.buf.length - this.at;
    const next = new Uint8Array(left + b.length);
    next.set(this.buf.subarray(this.at));
    next.set(b, left);
    this.buf.fill(0);
    this.buf = next;
    this.at = 0;
  }

  pending() {
    return this.buf.length - this.at;
  }

  next() {
    if (this.fault || this.pending() < C.headerBytes)
      return null;
    const h = this.buf;
    const a = this.at;
    const f = { len: h[a] | h[a + 1] << 8, type: h[a + 2], flags: h[a + 3], seq: h[a + 4] | h[a + 5] << 8 };
    this.head = f;
    if (f.len > C.maxPayload)
      this.fault = 'oversize';
    else if (f.flags & C.flagReserved)
      this.fault = 'reservedFlags';
    if (this.fault)
      return null;
    if (this.pending() < C.headerBytes + f.len)
      return null;
    f.body = h.slice(a + C.headerBytes, a + C.headerBytes + f.len);
    h.fill(0, a, a + C.headerBytes + f.len);
    this.at += C.headerBytes + f.len;
    return f;
  }
}

export function decodeFrame(f) {
  if ((f.flags & ERROR) && !(f.flags & REPLY))
    throw new Fault('errorWithoutReply');
  const reply = f.flags & (REPLY | ERROR);
  if (!byId.has(f.type) && !reply)
    return [];
  const fields = decode(scopeOf(f.type, f.flags), f.body);
  if (f.type === byName.HELLO.id && !reply) {
    const m = fields.find((x) => x.def && x.def.field === 'magic');
    if (!m || m.value !== C.magic)
      throw new Fault('badMagic');
  }
  return fields;
}
