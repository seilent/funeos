import { CRC8, sum } from './fmp4.js';
import { reach } from './reach.js';

const INFO = 34;
const HEAD_MAX = 16;
const HEAD_MIN = 6;
const TAILS = ['TAG', 'ID3', 'APETAGEX', '\0'];
const NEAR = 65536;
const NEAR_S = 1;
const TURNS = 8;
const FRAME = 4608;
const DEPTHS = [8, 16, 24, 32];

const ascii = (b, i, n) => String.fromCharCode(...b.subarray(i, i + n));
const num = (b, i, n) => {
  let v = 0;
  for (let k = i; k < i + n; k++)
    v = v * 256 + b[k];
  return v;
};

function header(b, i, f) {
  if ((b[i + 1] & 0xfe) !== 0xf8 || b.length - i < HEAD_MIN)
    return null;
  const size = b[i + 2] >> 4;
  const rate = b[i + 2] & 15;
  const chans = b[i + 3] >> 4;
  if (!size || rate === 15 || (chans < 8 ? chans + 1 : 2) !== f.channels || chans > 10 || b[i + 3] & 1)
    return null;
  let at = i + 5;
  let v = b[i + 4];
  const more = v < 128 ? 0 : Math.clz32(~(v << 24)) - 1;
  if (v >= 128 && (more < 1 || more > 6))
    return null;
  v &= more ? 63 >> more : 127;
  for (let k = 0; k < more; k++, at++) {
    if ((b[at] & 0xc0) !== 0x80)
      return null;
    v = v * 64 + (b[at] & 63);
  }
  let n = size === 1 ? 192 : size < 6 ? 576 << size - 2 : 256 << size - 8;
  if (size === 6 || size === 7) {
    n = num(b, at, size - 5) + 1;
    at += size - 5;
  }
  at += rate === 12 ? 1 : rate > 12 ? 2 : 0;
  let crc = 0;
  for (let k = i; k < at; k++)
    crc = CRC8[crc ^ b[k]];
  if (at >= b.length || crc !== b[at])
    return null;
  return { at: (b[i + 1] & 1 ? v : v * f.block) - f.base, n, varied: b[i + 1] & 1 };
}

export async function open(read, size, { dur }) {
  const { get } = reach(read, size);
  let at = 0;
  let b = await get(0, Math.min(10, size));
  if (ascii(b, 0, 3) === 'ID3')
    at = 10 + (b[6] << 21 | b[7] << 14 | b[8] << 7 | b[9]) + (b[5] & 16 ? 10 : 0);
  if (at + 4 > size || ascii(await get(at, 4), 0, 4) !== 'fLaC')
    return null;
  at += 4;
  const f = { size, table: [] };
  for (let last = false; !last;) {
    b = await get(at, 4);
    last = b[0] >= 128;
    const type = b[0] & 127;
    const n = num(b, 1, 3);
    if (type === 0 && n >= INFO) {
      b = await get(at + 4, INFO);
      const wide = b[12] << 8 | b[13];
      Object.assign(f, { info: b.slice(), block: num(b, 2, 2), base: 0, rate: num(b, 10, 3) >> 4,
        channels: (b[12] >> 1 & 7) + 1, depth: (wide >> 4 & 31) + 1, length: (b[13] & 15) * 2 ** 32 + num(b, 14, 4) });
    } else if (type === 3) {
      b = await get(at + 4, n);
      for (let i = 0; i + 18 <= n; i += 18)
        if (num(b, i, 4) !== 0xffffffff)
          f.table.push({ at: num(b, i, 8), off: num(b, i + 8, 8) });
    }
    at += 4 + n;
  }
  if (!f.info || !f.rate)
    throw new Error('no stream info');
  if (!DEPTHS.includes(f.depth))
    return null;
  f.first = at;
  const h = header(await get(at, Math.min(HEAD_MAX, size - at)), 0, f);
  f.base = h ? h.at : 0;
  f.guess = Math.round(dur * f.rate);
  f.table = f.table.filter((p) => at + p.off < size && (!f.length || p.at < f.length));
  f.table.forEach((p) => {
    p.off += at;
  });
  return Object.assign(f, { lead: 0, pre: 0, trim: false, frames: new Frames(f),
    most: Math.max(f.block, FRAME) * f.channels * (Math.ceil(f.depth / 8) + 1),
    place: (target, get) => place(f, get, target) });
}

class Frames {
  constructor(f) {
    this.f = f;
    this.reset(0);
  }

  reset(at) {
    this.at = at;
    this.begin();
  }

  begin() {
    this.look = 2;
    this.crc = 0;
    this.summed = 0;
  }

  sum(b, to) {
    this.crc = sum(b, this.summed, to, this.crc);
    this.summed = to;
    return this.crc;
  }

  next(b, eof, full) {
    if (b.length < HEAD_MAX && !eof)
      return null;
    const h = b[0] === 0xff ? header(b, 0, this.f) : null;
    if (!h)
      return this.later(this.sync(b, 1, this.at, eof));
    while (this.look < b.length) {
      const q = b.indexOf(255, this.look);
      if (q < 0 || q + (eof ? HEAD_MIN : HEAD_MAX) > b.length) {
        this.look = q < 0 ? b.length : q;
        break;
      }
      this.look = q + 1;
      const g = header(b, q, this.f);
      if (g && g.varied === h.varied && g.at === h.at + h.n && !this.sum(b, q))
        return this.found(h, q);
    }
    if (!eof)
      return full ? this.later(this.sync(b, 1, h.at + 1, false)) : null;
    for (let q = this.summed + 1; q <= b.length; q++)
      if (!this.sum(b, q) && q > 8 && (q === b.length || TAILS.some((t) => ascii(b, q, t.length) === t)))
        return this.found(h, q);
    return this.later(this.sync(b, 1, h.at + 1, eof));
  }

  later(r) {
    if (r) {
      this.begin();
      this.at = r.at + r.n;
    }
    return r;
  }

  found(h, size) {
    return this.later({ skip: 0, at: h.at, n: h.n, size });
  }

  sync(b, from, least, eof) {
    for (let i = b.indexOf(255, from); i >= 0 && i + HEAD_MAX <= b.length; i = b.indexOf(255, i + 1)) {
      const h = header(b, i, this.f);
      if (!h || h.at < least || this.f.length && h.at >= this.f.length)
        continue;
      const t = new Frames(this.f);
      const r = t.whole(b.subarray(i), h, eof);
      if (r)
        return Object.assign(r, { skip: i });
    }
    return null;
  }

  whole(b, h, eof) {
    for (let q = b.indexOf(255, 2); q >= 0; q = b.indexOf(255, q + 1)) {
      const g = header(b, q, this.f);
      if (g && g.varied === h.varied && g.at === h.at + h.n)
        return this.sum(b, q) ? null : { at: h.at, n: h.n, size: q };
    }
    return eof && !this.sum(b, b.length) ? { at: h.at, n: h.n, size: b.length } : null;
  }
}

async function place(f, read, target) {
  let lo = { at: 0, off: f.first };
  let hi = { at: f.length || f.guess, off: f.size };
  for (const p of f.table) {
    if (p.at <= target && p.at >= lo.at)
      lo = p;
    if (p.at > target && p.at < hi.at)
      hi = p;
  }
  const frames = new Frames(f);
  for (let k = 0; k < TURNS && target - lo.at > f.rate * NEAR_S && hi.at > lo.at; k++) {
    const share = (target - lo.at) / (hi.at - lo.at);
    const off = Math.floor(lo.off + share * (hi.off - lo.off)) - Math.max(NEAR / 2, f.most);
    if (off - lo.off < NEAR)
      break;
    const room = Math.min(Math.max(NEAR * 2, 2 * f.most), f.size - off);
    const r = frames.sync(await read(off, room), 0, lo.at, false);
    if (!r)
      break;
    if (r.at <= target)
      lo = { at: r.at, off: off + r.skip };
    else
      hi = { at: r.at, off };
  }
  return lo;
}
