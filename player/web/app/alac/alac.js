const FRAME_MIN = 32;
const FRAME_MAX = 65536;
const RATE_MAX = (1 << 20) - 1;
const DEPTHS = [16, 20, 24, 32];
const PAD = 8;

export function cookie(b) {
  let at = 0;
  const type = (i) => String.fromCharCode(...b.subarray(i + 4, i + 8));
  if (type(at) === 'frma')
    at += 12;
  if (type(at) === 'alac')
    at += 12;
  if (b.length < at + 24)
    return null;
  const v = new DataView(b.buffer, b.byteOffset + at, 24);
  const c = {
    frameMax: v.getUint32(0), depth: v.getUint8(5), histRate: v.getUint8(6), histStart: v.getUint8(7),
    kMax: v.getUint8(8), channels: v.getUint8(9), rate: v.getUint32(20),
  };
  const ok = v.getUint8(4) === 0 && c.frameMax >= FRAME_MIN && c.frameMax <= FRAME_MAX && DEPTHS.includes(c.depth) &&
    c.kMax >= 1 && c.kMax <= 16 && (c.channels === 1 || c.channels === 2) && c.rate > 0 && c.rate <= RATE_MAX;
  return ok ? c : null;
}

export function packetMax(c) {
  return c.frameMax * c.channels * 4 + 4096;
}

function refuse(why) {
  throw new Error(why);
}

function predict(e, x, count, width, order, quant, coef) {
  if (order === 0) {
    x.set(e.subarray(0, count));
    return;
  }
  const sh = 32 - width;
  const warm = order === 31 ? count : Math.min(count, order + 1);
  x[0] = e[0];
  for (let n = 1; n < warm; n++)
    x[n] = e[n] + x[n - 1] << sh >> sh;
  const half = 1 << quant - 1;
  for (let n = warm; n < count; n++) {
    const last = n - 1;
    const base = x[last - order];
    let sum = half;
    for (let i = 0; i < order; i++)
      sum = sum + Math.imul(coef[i], x[last - i] - base) | 0;
    let rest = e[n];
    x[n] = rest + base + (sum >> quant) << sh >> sh;
    if (rest > 0) {
      for (let i = order - 1; i >= 0 && rest > 0; i--) {
        const d = x[last - i] - base | 0;
        coef[i] += Math.sign(d);
        rest = rest - Math.imul(order - i, (d < 0 ? -d | 0 : d) >> quant) | 0;
      }
    } else if (rest < 0) {
      for (let i = order - 1; i >= 0 && rest < 0; i--) {
        const d = x[last - i] - base | 0;
        coef[i] -= Math.sign(d);
        rest = rest - Math.imul(order - i, (d < 0 ? d : -d | 0) >> quant) | 0;
      }
    }
  }
}

export class Alac {
  constructor(c) {
    this.c = c;
    this.buf = new Uint8Array(packetMax(c) + PAD);
    this.out = [new Int32Array(c.frameMax), new Int32Array(c.frameMax)];
    this.res = new Int32Array(c.frameMax);
    this.pos = 0;
    this.end = 0;
  }

  decode(packet) {
    const c = this.c;
    if (packet.length > this.buf.length - PAD)
      refuse('packet too large');
    this.buf.set(packet);
    this.buf.fill(0, packet.length, packet.length + PAD);
    this.pos = 0;
    this.end = packet.length * 8;
    let count = c.frameMax;
    for (let ch = 0; ch < c.channels;) {
      const tag = this.take(3);
      if (tag === 4) {
        this.take(4);
        const align = this.take(1);
        let n = this.take(8);
        if (n === 255)
          n += this.take(8);
        if (align)
          this.pos = this.pos + 7 & ~7;
        this.skip(n * 8);
      } else if (tag === 6) {
        let n = this.take(4);
        if (n === 15)
          n = 14 + this.take(8);
        this.skip(n * 8);
      } else if (tag === 0 || tag === 3) {
        const n = this.element(ch, 1, count);
        if (ch && n !== count)
          refuse('channel lengths differ');
        count = n;
        ch++;
      } else if (tag === 1 && ch === 0 && c.channels === 2) {
        count = this.element(0, 2, count);
        ch = 2;
      } else {
        refuse(`element ${tag}`);
      }
    }
    return count;
  }

  skip(n) {
    this.pos += n;
    if (this.pos > this.end)
      refuse('packet ends early');
  }

  peek(n) {
    const b = this.buf;
    const i = this.pos >>> 3;
    return (b[i] << 24 | b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3]) << (this.pos & 7) >>> 32 - n;
  }

  take(n) {
    if (this.pos + n > this.end)
      refuse('packet ends early');
    if (n > 16) {
      const hi = this.peek(n - 16);
      this.pos += n - 16;
      const lo = this.peek(16);
      this.pos += 16;
      return hi * 65536 + lo;
    }
    const v = this.peek(n);
    this.pos += n;
    return v;
  }

  element(at, chans, count) {
    const { depth, frameMax } = this.c;
    this.take(4);
    if (this.take(12))
      refuse('header bits set');
    const partial = this.take(1);
    const low = this.take(2);
    const raw = this.take(1);
    const n = partial ? this.take(32) : count;
    if (n > frameMax)
      refuse('too many samples');
    if (low === 3 || low && (raw || depth < 24))
      refuse('low bytes');
    if (!n)
      return n;
    const top = 32 - depth;
    if (raw) {
      if (n * depth * chans > this.end - this.pos)
        refuse('packet ends early');
      for (let i = 0; i < n; i++)
        for (let ch = at; ch < at + chans; ch++)
          this.out[ch][i] = this.take(depth) << top >> top;
      return n;
    }
    this.coded(at, chans, n, low);
    return n;
  }

  coded(at, chans, n, low) {
    const { depth } = this.c;
    const width = depth - 8 * low + (chans - 1);
    if (width > 32)
      refuse('sample width');
    const mix = this.take(8);
    const weight = this.take(8) << 24 >> 24;
    if (chans === 2 && weight && mix > 31)
      refuse('mix shift');
    const sets = [];
    for (let k = 0; k < chans; k++)
      sets.push(this.setup());
    const lows = this.pos;
    this.skip(8 * low * n * chans);
    for (let k = 0; k < chans; k++) {
      const s = sets[k];
      const x = this.out[at + k];
      this.residuals(n, width, s.rate);
      if (s.twice)
        predict(this.res, this.res, n, width, 31, 0, s.coef);
      predict(this.res, x, n, width, s.order, s.quant, s.coef);
    }
    if (chans === 2 && weight) {
      const [f, s] = this.out;
      for (let i = 0; i < n; i++) {
        const left = f[i] + s[i] - (Math.imul(weight, s[i]) >> mix) | 0;
        s[i] = left - s[i];
        f[i] = left;
      }
    }
    if (low) {
      const pos = this.pos;
      const bits = 8 * low;
      this.pos = lows;
      for (let i = 0; i < n; i++)
        for (let ch = at; ch < at + chans; ch++)
          this.out[ch][i] = this.out[ch][i] << bits | this.take(bits);
      this.pos = pos;
    }
    const top = 32 - depth;
    if (top)
      for (let ch = at; ch < at + chans; ch++) {
        const x = this.out[ch];
        for (let i = 0; i < n; i++)
          x[i] = x[i] << top >> top;
      }
  }

  setup() {
    const twice = this.take(4) !== 0;
    const quant = this.take(4);
    const rate = this.take(3);
    const order = this.take(5);
    if (order > 0 && order < 31 && !quant)
      refuse('predictor shift');
    const coef = new Int16Array(order);
    for (let i = 0; i < order; i++)
      coef[i] = this.take(16);
    return { twice, quant, rate, order, coef };
  }

  code(k, step, plain) {
    const ones = Math.clz32(~(this.peek(9) << 23));
    if (ones === 9) {
      this.pos += 9;
      return this.take(plain);
    }
    this.pos += ones + 1;
    if (k === 1)
      return ones;
    const r = this.peek(k);
    this.pos += r > 1 ? k : k - 1;
    return ones * step + (r > 1 ? r - 1 : 0);
  }

  residuals(count, width, rate) {
    const { histRate, histStart, kMax } = this.c;
    const e = this.res;
    const gain = histRate * rate >> 2;
    let mean = histStart;
    let bump = 0;
    for (let i = 0; i < count;) {
      let k = Math.min(kMax, 31 - Math.clz32((mean >>> 9) + 3));
      const code = this.code(k, (1 << k) - 1, width);
      const t = code + bump >>> 0;
      e[i++] = t & 1 ? -(t + 1) / 2 : t / 2;
      mean = code > 65535 ? 65535 : mean + gain * t - (gain * mean >>> 9) >>> 0;
      bump = 0;
      if (i < count && mean < 128) {
        k = Math.clz32(mean) - 24 + (mean + 16 >> 6);
        const run = this.code(k, (1 << Math.min(k, kMax)) - 1, 16);
        if (run > count - i)
          refuse('zero run too long');
        e.fill(0, i, i + run);
        i += run;
        mean = 0;
        bump = run === 65535 ? 0 : 1;
      }
      if (this.pos > this.end)
        refuse('packet ends early');
    }
  }
}
