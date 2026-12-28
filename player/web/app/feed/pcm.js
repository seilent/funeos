import { reach } from './reach.js';

const STEP = 4096;
const DEPTHS = [8, 16, 24, 32];
const PCM = 1;
const EXTENSIBLE = 0xfffe;
const BIG = ['NONE', 'twos', 'in24', 'in32'];
const CHANNELS_MAX = 8;

const ascii = (b, i) => String.fromCharCode(b[i], b[i + 1], b[i + 2], b[i + 3]);
const num = (b, i, n, big) => {
  let v = 0;
  for (let k = 0; k < n; k++)
    v = v * 256 + b[big ? i + k : i + n - 1 - k];
  return v;
};

class Track {
  constructor({ rate, channels, depth, off, size, big, signed }) {
    this.each = channels * Math.ceil(depth / 8);
    this.length = Math.floor(size / this.each);
    this.config = { rate, channels, depth: Math.max(depth, 16), frameMax: STEP };
    this.depth = depth;
    this.scale = rate;
    this.start = 0;
    this.off = off;
    this.big = big;
    this.signed = signed;
  }

  packetAt(time) {
    const i = Math.min(Math.floor(time / STEP), Math.ceil(this.length / STEP) - 1);
    return { i, time: i * STEP };
  }

  * from(i) {
    for (; i * STEP < this.length; i++)
      yield { i, off: this.off + i * STEP * this.each, size: Math.min(STEP, this.length - i * STEP) * this.each };
  }
}

export class Pcm {
  constructor({ config, depth, big, signed }) {
    this.bytes = Math.ceil(depth / 8);
    this.up = this.bytes * 8 - depth;
    this.big = big;
    this.flip = signed ? 0 : 128;
    this.out = Array.from({ length: config.channels }, () => new Int32Array(STEP));
  }

  decode(b) {
    const { bytes, big, flip, up } = this;
    const step = bytes * this.out.length;
    const n = Math.floor(b.length / step);
    const top = big ? 0 : bytes - 1;
    const down = big ? 1 : -1;
    this.out.forEach((x, ch) => {
      for (let i = 0, at = ch * bytes; i < n; i++, at += step) {
        let v = (b[at + top] ^ flip) << 24 >> 24;
        for (let k = 1; k < bytes; k++)
          v = v << 8 | b[at + top + k * down];
        x[i] = bytes === 1 ? v << 8 : v >> up;
      }
    });
    return n;
  }
}

function takes({ rate, channels, depth }) {
  return rate > 0 && channels > 0 && channels <= CHANNELS_MAX && depth > 0 && DEPTHS.includes(Math.ceil(depth / 8) * 8);
}

async function wav(get, size) {
  let f = null;
  let wide = 0;
  for (let at = 12; at + 8 <= size;) {
    const h = await get(at, 8);
    const type = ascii(h, 0);
    let n = num(h, 4, 4);
    if (type === 'ds64' && n >= 16) {
      const b = await get(at + 16, 8);
      wide = num(b, 0, 8);
    } else if (type === 'fmt ' && n >= 16) {
      const b = await get(at + 8, Math.min(n, 26));
      let tag = num(b, 0, 2);
      const depth = num(b, 14, 2);
      if (tag === EXTENSIBLE && b.length >= 26)
        tag = num(b, 24, 2);
      f = { rate: num(b, 4, 4), channels: num(b, 2, 2), depth, tag, big: false, signed: depth > 8 };
      if (num(b, 12, 2) !== f.channels * Math.ceil(depth / 8))
        return null;
    } else if (type === 'data') {
      if (wide && n === 0xffffffff)
        n = wide;
      if (!n || !f || f.tag !== PCM || !takes(f))
        return null;
      return new Track(Object.assign(f, { off: at + 8, size: Math.min(n, size - at - 8) }));
    }
    at += 8 + n + n % 2;
  }
  return null;
}

function extended(b, i) {
  const e = num(b, i, 2, true) - 16383 - 63;
  return Math.round(num(b, i + 2, 8, true) * 2 ** e);
}

async function aiff(get, size, packed) {
  let f = null;
  let data = null;
  for (let at = 12; at + 8 <= size && !(f && data);) {
    const h = await get(at, 8);
    const type = ascii(h, 0);
    const n = num(h, 4, 4, true);
    if (type === 'COMM' && n >= 18) {
      const b = await get(at + 8, Math.min(n, 22));
      const kind = packed ? ascii(b, 18) : 'NONE';
      f = { channels: num(b, 0, 2, true), frames: num(b, 2, 4, true), depth: num(b, 6, 2, true), rate: extended(b, 8),
        big: kind !== 'sowt', signed: true };
      if (kind !== 'sowt' && !BIG.includes(kind))
        return null;
    } else if (type === 'SSND' && n >= 8) {
      const b = await get(at + 8, 4);
      const skip = num(b, 0, 4, true);
      data = { off: at + 16 + skip, size: Math.min(n - 8 - skip, size - at - 16 - skip) };
    }
    at += 8 + n + n % 2;
  }
  if (!f || !data || !takes(f))
    return null;
  const each = f.channels * Math.ceil(f.depth / 8);
  return new Track(Object.assign(f, { off: data.off, size: Math.min(data.size, f.frames * each) }));
}

export async function open(read, size) {
  if (size < 12)
    return null;
  const { get } = reach(read, size);
  const h = await get(0, 12);
  const [form, type] = [ascii(h, 0), ascii(h, 8)];
  if ((form === 'RIFF' || form === 'RF64') && type === 'WAVE')
    return wav(get, size);
  if (form === 'FORM' && (type === 'AIFF' || type === 'AIFC'))
    return aiff(get, size, type === 'AIFC');
  return null;
}
