import * as L from './link.js';
import * as auth from './auth.js';
import * as store from './store.js';
import { Session, LinkError, errWord } from './session.js';
import { BUSY } from './card.js';
import { Lease, KEY as LEASE, RENEW_MS } from './lease.js';
import { Shell } from './ui/shell.js';
import { Transport } from './ui/transport.js';
import { Login } from './ui/login.js';
import * as themes from './ui/themes.js';
import { el, setIcon } from './ui/dom.js';
import { utf8 } from './bytes.js';
import { Music } from './music.js';
import { Stations } from './stations.js';
import { Menu } from './ui/menu.js';
import { Backdrop } from './ui/backdrop.js';
import { Quickplay } from './ui/quickplay.js';
import { Collection } from './ui/collection.js';
import { NowPlaying } from './ui/nowplaying.js';
import { Settings } from './ui/settings.js';
import { Device } from './ui/device.js';
import { Drag } from './ui/drag.js';
import { Player } from './player.js';
import { Eq } from './eq.js';
import { Uploads } from './upload/run.js';
import { setBoard } from './upload/names.js';
import { MiniGauge } from './ui/gauge.js';
import { Mini } from './ui/mini.js';
import { Spectrum } from './ui/spectrum.js';

const BACKOFF = String(L.C.backoffMs).split(',').map(Number);
const NOTE_MS = 10000;
const TITLE = 'funeOS';
const TARGET = 'funeos-web/target';
const SIGN_OUT = 'forgets the sign in on this browser';
const SIGNED_OUT = 'signed out on this browser, ' +
  'to remove it from the device: Settings > connect > WEB UI > BROWSERS > FORGET';
const SHOWN = {
  'bluetooth receiver': 'Bluetooth receiver', 'usb dac': 'USB DAC', 'delete waiting': 'busy', 'index waiting': 'busy',
  'edit waiting': 'busy', 'rename waiting': 'busy', 'card work': 'card busy', 'count changed': 'library changed',
  'another list': 'busy', card: 'card busy', hold: 'card busy', tags: 'saving tags', 'not read': 'file can\'t be read',
  'queue cleared': 'now playing changed', 'a queue jump': 'now playing changed',
  mtp: BUSY.mtp, moves: BUSY.moves, cardfw: BUSY.cardfw,
};
const BYE = {
  'bye shutdown': 'funeOS on the device stopped', 'bye replaced': 'opened in another tab or browser',
  'bye version': 'reload this page',
};

export class App {
  constructor() {
    this.ears = new Map();
    this.main = null;
    this.hello = null;
    this.state = {};
    this.stateAt = 0;
    this.tries = 0;
    this.waiting = 0;
    this.name = auth.label(navigator.userAgent);
    this.target = store.text(TARGET) === 'browser' ? 'browser' : 'device';
    this.flipping = null;
    this.started = false;
    this.shell = new Shell();
    this.transport = new Transport(this);
    this.login = new Login(this);
    this.music = new Music(this);
    this.stations = new Stations(this);
    this.stations.on(() => this.transport.ringView());
    this.menu = new Menu(document.getElementById('frame'));
    this.menu.hides = (t) => this.shell.hides(t);
    this.drag = new Drag(document.getElementById('frame'));
    this.eq = new Eq(this);
    this.player = new Player(this);
    this.uploads = new Uploads(this);
    this.gauge = new MiniGauge(this);
    this.player.on(() => this.transport.update(this.view()));
    this.backdrop = new Backdrop(this);
    this.qp = new Quickplay(this);
    this.shell.addPage('quickplay', this.qp);
    this.shell.addPage('collection', new Collection(this));
    this.device = new Device(this);
    this.shell.addPage('device', this.device);
    this.np = new NowPlaying(this);
    this.shell.addPage('nowplaying', this.np);
    this.shell.addPage('settings', new Settings(this));
    this.mini = new Mini(this);
    this.spectrum = new Spectrum(this);
    this.lease = new Lease({
      store: store.area(),
      now: () => Date.now(),
      later: (fn, ms) => setTimeout(fn, ms),
      stop: (t) => clearTimeout(t),
    });
    this.lease.lost = () => this.elsewhere();
    addEventListener('storage', (e) => this.storage(e));
    addEventListener('pagehide', () => this.lease.release());
    document.addEventListener('visibilitychange', () => this.woke());
    this.links();
    this.search();
    this.bar();
    this.fit();
    this.music.art.on(() => this.reart());
  }

  hidden() {
    return document.hidden && !this.mini.seen();
  }

  woke() {
    if (!this.hidden() && this.waiting === -1)
      this.begin();
  }

  fit() {
    const box = document.getElementById('signin');
    const cut = () => {
      for (const n of box.children)
        n.classList.toggle('cut', n.scrollWidth > n.clientWidth);
    };
    new ResizeObserver(cut).observe(box);
    new MutationObserver(cut).observe(box, { childList: true, subtree: true, characterData: true });
  }

  reart() {
    this.transport.reart();
    if (this.main && this.shell.cur)
      this.shell.render(false);
  }

  bar() {
    const dev = document.getElementById('devicon');
    const pl = document.getElementById('plicon');
    dev.onclick = () => this.shell.go('device');
    pl.onclick = () => this.shell.go('collection', { view: 'playlists' });
    document.getElementById('player').onclick = () => this.flip();
    this.drag.target(dev, { accept: (c) => c.ext, drop: (c) => this.device.dropMusic(c.e.dataTransfer) });
    this.drag.target(pl, { accept: (c) => !!c.drag && c.drag.kind === 'tracks', drop: (c) => this.music.addTo(c.drag.src) });
    this.drag.onExt = (on) => {
      setIcon(dev, on ? 'device-drag' : 'device', this.shell.look);
      dev.classList.toggle('drag', on);
    };
    this.player.on(() => this.who());
    this.who();
  }

  who() {
    const b = document.getElementById('player');
    const to = this.flipping || this.target;
    const name = to === 'browser' ? 'plays in this browser' : 'plays on ' + this.devName;
    const other = to === 'browser' ? this.devName : 'this browser';
    b.hidden = !this.devName;
    b.setAttribute('aria-disabled', this.flipping ? 'true' : 'false');
    if (to === 'browser') {
      b.firstChild.textContent = 'in this browser';
    } else {
      const n = el('span', '', this.devName);
      n.dir = 'auto';
      b.firstChild.replaceChildren('on ', n);
    }
    b.setAttribute('aria-label', name + ', switch to ' + other);
  }

  browser() {
    return this.target === 'browser';
  }

  async move(fn, what, to) {
    if (this.flipping || !this.main)
      return;
    this.flipping = to || this.target;
    this.who();
    this.transport.update(this.view());
    try {
      await fn();
      if (to) {
        this.target = to;
        store.save(TARGET, to);
      }
    } catch (e) {
      if (e.why !== 'a newer play')
        this.fail(what, e);
    } finally {
      this.flipping = null;
      if (this.started && this.state.playing && this.browser())
        this.follow();
      this.started = false;
      this.who();
      this.player.changed();
      this.player.prefetch();
    }
  }

  follow() {
    this.target = 'device';
    this.who();
    this.player.state(this.state);
    this.player.changed();
  }

  flip() {
    const to = this.browser() ? 'device' : 'browser';
    if (to === 'browser')
      this.player.wake();
    return this.move(() => (to === 'browser' ? this.player.toBrowser() : this.player.toDevice()),
      to === 'browser' ? 'play in browser' : 'play on the device', to);
  }

  start() {
    themes.watch();
    this.claim();
  }

  on(name, fn) {
    if (!this.ears.has(name))
      this.ears.set(name, new Set());
    this.ears.get(name).add(fn);
    return () => this.ears.get(name).delete(fn);
  }

  emit(name, ...args) {
    for (const fn of this.ears.get(name) || [])
      fn(...args);
  }

  links() {
    const row = document.getElementById('links');
    const set = el('button', 'set', 'settings');
    set.onclick = () => this.shell.go('settings');
    const out = el('button', '', 'sign out');
    out.title = SIGN_OUT;
    out.onclick = () => this.signOut();
    row.appendChild(set);
    row.appendChild(out);
    this.outBtn = out;
    this.setBtn = set;
    out.hidden = true;
    set.hidden = true;
  }

  search() {
    const form = document.getElementById('search');
    const q = document.getElementById('q');
    const go = form.querySelector('.icon');
    this.shell.onLook((l) => setIcon(go, 'search', l));
    go.onclick = (e) => {
      if (themes.form() !== 'phone' || form.classList.contains('open'))
        return;
      e.preventDefault();
      form.classList.add('open');
      q.focus();
    };
    q.addEventListener('blur', () => {
      if (!q.value)
        form.classList.remove('open');
    });
    form.onsubmit = (e) => {
      e.preventDefault();
      const text = q.value.trim();
      if (!text || !this.main)
        return;
      if (utf8(text).length > L.C.searchMaxBytes) {
        this.fail('search', { why: 'too long' });
        return;
      }
      this.shell.go('collection', { view: 'search', q: text });
    };
  }

  async claim() {
    clearTimeout(this.claimT);
    if (this.lease.held || this.claiming)
      return;
    this.claiming = true;
    const ok = await this.lease.acquire();
    this.claiming = false;
    if (ok) {
      this.begin();
      return;
    }
    this.login.show('tab');
    this.claimT = setTimeout(() => this.claim(), RENEW_MS);
  }

  storage(e) {
    this.lease.changed(e.key, e.newValue);
    if (e.key === LEASE && !this.lease.held && this.lease.free())
      this.claim();
  }

  elsewhere() {
    const m = this.main;
    this.main = null;
    this.mini.close();
    if (m)
      m.close('another tab');
    this.reset();
    this.login.show('tab');
    clearTimeout(this.claimT);
    this.claimT = setTimeout(() => this.claim(), RENEW_MS);
  }

  session() {
    return new Promise((resolve, reject) => {
      const s = new Session('ws://' + location.host + '/link', {
        push: (name, body, fields) => {
          if (s === this.main)
            this.pushed(name, body, fields);
          else if (s.early)
            s.early.push([name, body, fields]);
        },
        close: (why) => {
          if (s === this.main)
            this.lost(why);
        },
        playing: () => s === this.main && (this.mini.seen() || (!!this.player.play && !this.player.audio.paused)),
      });
      s.early = [];
      s.start('web').then((hello) => resolve({ s, hello }), (e) => reject(e));
    });
  }

  async begin() {
    clearTimeout(this.waiting);
    this.waiting = 0;
    if (!this.lease.held)
      return;
    let first;
    try {
      first = await this.session();
    } catch (e) {
      this.retry();
      return;
    }
    this.shell.say('link', '');
    this.hello = first.hello;
    setBoard(this.hello.board);
    let r = null;
    try {
      r = await auth.remembered(this, first);
    } catch (e) {
      this.retry(e.code === L.E.busy && e.why === 'full' ? 'the device has no room for another browser' :
        e.code === L.E.busy ? 'the device is busy: trying again' : e.code ? 'sign in failed' : '');
      return;
    }
    if (r) {
      this.adopt(r);
      return;
    }
    first.s.close('no token');
    this.login.show(auth.firstPage(first.hello));
  }

  retry(why) {
    this.shell.say('link', why || 'open Settings > connect > WEB UI on the device');
    if (this.hidden() && !this.player.resumes()) {
      this.waiting = -1;
      return;
    }
    const ms = BACKOFF[Math.min(this.tries, BACKOFF.length - 1)];
    this.tries++;
    this.waiting = setTimeout(() => this.begin(), ms);
  }

  adopt(r) {
    if (!this.lease.held) {
      r.s.close('another tab');
      return;
    }
    this.main = r.s;
    this.hello = r.hello;
    setBoard(this.hello.board);
    document.getElementById('plicon').hidden = !!r.hello.playlistsOff;
    this.remembered = !!store.read(r.hello.webId);
    this.login.hide();
    if (r.s.closed) {
      this.lost(r.s.why);
      return;
    }
    this.tries = 0;
    this.setName(r.name || '');
    document.getElementById('user').textContent = r.user || '';
    this.outBtn.hidden = false;
    this.setBtn.hidden = false;
    if (!this.shell.cur)
      this.shell.go('quickplay', {}, false);
    else
      this.shell.render(false);
    this.shell.say('store', r.kept === false ? 'browser storage blocked' : '');
    this.emit('authed', r);
    const early = r.s.early || [];
    r.s.early = null;
    for (const [name, body, fields] of early)
      this.pushed(name, body, fields);
  }

  reset(why) {
    this.state = {};
    this.transport.update({});
    this.outBtn.hidden = true;
    this.setBtn.hidden = true;
    document.getElementById('user').textContent = '';
    document.getElementById('dap').textContent = '';
    document.title = TITLE;
    this.devName = '';
    this.who();
    this.emit('lost', why);
  }

  setName(raw) {
    const name = auth.clean(raw);
    if (!name)
      return;
    this.devName = name;
    document.getElementById('dap').textContent = name;
    document.title = name;
    this.who();
  }

  playing(v) {
    const p = this.player;
    return !!v.playing || (this.browser() && p.active() && (!p.play || p.audio.ended));
  }

  view() {
    return this.browser() ? this.player.view() : this.state;
  }

  lost(why) {
    this.main = null;
    this.reset(why);
    if (!this.lease.held)
      return;
    if (this.remembered && why !== 'bye replaced') {
      this.retry();
      return;
    }
    this.login.show(auth.firstPage(this.hello), BYE[why] || 'disconnected from the device');
  }

  signOut() {
    if (this.hello) {
      store.drop(this.hello.webId);
      this.player.forget();
    }
    this.player.clear();
    this.remembered = false;
    this.mini.close();
    const m = this.main;
    this.main = null;
    if (m)
      m.close('sign out');
    this.reset();
    this.login.show('login', '', SIGNED_OUT);
  }

  pushed(name, body, fields) {
    if (name === 'STATE') {
      const was = this.state.playing;
      this.state = body;
      this.stateAt = performance.now();
      if (body.playing && !was && this.flipping)
        this.started = true;
      else if (body.playing && !was && this.browser())
        this.follow();
      this.transport.update(this.view());
    }
    this.emit(name, body, fields);
  }

  request(name, body, opt) {
    if (!this.main)
      return Promise.reject(new LinkError(name, 0, 'not signed in'));
    return this.main.request(name, body, opt);
  }

  push(name, body, plain) {
    return this.main ? this.main.push(name, body, plain) : false;
  }

  fail(what, e) {
    if (!this.main)
      return;
    this.shell.say('fail', what + ': ' + this.why(e));
    clearTimeout(this.failT);
    this.failT = setTimeout(() => this.shell.say('fail', ''), NOTE_MS);
  }

  why(e) {
    return SHOWN[e.why] || errWord(e);
  }

  nowPlaying() {
    const c = this.shell.cur;
    if (this.shell.pages.has('nowplaying') && !(c && c.page === 'nowplaying'))
      this.shell.go('nowplaying');
  }
}
