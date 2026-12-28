import { reach } from './reach.js';

const RATES = [44100, 48000, 32000];
const KBPS = [
  [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320],
  [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160],
];
const HEAD = 4;
const MOST = 2881;
const NEAR = 65536;
const DECODER = 529;

const ascii = (b, i, n) => String.fromCharCode(...b.subarray(i, i + n));
const num = (b, i, n) => {
  let v = 0;
  for (let k = i; k < i + n; k++)
    v = v * 256 + b[k];
  return v;
};

function header(b, i) {
  if (i + HEAD > b.length || b[i] !== 0xff || (b[i + 1] & 0xe6) !== 0xe2)
    return null;
  const version = b[i + 1] >> 3 & 3;
  const kbps = KBPS[version === 3 ? 0 : 1][b[i + 2] >> 4];
  const rate = RATES[b[i + 2] >> 2 & 3] >> [2, 0, 1, 0][version];
  if (version === 1 || !kbps || !rate)
    return null;
  const n = version === 3 ? 1152 : 576;
  const mono = b[i + 3] >> 6 === 3;
  return { rate, n, channels: mono ? 1 : 2, version, size: Math.floor(n * 125 * kbps / rate) + (b[i + 2] >> 1 & 1),
    side: version === 3 ? mono ? 17 : 32 : mono ? 9 : 17 };
}

const alike = (a, b) => !!b && a.version === b.version && a.rate === b.rate;

function first(b, from, eof) {
  for (let i = b.indexOf(255, from); i >= 0; i = b.indexOf(255, i + 1)) {
    const h = header(b, i);
    if (h && (alike(h, header(b, i + h.size)) || eof && i + h.size === b.length))
      return Object.assign(h, { off: i });
  }
  return null;
}

function tag(b, h) {
  let at = HEAD + h.side;
  const name = ascii(b, at, 4);
  if (name === 'Xing' || name === 'Info') {
    const even = name === 'Info';
    const flags = b[at + 7];
    const t = { frames: 0, bytes: 0, toc: null, delay: 0, pad: 0, even };
    at += 8;
    if (flags & 1) {
      t.frames = num(b, at, 4);
      at += 4;
    }
    if (flags & 2) {
      t.bytes = num(b, at, 4);
      at += 4;
    }
    if (flags & 4) {
      t.toc = even ? null : b.slice(at, at + 100);
      at += 100;
    }
    at += flags & 8 ? 4 : 0;
    if (/^(LAME|Lavf|Lavc)/.test(ascii(b, at, 4))) {
      t.delay = b[at + 21] << 4 | b[at + 22] >> 4;
      t.pad = (b[at + 22] & 15) << 8 | b[at + 23];
    }
    return t;
  }
  if (ascii(b, HEAD + 32, 4) === 'VBRI')
    return { frames: num(b, HEAD + 46, 4), bytes: num(b, HEAD + 42, 4), toc: null, delay: 0, pad: 0,
      even: false };
  return null;
}

class Frames {
  constructor(h) {
    this.h = h;
  }

  reset(at) {
    this.at = at;
  }

  begin() {}

  next(b, eof) {
    let h = header(b, 0);
    let skip = 0;
    if (!alike(this.h, h) || b.length >= h.size + HEAD && !alike(h, header(b, h.size)) && !eof) {
      h = first(b, 1, eof);
      if (!alike(this.h, h))
        return null;
      skip = h.off;
    }
    if (b.length < skip + h.size || !eof && b.length < skip + h.size + HEAD)
      return null;
    const { at } = this;
    this.at += h.n;
    return { skip, at, n: h.n, size: h.size };
  }
}

export async function open(read, size, { dur, until, raw }) {
  const { get } = reach(read, size);
  let at = 0;
  let b = await get(0, Math.min(10, size));
  if (ascii(b, 0, 3) === 'ID3')
    at = 10 + (b[6] << 21 | b[7] << 14 | b[8] << 7 | b[9]) + (b[5] & 16 ? 10 : 0);
  if (at >= size)
    return null;
  const room = Math.min(NEAR, size - at);
  b = await get(at, room);
  const h = first(b, 0, at + room === size);
  if (!h)
    return null;
  at += h.off;
  let t = tag(b.subarray(h.off, h.off + h.size), h);
  const start = t ? at + h.size : at;
  const span = size - at;
  if (t && (t.frames * h.n <= t.delay + t.pad || t.bytes && (t.bytes <= h.size ||
    span > t.bytes + Math.max(NEAR, t.bytes / 100))))
    t = null;
  if (!t && until)
    return null;
  const frames = t ? t.frames : 0;
  const bytes = t && t.bytes ? t.bytes - h.size : size - start;
  const each = frames ? bytes / frames : dur ? bytes * h.n / (dur * h.rate) : h.size;
  const delay = t ? t.delay : 0;
  const lead = delay && !raw ? delay + DECODER : delay;
  return { rate: h.rate, channels: h.channels, depth: 16, most: MOST, lead, pre: 2 * h.n, trim: lead > 0,
    loose: !lead, rough: !!t && !t.even, length: frames ? frames * h.n - delay - t.pad : 0,
    guess: Math.floor(bytes / each) * h.n, frames: new Frames(h),
    async place(target) {
      if (!target)
        return { at: 0, off: start };
      const k = Math.floor(target / h.n);
      if (t && t.toc && t.bytes) {
        const p = Math.min(Math.floor(k * 100 / frames), 99);
        const off = Math.max(start, at + Math.floor(t.toc[p] * t.bytes / 256));
        return { at: Math.floor(p * frames / 100) * h.n, off };
      }
      return { at: k * h.n, off: start + Math.max(0, Math.floor((k - 0.5) * each)) };
    } };
}
