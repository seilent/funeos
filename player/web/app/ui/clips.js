import { el, add, place } from './dom.js';
import * as themes from './themes.js';
import { artistsOf } from '../photo.js';

const CLIP_MS = 32000;
const PHASE_MS = CLIP_MS / 2;
const READY_MS = 3000;
const FADE_MS = 2000;
const HIDE_MS = 3000;
const SIZE_MS = 300;
const ASK_MS = 1000;
const STAGE = [800, 600];
const EYE = 5;
const FOCUS = 1000;
const JOINED = /[\u0590-\u08ff\u0900-\u0dff\u0f00-\u109f\u1780-\u17ff\ufb1d-\ufdff\ufe70-\ufeff]/;
const ONE = [[56, 400, 280, -1200], [187, 320, 276, -600], [56, 400, 231, -800]];
const TWO = [[107, 88], [56, 47], [56, 47]];
const WALL = [[107, 1, 4], [96, 165 / 255, 97], [67, 114 / 255, 190], [67, 114 / 255, 246], [67, 63 / 255, 302], [67, 63 / 255, 358],
  [67, 25 / 255, 414], [67, 25 / 255, 470]];
const WALL_W = 960;
const WALL_LETTERS = 3000;
const CLUSTER = [
  { left: 498, top: 580, w: 560, turn: -90 },
  { left: 0, top: 0, w: 780, turn: 0 },
];
const ANGLED = [
  { turn: -45, at: [160, 300], sizes: [187, 96, 48], song: [205, 312], small: [82, 180, 62], big: [-60, 374, 2026], album: 113 },
  { turn: 90, at: [400, 300], sizes: [67, 32, 28], song: [230, 161], small: [188, 120, 36], big: [137, 197, 2203], album: 197 },
];

function line(px) {
  return Math.round(px * 1.286);
}

function curve(name) {
  return getComputedStyle(document.documentElement).getPropertyValue(name).trim();
}

function still() {
  return !!globalThis.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches;
}

function move(node, keys, from) {
  const at = (from || 0) / CLIP_MS;
  const frames = keys.map(([s, props, easing]) => Object.assign({ offset: Math.min(1, at + s * 1000 / CLIP_MS) }, props,
    easing ? { easing } : null));
  if (frames[0].offset > 0)
    frames.unshift(Object.assign({}, frames[0], { offset: 0, easing: 'linear' }));
  const end = frames[frames.length - 1];
  if (end.offset < 1)
    frames.push(Object.assign({}, end, { offset: 1, easing: 'linear' }));
  node.animate(frames, { duration: CLIP_MS, fill: 'both' });
}

function letters(s) {
  if (JOINED.test(s))
    return s.match(/\S+\s*|\s+/g) || [];
  if (globalThis.Intl && Intl.Segmenter)
    return [...new Intl.Segmenter(undefined, { granularity: 'grapheme' }).segment(s)].map((c) => c.segment);
  return s.match(/\P{M}\p{M}*/gu) || [];
}

function text(cls, px, s) {
  const t = el('div', 'cl ' + cls);
  t.style.fontSize = px + 'px';
  t.style.lineHeight = line(px) + 'px';
  t.dir = 'auto';
  if (s)
    t.textContent = s;
  return t;
}

function spelled(node, s, o) {
  const parts = letters(s);
  const gap = Math.min(o.gap, o.last / Math.max(1, parts.length - 1));
  parts.forEach((c, k) => {
    const p = el('span', '', c);
    node.appendChild(p);
    move(p, [[o.from + gap * k, { opacity: 0 }], [o.from + gap * k + o.show, { opacity: 1 }]]);
  });
  move(node, [[0, { opacity: 1 }], [o.from + o.hold, { opacity: 1 }], [o.from + o.hold + o.show, { opacity: 0 }]]);
}

const slide = { box: [400, 0], pic: [{ transform: 'translate(200px, 0)' }, { transform: 'translate(-200px, 0)' }] };
const sink = { box: [200, 200], pic: [{ transform: 'translate(0, 100px) scale(1.2)' }, { transform: 'none' }] };

function turn(a, b, scale) {
  return [{ transform: 'rotateY(' + a + 'deg) scale(' + scale + ')' }, { transform: 'rotateY(' + b + 'deg) scale(' + scale + ')' }];
}

function one(stage, info) {
  info.forEach((s, i) => {
    const [px, x, y, dx] = ONE[i];
    const drift = place(el('div', 'cldrift'), x, y);
    const t = text('', px);
    spelled(t, s, { from: 4.8 * i, gap: 0.96, last: 8.64, show: 6.4, hold: 9.6 });
    move(drift, [[0, { transform: 'none' }], [32, { transform: 'translate(' + dx + 'px, 0)' }]]);
    stage.appendChild(add(drift, t));
  });
}

function two(stage, info) {
  const box = el('div', 'clstack');
  info.forEach((s, i) => {
    const [px, pitch] = TWO[i];
    const t = text('wrap', px);
    t.style.lineHeight = pitch + 'px';
    t.style.padding = (line(px) - pitch) / 2 + 'px 0';
    spelled(t, s, { from: 3.2 + 3.2 * i, gap: 0.48, last: 18.72, show: 3.2, hold: 19.2 });
    box.appendChild(t);
  });
  stage.appendChild(box);
}

function wall(stage, info) {
  const box = el('div', 'clwall');
  let at = 0;
  WALL.forEach(([px, alpha, y], r) => {
    let s = '';
    for (let n = 0; n < 2; n++) {
      s += info[at % info.length] + '\u00a0\u00a0';
      at += Math.random() < 0.5 ? 2 : 1;
    }
    const drift = place(el('div', 'cldrift'), 0, y);
    const t = text('', px);
    t.style.opacity = String(alpha);
    for (const c of letters(s).slice(0, Math.ceil(WALL_LETTERS / px))) {
      const p = el('span', '', c);
      const d = 1 + Math.random() * 3;
      const q = 0.7 + Math.random() * 0.3;
      const fade = { duration: 200 * q };
      p.animate({ color: ['transparent', 'currentcolor'] }, { ...fade, delay: d * 1000, fill: 'backwards' });
      p.animate({ color: ['currentcolor', 'transparent'] }, { ...fade, delay: (d + 10 * q) * 1000, fill: 'forwards' });
      t.appendChild(p);
    }
    const x = 20 * (9 - r);
    move(drift, [[0, { transform: 'translate(' + x + 'px, 0)' }], [32, { transform: 'translate(' + -x + 'px, 0)' }]]);
    move(box.appendChild(add(el('div'), add(drift, t))), [[0.64 * r, { opacity: 0 }], [0.64 * r + 3.2, { opacity: 1 }]]);
  });
  stage.appendChild(box);
  return () => place(box, (STAGE[0] - Math.min(WALL_W, Math.max(...[...box.querySelectorAll('.cl')].map((t) => t.offsetWidth)))) / 2, 0);
}

function clusters(stage, info, names) {
  const [into, out] = [curve('--clip-in'), curve('--clip-out')];
  CLUSTER.forEach((c, p) => {
    const box = place(el('div', 'clblock'), c.left, c.top, c.w, 216);
    box.style.transform = 'rotate(' + c.turn + 'deg)';
    names.forEach((s, i) => {
      const t = place(text('end', 96, s), 0, 64 * i - 35, c.w);
      const d = i === 1 ? -1 : 1;
      const late = i === 2;
      const x = (v) => 'translate(' + v * d + 'px, 0)';
      move(t, [[late ? 0.1 : 0, { transform: x(-500), opacity: 0 }, into], [late ? 0.895 : 0.8, { transform: x(-25), opacity: 1 }],
        [late ? 15.205 : 15.2, { transform: x(25), opacity: 1 }, out], [16, { transform: x(500), opacity: 0 }]], p * PHASE_MS);
      box.appendChild(t);
    });
    stage.appendChild(box);
  });
}

function angled(stage, info, names) {
  const [artist, album, song] = names;
  const [into, out, drift, log] = ['--clip-in', '--clip-out', '--clip-drift', '--clip-log'].map(curve);
  ANGLED.forEach((a, p) => {
    const from = p * PHASE_MS;
    const panel = place(el('div', 'clpanel'), 0, 0, STAGE[0], STAGE[1]);
    panel.style.transformOrigin = a.at[0] + 'px ' + a.at[1] + 'px';
    panel.style.transform = 'rotate(' + a.turn + 'deg)';
    const [big, mid, small] = a.sizes;
    const enter = (node, axis, dist, s0, s1, curve, fade) => {
      const t = (v) => ({ transform: axis === 'x' ? 'translate(' + v + 'px, 0)' : 'translate(0, ' + v + 'px)' });
      move(node, [[s0, t(dist), curve], [s1, t(0)]], from);
      move(node, [[s0, { opacity: 0 }, into], [s0 + fade, { opacity: 1 }], [15.84, { opacity: 1 }, out], [16, { opacity: 0 }]], from);
      panel.appendChild(node);
    };
    if (song)
      enter(add(place(el('div', 'clmid'), a.song[0], a.song[1]), text('mid', small, song)), 'x', 400, 1.6, 16, drift, 0.64);
    if (artist) {
      const rows = artist.split(/\s+/).filter(Boolean);
      const box = place(el('div', 'cldown'), a.small[0] + a.small[2] * rows.length, a.small[1] - 500, 500);
      for (const r of rows)
        box.appendChild(text('end', small, r));
      enter(add(el('div', 'clfill'), box), 'y', -200, 3.2, 4.8, log, 0.32);
    }
    const up = el('div', 'clfill');
    const [x, y, w] = a.big;
    if (artist)
      up.appendChild(place(text('end clup', big, artist), x, y + w, w));
    if (album)
      up.appendChild(place(text('end clup', mid, album), a.album, y + w, w));
    enter(up, 'y', 400, 11.2, 13.6, log, 0.32);
    stage.appendChild(panel);
  });
}

const KINDS = [
  { pic: slide, words: one },
  { pic: sink, words: two },
  { pic: slide, words: wall },
  { pic: { box: [0, 0], pic: turn(-20, 10, 1.4) }, words: clusters, turn: turn(-30, 15, 1) },
  { pic: { box: [0, 0], pic: turn(10, -20, 1.4) }, words: angled, turn: turn(0, -15, 1) },
];

export class Clips {
  constructor(app, wash) {
    this.app = app;
    this.root = el('div', 'clips');
    this.root.setAttribute('aria-hidden', 'true');
    this.pics = el('div', 'clpics');
    this.words = el('div', 'clwords');
    add(this.root, this.pics, wash, this.words);
    this.on = false;
    this.cur = null;
    this.old = null;
    this.lyrics = false;
    this.busy = false;
    this.turnNo = 0;
    this.key = '';
    this.song = '';
    this.photos = [];
    this.at = 0;
    this.last = -1;
    this.since = 0;
    this.gen = 0;
    this.missed = false;
    this.asked = '';
    this.fade = null;
    this.changed = () => {};
    this.bare = () => false;
    app.on('lost', () => this.forget());
    const look = () => this.look();
    document.addEventListener('visibilitychange', look);
    themes.onSlides(look);
    if (globalThis.matchMedia)
      matchMedia('(prefers-reduced-motion: reduce)').addEventListener('change', () => {
        this.stop();
        this.look();
      });
  }

  show(on) {
    this.on = on;
    this.since = performance.now();
    if (on && this.old) {
      clearTimeout(this.hideT);
      this.hide();
    }
    if (!on) {
      this.stop(true);
      this.forget();
    }
    this.look();
  }

  forget() {
    clearTimeout(this.askT);
    this.gen++;
    this.key = '';
    this.photos = [];
    this.missed = false;
  }

  size() {
    if (!this.cur)
      return;
    clearTimeout(this.sizeT);
    this.sizeT = setTimeout(() => {
      if (this.cur)
        this.next();
    }, SIZE_MS);
  }

  view() {
    const v = this.app.view();
    return this.on && themes.slides() && !document.hidden && !document.body.classList.contains('small') && this.app.playing(v) &&
      (v.title || v.track !== undefined) ? v : null;
  }

  look() {
    const v = this.view();
    if (!v) {
      this.stop();
      return;
    }
    this.lyrics = this.app.np.panel === 'lyrics';
    this.root.classList.toggle('mute', this.lyrics);
    if (this.cur)
      this.changed(true);
    const names = artistsOf(v);
    const key = names.join('\n');
    const song = [v.title, v.album, v.artist].join('\n');
    if (key !== this.key || (this.missed && song !== this.asked)) {
      const was = this.key;
      if (key !== was) {
        this.stop();
        if (was)
          this.since = performance.now();
      }
      this.key = key;
      this.asked = song;
      this.missed = false;
      this.photos = [];
      const gen = ++this.gen;
      clearTimeout(this.askT);
      this.askT = setTimeout(() => {
        if (this.view())
          this.load(names, gen);
        else
          this.key = '';
      }, was ? ASK_MS : 0);
      return;
    }
    if (!this.cur)
      this.start();
    else if ((song !== this.song || (!this.cur.words && !this.lyrics)) && !still() && !this.busy)
      this.next();
  }

  async load(names, gen) {
    for (const name of names) {
      const p = await this.app.music.photos.get(name);
      if (gen !== this.gen)
        return;
      if (p)
        this.photos.push(p);
      if (p && this.photos.length === 1)
        this.look();
    }
    this.missed = !this.photos.length;
  }

  start() {
    if (this.cur || this.busy || !this.photos.length)
      return;
    clearTimeout(this.startT);
    const wait = this.since + (still() ? 0 : READY_MS) - performance.now();
    if (wait > 0) {
      this.startT = setTimeout(() => this.look(), wait);
      return;
    }
    this.at = this.photos.length - 1;
    this.next();
  }

  pick() {
    let k = Math.floor(Math.random() * (KINDS.length - (this.last < 0 ? 0 : 1)));
    if (this.last >= 0 && k >= this.last)
      k++;
    this.last = k;
    return KINDS[k];
  }

  async next() {
    clearTimeout(this.nextT);
    const v = this.view();
    if (!v)
      return;
    this.busy = true;
    this.song = [v.title, v.album, v.artist].join('\n');
    this.at = (this.at + 1) % this.photos.length;
    const photo = this.photos[this.at];
    const w = this.root.clientWidth;
    const h = this.root.clientHeight;
    const kind = still() ? { pic: { box: [0, 0] } } : this.pick();
    const gen = this.gen;
    const no = ++this.turnNo;
    const img = this.picture(kind.pic, photo, w, h);
    try {
      await img.decode();
    } catch (e) {
      if (gen !== this.gen || no !== this.turnNo)
        return;
      this.photos = this.photos.filter((p) => p !== photo);
      this.busy = false;
      if (this.photos.length)
        this.next();
      else {
        this.missed = true;
        this.stop();
      }
      return;
    }
    if (gen !== this.gen || no !== this.turnNo)
      return;
    this.busy = false;
    clearTimeout(this.hideT);
    const was = this.cur || this.old;
    this.old = null;
    const from = this.fade ? Number(getComputedStyle(this.root).opacity) : was ? 1 : 0;
    if (this.fade)
      this.fade.cancel();
    this.fade = from < 1 && this.bare() && !still() ? this.root.animate({ opacity: [from, 1] }, FADE_MS) : null;
    this.cur = this.lay(kind, img, v, w, h);
    this.root.classList.add('on');
    this.credit(photo.credit);
    if (was)
      this.leave(was);
    this.changed(true);
    if (!still())
      this.nextT = setTimeout(() => this.next(), CLIP_MS);
    this.look();
  }

  picture(pic, photo, w, h) {
    const [bx, by] = pic.box;
    const img = place(el('img', 'clpic'), -bx, -by, w + 2 * bx, h + 2 * by);
    const at = (f, room, side) => (room <= 0 ? 0.5 : Math.min(1, Math.max(0, (f / FOCUS * (side + room) - side / 2) / room)));
    const k = photo.w && photo.h ? Math.max((w + 2 * bx) / photo.w, (h + 2 * by) / photo.h) : 0;
    const fx = photo.x === undefined || !k ? 0.5 : at(photo.x, photo.w * k - w - 2 * bx, w + 2 * bx);
    const fy = photo.y === undefined || !k ? 0 : at(photo.y, photo.h * k - h - 2 * by, h + 2 * by);
    img.style.objectPosition = fx * 100 + '% ' + fy * 100 + '%';
    img.alt = '';
    img.src = photo.url;
    return img;
  }

  lay(kind, img, v, w, h) {
    const c = { pic: el('div', 'clip'), words: null };
    c.pic.style.perspective = EYE * Math.max(w, h) + 'px';
    c.pic.appendChild(img);
    if (kind.pic.pic)
      img.animate(kind.pic.pic, { duration: CLIP_MS, fill: 'both' });
    this.pics.prepend(c.pic);
    if (!kind.words || this.lyrics)
      return c;
    c.words = el('div', 'clip');
    c.words.style.perspective = c.pic.style.perspective;
    const tilt = el('div', 'clfill');
    const stage = place(el('div', 'clstage'), 0, 0, STAGE[0], STAGE[1]);
    const small = Math.min(w / STAGE[0], h / STAGE[1]);
    let s = small;
    if (kind.turn) {
      tilt.animate(kind.turn, { duration: CLIP_MS, fill: 'both' });
      place(stage, (w - STAGE[0] * s) / 2, (h - STAGE[1] * s) / 2);
    } else if (w >= h) {
      s = Math.abs(w - STAGE[0]) > Math.abs(h - STAGE[1]) ? w / STAGE[0] : h / STAGE[1];
    }
    stage.style.transform = 'scale(' + s + ')';
    const names = [v.artist || '', v.album || '', v.title || ''];
    const info = [...new Set([v.title, v.album, v.artist].filter(Boolean))];
    const laid = kind.words(stage, info, names);
    this.words.prepend(add(c.words, add(tilt, stage)));
    if (laid)
      laid();
    for (const t of stage.querySelectorAll('.end'))
      if (t.scrollWidth > t.clientWidth)
        t.classList.add('cut');
    return c;
  }

  leave(c) {
    for (const n of [c.pic, c.words]) {
      if (!n)
        continue;
      for (const a of n.getAnimations({ subtree: true }))
        a.pause();
      if (still()) {
        n.remove();
        continue;
      }
      n.animate([{ opacity: 1 }, { opacity: 0 }], { duration: FADE_MS, fill: 'forwards' }).onfinish = () => n.remove();
    }
  }

  stop(leaving) {
    clearTimeout(this.startT);
    clearTimeout(this.nextT);
    this.turnNo++;
    this.busy = false;
    if (!this.cur)
      return;
    this.old = this.cur;
    this.cur = null;
    this.credit('');
    this.changed(false, leaving);
    if (!leaving && this.bare() && !still())
      this.fade = this.root.animate({ opacity: [1, 0] }, { duration: FADE_MS, fill: 'forwards' });
    clearTimeout(this.hideT);
    this.hideT = setTimeout(() => this.hide(), still() ? 0 : HIDE_MS);
  }

  hide() {
    this.old = null;
    this.root.classList.remove('on');
    if (this.fade)
      this.fade.cancel();
    this.fade = null;
    this.changed(false);
    this.pics.replaceChildren();
    this.words.replaceChildren();
  }

  credit(s) {
    this.app.np.credit(s);
  }
}
