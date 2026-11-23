import * as L from '../link.js';
import { el, add, clear, place, icon, noart } from './dom.js';

const MAX = 6;
const STEP = 300;
const BIG = 150;
const SMALL = 84;
const PITCH = 88;
const WIDE = BIG + 4 + 2 * PITCH + SMALL;
const MODULES = [
  ['pins', 'pins', 14, 411, 'qp-empty', 'To add something to Quickplay, right-click it and select Pin to Quickplay.'],
  ['newAlbums', 'new', 467, 414, 'qp-empty-new', ''],
  ['history', 'history', 913, 439, 'qp-empty-new', 'Here\'s where you\'ll see things you\'ve played recently'],
];
const BACKOFF = String(L.C.backoffMs).split(',').map(Number);

export function reach(w) {
  const [, , x, mw] = MODULES[MODULES.length - 1];
  return Math.max(STEP, x + mw + MODULES[0][2] - w);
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
    this.music.on('qp', () => this.reload());
    this.music.on('snap', () => this.reload());
    app.on('lost', () => {
      this.items = null;
    });
  }

  on() {
    const c = this.app.shell.cur;
    return !!this.host && !!c && c.page === 'quickplay';
  }

  leave() {
    this.host = null;
  }

  reload() {
    this.items = null;
    if (this.loading)
      this.dirty = true;
    else if (this.on())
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
        if (this.on())
          this.load();
      }
    });
    return this.loading;
  }

  async fetch() {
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
          setTimeout(() => this.reload(), BACKOFF[Math.min(this.tries++, BACKOFF.length - 1)]);
          return;
        }
        this.app.fail('quickplay', e);
        return;
      }
      if (r.waiting) {
        setTimeout(() => this.reload(), BACKOFF[Math.min(this.tries++, BACKOFF.length - 1)]);
        return;
      }
      rev = r.rev;
      out.push(...(r.item || []));
      at = (r.offset || 0) + (r.item || []).length;
      if (!r.more || !(r.item || []).length)
        break;
    }
    this.tries = 0;
    this.items = out.filter((it) => it.kind !== 'service');
    if (this.on())
      this.app.shell.render(false);
  }

  render(host) {
    this.host = host;
    const strip = el('div', 'qpstrip');
    const row = el('div', 'qprow');
    for (const [section, name, x, w, empty, text] of MODULES) {
      const m = el('div', 'qpmod' + (section === 'newAlbums' ? ' raised' : ''));
      const items = (this.items || []).filter((it) => it.section === section).slice(0, MAX);
      place(m, x, null, items.length && section === 'pins' ? WIDE : w);
      m.appendChild(el('div', 'qphead f-light36', name));
      const body = el('div', 'qpbody');
      if (items.length)
        items.forEach((it, i) => body.appendChild(this.tile(it, i, section === 'pins')));
      else
        body.appendChild(this.empty(empty, text, section === 'pins'));
      m.appendChild(body);
      row.appendChild(m);
    }
    strip.appendChild(row);
    host.appendChild(strip);
    let off = 0;
    strip.addEventListener('wheel', (e) => {
      e.preventDefault();
      off = Math.max(-STEP, Math.min(reach(host.clientWidth), off + (e.deltaY + e.deltaX > 0 ? STEP : -STEP)));
      row.style.translate = -off + 'px 0';
    }, { passive: false });
    if (!this.items)
      this.load();
  }

  empty(name, text, right) {
    const e = el('div', 'qpempty' + (right ? ' pins' : ''));
    e.appendChild(icon(name));
    if (text)
      e.appendChild(el('div', 't f-z12', text));
    return e;
  }

  tile(it, i, right) {
    const size = i === 0 ? BIG : SMALL;
    const t = el('button', 'qtile press' + (i === 0 ? ' big' : ''));
    const col = (i - 1) % 3;
    if (i === 0)
      place(t, right ? WIDE - BIG : 0, 0, size, size);
    else
      place(t, right ? (2 - col) * PITCH : BIG + 4 + col * PITCH, Math.floor((i - 1) / 3) * PITCH, size, size);
    const box = noart(el('div', 'art'));
    t.appendChild(box);
    if (it.first !== undefined)
      this.music.art.get(it.first, size).then((url) => {
        if (!url || !box.isConnected)
          return;
        const img = el('img');
        img.alt = '';
        img.src = url;
        clear(box).appendChild(img);
      });
    t.appendChild(el('span', 'lbl', it.name || ''));
    t.onclick = () => this.play(it);
    t.oncontextmenu = (e) => this.app.menu.open(e, [
      ['Play', () => this.play(it)],
      ['Add to Now Playing', () => this.music.queue(this.src(it))],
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

  play(it) {
    const s = this.src(it);
    if (s.track)
      this.music.playTracks(s.track, 0);
    else
      this.music.play(s.view, s.parent, 0);
  }
}
