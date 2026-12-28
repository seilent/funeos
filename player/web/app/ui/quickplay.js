import * as L from '../link.js';
import { el, clear, place, icon, zoom } from './dom.js';
import * as themes from './themes.js';

const MAX = 6;
const STEP = 300;
const NOTCH = 100;
const BIG = 150;
const SMALL = 84;
const PITCH = 88;
const START = 14;
const GAP = 34;
const SHOW_MS = 1200;
const PHONE_BAR = 154;
const MASK_END = 90;
const HEAD_TOP = 142;
const TILES_END = 422;
const MODULES = [
  ['pins', 'pins', 411, 'qp-empty', 'To add something to Quickplay, right-click it and select Pin to Quickplay.'],
  ['newAlbums', 'new', 439, 'qp-empty-new', 'Here\'s where you\'ll see things you\'ve added recently'],
  ['history', 'history', 439, 'qp-empty-new', 'Here\'s where you\'ll see things you\'ve played recently'],
];
const BACKOFF = String(L.C.backoffMs).split(',').map(Number);

function drawn(n, empty) {
  if (!n)
    return empty;
  return n === 1 ? BIG : BIG + 4 + Math.min(3, n - 1) * PITCH - 4;
}

function layout(counts) {
  let x = START;
  return MODULES.map(([, , empty], k) => {
    const m = { x, w: drawn(counts[k], empty) };
    x += m.w + GAP;
    return m;
  });
}

function reach(w, end) {
  const over = end + START - w;
  return over > 0 ? Math.max(STEP, over) : 0;
}

export class Quickplay {
  constructor(app) {
    this.app = app;
    this.music = app.music;
    this.pivot = 'quickplay';
    this.items = null;
    this.host = null;
    this.tries = 0;
    this.loading = null;
    this.failed = false;
    this.also = null;
    this.showing = false;
    this.off = 0;
    this.acc = 0;
    this.songs = [];
    this.music.on('qp', () => this.reload());
    this.music.on('snap', () => this.reload());
    app.on('lost', () => {
      this.items = null;
    });
    app.player.on(() => this.grey());
  }

  wanted() {
    return this.on() || (!!this.also && this.also.menus());
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'quickplay';
  }

  leave() {
    this.host = null;
    this.songs = [];
    this.failed = false;
    this.showing = false;
    clearTimeout(this.showT);
  }

  resized() {
    if (this.on())
      this.scroll(this.off);
  }

  reload() {
    this.items = null;
    if (this.loading)
      this.dirty = true;
    else if (this.wanted())
      this.load();
  }

  async load() {
    if (this.loading)
      return this.loading;
    this.dirty = false;
    this.loading = this.fetch().finally(() => {
      this.loading = null;
      if (this.dirty) {
        this.dirty = false;
        this.items = null;
        if (this.wanted())
          this.load();
      }
    });
    return this.loading;
  }

  later() {
    clearTimeout(this.retryT);
    this.retryT = setTimeout(() => this.reload(), BACKOFF[Math.min(this.tries++, BACKOFF.length - 1)]);
  }

  async fetch() {
    clearTimeout(this.retryT);
    const out = [];
    let at = 0;
    let rev;
    for (;;) {
      const body = { offset: at };
      if (rev !== undefined)
        body.rev = rev;
      let r;
      try {
        r = await this.app.request('QP_GET', body);
      } catch (e) {
        if (e.code === L.E.busy || e.code === L.E.staleRev) {
          this.later();
          return;
        }
        this.failed = this.on();
        this.app.fail('quickplay', e);
        if (this.on())
          this.app.shell.render(false);
        return;
      }
      if (r.waiting) {
        this.later();
        return;
      }
      rev = r.rev;
      out.push(...(r.item || []));
      at = (r.offset || 0) + (r.item || []).length;
      if (!r.more || !(r.item || []).length)
        break;
    }
    this.tries = 0;
    this.failed = false;
    this.items = out.filter((it) => it.kind !== 'service');
    if (this.also && this.also.menus())
      this.also.pinned();
    if (this.on())
      this.app.shell.render(false);
  }

  render(host, args, entering) {
    this.host = host;
    this.songs = [];
    if (entering && !(globalThis.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches)) {
      this.showing = true;
      clearTimeout(this.showT);
      this.showT = setTimeout(() => {
        this.showing = false;
        if (this.strip) {
          this.strip.inert = false;
          this.strip.classList.remove('intro');
        }
      }, SHOW_MS);
    }
    const strip = el('div', 'qpstrip' + (this.showing ? ' show intro' : ''));
    strip.inert = this.showing;
    const row = el('div', 'qprow');
    const sets = MODULES.map(([section]) => (this.items || []).filter((it) => it.section === section).slice(0, MAX));
    const at = layout(sets.map((x) => x.length));
    MODULES.forEach(([section, name, , empty, text], k) => {
      const m = el('div', 'qpmod');
      place(m, at[k].x, null, at[k].w);
      m.appendChild(el('div', 'qphead f-light36', name));
      const body = el('div', 'qpbody');
      if (sets[k].length)
        sets[k].forEach((it, i) => body.appendChild(this.tile(it, i, section === 'pins' ? at[k].w : 0)));
      else
        body.appendChild(this.empty(empty, this.items ? text : '', section === 'pins'));
      m.appendChild(body);
      row.appendChild(m);
    });
    this.end = at[at.length - 1].x + at[at.length - 1].w;
    this.strip = strip;
    this.band = row;
    strip.appendChild(row);
    host.appendChild(strip);
    this.scroll(this.off);
    strip.addEventListener('wheel', (e) => {
      e.preventDefault();
      const px = (e.deltaY + e.deltaX) * (e.deltaMode === 1 ? 100 / 3 : e.deltaMode === 2 ? host.clientWidth : 1);
      this.acc = Math.sign(px) === Math.sign(this.acc) ? this.acc + px : px;
      if (Math.abs(this.acc) < NOTCH)
        return;
      this.scroll(this.off + Math.sign(this.acc) * STEP);
      this.acc = 0;
    }, { passive: false });
    strip.addEventListener('pointerdown', (e) => {
      if (e.pointerType !== 'touch')
        return;
      let x = e.clientX;
      const move = (ev) => {
        const px = (x - ev.clientX) / zoom();
        if (ev.pointerId !== e.pointerId || Math.abs(px) < NOTCH)
          return;
        this.app.menu.drop();
        this.scroll(this.off + Math.sign(px) * STEP);
        x = ev.clientX;
      };
      const up = (ev) => {
        if (ev.pointerId !== e.pointerId)
          return;
        removeEventListener('pointermove', move);
        removeEventListener('pointerup', up);
        removeEventListener('pointercancel', up);
      };
      addEventListener('pointermove', move);
      addEventListener('pointerup', up);
      addEventListener('pointercancel', up);
    });
    row.addEventListener('focusin', (e) => this.reveal(e.target));
    if (!this.items && !this.failed)
      this.load();
  }

  fit() {
    const h = this.host.clientHeight;
    const k = themes.form() === 'phone' ? Math.min(1, (h - PHONE_BAR - MASK_END) / (TILES_END - HEAD_TOP)) : 1;
    this.band.style.scale = k < 1 ? String(k) : '';
    return k;
  }

  scroll(to) {
    const k = this.fit();
    const max = reach(this.host.clientWidth / k, this.end);
    this.off = Math.max(max ? -STEP : 0, Math.min(max, to));
    this.band.style.translate = -this.off * k + 'px 0';
  }

  reveal(t) {
    const m = t.parentNode && t.parentNode.parentNode;
    if (!m || !t.classList.contains('qtile'))
      return;
    this.strip.scrollLeft = 0;
    const x = parseFloat(m.style.left) + parseFloat(t.style.left);
    const w = parseFloat(t.style.width);
    const seen = this.host.clientWidth / this.fit();
    if (x < this.off)
      this.scroll(x - START);
    else if (x + w > this.off + seen)
      this.scroll(x + w + START - seen);
  }

  grey() {
    for (const [t, it] of this.songs) {
      const off = this.music.off(this.row(it));
      t.classList.toggle('off', off);
      t.onclick = off ? null : () => this.play(it);
    }
  }

  empty(name, text, right) {
    const e = el('div', 'qpempty' + (right ? ' pins' : ''));
    e.appendChild(icon(name));
    if (text)
      e.appendChild(el('div', 't f-z12', text));
    return e;
  }

  tile(it, i, mirror) {
    const size = i === 0 ? BIG : SMALL;
    const t = el('button', 'qtile press' + (i === 0 ? ' big' : ''));
    t.style.animationDelay = i * 0.03 + 's';
    const x = i === 0 ? 0 : BIG + 4 + ((i - 1) % 3) * PITCH;
    place(t, mirror ? mirror - x - size : x, i === 0 ? 0 : Math.floor((i - 1) / 3) * PITCH, size, size);
    const box = el('div', 'art');
    t.appendChild(box);
    if (it.first !== undefined)
      this.music.art.get(it.first, size).then((url) => {
        if (!url || !box.isConnected)
          return;
        const img = el('img');
        img.alt = '';
        img.src = url;
        clear(box).appendChild(img);
        t.classList.add('has');
      });
    t.appendChild(el('span', 'lbl f-caps11', it.name || ''));
    t.onclick = () => this.play(it);
    if (it.kind === 'song') {
      this.songs.push([t, it]);
      if (this.music.off(this.row(it))) {
        t.classList.add('off');
        t.onclick = null;
      }
    }
    t.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', () => this.play(it)],
      ['Add to Now Playing', () => this.music.queue(this.src(it), [this.row(it)])],
      it.section === 'pins' ? ['Unpin from Quickplay', () => this.music.pin(it.kind, it.key, false)]
        : ['Pin to Quickplay', () => this.music.pin(it.kind, it.key, true)],
    ]);
    return t;
  }

  src(it) {
    if (it.kind === 'album')
      return { view: 'albumTracks', parent: it.key };
    if (it.kind === 'artist')
      return { view: 'artistSongs', parent: it.key };
    return { track: [it.first] };
  }

  row(it) {
    return { first: it.first, name: it.name || '', artist: it.artist || '' };
  }

  play(it) {
    const s = this.src(it);
    if (s.track)
      this.music.playTracks(s.track, 0, [this.row(it)]);
    else
      this.music.play(s.view, s.parent, 0);
  }
}
