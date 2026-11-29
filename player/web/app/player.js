import * as L from './link.js';
import * as codec from './codec.js';
import { hex } from './bytes.js';
import { Pages } from './lib.js';

const SAMPLE_MS = L.C.webSampleMs;
const MAX = L.C.playMaxTracks;
export const SLEEPS = [15, 30, 45, 60, 90];

export class Player {
  constructor(app) {
    this.app = app;
    this.queue = [];
    this.at = -1;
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
    this.cut = false;
    this.unplayable = new Set();
    this.audio = this.make();
    this.spare = this.make();
    app.on('STATE', (s) => this.state(s));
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
      this.sample(false);
      this.changed();
    }));
    a.addEventListener('play', mine(() => this.changed()));
    a.addEventListener('durationchange', mine(() => {
      if (this.play && !this.play.dur)
        this.changed();
    }));
    a.addEventListener('seeked', mine(() => this.sample(true)));
    a.addEventListener('ended', mine(() => this.ended()));
    a.addEventListener('timeupdate', mine(() => this.time()));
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
    return !!this.play || !!this.asking;
  }

  row() {
    return this.queue[this.at] || null;
  }

  blocked(r) {
    return !!r && (r.off || this.unplayable.has(r.first) || codec.blocked(r.codec, this.audio));
  }

  async playView(view, parent, start) {
    const from = Math.max(0, start || 0);
    const p = new Pages(this.app, view, parent);
    const rows = await p.range(from, from + MAX);
    p.drop();
    if (p.error || p.stale) {
      this.app.fail('play in browser', p.error || { why: 'the library changed' });
      return;
    }
    const list = rows.slice(from, from + MAX).filter(Boolean);
    if (!list.length) {
      this.app.fail('play in browser', { why: 'nothing to play' });
      return;
    }
    this.playRows(list, 0);
  }

  playRows(rows, start) {
    this.queue = rows.map((r) => Object.assign({}, r));
    this.go(start || 0);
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
    this.add(rows.filter(Boolean));
  }

  add(rows) {
    const room = Math.max(0, MAX - this.queue.length);
    this.queue.push(...rows.slice(0, room).map((r) => Object.assign({}, r)));
    this.prefetch();
    this.changed();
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

  clear(a) {
    a.pause();
    a.removeAttribute('src');
    a.load();
  }

  dropPre() {
    if (this.pre) {
      this.app.push('WEB_PLAY_END', { playId: this.pre.rep.playId });
      this.pre = null;
      this.clear(this.spare);
    }
  }

  next(i) {
    let j = i + 1;
    while (j < this.queue.length && this.blocked(this.queue[j]))
      j++;
    return j < this.queue.length ? j : -1;
  }

  wanted() {
    const j = this.play ? this.next(this.at) : -1;
    return j < 0 ? null : this.queue[j];
  }

  async prefetch() {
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

  async fetchNext() {
    const row = this.wanted();
    if (this.pre && this.pre.row === row && !this.pre.dead)
      return;
    this.dropPre();
    if (!row)
      return;
    let rep;
    try {
      rep = await this.ask(row);
    } catch (e) {
      if (this.transient(e))
        this.waitPre = true;
      return;
    }
    if (this.wanted() !== row || this.pre) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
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
      this.go(i);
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
    this.end();
    this.cut = false;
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
      if (this.transient(e)) {
        if (e.why !== 'a newer play')
          this.app.shell.say('player', this.busy(e));
      } else {
        this.app.fail('play in browser', e);
        r.off = true;
        r.why = e.code === L.E.badValue ? 'not playable here' : e.why || 'refused';
      }
      this.changed();
      return;
    }
    if (this.row() !== r || this.play || this.asking !== r) {
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre)
        this.clear(this.spare);
      return;
    }
    this.asking = null;
    if (this.audio.canPlayType(rep.mime || '') === '') {
      r.off = true;
      r.why = 'not playable here';
      this.unplayable.add(r.first);
      this.app.push('WEB_PLAY_END', { playId: rep.playId });
      if (pre)
        this.clear(this.spare);
      this.go(this.at + 1);
      return;
    }
    const begin = rep.beginMs || 0;
    const end = rep.endMs || 0;
    this.play = { id: rep.playId, begin, end, dur: rep.durationMs || 0, mime: rep.mime };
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
      if (begin && this.audio.currentTime * 1000 < begin - 500)
        this.audio.currentTime = begin / 1000;
    }, () => {
      if (this.audio.error)
        this.broke();
      else
        this.changed();
    });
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

  time() {
    if (this.play && this.play.end && this.audio.currentTime * 1000 >= this.play.end) {
      this.audio.pause();
      this.ended();
    } else if (this.play && Date.now() - this.sentAt >= SAMPLE_MS) {
      this.sample(false);
    }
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
    this.go(this.at + 1);
  }

  broke() {
    if (!this.play)
      return;
    this.end();
    this.cut = true;
    this.app.shell.say('player', 'the stream ended');
    this.changed();
  }

  end() {
    if (this.play) {
      this.app.push('WEB_PLAY_END', { playId: this.play.id });
      this.play = null;
    }
    this.clear(this.audio);
  }

  stop() {
    this.end();
    this.asking = null;
    this.dropPre();
    this.changed();
  }

  cmd(name, extra) {
    if (name === 'toggle') {
      if (!this.play)
        return;
      if (this.audio.paused)
        this.audio.play().catch(() => {});
      else
        this.audio.pause();
    } else if (name === 'next') {
      this.go(this.at + 1);
    } else if (name === 'prev') {
      if (this.position() > 3000) {
        this.sample(false);
        this.audio.currentTime = this.play.begin / 1000;
      } else {
        this.go(Math.max(0, this.at - 1));
      }
    } else if (name === 'seek') {
      if (this.play) {
        this.sample(false);
        this.audio.currentTime = (this.play.begin + extra.seekMs) / 1000;
      }
      return;
    }
    this.changed();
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
    this.changed();
  }

  state(s) {
    if (s.playing && (this.play || this.cut || this.pre)) {
      this.end();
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
  }

  view() {
    const r = this.row();
    if (!r)
      return { playing: false };
    return {
      track: r.first, title: r.name, artist: r.artist || '', album: r.album || '', durationMs: this.duration(),
      positionMs: this.position(), playing: !!this.play && !this.audio.paused, browser: true,
      volumePct: Math.round(this.audio.volume * 100), maxVolumePct: 100,
    };
  }
}
