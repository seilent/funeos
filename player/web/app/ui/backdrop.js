import { el, add, place } from './dom.js';
import * as themes from './themes.js';
import { Pages } from '../lib.js';
import { Clips } from './clips.js';

const CELL = 70;
const COLS = 12;
const ROWS = 10;
const PLACES = [
  [2, 1, 3], [7, 0, 3], [10, 1, 3], [1, 5, 3], [5, 4, 3], [8, 4, 4], [0, 8, 3], [4, 7, 3], [3, 0, 1], [4, 0, 1],
  [5, 0, 1], [6, 0, 1], [10, 0, 1], [11, 0, 1], [1, 1, 1], [5, 1, 1], [6, 1, 1], [1, 2, 1], [5, 2, 1], [6, 2, 1],
  [1, 3, 1], [5, 3, 1], [6, 3, 1], [7, 3, 1], [8, 3, 1], [9, 3, 1], [1, 4, 1], [2, 4, 1], [3, 4, 1], [4, 4, 1],
  [12, 4, 1], [4, 5, 1], [12, 5, 1], [4, 6, 1], [12, 6, 1], [7, 7, 1], [12, 7, 1], [3, 8, 1], [7, 8, 1], [8, 8, 1],
  [9, 8, 1], [10, 8, 1], [11, 8, 1], [3, 9, 1], [7, 9, 1], [8, 9, 1], [9, 9, 1], [10, 9, 1], [11, 9, 1],
];
const ALBUMS = 20;
const MIN_ALBUMS = 5;
const ART_PX = 140;
const SWAP_MS = 2000;
const TURN_MS = 700;
const PALETTE_MS = 20000;
const FLARE_MS = 90000;
const PATHS = [
  [[[0.5, 0], [1, 0], [0.9, 0.3], [1, 0.7], [1, 0], [0.5, 0]], [[0.1, 1], [0.4, 0.9], [0.7, 1], [0.4, 0.9], [0.1, 1]]],
  [[[0, 0], [0, 0.5], [0.5, 0], [1, 0], [0.5, 0], [0, 0.5], [0, 0]], [[1, 0], [1, 0.7], [0.8, 1], [0.5, 1], [0.8, 1], [1, 0.7], [1, 0]]],
  [[[1, 0.2], [0.6, 0], [0.1, 0], [0.6, 0], [1, 0.2]], [[0, 0.5], [0.2, 0.8], [0.2, 1], [0.6, 0.9], [0.2, 1], [0.2, 0.8], [0, 0.5]]],
];

function along(points, t) {
  const u = (((t % 1) + 1) % 1) * (points.length - 1);
  const i = Math.min(Math.floor(u), points.length - 2);
  const e = 0.5 - 0.5 * Math.cos((u - i) * Math.PI);
  const a = points[i];
  const b = points[i + 1];
  return [a[0] + (b[0] - a[0]) * e, a[1] + (b[1] - a[1]) * e];
}
const MOODS = ['r', 'p', 's', 'e', 'd'].map((m) => [1, 2, 3, 4, 5].map((n) => ['p', 'h1', 'h2'].map((s) => 'mood-' + m + n + '-' + s)));
const LEFT = -144;
const TOP = -200;
const MAX_BLOCKS = 8;

function still() {
  return !!globalThis.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches;
}

export class Backdrop {
  constructor(app) {
    this.app = app;
    this.music = app.music;
    this.root = document.getElementById('backdrop');
    this.np = el('div', 'npbg');
    this.mosaic = el('div', 'mosaic');
    this.washes = [this.build('wash'), this.build('wash print')];
    this.wash = this.washes[0].root;
    this.clips = new Clips(app, this.washes[1].root);
    this.clips.bare = () => !this.mosaic.classList.contains('on');
    this.clips.changed = (on, leaving) => {
      if (!leaving) {
        this.mosaic.classList.toggle('faded', on);
        this.wash.classList.toggle('faded', on);
      }
      if (on)
        app.shell.frame.dataset.clips = this.clips.lyrics ? 'words' : 'all';
      else
        delete app.shell.frame.dataset.clips;
    };
    add(this.np, this.clips.root, this.mosaic, this.wash);
    this.root.appendChild(this.np);
    this.cells = [];
    this.ids = [];
    this.on = false;
    this.frame = 0;
    this.timers = [];
    this.nx = 0;
    this.ny = 0;
    this.w = 0;
    this.h = 0;
    const cover = () => {
      if (this.on)
        this.cover();
    };
    addEventListener('resize', cover);
    themes.onScale(cover);
    this.np.addEventListener('transitionend', (e) => {
      if (e.target === this.np && !this.on && !still())
        for (const c of this.cells)
          c.classList.remove('shown');
    });
    if (globalThis.matchMedia)
      matchMedia('(prefers-reduced-motion: reduce)').addEventListener('change', () => {
        if (this.on) {
          this.show(false);
          this.show(true);
        }
      });
    this.music.on('snap', () => {
      this.ids = [];
      this.mosaic.classList.remove('on');
      if (this.on)
        this.load();
    });
  }

  build(cls) {
    const root = el('div', cls);
    const tint = el('div', 'tint');
    const lights = [];
    root.appendChild(tint);
    for (const pal of MOODS.flat())
      tint.appendChild(el('i', pal[0]));
    for (const [name, size, slot] of [['fill', 1600, -1], ['f1', 1000, 1], ['f2', 1000, 2]]) {
      const l = el('div', 'light ' + name);
      place(l, null, null, size, size);
      if (slot < 0)
        l.appendChild(el('i', 'mood-fill'));
      else
        for (const pal of MOODS.flat())
          l.appendChild(el('i', pal[slot]));
      root.appendChild(l);
      lights.push(l);
    }
    lights[0].firstChild.style.opacity = '1';
    return { root, tint, lights };
  }

  block(bx, by) {
    const b = el('div', 'block');
    place(b, bx * COLS * CELL, by * ROWS * CELL);
    const made = [];
    const put = (c, r, span) => {
      const cell = el('div', 'cell');
      place(cell, c * CELL, r * CELL, span * CELL, span * CELL);
      cell.appendChild(el('div', 'art'));
      b.appendChild(cell);
      made.push(cell);
    };
    for (const [c, r, s] of PLACES)
      put(c, r, s);
    this.mosaic.appendChild(b);
    return made;
  }

  cover() {
    this.w = this.root.clientWidth;
    this.h = this.root.clientHeight;
    for (const { lights } of this.washes)
      place(lights[0], this.w / 2 - 800, this.h / 2 - 800);
    this.clips.size();
    const nx = Math.min(MAX_BLOCKS, Math.max(this.nx, Math.ceil((this.w - LEFT) / (COLS * CELL))));
    const ny = Math.min(MAX_BLOCKS, Math.max(this.ny, Math.ceil((this.h - TOP) / (ROWS * CELL))));
    const made = [];
    for (let by = 0; by < ny; by++)
      for (let bx = 0; bx < nx; bx++)
        if (bx >= this.nx || by >= this.ny)
          made.push(...this.block(bx, by));
    this.nx = nx;
    this.ny = ny;
    this.cells.push(...made);
    if (!this.on || !made.length)
      return;
    this.intro(made);
    this.fill();
  }

  intro(cells) {
    if (still()) {
      for (const c of cells)
        c.classList.add('shown');
      return;
    }
    for (const c of cells) {
      c.classList.remove('shown');
      c.dataset.k = String(Math.floor(Math.random() * 13));
      requestAnimationFrame(() => c.classList.add('shown'));
    }
  }

  async load() {
    const p = new Pages(this.app, 'albums');
    p.start();
    await new Promise((resolve) => {
      const off = p.on(() => {
        off();
        resolve();
      });
    });
    const rows = p.rows.filter((r) => r && r.first !== undefined);
    p.drop();
    const pick = [];
    while (rows.length && pick.length < ALBUMS)
      pick.push(rows.splice(Math.floor(Math.random() * rows.length), 1)[0]);
    const ids = [];
    for (const r of pick) {
      const u = await this.music.art.get(r.first, ART_PX);
      if (!this.on)
        return;
      if (u)
        ids.push(r.first);
    }
    this.ids = ids;
    const on = ids.length > MIN_ALBUMS;
    this.mosaic.classList.toggle('on', on);
    if (on) {
      this.intro(this.cells);
      this.fill();
    }
  }

  random() {
    for (let tries = 0; tries < 4 && this.ids.length; tries++) {
      const id = this.ids[Math.floor(Math.random() * this.ids.length)];
      const u = this.music.art.peek(id, ART_PX);
      if (u)
        return u;
      this.music.art.get(id, ART_PX);
    }
    return null;
  }

  fill() {
    for (const c of this.cells) {
      const a = c.firstChild;
      if (a.firstChild)
        continue;
      const u = this.random();
      if (!u)
        continue;
      const img = el('img');
      img.alt = '';
      img.src = u;
      a.appendChild(img);
    }
  }

  show(on) {
    if (on === this.on)
      return;
    this.on = on;
    this.root.classList.toggle('np', on);
    this.clips.show(on);
    for (const t of this.timers)
      clearInterval(t);
    this.timers = [];
    cancelAnimationFrame(this.frame);
    if (!on)
      return;
    this.intro(this.cells);
    this.cover();
    if (!this.ids.length)
      this.load();
    else
      this.fill();
    const mood = Math.floor(Math.random() * MOODS.length);
    this.paint(mood, 0);
    this.timers.push(setInterval(() => this.paint(mood, Math.floor(Math.random() * MOODS[mood].length)), PALETTE_MS));
    if (!still())
      this.timers.push(setInterval(() => this.swap(), SWAP_MS));
    const t0 = performance.now();
    const path = PATHS[Math.floor(Math.random() * PATHS.length)];
    for (const { lights } of this.washes)
      for (const k of [1, 2])
        place(lights[k], -500, -500);
    const flare = () => {
      if (!this.on)
        return;
      const t = (performance.now() - t0) / FLARE_MS;
      const seen = this.washes.filter(({ root }) => (root === this.wash ? !root.classList.contains('faded') : this.clips.root.classList.contains('on')));
      for (let k = 0; k < 2; k++) {
        const [x, y] = along(path[k], t);
        for (const { lights } of seen)
          lights[k + 1].style.translate = this.w * x + 'px ' + this.h * y + 'px';
      }
      this.frame = requestAnimationFrame(flare);
    };
    if (!still())
      flare();
  }

  paint(mood, pal) {
    const set = MOODS[mood][pal];
    for (const { tint, lights } of this.washes)
      [tint, lights[1], lights[2]].forEach((host, j) => {
        for (const i of host.children)
          i.style.opacity = i.classList.contains(set[j]) ? '1' : '0';
      });
  }

  swap() {
    if (this.wash.classList.contains('faded'))
      return;
    const c = this.cells[Math.floor(Math.random() * this.cells.length)];
    const a = c.firstChild;
    const u = this.random();
    if (!u)
      return;
    c.dataset.k = '0';
    a.classList.add('out');
    setTimeout(() => {
      const img = a.firstChild || a.appendChild(el('img'));
      img.alt = '';
      img.src = u;
      a.classList.remove('out');
      a.classList.add('pre');
      setTimeout(() => {
        a.classList.remove('pre');
        a.classList.add('in');
        setTimeout(() => a.classList.remove('in'), 2 * TURN_MS);
      }, TURN_MS);
    }, TURN_MS);
  }
}
