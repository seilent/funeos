import { el } from './dom.js';

const BANDS = 256;
const TALL = 90;
const ROWS = 25;
const LOW_HZ = 40;
const HIGH_HZ = 16000;
const FLOOR_DB = -78;
const SPAN_DB = 54;
const TILT_DB = 3;
const EDGE = 0.15;
const RISE_S = 0.04;
const FALL_S = 0.22;
const STEP_S = 0.1;
const LEAST = 0.01;
const COVERED_MS = 250;
const CLOUDS = [
  { role: '--spec-pink', top: 0.83, bend: 3, waves: [[1, 0.6], [3, 2.1], [5, 4]] },
  { role: '--spec-orange', top: 0.92, bend: 2, waves: [[2, 5.2], [3, 0.4], [7, 1.3]] },
];

function still() {
  return !!globalThis.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches;
}

export function taper(i) {
  const x = (i + 0.5) / BANDS;
  const d = Math.min(x, 1 - x);
  return d >= EDGE ? 1 : 0.5 - 0.5 * Math.cos(Math.PI * d / EDGE);
}

export function plan(rate, bins) {
  const step = rate / 2 / bins;
  const edge = (i) => LOW_HZ * (HIGH_HZ / LOW_HZ) ** (i / BANDS) / step;
  return Array.from({ length: BANDS }, (_, i) => ({
    lo: edge(i),
    hi: edge(i + 1),
    add: TILT_DB * Math.log2(edge(i + 0.5) * step / 1000),
  }));
}

export function level(b, db) {
  let v = -Infinity;
  if (b.hi - b.lo < 1) {
    const at = Math.min((b.lo + b.hi) / 2, db.length - 1);
    const k = Math.floor(at);
    const next = Math.min(k + 1, db.length - 1);
    v = Math.max(db[k], FLOOR_DB * 2) * (k + 1 - at) + Math.max(db[next], FLOOR_DB * 2) * (at - k);
  } else {
    for (let k = Math.floor(b.lo); k < b.hi && k < db.length; k++)
      v = Math.max(v, db[k]);
  }
  return Math.max(0, Math.min(1, (v + b.add - FLOOR_DB) / SPAN_DB)) || 0;
}

function cloud(c) {
  const box = el('canvas');
  box.width = BANDS;
  box.height = ROWS;
  const g = box.getContext('2d');
  const hex = getComputedStyle(document.documentElement).getPropertyValue(c.role).trim();
  const rgb = [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16));
  const px = g.createImageData(BANDS, ROWS);
  for (let x = 0; x < BANDS; x++) {
    const wave = c.waves.reduce((a, [n, at]) => a + Math.sin(2 * Math.PI * n * x / BANDS + at), 0) / c.waves.length;
    for (let y = 0; y < ROWS; y++) {
      const i = 4 * (y * BANDS + x);
      px.data.set(rgb, i);
      px.data[i + 3] = 255 * c.top * ((y + 1) / ROWS) ** c.bend * (0.65 + 0.35 * wave);
    }
  }
  g.putImageData(px, 0, 0);
  return box;
}

export class Spectrum {
  constructor(app) {
    this.app = app;
    this.frame = document.getElementById('frame');
    this.box = el('canvas');
    this.box.id = 'spectrum';
    this.box.width = BANDS;
    this.box.height = TALL;
    this.box.setAttribute('aria-hidden', 'true');
    document.getElementById('bottom').prepend(this.box);
    this.g = this.box.getContext('2d');
    this.high = new Float32Array(BANDS);
    this.ease = Float32Array.from({ length: BANDS }, (_, i) => taper(i));
    this.raf = 0;
    this.wait = 0;
    this.at = 0;
    app.shell.onLook(() => {
      this.clouds = CLOUDS.map(cloud);
    });
  }

  on() {
    const s = this.app.transport.st;
    return !!s.browser && !!s.playing && s.volumePct > 0 && !!this.app.player.ctx && !still();
  }

  covered() {
    return this.frame.classList.contains('idle') || this.frame.dataset.page === 'settings';
  }

  update() {
    if (this.raf || this.wait || !this.on())
      return;
    this.at = performance.now();
    this.raf = requestAnimationFrame((t) => this.step(t));
  }

  wipe() {
    this.high.fill(0);
    this.g.clearRect(0, 0, BANDS, TALL);
  }

  step(now) {
    this.raf = 0;
    const on = this.on();
    if (on && this.covered()) {
      this.wipe();
      this.wait = setTimeout(() => {
        this.wait = 0;
        this.update();
      }, COVERED_MS);
      return;
    }
    const s = Math.max(0, Math.min(STEP_S, (now - this.at) / 1000));
    this.at = now;
    if (this.hear(on, s) < LEAST && !on) {
      this.wipe();
      return;
    }
    this.draw();
    this.raf = requestAnimationFrame((t) => this.step(t));
  }

  hear(on, s) {
    const ear = on ? this.app.player.ear() : null;
    if (ear) {
      if (this.ear !== ear) {
        this.ear = ear;
        this.db = new Float32Array(ear.frequencyBinCount);
        this.bands = plan(ear.context.sampleRate, ear.frequencyBinCount);
      }
      ear.getFloatFrequencyData(this.db);
    }
    const rise = 1 - Math.exp(-s / RISE_S);
    const fall = 1 - Math.exp(-s / FALL_S);
    let most = 0;
    for (let i = 0; i < BANDS; i++) {
      const to = ear ? level(this.bands[i], this.db) : 0;
      this.high[i] += (to - this.high[i]) * (to > this.high[i] ? rise : fall);
      most = Math.max(most, this.high[i]);
    }
    return most;
  }

  draw() {
    this.g.clearRect(0, 0, BANDS, TALL);
    for (let i = 0; i < BANDS; i++) {
      const h = this.high[i] * this.ease[i] * TALL;
      if (h < 1)
        continue;
      for (const c of this.clouds)
        this.g.drawImage(c, i, 0, 1, ROWS, i, TALL - h, 1, h);
    }
  }
}
