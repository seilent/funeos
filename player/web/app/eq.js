const SIXTH = [65536, 73562, 82570, 92682, 104032, 116772];
const RATES = [8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000, 176400, 192000,
  352800, 384000, 705600, 768000];
const GRAPHIC_Q = 0.92;
const GRID = 61;
const MIN_MHZ = 20000;
const MAX_MHZ = 20000000;
const TYPES = new Set(['peak', 'lowShelf', 'highShelf', 'matched']);
const USER = 'headphones';
const CORRECTION = 'earheadphones';

export function gridMilliHz(grid) {
  if (grid <= 0)
    return MIN_MHZ;
  if (grid >= GRID - 1)
    return MAX_MHZ;
  const k = grid - 34;
  const oct = k >= 0 ? Math.floor(k / 6) : -Math.floor((-k + 5) / 6);
  const v = 1000000 * SIXTH[k - oct * 6];
  return Math.floor(((oct >= 0 ? v * 2 ** oct : Math.floor((v + 2 ** (-oct - 1)) / 2 ** -oct)) + 32768) / 65536);
}

export function biquad(b, rate) {
  if (!TYPES.has(b.type) || b.gain === 0 || b.hz >= 0.49 * rate || b.q <= 0)
    return null;
  const A = 10 ** (b.gain / 40);
  const w0 = 2 * Math.PI * b.hz / rate;
  const cw = Math.cos(w0);
  const sw = Math.sin(w0);
  const alpha = sw / (2 * b.q);
  if (b.type === 'matched') {
    const g = A * A;
    const z = 1 / (2 * b.q * A);
    const r = z <= 1 ? Math.cos(Math.sqrt(1 - z * z) * w0) : Math.cosh(Math.sqrt(z * z - 1) * w0);
    const a1 = -2 * Math.exp(-z * w0) * r;
    const a2 = Math.exp(-2 * z * w0);
    const A0 = (1 + a1 + a2) * (1 + a1 + a2);
    const A1 = (1 - a1 + a2) * (1 - a1 + a2);
    const A2 = -4 * a2;
    const p1 = Math.sin(w0 / 2) * Math.sin(w0 / 2);
    const p0 = 1 - p1;
    const p2 = 4 * p0 * p1;
    const R1 = (A0 * p0 + A1 * p1 + A2 * p2) * g * g;
    const R2 = (-A0 + A1 + 4 * (p0 - p1) * A2) * g * g;
    const B0 = A0;
    const B2 = (R1 - R2 * p1 - B0) / (4 * p1 * p1);
    const B1 = R2 + B0 + 4 * (p1 - p0) * B2;
    const W = (Math.sqrt(B0) + Math.sqrt(Math.max(B1, 0))) / 2;
    if (B1 < 0 || W * W + B2 < 0)
      return null;
    const b0 = (W + Math.sqrt(W * W + B2)) / 2;
    return [b0, (Math.sqrt(B0) - Math.sqrt(B1)) / 2, -B2 / (4 * b0), a1, a2];
  }
  let b0, b1, b2, a0, a1, a2;
  if (b.type === 'peak') {
    b0 = 1 + alpha * A;
    b1 = -2 * cw;
    b2 = 1 - alpha * A;
    a0 = 1 + alpha / A;
    a1 = -2 * cw;
    a2 = 1 - alpha / A;
  } else {
    const sa = 2 * Math.sqrt(A) * alpha;
    if (b.type === 'lowShelf') {
      b0 = A * ((A + 1) - (A - 1) * cw + sa);
      b1 = 2 * A * ((A - 1) - (A + 1) * cw);
      b2 = A * ((A + 1) - (A - 1) * cw - sa);
      a0 = (A + 1) + (A - 1) * cw + sa;
      a1 = -2 * ((A - 1) + (A + 1) * cw);
      a2 = (A + 1) + (A - 1) * cw - sa;
    } else {
      b0 = A * ((A + 1) + (A - 1) * cw + sa);
      b1 = -2 * A * ((A - 1) + (A + 1) * cw);
      b2 = A * ((A + 1) + (A - 1) * cw - sa);
      a0 = (A + 1) - (A - 1) * cw + sa;
      a1 = 2 * ((A - 1) - (A + 1) * cw);
      a2 = (A + 1) - (A - 1) * cw - sa;
    }
  }
  return [b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0];
}

function mag2(c, cr, ci, c2r, c2i) {
  const nr = c[0] + c[1] * cr + c[2] * c2r;
  const ni = c[1] * ci + c[2] * c2i;
  const dr = 1 + c[3] * cr + c[4] * c2r;
  const di = c[3] * ci + c[4] * c2i;
  return (nr * nr + ni * ni) / (dr * dr + di * di);
}

function curve(cs, w) {
  const cr = Math.cos(w);
  const sn = Math.sin(w);
  let m = 1;
  for (const c of cs)
    m *= mag2(c, cr, -sn, 2 * cr * cr - 1, -2 * sn * cr);
  return m;
}

function peak(bands, boosts) {
  const base = boosts ? 1 : 0;
  let top = base;
  for (const rate of RATES) {
    const cs = [];
    const centre = [];
    for (const b of bands) {
      const c = (boosts ? b.gain > 0 : b.gain !== 0) ? biquad(b, rate) : null;
      if (c) {
        cs.push(c);
        centre.push(2 * Math.PI * b.hz / rate);
      }
    }
    if (!cs.length)
      continue;
    const lo = 2 * Math.PI * 10 / rate;
    const steps = Math.ceil(24 * Math.log2(Math.PI / lo));
    const ratio = (Math.PI / lo) ** (1 / steps);
    let best = base;
    let bw = 0;
    let w = lo;
    for (let i = 0; i <= steps; i++, w *= ratio) {
      const m = curve(cs, Math.min(w, Math.PI));
      if (m > best) {
        best = m;
        bw = w;
      }
    }
    for (const x of centre)
      best = Math.max(best, curve(cs, x));
    if (bw > 0) {
      let a = bw / ratio;
      let z = Math.min(bw * ratio, Math.PI);
      for (let i = 0; i < 40; i++) {
        const m1 = a + (z - a) * 0.381966;
        const m2 = z - (z - a) * 0.381966;
        if (curve(cs, m1) < curve(cs, m2))
          a = m1;
        else
          z = m2;
      }
      best = Math.max(best, curve(cs, (a + z) / 2));
    }
    top = Math.max(top, best);
  }
  return top > 0 ? 10 * Math.log10(top) : 0;
}

function cut(db) {
  return -Math.ceil(Math.max(0, db) * 10 - 1e-9) / 10;
}

function idle(s) {
  return (s.auto || s.preamp === 0) && !s.bands.some((b) => TYPES.has(b.type) && b.gain !== 0 && b.q > 0);
}

export function stage(e) {
  if (!e || e.on === false)
    return null;
  if (e.mode === 'graphic') {
    if (e.graphicKey === 'off' || !e.gains)
      return null;
    return {
      preamp: (e.gains.preamp10 || 0) / 10, auto: true,
      bands: (e.gains.band || []).map((b) => ({
        type: 'matched', hz: gridMilliHz(b.grid) / 1000, gain: (b.gain10 || 0) / 10, q: GRAPHIC_Q,
      })),
    };
  }
  if (!e.ints || e.key === 'off' || !e.profiles.some((n) => n && n.key === e.key && n.key !== 'default'))
    return null;
  return {
    preamp: (e.ints.preamp10 || 0) / 10, auto: !!e.ints.autoPreamp,
    bands: (e.ints.band || []).map((b) => ({ type: b.type, hz: (b.milliHz || 0) / 1000, gain: (b.gain10 || 0) / 10,
      q: (b.q100 || 0) / 100 })),
  };
}

export function chain(correction, user) {
  const c = correction && !idle(correction) ? correction : null;
  const u = user && !idle(user) ? user : null;
  const bands = [...(c ? c.bands : []), ...(u ? u.bands : [])];
  if (!c || !u)
    return { preamp: (c || u || { preamp: 0 }).preamp, bands };
  const tp = peak(bands, false);
  const pp = peak(bands, true);
  if (c.auto && u.auto)
    return { preamp: pp > 0 ? cut(Math.max(tp, pp - 6.02) + 0.1) : 0, bands };
  const pre = c.preamp + u.preamp;
  return { preamp: pre + cut(Math.max(0, tp + pre, pp + pre - 6.02)), bands };
}

export class Eq {
  constructor(app) {
    this.app = app;
    this.slots = new Map();
    this.ears = new Set();
    app.on('EQ', (b) => this.push(b));
    app.on('lost', () => this.slots.clear());
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  push(b) {
    const slot = b.slot !== undefined ? b.slot : String(b.output);
    const prev = this.slots.get(slot) || { profiles: [], graphics: [] };
    const e = Object.assign({}, prev, { key: b.key, mode: b.mode, graphicKey: b.graphicKey, on: b.on, ints: b.ints,
      gains: b.gains });
    for (const k of ['gainMin10', 'gainMax10'])
      if (b[k] !== undefined)
        e[k] = b[k];
    if (b.total !== undefined && b.profile)
      for (let k = 0; k < b.profile.length; k++)
        e.profiles[(b.offset || 0) + k] = b.profile[k];
    if (b.total !== undefined)
      e.profiles.length = Math.min(e.profiles.length, b.total);
    if (b.graphicName)
      for (let k = 0; k < b.graphicName.length; k++)
        e.graphics[(b.graphicOffset || 0) + k] = b.graphicName[k];
    if (b.graphicTotal !== undefined)
      e.graphics.length = Math.min(e.graphics.length, b.graphicTotal);
    this.slots.set(slot, e);
    if (!b.more)
      for (const fn of this.ears)
        fn();
  }

  get(slot) {
    return this.slots.get(slot);
  }

  set() {
    return chain(stage(this.get(CORRECTION)), stage(this.get(USER)));
  }
}
