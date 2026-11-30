import * as L from './link.js';
import * as codec from './codec.js';
import { hex } from './bytes.js';
import { Pages } from './lib.js';
import { biquad } from './eq.js';

const SAMPLE_MS = L.C.webSampleMs;
const MAX = L.C.playMaxTracks;
const RESTART_MS = 3000;
const GAIN_MB = 5100;
const SEEK_MS = 500;
const CUE_MS = 300;
const LIBRARY = ':library';
const PICK = ':through';
export const SLEEPS = [15, 30, 45, 60, 90];

function mix(a, from) {
  for (let i = a.length - 1; i > from; i--) {
    const j = from + Math.floor(Math.random() * (i - from + 1));
    [a[i], a[j]] = [a[j], a[i]];
  }
  return a;
}

function origin(view, parent) {
  if (view === 'songs' && !parent)
    return LIBRARY;
  if (view === 'playlists' && parent)
    return parent;
  return view === 'favorites' ? 'favorites' : '';
}

function revOf(app) {
  const s = app.state || {};
  return s.snapRev + ' ' + s.libRev;
}

function setting(text, key) {
  const m = new RegExp('^' + key + '=(.*)$', 'm').exec(text || '');
  return m ? m[1] : 'off';
}

export class Player {
  constructor(app) {
    this.app = app;
    this.queue = [];
    this.at = -1;
    this.shuffle = false;
    this.repeat = 'off';
    this.made = 0;
    this.fails = 0;
    this.skipT = 0;
    this.seekT = 0;
    this.cueT = 0;
    this.play = null;
    this.ears = new Set();
    this.sleepT = 0;
    this.sleep = null;
    this.sentAt = 0;
    this.pre = null;
    this.fetching = false;
    this.refetch = false;
    this.asking = null;
    this.waitPre = false;
    this.waitLead = false;
    this.idle = false;
    this.cut = false;
    this.unplayable = new Set();
    this.ctx = null;
    this.gain = null;
    this.wired = null;
    this.nodes = [];
    this.rg = 'off';
    this.mode = 'off';
    this.thru = null;
    this.thruKey = null;
    this.thruStale = null;
    this.waitThru = false;
    this.audio = this.make();
    this.spare = this.make();
    app.on('STATE', (s) => this.state(s));
    app.on('SETTINGS', (b) => {
      this.rg = setting(b.text, 'replaygain');
      const mode = setting(b.text, 'playThrough');
      if (mode !== this.mode)
        this.thruKey = null;
      this.mode = mode;
      this.regain();
      this.through();
    });
    app.eq.on(() => this.wire());
    app.on('lost', () => {
      this.unplayable.clear();
      this.stop('lost');
    });
    addEventListener('pagehide', () => this.stop('page left'));
  }

  make() {
    const a = new Audio();
    a.preload = 'auto';
    const mine = (fn) => () => {
      if (a === this.audio)
        fn();
    };
    a.addEventListener('pause', mine(() => {
      this.sample(!!this.seekT);
      this.changed();
    }));
    a.addEventListener('play', mine(() => {
      this.idle = false;
      this.changed();
      this.through();
    }));
    a.addEventListener('durationchange', mine(() => {
      if (this.play && !this.play.dur)
        this.changed();
    }));
    a.addEventListener('playing', mine(() => {
      if (!this.seekT)
        this.sample(false);
    }));
    a.addEventListener('seeked', mine(() => {
      if (!this.seekT)
        this.sample(true);
    }));
    a.addEventListener('ended', mine(() => this.ended()));
    a.addEventListener('timeupdate', mine(() => this.time()));
    const led = () => {
      if (this.waitLead && this.lead()) {
        this.waitLead = false;
        this.prefetch();
      }
    };
    a.addEventListener('progress', mine(() => {
      this.idle = false;
    }));
    a.addEventListener('suspend', mine(() => {
      this.idle = true;
      led();
    }));
    a.addEventListener('canplaythrough', mine(led));
    a.addEventListener('error', () => {
      if (a === this.audio)
        this.broke();
      else if (a === this.spare && this.pre)
        this.pre.dead = true;
    });
    return a;
  }

  on(fn) {
    this.ears.add(fn);
    return () => this.ears.delete(fn);
  }

  changed() {
    for (const fn of this.ears)
      fn();
  }

  active() {
    return !!this.play || !!this.asking || !!this.skipT || this.waitThru;
  }

  row() {
    return this.queue[this.at] || null;
  }

  blocked(r) {
    return !!r && (r.off || this.unplayable.has(r.first) || codec.blocked(r.codec, this.audio));
  }

  async playView(view, parent, start) {
    this.wake();
    const at = Math.max(0, start || 0);
    const p = new Pages(this.app, view, parent);
    await p.range(at, at + 1);
    const from = p.total === null ? at : Math.max(0, Math.min(at, p.total - MAX));
    const rows = await p.range(from, from + MAX);
    p.drop();
    if (p.error || p.stale) {
      this.app.fail('play in browser', p.error || { why: 'the library changed' });
      return;
    }
    const list = this.numbered(rows, from, MAX);
    if (!list.length) {
      this.app.fail('play in browser', { why: 'nothing to play' });
      return;
    }
    this.playRows(list, Math.max(0, list.findIndex((r) => r.lib === at)), origin(view, parent));
  }

  numbered(rows, from, n) {
    const out = [];
    for (let k = from; k < Math.min(rows.length, from + n); k++)
      if (rows[k])
        out.push(Object.assign({}, rows[k], { lib: k }));
    return out;
  }

  fresh(rows, from) {
    return rows.map((r) => Object.assign({}, r, { n: this.made++, origin: from || '' }));
  }

  playRows(rows, start, from) {
    this.dropThru();
    const list = this.fresh(rows, from);
    let i = start || 0;
    if (this.shuffle && i < list.length) {
      list.unshift(...list.splice(i, 1));
      mix(list, 1);
      i = 0;
    }
    this.queue = list;
    this.fails = 0;
    this.go(i);
  }

  async addView(view, parent) {
    if (this.queue.length >= MAX) {
      this.app.fail('add to now playing', { why: 'the browser queue is full' });
      return;
    }
    const p = new Pages(this.app, view, parent);
    const rows = await p.range(0, MAX - this.queue.length);
    p.drop();
    if (p.error || p.stale) {
      this.app.fail('add to now playing', p.error || { why: 'the library changed' });
      return;
    }
    this.add(this.numbered(rows, 0, MAX), origin(view, parent));
  }

  add(rows, from) {
    const room = Math.max(0, MAX - this.queue.length);
    const list = this.fresh(rows.slice(0, room), from);
    if (!this.shuffle)
      this.queue.push(...list);
    else if (!this.queue.length)
      this.queue = mix(list, 0);
    else
      for (const r of list)
        this.queue.splice(this.at + 1 + Math.floor(Math.random() * (this.queue.length - this.at)), 0, r);
    this.prefetch();
    this.changed();
  }

  playNext(rows, from) {
    const room = Math.max(0, MAX - this.queue.length);
    if (!room) {
      this.app.fail('play next', { why: 'the browser queue is full' });
      return;
    }
    const list = this.fresh(rows.slice(0, room), from);
    const r = this.row();
    const plain = this.queue.slice().sort((a, b) => a.n - b.n);
    plain.splice(r ? plain.indexOf(r) + 1 : 0, 0, ...list);
    plain.forEach((x, k) => {
      x.n = k;
    });
    this.made = Math.max(this.made, plain.length);
    this.queue.splice(this.at + 1, 0, ...list);
    this.prefetch();
    this.changed();
  }

  clear() {
    this.queue = [];
    this.at = -1;
    this.fails = 0;
    this.waitPre = false;
    if (this.cut) {
      this.cut = false;
      this.app.shell.say('player', '');
    }
    this.stop();
  }

  async ask(r) {
    for (;;) {
      const rev = (this.app.state || {}).snapRev;
      try {
        return await this.app.request('WEB_PLAY', { track: r.first, snapRev: rev });
      } catch (e) {
        if (e.code !== L.E.staleRev || (this.app.state || {}).snapRev === rev)
          throw e;
      }
    }
  }

  url(rep) {
    const begin = rep.beginMs || 0;
    const end = rep.endMs || 0;
    return '/s/' + hex(rep.stream) + (begin || end ? '#t=' + begin / 1000 + (end ? ',' + end / 1000 : '') : '');
  }

  blank(a) {
    a.pause();
    a.removeAttribute('src');
    a.load();
  }

  dropPre() {
    if (this.pre) {
      this.app.push('WEB_PLAY_END', { playId: this.pre.rep.playId });
      this.pre = null;
      this.blank(this.spare);
    }
  }

  step(i, d) {
    const n = this.queue.length;
    for (let k = 1; k <= n; k++) {
      let j = i + d * k;
      if (j < 0 || j >= n) {
        if (this.repeat !== 'all')
          return -1;
        j = (j % n + n) % n;
      }
      if (!this.blocked(this.queue[j]))
        return j;
    }
    return -1;
  }

  wanted() {
    const j = this.play && this.sleep !== 'track' ? this.step(this.at, 1) : -1;
    return j < 0 ? null : this.queue[j];
  }

  async prefetch() {
    this.through();
    if (this.fetching) {
      this.refetch = true;
      return;
    }
    this.fetching = true;
    try {
      do {
        this.refetch = false;
        await this.fetchNext();
      } while (this.refetch);
    } finally {
      this.fetching = false;
    }
  }

  lead() {
    const a = this.audio;
    if (!this.play)
      return false;
    if (this.idle && a.readyState === a.HAVE_ENOUGH_DATA)
      return true;
    const b = a.buffered;
    for (let i = 0; i < b.length; i++)
      if (b.start(i) <= a.currentTime && a.currentTime <= b.end(i))
        return b.end(i) >= a.duration;
    return false;
  }

  async fetchNext() {
    const row = this.wanted();
    if (this.pre && this.pre.row === row && !this.pre.dead)
      return;
    this.dropPre();
    this.waitLead = !!row && !this.lead();
    if (!row || this.waitLead)
      return;
    let rep;
    try {
      rep = await this.ask(row);
    } catch (e) {
      if (this.transient(e))
        this.waitPre = true;
      return;
    }
    const late = this.wanted() !== row || !!this.pre;
    if (late || !this.lead()) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      this.waitLead = !late;
      return;
    }
    this.pre = { row, rep };
    this.spare.src = this.url(rep);
  }

  move(i, j) {
    const n = this.queue.length;
    if (i === j || i < 0 || j < 0 || i >= n || j >= n)
      return;
    const [r] = this.queue.splice(i, 1);
    this.queue.splice(j, 0, r);
    if (this.at === i)
      this.at = j;
    else if (i < this.at && j >= this.at)
      this.at--;
    else if (i > this.at && j <= this.at)
      this.at++;
    if (!this.shuffle)
      this.queue.forEach((x, k) => {
        x.n = k;
      });
    this.prefetch();
    this.changed();
  }

  remove(i) {
    if (i < 0 || i >= this.queue.length)
      return;
    const was = i === this.at;
    this.queue.splice(i, 1);
    if (i < this.at)
      this.at--;
    if (was && this.play) {
      this.at = i - 1;
      this.advance();
      return;
    }
    if (was)
      this.at = i < this.queue.length ? i : -1;
    this.prefetch();
    this.changed();
  }

  transient(e) {
    return e.code === L.E.busy;
  }

  busy(e) {
    if (e.why === 'playing')
      return 'playing on the device';
    if (e.why === 'receiver')
      return 'the device is busy as a receiver or USB DAC';
    return 'the device is busy' + (e.why ? ' (' + e.why + ')' : '');
  }

  async go(i) {
    this.wake();
    this.end();
    this.unskip();
    this.waitThru = false;
    this.cut = false;
    this.idle = false;
    while (i < this.queue.length && this.blocked(this.queue[i]))
      i++;
    if (i >= this.queue.length) {
      this.at = -1;
      this.asking = null;
      this.dropPre();
      this.changed();
      return;
    }
    this.at = i;
    const r = this.queue[i];
    const pre = this.pre && this.pre.row === r && !this.pre.dead ? this.pre : null;
    if (pre)
      this.pre = null;
    else
      this.dropPre();
    let rep;
    this.asking = r;
    this.changed();
    try {
      rep = pre ? pre.rep : await this.ask(r);
    } catch (e) {
      if (this.row() !== r || this.asking !== r)
        return;
      this.asking = null;
      if (e.code === L.E.badValue || e.code === L.E.notFound) {
        this.app.fail('play in browser', e);
        r.off = true;
        r.why = e.code === L.E.badValue ? 'not playable here' : e.why || 'refused';
        this.advance();
        return;
      }
      if (!this.transient(e))
        this.app.fail('play in browser', e);
      else if (e.why !== 'a newer play')
        this.app.shell.say('player', this.busy(e));
      this.changed();
      return;
    }
    if (this.row() !== r || this.play || this.asking !== r) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre)
        this.blank(this.spare);
      return;
    }
    this.asking = null;
    if (this.audio.canPlayType(rep.mime || '') === '') {
      r.off = true;
      r.why = 'not playable here';
      this.unplayable.add(r.first);
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre)
        this.blank(this.spare);
      this.advance();
      return;
    }
    const begin = rep.beginMs || 0;
    const end = rep.endMs || 0;
    this.play = { id: rep.playId, begin, end, dur: rep.durationMs || 0, mime: rep.mime, gainTrack: rep.gainTrack || 0,
      gainAlbum: rep.gainAlbum || 0 };
    this.regain();
    this.sentAt = 0;
    if (pre) {
      const old = this.audio;
      this.audio = this.spare;
      this.spare = old;
      this.audio.volume = old.volume;
    } else {
      this.audio.src = this.url(rep);
    }
    this.audio.play().then(() => {
      this.fails = 0;
      if (begin && this.audio.currentTime * 1000 < begin - 500)
        this.audio.currentTime = begin / 1000;
    }, (e) => this.refused(e));
    this.changed();
    this.prefetch();
  }

  position() {
    if (!this.play)
      return 0;
    return Math.max(0, Math.round(this.audio.currentTime * 1000) - this.play.begin);
  }

  duration() {
    if (!this.play)
      return 0;
    if (this.play.dur)
      return this.play.dur;
    const d = this.audio.duration;
    return Number.isFinite(d) ? Math.round(d * 1000) - this.play.begin : 0;
  }

  sample(seek) {
    if (!this.play)
      return;
    this.sentAt = Date.now();
    this.app.push('WEB_PLAYED', { playId: this.play.id, positionMs: this.position(), playing: !this.audio.paused, seek: !!seek });
  }

  refused(e) {
    if (this.audio.error)
      this.broke();
    else if (e && e.name === 'NotAllowedError')
      this.app.fail('play in browser', { why: 'press play to start' });
    this.changed();
  }

  time() {
    if (this.play && this.play.end) {
      const left = this.play.end - this.audio.currentTime * 1000;
      if (left <= 1) {
        this.audio.pause();
        this.ended();
        return;
      }
      if (left < CUE_MS && !this.cueT && !this.audio.paused)
        this.cueT = setTimeout(() => {
          this.cueT = 0;
          this.time();
        }, left);
    }
    if (this.play && !this.seekT && Date.now() - this.sentAt >= SAMPLE_MS)
      this.sample(false);
  }

  ended() {
    if (!this.play)
      return;
    this.sample(false);
    if (this.sleep === 'track') {
      this.stop('sleep');
      this.setSleep(null);
      return;
    }
    this.fails = 0;
    if (this.thru && this.step(this.at, 1) < 0) {
      this.end();
      this.waitThru = true;
      this.changed();
      return;
    }
    if (this.pre && this.pre.dead) {
      this.end();
      this.later();
      this.changed();
      return;
    }
    this.advance();
  }

  later() {
    this.skipT = setTimeout(() => {
      this.skipT = 0;
      if ((this.app.state || {}).playing) {
        this.changed();
      } else if (this.thru && this.step(this.at, 1) < 0) {
        this.waitThru = true;
        this.changed();
      } else {
        this.advance();
      }
    }, L.C.pushGateMs);
  }

  advance() {
    const j = this.step(this.at, 1);
    this.go(j < 0 ? this.queue.length : j);
  }

  broke() {
    if (!this.play)
      return;
    const e = this.audio.error;
    const bad = !!e && (e.code === MediaError.MEDIA_ERR_DECODE || e.code === MediaError.MEDIA_ERR_SRC_NOT_SUPPORTED);
    this.end();
    if (bad && ++this.fails < this.queue.length) {
      this.app.fail('play in browser', { why: 'not playable here' });
      this.later();
      this.changed();
      return;
    }
    this.dropPre();
    this.cut = true;
    this.app.shell.say('player', 'the stream ended');
    this.changed();
  }

  unskip() {
    clearTimeout(this.skipT);
    this.skipT = 0;
  }

  end() {
    if (this.play) {
      this.app.push('WEB_PLAY_END', { playId: this.play.id });
      this.play = null;
    }
    clearTimeout(this.seekT);
    clearTimeout(this.cueT);
    this.seekT = 0;
    this.cueT = 0;
    this.blank(this.audio);
  }

  stop() {
    this.end();
    this.unskip();
    this.dropThru();
    this.asking = null;
    this.dropPre();
    this.changed();
  }

  seekStart() {
    if (!this.play)
      return;
    this.sample(false);
    this.audio.currentTime = this.play.begin / 1000;
  }

  cmd(name, extra) {
    if (name === 'toggle') {
      if (!this.play)
        return;
      this.wake();
      if (this.audio.paused)
        this.audio.play().catch((e) => this.refused(e));
      else
        this.audio.pause();
    } else if (name === 'next') {
      const j = this.step(this.at, 1);
      if (j >= 0)
        this.go(j);
    } else if (name === 'prev') {
      const j = this.position() >= RESTART_MS ? -1 : this.step(this.at, -1);
      if (j >= 0)
        this.go(j);
      else
        this.seekStart();
    } else if (name === 'seek') {
      if (this.play) {
        if (!this.seekT)
          this.sample(false);
        clearTimeout(this.seekT);
        this.seekT = setTimeout(() => {
          this.seekT = 0;
          this.sample(true);
        }, SEEK_MS);
        this.audio.currentTime = (this.play.begin + extra.seekMs) / 1000;
      }
      return;
    } else if (name === 'shuffle') {
      this.setShuffle(!!extra.on);
      return;
    } else if (name === 'repeat') {
      this.setRepeat(extra.repeat);
      return;
    }
    this.changed();
  }

  setShuffle(on) {
    if (on === this.shuffle)
      return;
    this.shuffle = on;
    const r = this.row();
    if (on) {
      const rest = this.queue.filter((x) => x !== r).sort((a, b) => a.n - b.n);
      this.queue = r ? [r, ...mix(rest, 0)] : mix(rest, 0);
    } else {
      this.queue.sort((a, b) => a.n - b.n);
    }
    this.at = r ? this.queue.indexOf(r) : -1;
    this.prefetch();
    this.changed();
  }

  setRepeat(v) {
    this.repeat = v === 'all' ? 'all' : 'off';
    this.prefetch();
    this.changed();
  }

  wake() {
    if (this.ctx) {
      if (this.ctx.state === 'suspended')
        this.ctx.resume().catch(() => {});
      return;
    }
    if (!globalThis.AudioContext)
      return;
    this.ctx = new AudioContext();
    this.gain = this.ctx.createGain();
    for (const a of [this.audio, this.spare])
      this.ctx.createMediaElementSource(a).connect(this.gain);
    this.regain();
    this.wire();
  }

  wire() {
    if (!this.ctx)
      return;
    const set = this.app.eq.set();
    const key = JSON.stringify(set);
    if (key === this.wired)
      return;
    this.wired = key;
    const nodes = [];
    if (set.preamp) {
      const g = this.ctx.createGain();
      g.gain.value = 10 ** (set.preamp / 20);
      nodes.push(g);
    }
    for (const b of set.bands) {
      const c = biquad(b, this.ctx.sampleRate);
      if (c)
        nodes.push(this.ctx.createIIRFilter([c[0], c[1], c[2]], [1, c[3], c[4]]));
    }
    this.gain.disconnect();
    for (const n of this.nodes)
      n.disconnect();
    this.nodes = nodes;
    let at = this.gain;
    for (const n of [...nodes, this.ctx.destination]) {
      at.connect(n);
      at = n;
    }
  }

  last() {
    return this.queue.reduce((a, r) => (!a || r.n > a.n ? r : a), null);
  }

  dropThru() {
    if (this.thru)
      this.thru.drop();
    this.thru = null;
    this.waitThru = false;
  }

  through() {
    const r = this.row();
    const want = MAX - (this.queue.length - this.at);
    if (!this.play || this.audio.paused || this.thru || this.repeat !== 'off' || this.sleep === 'track' ||
      this.mode === 'off' || !r || this.thruKey === r || want <= 0 || this.step(this.at, 1) >= 0)
      return;
    const last = this.last();
    if (this.thruStale === revOf(this.app) + ' ' + last.first)
      return;
    const mode = this.mode;
    const held = this.queue.some((x) => x.origin === LIBRARY);
    const more = mode === 'library' && last.origin === LIBRARY && last.lib !== undefined;
    const from = more ? last.lib + 1 : 0;
    const ask = () => {
      const sent = revOf(this.app);
      const p = more ? new Pages(this.app, 'songs', '') :
        new Pages(this.app, 'through', last.first + '\n' + last.origin + (held ? '\n' + LIBRARY : ''));
      this.thru = p;
      const off = p.on(() => {
        if (!p.held || this.thru !== p)
          return;
        off();
        p.drop();
        const t = setTimeout(() => {
          if (this.thru === wait)
            ask();
        }, L.C.pushGateMs);
        const wait = { drop: () => clearTimeout(t) };
        this.thru = wait;
      });
      p.range(from, from + want).then((rows) => {
        p.drop();
        if (this.thru !== p)
          return;
        this.thru = null;
        const ok = !p.error && !p.stale && this.repeat === 'off' && this.mode === mode && this.last() === last;
        if (ok || p.error)
          this.thruKey = r;
        if (p.stale && this.waitThru) {
          if (revOf(this.app) !== sent) {
            ask();
            return;
          }
          const t = setTimeout(() => {
            if (this.thru !== wait)
              return;
            this.thru = null;
            if (this.waitThru) {
              this.waitThru = false;
              this.advance();
            }
          }, L.C.pushGateMs);
          const wait = { drop: () => clearTimeout(t), sent, again: ask };
          this.thru = wait;
          return;
        }
        if (p.stale)
          this.thruStale = sent + ' ' + last.first;
        if (ok)
          this.land(this.numbered(rows, from, want), mode === 'library' ? LIBRARY : mode === 'playlist' ? PICK : '');
        if (this.waitThru) {
          this.waitThru = false;
          this.advance();
          return;
        }
        this.prefetch();
        this.changed();
      });
    };
    ask();
  }

  land(rows, from) {
    if (!rows.length)
      return;
    const over = rows.length - (MAX - this.queue.length);
    if (over > 0) {
      const cut = Math.min(this.at, over);
      this.queue.splice(0, cut);
      this.at -= cut;
    }
    const block = this.fresh(rows.slice(0, MAX - this.queue.length), from);
    this.queue.push(...(this.shuffle ? mix(block, 0) : block));
  }

  regain() {
    if (!this.gain)
      return;
    const p = this.play;
    const mb = !p ? 0 : this.rg === 'track' ? p.gainTrack : this.rg === 'album' ? p.gainAlbum : 0;
    this.gain.gain.value = 10 ** (Math.max(-GAIN_MB, Math.min(GAIN_MB, mb)) / 2000);
  }

  volume(pct) {
    this.audio.volume = Math.max(0, Math.min(1, pct / 100));
  }

  setSleep(v) {
    clearTimeout(this.sleepT);
    this.sleep = v;
    if (typeof v === 'number')
      this.sleepT = setTimeout(() => {
        this.sleep = null;
        this.audio.pause();
        this.stop('sleep');
      }, v * 60000);
    this.prefetch();
    this.changed();
  }

  state(s) {
    if (s.playing && (this.play || this.cut || this.pre || this.skipT || this.thru || this.waitThru)) {
      this.end();
      this.unskip();
      this.dropThru();
      this.dropPre();
      this.cut = false;
      this.app.shell.say('player', 'playing on the device');
      this.changed();
    } else if (!s.playing && !this.cut) {
      this.app.shell.say('player', '');
    }
    if (s.playing)
      return;
    if (this.waitPre) {
      this.waitPre = false;
      this.prefetch();
    }
    const t = this.thru;
    if (t && t.again && t.sent !== revOf(this.app)) {
      t.drop();
      t.again();
    }
    this.through();
  }

  view() {
    const r = this.row();
    if (!r)
      return { playing: false };
    return {
      track: r.first, title: r.name, artist: r.artist || '', album: r.album || '', durationMs: this.duration(),
      positionMs: this.position(), playing: !!this.play && !this.audio.paused, browser: true,
      volumePct: Math.round(this.audio.volume * 100), maxVolumePct: 100, shuffle: this.shuffle, repeat: this.repeat,
    };
  }
}
