import { el, add, clear, icon, setIcon, noart } from './dom.js';
import { vlist } from './list.js';
import * as themes from './themes.js';
import * as store from '../store.js';
import { Pages } from '../lib.js';
import { clock } from './transport.js';
import { HEARTS } from '../music.js';
import { artOf, itemKey } from '../art.js';
import { artistsOf } from '../photo.js';

const W = 170;
const H = 250;
const OPEN = { w: 255, h: 375 };
const SMALL = 350;
const IDLE_MS = 5000;
const TICK_MS = 250;
const LINK_MS = 5000;
const ASK_MS = 1000;
const NEXT = 4;
const NEXT_ROW = 9;
const ROW = 15;
const ART = 85;
const NEAR = 2;
const SETTLE_MS = 500;
const PLACE = 'funeos-web/mini';

function words(node, text) {
  if (node.textContent !== text)
    node.textContent = text;
}

function button(cls, label, fn) {
  const b = el('button', cls);
  b.setAttribute('aria-label', label);
  b.onclick = fn;
  return b;
}

function kept(box, fn) {
  const a = box.ownerDocument.activeElement;
  const fk = box.contains(a) ? a.dataset.fk : undefined;
  fn();
  const to = fk !== undefined && [...box.querySelectorAll('[data-fk]')].find((x) => x.dataset.fk === fk);
  if (to)
    to.focus({ preventScroll: true });
}

class View {
  constructor(mini, win, box, own) {
    this.mini = mini;
    this.app = mini.app;
    this.win = win;
    this.box = box;
    this.open = false;
    this.k = 1;
    this.timers = [win.setInterval(() => this.times(), TICK_MS)];
    this.build(own);
    box.appendChild(this.root);
    this.fit();
    this.update();
    this.wake();
  }

  build(own) {
    const t = this.app.transport;
    this.root = el('div', 'mm');
    this.behind = el('div', 'mmphoto');
    this.who = button('mmwho', 'Song list', () => this.show(true));
    this.artist = el('div', 'ar cut');
    this.album = el('div', 'al cut');
    this.art = el('div', 'art');
    add(this.who, this.artist, this.album, this.art);
    this.sk = el('div', 'mmsk');
    this.sk.tabIndex = 0;
    this.sk.setAttribute('role', 'slider');
    this.sk.setAttribute('aria-label', 'Seek');
    this.sk.setAttribute('aria-valuemin', '0');
    this.fill = el('i');
    this.p0 = el('span', 'p0 f-sb7');
    this.p1 = el('span', 'p1 f-sb7');
    add(this.sk, add(el('div', 'bar'), this.fill), this.p0, this.p1);
    this.sk.onkeydown = (e) => t.seekKey(e);
    this.sk.onpointerdown = (e) => this.drag(e);
    this.next = button('mmnext', 'Song list', () => this.show(true));
    this.next.tabIndex = -1;
    this.next.setAttribute('aria-hidden', 'true');
    this.list = el('div', 'mmlist');
    this.back = button('mmback', 'Back', () => this.show(false));
    this.back.appendChild(icon('back-np'));
    this.start = el('div', 'mmstart');
    this.note = el('div', 'mmnote');
    this.note.setAttribute('role', 'status');
    const bar = el('div', 'mmbar');
    this.prev = button('tp press b0', 'Previous');
    this.play = button('tp press b1', 'Play', () => t.send('toggle'));
    this.fwd = button('tp press b2', 'Next');
    this.mute = button('tg b3', 'Mute', () => {
      t.flipMute();
      this.sound();
    });
    this.fav = button('fav b4', 'Favorite', () => {
      if (t.st.track !== undefined)
        this.app.music.toggle(t.st.track, this.app.music.shownHeart(t.st));
    });
    setIcon(this.prev, 'prev', 'dark');
    setIcon(this.fwd, 'next', 'dark');
    this.stops = [t.hold(this.prev, 'prev', -1, this.win), t.hold(this.fwd, 'next', 1, this.win)];
    add(bar, this.prev, this.play, this.fwd, this.mute, this.fav);
    add(this.root, this.behind, this.who, this.sk, this.next, this.list, this.start, this.note, bar, this.back);
    if (own) {
      const b = button('compact', 'Restore', () => this.mini.restore());
      b.title = 'Restore';
      b.appendChild(icon('compact'));
      this.root.appendChild(b);
    }
    for (const n of ['pointermove', 'pointerdown', 'focusin'])
      this.root.addEventListener(n, () => this.wake());
  }

  drop() {
    for (const stop of this.stops)
      stop();
    for (const t of this.timers)
      this.win.clearInterval(t);
    this.win.clearTimeout(this.idleT);
    this.win.clearTimeout(this.photoT);
    this.photoKey = undefined;
    this.root.remove();
  }

  wake() {
    this.root.classList.remove('idle');
    this.win.clearTimeout(this.idleT);
    this.idleT = this.win.setTimeout(() => this.root.classList.add('idle'), IDLE_MS);
  }

  key(e) {
    this.wake();
    if (e.key !== 'Backspace' && e.key !== 'Escape' && !(e.altKey && e.key === 'ArrowLeft'))
      return false;
    e.preventDefault();
    this.show(false);
    return true;
  }

  fit() {
    const w = this.box.clientWidth;
    const h = this.box.clientHeight;
    this.k = Math.min(w / W, h / H) || 1;
    this.root.style.width = w / this.k + 'px';
    this.root.style.height = h / this.k + 'px';
    this.root.style.scale = String(this.k);
    this.most = NEXT + Math.max(0, Math.floor((h / this.k - H) / NEXT_ROW));
    const px = this.app.music.art.want(ART * this.k);
    if (px !== this.px) {
      this.px = px;
      this.recover();
    }
    this.songs();
    if (this.rows)
      this.fillList();
  }

  playing() {
    return this.app.playing(this.app.transport.st);
  }

  slot() {
    const at = this.app.browser() ? this.app.player.at : this.phone() ? undefined : (this.app.state || {}).slot;
    return at === undefined || at < 0 ? undefined : at;
  }

  stamp() {
    return this.app.browser() ? this.app.player.queue.map((r) => r.first).join() : '';
  }

  title(i) {
    if (this.app.browser()) {
      const r = this.app.player.queue[i];
      return r ? r.name || '' : '';
    }
    const n = this.app.np.size();
    if (n && i >= n)
      return '';
    const it = this.app.np.need(i);
    return it ? it.title || '' : '';
  }

  update() {
    const t = this.app.transport;
    const s = t.st;
    const has = !!s.title || s.track !== undefined;
    const was = this.root.dataset.view;
    const view = !this.app.main ? 'off' : this.app.flipping && was && was !== 'off' ? (was === 'list' ? 'play' : was) :
      !has || !this.playing() ? 'start' : 'play';
    if (view === 'off' || view === 'start')
      this.open = false;
    this.root.dataset.view = this.open ? 'list' : view;
    this.root.classList.toggle('loaded', has);
    words(this.artist, s.artist || '');
    words(this.album, s.album || '');
    this.artist.dir = this.album.dir = 'auto';
    for (const b of [this.prev, this.play, this.fwd])
      b.disabled = !!this.app.flipping;
    const face = this.playing() ? 'pause' : 'play';
    if (this.face !== face) {
      this.face = face;
      setIcon(this.play, face, 'dark');
      this.play.setAttribute('aria-label', face === 'pause' ? 'Pause' : 'Play');
    }
    this.sound();
    this.heart();
    this.cover();
    this.photo();
    this.times();
    this.songs();
    if (this.root.dataset.view === 'start' && (was !== 'start' || this.had !== has || this.pinWeb !== this.app.browser()))
      this.menu();
    this.had = has;
    if (!this.open)
      this.rows = null;
    else if (!this.rows)
      this.fillList();
    else if (this.seenSlot !== this.slot() || this.seenWeb !== this.app.browser() || this.seenRows !== this.stamp())
      this.fillList();
  }

  sound() {
    const on = this.app.transport.muted();
    this.mute.classList.toggle('on', on);
    this.mute.hidden = this.app.transport.st.volumePct === undefined;
    if (this.muted === on)
      return;
    this.muted = on;
    setIcon(this.mute, on ? 'mute-on' : 'mute-off');
  }

  heart() {
    const s = this.app.transport.st;
    const h = this.app.music.shownHeart(s);
    this.fav.hidden = s.track === undefined || s.source === 'phone' || !!s.book;
    if (this.loved === h)
      return;
    this.loved = h;
    setIcon(this.fav, h === 'disliked' ? 'heart-broken' : 'heart');
    this.fav.classList.toggle('on', h !== 'none');
    this.fav.setAttribute('aria-label', HEARTS[h].act);
  }

  cover() {
    const s = this.app.transport.st;
    const key = String(itemKey(s));
    if (key === this.artKey)
      return;
    this.artKey = key;
    noart(this.art);
    this.app.music.art.get(artOf(s), ART * this.k).then((url) => {
      if (!url || this.artKey !== key)
        return;
      const img = el('img');
      img.alt = '';
      img.src = url;
      clear(this.art).appendChild(img);
    });
  }

  photo() {
    const s = this.app.transport.st;
    const key = themes.slides() ? artistsOf(s)[0] || '' : '';
    const song = itemKey(s);
    if (key === this.photoKey && (!this.photoMiss || song === this.photoSong))
      return;
    const was = this.photoKey;
    this.photoKey = key;
    this.photoSong = song;
    this.photoMiss = false;
    clear(this.behind);
    this.win.clearTimeout(this.photoT);
    if (key)
      this.photoT = this.win.setTimeout(() => this.ask(key), was ? ASK_MS : 0);
  }

  async ask(key) {
    const p = await this.app.music.photos.get(key);
    if (this.photoKey !== key)
      return;
    this.photoMiss = !p;
    if (!p)
      return;
    const img = el('img');
    img.alt = '';
    img.src = p.url;
    clear(this.behind).appendChild(img);
  }

  recover() {
    this.artKey = undefined;
    this.cover();
  }

  times() {
    const sh = this.app.shell;
    const off = this.root.dataset.view === 'off';
    const told = off ? sh.lines.get('link') || (sh.overlay.classList.contains('on') ? 'not signed in' : '') :
      sh.lines.get('fail') || sh.lines.get('player') || '';
    words(this.note, told);
    this.root.classList.toggle('told', !off && !!told);
    if (off)
      return;
    const t = this.app.transport;
    const d = t.st.durationMs || 0;
    const p = this.at === undefined ? t.position() : this.at * d;
    words(this.p0, clock(p));
    words(this.p1, d ? '-' + clock(Math.max(0, d - p)) : '');
    this.fill.style.width = (d ? Math.min(1, p / d) * 100 : 0) + '%';
    this.sk.setAttribute('aria-valuemax', String(Math.round(d / 1000)));
    this.sk.setAttribute('aria-valuenow', String(Math.round(Math.min(p, d) / 1000)));
    this.sk.setAttribute('aria-valuetext', clock(p));
  }

  drag(e) {
    const t = this.app.transport;
    if (e.button !== 0 || !t.st.durationMs)
      return;
    const key = itemKey(t.st);
    const r = this.sk.getBoundingClientRect();
    const move = (ev) => {
      this.at = Math.max(0, Math.min(1, (ev.clientX - r.left) / r.width));
      this.times();
    };
    const end = (ev) => {
      this.sk.onpointermove = this.sk.onpointerup = this.sk.onpointercancel = null;
      this.sk.classList.remove('drag');
      const at = this.at;
      this.at = undefined;
      if (ev.type === 'pointerup' && itemKey(t.st) === key)
        t.send('seek', { seekMs: Math.round(at * (t.st.durationMs || 0)) });
      this.times();
    };
    this.sk.setPointerCapture(e.pointerId);
    this.sk.classList.add('drag');
    this.sk.onpointermove = move;
    this.sk.onpointerup = end;
    this.sk.onpointercancel = end;
    move(e);
  }

  songs() {
    if (this.root.dataset.view !== 'play')
      return;
    const at = this.slot();
    const names = [this.app.transport.st.title || ''];
    for (let i = 1; i < this.most; i++)
      names.push(at === undefined ? '' : this.title(at + i));
    const sig = names.join('\n');
    if (sig === this.names)
      return;
    this.names = sig;
    this.who.setAttribute('aria-label', [names[0], this.app.transport.st.artist].filter(Boolean).join(', ') + ': song list');
    clear(this.next);
    names.forEach((n, i) => {
      const l = el('div', i ? 'one cut' : 'now cut f-sb10', n);
      l.dir = 'auto';
      this.next.appendChild(l);
    });
  }

  phone() {
    return !this.app.browser() && (this.app.state || {}).source === 'phone';
  }

  show(on) {
    if (this.open === on || (on && this.phone()))
      return;
    this.open = on;
    this.update();
    (on ? this.back : this.who).focus();
  }

  fillList() {
    const focus = this.list.contains(this.list.ownerDocument.activeElement);
    clear(this.list);
    this.seenRows = this.stamp();
    this.seenSlot = this.slot();
    this.seenWeb = this.app.browser();
    const h = this.list.clientHeight;
    this.rows = vlist(this.list, { x: 0, y: 0, w: this.list.clientWidth, h, pitch: ROW, row: (i) => this.row(i) });
    this.count();
    if (this.seenSlot !== undefined)
      this.rows.scrollTop = Math.max(0, this.seenSlot * ROW + ROW / 2 - h / 2);
    if (!focus)
      return;
    this.rows.repaint();
    (this.list.querySelector('.cur') || this.back).focus();
  }

  count() {
    kept(this.list, () => this.rows.resize(this.app.np.size()));
  }

  row(i) {
    const b = el('button', 'mmrow cut' + (i === this.seenSlot ? ' cur' : ''), this.title(i));
    b.dir = 'auto';
    b.dataset.fk = i;
    const p = this.app.player;
    if (this.app.browser() && p.blocked(p.queue[i])) {
      b.classList.add('off');
      b.disabled = true;
    }
    b.onclick = () => this.app.np.playAt(i);
    return b;
  }

  queued() {
    this.songs();
    if (this.rows)
      this.count();
  }

  menu() {
    kept(this.start, () => this.fillStart());
  }

  fillStart() {
    clear(this.start);
    this.pinWeb = this.app.browser();
    const s = this.app.transport.st;
    if (s.title || s.track !== undefined)
      this.act('Resume Playing', () => this.app.transport.send('toggle'));
    this.act('Play All Music Shuffled', () => this.shuffle());
    add(this.start, el('div', 'line'), el('div', 'head', 'pins'));
    const qp = this.app.qp;
    if (!qp.items) {
      qp.load();
      return;
    }
    const pins = qp.items.filter((it) => it.section === 'pins');
    if (!pins.length)
      this.start.appendChild(el('div', 'none', 'No pins'));
    for (const it of pins) {
      const b = el('button', 'pin');
      b.dataset.fk = it.kind + ' ' + it.name;
      for (const [cls, text] of [['cut', it.name], ['by cut', it.kind === 'artist' ? '' : it.artist]])
        if (text) {
          const l = el('div', cls, text);
          l.dir = 'auto';
          b.appendChild(l);
        }
      b.disabled = it.kind === 'song' && this.app.music.off(qp.row(it));
      b.onclick = () => qp.play(it);
      this.start.appendChild(b);
    }
  }

  act(text, fn) {
    const b = el('button', 'act', text);
    b.dataset.fk = text;
    b.onclick = fn;
    this.start.appendChild(b);
  }

  async shuffle() {
    const music = this.app.music;
    if (!this.app.browser()) {
      music.device('play on the device', 'ACTION', { cmd: 'shuffleLibrary' });
      return;
    }
    if (music.held('play'))
      return;
    this.app.player.wake();
    const p = new Pages(this.app, 'songs').pin();
    await p.range(0, 1);
    const n = p.total || 0;
    p.drop();
    this.app.player.cmd('shuffle', { on: true });
    music.play('songs', '', Math.floor(Math.random() * n));
  }
}

export class Mini {
  constructor(app) {
    this.app = app;
    this.win = null;
    this.view = null;
    this.page = null;
    this.btn = document.getElementById('compact');
    this.btn.appendChild(icon('compact'));
    this.btn.hidden = !!globalThis.matchMedia && matchMedia('(any-pointer: coarse)').matches && !matchMedia('(any-pointer: fine)').matches;
    this.btn.onclick = () => this.open();
    app.np.also = this;
    app.qp.also = this;
    themes.onSlides(() => this.each((v) => v.photo()));
    app.on('lost', () => this.each((v) => {
      v.photoKey = undefined;
    }));
    globalThis.funeosMini = (w) => this.attach(w);
    addEventListener('pagehide', () => this.close());
    addEventListener('resize', () => this.check());
    addEventListener('focusout', () => setTimeout(() => this.check()));
    themes.onScale(() => this.check());
    new MutationObserver(() => this.check()).observe(app.shell.overlay, { attributes: true, attributeFilter: ['class'] });
    addEventListener('keydown', (e) => {
      if (this.page && this.page.key(e))
        e.stopPropagation();
    }, true);
    app.music.on('favs', () => this.each((v) => v.heart()));
    app.music.art.on(() => this.each((v) => v.recover()));
    this.check();
  }

  each(fn) {
    for (const v of [this.view, this.page])
      if (v)
        fn(v);
  }

  on() {
    return !!this.app.main && (!!this.view || !!this.page);
  }

  menus() {
    return this.on() && [this.view, this.page].some((v) => v && v.root.dataset.view === 'start');
  }

  seen() {
    return !!this.view && !this.win.closed && this.win.document.visibilityState === 'visible';
  }

  update() {
    if (this.view && this.win.closed)
      this.gone(this.view);
    if (this.view)
      this.win.document.title = this.app.devName || 'funeOS';
    this.each((v) => v.update());
  }

  queued() {
    this.each((v) => v.queued());
  }

  pinned() {
    this.each((v) => {
      if (v.root.dataset.view === 'start')
        v.menu();
    });
  }

  busy() {
    const a = document.activeElement;
    return this.app.shell.overlay.classList.contains('on') || (!this.page && !!a && a.matches('input, textarea'));
  }

  check() {
    const z = (Number(document.documentElement.getAttribute('data-scale')) || 100) / 100;
    const want = innerWidth / z <= SMALL && innerHeight / z <= SMALL && !this.busy();
    document.getElementById('scaler').inert = want;
    if (want !== document.body.classList.contains('small')) {
      document.body.classList.toggle('small', want);
      this.app.backdrop.clips.look();
    }
    if (!want) {
      if (this.page) {
        this.page.drop();
        this.page.box.remove();
        this.page = null;
        const o = this.app.shell.overlay;
        const at = o.classList.contains('on') && (o.querySelector('input') || o.querySelector('.dlg'));
        if (at)
          at.focus();
      }
      return;
    }
    if (this.page) {
      this.page.fit();
      return;
    }
    const box = el('div', 'mmbox');
    document.body.appendChild(box);
    this.page = new View(this, window, box, false);
  }

  open() {
    if (this.view && !this.win.closed) {
      this.win.focus();
      return;
    }
    const at = this.place();
    const o = [['width', at.w], ['height', at.h], ['left', at.x], ['top', at.y]]
      .filter(([, v]) => Number.isFinite(v)).map(([k, v]) => k + '=' + Math.round(v));
    this.win = window.open('mini.html', 'funeos-mini', 'popup,' + o.join(','));
    if (!this.win)
      this.app.fail('mini player', { why: 'the browser blocked the window' });
  }

  place() {
    let at = null;
    try {
      at = JSON.parse(store.text(PLACE));
    } catch (e) {
      at = null;
    }
    return at && at.w > 0 && at.h > 0 ? at : Object.assign({}, OPEN);
  }

  attach(w) {
    if (this.view)
      this.view.drop();
    this.win = w;
    const box = w.document.createElement('div');
    box.className = 'mmbox';
    w.document.body.appendChild(box);
    this.view = new View(this, w, box, true);
    const v = this.view;
    this.asked = this.place();
    this.got = null;
    v.timers.push(w.setTimeout(() => {
      this.got = { w: w.innerWidth, h: w.innerHeight };
    }, SETTLE_MS), w.setInterval(() => {
      this.keep();
      if (this.seen() && this.app.main)
        this.app.main.tick();
    }, LINK_MS));
    w.addEventListener('resize', () => v.fit());
    w.addEventListener('keydown', (e) => v.key(e));
    w.addEventListener('pagehide', () => this.gone(v));
    w.document.addEventListener('visibilitychange', () => this.app.woke());
    this.update();
    this.app.woke();
  }

  keep() {
    const w = this.win;
    const at = this.asked;
    const got = this.got;
    if (!w.innerWidth || w.document.visibilityState !== 'visible')
      return;
    const size = (k, is) => (!got || !got[k] || Math.abs(is - got[k]) <= NEAR ? at[k] : Math.round(is * at[k] / got[k]));
    store.save(PLACE, JSON.stringify({ x: w.screenX, y: w.screenY, w: size('w', w.innerWidth), h: size('h', w.innerHeight) }));
  }

  gone(v) {
    if (this.view !== v)
      return;
    if (!this.win.closed)
      this.keep();
    v.drop();
    this.view = null;
  }

  close() {
    const w = this.win;
    if (this.view)
      this.gone(this.view);
    this.win = null;
    if (w && !w.closed)
      w.close();
  }

  restore() {
    this.close();
    window.focus();
  }
}
