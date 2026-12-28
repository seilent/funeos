import { biquad } from './eq.js';

const BLEND_S = 0.05;
const DONE_MS = 80;
const DRIVES = { low: 1, mid: 2, high: 3 };
const RUNGS = 4;
const UNTAGGED = -2;
const STEP_MB = 2000 * Math.log10(2);
const CATHODE = 1500 / 100e3;
const INTER = 0.08;
const ROUNDS = 3;
const BASS_DB = 5;
const T1 = { half: 1761, top: 543, step: 1 / 64 };
const T2 = { half: 824, top: 776, step: 0.25 };
const CROSSFEED = {
  janMeier: { down: 1.5, direct: 0.025, late: 0.224, corner: 685 },
  chuMoy: { down: 1.5, direct: 0.095, late: 0.21, corner: 825 },
  default: { down: 1.5, direct: 0.1, late: 0.262, corner: 1895 },
};
let tables = null;

function volumeDb(n) {
  return n >= 34 ? (n - 100) / 2 : n - 67;
}

export function volumeGain(n) {
  return n <= 0 ? 0 : 10 ** (volumeDb(n) / 20);
}

export function makeup(n, mode) {
  return 10 ** (Math.min(BASS_DB * mode, -volumeDb(Math.max(1, n))) / 20);
}

export function rung(tube, p, mode, applied) {
  const drive = DRIVES[tube];
  if (!drive)
    return -1;
  const album = mode === 'album' ? p.refAlbum !== undefined : p.refTrack === undefined;
  const ref = album ? p.refAlbum : p.refTrack;
  const k = ref === undefined ? UNTAGGED : Math.max(-4, Math.min(4, Math.round((ref - applied) / STEP_MB)));
  return Math.max(0, Math.min(RUNGS, drive + 1 + k));
}

function solve(a, b, n, low) {
  for (let i = 0; i < n; i++) {
    const m = (a + b) / 2;
    if (low(m))
      a = m;
    else
      b = m;
  }
  return (a + b) / 2;
}

function current(vg, vp) {
  const e = vp / 84 * Math.log1p(Math.exp(84 * (1 / 21.5 + vg / Math.sqrt(300 + vp * vp))));
  return e > 0 ? e ** 1.3 / 1180 : 0;
}

function plate(v) {
  const vg = v <= 0 ? v : solve(0, v, 60, (m) => m + 33e3 * m ** 1.5 / 2000 / 1e3 < v);
  return solve(0, 250, 60, (m) => 250 - 100e3 * current(vg, m) > m);
}

function curves(t, f, slope) {
  const n = 2 * t.half + 1;
  const all = new Float32Array(n);
  const bent = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    const d = f(Math.min(i - t.half, t.top) * t.step);
    all[i] = d;
    bent[i] = d - slope * (i - t.half) * t.step;
  }
  return { all, bent };
}

function tubes() {
  if (tables)
    return tables;
  const idle = solve(0, 10, 80, (m) => CATHODE * (250 - plate(-m)) > m);
  const rest = plate(-idle);
  const slope = (h) => (plate(h - idle) - plate(-h - idle)) / (2 * h);
  const s1 = slope(T1.step);
  const s2 = slope(INTER * T2.step);
  const makeup = -1 / (INTER * s1 * s2);
  tables = {
    s1,
    makeup,
    one: curves(T1, (w) => plate(w - idle) - rest, s1),
    two: curves(T2, (w) => makeup * (plate(-INTER * w - idle) - rest), 1 / s1),
  };
  return tables;
}

function link(...nodes) {
  for (let i = 1; i < nodes.length; i++)
    nodes[i - 1].connect(nodes[i]);
}

function gain(ctx, v) {
  const g = ctx.createGain();
  g.gain.value = v;
  return g;
}

function shaper(ctx, curve) {
  const s = ctx.createWaveShaper();
  s.curve = curve;
  return s;
}

function triode(ctx, table, range, bias, loop) {
  const g = 2 ** -Math.round(Math.log2(ctx.sampleRate * 0.022));
  const dc = 1 - 2 ** -Math.round(Math.log2(ctx.sampleRate / (2 * Math.PI * 3.5)));
  const q = 1 - g * (1 + loop);
  const head = ctx.createIIRFilter([1, g - 1], [1, -q]);
  const nodes = [head];
  let at = head;
  for (let i = 0; i < ROUNDS; i++) {
    const bent = shaper(ctx, table.bent);
    const slow = ctx.createIIRFilter([0, bias * g / range], [1, -q]);
    const sum = gain(ctx, 1);
    link(at, bent, slow, sum);
    link(head, sum);
    nodes.push(bent, slow, sum);
    at = sum;
  }
  const all = shaper(ctx, table.all);
  const block = ctx.createIIRFilter([1, -1], [1, -dc]);
  link(at, all, block);
  nodes.push(all, block);
  return { in: head, out: block, nodes };
}

export function tube(ctx, step) {
  const t = tubes();
  const volts = 2 ** (step - 2);
  const r1 = T1.half * T1.step;
  const r2 = T2.half * T2.step;
  const loop = -CATHODE * t.s1;
  const from = gain(ctx, volts / r1);
  const one = triode(ctx, t.one, r1, CATHODE, loop);
  const mid = gain(ctx, 1 / r2);
  const two = triode(ctx, t.two, r2, -CATHODE / INTER / t.makeup, loop);
  const to = gain(ctx, 1 / volts);
  link(from, one.in);
  link(one.out, mid, two.in);
  link(two.out, to);
  return { in: from, out: to, nodes: [from, ...one.nodes, mid, ...two.nodes, to] };
}

export function width(ctx, percent) {
  const den = percent > 100 ? 2 * percent : 200;
  const own = (100 + percent) / den;
  const other = (100 - percent) / den;
  const split = ctx.createChannelSplitter(2);
  const join = ctx.createChannelMerger(2);
  const nodes = [split, join];
  for (let c = 0; c < 2; c++)
    for (let to = 0; to < 2; to++) {
      const g = gain(ctx, c === to ? own : other);
      split.connect(g, c);
      g.connect(join, 0, to);
      nodes.push(g);
    }
  return { in: split, out: join, nodes };
}

export function crossfeed(ctx, strength) {
  const { down, direct, late, corner } = CROSSFEED[strength];
  const k = Math.PI * corner / ctx.sampleRate;
  const back = [1 + k * (k + Math.SQRT2), 2 * (k * k - 1), 1 + k * (k - Math.SQRT2)];
  const low = 2 * late * k * k;
  const ahead = [1, 2, 1].map((v, i) => (1 - 2 * direct) * back[i] - low * v);

  const input = gain(ctx, 10 ** (-down / 20) / 2);
  input.channelCount = 2;
  input.channelCountMode = 'explicit';
  input.channelInterpretation = 'speakers';
  const split = ctx.createChannelSplitter(2);
  const minusRight = gain(ctx, -1);
  const side = ctx.createIIRFilter(ahead, back);
  const minusSide = gain(ctx, -1);
  const merge = ctx.createChannelMerger(2);

  input.connect(split);
  split.connect(merge, 0, 0);
  split.connect(merge, 0, 1);
  split.connect(merge, 1, 0);
  split.connect(merge, 1, 1);
  split.connect(side, 0);
  split.connect(minusRight, 1);
  link(minusRight, side, minusSide);
  side.connect(merge, 0, 0);
  minusSide.connect(merge, 0, 1);

  return { in: input, out: merge, nodes: [input, split, minusRight, side, minusSide, merge] };
}

export function bass(ctx, mode, up) {
  const from = gain(ctx, 10 ** (-BASS_DB * mode / 20));
  const shelf = { type: 'highShelf', hz: 150, gain: -5, q: 0.7 };
  const peak = { type: 'peak', hz: 70, gain: BASS_DB * mode, q: 1 };
  const to = gain(ctx, up);
  const nodes = [from];
  for (const b of [shelf, peak]) {
    const c = biquad(b, ctx.sampleRate);
    nodes.push(ctx.createIIRFilter([c[0], c[1], c[2]], [1, c[3], c[4]]));
  }
  nodes.push(to);
  link(...nodes);
  return { in: from, out: to, nodes };
}

export class Stage {
  constructor(ctx) {
    this.ctx = ctx;
    this.in = gain(ctx, 1);
    this.out = gain(ctx, 1);
    this.key = '';
    this.want = null;
    this.busy = false;
    this.now = this.enter([], 1);
  }

  enter(parts, share) {
    const fade = gain(this.ctx, share);
    let at = this.in;
    for (const p of parts) {
      at.connect(p.in);
      at = p.out;
    }
    link(at, fade, this.out);
    return { first: parts.length ? parts[0].in : fade, fade, nodes: [...parts.flatMap((p) => p.nodes), fade] };
  }

  set(key, build) {
    this.want = key === this.key ? null : { key, build };
    if (!this.busy)
      this.turn();
  }

  turn() {
    const w = this.want;
    if (!w)
      return;
    this.want = null;
    this.busy = true;
    this.key = w.key;
    const old = this.now;
    this.now = this.enter(w.build(), 0);
    const t = this.ctx.currentTime;
    for (const [side, from] of [[this.now, 0], [old, 1]]) {
      side.fade.gain.setValueAtTime(from, t);
      side.fade.gain.linearRampToValueAtTime(1 - from, t + BLEND_S);
    }
    const end = () => {
      if (this.ctx.state === 'running' && this.ctx.currentTime < t + BLEND_S) {
        setTimeout(end, DONE_MS);
        return;
      }
      this.in.disconnect(old.first);
      for (const n of old.nodes)
        n.disconnect();
      this.busy = false;
      this.turn();
    };
    setTimeout(end, DONE_MS);
  }
}
